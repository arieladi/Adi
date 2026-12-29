// SPDX-License-Identifier: GPL-3.0-or-later
//
// The op vocabulary: registry, CBOR codec, and the transactional journal.
// OPS.md is the specification; this is the implementation of §3–§8.
//
// One rule governs everything here (ADR-0003):
//
//     Every mutation to the project appends its op row in the SAME SQLite
//     transaction that performs it. There is no valid state in which the
//     project changed and the log did not.
//
// And one more that is easy to lose (ADR-0021): an op never reads ambient
// state. Every value it acts on is in its payload, including the ids of objects
// it creates. That is what makes the log replayable rather than merely
// undoable, and replayability is what the round-trip corpus tests.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace SQLite {
class Database;
}

namespace adi {

class Store;
class AppliedSource;
class OpCapturedTransaction;
struct OpTransactionInputs;

/// A decoded op payload. CBOR on the wire (ADR-0025), this in memory.
using Payload = nlohmann::json;

// ---------------------------------------------------------------------------
// Scopes and impact — OPS.md §4, §5
// ---------------------------------------------------------------------------

enum class Scope { Read, Edit, Transport, Session, Hardware };

enum class EngineImpact {
    None,           // no audio-domain effect (renaming a track)
    Snapshot,       // applied live by publishing a new snapshot
    GraphRebuild,   // topology changed; graph prepared off-thread, then swapped
    RequiresPause,  // cannot be done live: engine stops, applies, restarts
};

/// These operations log transport navigation without writing project material.
[[nodiscard]] constexpr bool isEphemeralTransportNavigation(std::string_view type) noexcept {
    return type == "transport.play" || type == "transport.stop" || type == "transport.seek";
}

/// OPS.md §8.1. The accountability column: "what did the agent change, and
/// when" is a query, not a forensic exercise.
enum class Actor { User, Agent, Script, Import, Migration, Remote };

std::string_view toString(Scope);
std::string_view toString(EngineImpact);
std::string_view toString(Actor);
std::optional<Actor> actorFromString(std::string_view);

// ---------------------------------------------------------------------------
// Payload schema — OPS.md §3 invariant 2
// ---------------------------------------------------------------------------

enum class FieldType { Int, Real, Text, Bool, Array, Object };

struct Field {
    std::string_view key;   // short, and as permanent as the op name (ADR-0025)
    FieldType type;
    bool required = true;

    // CTL-02 (ADR-0168 d5.1, ADR-0039 d2): words and constraints for the
    // generated JSON Schema (ops_schema.hpp). Every member below is optional
    // and trailing, so every existing initialiser stays valid. There is ONE
    // authority: validateSubmission enforces exactly what is declared here,
    // and the schema says exactly that. Replay never reads them
    // (decodeFromLog stays permissive), so a later constraint cannot strand
    // an op already in someone's log.

