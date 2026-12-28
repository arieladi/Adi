// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/freeze_groups.hpp"
#include "adi/json_reader.hpp"
#include "adi/freeze_state.hpp"

#include "adi/ops.hpp"
#include "adi/engine/launch_ops.hpp"
#include "adi/op_transaction_resources_detail.hpp"
#include "adi/gesture_navigation_detail.hpp"
#include "adi/applied_batches_detail.hpp"

#include "adi/history_compaction.hpp"
#include "adi/history_roots.hpp"
#include "adi/history_content.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "adi/auto_filter_scale.hpp"
#include "adi/track_image.hpp"
#include "adi/track_audio_input.hpp"
#include "adi/track_colours.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <regex>
#include <set>
#include <stdexcept>
#include <utility>

namespace adi {

namespace {

// SC-662: New has no journal row. Carry its one random draw on the first
// logged op, outside the handler's closed schema and outside the undo step.
constexpr auto kRootColourSeed = "_rootTrackColourSeed";

bool restoreRootColours(SQLite::Database& db, int seed) {
    SQLite::Statement draw(db, "UPDATE adi_meta SET value=? WHERE key='track_colour_seed'");
    draw.bind(1, seed);
    if (draw.exec() != 1) return false;
    SQLite::Statement colour(db, "UPDATE tracks SET color=? WHERE id=?");
    for (int id = 1; id <= 5; ++id) {
        colour.bind(1, trackColourAt(seed, id - 2)); // Main -1, sources 0..3
        colour.bind(2, id);
        if (colour.exec() != 1) return false;
        colour.reset();
    }
    return true;
}

std::int64_t nowUtcMicros() {
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

bool typeMatches(FieldType t, const Payload& v) {
    switch (t) {
        case FieldType::Int:    return v.is_number_integer();
        case FieldType::Real:   return v.is_number();          // an int is a valid real
        case FieldType::Text:   return v.is_string();
        case FieldType::Bool:   return v.is_boolean();
        case FieldType::Array:  return v.is_array();
        case FieldType::Object: return v.is_object();
    }
    return false;
}

std::string_view typeName(FieldType t) {
    switch (t) {
        case FieldType::Int:    return "int";
        case FieldType::Real:   return "real";
        case FieldType::Text:   return "text";
        case FieldType::Bool:   return "bool";
        case FieldType::Array:  return "array";
        case FieldType::Object: return "object";
    }
    return "?";
}


// The Window already submits an Ungroup as parent moves, optional ordering
// writes, then deletion of the empty group. Capture every peer's destination
// on the first move so its send pruning sees the full forest. Keep all
// submitted operations and sequence IDs in the journal.
std::optional<Payload> captureUngroupPeers(SQLite::Database& db, std::span<const OpRequest> ops) {
    if (ops.size() < 3 || ops.front().opType != "track.setParent" ||
        ops[1].opType != "track.setParent" || ops.back().opType != "track.delete")
        return std::nullopt;
    const auto groupId = detail::signedInteger(ops.back().payload.at("id"));
    SQLite::Statement group(db, "SELECT parent_id FROM tracks WHERE id=? AND kind='group'");
    group.bind(1, groupId);
    if (!group.executeStep()) return std::nullopt;
    const auto parentColumn = group.getColumn(0);
    const auto parent = parentColumn.isNull() ? Payload(nullptr) : Payload(parentColumn.getInt64());

    std::set<std::int64_t> lifted;
    Payload companions = Payload::array();
    std::size_t next = 0;
    for (; next + 1 < ops.size() && ops[next].opType == "track.setParent"; ++next) {
        const auto& op = ops[next];
        const auto& payload = op.payload;
        if (op.runtimeProof || payload.contains("companions") || payload.contains("groupedSends"))
            return std::nullopt;
        const auto id = detail::signedInteger(payload.at("id"));
        const auto destination = payload.contains("parent") ? payload.at("parent") : Payload(nullptr);
        if (destination != parent || !lifted.insert(id).second)
            return std::nullopt;
        if (next != 0) companions.push_back({{"id", id}, {"parent", destination}});
    }
    for (; next + 1 < ops.size(); ++next)
        if (ops[next].opType != "track.reorder" || ops[next].runtimeProof)
            return std::nullopt;
    if (ops.back().runtimeProof) return std::nullopt;

    SQLite::Statement children(db, "SELECT id FROM tracks WHERE parent_id=?");
    children.bind(1, groupId);
    while (children.executeStep())
        if (lifted.erase(children.getColumn(0).getInt64()) == 0)
            return std::nullopt;
    if (!lifted.empty()) return std::nullopt;
    auto first = ops.front().payload;
    first["companions"] = std::move(companions);
    return first;
}
}  // namespace

// ---------------------------------------------------------------------------

std::string_view toString(Scope s) {
    switch (s) {
        case Scope::Read: return "read";
        case Scope::Edit: return "edit";
        case Scope::Transport: return "transport";
        case Scope::Session: return "session";
        case Scope::Hardware: return "hardware";
    }
    return "?";
}

std::string_view toString(EngineImpact e) {
    switch (e) {
        case EngineImpact::None: return "none";
        case EngineImpact::Snapshot: return "snapshot";
        case EngineImpact::GraphRebuild: return "graphRebuild";
        case EngineImpact::RequiresPause: return "requiresPause";
    }
    return "?";
}

std::string_view toString(Actor a) {
    switch (a) {
        case Actor::User: return "user";
        case Actor::Agent: return "agent";
        case Actor::Script: return "script";
        case Actor::Import: return "import";
        case Actor::Migration: return "migration";
        case Actor::Remote: return "remote";
    }
    return "?";
}

std::optional<Actor> actorFromString(std::string_view s) {
    if (s == "user") return Actor::User;
    if (s == "agent") return Actor::Agent;
    if (s == "script") return Actor::Script;
    if (s == "import") return Actor::Import;
    if (s == "migration") return Actor::Migration;
    if (s == "remote") return Actor::Remote;
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

std::vector<std::string> OpRegistry::selfCheck(std::span<const OpDescriptor> ops) {
    std::vector<std::string> bad;
    // OPS.md §3 invariant 4.
    static const std::regex nameRule(R"(^[a-z][a-zA-Z0-9]*\.[a-z][a-zA-Z0-9]*$)");

    for (std::size_t i = 0; i < ops.size(); ++i) {
        const auto& o = ops[i];
        const std::string n(o.name);

        if (!std::regex_match(n, nameRule))
            bad.push_back(n + ": name does not match domain.verb");

        // Invariant 1. The safe default is Read, and this is what stops a new
        // write op inheriting it by accident -- caught here rather than by a
        // client discovering it can edit.
        if (o.scope != Scope::Read) {
            if (!o.apply) bad.push_back(n + ": a write op with no apply handler");
            if (!o.buildInverse && !o.ephemeral)
                bad.push_back(n + ": a non-ephemeral write op with no inverse builder");
        }

        // Invariant 2. An EMPTY schema is legal and meaningful: transport.play
        // takes no parameters, and an empty closed schema says exactly that --
        // "takes nothing, and any field is an error".
        //
        // This used to reject an empty schema on a write op, on the theory that
        // it meant someone forgot to declare one. It cannot tell the two apart
        // -- a std::span that was never set and one that is deliberately empty
        // are the same object -- so it was blocking correct ops while providing
        // a guarantee it could not actually make. And a genuinely forgotten
        // schema fails loudly on first use anyway, because validateSubmission
        // rejects every field as unknown.
        for (const auto& f : o.fields)
            if (f.key.empty())
                bad.push_back(n + ": a field with an empty key");

        // Invariant 3.
        for (std::size_t j = i + 1; j < ops.size(); ++j)
            if (ops[j].name == o.name) bad.push_back(n + ": duplicate op name");

        // OPS.md §10: non-undoable ops live only in the ephemeral scopes.
        if (o.ephemeral && o.scope != Scope::Transport && o.scope != Scope::Session)
            bad.push_back(n + ": ephemeral outside transport/session scope");

        // OPS.md §6.4: coalescing keeps the FIRST op's inverse, so a
        // state-capture inverse would discard the intermediate states.
        if (o.coalescable && !o.inverseOp.empty())
            bad.push_back(n + ": coalescable ops must be symmetric, not paired");
    }

    // Every named inverse must exist, or undo walks into nothing.
    for (const auto& o : ops) {
        if (o.inverseOp.empty()) continue;
        const bool found = std::any_of(ops.begin(), ops.end(),
                                       [&](const OpDescriptor& x) { return x.name == o.inverseOp; });
        if (!found)
            bad.push_back(std::string(o.name) + ": names inverse '" +
                          std::string(o.inverseOp) + "', which is not registered");
    }
    return bad;
}

OpRegistry::OpRegistry() {
    const auto builtin = builtinOps();
    ops_.assign(builtin.begin(), builtin.end());
    const auto bad = selfCheck(ops_);
    if (!bad.empty()) {
        std::string msg = "op registry is malformed and the process will not start:";
        for (const auto& b : bad) msg += "\n  - " + b;
        throw std::logic_error(msg);
    }
}

const OpRegistry& OpRegistry::instance() {
    static const OpRegistry r;
    return r;
}

const OpDescriptor* OpRegistry::find(std::string_view name) const {
    for (const auto& o : ops_)
        if (o.name == name) return &o;
    return nullptr;
}

std::span<const OpDescriptor> OpRegistry::all() const { return ops_; }

// ---------------------------------------------------------------------------
// Validation and codec
// ---------------------------------------------------------------------------

namespace {

std::string renderBound(double v) {
    if (std::isfinite(v) && std::floor(v) == v && std::fabs(v) < 9.0e15)
        return std::to_string(static_cast<long long>(v));
    char text[40];
    std::snprintf(text, sizeof text, "%.17g", v);
    return text;
}

void checkObject(std::span<const Field> fields, const Payload& p, Bounds bounds,
                 const std::string& prefix, std::string_view opName,
                 std::vector<ValidationIssue>& out);

/// Validate an open Object or Array element down to its leaves. Numbers must
/// be finite. Remote submissions also keep the profile's text and item bounds.
/// Stops at the first issue within this field.
bool checkOpen(const Payload& v, const std::string& key, Bounds bounds,
               std::vector<ValidationIssue>& out) {
    if (v.is_number_float() && !std::isfinite(v.get<double>())) {
        out.push_back({key, "value is not finite"});
        return false;
    }
    const bool remote = bounds == Bounds::Remote;
    if (remote && v.is_string()) {
        if (utf8CodePoints(v.get_ref<const std::string&>()) <= kRemoteMaxTextLength) return true;
        out.push_back({key, "longer than " + std::to_string(kRemoteMaxTextLength) + " characters"});
        return false;
    }
    if (!v.is_array() && !v.is_object()) return true;
    if (remote && v.size() > kRemoteMaxArrayItems) {
        out.push_back({key, "more than " + std::to_string(kRemoteMaxArrayItems) + " items"});
        return false;
    }
    if (v.is_array()) {
        std::size_t i = 0;
        for (const auto& element : v) {
            if (!checkOpen(element, key + "[" + std::to_string(i++) + "]", bounds, out)) return false;
        }
        return true;
    }
    for (auto it = v.begin(); it != v.end(); ++it) {
        if (remote && utf8CodePoints(it.key()) > kRemoteMaxTextLength) {
            out.push_back({key, "a member name longer than " + std::to_string(kRemoteMaxTextLength) + " characters"});
            return false;
        }
        if (!checkOpen(it.value(), key + "." + it.key(), bounds, out)) return false;
    }
    return true;
}

/// One present, non-null value against its Field: the type, then (only when
/// the type matched) every declared constraint and the profile's defaults.
void checkValue(const Field& f, const Payload& v, Bounds bounds, const std::string& key,
                std::string_view opName, std::vector<ValidationIssue>& out) {
    const bool typed = typeMatches(f.type, v);
    if (!typed) out.push_back({key, "expected " + std::string(typeName(f.type))});
    // Non-finite floats have no single encoding and no musical meaning.
    // Letting one through would put a NaN in a project file.
    if (v.is_number_float() && !std::isfinite(v.get<double>()))
        out.push_back({key, "value is not finite"});
    if (!typed) return;

    switch (f.type) {
        // An Int is an int64. Only a field marked fullUint64 (a note's
        // persisted id, ANOT) may also be an unsigned value above INT64_MAX;
        // every other handler reads int64, which would wrap it to a negative.
        // Checked exactly: (double)INT64_MAX is 2^63, so a double bound would
        // let 2^63 and its neighbours through.
        case FieldType::Int:
        case FieldType::Real: {
            if (f.type == FieldType::Int && !f.fullUint64 && v.is_number_unsigned() &&
                v.get<std::uint64_t>() > static_cast<std::uint64_t>(INT64_MAX)) {
                out.push_back({key, "above the maximum 9223372036854775807"});
                break;
            }
            if (!f.minimum && !f.maximum) break;
            if (v.is_number_float() && !std::isfinite(v.get<double>())) break;
            // Compared as double: a declared bound is a small number, and the
            // 64-bit range itself is checked above, exactly.
            const double x = v.is_number_float() ? v.get<double>()
                           : v.is_number_unsigned() ? static_cast<double>(v.get<std::uint64_t>())
                                                    : static_cast<double>(v.get<std::int64_t>());
            if (f.minimum && x < *f.minimum)
                out.push_back({key, "below the minimum " + renderBound(*f.minimum)});
            if (f.maximum && x > *f.maximum)
                out.push_back({key, "above the maximum " + renderBound(*f.maximum)});
            break;
        }
        case FieldType::Text: {
            const auto& s = v.get_ref<const std::string&>();
            if (!f.enumValues.empty() &&
                std::none_of(f.enumValues.begin(), f.enumValues.end(),
                             [&](std::string_view e) { return e == s; })) {
                std::string list;
                for (const auto e : f.enumValues) {
                    if (!list.empty()) list += ", ";
                    list += e;
                }
                out.push_back({key, "must be one of: " + list});
            }
            const std::optional<std::size_t> cap =
                f.maxLength ? f.maxLength
                : bounds == Bounds::Remote ? std::optional<std::size_t>(kRemoteMaxTextLength)
                                           : std::nullopt;
            if (cap && utf8CodePoints(s) > *cap)
                out.push_back({key, "longer than " + std::to_string(*cap) + " characters"});
            break;
        }
        case FieldType::Array: {
            const std::optional<std::size_t> cap =
                f.maxItems ? f.maxItems
                : bounds == Bounds::Remote ? std::optional<std::size_t>(kRemoteMaxArrayItems)
                                           : std::nullopt;
            if (cap && v.size() > *cap) {
                out.push_back({key, "more than " + std::to_string(*cap) + " items"});
                if (f.items.empty()) break;
            }
            if (f.items.empty()) {
                std::size_t i = 0;
                for (const auto& element : v) {
                    if (!checkOpen(element, key + "[" + std::to_string(i++) + "]", bounds, out)) break;
                }
                break;
            }
            std::size_t i = 0;
            for (const auto& element : v) {
                const std::string at = key + "[" + std::to_string(i++) + "]";
                if (!element.is_object()) {
                    out.push_back({at, "expected object"});
                    continue;
                }
                checkObject(f.items, element, bounds, at + ".", opName, out);
            }
            break;
        }
        case FieldType::Object:
            if (!f.items.empty()) checkObject(f.items, v, bounds, key + ".", opName, out);
            else checkOpen(v, key, bounds, out);
            break;
        case FieldType::Bool:
            break;
    }
}

void checkObject(std::span<const Field> fields, const Payload& p, Bounds bounds,
                 const std::string& prefix, std::string_view opName,
                 std::vector<ValidationIssue>& out) {
    for (const auto& f : fields) {
        const std::string key = prefix + std::string(f.key);
        const auto it = p.find(std::string(f.key));
        if (it == p.end()) {
            if (f.required) out.push_back({key, "required field missing"});
            continue;
        }
        // A key that starts with '_' is the op's own: its inverse's way to
        // erase a row or restore a value the forward checks would refuse
        // (split pan's _erase and _restore, clip.setFades' _restore). A
        // caller across the control boundary may not say it, and the remote
        // schema does not show it.
        if (bounds == Bounds::Remote && f.key.starts_with('_')) {
            out.push_back({key, "internal field, not accepted from a caller"});
            continue;
        }
        if (it->is_null() && !f.required) continue;   // explicit null clears an optional
        checkValue(f, *it, bounds, key, opName, out);
    }

    // Closed schema. An unknown field from a CALLER is a typo or a version
    // mismatch, and accepting it silently means they believe they set something
    // they did not. (An unknown field read back from the LOG is a different
    // thing entirely and is preserved -- see decodeFromLog.)
    for (auto it = p.begin(); it != p.end(); ++it) {
        const bool known = std::any_of(fields.begin(), fields.end(),
                                       [&](const Field& f) { return f.key == it.key(); });
        if (!known) out.push_back({prefix + it.key(), "unknown field for " + std::string(opName)});
    }
}

}  // namespace

std::size_t utf8CodePoints(std::string_view text) noexcept {
    std::size_t n = 0;
    for (const char c : text)
        if ((static_cast<unsigned char>(c) & 0xC0u) != 0x80u) ++n;
    return n;
}

std::vector<ValidationIssue> validateSubmission(const OpDescriptor& d, const Payload& p) {
    return validateSubmission(d, p, Bounds::Local);
}

std::vector<ValidationIssue> validateSubmission(const OpDescriptor& d, const Payload& p,
                                                Bounds bounds) {
    std::vector<ValidationIssue> out;
    if (!p.is_object()) {
        out.push_back({"", "payload is not an object"});
        return out;
    }
    checkObject(d.fields, p, bounds, "", d.name, out);
    return out;
}

std::vector<std::byte> encodePayload(const Payload& p) {
    const auto v = Payload::to_cbor(p);
    std::vector<std::byte> out(v.size());
    std::memcpy(out.data(), v.data(), v.size());
    return out;
}

std::optional<Payload> decodeFromLog(std::span<const std::byte> cbor, std::string& err) {
    try {
        // allow_exceptions=false would hide the reason; we want it in `err`.
        return json_reader::fromCbor(cbor);
    } catch (const std::exception& e) {
        err = e.what();
        return std::nullopt;
    }
}

// ---------------------------------------------------------------------------
// The journal
// ---------------------------------------------------------------------------

OpJournal::OpJournal(Store& s) : store_(s) {}

CommitResult OpJournal::commit(std::span<const OpRequest> reqs) {
    return commit(reqs, CommitOptions{});
}

CommitResult OpJournal::commit(std::span<const OpRequest> reqs, const CommitOptions& options) {
    std::shared_ptr<const OpCapturedTransaction> captured;
    for (const auto& request : reqs) {
        if (request.capturedTransaction) { captured = request.capturedTransaction; break; }
    }
    if (!captured) return commitImpl(reqs, options, nullptr, nullptr);
    CommitResult result;
    if (!CapturedTransactionAccess::begin(captured, reqs, store_, options, result.error)) return result;
    auto guarded = options;
    guarded.expectHead.emplace(captured->expectedHead());
    result = commitImpl(reqs, guarded, &captured->source(), &captured->inputs());
    if (!result.ok) CapturedTransactionAccess::refuse(captured, result.error);
    return result;
}

CommitResult OpJournal::commitCaptured(std::span<const OpRequest> reqs, const AppliedSource& source,
    const CommitOptions& options, const OpTransactionInputs& inputs) {
    CommitResult result;
    if (!options.expectHead) { result.error = "captured commit requires expected head"; return result; }
    for (const auto& request : reqs) {
        if (request.capturedTransaction) {
            result.error = "sealed captured packets must use their own transaction admission"; return result;
        }
    }
    return commitImpl(reqs, options, &source, &inputs);
}

namespace {
std::string groupedCommitError(std::span<const OpRequest> reqs, std::span<const std::size_t> groupEnds) {
    if (groupEnds.empty() || groupEnds.back() != reqs.size())
        return "Undo groups must cover the complete batch";
    std::size_t previous = 0;
    for (const auto end : groupEnds) {
        if (end <= previous || end > reqs.size())
            return "Undo group ends must increase within the batch";
        previous = end;
    }
    for (const auto& request : reqs)
        if (request.capturedTransaction) return "sealed captured packets need their own transaction admission";
    return {};
}
} // namespace

CommitResult OpJournal::commitGrouped(std::span<const OpRequest> reqs,
    std::span<const std::size_t> groupEnds, const CommitOptions& options) {
    CommitResult result;
    result.error = groupedCommitError(reqs, groupEnds);
    if (!result.error.empty()) return result;
    return commitImpl(reqs, options, nullptr, nullptr, groupEnds);
}

CommitResult OpJournal::commitGroupedCaptured(std::span<const OpRequest> reqs,
    std::span<const std::size_t> groupEnds, const AppliedSource& source,
    const CommitOptions& options, const OpTransactionInputs& inputs) {
    CommitResult result;
    result.error = groupedCommitError(reqs, groupEnds);
    if (!result.error.empty()) return result;
    if (!options.expectHead) { result.error = "captured commit requires expected head"; return result; }
    return commitImpl(reqs, options, &source, &inputs, groupEnds);
}

namespace {
/// The ops that can add, move or bring back an edge the plan counts for
/// `GraphPlan::cycleWithInputs`, or one the realiser joins before an Audio
/// From route. Clip, mixer and parameter edits cannot, so they skip the check.
bool movesAudioEdges(std::string_view op) {
    return op.starts_with("routing.") || op == "track.create" || op == "track.delete" || op == "track.setParent" ||
           op == "device.insert" || op == "device.remove" || op == "device.move" || op == "chain.create" ||
           op == "chain.delete" || op == "chain.setDrum" || op == "chain.setDrumSend";
}
} // namespace

CommitResult OpJournal::commitImpl(std::span<const OpRequest> reqs, const CommitOptions& options,
    const AppliedSource* expectedSource, const OpTransactionInputs* inputs,
    std::span<const std::size_t> groupEnds) {
    CommitResult r;
    if (detail::appliedDispatchActive(store_)) { r.error = "reentrant journal commit during applied-batch delivery"; return r; }
    if (!gesture::detail::mutationAllowed(store_, r.error)) return r;
    if (!appliedSource(store_).alive()) { r.error = "project is closed"; return r; }
    if (reqs.empty() && !expectedSource) { r.ok = true; return r; }
    if (store_.readOnly()) { r.error = "project is open read-only"; return r; }
    const bool reset = std::any_of(reqs.begin(), reqs.end(), [](const OpRequest& req) {
        return req.opType == history_detail::kRestoreRedoOp;
    });
    if (reset && (!options.storedHistoryReloadPrepared || reqs.size() != 1 || expectedSource)) {
        r.error = "recorded Redo restore requires a standalone commit and prepared document reload";
        return r;
    }

    const bool frozenWasValid = freeze::validated(store_);
    const auto& reg = OpRegistry::instance();

    // Validate everything BEFORE opening a transaction. A batch that cannot
    // succeed should not have touched the database at all.
    std::vector<const OpDescriptor*> descs;
    descs.reserve(reqs.size());
    std::optional<int> rootSeed;
    std::optional<Payload> firstBody;
    for (const auto& q : reqs) {
        const auto* d = reg.find(q.opType);
        if (!d) { r.error = "unknown op: " + q.opType; return r; }
        if (!d->apply) { r.error = q.opType + " has no handler"; return r; }
        if (descs.empty() && q.payload.contains(kRootColourSeed)) {
            const auto& seed = q.payload.at(kRootColourSeed);
            if (!seed.is_number_integer() || seed.get<std::uint64_t>() >= 136) {
                r.error = "invalid new project colour seed";
                return r;
            }
            rootSeed = seed.get<int>();
            firstBody = q.payload;
            firstBody->erase(kRootColourSeed);
        }
        auto issues = validateSubmission(*d, descs.empty() && firstBody ? *firstBody : q.payload);
        if (!issues.empty()) {
            r.issues = std::move(issues);
            r.error = "payload validation failed for " + q.opType;
            return r;
        }
        descs.push_back(d);
    }
    std::size_t first = 0;
    for (const auto end : groupEnds) {
        bool undoable = false;
        for (; first < end; ++first)
            undoable = undoable || (!descs[first]->ephemeral && descs[first]->buildInverse);
        if (!undoable) {
            r.error = "every Undo group needs an undoable operation";
            return r;
        }
    }

    auto& db = store_.db();
    OpContext ctx{store_, db};

    try {
        // ADR-0003 / SPEC §3.5. One transaction covering BOTH the mutation and
        // its log row. A failure anywhere rolls back everything, so a
        // partially-applied batch cannot survive describing itself as complete.
        SQLite::Transaction txn(db);

        std::optional<std::int64_t> head = headSeq();
        if (expectedSource && (!expectedSource->alive() || !expectedSource->sameConnection(appliedSource(store_)))) {
            r.error = "captured commit source changed"; return r;
        }
        if (options.expectHead && head != *options.expectHead) {
            r.stale = true; r.headFound = head; r.error = "stale: the undo head moved"; return r;
        }
        if (inputs) {
            if (!detail::validateOpPresentationImage(store_, inputs->presentationImage, r.error) ||
                !detail::validateOpRowGuards(store_, inputs->rowGuards, r.error) ||
                !detail::validateOpRowSetGuards(store_, inputs->rowSetGuards, r.error)) {
                r.stale = true; r.headFound = head; return r;
            }
            if (reqs.empty() && !inputs->stateBlobs.empty()) {
                r.error = "empty captured commit has state resources"; return r;
            }
            if (!detail::installOpResources(store_, reqs, *inputs, r.error)) return r;
        }
        if (reqs.empty()) { r.ok = true; return r; }

        // 1.31: the realiser drops an Audio From route that would close a
        // loop. The routing ops refuse one each, with their own sentence; this
        // asks once more for the whole commit, so an op that moves an edge
        // without asking (a track deleted, a device moved, a drum send, a route
        // removed or switched off) and a batch whose steps pass alone cannot
        // store one either. A song with no Audio From yet is asked at the end,
        // only if the commit stored one (a track or a device restored with its
        // rows, or the op itself).
        std::optional<AudioLoopGuard> loops;
        const auto movesEdges = [](const OpDescriptor* d) { return !d->ephemeral && movesAudioEdges(d->name); };
        const bool asksForLoops = std::ranges::any_of(descs, movesEdges) && hasTrackAudioInputStorage(store_);
        if (asksForLoops && storesTrackAudioInputs(store_)) loops.emplace(store_, true);
        std::string loopRefusal;

        const auto lastTxn = db.execAndGet("SELECT IFNULL(MAX(txn_id), 0) FROM ops").getInt64();
        if (rootSeed) {
            // The first inverse must see the original draw too.
            if (lastTxn != 0 || !restoreRootColours(db, *rootSeed)) {
                r.error = "colour seed requires the first op of a new project";
                return r;
            }
        } else if (lastTxn == 0) {
            SQLite::Statement draw(db, "SELECT value FROM adi_meta WHERE key='track_colour_seed'");
            if (draw.executeStep()) rootSeed = draw.getColumn(0).getInt();
        }
        const auto groups = groupEnds.empty() ? std::size_t{1} : groupEnds.size();
        if (lastTxn < 0 || std::cmp_greater(groups, std::numeric_limits<std::int64_t>::max() - lastTxn)) {
            r.error = "journal transaction IDs are exhausted";
            return r;
        }
        const auto firstTxn = lastTxn + 1;
        auto txnId = firstTxn;
        std::vector<std::int64_t> seqs;
        seqs.reserve(reqs.size());
        std::vector<std::int64_t> groupTxnIds;
        if (!groupEnds.empty()) {
            groupTxnIds.reserve(groups);
            groupTxnIds.push_back(firstTxn);
        }
        const std::int64_t ts = nowUtcMicros();

        // Where we are in the tree. New ops hang off this.
        detail::AppliedBatchBuilder applied(store_, reset ? AppliedBatchKind::ReplayBaseReset : AppliedBatchKind::Commit,
                                            head);

        // ADR-0161: this Store's client, and the clock its ops continue from.
        // One more than every clock in the file, and than every seq, because
        // an op older than 1.6 reads as lamport = seq (SPEC 8.8).
        {
            SQLite::Statement client(db,
                "INSERT OR IGNORE INTO op_clients(client_id, label, first_seen_utc) VALUES (?,?,?)");
            client.bind(1, store_.clientId());
            client.bind(2, store_.clientLabel());
            client.bind(3, ts);
            client.exec();
        }
        std::int64_t lamport = db.execAndGet(
            "SELECT MAX(IFNULL((SELECT MAX(lamport) FROM op_clocks), 0),"
            "           IFNULL((SELECT MAX(seq) FROM ops), 0))").getInt64();

        // ADR-0153: the caller's expected head, checked HERE, inside the
        // transaction, so nothing can move it between the check and COMMIT.

        // SPEC §8.2: "Undoing and then doing something new does not destroy the
        // branch you left; it forks."
        //
        // An edit at a head that already has an undoable child diverts redo.
        // Preserve the abandoned line before writing. Performance-only batches
        // add audit rows outside the tree, so the redo line stays reachable.
        std::optional<std::int64_t> keptRedoBranch;
        if (std::any_of(descs.begin(), descs.end(), [](const OpDescriptor* d) { return !d->ephemeral; })) {
            SQLite::Statement kids(db,
                "SELECT seq FROM ops WHERE tags <> 'ephemeral' AND op_type<>'history.root' AND "
                "  ((? IS NULL AND parent_seq IS NULL) OR parent_seq = ?) "
                "ORDER BY seq DESC LIMIT 1");
            if (head) { kids.bind(1, *head); kids.bind(2, *head); }
            else      { kids.bind(1);        kids.bind(2); }

            if (kids.executeStep()) {
                // Walk to the end of the abandoned line -- always the
                // highest-seq child, which is the same rule redo follows.
                std::int64_t tip = kids.getColumn(0).getInt64();
                for (;;) {
                    SQLite::Statement nxt(db,
                        "SELECT seq FROM ops WHERE parent_seq = ? AND tags <> 'ephemeral' AND op_type<>'history.root' "
                        "ORDER BY seq DESC LIMIT 1");
                    nxt.bind(1, tip);
                    if (!nxt.executeStep()) break;
                    tip = nxt.getColumn(0).getInt64();
                }
                keptRedoBranch = history_detail::keepRedoState(
                    store_, tip, "forked at " + std::to_string(head.value_or(0)), ts);
            }
        }

        std::size_t group = 0;
        std::size_t groupStart = 0;
        for (std::size_t i = 0; i < reqs.size(); ++i) {
            if (!groupEnds.empty() && i == groupEnds[group]) {
                ++group;
                groupStart = i;
                groupTxnIds.push_back(++txnId);
            }
            const auto& q = reqs[i];
            const auto* d = descs[i];
            // Sealed packets keep exactly the operations previewed by their owner.
            std::optional<Payload> ungroup;
            if (i == groupStart && !expectedSource) {
                const auto end = groupEnds.empty() ? reqs.size() : groupEnds[group];
                ungroup = captureUngroupPeers(db, reqs.subspan(i, end - i));
            }
            const auto& body = i == 0 && firstBody ? *firstBody : q.payload;
            const auto& payload = ungroup ? *ungroup : body;

            // The inverse is built from the state ABOUT TO BE OVERWRITTEN, so
            // it must run before apply (OPS.md §6.1). If it cannot produce a
            // correct inverse, the op does not commit.
            Payload inverse;
            bool haveInverse = false;
            if (d->buildInverse && !d->ephemeral) {
                std::string err;
                if (!d->buildInverse(ctx, payload, inverse, err)) {
                    r.error = q.opType + ": cannot build inverse: " + err;
                    if (err == detail::kRackUndoLimitMessage) r.issues.push_back({"lossy_undo", err});
                    return r;   // Transaction dtor rolls back
                }
                haveInverse = true;
            }

            std::vector<std::byte> inverseBytes;
            if (haveInverse) inverseBytes = encodePayload(inverse);
            if (inverseBytes.size() > detail::kRackUndoLimitBytes &&
                (q.opType == "chain.delete" || (q.opType == "device.remove" && detail::isRackUndoPacket(inverse)))) {
                const auto message = std::string(detail::kRackUndoLimitMessage);
                r.error = q.opType + ": " + message;
                r.issues.push_back({"lossy_undo", message});
                return r;
            }

            std::string err;
            if (!filter_scale::apply(*d, ctx, payload, err)) {
                r.error = q.opType + ": " + err;
                return r;
            }
            if (ctx.loopRefusal && loopRefusal.empty()) loopRefusal = q.opType + ": " + ctx.loopRefusal;

            std::vector<std::byte> payloadBytes;
            if (i == 0 && rootSeed) {
                auto logged = payload;
                logged[kRootColourSeed] = *rootSeed;
                payloadBytes = encodePayload(logged);
            } else {
                payloadBytes = encodePayload(payload);
            }

            // Ephemeral ops (transport, clip launching) are in the log for
            // audit and OUTSIDE the undo tree: parent_seq NULL, and they do not
            // move the head. OPS.md §10 -- undo skips them, the audit trail does
            // not. Keeping them out of the chain is what makes "skip" free
            // rather than a filter every walk has to remember.
            std::vector<std::byte> selBytes;
            const bool wantSel = (i == groupStart) && q.selBefore.has_value();
            if (wantSel) selBytes = encodePayload(*q.selBefore);

            SQLite::Statement st(db,
                "INSERT INTO ops(txn_id, parent_seq, ts_utc, actor, actor_detail, "
                "op_type, target_kind, target_id, payload, inverse, label, tags, "
                "sel_before) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)");
            st.bind(1, txnId);
            if (d->ephemeral || !head) st.bind(2); else st.bind(2, *head);
            st.bind(3, ts);
            st.bind(4, std::string(toString(q.actor)));
            st.bind(5, q.actorDetail);
            st.bind(6, q.opType);
            st.bind(7, q.targetKind);
            if (q.targetId) st.bind(8, *q.targetId); else st.bind(8);
            st.bindNoCopy(9, payloadBytes.data(), static_cast<int>(payloadBytes.size()));
            if (haveInverse)
                st.bindNoCopy(10, inverseBytes.data(), static_cast<int>(inverseBytes.size()));
            else
                st.bind(10);
            st.bind(11, q.label);
            st.bind(12, d->ephemeral ? "ephemeral" : "");
            if (wantSel)
                st.bindNoCopy(13, selBytes.data(), static_cast<int>(selBytes.size()));
            else
                st.bind(13);
            st.exec();
            const std::int64_t seq = db.getLastInsertRowid();
            seqs.push_back(seq);

            SQLite::Statement clock(db,
                "INSERT INTO op_clocks(seq, client_id, lamport) VALUES (?,?,?)");
            clock.bind(1, seq);
            clock.bind(2, store_.clientId());
            clock.bind(3, ++lamport);
            clock.exec();
            if (!reset && !applied.append(store_, q.opType, d->name, payload, seq, txnId, false, err, q.runtimeProof)) {
                r.error = "cannot capture applied operation: " + err;
                return r;
            }
            if (!d->ephemeral) head = seq;   // the chain advances; ephemeral does not
        }

        if (asksForLoops && storesTrackAudioInputs(store_)) {
            if (loopRefusal.empty()) loopRefusal = "This edit would create a feedback loop.";
            if (loops) loops->refuseAdded(loopRefusal.c_str());
            else refuseFirstAudioLoop(store_, loopRefusal.c_str());
        }

        // The head move is in the SAME transaction as the mutations it
        // describes. Otherwise a crash between them leaves the project changed
        // and the head saying otherwise, which undo would then get wrong.
        if (!writeHeadSeq(head)) {
            r.error = "could not advance the undo head";
            return r;
        }

        // Transport navigation adds only audit rows, which do not count
        // toward the undo budget. Leave the history scan to an edit.
        const bool navigationOnly = !inputs && !options.beforeCommit &&
            std::all_of(descs.begin(), descs.end(), [](const auto* descriptor) {
                return descriptor->ephemeral &&
                    (isEphemeralTransportNavigation(descriptor->name) ||
                     engine::isSessionLaunchOperation(descriptor->name) || descriptor->name == "session.setTrackArm");
            });
        if (!navigationOnly) {
            // ADR-0213: optional compaction owns its savepoint. A failure
            // reports a warning and the edit can still commit.
            const auto retention = history_detail::tryCompactUndo(store_);
            if (!retention.ok)
                r.retentionWarning = "history compaction: " + retention.error;
            else if (retention.protectedHistory)
                r.retentionWarning = "history remains above its undo budget; protected content retained";
        }

        // ADR-0153: the caller's last word, still inside the transaction.
        if (options.beforeCommit) {
            std::string err;
            if (!options.beforeCommit(db, firstTxn, err)) {
                r.error = err.empty() ? std::string("the commit hook refused") : err;
                return r;   // rolls back the ops, their rows and the hook's writes
            }
        }

        freeze::validate(
            store_,
            !(frozenWasValid && !options.beforeCommit && freeze::liveControlBatch(reqs) &&
              freeze::groupControlsLive(db, reqs) &&
              db.execAndGet(
                    "SELECT NOT EXISTS(SELECT 1 FROM sqlite_master WHERE type='trigger' AND tbl_name COLLATE "
                    "NOCASE IN ('tracks','mixer_strip','project') UNION ALL SELECT 1 FROM sqlite_temp_master "
                    "WHERE type='trigger' AND tbl_name COLLATE NOCASE IN ('tracks','mixer_strip','project'))")
                      .getInt() != 0));
        std::string appliedError;
        auto delivery = applied.finish(store_, headSeq(), appliedError);
        if (!delivery) {
            r.error = "cannot capture applied batch: " + appliedError;
            return r;
        }
        txn.commit();
        freeze::remember(store_);
        r.txnId = firstTxn;
        r.seqs = std::move(seqs);
        r.groupTxnIds = std::move(groupTxnIds);
        r.keptRedoBranch = keptRedoBranch;
        r.ok = true;
        if (!reqs.empty()) CapturedTransactionAccess::durable(reqs.front().capturedTransaction, r.txnId);
        delivery->publish(); // noexcept; observer failure cannot falsify SQL success
        return r;
    } catch (const std::exception& e) {
        r.error = e.what();
        return r;
    }
}

std::vector<OpJournal::LoggedOp> OpJournal::recent(int limit) const {
    std::vector<LoggedOp> out;
    try {
        // A file older than 1.6 opened read-only has no op_clocks (ADR-0161).
        const bool clocks = store_.schemaMinor() >= 6;
        SQLite::Statement st(store_.db(), clocks
            ? "SELECT o.seq, o.txn_id, o.ts_utc, o.actor, o.actor_detail, o.op_type, o.label, "
              "o.payload, o.inverse, o.parent_seq, o.tags, c.client_id, c.lamport "
              "FROM ops o LEFT JOIN op_clocks c ON c.seq = o.seq WHERE o.op_type<>'history.root' ORDER BY o.seq DESC LIMIT ?"
            : "SELECT seq, txn_id, ts_utc, actor, actor_detail, op_type, label, "
              "payload, inverse, parent_seq, tags FROM ops WHERE op_type<>'history.root' ORDER BY seq DESC LIMIT ?");
        st.bind(1, limit);
        while (st.executeStep()) {
            LoggedOp o;
            o.seq = st.getColumn(0).getInt64();
            o.txnId = st.getColumn(1).getInt64();
            o.tsUtc = st.getColumn(2).getInt64();
            o.actor = st.getColumn(3).getString();
            o.actorDetail = st.getColumn(4).getString();
            o.opType = st.getColumn(5).getString();
            o.label = st.getColumn(6).getString();

            std::string err;
            const auto pc = st.getColumn(7);
            if (!pc.isNull()) {
                const auto* b = static_cast<const std::byte*>(pc.getBlob());
                if (auto d = decodeFromLog({b, static_cast<std::size_t>(pc.getBytes())}, err))
                    o.payload = std::move(*d);
            }
            const auto ic = st.getColumn(8);
            if (!ic.isNull()) {
                const auto* b = static_cast<const std::byte*>(ic.getBlob());
                if (auto d = decodeFromLog({b, static_cast<std::size_t>(ic.getBytes())}, err))
                    o.inverse = std::move(*d);
            }
            if (!st.getColumn(9).isNull()) o.parentSeq = st.getColumn(9).getInt64();
            o.ephemeral = st.getColumn(10).getString() == "ephemeral";
            // An op without a clock row predates 1.6: lamport = seq (SPEC 8.8).
            o.lamport = o.seq;
            if (clocks && !st.getColumn(12).isNull()) {
                o.clientId = st.getColumn(11).getString();
                o.lamport = st.getColumn(12).getInt64();
            }
            out.push_back(std::move(o));
        }
    } catch (const std::exception&) {
    }
    return out;
}

std::int64_t OpJournal::currentBranchId() const {
    try {
        return store_.db()
            .execAndGet("SELECT id FROM op_branches WHERE is_current = 1")
            .getInt64();
    } catch (const std::exception&) {
        return 1;   // schema.sql seeds branch 1 on create
    }
}

std::optional<std::int64_t> OpJournal::headSeq() const {
    try {
        SQLite::Statement st(store_.db(),
            "SELECT head_seq FROM op_branches WHERE is_current = 1");
        if (!st.executeStep() || st.getColumn(0).isNull()) return std::nullopt;
        return st.getColumn(0).getInt64();
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

bool OpJournal::setHeadSeq(std::optional<std::int64_t> seq) {
    auto navigation = gesture::detail::beginNavigation(store_);
    if (!navigation.status.ok()) return false;
    auto& db=store_.db();bool active=false;
    try{
        db.exec("SAVEPOINT adi_history_head");active=true;
        if(history_detail::hasStoredRoots(db) && (!seq ||
           history_detail::rootForPoint(db,seq)!=history_detail::rootForPoint(db,headSeq())))
            throw std::runtime_error("head move crosses a stored baseline");
        if(!writeHeadSeq(seq))throw std::runtime_error("cannot move history head");
        db.exec("RELEASE adi_history_head");return true;
    }catch(...){
        if(active){try{db.exec("ROLLBACK TO adi_history_head");db.exec("RELEASE adi_history_head");}catch(...){}}
        return false;
    }
}

bool OpJournal::writeHeadSeq(std::optional<std::int64_t> seq) {
    if (detail::appliedDispatchActive(store_) || !appliedSource(store_).alive()) return false;
    try {
        if(history_detail::hasStoredRoots(store_.db())){
            if(!seq)return false;
            (void)history_detail::rootForPoint(store_.db(),seq);
        }else{
            SQLite::Statement base(store_.db(), "SELECT base_seq FROM history_checkpoint WHERE id=1");
            if (base.executeStep() && (!seq || *seq < base.getColumn(0).getInt64()))return false;
        }

        SQLite::Statement st(store_.db(),
            "UPDATE op_branches SET head_seq = ? WHERE is_current = 1");
        if (seq) st.bind(1, *seq); else st.bind(1);
        if(st.exec()<=0)return false;
        history_detail::syncCurrentRoot(store_);return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::int64_t OpJournal::count() const {
    try {
        return store_.db().execAndGet("SELECT COUNT(*) FROM ops").getInt64();
    } catch (const std::exception&) {
        return -1;
    }
}

}  // namespace adi
