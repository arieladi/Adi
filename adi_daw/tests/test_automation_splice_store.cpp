// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/io_audit.hpp"
#include "adi/auto_filter_scale.hpp"
#include "adi/automation_clipboard.hpp"
#include "adi/automation_lanes.hpp"
#include "adi/automation_splice_store.hpp"
#include "adi/clip_image.hpp"
#include "adi/digest.hpp"
#include "adi/edit_rows.hpp"
#include "adi/edit_time.hpp"
#include "adi/engine/automation.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/history.hpp"
#include "adi/op_transaction_resources_detail.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include "replace_operator_new.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
thread_local std::size_t allocationCount = 0;
}
void adi::test::countReplacedNew() noexcept { ++allocationCount; }

namespace {
using namespace adi;
using namespace adi::automation;
int checks = 0, failures = 0;
void check(bool ok, const char *message) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", message);
    }
}
std::unique_ptr<Store> project(const std::filesystem::path &path, int base = 0) {
    StoreError error = StoreError::Ok;
    auto store = Store::createEmpty(path, error);
    if (!store)
        throw std::runtime_error("create splice project");
    store->db().exec(
        "INSERT INTO project(id,name) VALUES(1,'Splice');"
        "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Track');"
        "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) "
        "VALUES(1,1,'audio',0,0,960);"
        "INSERT INTO "
        "automation_lanes(id,owner_kind,owner_id,param_ref,default_value,min_value,max_value) "
        "VALUES(2,'track',1,'volume',0.25,0.0,1.0)");
    store->db().exec("UPDATE automation_lanes SET time_base=" + std::to_string(base));
    return store;
}
NativeSpliceKnot point(std::int64_t time, double value, std::uint8_t curve = 1,
                       std::uint64_t id = 0) {
    NativeSpliceKnot result;
    result.point.time = time;
    result.point.value = value;
    result.point.curve = curve;
    result.point.tension = 0.6f;
    result.point.point_id = id;
    return result;
}
void stream(Store &store, std::span<const NativeSpliceKnot> points, int base = 0,
            std::int64_t id = 4, bool clip = false, bool trailer = false) {
    std::vector<AutomationPoint> raw;
    for (const auto &knot : points)
        raw.push_back(knot.point);
    auto bytes = writeStream<AutomationPoint>(FourCC::Automation, raw, 1,
                                              StreamFlags::SortedByTime |
                                                  (base ? StreamFlags::TimeIsNanos : 0));
    if (trailer) {
        bytes.push_back(std::byte{0xaa});
        bytes.push_back(std::byte{0});
    }
    SQLite::Statement insert(
        store.db(), "INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(?,2,?,?)");
    insert.bind(1, id);
    if (clip)
        insert.bind(2, 1);
    else
        insert.bind(2);
    insert.bind(3, bytes.data(), static_cast<int>(bytes.size()));
    insert.exec();
}
Payload rows(Store &store) {
    Payload result = Payload::array();
    for (const char *table :
         {"automation_lanes", "automation_data", "automation_segment_ranges", "tempo_map"})
        result.push_back(detail::captureGuardRows(store, table, Payload::object()));
    return result;
}
std::vector<SpliceKnot> decoded(Store &store, int base) {
    const auto row = detail::captureRow(store.db(), "automation_data", "id", 4);
    if (!row)
        throw std::runtime_error("splice data missing");
    const auto &binary = row->at("data").get_binary();
    StreamReader<AutomationPoint> reader(
        {reinterpret_cast<const std::byte *>(binary.data()), binary.size()}, FourCC::Automation);
    if (!reader.ok())
        throw std::runtime_error("bad stored stream");
    const edit::TimeMap time(store.db());
    std::vector<SpliceKnot> result;
    for (std::uint32_t i = 0; i < reader.count(); ++i) {
        const auto knot = *reader.at(i);
        result.push_back(
            {knot,
             static_cast<std::int64_t>(std::llround(
                 (base ? static_cast<double>(knot.time) * 1e-9 : time.seconds(knot.time)) * 48000)),
             {}});
    }
    SQLite::Statement ranges(
        store.db(), "SELECT record_index,progress_begin,progress_end,source_first,source_last FROM "
                    "automation_segment_ranges WHERE data_id=4 ORDER BY record_index");
    while (ranges.executeStep()) {
        const auto index = ranges.getColumn(0).getInt64();
        if (index < 0 || static_cast<std::uint64_t>(index) >= result.size())
            throw std::runtime_error("bad range index");
        result.at(static_cast<std::size_t>(index)).slice =
            engine::CurveSlice{ranges.getColumn(1).getDouble(), ranges.getColumn(2).getDouble(),
                               ranges.getColumn(3).getDouble(), ranges.getColumn(4).getDouble()};
    }
    return result;
}
engine::AutomationLaneProgram program(std::span<const SpliceKnot> knots,
                                      std::shared_ptr<const engine::WarpArrangementClock> beatClock = {}) {
    engine::AutomationLaneProgram result;
    result.defaultValue = 0.25;
    result.beatClock = std::move(beatClock);
    for (const auto &knot : knots) {
        const auto beat = result.beatClock ? result.beatClock->tickAtFrame(static_cast<double>(knot.sample)) : 0.0;
        result.points.push_back({knot.sample, knot.point.value, knot.point.tension,
                                 knot.point.curve, knot.slice ? &*knot.slice : nullptr, beat});
    }
    return result;
}
void curves(const std::filesystem::path &directory) {
    for (int base = 0; base < 2; ++base)
        for (std::uint8_t curve = 0; curve <= 5; ++curve) {
            auto store = project(
                directory / ("curve" + std::to_string(base) + "-" + std::to_string(curve) + ".adi"),
                base);
            auto &db = store->db();
            db.exec("ALTER TABLE automation_data ADD COLUMN future_blob BLOB NOT NULL DEFAULT "
                    "X'0001ff';"
                    "ALTER TABLE automation_segment_ranges ADD COLUMN future_text TEXT NOT NULL "
                    "DEFAULT 'retained';"
                    "ALTER TABLE automation_segment_ranges ADD COLUMN future_real REAL NOT NULL "
                    "DEFAULT 1.25");
            const std::int64_t unit = base ? 1000000 : 10000;
            if (!base)
                db.exec("INSERT INTO tempo_map(id,pos_ticks,bpm,curve) "
                        "VALUES(19,0,120,0),(20,1000000,90,0),(21,2000000,150,0)");
            auto old = std::vector{point(0, 0.1, curve, UINT64_MAX), point(300 * unit, 0.9, 1, 0)};
            stream(*store, std::vector{point(0, 0.3)}, base, 8, true);
            // Use the real retained-domain endpoints, rather than an inconsistent fixture.
            old.at(0).point.value = engine::curveValue(0, 1, 0.1, curve, 0.6f);
            old.at(1).point.value = engine::curveValue(0, 1, 0.9, curve, 0.6f);
            stream(*store, old, base, 4, false, true);
            db.exec("INSERT INTO "
                    "automation_segment_ranges(id,data_id,record_index,progress_begin,progress_end,"
                    "source_first,source_last) VALUES(11,4,0,0.1,0.9,0.0,1.0)");
            db.exec("UPDATE automation_data SET future_blob=X'abc000' WHERE id=4;"
                    "UPDATE automation_segment_ranges SET future_text='native old "
                    "row',future_real=2.125 WHERE id=11");
            const auto before = rows(*store);
            const auto digest = digestProject(*store).text;
            const auto original = decoded(*store, base);
            std::vector<NativeSpliceKnot> incoming{point(75 * unit, 0.7, 4, UINT64_MAX),
                                                   point(225 * unit, 0.2, 1, 0)};
            const auto prepared =
                prepareEnvelopeSplice(*store, 2, 75 * unit, 225 * unit, incoming, 48000);
            if (!prepared.ok)
                std::printf("prepare diagnostic %s\n", prepared.error.c_str());
            check(prepared.ok && prepared.requests.size() == 1 &&
                      prepared.requests.front().capturedTransaction,
                  "prepare one sealed envelope splice");
            check(detail::sameSqlValue(before, rows(*store)) &&
                      digestProject(*store).text == digest,
                  "preparation leaves all project and journal material untouched");
            const auto commit = OpJournal(*store).commit(prepared.requests);
            if (!commit.ok)
                std::printf("commit diagnostic %s\n", commit.error.c_str());
            check(commit.ok && commit.seqs.size() == 1,
                  "ordinary journal commits one atomic splice");
            const auto after = rows(*store);
            const auto output = decoded(*store, base);
            std::vector<SpliceKnot> replacement;
            const edit::TimeMap clock(db);
            for (const auto &knot : incoming)
                replacement.push_back({knot.point,
                                       static_cast<std::int64_t>(std::llround(
                                           (base ? static_cast<double>(knot.point.time) * 1e-9
                                                 : clock.seconds(knot.point.time)) *
                                           48000)),
                                       knot.slice});
            const auto beats = base == 0
                ? std::make_shared<const engine::WarpArrangementClock>(rows::readModel(*store).tempo, 48000.0)
                : nullptr;
            const auto a = program(original, beats), b = program(output, beats), c = program(replacement, beats);
            bool rendered = true;
            if (replacement.size() == 2 && !original.empty()) {
                const auto begin = replacement.front().sample, end = replacement.back().sample;
                for (std::int64_t sample = 0; sample < original.back().sample + 100; ++sample) {
                    const auto expected = sample >= begin && sample < end
                                              ? engine::valueAt(c, sample)
                                              : engine::valueAt(a, sample);
                    rendered = rendered && std::abs(engine::valueAt(b, sample) - expected) < 3e-12;
                }
            } else
                rendered = false;
            check(rendered, "persisted output renders old curve outside and replacement inside at "
                            "every sample");
            bool ids = output.size() == 6;
            std::set<std::uint64_t> fresh;
            for (const auto &knot : output)
                if (knot.point.time != 0 && knot.point.time != 300 * unit)
                    ids = ids && knot.point.point_id != 0 && knot.point.point_id != UINT64_MAX &&
                          fresh.insert(knot.point.point_id).second;
            check(ids && output.front().point.point_id == UINT64_MAX &&
                      output.back().point.point_id == 0 && fresh.size() == 4,
                  "outside full-width and zero IDs survive; guards and colliding incoming IDs "
                  "become fresh");
            check(
                db.execAndGet("SELECT count(*) FROM automation_segment_ranges WHERE data_id=4 AND "
                              "future_text='native old row' AND typeof(future_real)='real' AND "
                              "future_real=2.125")
                            .getInt() == 2 &&
                    db.execAndGet("SELECT record_index FROM automation_segment_ranges WHERE id=11")
                            .getInt() == 0,
                "split original range keeps one identity and complete typed extension columns on "
                "both pieces");
            const auto current = detail::captureRow(db, "automation_data", "id", 4);
            const auto &bytes = current->at("data").get_binary();
            check(bytes.size() >= 2 && bytes[bytes.size() - 2] == 0xaa && bytes.back() == 0 &&
                      current->at("future_blob") ==
                          Payload::binary(std::vector<std::uint8_t>{0xab, 0xc0, 0}),
                  "header trailer and opaque data columns survive serialization");
            check(detail::sameSqlValue(before.at(1).at(1), after.at(1).at(1)),
                  "clip-scoped stream remains exact");
            History history(*store);
            check(history.undo().ok && detail::sameSqlValue(rows(*store), before) &&
                      digestProject(*store).text == digest,
                  "one Undo restores exact typed rows stream trailer and original range identity");
            check(history.redo().ok && detail::sameSqlValue(rows(*store), after),
                  "Redo restores exact authored point and range IDs");
            check(history.undo().ok && detail::sameSqlValue(rows(*store), before),
                  "second Undo is exact");
            check(!OpJournal(*store).commit(prepared.requests).ok,
                  "durable packet cannot execute a second time");
        }
}

