// SPDX-License-Identifier: GPL-3.0-or-later
//
// Op codec, registry and journal. OPS.md §3–§8, ADR-0003, ADR-0021, ADR-0025.
//
// The two that matter most:
//   * ATOMICITY -- there must be no state where the project changed and the log
//     did not, and none where the log grew and the project did not.
//   * DETERMINISM -- identical payloads encode to identical bytes, or ADR-0007's
//     text projection and ADR-0021's replay test both become impossible.

#include "midi_destinations_fixture.hpp"
#include "temp_directory.hpp"

#include "adi/engine/plan.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/track_audio_output.hpp"
#include "adi/track_image.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace adi;

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("  FAIL  %s\n", what.c_str());
    }
}
void section(const char* s) { std::printf("[%s]\n", s); }

struct Scratch {
    adi::test::TempDirectory temp; // destroyed after store/file members
    fs::path dir;
    explicit Scratch(const char* name)
        : temp("ops", name), dir(temp.path()) {
    }
    fs::path operator/(const char* leaf) const { return dir / leaf; }
};

std::unique_ptr<Store> freshProject(const fs::path& p) {
    StoreError err = StoreError::Ok;
    auto st = Store::createEmpty(p, err);
    if (st) st->db().exec("INSERT INTO project(id,name) VALUES (1,'Untitled')");
    return st;
}

// --- registry ----------------------------------------------------------------

void testRegistry() {
    section("registry invariants (OPS.md 3)");
    const auto& reg = OpRegistry::instance();   // throws if malformed
    check(!reg.all().empty(), "registry has ops");
    check(reg.find("track.create") != nullptr, "track.create is registered");
    check(reg.find("nope.missing") == nullptr, "an unregistered name is not found");

    // The real registry is well-formed by construction -- reaching this line
    // proves it, since instance() throws otherwise. What is worth testing is
    // that selfCheck can actually FAIL, or it is decoration.
    constexpr Field f[] = {{"id", FieldType::Int, true}};
    const OpDescriptor broken[] = {
        {"Bad.Name", "", Scope::Edit, EngineImpact::None, f, false, false,
         nullptr, nullptr, ""},
        {"dup.op", "", Scope::Edit, EngineImpact::None, f, false, false,
         nullptr, nullptr, "no.such.op"},
        {"dup.op", "", Scope::Edit, EngineImpact::None, f, false, false,
         nullptr, nullptr, ""},
        {"ok.ephemeralMisplaced", "", Scope::Edit, EngineImpact::None, f, false,
         /*ephemeral=*/true, nullptr, nullptr, ""},
    };
    const auto bad = OpRegistry::selfCheck(broken);
    const auto has = [&](const char* frag) {
        for (const auto& b : bad)
            if (b.find(frag) != std::string::npos) return true;
        return false;
    };
    check(!bad.empty(), "selfCheck rejects a malformed registry");
    check(has("domain.verb"), "catches a name that breaks the naming rule");
    check(has("no apply handler"), "catches a write op with no handler");
    check(has("duplicate op name"), "catches a duplicate name");
    check(has("not registered"), "catches an inverse that names a missing op");
    check(has("ephemeral outside"), "catches ephemeral outside transport/session");
}

// --- codec -------------------------------------------------------------------

void testCodecDeterminism() {
    section("ADR-0025 deterministic encoding");

    // Same content, different INSERTION order. If these differ, the text
    // projection cannot be stable and ADR-0021's replay test cannot exist.
    Payload a, b;
    a["z"] = 1; a["aa"] = 2; a["id"] = 5765760;
    b["id"] = 5765760; b["aa"] = 2; b["z"] = 1;
    check(encodePayload(a) == encodePayload(b),
          "insertion order does not change the encoding");

    // Encoding twice gives the same bytes.
    check(encodePayload(a) == encodePayload(a), "encoding is stable across calls");

    // i64 beyond a double's exact range. This is the ADR-0025 argument for CBOR
    // over JSON: our tick positions are i64 at 5765760 PPQ and exceed 2^53.
    const std::int64_t big = 4611686018427387904LL;   // 2^62
    Payload t;
    t["pos"] = big;
    std::string err;
    const auto rt = decodeFromLog(encodePayload(t), err);
    check(rt.has_value(), "large i64 payload decodes");
    check(rt && rt->at("pos").get<std::int64_t>() == big,
          "i64 beyond 2^53 survives exactly -- a double would not");

    // nlohmann narrows a double to float32 when that is lossless, so the byte
    // count depends on the VALUE. That is still deterministic; assert the
    // values survive rather than the widths.
    for (double d : {0.0, 1.0, 0.1, -6.5, 1e-300}) {
        Payload p;
        p["v"] = d;
        const auto back = decodeFromLog(encodePayload(p), err);
        check(back && back->at("v").get<double>() == d,
              "double " + std::to_string(d) + " round-trips bit-exactly");
    }
}

void testUnknownFieldDirections() {
    section("closed on submission, preserving from the log (OPS.md 3 vs 8)");
    const auto* d = OpRegistry::instance().find("track.rename");

    Payload good;
    good["id"] = 1;
    good["name"] = "Keys";
    check(validateSubmission(*d, good).empty(), "a valid payload validates");

    // From a CALLER: an unknown field is a typo or a version mismatch. Silently
    // accepting it means they believe they set something they did not.
    Payload typo = good;
    typo["nmae"] = "Keys";
    const auto issues = validateSubmission(*d, typo);
    check(issues.size() == 1 && issues[0].key == "nmae",
          "an unknown field from a caller is REJECTED");

    Payload missing;
    missing["id"] = 1;
    check(!validateSubmission(*d, missing).empty(), "a missing required field is rejected");

    Payload wrongType;
    wrongType["id"] = "one";
    wrongType["name"] = "Keys";
    check(!validateSubmission(*d, wrongType).empty(), "a wrongly-typed field is rejected");

    Payload nonFinite;
    nonFinite["id"] = 1;
    nonFinite["name"] = "Keys";
    check(validateSubmission(*d, nonFinite).empty(), "control: finite payload passes");

    // From the LOG: an unknown field is a NEWER build's, and dropping it would
    // corrupt a log we are only carrying.
    Payload fromFuture;
    fromFuture["id"] = 1;
    fromFuture["name"] = "Keys";
    fromFuture["swingAmount"] = 0.62;      // a field this build never heard of
    const auto encoded = encodePayload(fromFuture);
    std::string err;
    const auto decoded = decodeFromLog(encoded, err);
    check(decoded.has_value(), "a newer build's op decodes");
    check(decoded && decoded->contains("swingAmount"),
          "an unknown field from the LOG is PRESERVED");
    check(encodePayload(*decoded) == encoded,
          "and re-encoding it is byte-identical -- nothing is stripped in transit");
}

void testNonFiniteRejected() {
    section("non-finite values");
    constexpr Field f[] = {{"v", FieldType::Real, true}};
    const OpDescriptor d{"test.real", "", Scope::Edit, EngineImpact::None, f,
                         false, false, nullptr, nullptr, ""};
    Payload nan;
    nan["v"] = std::nan("");
    check(!validateSubmission(d, nan).empty(),
          "NaN is rejected rather than written into a project file");
    Payload inf;
    inf["v"] = std::numeric_limits<double>::infinity();
    check(!validateSubmission(d, inf).empty(), "infinity is rejected");
    Payload fine;
    fine["v"] = -6.5;
    check(validateSubmission(d, fine).empty(), "a finite real passes");
}

void testNonFiniteInOpenFields() {
    section("non-finite numbers in local open payload fields");
    constexpr Field fields[] = {{"payloadArray", FieldType::Array}, {"payloadObject", FieldType::Object}};
    const OpDescriptor descriptor{"test.open", "", Scope::Edit, EngineImpact::None, fields,
                                  false, false, nullptr, nullptr, ""};
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto infinity = std::numeric_limits<double>::infinity();
    const Payload broken{
        {"payloadArray", Payload::array({{{"group", Payload::array({2.5, nan})}}})},
        {"payloadObject", {{"entry", Payload::array({{{"db", -infinity}}})}}}
    };
    const auto issues = validateSubmission(descriptor, broken);
    const auto has = [&](std::string_view key) {
        return std::any_of(issues.begin(), issues.end(), [&](const ValidationIssue& issue) {
            return issue.key == key && issue.problem == "value is not finite";
        });
    };
    check(has("payloadArray[0].group[1]"), "names the non-finite float below an open array");
    check(has("payloadObject.entry[0].db"), "names the non-finite float below an open object");
    Payload good = broken;
    good["payloadArray"][0]["group"][1] = 0.0;
    good["payloadObject"]["entry"][0]["db"] = -6.0;
    good["payloadObject"]["untyped"] = std::string(kRemoteMaxTextLength + 1, 'a');
    good["payloadObject"]["bytes"] = Payload::binary({1, 2, 3});
    good["payloadObject"]["large-local-array"] = std::vector<int>(kRemoteMaxArrayItems + 1, 0);
    check(validateSubmission(descriptor, good).empty(), "local finite values keep binary and larger local inputs");
    check(!validateSubmission(descriptor, good, Bounds::Remote).empty(), "remote bound on open values still applies");
    const auto bytes = encodePayload(broken);
    std::string err;
    const auto decoded = decodeFromLog(bytes, err);
    check(decoded && std::isnan(decoded->at("payloadArray")[0]["group"][1].get<double>()) &&
          std::isinf(decoded->at("payloadObject")["entry"][0]["db"].get<double>()) &&
          encodePayload(*decoded) == bytes,
          "already recorded non-finite CBOR can still be carried");
}

void testNonFiniteRoutingSubmission() {
    section("a non-finite captured route cannot enter the journal");
    Scratch scratch("open-value");
    auto store = freshProject(scratch / "route.adi");
    check(store != nullptr, "routing project created");
    if (!store) return;
    store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) "
                     "VALUES(1,'audio','Source',0),(2,'return','Return',1)");
    OpJournal journal(*store);
    const auto before = journal.count();
    OpRequest request;
    request.opType = "routing.connect";
    request.payload = {{"id", 1}, {"srcKind", "track"}, {"src", 1}, {"dstKind", "track"},
                       {"dst", 2}, {"kind", "send"},
                       {"row", {{"id", 1}, {"src_kind", "track"}, {"src_id", 1},
                                {"dst_kind", "track"}, {"dst_id", 2}, {"kind", "send"},
                                {"gain_db", std::numeric_limits<double>::infinity()}}}};
    const auto applied = journal.commit(request);
    const auto rows = store->db().execAndGet("SELECT COUNT(*) FROM routing").getInt();
    check(!applied.ok && applied.issues.size() == 1 && applied.issues.front().key == "row.gain_db",
          "captured non-finite gain refuses at the submission boundary");
    check(rows == 0 && journal.count() == before, "no routing or journal row survives a refused payload");
    request.payload["row"]["gain_db"] = -6.0;
    request.payload["id"] = 2;
    request.payload["row"]["id"] = 2;
    check(journal.commit(request).ok, "the same captured route with finite gain commits");

    store->db().exec("UPDATE routing SET gain_db=1e999 WHERE id=2");
    OpRequest remove;
    remove.opType = "routing.disconnect";
    remove.payload = {{"id",2}};
    check(journal.commit(remove).ok && History(*store).undo().ok &&
              std::isinf(store->db().execAndGet("SELECT gain_db FROM routing WHERE id=2").getDouble()),
          "Undo still restores an already stored non-finite route");
}

