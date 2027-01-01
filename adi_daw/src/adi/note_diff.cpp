// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/note_diff.hpp"
#include "adi/row_ids.hpp"
#include "adi/note_diff_ops.hpp"
#include "adi/note_overlap_detail.hpp"
#include "adi/note_stream_detail.hpp"
#include "adi/edit_rows.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <list>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>

namespace adi::notes {
namespace {
struct Read {
    std::optional<SQLite::Transaction> transaction;
    explicit Read(SQLite::Database& db) {
        if(sqlite3_get_autocommit(db.getHandle())!=0)transaction.emplace(db,SQLite::TransactionBehavior::DEFERRED);
    }
};
std::string filename(Store& store) {
    SQLite::Statement query(store.db(),"PRAGMA database_list");
    while(query.executeStep())if(query.getColumn(1).getString()=="main")return query.getColumn(2).getString();
    throw std::runtime_error("note editing needs a project connection");
}
std::int64_t integer(const Payload& value) {
    std::string error;const auto result=detail::signedValue(value,error);
    if(!result)throw std::runtime_error(error);
    return *result;
}
std::uint64_t noteId(const Payload& value) {
    std::string error;const auto result=detail::noteIdValue(value,error);
    if(!result)throw std::runtime_error(error);
    return *result;
}
bool sameSqlCell(const Payload& left,const Payload& right) {
    if(left.is_null() || right.is_null())return left.is_null() && right.is_null();
    // CBOR can decode a positive SQL INTEGER as unsigned. Both JSON integer
    // categories represent the same SQL storage class; REAL is distinct.
    if(left.is_number_integer() || right.is_number_integer())
        return left.is_number_integer() && right.is_number_integer() && integer(left)==integer(right);
    if(left.is_number_float() || right.is_number_float())
        return left.is_number_float() && right.is_number_float() && left.get<double>()==right.get<double>();
    if(left.is_string() || right.is_string())return left.is_string() && right.is_string() && left==right;
    if(left.is_binary() || right.is_binary())return left.is_binary() && right.is_binary() && left==right;
    return false;
}
bool sameSqlRow(const Payload& left,const Payload& right) {
    if(!left.is_object() || !right.is_object() || left.size()!=right.size())return false;
    for(auto item=left.begin();item!=left.end();++item)
        if(!right.contains(item.key()) || !sameSqlCell(item.value(),right.at(item.key())))return false;
    return true;
}
bool sameSqlRow(const std::optional<Payload>& left,const std::optional<Payload>& right) {
    if(!left || !right)return left.has_value()==right.has_value();
    return sameSqlRow(*left,*right);
}
bool sameSqlRows(const std::vector<Payload>& left,const std::vector<Payload>& right) {
    if(left.size()!=right.size())return false;
    for(std::size_t index=0;index<left.size();++index)if(!sameSqlRow(left[index],right[index]))return false;
    return true;
}
void closed(const Payload& value,std::initializer_list<std::string_view> required,
            std::initializer_list<std::string_view> optional={}) {
    if(!value.is_object())throw std::runtime_error("note packet must be an object");
    for(const auto field:required)if(!value.contains(std::string(field)))throw std::runtime_error("missing note packet field: "+std::string(field));
    for(auto item=value.begin();item!=value.end();++item) {
        if(std::find(required.begin(),required.end(),item.key())==required.end() &&
           std::find(optional.begin(),optional.end(),item.key())==optional.end())
            throw std::runtime_error("unknown note packet field: "+item.key());
    }
}
void noSqlNan(const Payload& row) {
    if(!row.is_object())throw std::runtime_error("captured SQL row must be an object");
    for(const auto& cell:row)if(cell.is_number_float() && std::isnan(cell.get<double>()))
        throw std::runtime_error("captured SQL REAL NaN would change storage type to NULL");
}
Payload blob(std::span<const std::byte> bytes) {
    std::vector<std::uint8_t> result;result.reserve(bytes.size());
    for(const auto byte:bytes)result.push_back(std::to_integer<std::uint8_t>(byte));
    return Payload::binary(std::move(result));
}
std::vector<std::byte> blobBytes(const Payload& value) {
    if(!value.is_binary())throw std::runtime_error("captured ANOT data must be a typed SQLite BLOB");
    const auto& raw=value.get_binary();
    if(raw.size()>static_cast<std::size_t>(std::numeric_limits<int>::max()))throw std::runtime_error("ANOT exceeds SQLite BLOB size");
    std::vector<std::byte> result;result.reserve(raw.size());
    for(const auto byte:raw)result.push_back(static_cast<std::byte>(byte));
    return result;
}
std::vector<std::byte> nativeEmpty() {
    std::string error;auto result=detail::encodeNotes(detail::emptyNotes(),error);
    if(!result)throw std::runtime_error(error);
    return std::move(*result);
}
NoteValues recordValues(const Record& record) {
    std::string error;auto result=values(record,error);
    if(!result)throw std::runtime_error(error);
    return *result;
}
Record parseRecord(const Payload& packet) {
    std::string error;auto result=detail::parseRecordPacket(packet,error);
    if(!result)throw std::runtime_error(error);
    return std::move(*result);
}
Payload clipRow(SQLite::Database& db,std::int64_t clip) {
    const auto row=adi::detail::captureRow(db,"clips","id",clip);
    if(!row || row->at("kind")!="midi")throw std::runtime_error("note editing needs an existing MIDI clip");
    return *row;
}
std::optional<Payload> canonicalRow(SQLite::Database& db,std::int64_t clip) {
    SQLite::Statement query(db,"SELECT * FROM event_streams WHERE clip_id=? AND stream_kind='notes' AND channel IS NULL AND controller IS NULL ORDER BY id");
    query.bind(1,clip);if(!query.executeStep())return std::nullopt;
    auto result=adi::detail::captureQueryRow(query);
    if(query.executeStep())throw std::runtime_error("MIDI clip has multiple canonical notes streams");
    return result;
}
std::vector<Payload> expressions(SQLite::Database& db,std::int64_t clip) {
    std::vector<Payload> result;SQLite::Statement query(db,"SELECT * FROM note_expression WHERE clip_id=? ORDER BY id");
    query.bind(1,clip);while(query.executeStep())result.push_back(adi::detail::captureQueryRow(query));
    return result;
}
detail::CapturedNotes capture(SQLite::Database& db,std::int64_t clip) {
    detail::CapturedNotes result;result.clipRow=clipRow(db,clip);result.streamRow=canonicalRow(db,clip);
    result.expressionRows=expressions(db,clip);
    if(db.tableExists("note_variations")) {
        SQLite::Statement query(db,"SELECT note_id FROM note_variations WHERE clip_id=?");
        query.bind(1,clip);
        while(query.executeStep())result.variationNoteIds.insert(detail::expressionNoteId(query.getColumn(0).getInt64()));
    }
    return result;
}
Payload captureCreationRow(SQLite::Database& db, std::int64_t clip, std::int64_t id) {
    if (adi::detail::captureRow(db, "event_streams", "id", id))
        throw std::runtime_error("new notes stream identity is occupied");
    return edit::defaultRow(db, "event_streams", {{"id", id}, {"clip_id", clip},
        {"stream_kind", "notes"}, {"channel", nullptr}, {"controller", nullptr},
        {"data", blob(nativeEmpty())}});
}
detail::SnapshotData snapshot(detail::CapturedNotes captured) {
    auto value=detail::makeSnapshot(std::move(captured));
    if(!value.ok)throw std::runtime_error(value.error);
    const auto* data=detail::SnapshotAccess::get(value);
    if(!data)throw std::runtime_error("note capture is unavailable");
    return *data;
}
void canonical(const Payload& row,std::int64_t clip) {
    noSqlNan(row);
    if(!row.is_object() || integer(row.at("clip_id"))!=clip || row.at("stream_kind")!="notes" ||
       !row.at("channel").is_null() || !row.at("controller").is_null())
        throw std::runtime_error("captured stream is not this clip's canonical notes row");
    (void)integer(row.at("id"));
}
std::set<std::uint64_t> identities(const std::optional<Payload>& row,std::int64_t clip,
                                   std::map<std::uint64_t,int>* velocities) {
    std::set<std::uint64_t> result;if(!row)return result;
    canonical(*row,clip);std::string error;auto stream=detail::decodeNotes(blobBytes(row->at("data")),error);
    if(!stream)throw std::runtime_error(error);
    for (const auto& record : stream->records) {
        const auto note = recordValues(record);
        result.insert(note.id);
        if (velocities) velocities->emplace(note.id,note.velocity);
    }
    return result;
}
std::vector<Payload> selectedExpressions(const std::vector<Payload>& rows,std::uint64_t id) {
    std::vector<Payload> result;const auto sqlId=detail::expressionSqlId(id);
    for(const auto& row:rows)if(integer(row.at("note_id"))==sqlId)result.push_back(row);
    return result;
}
using ExpressionIndex=std::map<std::uint64_t,std::vector<Payload>>;
ExpressionIndex indexExpressions(const std::vector<Payload>& rows) {
    ExpressionIndex result;
    for(const auto& row:rows)result[detail::expressionNoteId(integer(row.at("note_id")))].push_back(row);
    return result;
}
const std::vector<Payload>& expressionRows(const ExpressionIndex& index,std::uint64_t id) {
    static const std::vector<Payload> empty;
    const auto found=index.find(id);return found==index.end()?empty:found->second;
}
std::vector<Payload> orderedRows(const Payload& rows) {
    if(!rows.is_array())throw std::runtime_error("expression set must be an array");
    std::map<std::int64_t,Payload> ordered;
    for(const auto& row:rows) {
        if(!row.is_object() || !ordered.emplace(integer(row.at("id")),row).second)
            throw std::runtime_error("expression set contains duplicate or invalid row identities");
    }
    std::vector<Payload> result;result.reserve(ordered.size());
    for(auto& [id,row]:ordered){(void)id;result.push_back(std::move(row));}
    return result;
}
struct RowPair {std::optional<Payload> before,after;};
struct Plan {
    std::int64_t clip=0;
    RowPair stream;
    std::vector<RowPair> expressions;
    std::vector<RowPair> variations;
    std::optional<std::set<std::uint64_t>> batchIds;
};
Plan forwardSequence(OpContext&,const detail::SnapshotData&,const Payload&);
Payload rowChanges(const Plan& plan) {
    Payload changes=Payload::array();
    auto add=[&](const char* table,const RowPair& pair) {
        if(pair.before==pair.after)return;
        const auto& row=pair.before?*pair.before:*pair.after;
        changes.push_back({{"table",table},{"id",integer(row.at("id"))},
            {"before",pair.before.value_or(Payload(nullptr))},{"after",pair.after.value_or(Payload(nullptr))}});
    };
    add("event_streams",plan.stream);for(const auto& pair:plan.expressions)add("note_expression",pair);
    for(const auto& pair:plan.variations)add("note_variations",pair);
    return changes;
}
void validatePlan(OpContext& context,const Plan& plan) {
    const auto changes=rowChanges(plan);if(changes.empty())return;
    std::string error;if(!edit::validateRows(context,{{"changes",changes}},error))throw std::runtime_error(error);
}
void applyPlan(OpContext& context,const Plan& plan) {
    const auto changes=rowChanges(plan);if(changes.empty())return;
    // Keep the complete owner set, including unrelated orphan identities.
    // Checking only rows named in the diff would miss trigger-created rows.
    std::map<std::int64_t,Payload> expectedExpressions;
    for(auto& row:expressions(context.db,plan.clip))expectedExpressions.emplace(integer(row.at("id")),std::move(row));
    for(const auto& pair:plan.expressions) {
        if(pair.before)expectedExpressions.erase(integer(pair.before->at("id")));
        if(pair.after)expectedExpressions.emplace(integer(pair.after->at("id")),*pair.after);
    }
    if(changes.size()>static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()))
        throw std::runtime_error("note row change count exceeds SQLite accounting range");
    const auto writtenBefore=sqlite3_total_changes64(context.db.getHandle());
    if(writtenBefore<0)throw std::runtime_error("SQLite change counter is outside its supported range");
    std::string error;if(!edit::applyRows(context,{{"changes",changes}},error))throw std::runtime_error(error);
    const auto writtenAfter=sqlite3_total_changes64(context.db.getHandle());
    if(writtenAfter<writtenBefore || writtenAfter-writtenBefore!=static_cast<std::int64_t>(changes.size()))
        throw std::runtime_error("SQL performed extra or missing note row writes");
    // SQL affinity and triggers must not turn literal captured values into a
    // different after-image. Check the actual storage classes before the
    // caller's journal/history transaction can commit; never repair by writing
    // the stream a second time.
    for(const auto& change:changes) {
        const auto actual=adi::detail::captureRow(context.db,change.at("table").get<std::string>(),"id",integer(change.at("id")));
        const auto expected=change.at("after").is_null()?std::optional<Payload>{}:std::optional<Payload>{change.at("after")};
        if(!sameSqlRow(actual,expected))throw std::runtime_error("SQL storage coercion or trigger changed the captured note after-image");
    }
    if(!sameSqlRow(canonicalRow(context.db,plan.clip),plan.stream.after))
        throw std::runtime_error("trigger changed the canonical notes stream after application");
    std::vector<Payload> expected;expected.reserve(expectedExpressions.size());
    for(auto& [id,row]:expectedExpressions){(void)id;expected.push_back(std::move(row));}
    if(!sameSqlRows(expressions(context.db,plan.clip),expected))
        throw std::runtime_error("trigger changed the complete clip expression set after application");
}
std::optional<Payload> variationRow(SQLite::Database& db, std::int64_t clip, std::uint64_t id) {
    SQLite::Statement st(db, "SELECT * FROM note_variations WHERE clip_id=? AND note_id=?");
    st.bind(1, clip);
    st.bind(2, detail::expressionSqlId(id));
    if (st.executeStep()) return ::adi::detail::captureQueryRow(st);
    return {};
}
std::optional<Payload> atVelocity(Payload row, int velocity) {
    const auto deviation = integer(row.at("deviation"));
    row["deviation"] = std::clamp<std::int64_t>(deviation,1-velocity,127-velocity);
    if (row.at("deviation") == 0 && row.at("group_id").is_null()) return {};
    return row;
}
void planVariations(SQLite::Database& db, Plan& plan, const Diff& effects,
                    const std::set<std::uint64_t>* deletedBefore = nullptr) {
    if (!db.tableExists("note_variations")) return;
    // Use the gesture's final velocity for both scalar edits and composed note diffs.
    for (const auto& change : effects.changed) {
        const auto next = recordValues(change.newRecord);
        if (deletedBefore && deletedBefore->contains(next.id)) continue;
        if (next.velocity == recordValues(change.oldRecord).velocity) continue;
        auto prior = variationRow(db,plan.clip,next.id);
        if (!prior) continue;
        auto adjusted = atVelocity(*prior,next.velocity);
        if (prior != adjusted) plan.variations.push_back({std::move(prior),std::move(adjusted)});
    }
    std::set<std::uint64_t> erased;
    for (const auto& record : effects.removed) {
        const auto id = recordValues(record).id;
        erased.insert(id);
        if (auto row = variationRow(db, plan.clip, id))
            plan.variations.push_back({std::move(row), std::nullopt});
    }
    if (deletedBefore)
        for (const auto id : *deletedBefore)
            if (!erased.contains(id))
                if (auto row = variationRow(db, plan.clip, id))
                    plan.variations.push_back({std::move(row), std::nullopt});
    for (const auto& record : effects.added)
        if (variationRow(db, plan.clip, recordValues(record).id))
            throw std::runtime_error("new note identity already owns an orphan variation");
}
Plan fromStreamPlan(OpContext& context,const detail::SnapshotData& captured,
                    const detail::StreamPlan& planned,bool historicalScalar=false) {
    if(!planned.ok)throw std::runtime_error(planned.error);
    Plan result;result.clip=captured.clip;result.stream.before=captured.captured.streamRow;
    result.stream.after=result.stream.before;
    const auto expressionIndex=indexExpressions(captured.captured.expressionRows);
    for(const auto& added:planned.effects.added) {
        if(!historicalScalar && !expressionRows(expressionIndex,recordValues(added).id).empty())
            throw std::runtime_error("new note identity already owns orphan expression rows");
    }
    if(!planned.changed)return result;
    if(!result.stream.after) {
        if(!captured.captured.creationRow)throw std::runtime_error("new notes stream needs an explicitly captured creation row");
        result.stream.after=captured.captured.creationRow;
    }
    (*result.stream.after)["data"]=blob(planned.bytes);
    if(!historicalScalar) {
        planVariations(context.db,result,planned.effects);
        for(const auto& removed:planned.effects.removed)
            for(const auto& row:expressionRows(expressionIndex,recordValues(removed).id))result.expressions.push_back({row,std::nullopt});
    }
    validatePlan(context,result);return result;
}
Plan fromDiff(OpContext& context,const detail::SnapshotData& captured,const Diff& diff,bool historicalScalar=false) {
    return fromStreamPlan(context,captured,detail::planRecords(captured.baseline,diff),historicalScalar);
}
Diff overlapIntent(const Payload& packet) {
    closed(packet,{"added","removed","changed"});
    for(const char* field:{"added","removed","changed"})
        if(!packet.at(field).is_array())throw std::runtime_error("overlap intent sections must be arrays");
    Diff result;
    for(const auto& record:packet.at("added"))result.added.push_back(parseRecord(record));
    for(const auto& record:packet.at("removed"))result.removed.push_back(parseRecord(record));
    for(const auto& change:packet.at("changed")) {
        closed(change,{"old","new"});
        result.changed.push_back({parseRecord(change.at("old")),parseRecord(change.at("new"))});
    }
    return result;
}
void overlapExpressionGuards(const Payload& guards,const Diff& effects,const ExpressionIndex& expressionsByNote) {
    if(!guards.is_array())throw std::runtime_error("overlap expression guards must be an array");
    std::set<std::uint64_t> expected;
    for(const auto& change:effects.changed)expected.insert(recordValues(change.oldRecord).id);
    std::set<std::uint64_t> seen;
    for(const auto& guard:guards) {
        closed(guard,{"note_id","rows"});const auto id=noteId(guard.at("note_id"));
        if(!seen.insert(id).second)throw std::runtime_error("duplicate overlap expression guard identity");
        if(!expected.contains(id))throw std::runtime_error("extra overlap expression guard identity");
        if(!sameSqlRows(orderedRows(guard.at("rows")),expressionRows(expressionsByNote,id)))
            throw std::runtime_error("retained note expression set changed after overlap preparation");
    }
    if(seen!=expected)throw std::runtime_error("missing overlap expression guard identity");
}
Plan forwardPlan(OpContext& context,const Payload& packet) {
    closed(packet,{"clip","stream_id","from","added","removed","changed"},{"create","overlap","_sequence"});
    const auto clip=integer(packet.at("clip")),streamId=integer(packet.at("stream_id"));
    if(!packet.at("from").is_string())throw std::runtime_error("note diff from must be a text hash or absent");
    auto captured=capture(context.db,clip);
    if(captured.streamRow) {
        if(packet.contains("create"))throw std::runtime_error("existing notes stream cannot carry create");
        if(integer(captured.streamRow->at("id"))!=streamId)throw std::runtime_error("canonical notes stream identity changed");
    } else {
        if(packet.at("from")!="absent" || !packet.contains("create") || !packet.at("create").is_object())
            throw std::runtime_error("absent notes stream needs captured create and from=absent");
        const auto& create=packet.at("create");canonical(create,clip);
        if(integer(create.at("id"))!=streamId)throw std::runtime_error("captured creation stream identity differs");
        if(adi::detail::captureRow(context.db,"event_streams","id",streamId))throw std::runtime_error("captured creation stream ID is occupied");
        if(blobBytes(create.at("data"))!=nativeEmpty())throw std::runtime_error("captured creation baseline is not native empty ANOT");
        captured.creationRow=create;
        // Validate complete SQL column shape even for a submitted empty diff;
        // this is validation only, never a second default evaluation or write.
        Plan creation;creation.clip=clip;creation.stream.after=create;validatePlan(context,creation);
    }
    auto value=snapshot(std::move(captured));
    if(packet.at("from")!=value.from)throw std::runtime_error("notes stream bytes changed after capture");
    if(packet.contains("_sequence")) return forwardSequence(context,value,packet);
    Diff diff;
    const auto expressionIndex=indexExpressions(value.captured.expressionRows);
    for(const char* field:{"added","removed","changed"})if(!packet.at(field).is_array())throw std::runtime_error("note diff sections must be arrays");
    for(const auto& added:packet.at("added"))diff.added.push_back(parseRecord(added));
    for(const auto& removed:packet.at("removed")) {
        closed(removed,{"record","expressions"});auto record=parseRecord(removed.at("record"));
        if(!sameSqlRows(orderedRows(removed.at("expressions")),expressionRows(expressionIndex,recordValues(record).id)))
            throw std::runtime_error("removed note expression set changed after capture");
        diff.removed.push_back(std::move(record));
    }
    for(const auto& changed:packet.at("changed")) {
        closed(changed,{"old","new"});diff.changed.push_back({parseRecord(changed.at("old")),parseRecord(changed.at("new"))});
    }
    if(!packet.contains("overlap"))return fromDiff(context,value,diff);
    const auto& overlap=packet.at("overlap");closed(overlap,{"version","intent","expression_guards"});
    if(integer(overlap.at("version"))!=static_cast<std::int64_t>(noteOverlapVersion))
        throw std::runtime_error("unsupported note overlap version");
    // The resolver validates the whole requested intent before composition,
    // including changes later superseded by an induced removal. The outer
    // packet is only ordered here: full byte equality with the computed result
    // proves its complete mutation, without encoding another final stream.
    const auto resolved=detail::resolveOverlap(value.baseline,overlapIntent(overlap.at("intent")));
    if(!resolved.ok())throw std::runtime_error(resolved.error);
    std::string error;const auto ordered=detail::orderOverlapDiff(value.baseline,diff,error);
    if(!ordered)throw std::runtime_error(error);
    if(*ordered!=resolved.stream.effects)throw std::runtime_error("note overlap effective diff contradicts its intent");
    overlapExpressionGuards(overlap.at("expression_guards"),resolved.stream.effects,expressionIndex);
    return fromStreamPlan(context,value,resolved.stream);
}
Payload inverseCapture(const Plan& plan) {
    Payload stream=nullptr,expression=Payload::array();
    if(plan.stream.before!=plan.stream.after || !plan.variations.empty() || (plan.batchIds && (plan.stream.before || plan.stream.after)))stream={{"before",plan.stream.after.value_or(Payload(nullptr))},{"after",plan.stream.before.value_or(Payload(nullptr))}};
    for(const auto& pair:plan.expressions)if(pair.before!=pair.after)
        expression.push_back({{"before",pair.after.value_or(Payload(nullptr))},{"after",pair.before.value_or(Payload(nullptr))}});
    Payload capture={{"version",plan.batchIds?2:1},{"stream",std::move(stream)},
                     {"expressions",std::move(expression)}};
    if(plan.batchIds) capture["note_ids"]=*plan.batchIds;
    for (const auto& pair : plan.variations)
        capture["variations"].push_back({{"before", pair.after.value_or(Payload(nullptr))},
                                         {"after", pair.before.value_or(Payload(nullptr))}});
    return {{"clip",plan.clip},{"note_capture",std::move(capture)}};
}
std::optional<Payload> optionalRow(const Payload& value) {
    if(value.is_null())return std::nullopt;
    if(!value.is_object())throw std::runtime_error("captured row must be an object or null");
    noSqlNan(value);
    return value;
}
RowPair parsePair(const Payload& packet) {
    closed(packet,{"before","after"});RowPair result{optionalRow(packet.at("before")),optionalRow(packet.at("after"))};
    if(!result.before && !result.after)throw std::runtime_error("captured row pair has no row");
    if(result.before && result.after && integer(result.before->at("id"))!=integer(result.after->at("id")))
        throw std::runtime_error("captured row identity changes");
    return result;
}
Plan restorePlan(OpContext& context,const Payload& packet) {
    closed(packet,{"clip","note_capture"});Plan result;result.clip=integer(packet.at("clip"));
    (void)clipRow(context.db,result.clip);
    const auto& captureValue=packet.at("note_capture");
    const auto version=integer(captureValue.at("version"));
    if (version==2) {
        closed(captureValue,{"version","stream","expressions","note_ids"},{"variations"});
        if(!context.replay || context.replay->opType!="note.applyDiff")
            throw std::runtime_error("batch capture requires an ordered note replay");
        const auto& ids=captureValue.at("note_ids");
        if(!ids.is_array()) throw std::runtime_error("batch capture note identities must be an array");
        result.batchIds.emplace();
        for(const auto& id:ids)
            if(!result.batchIds->insert(noteId(id)).second)
                throw std::runtime_error("duplicate batch capture note identity");
    } else {
        closed(captureValue,{"version","stream","expressions"},{"variations"});
        if(version!=1)throw std::runtime_error("unsupported note capture version");
    }
    if(!captureValue.at("expressions").is_array())throw std::runtime_error("captured expression changes must be an array");
    if(captureValue.at("stream").is_null()) {
        if(captureValue.contains("variations") || !captureValue.at("expressions").empty() ||
           (result.batchIds && !result.batchIds->empty()))
            throw std::runtime_error("expression changes require a captured stream identity transition");
        return result;
    }
    result.stream=parsePair(captureValue.at("stream"));
    if(!sameSqlRow(result.stream.before,canonicalRow(context.db,result.clip)))throw std::runtime_error("captured current notes row changed");
    const bool velocityDiff = captureValue.contains("variations") && context.replay &&
                              context.replay->opType == "note.applyDiff";
    std::map<std::uint64_t,int> beforeVelocity, afterVelocity;
    const auto beforeIds = identities(result.stream.before,result.clip,velocityDiff ? &beforeVelocity : nullptr);
    const auto afterIds = identities(result.stream.after,result.clip,velocityDiff ? &afterVelocity : nullptr);
    if(result.stream.before && result.stream.after) {
        auto before=*result.stream.before,after=*result.stream.after;before.erase("data");after.erase("data");
        if(!sameSqlRow(before,after))throw std::runtime_error("note capture changes stream metadata");
    }
    std::set<std::uint64_t> removed,added,affected;
    std::set_difference(beforeIds.begin(),beforeIds.end(),afterIds.begin(),afterIds.end(),std::inserter(removed,removed.end()));
    std::set_difference(afterIds.begin(),afterIds.end(),beforeIds.begin(),beforeIds.end(),std::inserter(added,added.end()));
    affected=removed;affected.insert(added.begin(),added.end());
    if (result.batchIds) {
        if (!std::includes(result.batchIds->begin(),result.batchIds->end(),affected.begin(),affected.end()))
            throw std::runtime_error("batch capture omits a changed stream identity");
        affected=*result.batchIds;
    }
    std::map<std::int64_t,RowPair> ordered;
    std::map<std::uint64_t,std::vector<Payload>> expected;
    for(const auto& item:captureValue.at("expressions")) {
        auto pair=parsePair(item);
        if(pair.before && pair.after)throw std::runtime_error("note capture cannot rewrite an existing expression curve");
        const auto& row=pair.before?*pair.before:*pair.after;
        if(integer(row.at("clip_id"))!=result.clip)throw std::runtime_error("captured expression belongs to another clip");
        const auto id=detail::expressionNoteId(integer(row.at("note_id")));
        const bool retained=result.batchIds && affected.contains(id) &&
                            beforeIds.contains(id) && afterIds.contains(id);
        if(!retained && (pair.before?!removed.contains(id):!added.contains(id)))
            throw std::runtime_error("captured expression identity is not added or removed by its stream");
        if(!ordered.emplace(integer(row.at("id")),pair).second)throw std::runtime_error("duplicate captured expression row identity");
    }
    for(auto& [id,pair]:ordered) {
        (void)id;
        if(pair.before)expected[detail::expressionNoteId(integer(pair.before->at("note_id")))].push_back(*pair.before);
        result.expressions.push_back(std::move(pair));
    }
    if (captureValue.contains("variations")) {
        const auto& changes = captureValue.at("variations");
        if (!changes.is_array() || !context.replay || !context.db.tableExists("note_variations"))
            throw std::runtime_error("invalid note variation capture");
        std::set<std::uint64_t> seen;
        for (const auto& change : changes) {
            auto pair = parsePair(change);
            const auto& row = pair.before ? *pair.before : *pair.after;
            const auto id = detail::expressionNoteId(integer(row.at("note_id")));
            const bool retained = beforeIds.contains(id) && afterIds.contains(id);
            bool edit = retained && context.replay->opType == "note.setVariation";
            if (retained && result.batchIds && result.batchIds->contains(id) &&
                (context.replay->asInverse ? (!pair.before && pair.after) : (pair.before && !pair.after)))
                edit = true;
            if (!edit && retained && velocityDiff && beforeVelocity.at(id) != afterVelocity.at(id)) {
                // A retained note in a diff can change only by the exact forward clamp.
                const bool undo = context.replay->asInverse;
                const auto& oldRow = undo ? pair.after : pair.before;
                const auto& newRow = undo ? pair.before : pair.after;
                const auto velocity = undo ? beforeVelocity.at(id) : afterVelocity.at(id);
                edit = oldRow && sameSqlRow(atVelocity(*oldRow,velocity),newRow);
            }
            if (!seen.insert(id).second || integer(row.at("clip_id")) != result.clip ||
                (pair.after && (pair.after->at("clip_id") != row.at("clip_id") ||
                                pair.after->at("note_id") != row.at("note_id"))) ||
                (!edit && ((pair.before && !removed.contains(id)) || (pair.after && !added.contains(id)))) ||
                !sameSqlRow(variationRow(context.db,result.clip,id),pair.before))
                throw std::runtime_error("captured variation does not match its note");
            result.variations.push_back(std::move(pair));
        }
    }
    const auto currentExpressions=indexExpressions(expressions(context.db,result.clip));
    for(const auto id:affected)if(!sameSqlRows(expressionRows(currentExpressions,id),expected[id]))
        throw std::runtime_error("captured expression set changed, including an expected empty set");
    validatePlan(context,result);return result;
}
enum class Legacy { Insert, Delete, Move, Resize, Velocity, Mute };
bool samePlan(const Plan& left,const Plan& right) {
    if(left.clip!=right.clip || left.batchIds!=right.batchIds)return false;
    if(left.batchIds && (!sameSqlRow(left.stream.before,right.stream.before) ||
                        !sameSqlRow(left.stream.after,right.stream.after)))return false;
    using Key=std::pair<std::string,std::int64_t>;
    auto indexed=[](const Plan& plan) {
        std::map<Key,RowPair> result;
        for(const auto& change:rowChanges(plan))result.emplace(Key{change.at("table").get<std::string>(),integer(change.at("id"))},
            RowPair{optionalRow(change.at("before")),optionalRow(change.at("after"))});
        return result;
    };
    const auto a=indexed(left),b=indexed(right);if(a.size()!=b.size())return false;
    for(const auto& [key,pair]:a) {
        const auto found=b.find(key);
        if(found==b.end() || !sameSqlRow(pair.before,found->second.before) || !sameSqlRow(pair.after,found->second.after))return false;
    }
    return true;
}
std::optional<Plan> capturedForwardPlan(OpContext& context,const Payload& packet,std::string_view expected,bool requireCapture) {
    if(!context.replay || context.replay->asInverse)return std::nullopt;
    const auto& replay=*context.replay;
    if(replay.opType!=expected)throw std::runtime_error("note replay opcode and handler disagree");
    if(!replay.hasInverse)throw std::runtime_error("note replay requires its recorded inverse");
    std::string error;auto inverse=decodeFromLog(replay.inverse,error);
    if(!inverse)throw std::runtime_error("cannot decode recorded note inverse: "+error);
    if(!inverse->contains("note_capture")) {
        if(requireCapture)throw std::runtime_error("note diff replay requires its recorded capture inverse");
        return std::nullopt;
    }
    closed(*inverse,{"clip","note_capture"});
    if(integer(inverse->at("clip"))!=integer(packet.at("clip")))throw std::runtime_error("recorded note capture belongs to a different clip");
    auto& captureValue=(*inverse)["note_capture"];closed(captureValue,{"version","stream","expressions"},{"note_ids","variations"});
    if(!captureValue.at("stream").is_null()) {
        (void)parsePair(captureValue.at("stream"));
        std::swap(captureValue["stream"]["before"],captureValue["stream"]["after"]);
    }
    if(!captureValue.at("expressions").is_array())throw std::runtime_error("captured expression changes must be an array");
    for(auto& pair:captureValue["expressions"]) {
        (void)parsePair(pair);std::swap(pair["before"],pair["after"]);
    }
    if (captureValue.contains("variations"))
        for (auto& pair : captureValue["variations"]) {
            (void)parsePair(pair);
            std::swap(pair["before"],pair["after"]);
        }
    return restorePlan(context,*inverse);
}
std::optional<Plan> capturedReplayPlan(OpContext& context,const Payload& packet,Legacy action) {
    if(action==Legacy::Velocity)return std::nullopt;
    const std::string_view expected=action==Legacy::Insert?"note.insert":action==Legacy::Delete?"note.delete":
        action==Legacy::Move?"note.move":"note.resize";
    return capturedForwardPlan(context,packet,expected,false);
}
Plan checkedForwardPlan(OpContext& context,const Payload& packet) {
    const auto expected=capturedForwardPlan(context,packet,"note.applyDiff",true);
    auto planned=forwardPlan(context,packet);
    if(expected && !samePlan(planned,*expected))throw std::runtime_error("stored note diff contradicts its captured inverse");
    return planned;
}
Payload nativeCreation(SQLite::Database& db,std::int64_t clip,bool historicalScalar) {
    const std::set<std::string> native{"id","clip_id","stream_kind","channel","controller","data"};
    std::set<std::string> actual;SQLite::Statement columns(db,"SELECT name,hidden FROM pragma_table_xinfo('event_streams')");
    while(columns.executeStep()) {
        if(columns.getColumn(1).getInt()!=0)throw std::runtime_error("legacy first note insert needs native columns; use prepared note.applyDiff creation");
        actual.insert(columns.getColumn(0).getString());
    }
    if(actual!=native)throw std::runtime_error("legacy first note insert needs native columns; use prepared note.applyDiff creation");
    std::int64_t id;
    if(historicalScalar) {
        // Compatibility only: old scalar replay used MAX+1, including zero
        // or negative IDs when only negative keys existed. Its capture is literal.
        SQLite::Statement ids(db,"SELECT MAX(id) FROM event_streams");ids.executeStep();
        const auto stored=ids.getColumn(0).isNull()?std::int64_t{0}:ids.getColumn(0).getInt64();
        if(stored==std::numeric_limits<std::int64_t>::max())throw std::runtime_error("notes stream IDs are exhausted");
        id=stored+1;
    } else {
        RowIds ids(db);id=ids.next("event_streams");
    }
    return {{"id",id},{"clip_id",clip},{"stream_kind","notes"},{"channel",nullptr},{"controller",nullptr},{"data",blob(nativeEmpty())}};
}
int smallInteger(const Payload& value) {
    const auto parsed=integer(value);
    if(parsed<std::numeric_limits<int>::min() || parsed>std::numeric_limits<int>::max())throw std::runtime_error("note field exceeds checked integer range");
    return static_cast<int>(parsed);
}
void checkLegacyFields(const Payload& packet,Legacy action) {
    switch (action) {
        case Legacy::Insert:
            closed(packet,{"clip","note","start","dur","key"},{"vel","velOff","chan","prob","cents"});
            break;
        case Legacy::Delete:
            closed(packet,{"clip","note"});
            break;
        case Legacy::Move:
            closed(packet,{"clip","note","start","key"});
            break;
        case Legacy::Resize:
            closed(packet,{"clip","note","dur"});
            break;
        case Legacy::Velocity:
            closed(packet,{"clip","note","vel"});
            break;
        case Legacy::Mute:
            closed(packet,{"clip","note","muted"});
            if (!packet.at("muted").is_boolean()) throw std::runtime_error("note muted flag must be boolean");
            break;
    }
}
Record newLegacyRecord(const Payload& packet,std::uint64_t id) {
    NoteValues fields;
    fields.id=id;
    fields.start=integer(packet.at("start"));
    fields.duration=integer(packet.at("dur"));
    fields.key=smallInteger(packet.at("key"));
    fields.velocity=packet.contains("vel")?smallInteger(packet.at("vel")):100;
    fields.releaseVelocity=packet.contains("velOff")?smallInteger(packet.at("velOff")):64;
    fields.channel=packet.contains("chan")?smallInteger(packet.at("chan")):0;
    fields.probability=packet.contains("prob")?smallInteger(packet.at("prob")):10000;
    if (packet.contains("cents")) {
        if (!packet.at("cents").is_number()) throw std::runtime_error("note cents must be numeric");
        fields.cents=packet.at("cents").get<double>();
    }
    std::string error;
    auto result=makeRecord(fields,{},error);
    if (!result) throw std::runtime_error(error);
    return std::move(*result);
}
Record editLegacyRecord(const Record& original,NoteValues fields,const Payload& packet,Legacy action) {
    switch (action) {
        case Legacy::Move:
            fields.start=integer(packet.at("start"));
            fields.key=smallInteger(packet.at("key"));
            break;
        case Legacy::Resize:
            fields.duration=integer(packet.at("dur"));
            break;
        case Legacy::Velocity:
            fields.velocity=smallInteger(packet.at("vel"));
            break;
        case Legacy::Mute:
            if (packet.at("muted").get<bool>()) fields.flags|=NoteFlags::Muted;
            else fields.flags&=~static_cast<std::uint32_t>(NoteFlags::Muted);
            break;
        case Legacy::Insert:
        case Legacy::Delete:
            throw std::runtime_error("membership edits cannot replace a note record");
    }
    std::string error;
    auto result=withValues(original,fields,error);
    if (!result) throw std::runtime_error(error);
    return std::move(*result);
}
std::optional<Legacy> scalarNoteAction(std::string_view type) {
    if (type=="note.insert") return Legacy::Insert;
    if (type=="note.delete") return Legacy::Delete;
    if (type=="note.move") return Legacy::Move;
    if (type=="note.resize") return Legacy::Resize;
    if (type=="note.setVelocity") return Legacy::Velocity;
    if (type=="note.setMute") return Legacy::Mute;
    return {};
}

class OrderedRecords {
public:
    explicit OrderedRecords(const detail::Stream& stream)
        : sorted_((detail::streamFlags(stream)&StreamFlags::SortedByTime)!=0),
          stride_(detail::recordStride(stream)),
          maxCount_(std::min<std::size_t>(StreamReader<NoteRecord>::kMaxRecordsAtOnce,
              (static_cast<std::size_t>(std::numeric_limits<int>::max())-stream.header.size()-
               stream.trailer.size())/stride_)) {
        for (const auto& record : stream.records) insert(record);
    }
    [[nodiscard]] const Record& at(std::uint64_t id) const {
        const auto found=locations_.find(id);
        if (found==locations_.end()) throw std::runtime_error("no such note");
        return *found->second.record;
    }
    void insert(Record record) {
        const auto value=recordValues(record);
        if (record.bytes.size()!=stride_)
            throw std::runtime_error("new note record does not match the target stream stride");
        if (locations_.contains(value.id)) throw std::runtime_error("added note ID already exists");
        if (locations_.size()>=maxCount_) throw std::runtime_error("note batch exceeds the supported note count");
        const auto tick=sorted_?value.start:0;
        auto& bucket=buckets_[tick];
        bucket.push_back(std::move(record));
        locations_.emplace(value.id,Location{tick,std::prev(bucket.end())});
    }
    void remove(std::uint64_t id) {
        const auto location=locations_.find(id);
        if (location==locations_.end()) throw std::runtime_error("no such note");
        const auto bucket=buckets_.find(location->second.tick);
        bucket->second.erase(location->second.record);
        if (bucket->second.empty()) buckets_.erase(bucket);
        locations_.erase(location);
    }
    void replace(std::uint64_t id,Record record) {
        auto& location=locations_.at(id);
        const auto tick=sorted_?recordValues(record).start:0;
        *location.record=std::move(record);
        if (tick==location.tick) return;
        const auto old=buckets_.find(location.tick);
        auto& destination=buckets_[tick];
        // Scalar Move stably sorts the previous stream. A note from an
        // earlier bucket precedes current ties at the new tick.
        auto adjacent=tick>location.tick?destination.begin():destination.end();
        destination.splice(adjacent,old->second,location.record);
        if (old->second.empty()) buckets_.erase(old);
        location.tick=tick;
    }
    [[nodiscard]] std::vector<Record> finish() {
        std::vector<Record> result;
        result.reserve(locations_.size());
        for (auto& entry:buckets_)
            for (auto& record:entry.second)
                result.push_back(std::move(record));
        return result;
    }
private:
    using Bucket=std::list<Record>;
    struct Location {std::int64_t tick;Bucket::iterator record;};
    bool sorted_;
    std::size_t stride_,maxCount_;
    std::map<std::int64_t,Bucket> buckets_;
    std::map<std::uint64_t,Location> locations_;
};

struct SequenceResult {
    Plan rows;
    Diff effects;
    std::set<std::uint64_t> deletedBeforeIds;
};
SequenceResult planSequence(const detail::SnapshotData& data,const Payload& steps) {
    if (!steps.is_array()) throw std::runtime_error("note batch steps must be an array");
    OrderedRecords records(data.baseline);
    SequenceResult result;
    auto& plan=result.rows;
    plan.clip=data.clip;
    plan.stream.before=data.captured.streamRow;
    plan.stream.after=plan.stream.before;
    plan.batchIds.emplace();
    const auto existingExpressions=indexExpressions(data.captured.expressionRows);
    std::set<std::uint64_t> initialIds;
    for (const auto& record:data.baseline.records) initialIds.insert(recordValues(record).id);
    std::set<std::uint64_t> erasedExpressions;
    bool createdStream=false;
    for (const auto& step:steps) {
        closed(step,{"op","payload"});
        const auto& operation=step.at("op").get_ref<const std::string&>();
        const auto action=scalarNoteAction(operation);
        if (!action) throw std::runtime_error("unsupported note operation in batch: "+operation);
        const auto& packet=step.at("payload");
        checkLegacyFields(packet,*action);
        if (integer(packet.at("clip"))!=data.clip)
            throw std::runtime_error("one note batch must address one captured MIDI clip");
        const auto id=noteId(packet.at("note"));
        if (action==Legacy::Insert) {
            if (!expressionRows(existingExpressions,id).empty() && !erasedExpressions.contains(id))
                throw std::runtime_error("new note identity already owns orphan expression rows");
            if (!plan.stream.before && !data.captured.creationRow)
                throw std::runtime_error("new notes stream needs an explicitly captured creation row");
            records.insert(newLegacyRecord(packet,id));
            plan.batchIds->insert(id);
            createdStream=!plan.stream.before;
        } else if (action==Legacy::Delete) {
            records.remove(id);
            plan.batchIds->insert(id);
            erasedExpressions.insert(id);
            if (initialIds.contains(id)) result.deletedBeforeIds.insert(id);
        } else {
            const auto& original=records.at(id);
            records.replace(id,editLegacyRecord(original,recordValues(original),packet,*action));
        }
    }

    auto after=records.finish();
    if (createdStream || after!=data.baseline.records) {
        std::map<std::uint64_t,const Record*> beforeIds;
        for (const auto& record:data.baseline.records)
            beforeIds.emplace(recordValues(record).id,&record);
        for (const auto& record:after) {
            const auto id=recordValues(record).id;
            const auto prior=beforeIds.find(id);
            if (prior==beforeIds.end()) {
                result.effects.added.push_back(record);
            } else {
                if (*prior->second!=record) result.effects.changed.push_back({*prior->second,record});
                beforeIds.erase(prior);
            }
        }
        for (const auto& record:data.baseline.records)
            if (beforeIds.contains(recordValues(record).id))
                result.effects.removed.push_back(record);

        detail::Stream stream{data.baseline.header,std::move(after),data.baseline.trailer};
        std::string error;
        auto bytes=detail::encodeNotes(stream,error);
        if (!bytes) throw std::runtime_error(error);
        if (createdStream) plan.stream.after=data.captured.creationRow;
        (*plan.stream.after)["data"]=blob(*bytes);
    }
    for (const auto& row:data.captured.expressionRows) {
        const auto id=detail::expressionNoteId(integer(row.at("note_id")));
        if (erasedExpressions.contains(id)) plan.expressions.push_back({row,std::nullopt});
    }
    return result;
}

void checkSequenceExpressionGuards(const Payload& guards,const Plan& plan,
                                   const std::vector<Payload>& currentExpressions) {
    if (!guards.is_array()) throw std::runtime_error("note batch expression guards must be an array");
    const auto indexed=indexExpressions(currentExpressions);
    std::set<std::uint64_t> seen;
    for (const auto& entry:guards) {
        closed(entry,{"note_id","rows"});
        const auto id=noteId(entry.at("note_id"));
        if (!plan.batchIds->contains(id) || !seen.insert(id).second)
            throw std::runtime_error("unexpected or duplicate note batch expression guard");
        if (!sameSqlRows(orderedRows(entry.at("rows")),expressionRows(indexed,id)))
            throw std::runtime_error("note batch expression set changed after capture");
    }
    if (seen!=*plan.batchIds) throw std::runtime_error("missing note batch expression guard");
}

Plan forwardSequence(OpContext& context,const detail::SnapshotData& data,const Payload& packet) {
    const auto& sequence=packet.at("_sequence");
    closed(sequence,{"version","steps","expression_guards"});
    if (integer(sequence.at("version"))!=1)
        throw std::runtime_error("unsupported note batch sequence version");
    for (const char* field:{"added","removed","changed"})
        if (!packet.at(field).is_array() || !packet.at(field).empty())
            throw std::runtime_error("ordered note batches cannot mix diff sections");
    if (packet.contains("overlap")) throw std::runtime_error("ordered note batches cannot mix overlap packets");
    auto result=planSequence(data,sequence.at("steps"));
    checkSequenceExpressionGuards(sequence.at("expression_guards"),result.rows,
                                  data.captured.expressionRows);
    planVariations(context.db,result.rows,result.effects,&result.deletedBeforeIds);
    validatePlan(context,result.rows);
    return std::move(result.rows);
}

bool historicalScalarReplay(OpContext& context,const Payload& packet,Legacy action) {
    if(!context.replay)return false;
    const auto& replay=*context.replay;
    if(replay.opType!="note.insert" && replay.opType!="note.delete")return false;
    if(!replay.hasInverse)throw std::runtime_error("legacy note replay requires its recorded inverse");
    const bool inserted=replay.opType=="note.insert";
    const auto expected=(inserted!=replay.asInverse)?Legacy::Insert:Legacy::Delete;
    if(action!=expected)throw std::runtime_error("note replay operation and handler direction disagree");
    std::string error;const auto inverse=decodeFromLog(replay.inverse,error);
    if(!inverse)throw std::runtime_error("cannot decode recorded note inverse: "+error);
    if(inverse->contains("note_capture")) {
        closed(*inverse,{"clip","note_capture"});const auto& captureValue=inverse->at("note_capture");
        closed(captureValue,{"version","stream","expressions"},{"variations"});
        if(integer(inverse->at("clip"))!=integer(packet.at("clip")) || integer(captureValue.at("version"))!=1 ||
           !captureValue.at("expressions").is_array())throw std::runtime_error("recorded note capture is malformed");
        if(!captureValue.at("stream").is_null())(void)parsePair(captureValue.at("stream"));
        for(const auto& pair:captureValue.at("expressions"))(void)parsePair(pair);
        return false;
    }
    if(inserted)closed(*inverse,{"clip","note"});
    else {
        closed(*inverse,{"clip","note","start","dur","key"},{"vel","velOff","chan","prob","cents"});
        NoteValues fields;fields.id=noteId(inverse->at("note"));fields.start=integer(inverse->at("start"));
        fields.duration=integer(inverse->at("dur"));fields.key=smallInteger(inverse->at("key"));
        fields.velocity=inverse->contains("vel")?smallInteger(inverse->at("vel")):100;
        fields.releaseVelocity=inverse->contains("velOff")?smallInteger(inverse->at("velOff")):64;
        fields.channel=inverse->contains("chan")?smallInteger(inverse->at("chan")):0;
        fields.probability=inverse->contains("prob")?smallInteger(inverse->at("prob")):10000;
        if(inverse->contains("cents")) {
            if(!inverse->at("cents").is_number())throw std::runtime_error("recorded note cents must be numeric");
            fields.cents=inverse->at("cents").get<double>();
        }
        if(!makeRecord(fields,{},error))throw std::runtime_error("invalid historical note inverse: "+error);
    }
    if(integer(inverse->at("clip"))!=integer(packet.at("clip")) || noteId(inverse->at("note"))!=noteId(packet.at("note")))
        throw std::runtime_error("recorded note inverse names a different clip or note");
    if(replay.asInverse && *inverse!=packet)throw std::runtime_error("historical inverse payload differs from recorded bytes");
    return true;
}
struct LegacyPlan {Plan rows;std::optional<NoteValues> before;};
LegacyPlan legacyPlan(OpContext& context,const Payload& packet,Legacy action) {
    checkLegacyFields(packet,action);
    const auto clip=integer(packet.at("clip"));const auto id=noteId(packet.at("note"));
    const bool historicalScalar=historicalScalarReplay(context,packet,action);
    const auto expectedReplay=capturedReplayPlan(context,packet,action);
    auto captured=capture(context.db,clip);
    if(!captured.streamRow && action==Legacy::Insert) {
        if(expectedReplay && !expectedReplay->stream.before && expectedReplay->stream.after) {
            captured.creationRow=*expectedReplay->stream.after;(*captured.creationRow)["data"]=blob(nativeEmpty());
        } else captured.creationRow=nativeCreation(context.db,clip,historicalScalar);
    }
    const auto value=snapshot(std::move(captured));Diff diff;LegacyPlan result;
    if (action==Legacy::Insert) {
        diff.added.push_back(newLegacyRecord(packet,id));
    } else {
        const auto found=std::find_if(value.baseline.records.begin(),value.baseline.records.end(),
            [id](const auto& record){return recordValues(record).id==id;});
        if(found==value.baseline.records.end())throw std::runtime_error("no such note");
        result.before=recordValues(*found);
        if(action==Legacy::Delete)diff.removed.push_back(*found);
        else diff.changed.push_back({*found,editLegacyRecord(*found,*result.before,packet,action)});
    }
    result.rows=fromDiff(context,value,diff,historicalScalar);
    if(expectedReplay && !samePlan(result.rows,*expectedReplay))throw std::runtime_error("stored note forward payload contradicts its captured inverse");
    return result;
}
bool legacyApply(OpContext& context,const Payload& packet,std::string& error,Legacy action) {
    try {
        if(packet.contains("note_capture")) {
            if(action==Legacy::Velocity)throw std::runtime_error("velocity inverse remains scalar");
            applyPlan(context,restorePlan(context,packet));
        } else if (action == Legacy::Velocity && packet.contains("deviation")) {
            if (!context.replay || !context.replay->asInverse || context.replay->opType != "note.setVelocity")
                throw std::runtime_error("only velocity Undo can restore a stored deviation");
            auto scalar = packet;
            scalar.erase("deviation");
            scalar.erase("variation_id");
            auto plan = legacyPlan(context,scalar,action).rows;
            const auto id = noteId(packet.at("note"));
            const auto rowId = integer(packet.at("variation_id"));
            auto prior = variationRow(context.db,plan.clip,id);
            auto row = prior.value_or(Payload{{"id",rowId},{"clip_id",plan.clip},
                {"note_id",detail::expressionSqlId(id)},{"group_id",nullptr},{"mode",nullptr}});
            const int velocity = smallInteger(packet.at("vel"));
            const int deviation = smallInteger(packet.at("deviation"));
            if (integer(row.at("id")) != rowId || !deviation ||
                deviation < 1-velocity || deviation > 127-velocity)
                throw std::runtime_error("invalid stored velocity deviation");
            row["deviation"] = deviation;
            plan.variations = {{std::move(prior),std::move(row)}};
            applyPlan(context,plan);
        } else applyPlan(context,legacyPlan(context,packet,action).rows);
        return true;
    } catch(const std::exception& exception){error=exception.what();return false;}
}
bool legacyInverse(OpContext& context,const Payload& packet,Payload& inverse,std::string& error,Legacy action) {
    try {
        if(packet.contains("note_capture")) {
            if(action==Legacy::Velocity)throw std::runtime_error("velocity inverse remains scalar");
            inverse=inverseCapture(restorePlan(context,packet));return true;
        }
        auto plan=legacyPlan(context,packet,action);
        if (action == Legacy::Velocity) {
            // Coalescing keeps the first scalar inverse. Preserve the opening range
            // even if only a later value shortens it or removes its side row.
            const auto id = noteId(packet.at("note"));
            inverse = {{"clip",plan.rows.clip},{"note",id},{"vel",plan.before->velocity}};
            if (context.db.tableExists("note_variations")) {
                const auto row = variationRow(context.db,plan.rows.clip,id);
                if (row && row->at("deviation") != 0) {
                    inverse["variation_id"] = row->at("id");
                    inverse["deviation"] = row->at("deviation");
                }
            }
        } else inverse=inverseCapture(plan.rows);
        return true;
    } catch(const std::exception& exception){error=exception.what();return false;}
}
bool apply(OpContext& context,const Payload& packet,std::string& error) {
    try {applyPlan(context,packet.contains("note_capture")?restorePlan(context,packet):checkedForwardPlan(context,packet));return true;}
    catch(const std::exception& exception){error=exception.what();return false;}
}
bool buildInverse(OpContext& context,const Payload& packet,Payload& inverse,std::string& error) {
    try {inverse=inverseCapture(packet.contains("note_capture")?restorePlan(context,packet):checkedForwardPlan(context,packet));return true;}
    catch(const std::exception& exception){error=exception.what();return false;}
}
Plan variationPlan(OpContext& context, const Payload& packet) {
    if (packet.contains("note_capture")) return restorePlan(context,packet);
    const auto expected = capturedForwardPlan(context,packet,"note.setVariation",true);
    const auto clip = integer(packet.at("clip"));
    const auto value = snapshot(capture(context.db,clip));
    std::map<std::uint64_t,const Record*> records;
    for (const auto& record : value.baseline.records)
        records.emplace(recordValues(record).id,&record);
    RowIds ids(context.db);
    Diff diff;
    std::vector<RowPair> variations;
    const auto add = [&](const Payload& entry) {
        const bool side = entry.contains("deviation") || entry.contains("group");
        if ((!side && !entry.contains("prob")) || entry.contains("group") != entry.contains("mode"))
            throw std::runtime_error("incomplete note variation");
        const auto id = noteId(entry.at("note"));
        const auto node = records.extract(id);
        if (node.empty()) throw std::runtime_error("missing or repeated note");
        const auto* found = node.mapped();
        auto fields = recordValues(*found);
        if (entry.contains("prob") && integer(entry.at("prob")) != fields.probability) {
            fields.probability = smallInteger(entry.at("prob"));
            std::string error;
            const auto changed = withValues(*found,fields,error);
            if (!changed) throw std::runtime_error(error);
            diff.changed.push_back({*found,*changed});
        }
        if (side) {
            if (!context.db.tableExists("note_variations")) throw std::runtime_error("note variations need format 1.45");
            auto prior = variationRow(context.db,clip,id);
            Payload row = prior.value_or(Payload{{"clip_id",clip},{"note_id",detail::expressionSqlId(id)},
                                                 {"deviation",0},{"group_id",nullptr},{"mode",nullptr}});
            if (entry.contains("deviation")) {
                const int deviation = smallInteger(entry.at("deviation"));
                if (deviation < 1-fields.velocity || deviation > 127-fields.velocity)
                    throw std::runtime_error("velocity deviation endpoint outside 1 to 127");
                row["deviation"] = deviation;
            }
            if (entry.contains("group")) {
                const auto group = integer(entry.at("group"));
                const auto& mode = entry.at("mode").get_ref<const std::string&>();
                if (group < 0 || (group == 0 ? !mode.empty() : mode != "one" && mode != "all"))
                    throw std::runtime_error("invalid probability group");
                row["group_id"] = group ? Payload(group) : Payload(nullptr);
                row["mode"] = group ? Payload(mode) : Payload(nullptr);
            }
            std::optional<Payload> next;
            if (row.at("deviation") != 0 || !row.at("group_id").is_null()) {
                if (!prior) row["id"] = ids.next("note_variations");
                next = std::move(row);
            }
            if (prior != next) variations.push_back({std::move(prior),std::move(next)});
        }
    };
    // One stream rewrite and one capture for a whole selection.
    if (packet.contains("notes")) {
        closed(packet,{"clip","notes"});
        const auto& entries = packet.at("notes");
        if (!entries.is_array() || entries.empty()) throw std::runtime_error("empty note variation");
        for (const auto& entry : entries) {
            closed(entry,{"note"},{"prob","deviation","group","mode"});
            add(entry);
        }
    } else {
        closed(packet,{"clip","note"},{"prob","deviation","group","mode"});
        add(packet);
    }
    Plan result;
    if (diff.changed.empty()) {
        result.clip = clip;
        result.stream = {value.captured.streamRow,value.captured.streamRow};
    } else result = fromDiff(context,value,diff);
    result.variations = std::move(variations);
    if (expected && !samePlan(result,*expected))
        throw std::runtime_error("note variation contradicts its captured inverse");
    validatePlan(context,result);
    return result;
}
bool variationApply(OpContext& context,const Payload& packet,std::string& error) {
    try {applyPlan(context,variationPlan(context,packet));return true;}
    catch(const std::exception& exception){error=exception.what();return false;}
}
bool variationInverse(OpContext& context,const Payload& packet,Payload& inverse,std::string& error) {
    try {inverse=inverseCapture(variationPlan(context,packet));return true;}
    catch(const std::exception& exception){error=exception.what();return false;}
}
constexpr Field variationFields[]={{"clip",FieldType::Int},{.key="note",.type=FieldType::Int,.required=false,.fullUint64=true},
    {"notes",FieldType::Array,false},
    {"prob",FieldType::Int,false},{"deviation",FieldType::Int,false},
    {"group",FieldType::Int,false},{"mode",FieldType::Text,false}};
constexpr Field fields[]={{"clip",FieldType::Int},{"stream_id",FieldType::Int},{"from",FieldType::Text},
    {"added",FieldType::Array},{"removed",FieldType::Array},{"changed",FieldType::Array},{"create",FieldType::Object,false},
    {"overlap",FieldType::Object,false},{"_sequence",FieldType::Object,false}};
const OpDescriptor descriptors[]={{"note.applyDiff","Apply an explicit exact-record MIDI note diff",Scope::Edit,
    EngineImpact::Snapshot,fields,false,false,apply,buildInverse,""},
    {"note.setVariation","Edit note chance, group and velocity deviation",Scope::Edit,
     EngineImpact::Snapshot,variationFields,false,false,variationApply,variationInverse,""}};
} // namespace

