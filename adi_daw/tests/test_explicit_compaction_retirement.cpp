// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/retirement_ledger.hpp"
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace adi;
namespace fs = std::filesystem;
constexpr auto key = "tests.explicit-compaction.retirement";
constexpr auto relative = "audio/take.wav";
int checks = 0;
int failures = 0;

void check(bool valid, const std::string& description) {
    ++checks;
    if (!valid) {
        ++failures;
        std::printf("FAIL %s\n", description.c_str());
    }
}
void require(bool valid, const std::string& assertion) {
    if (!valid) throw std::runtime_error(assertion);
}
struct Fixture {
    test::TempDirectory dir{"explicit_compaction_retirement", "song"};
    fs::path root = fs::canonical(dir.path());
    std::unique_ptr<Store> store;
    media::MediaRetirementLedger ledger{key};
    media::OwnedMediaRevision owned;

    explicit Fixture(bool configured = false) {
        StoreError error{};
        store = Store::createEmpty(root / "Song.adi", error);
        require(bool(store), "create fixture project");
        if (configured) ledger = media::MediaRetirementLedger::forStore(key, *store);
        fs::create_directory(root / "audio");
        db().exec("INSERT INTO project(id,name) VALUES(1,'Original')");
        const auto stage = root / "stage.wav";
        {
            audio::WavWriter wave(stage, 48000, 1, audio::WavFormat::Float32);
            const std::array<float, 4> samples{0.25f, -0.25f, 0.125f, -0.125f};
            wave.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        }
        const auto published = media::publishFile(stage, root / relative, {}, media::PublishPolicy::AtomicOnly);
        const auto digest = media::blake3FileWithRevision(root / relative, {});
        require(published.status == media::PublishStatus::published && digest.hash && digest.revision.has_value(),
                "publish and identify owned waveform");
        owned = {{relative, digest.hash.hex}, *digest.revision};
        {
            SQLite::Transaction transaction(db());
            require(ledger.recordPublication(db(), owned, published), "record owned waveform");
            transaction.commit();
        }
        const auto imported = media::importMedia(*store, root / relative, 10, 0);
        require(imported.ok, "import waveform: " + imported.error);
        edit("media.unlink", {{"id", 10}});
        edit("project.setName", {{"name", "Later"}});
        require(refers(), "the compactable Undo history is the last root for the file");
    }

    SQLite::Database& db() { return store->db(); }
    void edit(const char* type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        const auto result = OpJournal(*store).commit(request);
        require(result.ok, result.error);
    }
    bool refers() {
        const auto current = media::referencedFiles(*store);
        require(bool(current), current.error);
        return std::ranges::any_of(current.references, [&](const auto& ref) {
            return ref.relativePath == relative && ref.blake3 == owned.source.blake3;
        });
    }
    bool untouched() {
        const auto digest = media::blake3FileWithRevision(root / relative, {});
        return digest.hash && digest.hash.hex == owned.source.blake3 && digest.revision == owned.revision;
    }
};

void explicitCompaction(bool setPolicy, bool configured) {
    Fixture f(configured);
    History history(*f.store);
    std::string endpoint = setPolicy ? "setUndoRetentionPolicy" : "compactUndo";
    if (configured) endpoint += " using the configured Store";
    std::vector<media::SongTrashRetirementJob> queued;
    if (configured) {
        require(f.store->configureSongTrash({"FixtureTrash", f.ledger, 29, [&](auto job) {
            StoreError openError{};
            const auto observer = Store::open(f.store->path(), openError, true);
            require(observer && f.ledger.forReopenedStore(*observer).load(observer->db()).pending.size() == 1,
                    "compaction dispatch observes the committed intent");
            queued.push_back(std::move(job));
        }}), "capture one song retirement configuration for explicit compaction");
    }
    UndoRetentionPolicy policy;
    const auto invoke = [&] {
        if (configured) return setPolicy ? history.setUndoRetentionPolicy(policy) : history.compactUndo();
        return setPolicy ? history.setUndoRetentionPolicy(policy, f.ledger) : history.compactUndo(f.ledger);
    };
    const auto head = history.head();
    const auto count = OpJournal(*f.store).count();
    const auto base = history.readTimeline().baseSeq;
    f.db().exec("CREATE TEMP TRIGGER veto_explicit_retirement BEFORE UPDATE OF value ON adi_meta "
                "WHEN NEW.key='" + std::string(key) + "' "
                "BEGIN SELECT RAISE(ABORT,'explicit retirement stage veto'); END");

    const auto noChange = invoke();
    check(noChange.ok && noChange.removedOps == 0 && noChange.retention.transactions == count &&
              f.refers() && f.ledger.load(f.db()).pending.empty() && f.untouched() && queued.empty(),
          endpoint + " no-op reports full retention counts and never stages a file");

    policy.maxTransactions = 2;
    if (!setPolicy) {
        // Persist the pressure without invoking the policy setter's own compaction.
        SQLite::Transaction transaction(f.db());
        history_detail::writeUndoPolicy(f.db(), policy);
        transaction.commit();
    }
    const auto retainedLimit = history_detail::undoPolicy(f.db()).maxTransactions;
    const auto vetoed = invoke();
    check(!vetoed.ok && vetoed.error.find("explicit retirement stage veto") != std::string::npos,
          endpoint + " fails when the pending retirement write is vetoed");
    check(history.head() == head && OpJournal(*f.store).count() == count && history.readTimeline().baseSeq == base &&
              history_detail::undoPolicy(f.db()).maxTransactions == retainedLimit && f.refers() &&
              f.ledger.load(f.db()).pending.empty() && f.untouched() && queued.empty(),
          endpoint + " veto rolls back policy, journal, checkpoint and retirement intent");
    if (vetoed.ok) return;

    f.db().exec("DROP TRIGGER veto_explicit_retirement");
    const auto compacted = invoke();
    const auto pending = f.ledger.load(f.db()).pending;
    check(compacted.ok && compacted.removedOps > 0 && history.head() == head &&
              history_detail::undoPolicy(f.db()).maxTransactions == 2 && !f.refers() && pending.size() == 1 &&
              pending.front().source.relativePath == relative && pending.front().revision == f.owned.revision &&
              pending.front().source.blake3 == f.owned.source.blake3 && f.untouched(),
          endpoint + " commits compaction and its exact pending proof without moving the file");
    check(queued.size() == (configured ? 1u : 0u), endpoint + " dispatches one job after committed compaction");
    const auto repeated = invoke();
    check(repeated.ok && repeated.removedOps == 0 && f.ledger.load(f.db()).pending.size() == 1 && f.untouched() &&
              queued.size() == (configured ? 1u : 0u),
          endpoint + " repeated no-op retains one durable intent and the original waveform");
}

void defaultDoesNotStage() {
    Fixture f;
    History history(*f.store);
    UndoRetentionPolicy policy;
    policy.maxTransactions = 2;
    const auto result = history.setUndoRetentionPolicy(policy);
    const auto repeated = history.compactUndo();
    check(result.ok && result.removedOps > 0 && repeated.ok && !f.refers() &&
              f.ledger.load(f.db()).pending.empty() && f.untouched(),
          "the original History entry points compact without opting into retirement");
}
} // namespace

int main() {
    for (bool setPolicy : {false, true}) {
        try {
            explicitCompaction(setPolicy, false);
            explicitCompaction(setPolicy, true);
        } catch (const std::exception& error) {
            check(false, error.what());
        }
    }
    try {
        defaultDoesNotStage();
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("explicit compaction retirement: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