// --- journal -----------------------------------------------------------------

void testApplyAndLog() {
    section("apply + log in one transaction (ADR-0003)");
    Scratch s("apply");
    auto st = freshProject(s / "p.adi");
    check(st != nullptr, "project created");
    if (!st) return;
    OpJournal j(*st);

    OpRequest r;
    r.opType = "track.create";
    r.payload = {{"id", 1}, {"kind", "midi"}, {"name", "Keys"}};
    r.label = "Create track";
    const auto res = j.commit(r);
    check(res.ok, "track.create commits: " + res.error);
    check(res.seqs.size() == 1, "one op row written");

    const auto n = st->db().execAndGet("SELECT COUNT(*) FROM tracks").getInt();
    check(n == 1, "the track exists");
    check(j.count() == 1, "the log has exactly one entry");

    // The inverse was captured BEFORE apply and stored.
    const auto logged = j.recent(1);
    check(logged.size() == 1, "the op reads back");
    check(logged[0].opType == "track.create", "op_type round-trips");
    check(logged[0].payload.at("name") == "Keys", "payload round-trips through CBOR");
    check(logged[0].inverse.has_value(), "an inverse was stored");
    check(logged[0].inverse && logged[0].inverse->at("id") == 1, "the inverse names the track");
}

void testAtomicity() {
    section("atomicity: no half-applied batch");
    Scratch s("atomic");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);

    OpRequest ok1;
    ok1.opType = "track.create";
    ok1.payload = {{"id", 1}, {"kind", "midi"}, {"name", "A"}};
    check(j.commit(ok1).ok, "first track created");

    // A batch where the SECOND op fails. Nothing from it may survive -- not the
    // first op's mutation, and not its log row.
    const std::int64_t opsBefore = j.count();
    OpRequest a, b;
    a.opType = "track.create";
    a.payload = {{"id", 2}, {"kind", "audio"}, {"name", "B"}};
    b.opType = "track.rename";
    b.payload = {{"id", 999}, {"name", "ghost"}};   // no such track
    const OpRequest batch[] = {a, b};
    const auto res = j.commit(batch);

    check(!res.ok, "a batch with a failing op does not commit");
    const auto tracks = st->db().execAndGet("SELECT COUNT(*) FROM tracks").getInt();
    check(tracks == 1, "the first op's mutation was rolled back too, saw " +
                           std::to_string(tracks) + " tracks");
    check(j.count() == opsBefore,
          "and no log rows were left behind describing work that did not happen");

    // Validation failure must not even open a transaction.
    OpRequest badPayload;
    badPayload.opType = "track.create";
    badPayload.payload = {{"id", 3}};   // missing required 'kind'
    const auto vres = j.commit(badPayload);
    check(!vres.ok && !vres.issues.empty(), "an invalid payload is rejected with issues");
    check(st->db().execAndGet("SELECT COUNT(*) FROM tracks").getInt() == 1,
          "a rejected payload changed nothing");
    check(j.count() == opsBefore, "and wrote no log row");
}

void testCommitOptions() {
    section("ADR-0153: the expected head and the before-commit hook run inside the transaction");
    Scratch s("options");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);
    OpRequest t;
    t.opType = "track.create";
    t.payload = {{"id", 1}, {"kind", "midi"}, {"name", "A"}};
    check(j.commit(t).ok, "a first op");
    const auto head = j.headSeq();
    check(head.has_value(), "the head is on it");

    // Stale: the caller built on the root, the project moved on.
    OpRequest u;
    u.opType = "track.create";
    u.payload = {{"id", 2}, {"kind", "audio"}, {"name", "B"}};
    CommitOptions stale;
    stale.expectHead = std::optional<std::int64_t>{};   // the root
    const std::int64_t before = j.count();
    const auto sr = j.commit({&u, 1}, stale);
    check(!sr.ok && sr.stale, "refused as stale: " + sr.error);
    check(sr.headFound == head, "and it says where the head was found");
    check(j.count() == before &&
              st->db().execAndGet("SELECT COUNT(*) FROM tracks").getInt() == 1,
          "nothing written: no op, no log row");

    // The hook writes in the same transaction and sees the txn id.
    CommitOptions good;
    good.expectHead = head;
    std::int64_t seenTxn = -1;
    good.beforeCommit = [&seenTxn](SQLite::Database& db, std::int64_t txn, std::string&) {
        seenTxn = txn;
        db.exec("INSERT INTO agent_requests(txn_id, request, created_utc) VALUES (" +
                std::to_string(txn) + ", 'make a bass track', 0)");
        return true;
    };
    const auto gr = j.commit({&u, 1}, good);
    check(gr.ok, "the expected head matches, so it commits: " + gr.error);
    check(seenTxn == gr.txnId, "the hook was handed this commit's txn id");
    check(st->db().execAndGet("SELECT COUNT(*) FROM agent_requests WHERE txn_id = " +
                              std::to_string(gr.txnId)).getInt() == 1,
          "and its row committed with the op");

    // The hook refuses: everything goes, its own writes included.
    OpRequest v;
    v.opType = "track.create";
    v.payload = {{"id", 3}, {"kind", "audio"}, {"name", "C"}};
    CommitOptions refuse;
    refuse.beforeCommit = [](SQLite::Database& db, std::int64_t txn, std::string& err) {
        db.exec("INSERT INTO agent_requests(txn_id, request, created_utc) VALUES (" +
                std::to_string(txn) + ", 'never', 0)");
        err = "the request could not be recorded";
        return false;
    };
    const std::int64_t before2 = j.count();
    const auto rr = j.commit({&v, 1}, refuse);
    check(!rr.ok && !rr.stale && rr.error == "the request could not be recorded", "refused: " + rr.error);
    check(j.count() == before2 &&
              st->db().execAndGet("SELECT COUNT(*) FROM tracks WHERE id = 3").getInt() == 0,
          "the op and its log row were rolled back");
    check(st->db().execAndGet("SELECT COUNT(*) FROM agent_requests WHERE request = 'never'").getInt() == 0,
          "and so was the hook's own write");
}

// ADR-0161: every op is stamped with its client and a Lamport clock.
void testOpClocks() {
    section("ADR-0161 -- each op has a client and a Lamport clock (SPEC 8.8)");
    Scratch s("clocks");
    auto st = freshProject(s / "p.adi");
    auto hexId = [](const std::string& id) {
        if (id.size() != 32) return false;
        for (const char c : id)
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        return true;
    };
    check(hexId(st->clientId()), "a Store's client is 32 lowercase hex characters: " + st->clientId());
    auto other = freshProject(s / "q.adi");
    check(other->clientId() != st->clientId(), "and two Stores are two clients");
    check(!st->setClientId("0123456789ABCDEF0123456789abcdef") && !st->setClientId("abc") &&
              !st->setClientId("0123456789abcdef0123456789abcdeg"),
          "setClientId refuses anything but 32 lowercase hex characters");
    check(st->setClientId("00000000000000000000000000000abc") &&
              st->clientId() == "00000000000000000000000000000abc",
          "and takes one that is");
    st->setClientLabel("ADI test on this machine");

    OpJournal j(*st);
    std::vector<OpRequest> batch(3);
    for (int i = 0; i < 3; ++i) {
        batch[static_cast<std::size_t>(i)].opType = "track.create";
        batch[static_cast<std::size_t>(i)].payload = {{"id", 10 + i}, {"kind", "audio"}, {"name", "T" + std::to_string(i)}};
    }
    const auto r = j.commit(batch);
    check(r.ok && r.seqs.size() == 3, "a three-op transaction commits: " + r.error);
    auto& db = st->db();
    check(db.execAndGet("SELECT COUNT(*) FROM op_clocks").getInt() == 3,
          "every op has a clock row, written in the same transaction");
    check(db.execAndGet("SELECT COUNT(DISTINCT lamport) FROM op_clocks").getInt() == 3 &&
              db.execAndGet("SELECT MAX(lamport) - MIN(lamport) FROM op_clocks").getInt() == 2,
          "one transaction takes consecutive clocks");
    check(db.execAndGet("SELECT COUNT(*) FROM op_clocks WHERE client_id = '00000000000000000000000000000abc'").getInt() == 3,
          "each stamped with this Store's client");
    check(db.execAndGet("SELECT COUNT(*) FROM op_clients").getInt() == 1 &&
              db.execAndGet("SELECT label FROM op_clients").getString() == "ADI test on this machine",
          "the client is registered once, with its label");

    const std::int64_t before = db.execAndGet("SELECT MAX(lamport) FROM op_clocks").getInt64();
    OpRequest one;
    one.opType = "track.rename";
    one.payload = {{"id", 10}, {"name", "Kick"}};
    check(j.commit(one).ok, "a second commit");
    check(db.execAndGet("SELECT MAX(lamport) FROM op_clocks").getInt64() == before + 1 &&
              db.execAndGet("SELECT COUNT(*) FROM op_clients").getInt() == 1,
          "continues the clock, and registers nothing new");
    const auto logged = j.recent(1);
    check(logged.size() == 1 && logged[0].clientId == st->clientId() && logged[0].lamport == before + 1,
          "recent() reports the op's client and clock");

    // An op older than 1.6 has no clock row and reads as lamport = seq; the
    // next clock goes above it.
    db.exec("INSERT INTO ops(seq, txn_id, ts_utc, actor, op_type) VALUES (1000, 999, 0, 'import', 'track.rename')");
    const auto old = j.recent(1);
    check(old.size() == 1 && old[0].seq == 1000 && old[0].lamport == 1000 && old[0].clientId.empty(),
          "an op without a clock reads as client unknown, lamport = seq");
    OpRequest after;
    after.opType = "track.rename";
    after.payload = {{"id", 11}, {"name", "Snare"}};
    check(j.commit(after).ok, "a commit after it");
    check(j.recent(1).front().lamport > 1000, "and the next clock is above every seq in the file");

    // A refused commit leaves neither a clock nor a client behind.
    auto fresh = freshProject(s / "r.adi");
    OpJournal fj(*fresh);
    CommitOptions refuse;
    refuse.beforeCommit = [](SQLite::Database&, std::int64_t, std::string& err) { err = "no"; return false; };
    check(!fj.commit({&one, 1}, refuse).ok, "a refused commit");
    check(fresh->db().execAndGet("SELECT COUNT(*) FROM op_clocks").getInt() == 0 &&
              fresh->db().execAndGet("SELECT COUNT(*) FROM op_clients").getInt() == 0,
          "rolls its clock and its client row back with the op");

    // A second client on the same file: its own row, and the clock goes on.
    const auto path = st->path();
    const std::int64_t top = db.execAndGet("SELECT MAX(lamport) FROM op_clocks").getInt64();
    check(st->close(), "close the first client");
    st.reset();
    StoreError err = StoreError::Ok;
    auto again = Store::open(path, err);
    check(again && again->clientId() != "00000000000000000000000000000abc", "reopened, it is a new client");
    if (again) {
        OpJournal aj(*again);
        OpRequest third;
        third.opType = "track.rename";
        third.payload = {{"id", 12}, {"name", "Hat"}};
        check(aj.commit(third).ok, "the second client commits");
        check(again->db().execAndGet("SELECT COUNT(*) FROM op_clients").getInt() == 2 &&
                  aj.recent(1).front().lamport == top + 1,
              "two clients in the file, and one clock across both");

        // An op received from another client, with a clock far ahead: the
        // next local op goes past it (Lamport's receive rule), so here the
        // clock and the seq part company.
        auto& adb = again->db();
        adb.exec("INSERT INTO op_clients(client_id, first_seen_utc) VALUES ('ffffffffffffffffffffffffffffffff', 0)");
        adb.exec("INSERT INTO ops(seq, txn_id, ts_utc, actor, op_type) VALUES (2000, 1999, 0, 'remote', 'track.rename')");
        adb.exec("INSERT INTO op_clocks(seq, client_id, lamport) VALUES (2000, 'ffffffffffffffffffffffffffffffff', 5000)");
        OpRequest fourth;
        fourth.opType = "track.rename";
        fourth.payload = {{"id", 12}, {"name", "Ride"}};
        check(aj.commit(fourth).ok, "a commit after a remote op");
        const auto mine = aj.recent(1);
        check(!mine.empty() && mine.front().lamport == 5001 && mine.front().seq == 2001,
              "its clock goes past the remote one (5001) while its seq is 2001");
        bool refused = false;
        try {
            again->db().exec("INSERT INTO op_clocks(seq, client_id, lamport) SELECT 1000, client_id, lamport "
                             "FROM op_clocks ORDER BY lamport DESC LIMIT 1");
        } catch (const std::exception&) {
            refused = true;
        }
        check(refused, "(lamport, client) is unique: it is the op's identity across clients");
    }
}