Snapshot captureNotes(Store& store,std::int64_t clip,std::optional<std::int64_t> newStreamId) {
    try {
        Read read(store.db());auto result=capture(store.db(),clip);result.sourceFile=filename(store);result.head=OpJournal(store).headSeq();
        if(result.streamRow) {
            if(newStreamId && *newStreamId!=integer(result.streamRow->at("id")))throw std::runtime_error("existing canonical stream ID is authoritative");
        } else if(newStreamId) {
            result.creationRow=captureCreationRow(store.db(),clip,*newStreamId);
        }
        return detail::makeSnapshot(std::move(result));
    } catch(const std::exception& exception){Snapshot result;result.error=exception.what();return result;}
}
Snapshot captureNotesForNewClip(Store& store, std::int64_t clip, std::int64_t newStreamId) {
    try {
        auto& db = store.db();
        Read read(db);
        if (adi::detail::captureRow(db, "clips", "id", clip))
            throw std::runtime_error("new MIDI clip identity is occupied");
        detail::CapturedNotes captured;
        captured.clipRow = {{"id", clip}, {"kind", "midi"}};
        captured.creationRow = captureCreationRow(db, clip, newStreamId);
        captured.sourceFile = filename(store);
        captured.head = OpJournal(store).headSeq();
        return detail::makeSnapshot(std::move(captured));
    } catch (const std::exception& exception) {
        Snapshot result;
        result.error = exception.what();
        return result;
    }
}
PreparedDiff prepareBatch(const Snapshot& snapshot,std::span<const OpRequest> ops) {
    PreparedDiff result;
    try {
        const auto* data=detail::SnapshotAccess::get(snapshot);
        if(!snapshot.ok || !data)
            throw std::runtime_error(snapshot.error.empty()?"invalid notes snapshot":snapshot.error);
        result.sourceFile=data->captured.sourceFile;
        result.options.expectHead.emplace(data->captured.head);
        if (!ops.empty()) {
            auto steps=Payload::array();
            for (const auto& request:ops) {
                if (request.runtimeProof || request.actor!=ops.front().actor ||
                    request.actorDetail!=ops.front().actorDetail)
                    throw std::runtime_error("one note batch requires one unsealed actor");
                steps.push_back({{"op",request.opType},{"payload",request.payload}});
            }
            auto planned=planSequence(*data,steps);
            const bool erasesVariation=std::any_of(planned.deletedBeforeIds.begin(),planned.deletedBeforeIds.end(),
                [&](std::uint64_t id){return data->captured.variationNoteIds.contains(id);});
            if (planned.rows.stream.before!=planned.rows.stream.after || !planned.rows.expressions.empty() || erasesVariation) {
                const auto indexed=indexExpressions(data->captured.expressionRows);
                auto guards=Payload::array();
                for(const auto id:*planned.rows.batchIds)
                    guards.push_back({{"note_id",id},{"rows",expressionRows(indexed,id)}});
                OpRequest request;
                request.opType="note.applyDiff";
                request.label=ops.front().label.empty()?"Edit Notes":ops.front().label;
                request.actor=ops.front().actor;
                request.actorDetail=ops.front().actorDetail;
                request.selBefore=ops.front().selBefore;
                request.targetKind="clip";
                request.targetId=data->clip;
                request.payload={{"clip",data->clip},{"stream_id",data->streamId?*data->streamId:*data->creationId},
                    {"from",data->from},{"added",Payload::array()},{"removed",Payload::array()},
                    {"changed",Payload::array()},{"_sequence",{{"version",1},{"steps",std::move(steps)},
                        {"expression_guards",std::move(guards)}}}};
                if(!data->streamId) request.payload["create"]=*data->captured.creationRow;
                result.requests.push_back(std::move(request));
                result.effects=std::move(planned.effects);
            }
        }
        result.ok=true;
    } catch (const std::exception& exception) {
        result.error=exception.what();
    }
    return result;
}