    /// Words for a short key (`pos`, `dev`, `ord`): what a model reads.
    std::string_view description = {};
    /// Text: the value must be one of these. Copy the SQL CHECK's list, so
    /// the refusal comes earlier and names the key, and never disagrees.
    std::span<const std::string_view> enumValues = {};
    /// Int or Real: inclusive bounds.
    std::optional<double> minimum = std::nullopt;
    std::optional<double> maximum = std::nullopt;
    /// Text: the most characters (Unicode code points, as JSON Schema counts).
    std::optional<std::size_t> maxLength = std::nullopt;
    /// Array: the most elements.
    std::optional<std::size_t> maxItems = std::nullopt;
    /// Array: each element is a closed object with exactly these fields.
    /// Object: the value is a closed object with exactly these fields.
    /// Empty: the elements, or the object's members, are not described.
    std::span<const Field> items = {};
    /// Int: the value may be any unsigned 64-bit integer as well as any
    /// signed one. Only a note's persisted id (ANOT), which its handler reads
    /// with noteIdValue; every other Int is read as int64, so above INT64_MAX
    /// it is refused rather than wrapped to a negative.
    bool fullUint64 = false;
};

// ---------------------------------------------------------------------------
// The descriptor — OPS.md §3
// ---------------------------------------------------------------------------

/// Recorded provenance, never ambient project or application state.
struct OpReplayMetadata {
    /// Borrowed only for this handler call, from the recorded operation. This
    /// permits a versioned handler to distinguish historical inverse formats
    /// without reading the current history head or changing descriptor pairs.
    std::string_view opType;
    std::span<const std::byte> inverse;
    bool hasInverse = false;
    bool asInverse = false;
};

/// What a handler is allowed to touch: the store, and the open database inside
/// the caller's transaction. Defined here rather than in a .cpp because both
/// ops.cpp and history.cpp apply ops through the same descriptors, and two
/// identical definitions in two translation units is an ODR violation that
/// happens to work until it does not.
struct OpContext {
    Store& store;
    SQLite::Database& db;
    /// Absent for new submissions and previews. History supplies original log
    /// bytes for Undo/Redo, including moves between branches and stored states.
    std::optional<OpReplayMetadata> replay = std::nullopt;
    /// 1.31: set by an op that removes or switches off a route, or switches a
    /// track's output back to Normal. That can bring back a track's edge into
    /// its group, which a later op of the same commit may replace (the
    /// window's Audio To switches the mode back and removes the old route,
    /// then connects the new one). The journal, and an agent's preview, ask
    /// whether the whole commit closes a feedback loop (`CommitLoopCheck`) and
    /// refuse with this sentence.
    const char* loopRefusal = nullptr;
    /// The track whose edge `loopRefusal` is about. The sentence is kept only
    /// when this track is on the loop the commit adds.
    std::int64_t loopRefusalTrack = 0;
};

struct OpDescriptor {
    std::string_view name;     // "clip.move" -- domain.verb, permanent
    std::string_view summary;
    Scope scope = Scope::Read;
    EngineImpact engineImpact = EngineImpact::None;
    std::span<const Field> fields;
    bool coalescable = false;
    bool ephemeral = false;    // performance, not editing -- undo skips it

    /// Applies the op. Returns false and sets `err` on failure.
    using Apply = bool (*)(OpContext&, const Payload&, std::string& err);

    /// Builds the inverse from the state ABOUT TO BE OVERWRITTEN, before apply
    /// runs and inside the same transaction (OPS.md §6.1). If it cannot produce
    /// a correct inverse, the op does not commit.
    using BuildInverse = bool (*)(OpContext&, const Payload& forward,
                                  Payload& inverseOut, std::string& err);

    /// On the descriptor rather than in a name-keyed table, following MAGDA:
    /// a caller cannot reach a different implementation than the one declared,
    /// and there is one place to look.
    Apply apply = nullptr;
    BuildInverse buildInverse = nullptr;

    /// The op that undoes this one. Empty when the inverse is the same op with
    /// swapped arguments (OPS.md §6.2 "symmetric") or a state capture replayed
    /// through this same op.
    std::string_view inverseOp;
};

// ---------------------------------------------------------------------------
// The registry — OPS.md §3 invariants
// ---------------------------------------------------------------------------

/// Every op this build knows, defined in ops_catalog.cpp.
///
/// Separate from the machinery deliberately: the catalogue is heading for 174
/// entries (OPS.md §9) and the registry, codec and journal are not. One file
/// that grows without bound and one that does not should not be the same file.
std::span<const OpDescriptor> builtinOps();

class OpRegistry {
public:
    static const OpRegistry& instance();

    [[nodiscard]] const OpDescriptor* find(std::string_view name) const;
    [[nodiscard]] std::span<const OpDescriptor> all() const;