void testInverseShapes() {
    section("the three inverse shapes (OPS.md 6.2)");
    Scratch s("inverse");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);

    OpRequest create;
    create.opType = "track.create";
    create.payload = {{"id", 1}, {"kind", "midi"}, {"name", "Original"}};
    check(j.commit(create).ok, "created");

    // SYMMETRIC: the inverse is the same op with the previous value.
    OpRequest rename;
    rename.opType = "track.rename";
    rename.payload = {{"id", 1}, {"name", "Renamed"}};
    check(j.commit(rename).ok, "renamed");
    auto logged = j.recent(1);
    check(logged[0].inverse && logged[0].inverse->at("name") == "Original",
          "symmetric inverse carries the value being overwritten");

    // Applying the inverse really does undo it.
    OpRequest undo;
    undo.opType = "track.rename";
    undo.payload = *logged[0].inverse;
    check(j.commit(undo).ok, "the inverse applies");
    const auto name =
        st->db().execAndGet("SELECT name FROM tracks WHERE id=1").getString();
    check(name == "Original", "applying the inverse restored the old name, got " + name);

    // STATE CAPTURE: delete captures enough to rebuild.
    OpRequest del;
    del.opType = "track.delete";
    del.payload = {{"id", 1}};
    check(j.commit(del).ok, "deleted");
    logged = j.recent(1);
    check(st->db().execAndGet("SELECT COUNT(*) FROM tracks").getInt() == 0, "track is gone");
    check(logged[0].inverse && logged[0].inverse->at("kind") == "midi",
          "the capture kept the track's kind");
    check(logged[0].inverse && logged[0].inverse->at("name") == "Original",
          "and its name");

    // And the capture is sufficient: replay it through the paired op.
    OpRequest restore;
    restore.opType = "track.create";
    restore.payload = *logged[0].inverse;
    const auto rr = j.commit(restore);
    check(rr.ok, "the captured state replays through track.create: " + rr.error);
    check(st->db().execAndGet("SELECT name FROM tracks WHERE id=1").getString() == "Original",
          "the track came back intact");
}

void testCallerAllocatedIds() {
    section("ADR-0021 7.3 caller-allocated ids");
    Scratch s("ids");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);

    OpRequest c;
    c.opType = "track.create";
    c.payload = {{"id", 77}, {"kind", "midi"}, {"name", "Seventy-seven"}};
    check(j.commit(c).ok, "created with a caller-chosen id");
    check(st->db().execAndGet("SELECT id FROM tracks").getInt64() == 77,
          "the id is the one the caller chose, not one SQLite picked");

    // Delete then recreate from the capture: the id must be identical, or every
    // later op referencing it points at nothing.
    OpRequest d;
    d.opType = "track.delete";
    d.payload = {{"id", 77}};
    check(j.commit(d).ok, "deleted");
    const auto cap = *j.recent(1)[0].inverse;
    OpRequest again;
    again.opType = "track.create";
    again.payload = cap;
    check(j.commit(again).ok, "recreated");
    check(st->db().execAndGet("SELECT id FROM tracks").getInt64() == 77,
          "redo restores the SAME id -- this is what makes the log replayable");

    // A colliding id is rejected rather than silently reassigned.
    OpRequest clash;
    clash.opType = "track.create";
    clash.payload = {{"id", 77}, {"kind", "audio"}, {"name", "Clash"}};
    check(!j.commit(clash).ok, "a duplicate id is rejected, not reassigned");
}

void testAgentAttribution() {
    section("SPEC 8.1 attribution");
    Scratch s("actor");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);

    OpRequest u;
    u.opType = "track.create";
    u.payload = {{"id", 1}, {"kind", "midi"}, {"name", "Mine"}};
    j.commit(u);

    OpRequest a;
    a.opType = "track.rename";
    a.payload = {{"id", 1}, {"name", "Agent's"}};
    a.actor = Actor::Agent;
    a.actorDetail = "adi-agent/claude-opus-5";
    check(j.commit(a).ok, "agent op commits");

    const auto n = st->db()
        .execAndGet("SELECT COUNT(*) FROM ops WHERE actor='agent'").getInt();
    check(n == 1, "agent ops are queryable by actor");
    const auto detail = st->db()
        .execAndGet("SELECT actor_detail FROM ops WHERE actor='agent'").getString();
    check(detail == "adi-agent/claude-opus-5", "the model is recorded, not just 'agent'");
}

void testBatchSharesTxn() {
    section("a batch is one txn_id (OPS.md 6.4)");
    Scratch s("txn");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);

    OpRequest a, b, c;
    a.opType = "track.create"; a.payload = {{"id",1},{"kind","midi"},{"name","A"}};
    b.opType = "track.create"; b.payload = {{"id",2},{"kind","midi"},{"name","B"}};
    c.opType = "track.setMute"; c.payload = {{"id",1},{"muted",true}};
    const OpRequest batch[] = {a, b, c};
    const auto res = j.commit(batch);
    check(res.ok, "batch commits: " + res.error);
    check(res.seqs.size() == 3, "three rows");

    const auto distinct = st->db()
        .execAndGet("SELECT COUNT(DISTINCT txn_id) FROM ops").getInt();
    check(distinct == 1, "all three share one txn_id, so undo reverts them as one");
}

void testPersistsAcrossReopen() {
    section("the log survives a close (ADR-0003)");
    Scratch s("persist");
    const auto p = s / "p.adi";
    {
        auto st = freshProject(p);
        if (!st) return;
        OpJournal j(*st);
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", 1}, {"kind", "midi"}, {"name", "Persistent"}};
        check(j.commit(r).ok, "committed");
        check(st->close(), "closed cleanly");
    }
    StoreError err = StoreError::Ok;
    auto re = Store::open(p, err);
    check(re != nullptr, "reopened");
    if (!re) return;
    OpJournal j2(*re);
    check(j2.count() == 1, "the op log is still there after a restart");
    const auto logged = j2.recent(1);
    check(logged.size() == 1 && logged[0].payload.at("name") == "Persistent",
          "and its payload still decodes -- this is what in-memory undo cannot do");
}

// --- ADR-0044 / ADR-0065: setParent is composite -----------------------------

void testSetParentMovesRouting() {
    section("ADR-0044 -- parenting rewrites the auto route in the SAME txn");
    Scratch s("setparent");
    auto st = freshProject(s / "p.adi");
    check(st != nullptr, "project created");
    if (!st) return;
    OpJournal j(*st);

    auto mk = [&](std::int64_t id, const char* kind, const char* name) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", kind}, {"name", name}};
        const auto res = j.commit(r);
        check(res.ok, std::string("track.create ") + name + ": " + res.error);
    };
    mk(1, "master", "Master");
    mk(2, "group", "Drums");
    mk(3, "audio", "Kick");

    // A materialised default: Kick -> Master, marked auto.
    st->db().exec(
        "INSERT INTO routing(id, src_kind, src_id, dst_kind, dst_id, kind, origin) "
        "VALUES (10, 'track', 3, 'track', 1, 'main', 'auto')");

    OpRequest r;
    r.opType = "track.setParent";
    r.payload = {{"id", 3}, {"parent", 2}};
    const auto res = j.commit(r);
    check(res.ok, "track.setParent commits: " + res.error);

    const auto parent = st->db().execAndGet(
        "SELECT parent_id FROM tracks WHERE id = 3").getInt64();
    check(parent == 2, "the track is inside the group");

    const auto dst = st->db().execAndGet(
        "SELECT dst_id FROM routing WHERE id = 10").getInt64();
    check(dst == 2,
          "and its output followed, in the same transaction -- there is no "
          "state where it is visually grouped and still routed to master");

    // The row ID is unchanged, which is why this is an UPDATE and not a
    // delete-and-insert: an automation lane owned by that routing row would be
    // orphaned by a new id, and ADR-0021 7.3 forbids taking one from SQLite.
    const auto rows = st->db().execAndGet(
        "SELECT COUNT(*) FROM routing WHERE src_id = 3 AND kind = 'main'").getInt();
    check(rows == 1, "still one main route, the same row");
}

