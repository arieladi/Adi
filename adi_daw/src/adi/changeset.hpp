// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Propose-tier changeset: ADR-0145 d9, AI-AGENT §6, ADR-0148.
//
// An agent at Propose tier does not commit. It builds a Changeset -- the ops
// it wants, the head it saw, and what the user asked -- and the user sees a
// diff. Nothing reaches the file until Apply, and Apply is ONE transaction and
// ONE undo step (AI-AGENT §6.2), with the request text written beside it in
// the same transaction (§6.8, SPEC §8.7).
//
// Three things here are guardrails rather than conveniences, and each is
// enforced at preview AND again at apply, because a preview is advice and the
// apply is what writes:
//
//   * the op cap (§6.6)            -- a request is bounded;
//   * the op allowlist             -- only project edits, never transport or
//                                     hardware, and no media op that could
//                                     reach a file on disk (§6.4);
//   * the stale check              -- a changeset built on a head that has
//                                     since moved describes a project that no
//                                     longer exists, so it is refused, never
//                                     rebased silently.

#pragma once

#include "adi/ops.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace adi {
class Store;
namespace rows { struct Model; }
}

namespace adi::agent {

struct Limits {
    /// §6.6: per-request op cap. Visible and editable in the UI; this is the
    /// default a request gets when nobody set one: ADR-0203 d20's 6000, the
    /// default of `agent.maxOpsPerRequest`, which adi-mcp reads (AGT-01).
    std::size_t maxOps = 6000;
    /// AGT-09: measure distinct clips touched during the rolled-back preview.
    bool measureClipImpact = false;
};

struct Changeset {
    /// The head the agent built on. Apply refuses if the head has moved.
    std::optional<std::int64_t> baseHead;
    std::vector<OpRequest> ops;
    std::string actorDetail;    // model and version, as ops.actor_detail
    std::string request;        // what the user asked, for agent_requests
    std::int64_t createdUtc = 0;   // passed in, never read from a clock
};

/// A changeset on the store's current head, with nothing queued yet.
[[nodiscard]] Changeset begin(const Store&, std::string request, std::string actorDetail,
                              std::int64_t createdUtc);

enum class Refusal {
    None,
    Empty,          // nothing queued
    TooManyOps,     // over Limits::maxOps
    OpNotAllowed,   // outside what the agent may emit
    Invalid,        // a payload that fails validation, or an op that fails to apply
    Stale,          // the head moved since the changeset was built
    ReadOnly,
    NoRequestTable, // a file older than 1.4 opened read-only: nowhere to write §6.8's row
};
[[nodiscard]] const char* toString(Refusal);

/// One queued op as the user reviews it. `before` is the state the op will
/// overwrite (its inverse, built from the file); `after` is what it writes.
/// A creation has no `before`, a deletion no `after`.
struct Change {
    std::string label;
    std::string opType;
    std::string targetKind;
    std::optional<std::int64_t> targetId;
    std::optional<Payload> before;
    std::optional<Payload> after;
};

struct Preview {
    bool ok = false;
    Refusal refusal = Refusal::None;
    std::string error;
    std::string textBefore;     // the text projection now
    std::string textAfter;      // ... and as the changeset would leave it
    std::string unifiedDiff;    // of the two, `--- before` / `+++ after`
    std::vector<Change> changes;
    /// Available when the successful preview measured clip impact. True
    /// when it touched more than 20% of the clips present before the edit.
    std::optional<bool> bulkClipEdit;
};

/// Check the resulting model while preview or Apply can still roll back.
using CandidateValidator = std::function<bool(const rows::Model&, std::string&)>;

/// Runs every op inside a transaction that is always rolled back, projects
/// the result, and throws the writes away (ADR-0148). The file is not written.
[[nodiscard]] Preview preview(Store&, const Changeset&, const Limits& = {},
                              const CandidateValidator& = {});

struct ApplyResult {
    bool ok = false;
    Refusal refusal = Refusal::None;
    std::string error;
    std::int64_t txnId = 0;
    std::vector<std::int64_t> seqs = {};
};

/// Commits the whole changeset as one transaction, actor `agent`, with its
/// agent_requests row in that same transaction; or refuses and writes nothing.
[[nodiscard]] ApplyResult apply(Store&, const Changeset&, const Limits& = {},
                                const CandidateValidator& = {});

/// The allowlist. Project edits only (Scope::Edit, not ephemeral), and of
/// the media ops only those that change a reference, never a file. Never an
/// internal restore op, which exists to replay a captured inverse, or the
/// operation that sets a marker's prompt (ADR-0261 d8).
[[nodiscard]] bool agentMayEmit(std::string_view opType);

/// The Session View's ops: scenes, slots, launch settings, Follow Actions, Capture into a new
/// scene and the launches themselves. An agent may not use them while ADI has no Session View (29 December).
[[nodiscard]] bool isSessionViewOp(std::string_view opType);
/// The one sentence an agent gets for such an op.
[[nodiscard]] std::string sessionViewRefusal(std::string_view opType);

/// Payload-level restrictions in addition to the op allowlist. Marker prompts
/// cannot be written through marker creation or a captured Arrangement edit.
/// No captured image may hold a slot, scene or launch row while ADI has no
/// Session View: track.create with contents would restore it.
[[nodiscard]] bool agentMayEmitPayload(std::string_view opType, const Payload&);
/// The sentence for a payload agentMayEmitPayload refuses; empty when it passes.
[[nodiscard]] std::string agentPayloadRefusal(std::string_view opType, const Payload&);

/// A unified diff of two texts, line by line (Myers), with `context` lines
/// around each hunk. Empty when the texts are equal.
[[nodiscard]] std::string unifiedDiff(const std::string& before, const std::string& after,
                                      std::string_view nameBefore = "before",
                                      std::string_view nameAfter = "after",
                                      std::size_t context = 3);

/// The JSON form `adi_tool propose` reads:
///   {"request": "...", "actorDetail": "...", "createdUtc": 179...,
///    "baseHead": 12 | null (optional),
///    "ops": [{"op": "mixer.setVolume", "payload": {...},
///             "label": "...", "targetKind": "track", "targetId": 2}]}
/// `baseHead` absent means "the head now", which is what a changeset built
/// in the same session means; a file written earlier should carry it.
[[nodiscard]] std::optional<Changeset> changesetFromJson(const Store&, const Payload&,
                                                         std::string& error);

}  // namespace adi::agent