void exactBoundaries(const std::filesystem::path &directory) {
    for (int base : {0, 1}) {
        auto store = project(directory / ("exact-" + std::to_string(base) + ".adi"), base);
        const std::int64_t unit = base ? 1000000 : 10000;
        const auto begin = 100 * unit;
        const auto end = 200 * unit;
        const auto atEnd = engine::curveValue(0.0, 1.0, 0.2, 5, 0.6f);
        const auto last = engine::curveValue(0.0, 1.0, 0.8, 5, 0.6f);
        const std::vector original{
            point(0, 0.1, 4, 21), point(begin, 0.4, 1, 22), point(end, 0.3, 1, 23),
            point(end, atEnd, 5, 24), point(300 * unit, last, 1, 25)};
        stream(*store, original, base);
        auto &db = store->db();
        db.exec("INSERT INTO automation_segment_ranges"
                "(id,data_id,record_index,progress_begin,progress_end,source_first,source_last) "
                "VALUES(11,4,3,0.2,0.8,0.0,1.0)");
        const auto before = rows(*store);
        const auto source = decoded(*store, base);
        const std::vector incoming{point(begin, 0.7, 1, 23), point(end, 0.2, 1, 24)};
        const auto prepared = prepareEnvelopeSplice(*store, 2, begin, end, incoming, 48000);
        const bool committed = prepared.ok && OpJournal(*store).commit(prepared.requests).ok;
        check(committed, "splice with existing points at both bounds commits");
        if (!committed) continue;
        const auto after = rows(*store);
        const auto output = decoded(*store, base);
        check(output.size() == 7 && output[0].point.point_id == 21 &&
                  output[0].point.curve == 4 && !output[0].slice &&
                  output[3].point.time == end && output[3].point.point_id != 23 &&
                  output[3].point.point_id != 24 && output[4].point.point_id == 23 &&
                  output[5].point.point_id == 24 && output[5].slice.has_value(),
              "whole prefix stays unsliced and original End records follow the incoming terminal");
        check(db.execAndGet("SELECT count(*) FROM automation_segment_ranges").getInt() == 1 &&
                  db.execAndGet("SELECT record_index FROM automation_segment_ranges WHERE id=11")
                          .getInt() == 5,
              "the existing range keeps its identity and no whole-range row is inserted");
        const auto beforeProgram = program(source);
        const auto afterProgram = program(output);
        const auto firstSample = source[1].sample;
        const auto lastSample = source[2].sample;
        bool exact = engine::valueAt(afterProgram, firstSample) == 0.7 &&
                     engine::valueAt(afterProgram, lastSample) == atEnd;
        for (std::int64_t sample = 0; sample < source.back().sample + 1; ++sample) {
            if (sample < firstSample || sample >= lastSample)
                exact = exact && std::abs(engine::valueAt(beforeProgram, sample) -
                                          engine::valueAt(afterProgram, sample)) < 3e-12;
        }
        check(exact, "render preserves both outside curves and uses the last exact-End value");
        History history(*store);
        check(history.undo().ok && detail::sameSqlValue(rows(*store), before) &&
                  history.redo().ok && detail::sameSqlValue(rows(*store), after),
              "exact-boundary Undo and Redo restore identical native rows");
    }
}

void pasteWork(const std::filesystem::path &directory) {
    auto store = project(directory / "paste-work.adi", 1);
    auto &db = store->db();
    constexpr std::int64_t ms = 1000000;
    stream(*store, std::vector{point(0, 0.1), point(300 * ms, 0.9)}, 1);
    const edit::TimeMap time(db);
    const auto copied = edit::copyAutomationMaterial(*store,time,1,{1,0},{1,100*ms},48000);
    check(!copied.empty(),"SC-1104: copy a real envelope");
    const auto measure = [&](int unrelated) {
        edit::RowEdits edits(db);
        clip_edit::CopyIds ids(db);
        for (int i = 1; i <= unrelated; ++i)
            edits.set("event_streams",i,Payload{{"id",i},{"clip_id",i},{"stream_kind","notes"},
                                                {"data",Payload::binary(std::vector<std::uint8_t>(4096))}});
        const auto first = allocationCount;
        edit::placeAutomationMaterial(*store,edits,ids,time,1,{1,100*ms},{1,200*ms},copied,48000);
        const auto count = allocationCount-first;
        check(edits.changes().size() > static_cast<std::size_t>(unrelated),
              "SC-1104: the paste staged an envelope change alongside the MIDI streams");
        return count;
    };
    const auto empty = measure(0);
    const auto full = measure(64);
    std::printf("SC-1104: %zu and %zu allocations with zero and 64 staged streams\n",empty,full);
    check(full <= empty+16,"SC-1104: pasting automation does not copy staged note streams");
}

void stagedSplices(const std::filesystem::path &directory) {
    auto store = project(directory / "staged.adi", 1);
    auto &db = store->db();
    const std::int64_t ms = 1000000;
    stream(*store, std::vector{point(0, 0.1), point(300 * ms, 0.9)}, 1);
    const auto before = rows(*store);
    const edit::TimeMap time(db);
    edit::RowEdits edits(db);
    clip_edit::CopyIds ids(db);
    const auto addedLane = ids.next("automation_lanes");
    edits.set("automation_lanes", addedLane,
              edit::defaultRow(db, "automation_lanes",
                               {{"id", addedLane}, {"owner_kind", "track"}, {"owner_id", 1},
                                {"time_base", 1}, {"param_ref", "pan"}}));
    for (const auto lane : {std::int64_t{2}, addedLane}) {
        stageEnvelopeSplice(*store, edits, ids, time, lane, 100 * ms, 200 * ms,
                            std::vector{point(100 * ms, 0.7), point(200 * ms, 0.7)}, 48000);
        stageEnvelopeSplice(*store, edits, ids, time, lane, 150 * ms, 250 * ms,
                            std::vector{point(150 * ms, 0.3), point(250 * ms, 0.3)}, 48000);
    }
    check(detail::sameSqlValue(rows(*store), before), "staged splices do not write project rows");
    OpRequest request;
    request.opType = "arranger.splice";
    request.payload = {{"id", 0}, {"changes", edits.changes()}};
    const auto committed = OpJournal(*store).commit(request);
    check(committed.ok && committed.seqs.size() == 1,
          "overlapping splices on existing and new envelopes commit together");
    if (!committed.ok)
        return;
    const auto after = rows(*store);
    const auto knots = decoded(*store, 1);
    const auto rendered = program(knots);
    check(engine::valueAt(rendered, 125 * 48) == 0.7 &&
              engine::valueAt(rendered, 175 * 48) == 0.3 &&
              std::abs(engine::valueAt(rendered, 275 * 48) - (0.1 + 0.8 * 275.0 / 300)) < 3e-12,
          "the later splice replaces the overlap and preserves both outside pieces");
    check(db.execAndGet("SELECT count(*) FROM automation_data").getInt() == 2 &&
              History(*store).undo().ok && detail::sameSqlValue(rows(*store), before) &&
              History(*store).redo().ok && detail::sameSqlValue(rows(*store), after),
          "the two staged lanes each have one data row and one exact Undo and Redo");
}