void testSetParentLeavesUserRouting() {
    section("ADR-0044 -- a hand-made route survives every regroup");
    Scratch s("setparent_user");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);

    for (auto [id, kind, name] : {std::tuple<std::int64_t, const char*, const char*>
             {1, "master", "Master"}, {2, "group", "Bus"}, {3, "audio", "Odd"}}) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", kind}, {"name", name}};
        j.commit(r);
    }

    // The user pointed this track somewhere deliberately. origin defaults to
    // 'user', which is the safe default ADR-0044 chose precisely so that a row
    // written by anything that has not thought about this is left alone.
    st->db().exec(
        "INSERT INTO routing(id, src_kind, src_id, dst_kind, dst_id, kind) "
        "VALUES (11, 'track', 3, 'track', 1, 'main')");

    OpRequest r;
    r.opType = "track.setParent";
    r.payload = {{"id", 3}, {"parent", 2}};
    check(j.commit(r).ok, "setParent still commits");

    check(st->db().execAndGet("SELECT parent_id FROM tracks WHERE id = 3").getInt64() == 2,
          "the track moved");
    check(st->db().execAndGet("SELECT dst_id FROM routing WHERE id = 11").getInt64() == 1,
          "and its hand-made route did NOT -- grouping never touches a user row");
    check(st->db().execAndGet("SELECT origin FROM routing WHERE id = 11").getString() == "user",
          "which is what origin='user' is for");
}

void testSetParentUndoRestoresBoth() {
    section("ADR-0065 -- undo restores the parent, and the route follows the rule");
    Scratch s("setparent_undo");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);

    for (auto [id, kind, name] : {std::tuple<std::int64_t, const char*, const char*>
             {1, "master", "Master"}, {2, "group", "Bus"}, {3, "audio", "Kick"}}) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", kind}, {"name", name}};
        j.commit(r);
    }
    st->db().exec(
        "INSERT INTO routing(id, src_kind, src_id, dst_kind, dst_id, kind, origin) "
        "VALUES (12, 'track', 3, 'track', 1, 'main', 'auto')");

    OpRequest r;
    r.opType = "track.setParent";
    r.payload = {{"id", 3}, {"parent", 2}};
    check(j.commit(r).ok, "grouped");
    check(st->db().execAndGet("SELECT dst_id FROM routing WHERE id = 12").getInt64() == 2,
          "routed to the group");

    History h(*st);
    const auto u = h.undo();
    check(u.ok, "undo: " + u.error);

    check(st->db().execAndGet("SELECT parent_id FROM tracks WHERE id = 3").isNull(),
          "the track is out of the group again");
    check(st->db().execAndGet("SELECT dst_id FROM routing WHERE id = 12").getInt64() == 1,
          "and its route is back on the master -- recomputed from the rule, not "
          "restored from a captured id that could have gone stale");
}

void testSetParentRefusesACycle() {
    section("ADR-0065 -- a track cannot be parented into its own descendant");
    Scratch s("setparent_cycle");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);

    for (auto [id, kind, name] : {std::tuple<std::int64_t, const char*, const char*>
             {1, "group", "Outer"}, {2, "group", "Inner"}}) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", kind}, {"name", name}};
        j.commit(r);
    }
    OpRequest in;
    in.opType = "track.setParent";
    in.payload = {{"id", 2}, {"parent", 1}};
    check(j.commit(in).ok, "Inner goes inside Outer");

    // Now put Outer inside Inner. `tracks` CHECKs only id <> parent_id, so
    // nothing in the schema stops this and the graph would have a cycle its
    // topological sort refuses to run.
    OpRequest bad;
    bad.opType = "track.setParent";
    bad.payload = {{"id", 1}, {"parent", 2}};
    const auto res = j.commit(bad);
    check(!res.ok, "refused rather than committed");

    check(st->db().execAndGet("SELECT parent_id FROM tracks WHERE id = 1").isNull(),
          "and nothing was written -- the whole transaction rolled back");

    OpRequest self;
    self.opType = "track.setParent";
    self.payload = {{"id", 1}, {"parent", 1}};
    check(!j.commit(self).ok, "a track cannot be its own parent either");
}

// SC-567 (ADR-0283 d2): an empty audio track becomes a MIDI track and an empty MIDI one an audio
// track, as Live; one that holds anything keeps its kind, and Undo restores the kind exactly.
void testSetKind() {
    section("SC-567 -- track.setKind: only an empty track changes family; Undo restores it");
    Scratch s("set_kind");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);
    const auto commit = [&](const char* type, Payload payload) {
        OpRequest r;
        r.opType = type;
        r.payload = std::move(payload);
        return j.commit(r);
    };
    for (auto [id, kind] : {std::tuple<std::int64_t, const char*>{1, "audio"}, {2, "instrument"}, {3, "group"},
                            {4, "audio"}, {5, "audio"}, {6, "midi"}})
        commit("track.create", {{"id", id}, {"kind", kind}, {"name", kind}});
    const auto kind = [&](int id) {
        return st->db().execAndGet("SELECT kind FROM tracks WHERE id=" + std::to_string(id)).getString();
    };
    History h(*st);
    check(commit("track.setKind", {{"id", 1}, {"kind", "midi"}}).ok && kind(1) == "midi",
          "an empty audio track becomes a MIDI track");
    check(h.undo().ok && kind(1) == "audio" && h.redo().ok && kind(1) == "midi", "Undo and Redo");
    check(commit("track.setKind", {{"id", 2}, {"kind", "audio"}}).ok && kind(2) == "audio" && h.undo().ok &&
              kind(2) == "instrument",
          "an empty instrument track becomes audio, and Undo restores 'instrument' exactly");
    check(!commit("track.setKind", {{"id", 1}, {"kind", "midi"}}).ok &&
              !commit("track.setKind", {{"id", 2}, {"kind", "midi"}}).ok &&
              !commit("track.setKind", {{"id", 4}, {"kind", "instrument"}}).ok &&
              !commit("track.setKind", {{"id", 3}, {"kind", "audio"}}).ok &&
              !commit("track.setKind", {{"id", 4}, {"kind", "group"}}).ok &&
              !commit("track.setKind", {{"id", 99}, {"kind", "midi"}}).ok && kind(4) == "audio" && kind(3) == "group",
          "only audio to MIDI and MIDI to audio; never a group, never into a group, never a missing track");
    commit("clip.create", {{"id", 10}, {"track", 4}, {"kind", "audio"}, {"pos", 0}, {"length", 960}});
    const auto clipRefusal = commit("track.setKind", {{"id", 4}, {"kind", "midi"}});
    check(!clipRefusal.ok && kind(4) == "audio", "a track holding a clip keeps its kind: " + clipRefusal.error);
    commit("clip.create", {{"id", 11}, {"track", 5}, {"kind", "audio"}, {"pos", 0}, {"length", 960}});
    commit("scene.create", {{"id", 100}, {"ord", 0}});
    check(commit("session.setSlotClip", {{"track", 5}, {"scene", 100}, {"clip", 11}}).ok &&
              !commit("track.setKind", {{"id", 5}, {"kind", "midi"}}).ok && kind(5) == "audio",
          "so does one holding a clip in a Session slot");
    st->db().exec("INSERT INTO device_chains(id, track_id) VALUES (50, 6)");
    st->db().exec("INSERT INTO devices(id, chain_id, name) VALUES (51, 50, 'Synth')");
    check(!commit("track.setKind", {{"id", 6}, {"kind", "audio"}}).ok && kind(6) == "midi",
          "and one holding a device");
    st->db().exec("DELETE FROM devices WHERE id = 51");
    check(commit("track.setKind", {{"id", 6}, {"kind", "audio"}}).ok && kind(6) == "audio",
          "the empty chain a deleted device leaves holds nothing");
    // On its own it never leaves what the old kind routed on the new kind: an audio track's input and
    // Audio From, a MIDI track's MIDI To. Cleared first, the track changes kind.
    check(st->db().tableExists("track_inputs"), "a 1.31 song stores Audio From");
    for (auto [id, name] : {std::tuple<std::int64_t, const char*>{7, "audio"}, {8, "midi"}, {9, "audio"}})
        commit("track.create", {{"id", id}, {"kind", name}, {"name", name}});
    check(commit("routing.setTrackAudioInput", {{"id", 7}, {"source", 9}, {"tap", "post_mixer"}}).ok &&
              commit("track.setInput", {{"id", 7}, {"input", "ext:mono:2"}}).ok &&
              commit("routing.connect", {{"id", 70}, {"srcKind", "track"}, {"src", 8}, {"dstKind", "hw_out"},
                                         {"dst", 0}, {"kind", "main"}, {"midiPort", "out:hardware"},
                                         {"midiChannel", 2}}).ok,
          "7 Audio hears 9 Audio and an external input; 8 MIDI plays to MIDI hardware");
    const auto routed = commit("track.setKind", {{"id", 7}, {"kind", "midi"}});
    check(!routed.ok && kind(7) == "audio", "an audio track with an Audio From keeps its kind: " + routed.error);
    check(commit("routing.setTrackAudioInput", {{"id", 7}}).ok && !commit("track.setKind", {{"id", 7}, {"kind", "midi"}}).ok &&
              kind(7) == "audio",
          "and so does one with an input");
    check(commit("track.setInput", {{"id", 7}, {"input", nullptr}}).ok &&
              commit("track.setKind", {{"id", 7}, {"kind", "midi"}}).ok && kind(7) == "midi",
          "with both cleared it becomes a MIDI track");
    check(!commit("track.setKind", {{"id", 8}, {"kind", "audio"}}).ok && kind(8) == "midi" &&
              commit("routing.disconnect", {{"id", 70}}).ok && commit("track.setKind", {{"id", 8}, {"kind", "audio"}}).ok &&
              kind(8) == "audio",
          "a MIDI track playing to MIDI hardware keeps its kind until that route goes");
}