std::optional<CommitResult> commitScalarGesture(Store& store, std::span<const OpRequest> operations) {
    if (operations.size() < 2) return {};
    const auto& first = operations.front();
    for (const auto& op : operations) {
        if (!scalarNoteAction(op.opType) || op.capturedTransaction || op.runtimeProof ||
            op.actor != first.actor || op.actorDetail != first.actorDetail) return {};
    }
    CommitResult result;
    try {
        struct ClipEdits {
            std::int64_t clip;
            std::vector<OpRequest> operations;
        };
        std::vector<ClipEdits> groups;
        std::map<std::int64_t, std::size_t> index;
        for (const auto& op : operations) {
            const auto clip = integer(op.payload.at("clip"));
            const auto [at, inserted] = index.try_emplace(clip, groups.size());
            if (inserted) groups.push_back({clip, {}});
            groups[at->second].operations.push_back(op);
        }
        std::vector<OpRequest> requests;
        CommitOptions options;
        {
            // Capture every clip at the same SQLite revision. The applicable
            // head and each stream hash are checked by the one journal commit.
            Read read(store.db());
            options.expectHead.emplace(OpJournal(store).headSeq());
            RowIds ids(store.db());
            requests.reserve(groups.size());
            for (const auto& group : groups) {
                auto captured = captureNotes(store, group.clip);
                if (captured.ok && !captured.hasStream())
                    captured = captureNotes(store, group.clip, ids.next("event_streams"));
                auto prepared = prepareBatch(captured, group.operations);
                if (!prepared.ok) {
                    result.error = std::move(prepared.error);
                    return result;
                }
                if (!prepared.requests.empty()) requests.push_back(std::move(prepared.requests.front()));
            }
        }
        if (requests.empty()) {
            const auto actualHead = OpJournal(store).headSeq();
            if (actualHead != *options.expectHead) {
                result.stale = true;
                result.headFound = actualHead;
                result.error = "stale: the undo head moved";
                return result;
            }
            result.ok = true;
            return result;
        }
        // The first input may have made no change. Keep the gesture's name
        // and selection on the first operation that will actually be stored.
        requests.front().label = first.label;
        requests.front().selBefore = first.selBefore;
        return OpJournal(store).commit(requests, options);
    } catch (const std::exception& error) {
        result.error = error.what();
        return result;
    }
}