void guards(const std::filesystem::path &directory) {
    const std::vector<std::string> mutations{
        "UPDATE automation_lanes SET default_value=0.3 WHERE id=2",
        "UPDATE automation_lanes SET time_base=1 WHERE id=2",
        "UPDATE automation_lanes SET owner_id=7 WHERE id=2",
        "UPDATE automation_data SET data=CAST(data || X'00' AS BLOB) WHERE id=4",
        "INSERT INTO automation_data(id,lane_id,clip_id,data) SELECT 9,2,1,data FROM "
        "automation_data WHERE id=4",
        "UPDATE automation_segment_ranges SET source_last=0.8 WHERE id=11",
        "DELETE FROM automation_segment_ranges WHERE id=11",
        "INSERT INTO "
        "automation_segment_ranges(id,data_id,record_index,progress_begin,progress_end,source_"
        "first,source_last) VALUES(12,4,1,0,1,0,1)",
        "INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(40,50,90,0)"};
    std::size_t index = 0;
    for (const auto &mutation : mutations) {
        auto store = project(directory / ("guard" + std::to_string(index++) + ".adi"));
        stream(*store, std::vector{point(0, 0.1, 3, 9), point(300, 0.9, 1, 10)});
        store->db().exec("INSERT INTO "
                         "automation_segment_ranges(id,data_id,record_index,progress_begin,"
                         "progress_end,source_first,source_last) VALUES(11,4,0,0,1,0.1,0.9)");
        const auto prepared = prepareEnvelopeSplice(
            *store, 2, 75, 225, std::vector{point(75, 0.7), point(225, 0.3)}, 48000);
        check(prepared.ok, "prepare exact read-set race witness");
        store->db().exec(mutation);
        const auto before = rows(*store);
        const auto head = OpJournal(*store).headSeq();
        const auto result = OpJournal(*store).commit(prepared.requests);
        check(!result.ok && result.stale && !result.error.empty() &&
                  OpJournal(*store).headSeq() == head && detail::sameSqlValue(rows(*store), before),
              "same-head external row or set change refuses without prefix or journal write");
    }
}
void failuresAndAbsence(const std::filesystem::path &directory) {
    auto store = project(directory / "absence.adi");
    const std::vector incoming{point(75, 0.7, 4, 1), point(225, 0.2, 1, 2)};
    const auto before = rows(*store);
    auto prepare = [&]() { return prepareEnvelopeSplice(*store, 2, 75, 225, incoming, 48000); };
    auto prepared = prepare();
    check(prepared.ok, "default-only lane prepares global stream creation");
    auto other = project(directory / "other.adi");
    check(!OpJournal(*other).commit(prepared.requests).ok &&
              detail::sameSqlValue(rows(*other), before),
          "same-shaped other live connection refuses captured packet");
    check(OpJournal(*store).commit(prepared.requests).ok,
          "wrong-source offer does not poison authentic group");
    const auto after = rows(*store);
    check(store->db()
                  .execAndGet(
                      "SELECT count(*) FROM automation_data WHERE lane_id=2 AND clip_id IS NULL")
                  .getInt() == 1,
          "new envelope has one global data row");
    check(History(*store).undo().ok && detail::sameSqlValue(rows(*store), before),
          "new data and generated ranges Undo to absence");
    check(History(*store).redo().ok && detail::sameSqlValue(rows(*store), after),
          "new stream Redo retains allocated identities");
    prepared = prepare();
    auto changed = prepared.requests;
    if (!changed.empty())
        changed.front().payload["id"] = 123;
    check(!OpJournal(*store).commit(changed).ok, "tampered packet refuses");
    check(OpJournal(*store).commit(prepared.requests).ok,
          "tamper refusal does not poison exact authentic packet");
    prepared = prepare();
    store->db().exec("CREATE TEMP TRIGGER deny_splice BEFORE UPDATE ON automation_data BEGIN "
                     "SELECT RAISE(ABORT,'splice rollback'); END");
    const auto rollback = rows(*store);
    const auto head = OpJournal(*store).headSeq();
    check(!OpJournal(*store).commit(prepared.requests).ok &&
              detail::sameSqlValue(rows(*store), rollback) && OpJournal(*store).headSeq() == head,
          "real SQL failure rolls all point range and journal changes back");
    store->db().exec("DROP TRIGGER deny_splice");
    check(!OpJournal(*store).commit(prepared.requests).ok,
          "failed durable submission needs fresh preparation");
    check(OpJournal(*store).commit(prepare().requests).ok,
          "fresh preparation commits after real rollback");
    auto empty = project(directory / "reserved.adi");
    const auto reserved = prepareEnvelopeSplice(*empty, 2, 75, 225, incoming, 48000);
    stream(*empty, std::vector{point(0, 0.4)}, 0, 1, true);
    const auto occupied = rows(*empty);
    check(!OpJournal(*empty).commit(reserved.requests).ok &&
              detail::sameSqlValue(rows(*empty), occupied),
          "new data ID reuse refuses including absent global set");
    const auto malformed = [&](std::vector<NativeSpliceKnot> input, std::int64_t begin = 75,
                               std::int64_t end = 225, double rate = 48000,
                               std::size_t budget = kSplicePointBudget) {
        const auto capture = rows(*store);
        const auto result = prepareEnvelopeSplice(*store, 2, begin, end, input, rate, budget);
        check(!result.ok && !result.error.empty() && result.requests.empty() &&
                  detail::sameSqlValue(rows(*store), capture),
              "invalid native input refuses without writes or partial packet");
    };
    auto bad = incoming;
    bad.at(0).point.value = 2;
    malformed(bad);
    bad = incoming;
    bad.at(0).point.flags = 1;
    malformed(bad);
    bad = incoming;
    bad.at(0).point.curve = 6;
    malformed(bad);
    bad = incoming;
    bad.at(0).point.value = std::numeric_limits<double>::quiet_NaN();
    malformed(bad);
    bad = incoming;
    bad.at(1).slice = engine::CurveSlice{0, 1, 0, 1};
    malformed(bad);
    bad = incoming;
    bad.at(0).point.time = 76;
    malformed(bad);
    malformed(incoming, 75, 75);
    malformed(incoming, -1, 225);
    malformed(incoming, 75, 225, 0);
    malformed(incoming, 75, 225, std::numeric_limits<double>::infinity());
    malformed(incoming, 75, 225, 48000, 2);
    malformed(incoming, 75, 225, 48000, (1u << 23) + 1);
    const bool wasAudio = audio::onAudioThread;
    audio::onAudioThread = true;
    const auto audioResult = prepare();
    audio::onAudioThread = wasAudio;
    check(!audioResult.ok && audioResult.requests.empty(),
          "callback thread refuses before touching SQLite");
}
void additionalAdmission(const std::filesystem::path &directory) {
    auto store = project(directory / "additional.adi", 1);
    std::vector incoming{point(75000000, 0.3, 4, UINT64_MAX), point(225000000, 0.6, 1, UINT64_MAX)};
    incoming.at(0).slice = engine::CurveSlice{0.2, 0.7, 0.1, 0.9};
    const auto empty = rows(*store);
    auto prepared = prepareEnvelopeSplice(*store, 2, 75000000, 225000000, incoming, 48000);
    const auto copy = incoming;
    incoming.at(0).point.value = 0.9;
    incoming.at(0).slice.reset();
    check(prepared.ok && OpJournal(*store).commit(prepared.requests).ok,
          "owned incoming domain survives caller mutation and creates new stream plus range "
          "atomically");
    check(store->db()
                  .execAndGet(
                      "SELECT count(*) FROM automation_segment_ranges WHERE progress_begin=0.2 AND "
                      "progress_end=0.7 AND source_first=0.1 AND source_last=0.9")
                  .getInt() == 1,
          "incoming retained domain persists without reinterpretation");
    check(History(*store).undo().ok && detail::sameSqlValue(rows(*store), empty),
          "new range and stream Undo together to absence");
    check(History(*store).redo().ok, "new stream and range Redo together");
    prepared = prepareEnvelopeSplice(*store, 2, 75000000, 225000000, copy, 48000);
    check(OpJournal(*store).commit(automation::setDefaultValue(2, 0.3)).ok,
          "advance actual journal head after capture");
    const auto advanced = rows(*store);
    const auto head = OpJournal(*store).headSeq();
    check(prepared.ok && !OpJournal(*store).commit(prepared.requests).ok &&
              OpJournal(*store).headSeq() == head && detail::sameSqlValue(rows(*store), advanced),
          "stale journal head refuses exact old packet");
    const auto noLane = prepareEnvelopeSplice(*store, 999, 75000000, 225000000, copy, 48000);
    check(!noLane.ok && noLane.requests.empty(), "missing lane refuses");
    auto reserved = project(directory / "range-reserved.adi", 1);
    stream(*reserved, std::vector{point(0, 0.1, 3, 1), point(300000000, 0.9, 1, 2)}, 1);
    stream(*reserved, std::vector{point(0, 0.4), point(300000000, 0.5)}, 1, 8, true);
    reserved->db().exec("INSERT INTO "
                        "automation_segment_ranges(id,data_id,record_index,progress_begin,progress_"
                        "end,source_first,source_last) VALUES(11,4,0,0,1,0.1,0.9)");
    auto packet = prepareEnvelopeSplice(*reserved, 2, 75000000, 225000000, copy, 48000);
    reserved->db().exec("INSERT INTO "
                        "automation_segment_ranges(id,data_id,clip_id,record_index,progress_begin,"
                        "progress_end,source_first,source_last) VALUES(12,8,1,0,0,1,0.4,0.5)");
    const auto occupied = rows(*reserved);
    check(packet.ok && !OpJournal(*reserved).commit(packet.requests).ok &&
              detail::sameSqlValue(rows(*reserved), occupied),
          "new split range ID reused on another stream refuses by captured absence");
    auto unrelated = project(directory / "unrelated.adi", 1);
    stream(*unrelated, std::vector{point(0, 0.1), point(300000000, 0.9)}, 1);
    packet = prepareEnvelopeSplice(*unrelated, 2, 75000000, 225000000, copy, 48000);
    unrelated->db().exec("UPDATE tracks SET name='changed independently' WHERE id=1");
    check(packet.ok && OpJournal(*unrelated).commit(packet.requests).ok,
          "unrelated same-head display change does not falsely stale the lane");
    unrelated->db().exec("UPDATE automation_lanes SET max_value=0.05 WHERE id=2");
    const auto invalid =
        prepareEnvelopeSplice(*unrelated, 2, 75000000, 225000000,
                              std::vector{point(75000000, 0.02), point(225000000, 0.03)}, 48000);
    check(!invalid.ok && invalid.requests.empty(),
          "invalid existing lane values refuse rather than silently repairing outside material");
}
void identities(const std::filesystem::path &directory) {
    auto store = project(directory / "point-identities.adi", 1);
    stream(
        *store,
        std::vector{point(0, 0.1, 3, 1), point(150000000, 0.5, 2, 2), point(300000000, 0.9, 1, 3)},
        1);
    const auto before = rows(*store);
    const std::vector incoming{point(75000000, 0.3, 1, 1), point(225000000, 0.6, 1, 3)};
    const auto packet = prepareEnvelopeSplice(*store, 2, 75000000, 225000000, incoming, 48000);
    check(packet.ok && OpJournal(*store).commit(packet.requests).ok,
          "low-ID and removed-point collision witness commits");
    const auto output = decoded(*store, 1);
    bool distinct = output.size() == 6;
    std::set<std::uint64_t> used;
    for (const auto &knot : output) {
        distinct = distinct && used.insert(knot.point.point_id).second;
        if (knot.point.time > 0 && knot.point.time < 300000000)
            distinct = distinct && knot.point.point_id > 3;
    }
    check(distinct && used.contains(1) && used.contains(3) && !used.contains(2),
          "fresh IDs skip every original ID including removed points and never reuse an outside "
          "identity");
    check(History(*store).undo().ok && detail::sameSqlValue(rows(*store), before),
          "low-ID collision witness Undo restores every literal identity");
}
void simplifiedEnvelopes(const std::filesystem::path &directory) {
    constexpr double rate = 48000.0;
    constexpr double tolerance = 1e-5;
    const auto ns = [](std::int64_t sample) {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(sample) * 1e9 / rate));
    };
    for (const bool exterior : {false, true}) {
        auto store = project(directory / (exterior ? "simplify-partial.adi" : "simplify-full.adi"), 1);
        const std::int64_t begin = exterior ? 200 : 0;
        const std::int64_t end = begin + 1000;
        std::vector<NativeSpliceKnot> sampled;
        if (exterior)
            sampled.push_back(point(0, 0.125, 5, 7000));
        const auto curve = static_cast<std::uint8_t>(exterior ? 3 : 2);
        for (std::int64_t i = 0; i <= 1000; ++i) {
            const auto value = engine::curveValue(0.2, 0.8, static_cast<double>(i) / 1000.0, curve, 0.625);
            sampled.push_back(point(ns(begin + i), value, 1, static_cast<std::uint64_t>(100 + i)));
        }
        if (exterior) {
            sampled.back().point.curve = 4;
            sampled.push_back(point(ns(end + 200), 0.9, 1, 8000));
        }
        stream(*store, sampled, 1, 4, false, true);
        const auto before = rows(*store);
        const auto original = engine::compileAutomation(rows::readModel(*store), rate);
        const auto *old = original->lane(2);
        if (!old)
            throw std::runtime_error("cannot compile the sampled exponential");
        auto prepared = prepareSimplifyEnvelope(*store, 2, ns(exterior ? begin - 5 : begin),
                                               ns(exterior ? end + 5 : end), rate, tolerance);
        check(prepared.ok && prepared.requests.size() == 1 &&
                  prepared.requests.front().label == "Simplify Envelope" &&
                  detail::sameSqlValue(rows(*store), before),
              "Simplify prepares one sealed edit over the sampled selection");
        if (!prepared.ok || prepared.requests.empty() || !OpJournal(*store).commit(prepared.requests).ok)
            throw std::runtime_error("the sampled exponential did not simplify: " + prepared.error);
        const auto after = rows(*store);
        const auto reduced = engine::compileAutomation(rows::readModel(*store), rate);
        const auto *fit = reduced->lane(2);
        if (!fit)
            throw std::runtime_error("cannot compile the fitted envelope");
        const auto count = exterior ? 4u : 2u;
        const auto fitIndex = exterior ? 1u : 0u;
        const auto retained = decoded(*store, 1);
        check(fit->points.size() == count && retained.at(fitIndex).point.point_id == 100 &&
                  retained.at(fitIndex + 1).point.point_id == 1100 &&
                  retained.at(fitIndex).point.curve == curve,
              "1,001 samples reduce to two original endpoint identities and the expected curve");
        double maxError = 0.0, outsideError = 0.0;
        for (std::int64_t sample = 0; sample <= end + 220; ++sample) {
            const auto error = std::abs(engine::valueAt(*old, sample) - engine::valueAt(*fit, sample));
            maxError = std::max(maxError, error);
            if (sample < begin || sample >= end)
                outsideError = std::max(outsideError, error);
        }
        check(maxError <= tolerance && outsideError < 1e-9,
              "every playback sample stays within tolerance and the exterior curves stay exact");
        History history(*store);
        check(history.undo().ok && detail::sameSqlValue(rows(*store), before) &&
                  history.redo().ok && detail::sameSqlValue(rows(*store), after),
              "Simplify Undo and Redo restore all original and fitted stored bytes");
        prepared = prepareSimplifyEnvelope(*store, 2, ns(exterior ? begin - 5 : begin),
                                               ns(exterior ? end + 5 : end), rate, tolerance);
        check(prepared.ok && prepared.requests.empty(), "the already reduced selection is a no-op");
    }
    auto joined = project(directory / "simplify-joined-curves.adi", 1);
    std::vector<NativeSpliceKnot> joinedPoints;
    for (std::int64_t i = 0; i <= 1000; ++i) {
        const double value = i <= 500
            ? 0.125 + static_cast<double>(i) / 1000.0
            : engine::curveValue(0.625, 0.25, static_cast<double>(i - 500) / 500.0, 2, -0.375);
        joinedPoints.push_back(point(ns(i), value, 1, static_cast<std::uint64_t>(i + 1)));
    }
    stream(*joined, joinedPoints, 1);
    const auto joinedOriginal = engine::compileAutomation(rows::readModel(*joined), rate);
    const auto joinedEdit = prepareSimplifyEnvelope(*joined, 2, 0, ns(1000), rate, tolerance);
    if (!joinedEdit.ok || joinedEdit.requests.empty() || !OpJournal(*joined).commit(joinedEdit.requests).ok)
        throw std::runtime_error("the joined curves did not simplify");
    const auto joinedReduced = engine::compileAutomation(rows::readModel(*joined), rate);
    const auto *beforeJoin = joinedOriginal->lane(2), *afterJoin = joinedReduced->lane(2);
    if (!beforeJoin || !afterJoin)
        throw std::runtime_error("cannot compile the joined curves");
    double joinedError = 0;
    for (std::int64_t i = 0; i <= 1000; ++i)
        joinedError = std::max(joinedError,
                               std::abs(engine::valueAt(*beforeJoin, i) - engine::valueAt(*afterJoin, i)));
    const auto middle = decoded(*joined, 1);
    check(afterJoin->points.size() == 3 && joinedError <= tolerance &&
              middle.at(1).point.point_id == 501 && middle.at(1).point.curve == 3,
          "a join between linear and exponential runs keeps its native pivot and bounded playback");

    auto sparse = project(directory / "simplify-interior-bound.adi", 1);
    std::vector<NativeSpliceKnot> source;
    for (std::int64_t i = 0; i <= 10; ++i) {
        source.push_back(point(ns(i * 100),
                               engine::curveValue(0.2, 0.8, static_cast<double>(i) / 10.0, 2, 0.625),
                               1, static_cast<std::uint64_t>(i + 1)));
    }
    stream(*sparse, source, 1);
    const auto tooTight = prepareSimplifyEnvelope(*sparse, 2, 0, ns(1000), rate, tolerance);
    check(tooTight.ok && tooTight.requests.empty(),
          "matching all authored knots still refuses a fit that would change intervening samples");
    auto held = project(directory / "simplify-hold.adi", 1);
    for (auto &knot : source)
        knot.point.curve = 0;
    stream(*held, source, 1);
    const auto hold = prepareSimplifyEnvelope(*held, 2, 0, ns(1000), rate, tolerance);
    check(!hold.ok && hold.requests.empty(), "Simplify refuses a wholly Hold envelope");
    sparse->db().exec("UPDATE automation_lanes SET value_domain='enum' WHERE id=2;");
    const auto enums = prepareSimplifyEnvelope(*sparse, 2, 0, ns(1000), rate, tolerance);
    check(!enums.ok && enums.requests.empty(), "Simplify refuses enum automation");
}
void simplifiedMixedHeldRuns(const std::filesystem::path &directory) {
    constexpr double rate = 48000.0;
    constexpr double tolerance = 1e-4;
    const auto ns = [](std::int64_t sample) {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(sample) * 1e9 / rate));
    };
    auto store = project(directory / "simplify-mixed-holds.adi", 1);
    const auto knots = std::vector{
        point(ns(0), 0.1, 1, 1), point(ns(10), 0.2, 0, 2),
        point(ns(20), 0.200001, 0, 3), point(ns(30), 0.200002, 0, 4),
        point(ns(40), 0.8, 0, 5), point(ns(50), 0.800001, 0, 6),
        point(ns(60), 0.85, 5, 7), point(ns(100), 0.95, 1, 8)};
    stream(*store, knots, 1, 4, false, true);
    const auto snapshot = rows(*store);
    const auto old = decoded(*store, 1);
    const auto oldProgram = program(old);
    const auto prepared = prepareSimplifyEnvelope(*store, 2, 0, ns(100), rate, tolerance);
    check(prepared.ok && prepared.requests.size() == 1 &&
              OpJournal(*store).commit(prepared.requests).ok,
          "a numeric envelope can thin recorded pauses among linear and authored segments");
    const auto reduced = decoded(*store, 1);
    std::set<std::uint64_t> ids;
    for (const auto &knot : reduced) {
        const auto id = knot.point.point_id;
        ids.insert(id);
        check(knot.point.value == knots.at(static_cast<std::size_t>(id - 1)).point.value &&
                  knot.point.curve == knots.at(static_cast<std::size_t>(id - 1)).point.curve,
              "held neighbors and the authored curve retain their full values");
    }
    check(ids == std::set<std::uint64_t>{1, 2, 4, 5, 6, 7, 8},
          "only a small interior held step is thinned; both ends of big jumps remain");
    const auto newProgram = program(reduced);
    double maximumError = 0;
    for (std::int64_t sample = 0; sample <= 100; ++sample)
        maximumError = std::max(maximumError,
                                std::abs(engine::valueAt(oldProgram, sample) -
                                         engine::valueAt(newProgram, sample)));
    check(maximumError <= tolerance && History(*store).undo().ok && rows(*store) == snapshot,
          "mixed held run playback is error-bounded and Undo is byte-exact");
}
void layouts(const std::filesystem::path &directory) {
    for (int variant = 0; variant < 6; ++variant) {
        auto store = project(directory / ("layout" + std::to_string(variant) + ".adi"));
        std::vector<AutomationPoint> points{point(0, 0.1).point, point(300, 0.9).point};
        auto bytes =
            writeStream<AutomationPoint>(FourCC::Automation, points, StreamFlags::SortedByTime);
        StreamHeader header{};
        std::memcpy(&header, bytes.data(), sizeof header);
        if (variant == 0)
            header.version = 2;
        if (variant == 1) {
            header.rec_size = 40;
            bytes.insert(bytes.end(), 16, std::byte{0});
        }
        if (variant == 2)
            header.flags |= 0x100;
        if (variant == 3)
            header.flags |= StreamFlags::TimeIsNanos;
        if (variant == 4)
            header.count = 3;
        if (variant == 5)
            header.fourcc = 0;
        std::memcpy(bytes.data(), &header, sizeof header);
        SQLite::Statement q(store->db(),
                            "INSERT INTO automation_data(id,lane_id,data) VALUES(4,2,?)");
        q.bind(1, bytes.data(), static_cast<int>(bytes.size()));
        q.exec();
        const auto before = rows(*store);
        const auto prepared = prepareEnvelopeSplice(
            *store, 2, 75, 225, std::vector{point(75, 0.7), point(225, 0.3)}, 48000);
        check(!prepared.ok && prepared.requests.empty() &&
                  detail::sameSqlValue(rows(*store), before),
              "future malformed or conflicting AAUT layout refuses unchanged");
    }
}
void rangeTransforms(const std::filesystem::path &directory) {
    constexpr std::int64_t quarter=5765760;
    constexpr double rate=48000;
    const auto old=std::vector{point(0,0.15,5,1),point(2*quarter,0.55,5,2),
                              point(7*quarter/2,0.8,1,3),point(6*quarter,0.25,1,4)};
    auto store=project(directory/"range-transform.adi");
    auto &db=store->db();
    db.exec("INSERT INTO tempo_map(id,pos_ticks,bpm,curve) "
            "VALUES(1,0,120,0),(20,5765760,60,0)");
    stream(*store,old,0,4,false,true);
    const auto before=rows(*store);
    const auto original=decoded(*store,0);
    const auto beats = std::make_shared<const engine::WarpArrangementClock>(rows::readModel(*store).tempo, rate);
    const auto originalProgram=program(original, beats);
    const edit::TimeMap time(db);
    const auto at=[&](std::int64_t tick) {
        return static_cast<std::int64_t>(std::llround(time.seconds(tick)*rate));
    };
    const auto close=[](double a,double b){return std::abs(a-b)<1e-10;};
    const auto value=[&](const auto &compiled,std::int64_t tick) {
        return engine::valueAt(compiled,at(tick));
    };

    const edit::AutomationTransform expansion{quarter,3*quarter,quarter,4*quarter,{}};
    const auto stretched=edit::prepareAutomationTransform(*store,2,expansion,rate,"Stretch Automation");
    check(stretched.ok && stretched.requests.size()==1,"horizontal stretch prepares one sealed edit");
    check(rows(*store)==before,"transform preparation leaves every row untouched");
    if(!stretched.ok || stretched.requests.empty())return;
    const auto committed=OpJournal(*store).commit(stretched.requests);
    check(committed.ok,"sample-aware horizontal stretch commits");
    if(!committed.ok)return;
    const auto expanded=decoded(*store,0);
    const auto expandedProgram=program(expanded, beats);
    const auto sourceHalf=(at(quarter)+at(2*quarter))/2;
    const auto destinationHalf=(at(quarter)+at(5*quarter/2))/2;
    check(close(engine::valueAt(expandedProgram,destinationHalf),
                engine::valueAt(originalProgram,sourceHalf)),
          "stretch preserves the clipped non-linear bend at the same beat phase");
    check(close(value(expandedProgram,quarter),value(originalProgram,quarter)) &&
          close(value(expandedProgram,5*quarter/2),0.55),
          "stretch uses the actual tempo-cut boundary and remaps the interior knot proportionally");
    check(close(engine::valueAt(expandedProgram,at(quarter)-1),engine::valueAt(originalProgram,at(quarter)-1)) &&
          close(engine::valueAt(expandedProgram,at(4*quarter)+1),engine::valueAt(originalProgram,at(4*quarter)+1)) &&
          expanded.front().point.point_id==1 && expanded.back().point.point_id==4 &&
          std::none_of(expanded.begin(),expanded.end(),[](const auto &k){return k.point.point_id==3;}),
          "stretch overwrites a crossed point while preserving sampled outside curves and surviving IDs");
    check(History(*store).undo().ok && rows(*store)==before,"one Undo restores complete old transform rows");

    const edit::AutomationTransform skew{quarter,3*quarter,quarter,3*quarter,
        edit::AutomationValueTransform{0.,1.,0.1,0.9,0.3,0.9}};
    const auto skewed=edit::prepareAutomationTransform(*store,2,skew,rate,"Skew Automation");
    check(skewed.ok && skewed.requests.size()==1,"corner skew prepares one edit on the original time span");
    if(!skewed.ok || skewed.requests.empty())return;
    const auto angled=OpJournal(*store).commit(skewed.requests);
    check(angled.ok,"corner skew commits");
    if(!angled.ok)return;
    const auto transformed=decoded(*store,0);
    const auto skewedProgram=program(transformed, beats);
    const auto originalStart=value(originalProgram,quarter);
    const auto phase=(engine::valueAt(originalProgram,sourceHalf)-originalStart)/(0.55-originalStart);
    const auto expectedHalf=std::lerp(0.1+0.8*originalStart,0.2+0.7*0.55,phase);
    check(close(engine::valueAt(skewedProgram,sourceHalf),expectedHalf),
          "skew keeps the normalized clipped bend between transformed knot values");
    check(close(value(skewedProgram,quarter),0.1+0.8*value(originalProgram,quarter)) &&
          close(value(skewedProgram,2*quarter),0.2+0.7*0.55) &&
          close(engine::valueAt(skewedProgram,at(3*quarter)+1),engine::valueAt(originalProgram,at(3*quarter)+1)),
          "skew changes values across the selection without moving the interior knot or changing the outside");
    check(History(*store).undo().ok && rows(*store)==before,"one Undo restores complete old skew rows");

    const edit::AutomationTransform shrink{quarter,3*quarter,quarter,2*quarter,{}};
    const auto compressed=edit::prepareAutomationTransform(*store,2,shrink,rate);
    check(compressed.ok && !compressed.requests.empty(),"horizontal compression prepares");
    if(!compressed.ok || compressed.requests.empty())return;
    const auto compact=OpJournal(*store).commit(compressed.requests);
    check(compact.ok,"horizontal compression commits");
    if(!compact.ok)return;
    const auto contracted=decoded(*store,0);
    const auto contractedProgram=program(contracted, beats);
    check(close(value(contractedProgram,5*quarter/2),value(originalProgram,3*quarter)) &&
          close(engine::valueAt(contractedProgram,at(3*quarter)+1),engine::valueAt(originalProgram,at(3*quarter)+1)),
          "compression fills vacated time from the transformed endpoint and preserves the curve after the old span");
    check(History(*store).undo().ok && rows(*store)==before,"one Undo restores complete old compression rows");

    // SC-552: with pushLater the envelope after the span moves by the change of its end, curves kept.
    edit::AutomationTransform push{quarter,3*quarter,quarter,4*quarter,{}};
    push.pushLater=true;
    const auto pushing=edit::prepareAutomationTransform(*store,2,push,rate,"Stretch Automation");
    check(pushing.ok && pushing.requests.size()==1,"a pushing stretch prepares one sealed edit");
    if(!pushing.ok || pushing.requests.empty())return;
    check(OpJournal(*store).commit(pushing.requests).ok,"a pushing stretch commits");
    const auto pushed=decoded(*store,0);
    const auto pushedProgram=program(pushed, beats);
    check(std::any_of(pushed.begin(),pushed.end(),[&](const auto &k){return k.point.time==7*quarter && k.point.value==0.25;}) &&
          std::none_of(pushed.begin(),pushed.end(),[&](const auto &k){return k.point.time==6*quarter;}) &&
          close(value(pushedProgram,9*quarter/2),0.8) &&
          close(value(pushedProgram,17*quarter/4),value(originalProgram,13*quarter/4)) &&
          close(value(pushedProgram,6*quarter),value(originalProgram,5*quarter)) &&
          close(value(pushedProgram,5*quarter/2),0.55),
          "the stretch keeps its interior knot's phase and every later knot and curve moves a quarter later");
    check(History(*store).undo().ok && rows(*store)==before,"one Undo restores complete old rows after a push");

    // SC-552: a pushing stretch that shortens the span pulls the later envelope in and leaves nothing
    // where it used to end.
    edit::AutomationTransform pull{quarter,3*quarter,quarter,2*quarter,{}};
    pull.pushLater=true;
    const auto pulling=edit::prepareAutomationTransform(*store,2,pull,rate,"Stretch Automation");
    check(pulling.ok && pulling.requests.size()==1,"a pulling stretch prepares one sealed edit");
    if(!pulling.ok || pulling.requests.empty())return;
    check(OpJournal(*store).commit(pulling.requests).ok,"a pulling stretch commits");
    const auto pulled=decoded(*store,0);
    const auto pulledProgram=program(pulled, beats);
    check(std::any_of(pulled.begin(),pulled.end(),[&](const auto &k){return k.point.time==5*quarter && k.point.value==0.25;}) &&
          std::none_of(pulled.begin(),pulled.end(),[&](const auto &k){return k.point.time>5*quarter;}) &&
          close(value(pulledProgram,5*quarter),value(originalProgram,6*quarter)) &&
          close(value(pulledProgram,4*quarter),value(originalProgram,5*quarter)),
          "a pulling stretch moves every later knot a quarter earlier and leaves none where the envelope ended");
    check(History(*store).undo().ok && rows(*store)==before,"one Undo restores complete old rows after a pull");

    // A real step at the end must keep both sides, even after repeated pushes.
    auto stepped=project(directory/"push-step.adi");
    stepped->db().exec("INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0)");
    auto step=old;
    step.push_back(point(6*quarter,0.75,1,5));
    stream(*stepped,step);
    for(const auto end:{7*quarter,8*quarter}) {
        const auto prepared=edit::prepareAutomationTransform(*stepped,2,push,rate);
        check(prepared.ok && OpJournal(*stepped).commit(prepared.requests).ok,"push the final step a quarter later");
        std::vector<double> values;
        for(const auto &k:decoded(*stepped,0))
            if(k.point.time==end)values.push_back(k.point.value);
        check(values==std::vector<double>{0.25,0.75},"each push keeps exactly the two sides of the final step");
    }
}
// SPEC §6.3.3: a Volume lane plays a segment from a knot at silence (-150 dB)
// up from its -70 dB floor. Stretch and Skew must fit their curve slices to
// the values the lane plays, or the curve jumps at the transformed knot.
void faderFloorTransforms(const std::filesystem::path &directory) {
    constexpr std::int64_t quarter=5765760;
    constexpr double rate=48000;
    constexpr double foot=engine::kFaderFloorDb;
    auto store=project(directory/"fader-floor-transform.adi");
    auto &db=store->db();
    db.exec("INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0);"
            "UPDATE automation_lanes SET value_domain='real',min_value=-150,max_value=6,default_value=0");
    auto silence=point(0,-150,2,1);
    silence.point.tension=0.5f;
    const auto old=std::vector{silence,point(2*quarter,0,1,2)};
    stream(*store,old,0,4,false,false);
    const auto before=rows(*store);
    const auto original=decoded(*store,0);
    const auto played=[&](std::span<const SpliceKnot> knots) {
        auto compiled=program(knots);
        compiled.laneFloor=foot;
        return compiled;
    };
    const auto originalProgram=played(original);
    const edit::TimeMap time(db);
    const auto at=[&](std::int64_t tick) {
        return static_cast<std::int64_t>(std::llround(time.seconds(tick)*rate));
    };
    const auto u=[](double x){return engine::curveShape(2,x,0.5);};
    const auto close=[](double a,double b,double epsilon){return std::abs(a-b)<epsilon;};
    // On this chain a Volume segment plays on the fader's scale (SC-513, SPEC §6.3.3): its depth runs from the
    // foot (depth 1, where silence and -70 dB stand) along the curve, and the level is the scale's at that depth.
    const auto depthOf=[](double db){return engine::meterDepth(db);};
    check(close(engine::valueAt(originalProgram,at(quarter)),engine::meterLevel(1.+(depthOf(0)-1.)*u(0.5)),1e-9),
          "floor fixture: the Exp segment plays up from the foot of the fader's scale");

    const auto transformed=[&](const edit::AutomationTransform &transform,const char *label,auto &&verify) {
        const auto prepared=edit::prepareAutomationTransform(*store,2,transform,rate,label);
        check(prepared.ok && !prepared.requests.empty(),"a transform on a Volume lane prepares");
        if(!prepared.ok || prepared.requests.empty())return;
        const auto committed=OpJournal(*store).commit(prepared.requests);
        check(committed.ok,"a transform on a Volume lane commits");
        if(!committed.ok)return;
        const auto knots=decoded(*store,0);
        verify(knots,played(knots));
        check(History(*store).undo().ok && rows(*store)==before,"one Undo restores the Volume lane");
    };
    const auto knotAt=[&](std::span<const SpliceKnot> knots,std::int64_t tick) {
        for(const auto &knot:knots)if(knot.point.time==tick)return knot.point.value;
        throw std::runtime_error("transformed knot missing");
    };

    // The reviewer's case: values transformed over the first half only. The
    // slice used to be fitted from -150 dB to +449.87 dB and played from the
    // floor, reaching +8.33 dB just before a knot at about -59 dB.
    transformed({0,quarter,0,quarter,edit::AutomationValueTransform{-70.,6.,-70.,0.,-70.,6.}},"Skew Automation",
        [&](std::span<const SpliceKnot> knots,const engine::AutomationLaneProgram &compiled) {
            const auto knot=knotAt(knots,quarter);
            bool bounded=true;
            for(const auto &k:knots)
                if(k.slice)bounded=bounded && k.slice->sourceFirst<=6 && k.slice->sourceLast<=6;
            check(bounded,"a value transform on a Volume lane never fits a slice above the lane");
            check(close(engine::valueAt(compiled,at(quarter)-1),knot,0.01) &&
                      close(engine::valueAt(compiled,at(quarter)),knot,1e-9), // Apple clang fuses multiply-adds: equal to rounding
                  "the transformed curve reaches its knot without a jump");
            check(close(engine::valueAt(compiled,at(quarter/2)),engine::valueAt(originalProgram,at(quarter/2)),1e-9),
                  "a transform that leaves both knots alone plays the floor-aware bend unchanged");
        });
    // Skew both corners: the bend from the floor is kept between new knot values.
    transformed({0,quarter,0,quarter,edit::AutomationValueTransform{-70.,6.,-70.,6.,-70.,-3.}},"Skew Automation",
        [&](std::span<const SpliceKnot> knots,const engine::AutomationLaneProgram &compiled) {
            const auto knot=knotAt(knots,quarter);
            check(knot<engine::valueAt(originalProgram,at(quarter)) && knotAt(knots,0)==-150,
                  "skew lowers the right knot and leaves silence at the foot");
            check(close(engine::valueAt(compiled,at(quarter)-1),knot,0.01),
                  "the skewed curve reaches its knot without a jump");
            check(close(engine::valueAt(compiled,at(quarter/2)),
                        engine::meterLevel(1.+(depthOf(knot)-1.)*u(0.25)/u(0.5)),1e-9),
                  "skew keeps the Exp bend, rising from the foot to the new knot on the fader's scale");
        });
    // Stretch only: the slices keep their source values and play from the floor.
    transformed({0,quarter,0,2*quarter,{}},"Stretch Automation",
        [&](std::span<const SpliceKnot>,const engine::AutomationLaneProgram &compiled) {
            check(close(engine::valueAt(compiled,at(quarter)),engine::valueAt(originalProgram,at(quarter/2)),1e-9) &&
                      close(engine::valueAt(compiled,at(quarter/2)),engine::valueAt(originalProgram,at(quarter/4)),1e-9),
                  "stretch on a Volume lane plays the floor-aware curve at the same phase");
        });
}
// SC-513: a Volume lane is drawn on the fader's scale, so Stretch and Skew move
// its values by height on that scale, where the window's outline showed them.
void faderHeightTransforms(const std::filesystem::path &directory) {
    constexpr std::int64_t quarter=5765760;
    constexpr double rate=48000,top=6;
    auto store=project(directory/"fader-height-transform.adi");
    auto &db=store->db();
    db.exec("INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0);"
            "UPDATE automation_lanes SET value_domain='real',min_value=-150,max_value=6,default_value=0");
    auto rise=point(quarter,-24,2,2);
    rise.point.tension=0.5f;
    const auto old=std::vector{point(0,-150,1,1),rise,point(3*quarter,0,1,3),point(4*quarter,6,1,4)};
    stream(*store,old,0,4,false,false);
    const auto before=rows(*store);
    const auto played=[&](std::span<const SpliceKnot> knots) {
        auto compiled=program(knots);
        compiled.laneFloor=engine::kFaderFloorDb;
        return compiled;
    };
    const auto originalProgram=played(decoded(*store,0));
    const edit::TimeMap time(db);
    const auto at=[&](std::int64_t tick) {
        return static_cast<std::int64_t>(std::llround(time.seconds(tick)*rate));
    };
    const auto height=[&](double value){return engine::faderHeight(value,top);};
    const auto originalHeight=[&](std::int64_t sample){return height(engine::valueAt(originalProgram,sample));};
    const auto close=[](double a,double b){return std::abs(a-b)<1e-9;};
    const auto knotAt=[](std::span<const SpliceKnot> knots,std::int64_t tick) {
        for(const auto &knot:knots)if(knot.point.time==tick)return knot.point.value;
        throw std::runtime_error("transformed knot missing");
    };
    const auto transformed=[&](const edit::AutomationTransform &transform,const char *label,auto &&verify) {
        const auto prepared=edit::prepareAutomationTransform(*store,2,transform,rate,label);
        check(prepared.ok && prepared.requests.size()==1,"a transform on a Volume lane prepares one edit");
        if(!prepared.ok || prepared.requests.empty())return;
        const auto committed=OpJournal(*store).commit(prepared.requests);
        check(committed.ok,"a transform on a Volume lane commits");
        if(!committed.ok)return;
        const auto knots=decoded(*store,0);
        verify(knots,played(knots));
        check(History(*store).undo().ok && rows(*store)==before,"one Undo restores the Volume lane");
    };

    // Top dragged to half the lane's height over [0, 2 quarters]: every knot
    // keeps its place between foot and top as the lane draws it. -24 dB sits
    // at half the height; 6 dB goes to half the height, which is -24 dB.
    const auto halfTop=[&](std::span<const SpliceKnot> knots,const engine::AutomationLaneProgram &compiled) {
        check(knotAt(knots,0)==-150,"the gesture leaves silence on the foot");
        check(close(height(knotAt(knots,quarter)),.25) && close(knotAt(knots,quarter),-39),
              "a -24 dB knot at half height goes to a quarter of the lane, -39 dB on the fader's scale");
        check(close(height(knotAt(knots,2*quarter)),.5*originalHeight(at(2*quarter))),
              "the cut at the selection's end lands at half its old height");
        check(close(height(engine::valueAt(compiled,at(3*quarter/2))),.5*originalHeight(at(3*quarter/2))) &&
                  close(height(engine::valueAt(compiled,at(quarter)+1)),.5*originalHeight(at(quarter)+1)) &&
                  close(height(engine::valueAt(compiled,at(2*quarter)-1)),.5*originalHeight(at(2*quarter)-1)),
              "the trimmed Exp rise plays at half its old height, with no step at its knots");
        check(engine::valueAt(compiled,at(3*quarter))==0 && engine::valueAt(compiled,at(4*quarter))==6 &&
                  close(engine::valueAt(compiled,at(5*quarter/2)),engine::valueAt(originalProgram,at(5*quarter/2))),
              "the envelope after the selection is unchanged");
    };
    transformed({0,2*quarter,0,2*quarter,edit::AutomationValueTransform{-70.,top,0.,.5,0.,.5,true}},
                "Stretch Automation",halfTop);
    // The same edges in dB move the knots by height as well.
    const auto halfway=engine::faderHeightValue(.5,top);
    check(close(halfway,-24),"half the Volume lane's height is -24 dB");
    transformed({0,2*quarter,0,2*quarter,edit::AutomationValueTransform{-70.,top,-70.,halfway,-70.,halfway}},
                "Stretch Automation",halfTop);

    // A skew: the right top corner to half the height. The top edge runs
    // straight across the lane, so a knot's new height follows that line.
    transformed({0,2*quarter,0,2*quarter,edit::AutomationValueTransform{-70.,top,0.,1.,0.,.5,true}},
                "Skew Automation",[&](std::span<const SpliceKnot> knots,const engine::AutomationLaneProgram &compiled) {
        check(knotAt(knots,0)==-150 && close(height(knotAt(knots,quarter)),.75*.5) &&
                  close(height(knotAt(knots,2*quarter)),.5*originalHeight(at(2*quarter))),
              "skew puts each knot under the line between the dragged corner and the other");
        check(std::abs(engine::valueAt(compiled,at(quarter)+1)-knotAt(knots,quarter))<.01 &&
                  std::abs(engine::valueAt(compiled,at(2*quarter)-1)-knotAt(knots,2*quarter))<.01,
              "the skewed Exp rise leaves and reaches its knots without a step");
    });

    // A handle dragged above the lane lifts the values; those it would take
    // past the top stay at the top.
    transformed({0,2*quarter,0,2*quarter,edit::AutomationValueTransform{-70.,top,0.,2.,0.,2.,true}},
                "Stretch Automation",[&](std::span<const SpliceKnot> knots,const engine::AutomationLaneProgram &) {
        check(knotAt(knots,0)==-150 && knotAt(knots,quarter)==top,
              "a top handle at twice the lane's height lifts -24 dB to the top and leaves silence alone");
    });
    // SPEC §6.3.3: the foot is drawn and played from -70 dB, but a point written at the fader's bottom
    // stop stores silence. A handle dragged to the foot, or past it, takes every knot it moves there to
    // silence (-150 dB), as the fader writes it; given as heights or as dB edges alike. (A top handle under
    // its own bottom one is refused, so the second drag takes both under the foot.)
    for(const auto &toFoot:{edit::AutomationValueTransform{-70.,top,0.,0.,0.,0.,true},
                            edit::AutomationValueTransform{-70.,top,-.5,-.5,-.5,-.5,true},
                            edit::AutomationValueTransform{-70.,top,-70.,-70.,-70.,-70.}})
        transformed({0,2*quarter,0,2*quarter,toFoot},"Stretch Automation",
                    [&](std::span<const SpliceKnot> knots,const engine::AutomationLaneProgram &) {
            check(knotAt(knots,0)==-150 && knotAt(knots,quarter)==-150,
                  "a top handle at the foot, or below it, writes a moved knot as silence (-150 dB), not -70 dB");
        });
    // Fader heights are for a fader's lane only.
    db.exec("UPDATE automation_lanes SET value_domain='normalized',min_value=0,max_value=1");
    const auto refused=edit::prepareAutomationTransform(*store,2,
        {0,2*quarter,0,2*quarter,edit::AutomationValueTransform{0.,1.,0.,.5,0.,.5,true}},rate);
    check(!refused.ok && refused.requests.empty(),"a transform by fader height refuses a lane that is not a fader's");
}
// SC-513: a selection that starts inside a curved segment of a Volume lane
// trims it to a slice. The lane plays a slice between two heights in meter
// depth, so a transform refits the slice there: just after the selection's
// edge the engine plays the edge's knot, and the slice plays the transformed
// curve. A fit no pair of stored values can play keeps the segment's shape
// between its two knots.
void faderSliceRefit(const std::filesystem::path &directory) {
    constexpr std::int64_t quarter=5765760;
    constexpr double rate=48000,top=6;
    const auto height=[&](double value){return engine::faderHeight(value,top);};
    // The splice keeps the old envelope up to a selection's edge and starts
    // the transformed one there, so an edge holds two knots: the transformed
    // one is the later knot at a start and the earlier one at an end.
    const auto knotAt=[](std::span<const SpliceKnot> knots,std::int64_t tick,bool start) -> const SpliceKnot & {
        const SpliceKnot *found=nullptr;
        for(const auto &knot:knots)
            if(knot.point.time==tick && (start || !found))found=&knot;
        if(!found)throw std::runtime_error("transformed knot missing");
        return *found;
    };
    int file=0;
    for(const double foot:{-60.,-150.}) {
        auto store=project(directory/("fader-slice-refit-"+std::to_string(file++)+".adi"));
        auto &db=store->db();
        db.exec("INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0);"
                "UPDATE automation_lanes SET value_domain='real',min_value=-150,max_value=6,default_value=0");
        auto rise=point(0,foot,2,1);
        rise.point.tension=0.5f;
        const auto old=std::vector{rise,point(4*quarter,0,1,2),point(5*quarter,-12,1,3)};
        stream(*store,old,0,4,false,false);
        const auto before=rows(*store);
        const auto played=[](std::span<const SpliceKnot> knots) {
            auto compiled=program(knots);
            compiled.laneFloor=engine::kFaderFloorDb;
            return compiled;
        };
        const auto originalProgram=played(decoded(*store,0));
        const edit::TimeMap time(db);
        const auto at=[&](std::int64_t tick) {
            return static_cast<std::int64_t>(std::llround(time.seconds(tick)*rate));
        };
        const auto transformed=[&](const edit::AutomationTransform &transform,auto &&verify) {
            const auto prepared=edit::prepareAutomationTransform(*store,2,transform,rate,"Stretch Automation");
            check(prepared.ok && prepared.requests.size()==1,"a stretch over a trimmed Volume rise prepares one edit");
            if(!prepared.ok || prepared.requests.empty())return;
            const auto committed=OpJournal(*store).commit(prepared.requests);
            check(committed.ok,"a stretch over a trimmed Volume rise commits");
            if(!committed.ok)return;
            const auto knots=decoded(*store,0);
            verify(knots,played(knots));
            check(History(*store).undo().ok && rows(*store)==before,"one Undo restores the trimmed Volume rise");
        };

        // The selection starts a quarter of the way into the Exp rise and ends
        // on its 0 dB knot. Each handle moves every height inside it to
        // low + (high - low) * height, the slice's interior included.
        for(const auto &edges:{std::pair{0.,.5},std::pair{.5,1.},std::pair{.25,.75}}) {
            // Named copies: Clang 14 lambdas cannot capture structured bindings.
            const double low=edges.first,high=edges.second;
            transformed({quarter,4*quarter,quarter,4*quarter,edit::AutomationValueTransform{-70.,top,low,high,low,high,true}},
                        [&](std::span<const SpliceKnot> knots,const engine::AutomationLaneProgram &compiled) {
                const auto &edge=knotAt(knots,quarter,true);
                const auto expected=[&](std::int64_t sample) {
                    return low+(high-low)*height(engine::valueAt(originalProgram,sample));
                };
                check(edge.slice.has_value() && std::abs(height(edge.point.value)-expected(at(quarter)))<1e-9,
                      "the selection's edge is a knot at its transformed height and keeps a slice");
                check(std::abs(engine::valueAt(compiled,at(quarter)+1)-edge.point.value)<1e-3,
                      "just after the selection's edge the engine plays the edge's knot, with no step");
                bool follows=true;
                for(const auto sample:{at(quarter)+1,at(3*quarter/2),at(2*quarter),at(3*quarter),at(4*quarter)-1})
                    follows=follows && std::abs(height(engine::valueAt(compiled,sample))-expected(sample))<1e-9;
                check(follows,"the trimmed rise plays the transformed curve on the fader's scale");
                check(std::abs(engine::valueAt(compiled,at(4*quarter)-1)-knotAt(knots,4*quarter,false).point.value)<1e-2,
                      "the trimmed rise reaches its transformed 0 dB knot without a step");
                check(std::abs(engine::valueAt(compiled,at(quarter)-1)-engine::valueAt(originalProgram,at(quarter)-1))<1e-9 &&
                          engine::valueAt(compiled,at(9*quarter/2))==engine::valueAt(originalProgram,at(9*quarter/2)),
                      "the envelope outside the selection is unchanged");
            });
        }

        // The selection ends half way up the rise and its top handle is
        // dragged to twice the lane's height. The fitted slice would need a
        // depth above the lane's top, which no stored value plays, so the
        // segment keeps its shape between its two knots.
        transformed({0,2*quarter,0,2*quarter,edit::AutomationValueTransform{-70.,top,0.,2.,0.,2.,true}},
                    [&](std::span<const SpliceKnot> knots,const engine::AutomationLaneProgram &compiled) {
            const auto &start=knotAt(knots,0,true);
            const auto &edge=knotAt(knots,2*quarter,false);
            check(start.point.value==foot && !start.slice,"an unplayable fit leaves the rise without a slice");
            check(std::abs(height(edge.point.value)-2*height(engine::valueAt(originalProgram,at(2*quarter))))<1e-9,
                  "the cut at the selection's end lands at twice its height");
            check(std::abs(engine::valueAt(compiled,at(2*quarter)-1)-edge.point.value)<1e-2,
                  "the rise reaches its transformed cut without a step");
            const auto from=engine::meterDepth(foot),to=engine::meterDepth(edge.point.value);
            bool shaped=true;
            double previous=-std::numeric_limits<double>::infinity();
            for(const auto tick:{quarter/4,quarter/2,quarter,3*quarter/2,2*quarter-quarter/8}) {
                const auto x=static_cast<double>(at(tick))/static_cast<double>(at(2*quarter));
                const auto value=engine::valueAt(compiled,at(tick));
                shaped=shaped && value>previous && value<=edge.point.value &&
                    std::abs(value-engine::meterLevel(engine::curveValue(from,to,x,2,0.5f)))<1e-9;
                previous=value;
            }
            check(shaped,"the rise keeps its Exp shape between the foot and the cut, inside the lane");
        });
    }
}
// SC-513: a Volume lane plays a slice whose source values share a meter depth
// (the quiet range under -60 dB) in dB, from the -70 dB floor in place of
// silence (SPEC §6.3.3). A transform that leaves the slice's knots where they
// are refits it in dB, so the trimmed bend plays as it did before.
void quietSliceRefit(const std::filesystem::path &directory) {
    constexpr std::int64_t quarter=5765760;
    constexpr double rate=48000,top=6;
    auto store=project(directory/"quiet-slice-refit.adi");
    auto &db=store->db();
    db.exec("INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0);"
            "UPDATE automation_lanes SET value_domain='real',min_value=-150,max_value=6,default_value=0");
    auto rise=point(0,-150,2,1);
    rise.point.tension=0.5f;
    const auto old=std::vector{rise,point(4*quarter,-62,1,2),point(5*quarter,0,1,3),point(6*quarter,-12,1,4)};
    stream(*store,old,0,4,false,false);
    const auto before=rows(*store);
    const auto played=[](std::span<const SpliceKnot> knots) {
        auto compiled=program(knots);
        compiled.laneFloor=engine::kFaderFloorDb;
        return compiled;
    };
    const auto originalProgram=played(decoded(*store,0));
    const edit::TimeMap time(db);
    const auto at=[&](std::int64_t tick) {
        return static_cast<std::int64_t>(std::llround(time.seconds(tick)*rate));
    };
    check(engine::valueAt(originalProgram,at(2*quarter))>engine::kFaderFloorDb &&
              engine::valueAt(originalProgram,at(2*quarter))<-60,
          "quiet fixture: the Exp rise from silence to -62 dB plays above the floor, under the last mark");
    const auto knotAt=[](std::span<const SpliceKnot> knots,std::int64_t tick,bool start) -> const SpliceKnot & {
        const SpliceKnot *found=nullptr;
        for(const auto &knot:knots)
            if(knot.point.time==tick && (start || !found))found=&knot;
        if(!found)throw std::runtime_error("transformed knot missing");
        return *found;
    };
    // The top handle dragged to half the lane's height moves the 0 dB knot
    // and leaves every knot at the foot where it is.
    const auto transformed=[&](std::int64_t begin,std::int64_t end,std::int64_t sliced,
                               const std::vector<std::int64_t> &inside,bool lowers) {
        const auto prepared=edit::prepareAutomationTransform(*store,2,
            {begin,end,begin,end,edit::AutomationValueTransform{-70.,top,0.,.5,0.,.5,true}},rate,"Stretch Automation");
        check(prepared.ok && prepared.requests.size()==1,"a stretch over a trimmed quiet rise prepares one edit");
        if(!prepared.ok || prepared.requests.empty())return;
        const auto committed=OpJournal(*store).commit(prepared.requests);
        check(committed.ok,"a stretch over a trimmed quiet rise commits");
        if(!committed.ok)return;
        const auto knots=decoded(*store,0);
        const auto compiled=played(knots);
        check(!lowers || knotAt(knots,5*quarter,false).point.value<0,"the top handle lowers the 0 dB knot");
        check(knotAt(knots,sliced,true).slice.has_value(),"the trimmed quiet rise keeps its slice");
        bool kept=true;
        for(const auto tick:inside)
            kept=kept && std::abs(engine::valueAt(compiled,at(tick))-engine::valueAt(originalProgram,at(tick)))<1e-9;
        check(kept,"a trimmed quiet rise whose knots stay at the foot plays its bend unchanged");
        check(History(*store).undo().ok && rows(*store)==before,"one Undo restores the trimmed quiet rise");
    };
    // The selection starts a quarter of the way into the rise: its edge knot
    // and the -62 dB knot share the bottom height.
    transformed(quarter,5*quarter,quarter,{quarter+quarter/8,2*quarter,3*quarter,4*quarter-quarter/8},true);
    // The selection ends part way up the rise: the slice runs from silence,
    // played from the floor, to the cut.
    transformed(0,2*quarter+quarter/2,0,{quarter/8,quarter/2,quarter,2*quarter},false);
}
// A refit at one depth is held to the lane's range, as the refit between two depths is (Gemini's review of
// e12c75af6). A selection ends a quarter of the way into an Exp rise from a stored quiet -100 dB, and both
// handles go to the foot: the -100 dB knot stays where it is and the cut goes to silence. Both are under the
// meter's last mark, so the trimmed bend would play in dB, and fitting it there needs a source value far
// below silence. No stored value plays that, so the segment keeps its shape between its two knots, and no
// slice is written outside [min_value, max_value].
void quietSliceBounds(const std::filesystem::path &directory) {
    constexpr std::int64_t quarter=5765760;
    constexpr double rate=48000,top=6;
    auto store=project(directory/"quiet-slice-bounds.adi");
    auto &db=store->db();
    db.exec("INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0);"
            "UPDATE automation_lanes SET value_domain='real',min_value=-150,max_value=6,default_value=0");
    auto rise=point(0,-100,2,1);
    rise.point.tension=0.5f;
    const auto old=std::vector{rise,point(4*quarter,-20,1,2),point(5*quarter,0,1,3)};
    stream(*store,old,0,4,false,false);
    const auto before=rows(*store);
    const auto prepared=edit::prepareAutomationTransform(*store,2,
        {0,quarter,0,quarter,edit::AutomationValueTransform{-70.,top,0.,0.,0.,0.,true}},rate,"Stretch Automation");
    check(prepared.ok && prepared.requests.size()==1,"a stretch to the foot over a trimmed quiet rise prepares one edit");
    if(!prepared.ok || prepared.requests.empty())return;
    check(OpJournal(*store).commit(prepared.requests).ok,"a stretch to the foot over a trimmed quiet rise commits");
    const auto knots=decoded(*store,0);
    bool first=false,cut=false,inside=true;
    for(const auto &knot:knots) {
        first=first || (knot.point.time==0 && knot.point.value==-100);
        cut=cut || (knot.point.time==quarter && knot.point.value==-150);
        if(knot.slice)
            inside=inside && knot.slice->sourceFirst>=-150 && knot.slice->sourceFirst<=6 &&
                   knot.slice->sourceLast>=-150 && knot.slice->sourceLast<=6;
    }
    check(first && cut,"the quiet knot stays at -100 dB and the cut goes to silence");
    check(inside,"no slice is stored outside the lane's range: an unplayable quiet fit keeps the segment's shape");
    check(History(*store).undo().ok && rows(*store)==before,"one Undo restores the trimmed quiet rise");
}
// SC-518: a breakpoint cut into a trimmed curve on a Volume lane. The left piece keeps the segment's
// range row and the new knot's piece takes a new one, each with its part of the curve, so every sample
// plays as before; the other points keep their IDs, the knot takes a fresh one, and one Undo restores all.
void cutKnots(const std::filesystem::path &directory) {
    auto store = project(directory / "cut-knot.adi", 1);
    constexpr std::int64_t second = 1000000000;
    const auto old = std::vector{point(0, 0.1, 3, 5), point(3 * second / 10, 0.9, 1, 9),
                                 point(6 * second / 10, 0.4, 1, 2)};
    stream(*store, old, 1);
    store->db().exec("INSERT INTO automation_segment_ranges(id,data_id,record_index,progress_begin,progress_end,"
                     "source_first,source_last) VALUES(11,4,0,0.1,0.9,0.0,1.0)");
    const auto before = rows(*store);
    const auto original = decoded(*store, 1);
    const auto at = second / 10;
    const auto packet = prepareEnvelopeKnot(*store, 2, at, 48000);
    if (!packet.ok)
        std::printf("cut diagnostic %s\n", packet.error.c_str());
    check(packet.ok && packet.requests.size() == 1 && packet.requests.front().label == "Add Breakpoint" &&
              OpJournal(*store).commit(packet.requests).ok,
          "a knot cut into a segment is one sealed Add Breakpoint edit");
    const auto output = decoded(*store, 1);
    const bool placed = output.size() == 4 && output[1].point.time == at && output[1].point.curve == 3 &&
                        output[1].point.tension == 0.6f && output[1].point.point_id != 5 &&
                        output[1].point.point_id != 9 && output[1].point.point_id != 2 &&
                        output[0].point.point_id == 5 && output[2].point.point_id == 9 &&
                        output[3].point.point_id == 2 && output[0].slice && output[1].slice &&
                        output[0].slice->begin == 0.1 && output[1].slice->end == 0.9 &&
                        output[0].slice->end == output[1].slice->begin;
    check(placed, "the knot takes the segment's curve and a fresh ID, and each piece keeps its part of the range");
    SQLite::Statement ranges(store->db(),
                             "SELECT id FROM automation_segment_ranges WHERE data_id=4 ORDER BY record_index");
    std::vector<std::int64_t> ids;
    while (ranges.executeStep())
        ids.push_back(ranges.getColumn(0).getInt64());
    check(ids.size() == 2 && ids[0] == 11 && ids[1] != 11, "the left piece keeps its range row, the right one is new");
    bool same = placed;
    if (placed) {
        auto was = program(original), now = program(output);
        was.laneFloor = now.laneFloor = engine::kFaderFloorDb;
        for (std::int64_t sample = 0; sample < 48000; ++sample)
            same = same && std::abs(engine::valueAt(was, sample) - engine::valueAt(now, sample)) < 3e-12;
    }
    check(same, "with the knot cut in, the Volume lane plays every sample as before");
    check(!prepareEnvelopeKnot(*store, 2, at, 48000).ok && !prepareEnvelopeKnot(*store, 2, 0, 48000).ok &&
              !prepareEnvelopeKnot(*store, 2, 7 * second / 10, 48000).ok,
          "no knot is cut onto a breakpoint or past the last one");
    check(History(*store).undo().ok && detail::sameSqlValue(rows(*store), before),
          "one Undo restores the segment, its range row and every ID");
}
void filterSlicePromotion(const std::filesystem::path &directory) {
    auto store = project(directory / "filter-slice-promote.adi", 1);
    auto &db = store->db();
    db.exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) "
            "VALUES(1,'internal','org.adidaw.builtin.auto-filter','Auto Filter','effect');"
            "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Auto Filter');"
            "UPDATE automation_lanes SET owner_kind='device',owner_id=1,param_ref='1',"
            "value_domain='normalized',default_value=0.0,min_value=0.0,max_value=1.0 WHERE id=2");
    stream(*store, std::vector{point(0, 1.0, 1, 1), point(300000000, 1.0, 1, 2)}, 1);
    const auto before = rows(*store);
    std::vector<NativeSpliceKnot> incoming{point(75000000, 0.0, 2, 0), point(225000000, 0.4, 1, 0)};
    incoming.at(0).slice = engine::CurveSlice{0.0, 0.5, 0.0, 1.0};
    const auto prepared = prepareEnvelopeSplice(*store, 2, 75000000, 225000000, incoming, 48000,
                                                kSplicePointBudget, "Paste Automation", std::nullopt,
                                                std::nullopt, true);
    const auto committed = prepared.ok ? OpJournal(*store).commit(prepared.requests) : CommitResult{};
    check(prepared.ok && committed.ok, "splice trimmed Auto Filter slice referencing Low + High");
    if (committed.ok) {
        const auto output = decoded(*store, 1);
        const double sourceLast =
            db.execAndGet("SELECT source_last FROM automation_segment_ranges WHERE data_id=4").getDouble();
        check(filter_scale::expanded(db, 2) && std::abs(sourceLast - 1.0) < 1e-12 &&
                  !output.empty() && std::abs(output.front().point.value - 0.9) < 1e-12,
              "a slice referencing Low + High promotes the lane instead of writing source_last > 1");
        const bool undone = History(*store).undo().ok;
        check(undone && !filter_scale::expanded(db, 2) && detail::sameSqlValue(rows(*store), before),
              "undoing slice-triggered Auto Filter promotion restores the 10-step lane");
    }

    // Twin sites in automation_clipboard.cpp: pasteAutomationTime and stageFilterClip
    // must likewise promote on a trimmed curve slice whose range references Low + High,
    // without letting filter_scale::promote double-rescale the pasted 11-step clip bytes.
    auto srcStore = project(directory / "filter-slice-source.adi", 1);
    auto &srcDb = srcStore->db();
    srcDb.exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) "
               "VALUES(1,'internal','org.adidaw.builtin.auto-filter','Auto Filter','effect');"
               "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
               "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Auto Filter');"
               "UPDATE automation_lanes SET owner_kind='device',owner_id=1,param_ref='1',"
               "value_domain='normalized',default_value=0.0,min_value=0.0,max_value=1.0 WHERE id=2;"
               "INSERT INTO extensions(id,ns,key,scope_kind,scope_id,criticality,min_reader) "
               "VALUES(50,'org.adidaw.builtin.auto-filter','type_11','automation_lane',2,'essential',0)");
    stream(*srcStore, std::vector{point(0, 0.0, 2, 1), point(300000000, 0.4, 1, 2)}, 1, 4, false);
    srcDb.exec("INSERT INTO automation_segment_ranges(id,data_id,clip_id,record_index,progress_begin,progress_end,source_first,source_last) "
               "VALUES(5,4,NULL,0,0.0,0.5,0.0,1.0)");
    const auto copiedTime = edit::copyAutomationTime(*srcStore, edit::TimeMap(srcDb), 0, 5765760, 0, 300000000, 48000);
    {
        edit::RowEdits pasteRows(db);
        clip_edit::CopyIds pasteIds(db);
        edit::pasteAutomationTime(*store, pasteRows, pasteIds, copiedTime, 0, 5765760, 0, 300000000, 48000);
        OpRequest pasteReq;
        pasteReq.opType = "arranger.splice";
        pasteReq.payload = {{"id", 0}, {"changes", pasteRows.changes()}};
        const auto pasteCommitted = OpJournal(*store).commit(pasteReq);
        const double pasteSourceLast = pasteCommitted.ok
            ? db.execAndGet("SELECT source_last FROM automation_segment_ranges WHERE data_id=4").getDouble()
            : -1.0;
        check(pasteCommitted.ok && filter_scale::expanded(db, 2) && std::abs(pasteSourceLast - 1.0) < 1e-12,
              "pasteAutomationTime promotes on a slice referencing Low + High instead of writing source_last > 1");
        if (pasteCommitted.ok) {
            const bool undonePaste = History(*store).undo().ok;
            check(undonePaste && !filter_scale::expanded(db, 2) && detail::sameSqlValue(rows(*store), before),
                  "undoing pasteAutomationTime promotion restores the 10-step lane");
        }
    }
    {
        // Copy on the eleven-step scale, then paste after the same lane
        // has returned to ten steps and its default has changed.
        db.exec("UPDATE automation_lanes SET default_value=1.0 WHERE id=2");
        edit::RowEdits pasteRows(db);
        clip_edit::CopyIds pasteIds(db);
        edit::pasteAutomationTime(*store, pasteRows, pasteIds, copiedTime, 0, 5765760, 0, 300000000, 48000);
        OpRequest req;
        req.opType = "arranger.splice";
        req.payload = {{"id", 0}, {"changes", pasteRows.changes()}};
        const auto result = OpJournal(*store).commit(req);
        check(result.ok && filter_scale::expanded(db, 2) &&
              std::abs(db.execAndGet("SELECT default_value FROM automation_lanes WHERE id=2").getDouble() - 0.9) < 1e-12 &&
              db.execAndGet("SELECT source_last FROM automation_segment_ranges WHERE data_id=4").getDouble() == 1.0,
              "Paste Time promotes the changed default once and preserves the eleven-step segment endpoint");
        check(result.ok && History(*store).undo().ok && !filter_scale::expanded(db, 2) &&
              db.execAndGet("SELECT default_value FROM automation_lanes WHERE id=2").getDouble() == 1.0,
              "undo preserves the default chosen after Copy Time");
        db.exec("UPDATE automation_lanes SET default_value=0.0 WHERE id=2");
    }
    stream(*srcStore, std::vector{point(0, 0.0, 2, 10), point(300000000, 0.4, 1, 11)}, 1, 6, true);
    srcDb.exec("INSERT INTO automation_segment_ranges(id,data_id,clip_id,record_index,progress_begin,progress_end,source_first,source_last) "
               "VALUES(7,6,1,0,0.0,0.5,0.0,1.0)");
    {
        OpContext srcCtx{*srcStore, srcDb};
        auto clipImg = clip_edit::captureImage(srcCtx, 1);
        edit::captureClipTargets(*srcStore, clipImg);
        clip_edit::CopyIds clipIds(db);
        auto cloned = clip_edit::cloneImage(clipImg, 10, clipIds);
        cloned["row"]["pos_ticks"] = 960;
        edit::RowEdits clipRows(db);
        clip_edit::createImage(clipRows, cloned);
        edit::stageFilterClip(*store, clipRows, clipIds, cloned, false);
        edit::stageFilterClip(*store, clipRows, clipIds, cloned, true);
        OpRequest clipReq;
        clipReq.opType = "arranger.splice";
        clipReq.payload = {{"id", 0}, {"changes", clipRows.changes()}};
        const auto clipCommitted = OpJournal(*store).commit(clipReq);
        double clipSourceLast = -1.0;
        double clipSecondValue = -1.0;
        if (clipCommitted.ok) {
            clipSourceLast = db.execAndGet("SELECT source_last FROM automation_segment_ranges WHERE clip_id=10").getDouble();
            const auto clipBytes = store->getAutomationData(2, 10);
            if (clipBytes) {
                StreamReader<AutomationPoint> clipReader(*clipBytes, FourCC::Automation);
                if (clipReader.ok() && clipReader.count() == 2)
                    clipSecondValue = clipReader.at(1)->value;
            }
        }
        const auto globalAfter = clipCommitted.ok ? decoded(*store, 1) : std::vector<SpliceKnot>{};
        check(clipCommitted.ok && filter_scale::expanded(db, 2) &&
                  std::abs(clipSourceLast - 1.0) < 1e-12 &&
                  std::abs(clipSecondValue - 0.4) < 1e-12 &&
                  !globalAfter.empty() && std::abs(globalAfter.front().point.value - 0.9) < 1e-12,
              "stageFilterClip promotes on a slice referencing Low + High and preserves untouched 11-step clip values");
        if (clipCommitted.ok) {
            const bool undoneClip = History(*store).undo().ok;
            check(undoneClip && !filter_scale::expanded(db, 2) && detail::sameSqlValue(rows(*store), before),
                  "undoing stageFilterClip promotion restores the 10-step lane");
        }
    }
}
} // namespace
int main() {
    try {
        adi::test::TempDirectory temp("automation", "splice-store");
        curves(temp.path());
        exactBoundaries(temp.path());
        rangeTransforms(temp.path());
        faderFloorTransforms(temp.path());
        faderHeightTransforms(temp.path());
        faderSliceRefit(temp.path());
        quietSliceRefit(temp.path());
        quietSliceBounds(temp.path());
        pasteWork(temp.path());
        stagedSplices(temp.path());
        guards(temp.path());
        failuresAndAbsence(temp.path());
        layouts(temp.path());
        additionalAdmission(temp.path());
        identities(temp.path());
        simplifiedEnvelopes(temp.path());
        simplifiedMixedHeldRuns(temp.path());
        cutKnots(temp.path());
        filterSlicePromotion(temp.path());
    } catch (const std::exception &error) {
        ++failures;
        std::printf("EXCEPTION %s\n", error.what());
    }
    std::printf("automation_splice_store: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