// An agent's routing op reaches the store without the window's preflight. It
// refuses a route that closes a feedback loop as the window and MIDI To do,
// with a reason and nothing written; legal routes still pass and Undo works.
void testAudioRoutingRefusesLoops() {
    section("1.31 -- Audio From and Audio To refuse a feedback loop from an agent");
    Scratch s("routing_loops");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);
    const auto commit = [&](const char* type, Payload payload) {
        OpRequest r;
        r.opType = type;
        r.payload = std::move(payload);
        r.actor = Actor::Agent;
        r.actorDetail = "adi-agent/test";
        return j.commit(r);
    };
    for (auto [id, kind] : {std::tuple<std::int64_t, const char*>{1, "master"}, {21, "audio"}, {22, "audio"},
                            {23, "group"}, {24, "audio"}, {25, "return"}, {26, "audio"}, {27, "audio"}})
        commit("track.create", {{"id", id}, {"kind", kind}, {"name", kind}});
    check(commit("track.setParent", {{"id", 24}, {"parent", 23}}).ok, "24 Audio plays into 23 Group");
    st->db().exec("INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES(60,'track',26,'track',25,'send')");
    st->db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(61,'vst3','loop-test','Synth')");
    st->db().exec("INSERT INTO device_chains(id,track_id) VALUES(62,21)");
    st->db().exec("INSERT INTO devices(id,chain_id,plugin_ref_id,name) VALUES(63,62,61,'Synth')");
    const auto inputs = [&] {
        std::string rows;
        SQLite::Statement q(st->db(), "SELECT track_id,source_track_id,tap FROM track_inputs ORDER BY track_id");
        while (q.executeStep())
            rows += std::to_string(q.getColumn(0).getInt64()) + "<" + std::to_string(q.getColumn(1).getInt64()) +
                    ":" + q.getColumn(2).getString() + " ";
        return rows;
    };
    const auto refuses = [&](const char* type, Payload payload, const std::string& what) {
        const auto before = inputs();
        const auto count = j.count();
        const auto result = commit(type, std::move(payload));
        check(!result.ok && result.error.ends_with("This Audio From source would create a feedback loop.") &&
                  inputs() == before && j.count() == count,
              what + ": " + result.error);
    };

    const auto self = commit("routing.setTrackAudioInput", {{"id", 22}, {"source", 22}, {"tap", "post_fx"}});
    check(!self.ok && inputs().empty(), "a track cannot hear itself: " + self.error);
    check(commit("routing.setTrackAudioInput", {{"id", 22}, {"source", 21}, {"tap", "post_mixer"}}).ok &&
              inputs() == "22<21:post_mixer ",
          "22 Audio hears 21 Audio");
    refuses("routing.setTrackAudioInput", {{"id", 21}, {"source", 22}, {"tap", "pre_fx"}},
            "21 Audio cannot then hear 22 Audio, which hears it");
    check(commit("routing.setTrackAudioInput", {{"id", 27}, {"source", 22}, {"tap", "post_fx"}}).ok,
          "a chain 21 to 22 to 27 is legal");
    refuses("routing.setTrackAudioInput", {{"id", 21}, {"source", 27}, {"tap", "post_mixer"}},
            "and closing it back into 21 Audio is not");
    refuses("routing.setTrackAudioInput", {{"id", 24}, {"source", 23}, {"tap", "post_mixer"}},
            "24 Audio cannot hear the group it plays into");
    refuses("routing.setTrackAudioInput", {{"id", 26}, {"source", 25}, {"tap", "pre_fx"}},
            "26 Audio cannot hear the return its send feeds");
    check(commit("routing.setTrackAudioInput", {{"id", 26}, {"source", 23}, {"tap", "post_mixer"}}).ok,
          "26 Audio may hear the group it does not feed");

    // A plug-in output is a route from its track like any other tap.
    check(commit("routing.setTrackAudioInput", {{"id", 22}}).ok &&
              commit("routing.setTrackAudioInput", {{"id", 27}}).ok,
          "clear 22 and 27");
    check(commit("routing.setTrackAudioInput", {{"id", 21}, {"source", 22}, {"tap", "post_mixer"}}).ok,
          "21 Audio hears 22 Audio");
    refuses("routing.setTrackAudioInput", {{"id", 22}, {"source", 21}, {"tap", "plugin_output"}, {"device", 63},
                                           {"output", 1}},
            "22 Audio cannot hear a plug-in output on 21 Audio, which hears it");
    check(commit("routing.setTrackAudioInput", {{"id", 27}, {"source", 21}, {"tap", "plugin_output"}, {"device", 63},
                                                {"output", 1}}).ok,
          "27 Audio may hear that plug-in output");

    // Audio To: back to Normal restores the edge into the group.
    check(commit("routing.setTrackAudioOutputMode", {{"id", 24}, {"mode", "sends_only"}}).ok &&
              commit("routing.setTrackAudioInput", {{"id", 24}, {"source", 23}, {"tap", "post_mixer"}}).ok,
          "with Sends Only, 24 Audio no longer feeds its group and may hear it");
    const auto mode = [&] {
        return st->db().execAndGet("SELECT coalesce((SELECT mode FROM track_outputs WHERE track_id=24),'normal')")
            .getString();
    };
    const auto back = commit("routing.setTrackAudioOutputMode", {{"id", 24}, {"mode", "normal"}});
    check(!back.ok && back.error.ends_with("This output would create a routing loop.") && mode() == "sends_only",
          "and cannot go back to its group while it hears it: " + back.error);
    check(commit("routing.setTrackAudioOutputMode", {{"id", 24}, {"mode", "ext_out"}, {"ref", "ext:stereo:1"}}).ok &&
              mode() == "ext_out",
          "Ext. Out removes the edge too, so it passes");

    History h(*st);
    check(h.undo().ok && mode() == "sends_only" && h.redo().ok && mode() == "ext_out",
          "Undo and Redo of a legal Audio To pass");
    const auto routed = inputs();
    check(h.undo().ok && h.undo().ok && h.undo().ok && inputs() != routed && h.redo().ok && h.redo().ok &&
              h.redo().ok && inputs() == routed,
          "Undo and Redo of legal Audio From routes pass: " + routed);
}

// A loop can also close through an Audio From from the other side: a track
// moved into a group it hears, a send or an Audio To into a track that hears
// the sender, a MIDI To. Each op refuses the loop it adds. A loop that is
// already stored never blocks an edit that adds none, so it can be repaired.
void testAudioLoopsThroughOtherOps() {
    section("1.31 -- group moves, sends, Audio To and MIDI To refuse an Audio From loop");
    Scratch s("routing_loops_other_ops");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    adi::test::installMidiTrackOutputs(*st);
    OpJournal j(*st);
    const auto request = [](const char* type, Payload payload) {
        OpRequest r;
        r.opType = type;
        r.payload = std::move(payload);
        r.actor = Actor::Agent;
        r.actorDetail = "adi-agent/test";
        return r;
    };
    const auto commit = [&](const char* type, Payload payload) { return j.commit(request(type, std::move(payload))); };
    for (auto [id, kind] : {std::tuple<std::int64_t, const char*>{1, "master"}, {21, "audio"}, {22, "audio"},
                            {23, "group"}, {24, "audio"}, {25, "return"}, {26, "audio"}, {27, "audio"},
                            {28, "audio"}, {31, "midi"}, {32, "midi"}, {33, "audio"}})
        commit("track.create", {{"id", id}, {"kind", kind}, {"name", kind}});
    const auto song = [&] {
        std::string text;
        for (const char* sql : {"SELECT id,coalesce(parent_id,0) FROM tracks ORDER BY id",
                                "SELECT id,src_id,dst_id,kind FROM routing ORDER BY id",
                                "SELECT track_id,source_track_id FROM track_inputs ORDER BY track_id",
                                "SELECT track_id,mode FROM track_outputs ORDER BY track_id",
                                "SELECT track_id,destination_track_id FROM midi_track_outputs ORDER BY track_id"}) {
            SQLite::Statement q(st->db(), sql);
            while (q.executeStep())
                for (int c = 0; c < q.getColumnCount(); ++c) text += q.getColumn(c).getString() + (c + 1 < q.getColumnCount() ? "," : ";");
            text += "|";
        }
        return text;
    };
    // Each refusal is the op's own sentence, so the commit's backstop cannot
    // stand in for a guard that went missing.
    const std::string parentLoop = "track.setParent: This would create a feedback loop.";
    const std::string connectLoop = "routing.connect: This route would create a feedback loop.";
    const std::string sourceLoop = "routing.setTrackAudioInput: This Audio From source would create a feedback loop.";
    const std::string midiLoop = "routing.setMidiTrackOutput: This MIDI destination would create a feedback loop.";
    const auto refuses = [&](const std::vector<OpRequest>& batch, const std::string& sentence, const std::string& what) {
        const auto before = song();
        const auto count = j.count();
        const auto result = j.commit(batch);
        check(!result.ok && result.error.ends_with(sentence) && song() == before && j.count() == count,
              what + ": " + result.error);
    };
    const auto passes = [&](const char* type, Payload payload, const std::string& what) {
        const auto result = commit(type, std::move(payload));
        check(result.ok, what + (result.ok ? "" : ": " + result.error));
    };

    passes("routing.setTrackAudioInput", {{"id", 26}, {"source", 23}, {"tap", "post_mixer"}}, "26 Audio hears 23 Group");
    refuses({request("track.setParent", {{"id", 26}, {"parent", 23}})}, parentLoop,
            "26 Audio cannot then move into the group it hears");
    passes("routing.setTrackAudioInput", {{"id", 22}, {"source", 25}, {"tap", "post_fx"}}, "22 Audio hears 25 Return");
    refuses({request("routing.connect", {{"id", 80}, {"srcKind", "track"}, {"src", 22}, {"dstKind", "track"},
                                         {"dst", 25}, {"kind", "send"}})},
            connectLoop, "22 Audio cannot send to the return it hears");
    passes("routing.setTrackAudioInput", {{"id", 22}, {"source", 21}, {"tap", "post_fx"}}, "22 Audio hears 21 Audio");
    refuses({request("routing.connect", {{"id", 81}, {"srcKind", "track"}, {"src", 22}, {"dstKind", "track"},
                                         {"dst", 21}, {"kind", "main"}})},
            connectLoop, "22 Audio cannot play its Audio To into 21 Audio, which it hears");
    passes("routing.setTrackAudioInput", {{"id", 22}, {"source", 23}, {"tap", "post_mixer"}}, "22 Audio hears 23 Group");
    refuses({request("routing.connect", {{"id", 82}, {"srcKind", "track"}, {"src", 22}, {"dstKind", "track"},
                                         {"dst", 23}, {"kind", "main"}})},
            connectLoop, "22 Audio cannot play its Audio To into the group it hears");
    refuses({request("routing.setTrackAudioInput", {{"id", 27}, {"source", 23}, {"tap", "post_mixer"}}),
             request("track.setParent", {{"id", 27}, {"parent", 23}})},
            parentLoop, "one batch cannot hear a group and then move into it");

    // MIDI To counts the Audio From routes as well: 31 MIDI plays its audio
    // into 33 Audio, 33 hears 32 MIDI, so 31 cannot send MIDI to 32.
    passes("routing.connect", {{"id", 83}, {"srcKind", "track"}, {"src", 33}, {"dstKind", "track"}, {"dst", 31},
                               {"kind", "main"}},
           "33 Audio plays into 31 MIDI");
    passes("routing.setTrackAudioInput", {{"id", 33}, {"source", 32}, {"tap", "post_fx"}}, "33 Audio hears 32 MIDI");
    refuses({request("routing.setMidiTrackOutput", {{"id", 31}, {"destination", 32}, {"channel", 1}})}, midiLoop,
            "31 MIDI cannot send MIDI to 32 MIDI");

    // Legal edits beside those routes still pass.
    passes("track.setParent", {{"id", 28}, {"parent", 23}}, "28 Audio, which hears nothing, moves into the group");
    passes("routing.connect", {{"id", 84}, {"srcKind", "track"}, {"src", 21}, {"dstKind", "track"}, {"dst", 25},
                               {"kind", "send"}},
           "21 Audio sends to the return");
    passes("routing.connect", {{"id", 85}, {"srcKind", "track"}, {"src", 26}, {"dstKind", "track"}, {"dst", 21},
                               {"kind", "main"}},
           "26 Audio plays its Audio To into 21 Audio");

    // A loop stored already, as an older or hand-edited song may hold it:
    // 24 Audio plays into 23 Group and hears it.
    passes("track.setParent", {{"id", 24}, {"parent", 23}}, "24 Audio moves into the group");
    st->db().exec("INSERT INTO track_inputs(track_id,source_track_id,tap) VALUES(24,23,'post_mixer')");
    check(engine::planGraph(rows::readModel(*st)).cycleWithInputs, "the song now holds a loop");
    passes("routing.setTrackAudioInput", {{"id", 27}, {"source", 21}, {"tap", "post_fx"}},
           "an unrelated Audio From still passes");
    passes("routing.setTrackAudioOutputMode", {{"id", 21}, {"mode", "sends_only"}}, "an unrelated Sends Only passes");
    passes("routing.setTrackAudioOutputMode", {{"id", 21}, {"mode", "normal"}}, "and back to Normal");
    for (auto [mode, ref, name] : {std::tuple<rows::TrackAudioOutputMode, const char*, const char*>
             {rows::TrackAudioOutputMode::SendsOnly, "", "Sends Only"},
             {rows::TrackAudioOutputMode::ExtOut, "ext:stereo:1", "Ext. Out"}}) {
        const std::int64_t id = 21;
        const auto edit = prepareTrackAudioOutputMode(*st, std::span{&id, 1}, mode, ref);
        check(edit.ok && edit.requests.size() == 1, std::string("the window prepares ") + name +
                                                        " on an unrelated track: " + edit.error);
    }
    passes("track.setParent", {{"id", 28}, {"parent", nullptr}}, "an unrelated track leaves the group");
    passes("routing.connect", {{"id", 86}, {"srcKind", "track"}, {"src", 27}, {"dstKind", "track"}, {"dst", 25},
                               {"kind", "send"}},
           "an unrelated send passes");
    passes("routing.setTrackAudioInput", {{"id", 24}}, "clearing the loop's own Audio From repairs it");
    check(!engine::planGraph(rows::readModel(*st)).cycleWithInputs, "the loop is gone");
    refuses({request("routing.setTrackAudioInput", {{"id", 24}, {"source", 23}, {"tap", "post_mixer"}})}, sourceLoop,
            "and it cannot be set again");
}