CommitResult commitDiff(Store& store,const PreparedDiff& prepared,Actor actor) {
    CommitResult result;
    if(!prepared.ok){result.error=prepared.error;return result;}
    try {
        if(filename(store)!=prepared.sourceFile){result.error="project changed after note diff preparation";result.stale=true;return result;}
        if(prepared.requests.empty()) {
            // OpJournal's empty-batch fast path precedes its head guard. Keep
            // the prepared contract here without creating an empty journal op.
            Read read(store.db());const auto current=OpJournal(store).headSeq();
            if(prepared.options.expectHead && current!=*prepared.options.expectHead) {
                result.stale=true;result.headFound=current;result.error="stale: the undo head moved";return result;
            }
            result.ok=true;return result;
        }
        auto requests=prepared.requests;for(auto& request:requests)request.actor=actor;
        return OpJournal(store).commit(requests,prepared.options);
    } catch(const std::exception& exception){result.error=exception.what();return result;}
}
CommitResult commitOverlapDiff(Store& store,const PreparedOverlap& prepared,const OverlapCommitMetadata& metadata) {
    CommitResult result;
    if(!prepared.ok()) {
        result.error=prepared.error().empty()?"note overlap has not been prepared":prepared.error();return result;
    }
    try {
        const auto* backing=detail::PreparedOverlapAccess::get(prepared);
        const auto* source=backing?detail::SnapshotAccess::get(backing->source):nullptr;
        if(!backing || !source || !backing->plan.ok() || !backing->plan.stream.ok ||
           backing->requests.size()!=(backing->plan.stream.changed?std::size_t{1}:std::size_t{0}))
            throw std::runtime_error("overlap preparation has no coherent captured request");
        if(filename(store)!=source->captured.sourceFile) {
            result.error="project changed after note overlap preparation";result.stale=true;return result;
        }
        CommitOptions options;options.expectHead.emplace(source->captured.head);
        if(backing->requests.empty()) {
            // Even an empty expected head is a real guard. No-op submission
            // must not use OpJournal's unguarded empty-batch fast path.
            Read read(store.db());const auto current=OpJournal(store).headSeq();
            if(current!=source->captured.head) {
                result.stale=true;result.headFound=current;result.error="stale: the undo head moved";return result;
            }
            result.ok=true;return result;
        }
        auto requests=backing->requests;
        for(auto& request:requests) {
            request.actor=metadata.actor;request.actorDetail=metadata.actorDetail;
            if(metadata.label)request.label=*metadata.label;
            request.selBefore.reset();
        }
        requests.front().selBefore=metadata.selBefore;
        return OpJournal(store).commit(requests,options);
    } catch(const std::exception& exception){result.error=exception.what();return result;}
}
std::span<const OpDescriptor> diffOps(){return descriptors;}
bool noteInsertApply(OpContext& c,const Payload& p,std::string& e){return legacyApply(c,p,e,Legacy::Insert);}
bool noteInsertInverse(OpContext& c,const Payload& p,Payload& i,std::string& e){return legacyInverse(c,p,i,e,Legacy::Insert);}
bool noteDeleteApply(OpContext& c,const Payload& p,std::string& e){return legacyApply(c,p,e,Legacy::Delete);}
bool noteDeleteInverse(OpContext& c,const Payload& p,Payload& i,std::string& e){return legacyInverse(c,p,i,e,Legacy::Delete);}
bool noteMoveApply(OpContext& c,const Payload& p,std::string& e){return legacyApply(c,p,e,Legacy::Move);}
bool noteMoveInverse(OpContext& c,const Payload& p,Payload& i,std::string& e){return legacyInverse(c,p,i,e,Legacy::Move);}
bool noteResizeApply(OpContext& c,const Payload& p,std::string& e){return legacyApply(c,p,e,Legacy::Resize);}
bool noteResizeInverse(OpContext& c,const Payload& p,Payload& i,std::string& e){return legacyInverse(c,p,i,e,Legacy::Resize);}
bool noteVelocityApply(OpContext& c,const Payload& p,std::string& e){return legacyApply(c,p,e,Legacy::Velocity);}
bool noteVelocityInverse(OpContext& c,const Payload& p,Payload& i,std::string& e){return legacyInverse(c,p,i,e,Legacy::Velocity);}