    /// Every invariant in OPS.md §3, as a list of human-readable violations.
    /// Empty means the registry is well-formed.
    ///
    /// `instance()` runs this and throws if it is non-empty, which is the
    /// "refuses to start" part: a write op that forgets its scope is caught
    /// here rather than by a client discovering it can edit.
    static std::vector<std::string> selfCheck(std::span<const OpDescriptor>);

private:
    OpRegistry();
    std::vector<OpDescriptor> ops_;
};

// ---------------------------------------------------------------------------
// Validation — and why there are two functions, not one
// ---------------------------------------------------------------------------
//
// OPS.md §3 says payload schemas are CLOSED: unknown fields are rejected. §8
// rule 3 says unknown keys are PRESERVED and re-emitted. Those look
// contradictory and are not — they are different directions of travel:
//
//   validateSubmission()  a client (UI, script, agent) is asking us to DO
//                         something. An unknown field is a typo or a version
//                         mismatch, and accepting it silently means the caller
//                         believes it set something it did not. Reject.
//
//   decodeFromLog()       we are READING an op some other build already
//                         committed. An unknown field is a newer version's, and
//                         dropping it would corrupt a log we are only carrying.
//                         Preserve.
//
// Conflating the two is how a format quietly loses data, so they are separate
// functions with separate names rather than a boolean parameter.

struct ValidationIssue {
    std::string key;
    std::string problem;
};

/// Strict: every required field present and correctly typed, no unknown keys,
/// no non-finite floats, and every constraint a Field declares (CTL-02). For
/// payloads arriving from a caller.
std::vector<ValidationIssue> validateSubmission(const OpDescriptor&, const Payload&);

/// Which default bounds a submission meets on top of what its Fields declare.
///
///   Local   nothing more. The UI, scripts and import submit through this, and
///           an automation pass or a note diff may legitimately carry more
///           than any default would allow.
///   Remote  MAGDA's request limits for a caller across the control boundary
///           (CTL-02): text at most kRemoteMaxTextLength characters and arrays
///           at most kRemoteMaxArrayItems elements unless a Field declares its
///           own. The schema a remote caller is shown says the same.
enum class Bounds { Local, Remote };
inline constexpr std::size_t kRemoteMaxTextLength = 16 * 1024;
inline constexpr std::size_t kRemoteMaxArrayItems = 4096;

std::vector<ValidationIssue> validateSubmission(const OpDescriptor&, const Payload&, Bounds);

/// Characters as JSON Schema's maxLength counts them: Unicode code points, which
/// in UTF-8 is every byte that does not continue a sequence. One definition, so
/// every length the control boundary checks agrees with the schema it shows.
[[nodiscard]] std::size_t utf8CodePoints(std::string_view text) noexcept;

/// Permissive: decodes CBOR and keeps everything, including fields this build
/// does not know. For payloads already in the log.
std::optional<Payload> decodeFromLog(std::span<const std::byte> cbor, std::string& err);

/// Deterministic CBOR (ADR-0025). Identical input encodes to identical bytes,
/// because nlohmann orders object keys with std::less<std::string>. That is
/// deterministic but NOT RFC 8949 §4.2 canonical, which orders by encoded bytes
/// and is therefore length-first. We need the former and do not claim the latter.
std::vector<std::byte> encodePayload(const Payload&);

// ---------------------------------------------------------------------------
// Submitting and committing ops
// ---------------------------------------------------------------------------

struct OpRequest {
    std::string opType;
    Payload payload;
    Actor actor = Actor::User;
    std::string actorDetail;
    std::string label;      // what the undo menu shows
    std::string targetKind;
    std::optional<std::int64_t> targetId;

    /// ADR-0021 §7.5. What was selected when this transaction began, so undo can
    /// restore it. Advisory: never an input to a handler, purely a UI hint, and
    /// droppable by compaction. Recorded on the first op of an Undo group.
    std::optional<Payload> selBefore;