// More edits can close a loop through an Audio From: a main route removed or
// switched off brings back the default edge into the group, a route or a key
// switched back on adds its edge, a key, a deleted track whose input its
// sender then plays into its group, a keyed device moved to another track.
// Each is refused with nothing written. A second loop is refused beside one
// already stored, which can still be repaired.
void testAudioLoopsThroughMoreOps() {
    section("1.31 -- disconnect, switch, keys, delete and device moves refuse an Audio From loop");
    Scratch s("routing_loops_more_ops");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);
    const auto request = [](const char* type, Payload payload) {
        OpRequest r;
        r.opType = type;
        r.payload = std::move(payload);
        r.actor = Actor::Agent;
        r.actorDetail = "adi-agent/test";
        return r;
    };
    const auto commit = [&](const char* type, Payload payload) { return j.commit(request(type, std::move(payload))); };
    for (auto [id, kind] : {std::tuple<std::int64_t, const char*>{1, "master"}, {40, "group"}, {41, "audio"},
                            {42, "audio"}, {43, "audio"}, {44, "audio"}, {45, "audio"}, {46, "audio"},
                            {47, "audio"}, {48, "audio"}, {49, "audio"}, {50, "audio"}, {51, "group"},
                            {54, "audio"}, {55, "audio"}, {56, "audio"}, {57, "audio"}, {58, "audio"},
                            {59, "audio"}})
        commit("track.create", {{"id", id}, {"kind", kind}, {"name", kind}});
    st->db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(61,'vst3','loop-test','Keyed')");
    st->db().exec("INSERT INTO device_chains(id,track_id) VALUES(62,44),(65,46),(67,47)");
    st->db().exec("INSERT INTO devices(id,chain_id,plugin_ref_id,name) VALUES(63,62,61,'Keyed'),(66,67,61,'Keyed')");
    const auto song = [&] {
        std::string text;
        for (const char* sql : {"SELECT id,coalesce(parent_id,0) FROM tracks ORDER BY id",
                                "SELECT id,src_id,dst_id,kind,enabled FROM routing ORDER BY id",
                                "SELECT track_id,source_track_id,tap FROM track_inputs ORDER BY track_id",
                                "SELECT id,chain_id FROM devices ORDER BY id"}) {
            SQLite::Statement q(st->db(), sql);
            while (q.executeStep())
                for (int c = 0; c < q.getColumnCount(); ++c) text += q.getColumn(c).getString() + (c + 1 < q.getColumnCount() ? "," : ";");
            text += "|";
        }
        return text;
    };
    // Each refusal names the loop in the op's own sentence; an op that moves
    // an edge without asking gets the commit's.
    const std::string routeLoop = "This route would create a feedback loop.";
    const std::string sourceLoop = "This Audio From source would create a feedback loop.";
    const std::string editLoop = "This edit would create a feedback loop.";
    const auto refuses = [&](const char* type, Payload payload, const std::string& sentence, const std::string& what) {
        const auto before = song();
        const auto count = j.count();
        const auto result = commit(type, std::move(payload));
        check(!result.ok && result.error.ends_with(sentence) && song() == before && j.count() == count,
              what + ": " + result.error);
    };
    const auto passes = [&](const char* type, Payload payload, const std::string& what) {
        const auto result = commit(type, std::move(payload));
        check(result.ok, what + (result.ok ? "" : ": " + result.error));
    };
    const auto mainRoute = [](std::int64_t id, std::int64_t from, std::int64_t to) {
        return Payload{{"id", id}, {"srcKind", "track"}, {"src", from}, {"dstKind", "track"}, {"dst", to}, {"kind", "main"}};
    };
    const auto keyRoute = [](std::int64_t id, std::int64_t from, std::int64_t device) {
        return Payload{{"id", id}, {"srcKind", "track"}, {"src", from}, {"dstKind", "device"}, {"dst", device},
                       {"kind", "sidechain"}};
    };

    // P1, P2: 41 Audio is in 40 Group, plays to the Main and hears its group.
    passes("track.setParent", {{"id", 41}, {"parent", 40}}, "41 Audio moves into 40 Group");
    passes("routing.connect", mainRoute(90, 41, 1), "41 Audio plays to the Main");
    passes("routing.setTrackAudioInput", {{"id", 41}, {"source", 40}, {"tap", "post_mixer"}}, "41 Audio hears its group");
    refuses("routing.setEnabled", {{"id", 90}, {"enabled", false}}, routeLoop,
            "switching its route off would bring back its edge into the group");
    refuses("routing.disconnect", {{"id", 90}}, routeLoop, "and so would removing it");
    const auto batchRefuses = [&](const std::vector<OpRequest>& batch, const std::string& sentence,
                                  const std::string& what) {
        const auto before = song();
        const auto count = j.count();
        const auto result = j.commit(batch);
        check(!result.ok && result.error.ends_with(sentence) && song() == before && j.count() == count,
              what + ": " + result.error);
    };
    batchRefuses({request("routing.setGain", {{"id", 90}, {"db", -3.0}}), request("routing.disconnect", {{"id", 90}})},
                 "routing.disconnect: " + routeLoop, "a batch that only removes it is judged as a whole and refused");
    // The window's Audio To removes the old route, then connects the new one.
    // Between the two, 41 Audio is back in its group; the commit as a whole is
    // judged, so it moves from the Main to 59 Audio in one edit.
    const auto mainOf41 = [&] {
        return st->db().execAndGet("SELECT group_concat(dst_id) FROM routing WHERE src_id=41 AND kind='main' AND "
                                   "enabled=1").getString();
    };
    auto moved = j.commit(std::vector<OpRequest>{request("routing.disconnect", {{"id", 90}}),
                                                 request("routing.connect", mainRoute(98, 41, 59))});
    check(moved.ok && mainOf41() == "59",
          "41 Audio moves from the Main to 59 Audio in one commit" + (moved.ok ? "" : ": " + moved.error));
    History history(*st);
    check(history.undo().ok && mainOf41() == "1" && history.redo().ok && mainOf41() == "59",
          "Undo puts it back on the Main, and Redo moves it again");
    moved = j.commit(std::vector<OpRequest>{request("routing.setEnabled", {{"id", 98}, {"enabled", false}}),
                                            request("routing.connect", mainRoute(99, 41, 1))});
    check(moved.ok && mainOf41() == "1",
          "switching the route off and connecting the Main is one legal commit too" + (moved.ok ? "" : ": " + moved.error));
    check(history.undo().ok && mainOf41() == "59" && history.redo().ok && mainOf41() == "1",
          "and Undo and Redo pass");
    batchRefuses({request("routing.disconnect", {{"id", 99}}), request("routing.connect", mainRoute(100, 41, 40))},
                 "routing.disconnect: " + routeLoop, "a batch that routes it into its group is still refused");
    batchRefuses({request("routing.setEnabled", {{"id", 99}, {"enabled", false}}),
                  request("routing.setEnabled", {{"id", 98}, {"enabled", true}}),
                  request("routing.setEnabled", {{"id", 98}, {"enabled", false}})},
                 "routing.setEnabled: " + routeLoop, "and so is one that ends with it back in its group");
    // P3: a switched-off route into a track that hears the sender.
    passes("routing.connect", mainRoute(91, 42, 43), "42 Audio plays into 43 Audio");
    passes("routing.setEnabled", {{"id", 91}, {"enabled", false}}, "and is switched off");
    passes("routing.setTrackAudioInput", {{"id", 42}, {"source", 43}, {"tap", "post_fx"}}, "42 Audio hears 43 Audio");
    refuses("routing.setEnabled", {{"id", 91}, {"enabled", true}}, routeLoop, "the route cannot come back on");

    // Keys: 45 Audio keys a device on 44 Audio.
    // The keyed device may be 44's instrument, which a pre_fx tap follows, so
    // no tap is free of the key.
    passes("routing.connect", keyRoute(92, 45, 63), "45 Audio keys a device on 44 Audio");
    refuses("routing.setTrackAudioInput", {{"id", 45}, {"source", 44}, {"tap", "pre_fx"}}, sourceLoop,
            "45 Audio cannot hear 44 Audio before its effects");
    refuses("routing.setTrackAudioInput", {{"id", 45}, {"source", 44}, {"tap", "post_fx"}}, sourceLoop,
            "nor after them");
    passes("routing.setEnabled", {{"id", 92}, {"enabled", false}}, "with the key switched off");
    passes("routing.setTrackAudioInput", {{"id", 45}, {"source", 44}, {"tap", "post_fx"}}, "it may");
    refuses("routing.setEnabled", {{"id", 92}, {"enabled", true}}, routeLoop, "and the key cannot come back on");
    passes("routing.disconnect", {{"id", 92}}, "the key goes");
    refuses("routing.connect", keyRoute(93, 45, 63), routeLoop, "and a new key cannot close the loop");

    // A keyed device moved to a track that hears the key's source.
    passes("routing.connect", keyRoute(94, 48, 66), "48 Audio keys a device on 47 Audio");
    passes("routing.setTrackAudioInput", {{"id", 48}, {"source", 46}, {"tap", "post_fx"}}, "48 Audio hears 46 Audio");
    refuses("device.move", {{"id", 66}, {"chain", 65}, {"ord", 0}}, editLoop, "the keyed device cannot move onto 46 Audio");

    // A deleted track: 50 Audio is in 51 Group, plays to 49 Audio and hears its
    // group. Deleting 49 removes its route and sends it back into the group.
    passes("track.setParent", {{"id", 50}, {"parent", 51}}, "50 Audio moves into 51 Group");
    passes("routing.connect", mainRoute(95, 50, 49), "50 Audio plays to 49 Audio");
    passes("routing.setTrackAudioInput", {{"id", 50}, {"source", 51}, {"tap", "post_mixer"}}, "50 Audio hears its group");
    refuses("track.delete", {{"id", 49}}, editLoop, "49 Audio cannot be deleted while 50 Audio would play into the group it hears");

    // One loop stored, as an older or hand-edited song may hold it.
    st->db().exec("INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES(96,'track',54,'track',55,'main')");
    st->db().exec("INSERT INTO track_inputs(track_id,source_track_id,tap) VALUES(54,55,'post_fx')");
    check(engine::planGraph(rows::readModel(*st)).loopTracks == std::vector<std::int64_t>{54, 55},
          "the song holds a loop of 54 and 55 Audio");
    passes("routing.setTrackAudioInput", {{"id", 58}, {"source", 54}, {"tap", "post_fx"}},
           "58 Audio may hear a track on that loop");
    passes("routing.connect", mainRoute(97, 56, 57), "56 Audio plays into 57 Audio");
    refuses("routing.setTrackAudioInput", {{"id", 56}, {"source", 57}, {"tap", "post_fx"}}, sourceLoop,
            "a second loop is refused beside the first");
    passes("routing.disconnect", {{"id", 96}}, "removing the stored loop's route repairs it");
    check(engine::planGraph(rows::readModel(*st)).loopTracks.empty(), "no loop is left");
}