namespace detail {
std::vector<Payload> expressionSet(const SnapshotData& snapshot,std::uint64_t id) {
    return selectedExpressions(snapshot.captured.expressionRows,id);
}
bool makeForwardRequest(const SnapshotData& snapshot,const StreamPlan& plan,OpRequest& output,std::string& error) {
    try {
        if(!plan.ok || !plan.changed)throw std::runtime_error("note request needs a changed valid stream plan");
        if(!snapshot.streamId && !snapshot.creationId)throw std::runtime_error("new notes stream needs a captured literal creation identity");
        Payload added=Payload::array(),removed=Payload::array(),changed=Payload::array();
        const auto expressionIndex=indexExpressions(snapshot.captured.expressionRows);
        for(const auto& record:plan.effects.added) {
            if(!expressionRows(expressionIndex,recordValues(record).id).empty())throw std::runtime_error("new note identity already owns orphan expression rows");
            added.push_back(recordPacket(record));
        }
        for(const auto& record:plan.effects.removed)removed.push_back({{"record",recordPacket(record)},
            {"expressions",expressionRows(expressionIndex,recordValues(record).id)}});
        for(const auto& change:plan.effects.changed)changed.push_back({{"old",recordPacket(change.oldRecord)},{"new",recordPacket(change.newRecord)}});
        OpRequest request;request.opType="note.applyDiff";request.label="Edit Notes";request.targetKind="clip";request.targetId=snapshot.clip;
        request.payload={{"clip",snapshot.clip},{"stream_id",snapshot.streamId?*snapshot.streamId:*snapshot.creationId},
            {"from",snapshot.from},{"added",std::move(added)},{"removed",std::move(removed)},{"changed",std::move(changed)}};
        if(!snapshot.streamId)request.payload["create"]=*snapshot.captured.creationRow;
        output=std::move(request);return true;
    } catch(const std::exception& exception){error=exception.what();return false;}
}
bool makeOverlapRequest(const SnapshotData& snapshot,const OverlapPlan& plan,OpRequest& output,std::string& error) {
    try {
        if(!plan.ok())throw std::runtime_error("overlap request needs a resolved valid plan");
        OpRequest request;
        if(!makeForwardRequest(snapshot,plan.stream,request,error))return false;
        Payload added=Payload::array(),removed=Payload::array(),changed=Payload::array(),guards=Payload::array();
        for(const auto& record:plan.intent.added)added.push_back(recordPacket(record));
        for(const auto& record:plan.intent.removed)removed.push_back(recordPacket(record));
        for(const auto& change:plan.intent.changed)
            changed.push_back({{"old",recordPacket(change.oldRecord)},{"new",recordPacket(change.newRecord)}});
        const auto expressionIndex=indexExpressions(snapshot.captured.expressionRows);
        std::set<std::uint64_t> guardedIds;
        for(const auto& change:plan.stream.effects.changed)guardedIds.insert(recordValues(change.oldRecord).id);
        for(const auto id:guardedIds)guards.push_back({{"note_id",id},{"rows",expressionRows(expressionIndex,id)}});
        request.payload["overlap"]={{"version",noteOverlapVersion},
            {"intent",{{"added",std::move(added)},{"removed",std::move(removed)},{"changed",std::move(changed)}}},
            {"expression_guards",std::move(guards)}};
        output=std::move(request);return true;
    } catch(const std::exception& exception){error=exception.what();return false;}
}
} // namespace detail
} // namespace adi::notes