    /// Transient owner-issued runtime acknowledgement capability. Never encoded
    /// in payload/CBOR or persisted in the op log. Unknown tokens are untrusted;
    /// only the issuing runtime may recognise its exact complete request group.
    std::shared_ptr<const void> runtimeProof{};
    /// Transient sealed gesture submission; never encoded in the operation log.
    std::shared_ptr<const OpCapturedTransaction> capturedTransaction{};
};

struct CommitResult {
    bool ok = false;
    std::int64_t txnId = 0;
    std::vector<std::int64_t> seqs;   // one per op, in order
    std::string error;
    std::vector<ValidationIssue> issues;
    /// ADR-0153: refused because the undo head was not `expectHead`.
    bool stale = false;
    std::optional<std::int64_t> headFound;   ///< the head it found, when stale
    /// HI-02: compaction deferred/failed; the successful edit is still committed.
    std::string retentionWarning{};
    /// Durable Undo group IDs for an explicit grouped commit, in request order.
    std::vector<std::int64_t> groupTxnIds{};
    /// ADR-0269 d11: the abandoned Redo line retained by this committed edit.
    std::optional<std::int64_t> keptRedoBranch{};
};

/// ADR-0153: what a caller may ask of one commit, INSIDE its transaction.
/// Both exist for the Propose-tier changeset (ADR-0148), which had to check
/// staleness in a separate step and write its request row from a temporary
/// trigger because the journal offered no way in.
struct CommitOptions {
    /// Refuse, with `stale` set and nothing written, unless the undo head is
    /// exactly this. Checked inside the transaction, so no writer can move
    /// the head between the check and the commit. Unset: no check.
    std::optional<std::optional<std::int64_t>> expectHead;
    /// Runs after every op and its log row are written and the head moved,
    /// before COMMIT, with the first txn id. False, with `error`, rolls back
    /// everything: the rows it may have written and every op.
    std::function<bool(SQLite::Database&, std::int64_t txnId, std::string& error)> beforeCommit;
    // The caller has stopped and fenced the runtime and will rehydrate it after
    // a standalone whole-project history.restoreState commit.
    bool storedHistoryReloadPrepared = false;
};

/// Applies a batch of ops as ONE transaction and appends their rows in it.
///
/// All-or-nothing (SPEC §3.5). However many ops an agent request produces, they
/// ordinarily share a txn_id and revert as one (OPS.md §6.4). A grouped
/// commit writes several Undo groups in the same durable transaction.
/// A failure rolls back the complete batch and its log.
class OpJournal {
public:
    explicit OpJournal(Store&);

    CommitResult commit(std::span<const OpRequest>);
    CommitResult commit(std::span<const OpRequest>, const CommitOptions& options);
    /// Group [previous end, end) under one Undo ID. Ends must increase, end
    /// at requests.size(), and partition requests into undoable groups.
    /// Applies and publishes the entire batch once, using its first ID for
    /// txnId and beforeCommit. Sealed gesture submissions use commit().
    CommitResult commitGrouped(std::span<const OpRequest> requests,
                               std::span<const std::size_t> groupEnds, const CommitOptions& = {});
    CommitResult commitCaptured(std::span<const OpRequest>, const AppliedSource&,
                               const CommitOptions&, const OpTransactionInputs&);
    CommitResult commitGroupedCaptured(std::span<const OpRequest>, std::span<const std::size_t> groupEnds,
                                      const AppliedSource&, const CommitOptions&, const OpTransactionInputs&);
    CommitResult commit(const OpRequest& one) { return commit({&one, 1}); }

    /// Ops in the log, newest first. For audit and for tests.
    struct LoggedOp {
        std::int64_t seq = 0;
        std::int64_t txnId = 0;
        std::int64_t tsUtc = 0;
        std::string actor;
        std::string actorDetail;
        std::string opType;
        std::string label;
        Payload payload;
        std::optional<Payload> inverse;
        std::optional<std::int64_t> parentSeq;
        bool ephemeral = false;
        /// ADR-0161. Empty, and lamport == seq, for an op older than 1.6.
        std::string clientId;
        std::int64_t lamport = 0;
    };
    [[nodiscard]] std::vector<LoggedOp> recent(int limit = 50) const;
    [[nodiscard]] std::int64_t count() const;

    /// The ops table is a tree (SPEC §8.2), and these maintain it. Exposed
    /// because History walks the same structure and the two must agree about
    /// what "where we are" means.
    [[nodiscard]] std::optional<std::int64_t> headSeq() const;
    bool setHeadSeq(std::optional<std::int64_t>);
    [[nodiscard]] std::int64_t currentBranchId() const;

private:
    CommitResult commitImpl(std::span<const OpRequest>, const CommitOptions&,
                            const AppliedSource*, const OpTransactionInputs*,
                            std::span<const std::size_t> groupEnds = {});
    bool writeHeadSeq(std::optional<std::int64_t>);
    friend class History;
    Store& store_;
};

}  // namespace adi