// A song with no Audio From yet: the journal asks only when a commit stores
// the first one. A device brought back with its rows can carry a listener on
// its plug-in output, and a batch can store an Audio From beside an op that
// moves an edge without asking. Each is refused when it closes a loop.
void testFirstAudioFromThroughCommit() {
    section("1.31 -- a commit that stores the first Audio From cannot close a loop");
    Scratch s("routing_loops_first_input");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);
    const auto request = [](const char* type, Payload payload) {
        OpRequest r;
        r.opType = type;
        r.payload = std::move(payload);
        r.actor = Actor::Agent;
        r.actorDetail = "adi-agent/test";
        return r;
    };
    const auto commit = [&](const char* type, Payload payload) { return j.commit(request(type, std::move(payload))); };
    for (auto [id, kind] : {std::tuple<std::int64_t, const char*>{1, "master"}, {80, "instrument"}, {81, "audio"},
                            {82, "group"}, {83, "audio"}, {84, "audio"}})
        commit("track.create", {{"id", id}, {"kind", kind}, {"name", kind}});
    st->db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(85,'vst3','loop-test','Synth','instrument')");
    st->db().exec("INSERT INTO device_chains(id,track_id) VALUES(86,80)");
    st->db().exec("INSERT INTO devices(id,chain_id,plugin_ref_id,name) VALUES(87,86,85,'Synth')");
    const auto song = [&] {
        std::string text;
        for (const char* sql : {"SELECT id,coalesce(parent_id,0) FROM tracks ORDER BY id",
                                "SELECT id,src_id,dst_id,kind,enabled FROM routing ORDER BY id",
                                "SELECT track_id,source_track_id,tap FROM track_inputs ORDER BY track_id",
                                "SELECT id,chain_id FROM devices ORDER BY id"}) {
            SQLite::Statement q(st->db(), sql);
            while (q.executeStep())
                for (int c = 0; c < q.getColumnCount(); ++c) text += q.getColumn(c).getString() + (c + 1 < q.getColumnCount() ? "," : ";");
            text += "|";
        }
        return text;
    };
    const auto inputs = [&] { return st->db().execAndGet("SELECT count(*) FROM track_inputs").getInt(); };
    const std::string editLoop = "This edit would create a feedback loop.";
    const auto refuses = [&](const std::vector<OpRequest>& batch, const std::string& what) {
        const auto before = song();
        const auto count = j.count();
        const auto result = j.commit(batch);
        check(!result.ok && result.error == editLoop && song() == before && j.count() == count,
              what + ": " + result.error);
    };
    const auto passes = [&](const char* type, Payload payload, const std::string& what) {
        const auto result = commit(type, std::move(payload));
        check(result.ok, what + (result.ok ? "" : ": " + result.error));
    };

    // 81 Audio hears the plug-in output of the instrument on 80. Removing the
    // device removes the listener too; its image keeps it.
    passes("routing.setTrackAudioInput",
           {{"id", 81}, {"source", 80}, {"tap", "plugin_output"}, {"device", 87}, {"output", 1}},
           "81 Audio hears a plug-in output on 80 Instrument");
    const auto image = detail::captureDevice(st->db(), 87);
    passes("device.remove", {{"id", 87}}, "the instrument goes");
    check(inputs() == 0, "and the song holds no Audio From");
    passes("routing.connect", {{"id", 88}, {"srcKind", "track"}, {"src", 81}, {"dstKind", "track"}, {"dst", 80},
                               {"kind", "main"}},
           "81 Audio plays into 80 Instrument");
    refuses({request("device.insert", {{"id", 87}, {"chain", 86}, {"ord", 0}, {"contents", image}})},
            "the instrument cannot come back with a listener that closes the loop");
    passes("routing.disconnect", {{"id", 88}}, "81 Audio plays to the Main again");
    passes("device.insert", {{"id", 87}, {"chain", 86}, {"ord", 0}, {"contents", image}},
           "the instrument comes back with its listener");
    check(inputs() == 1, "and 81 Audio hears it again");
    passes("routing.setTrackAudioInput", {{"id", 81}}, "81 Audio clears its Audio From");

    // 83 Audio is in 82 Group and plays into 84 Audio. One batch hears the
    // group and deletes 84, which sends 83 back into the group.
    passes("track.setParent", {{"id", 83}, {"parent", 82}}, "83 Audio moves into 82 Group");
    passes("routing.connect", {{"id", 89}, {"srcKind", "track"}, {"src", 83}, {"dstKind", "track"}, {"dst", 84},
                               {"kind", "main"}},
           "83 Audio plays into 84 Audio");
    check(inputs() == 0, "the song holds no Audio From");
    refuses({request("routing.setTrackAudioInput", {{"id", 83}, {"source", 82}, {"tap", "post_mixer"}}),
             request("track.delete", {{"id", 84}})},
            "a batch cannot hear the group and then delete the track that kept 83 out of it");
    passes("routing.setTrackAudioInput", {{"id", 83}, {"source", 82}, {"tap", "post_mixer"}},
           "83 Audio may hear its group while it plays into 84");
}

// A track's output back to Normal restores its edge into its group, or a main
// route the mode bypassed. The window's Audio To switches the mode back first,
// then moves the route, so the state between the two may hold a loop the end
// does not. The journal judges the whole commit, with the mode op's sentence.
void testAudioOutputModeThroughCommit() {
    section("1.31 -- Audio To from Sends Only or Ext. Out is judged on the whole commit");
    Scratch s("routing_loops_output_mode");
    auto st = freshProject(s / "p.adi");
    if (!st) return;
    OpJournal j(*st);
    const auto request = [](const char* type, Payload payload) {
        OpRequest r;
        r.opType = type;
        r.payload = std::move(payload);
        r.actor = Actor::Agent;
        r.actorDetail = "adi-agent/test";
        return r;
    };
    const auto commit = [&](const char* type, Payload payload) { return j.commit(request(type, std::move(payload))); };
    for (auto [id, kind] : {std::tuple<std::int64_t, const char*>{1, "master"}, {40, "group"}, {41, "audio"},
                            {42, "audio"}, {43, "audio"}, {44, "audio"}, {45, "audio"}, {46, "audio"},
                            {71, "audio"}, {72, "audio"}, {73, "audio"}})
        commit("track.create", {{"id", id}, {"kind", kind}, {"name", kind}});
    const auto song = [&] {
        std::string text;
        for (const char* sql : {"SELECT id,coalesce(parent_id,0) FROM tracks ORDER BY id",
                                "SELECT id,src_id,dst_id,kind,enabled FROM routing ORDER BY id",
                                "SELECT track_id,source_track_id,tap FROM track_inputs ORDER BY track_id",
                                "SELECT track_id,mode,coalesce(output_ref,'') FROM track_outputs ORDER BY track_id"}) {
            SQLite::Statement q(st->db(), sql);
            while (q.executeStep())
                for (int c = 0; c < q.getColumnCount(); ++c) text += q.getColumn(c).getString() + (c + 1 < q.getColumnCount() ? "," : ";");
            text += "|";
        }
        return text;
    };
    const std::string modeLoop = "routing.setTrackAudioOutputMode: This output would create a routing loop.";
    const auto refuses = [&](const std::vector<OpRequest>& batch, const std::string& what) {
        const auto before = song();
        const auto count = j.count();
        const auto result = j.commit(batch);
        check(!result.ok && result.error == modeLoop && song() == before && j.count() == count,
              what + ": " + result.error);
    };
    const auto passes = [&](const char* type, Payload payload, const std::string& what) {
        const auto result = commit(type, std::move(payload));
        check(result.ok, what + (result.ok ? "" : ": " + result.error));
    };
    const auto mainRoute = [](std::int64_t id, std::int64_t from, std::int64_t to) {
        return Payload{{"id", id}, {"srcKind", "track"}, {"src", from}, {"dstKind", "track"}, {"dst", to}, {"kind", "main"}};
    };
    const auto output = [&](std::int64_t id) {
        SQLite::Statement mode(st->db(), "SELECT mode FROM track_outputs WHERE track_id=?");
        mode.bind(1, id);
        std::string text = mode.executeStep() ? mode.getColumn(0).getString() : "normal";
        SQLite::Statement routes(st->db(), "SELECT dst_id FROM routing WHERE src_id=? AND kind='main' AND enabled=1 "
                                           "ORDER BY id");
        routes.bind(1, id);
        while (routes.executeStep()) text += ">" + routes.getColumn(0).getString();
        return text;
    };
    History history(*st);
    // Moves grouped `id` back to Normal and on to `destination` in the
    // window's order, then checks Undo and Redo.
    const auto moves = [&](std::int64_t id, std::int64_t destination, const std::string& before,
                           const std::string& after, const std::string& what) {
        const auto result = j.commit(std::vector<OpRequest>{
            request("routing.setTrackAudioOutputMode", {{"id", id}, {"mode", "normal"}}),
            request("routing.connect", mainRoute(100 + destination, id, destination))});
        check(result.ok && output(id) == after, what + ": " + output(id) + (result.ok ? "" : " " + result.error));
        if (!result.ok) return;
        check(history.undo().ok && output(id) == before && history.redo().ok && output(id) == after,
              what + ", with Undo and Redo: " + output(id));
        check(history.undo().ok && output(id) == before, what + ", undone again");
    };

    // 41 Audio is in 40 Group, plays Sends Only and hears its group.
    passes("track.setParent", {{"id", 41}, {"parent", 40}}, "41 Audio moves into 40 Group");
    passes("routing.setTrackAudioOutputMode", {{"id", 41}, {"mode", "sends_only"}}, "41 Audio plays Sends Only");
    passes("routing.setTrackAudioInput", {{"id", 41}, {"source", 40}, {"tap", "post_mixer"}}, "41 Audio hears its group");
    refuses({request("routing.setTrackAudioOutputMode", {{"id", 41}, {"mode", "normal"}})},
            "41 Audio cannot go back into the group it hears");
    moves(41, 42, "sends_only", "normal>42", "back to Normal and on to 42 Audio is one legal commit");
    moves(41, 1, "sends_only", "normal>1", "and so is back to Normal and on to the Main");
    refuses({request("routing.setTrackAudioOutputMode", {{"id", 41}, {"mode", "normal"}}),
             request("routing.connect", mainRoute(140, 41, 40))},
            "back to Normal and into its group is still refused");

    // 43 Audio is in 40 Group too, plays to Ext. Out and hears its group.
    passes("track.setParent", {{"id", 43}, {"parent", 40}}, "43 Audio moves into 40 Group");
    passes("routing.setTrackAudioOutputMode", {{"id", 43}, {"mode", "ext_out"}, {"ref", "ext:stereo:1"}},
           "43 Audio plays to Ext. Out");
    passes("routing.setTrackAudioInput", {{"id", 43}, {"source", 40}, {"tap", "post_mixer"}}, "43 Audio hears its group");
    refuses({request("routing.setTrackAudioOutputMode", {{"id", 43}, {"mode", "normal"}})},
            "43 Audio cannot go back into the group it hears");
    moves(43, 44, "ext_out", "normal>44", "back to Normal and on to 44 Audio is one legal commit");
    moves(43, 1, "ext_out", "normal>1", "and so is back to Normal and on to the Main");

    // 45 Audio keeps an old main route to 46 Audio, which Sends Only bypasses,
    // and hears 46. Back to Normal brings the route back; the window removes
    // it in the same commit.
    passes("routing.connect", mainRoute(90, 45, 46), "45 Audio plays into 46 Audio");
    passes("routing.setTrackAudioOutputMode", {{"id", 45}, {"mode", "sends_only"}}, "45 Audio plays Sends Only");
    passes("routing.setTrackAudioInput", {{"id", 45}, {"source", 46}, {"tap", "post_fx"}}, "45 Audio hears 46 Audio");
    refuses({request("routing.setTrackAudioOutputMode", {{"id", 45}, {"mode", "normal"}})},
            "45 Audio cannot go back to its old route into the track it hears");
    const auto old = j.commit(std::vector<OpRequest>{
        request("routing.setTrackAudioOutputMode", {{"id", 45}, {"mode", "normal"}}),
        request("routing.disconnect", {{"id", 90}})});
    check(old.ok && output(45) == "normal", "back to Normal, without the old route, is legal: " + old.error);
    check(old.ok && history.undo().ok && output(45) == "sends_only>46" && history.redo().ok && output(45) == "normal",
          "with Undo and Redo: " + output(45));

    // An op's sentence is kept only when its track is on the new loop. 48 Audio
    // is in 40 Group, plays into 47 Audio and hears its group; 45 Audio plays
    // Sends Only. 45 back to Normal closes nothing, so the commit names the op
    // that did close the loop, or no op when that op leaves no sentence.
    passes("track.create", {{"id", 47}, {"kind", "audio"}, {"name", "audio"}}, "47 Audio");
    passes("track.create", {{"id", 48}, {"kind", "audio"}, {"name", "audio"}}, "48 Audio");
    passes("track.setParent", {{"id", 48}, {"parent", 40}}, "48 Audio moves into 40 Group");
    passes("routing.connect", mainRoute(94, 48, 47), "48 Audio plays into 47 Audio");
    passes("routing.setTrackAudioInput", {{"id", 48}, {"source", 40}, {"tap", "post_mixer"}}, "48 Audio hears its group");
    passes("routing.setTrackAudioOutputMode", {{"id", 45}, {"mode", "sends_only"}}, "45 Audio plays Sends Only again");
    const auto names = [&](const std::vector<OpRequest>& batch, const std::string& sentence, const std::string& what) {
        const auto before = song();
        const auto result = j.commit(batch);
        check(!result.ok && result.error == sentence && song() == before, what + ": " + result.error);
    };
    names({request("routing.setTrackAudioOutputMode", {{"id", 45}, {"mode", "normal"}}),
           request("routing.disconnect", {{"id", 94}})},
          "routing.disconnect: This route would create a feedback loop.",
          "the removed route of 48 Audio closes the loop, not 45 back to Normal");
    names({request("routing.setTrackAudioOutputMode", {{"id", 45}, {"mode", "normal"}}),
           request("track.delete", {{"id", 47}})},
          "This edit would create a feedback loop.",
          "a deleted 47 Audio closes the loop and leaves no sentence of its own");
    passes("routing.setTrackAudioInput", {{"id", 48}}, "48 Audio clears its Audio From");

    // With no Audio From at all: 71 Audio keeps a main route to 72 Audio, which
    // Sends Only bypasses, and 72 plays into 71.
    passes("routing.setTrackAudioInput", {{"id", 41}}, "41 Audio clears its Audio From");
    passes("routing.setTrackAudioInput", {{"id", 43}}, "43 Audio clears its Audio From");
    passes("routing.setTrackAudioInput", {{"id", 45}}, "45 Audio clears its Audio From");
    check(st->db().execAndGet("SELECT count(*) FROM track_inputs").getInt() == 0, "the song holds no Audio From");
    passes("routing.connect", mainRoute(91, 71, 72), "71 Audio plays into 72 Audio");
    passes("routing.setTrackAudioOutputMode", {{"id", 71}, {"mode", "sends_only"}}, "71 Audio plays Sends Only");
    passes("routing.connect", mainRoute(92, 72, 71), "72 Audio plays into 71 Audio");
    refuses({request("routing.setTrackAudioOutputMode", {{"id", 71}, {"mode", "normal"}})},
            "71 Audio cannot go back to a route that closes a loop");
    const auto plain = j.commit(std::vector<OpRequest>{
        request("routing.setTrackAudioOutputMode", {{"id", 71}, {"mode", "normal"}}),
        request("routing.disconnect", {{"id", 91}}), request("routing.connect", mainRoute(93, 71, 73))});
    check(plain.ok && output(71) == "normal>73", "back to Normal and on to 73 Audio is legal: " + plain.error);
    check(plain.ok && history.undo().ok && output(71) == "sends_only>72" && history.redo().ok && output(71) == "normal>73",
          "with Undo and Redo: " + output(71));
}
}  // namespace

int runAll() {
    std::printf("adi_ops_tests -- OPS.md 3-8, ADR-0003/0021/0025\n\n");
    try {
        testRegistry();
    } catch (const std::exception& e) {
        std::printf("  FAIL  registry threw at startup: %s\n", e.what());
        ++g_failures;
    }
    testCodecDeterminism();
    testUnknownFieldDirections();
    testNonFiniteRejected();
    testNonFiniteInOpenFields();
    testNonFiniteRoutingSubmission();
    testApplyAndLog();
    testAtomicity();
    testCommitOptions();
    testOpClocks();
    testInverseShapes();
    testCallerAllocatedIds();
    testAgentAttribution();
    testBatchSharesTxn();
    testPersistsAcrossReopen();
    testSetParentMovesRouting();
    testSetParentLeavesUserRouting();
    testSetParentUndoRestoresBoth();
    testSetParentRefusesACycle();
    testSetKind();
    testAudioRoutingRefusesLoops();
    testAudioLoopsThroughOtherOps();
    testAudioLoopsThroughMoreOps();
    testFirstAudioFromThroughCommit();
    testAudioOutputModeThroughCommit();
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}

// The history of a stranger's song is read back through the same decoder.
void testDeepPayloadIsRefused() {
    for (const auto opener : {std::byte{0x81}, std::byte{0x9F}, std::byte{0x5F}, std::byte{0x7F}}) {
        std::string error;
        const std::vector<std::byte> nested(400000, opener);
        check(!decodeFromLog(nested, error) && !error.empty(), "a payload nested without end is refused with a reason");
    }
}

int main() {
    // Unbuffered, so the last line before a crash survives. On Windows a
    // crashing test binary loses its whole block-buffered stdout, and the
    // harness then prints a blank line where a failure should be -- which is
    // how adi_device_tests' 383 KB overrun looked like a harness glitch for
    // two runs before anyone ran the binary directly.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // OpRegistry::instance() throws if the catalogue is malformed (OPS.md 3).
    // Uncaught, that is abort() -- on Windows a modal dialog that blocks the
    // run rather than reporting it. Catch it and say what is wrong.
    try {
        testDeepPayloadIsRefused();
        return runAll();
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
}
