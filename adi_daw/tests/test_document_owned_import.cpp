// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/applied_batches.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/settings/song_trash_maintenance.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <vector>
#include <cstdio>
#include <fstream>
#include <functional>
#include <stdexcept>

namespace {
using namespace adi;
namespace fs = std::filesystem;
void require(bool passed, const std::string& why) {
    if (!passed) throw std::runtime_error(why);
}
void writeTone(const fs::path& path, float sample) {
    audio::WavWriter waveform(path, 48000, 1, audio::WavFormat::Float32);
    std::array<float, 256> frames;
    frames.fill(sample);
    waveform.write(frames.data(), static_cast<std::uint32_t>(frames.size()));
    waveform.close();
}
void verifyConfiguredAgeMaintenance(Store& store, settings::AppSettings& preferences,
    const media::SongTrashEntry& entry, std::chrono::sys_seconds movedAt) {
    constexpr auto key = "files.trashPurgeDays";
    const auto expired = movedAt + std::chrono::days{31};
    const auto inactive = settings::runSongTrashAgeMaintenance(store, preferences, {}, expired);
    require(inactive.errors.empty() && inactive.removedCount == 0 && fs::is_regular_file(entry.storedPath),
            "the default zero setting preserves an aged acknowledged payload");
    std::string error;
    require(preferences.set(key, 30, {}, error) && preferences.save(error), "save the explicit age opt-in: " + error);
    const settings::AppSettings optedIn(appdata::App::Daw, preferences.file());
    const auto young = settings::runSongTrashAgeMaintenance(store, optedIn, {}, movedAt + std::chrono::days{29});
    require(young.errors.empty() && young.removedCount == 0 && fs::is_regular_file(entry.storedPath),
            "an acknowledged payload younger than the configured age stays in the vault");

    StoreError openError{};
    const auto reopened = Store::open(store.path(), openError);
    require(reopened && !reopened->songTrashLedger() &&
            settings::runSongTrashAgeMaintenance(*reopened, optedIn, {}, expired).removedCount == 0 &&
            fs::is_regular_file(entry.storedPath),
            "the age preference alone never activates an unconfigured Store");
    const auto* lease = store.boundFileLease();
    const auto domain = store.songTrashAdmissionDomain();
    require(lease && domain, "the configured origin supplies the native job domain");
    std::error_code admissionError;
    auto reader = media::ProjectJobAdmission::acquire(lease->path(), lease->identity(), *domain,
        media::ProjectJobAdmissionMode::shared, admissionError);
    require(reader != nullptr, admissionError.message());
    const auto admitted = settings::runSongTrashAgeMaintenance(store, optedIn, {}, expired);
    require(admitted.removedCount == 0 && fs::is_regular_file(entry.storedPath),
            "an admitted job still protects the configured original song");
    reader.reset();

    const auto root = media::projectFolder(store);
    const media::ReferencedFilesResult retained{{{entry.source.relativePath, {}, {}, entry.source.blake3}}, {}};
    const std::array protections{media::MediaReferenceRoot{root, std::cref(retained)}};
    const auto protectedSource = settings::runSongTrashAgeMaintenance(store, optedIn, protections, expired);
    require(protectedSource.errors.empty() && protectedSource.removedCount == 0 && fs::is_regular_file(entry.storedPath),
            "an explicitly supplied protecting root retains the old payload");

    const fs::path unacknowledged = "Unknown source.bin";
    std::ofstream(root / unacknowledged, std::ios::binary) << "unacknowledged fixture bytes";
    const auto digest = media::blake3FileWithRevision(root / unacknowledged, {});
    require(digest.hash && digest.revision && media::moveToSongTrash(root, "FixtureVault",
            {unacknowledged, digest.hash.hex}, *digest.revision,
            [](const auto&, const auto&) { return media::MediaProtection::clear; }, movedAt).status ==
                media::TrashMoveStatus::moved,
            "create another old physical vault payload with no committed ownership receipt");
    const auto raw = media::detail::listSongTrashForRecovery(root, "FixtureVault");
    const auto unknown = std::ranges::find_if(raw.entries, [&](const auto& item) {
        return item.source.relativePath == unacknowledged;
    });
    require(unknown != raw.entries.end(), "locate the unacknowledged payload");
    const auto removed = settings::runSongTrashAgeMaintenance(store, optedIn, {}, expired);
    require(removed.errors.empty() && removed.removedCount == 1 && removed.removedBytes == entry.sizeBytes &&
            !fs::exists(entry.storedPath) && fs::is_regular_file(unknown->storedPath) &&
            store.listSongTrash().entries.empty(),
            "positive age removes only the old acknowledged bytes and consumes their receipt");
}

void defaultCopyEnrolsThroughTheDocument(bool configured, bool testAge = false) {
    test::TempDirectory song{"document_owned_import", "song"};
    test::TempDirectory library{"document_owned_import", "library"};
    const auto project = song.path() / "Song.adi";
    const auto libraryFile = library.path() / "Outside.wav";
    const auto placedInPlace = library.path() / "Use in place.wav";
    writeTone(libraryFile, 0.25f);
    writeTone(placedInPlace, 0.5f);
    StoreError openError{};
    auto created = Store::createNewProject(project, openError);
    require(created != nullptr, toString(openError));
    created.reset();
    std::string documentError;
    auto document = ui::ProjectDocument::open(project, false, {}, documentError);
    require(document != nullptr, documentError);
    auto& db = document->store().db();
    const auto track = db.execAndGet("SELECT id FROM tracks WHERE kind='audio' ORDER BY id LIMIT 1").getInt64();
    const auto key = "test.document.import-ownership";
    const auto ledger = configured ? media::MediaRetirementLedger::forStore(key, document->store()) :
                                     media::MediaRetirementLedger(key);
    std::vector<media::SongTrashRetirementJob> queued;
    if (configured)
        require(document->store().configureSongTrash({"FixtureVault", ledger, 31,
            [&](auto job) { queued.push_back(std::move(job)); }}), "enable configured retirement for this project");
    settings::AppSettings preferences(appdata::App::Daw, song.path() / "preferences.json");
    const auto choices = ui::importChoicesFrom(preferences);
    require(choices.copyIn, "the actual document options copy by default");
    const auto copyJob = document->materialBatchJob({{media::pathUtf8(libraryFile), "Outside"}},
                                                    track, 0, false, choices, {}, 1);
    auto copied = ui::ProjectDocument::prepareMaterialBatch(copyJob);
    require(copied.edit.ok, copied.edit.error);
    const auto commit = [&](auto& material, const auto& job) {
        return configured ? document->commitMaterialBatch(material, job) :
                            document->commitMaterialBatch(material, job, ledger);
    };
    require(commit(copied, copyJob), document->error());
    const auto recorded = ledger.load(db);
    const auto ownedPath = song.path() / "audio/Outside.wav";
    const auto proof = media::blake3FileWithRevision(ownedPath, {});
    require(recorded.owned.size() == 1 && recorded.owned.front().source.relativePath == "audio/Outside.wav" &&
            proof.hash && proof.hash.hex == recorded.owned.front().source.blake3 &&
            proof.revision == recorded.owned.front().revision,
            "the normal document import commits one exact durable receipt with its copied clip");
    require(document->ops().undo().ok && ledger.load(db).owned.size() == 1 && fs::exists(ownedPath),
            "Undo preserves the copy and its provenance for the retained line");
    require(document->synchronise(), document->error());
    const auto referenceJob = document->materialBatchJob({{media::pathUtf8(placedInPlace), "Use in place"}},
                                                         track, 0, false, {}, {}, 2);
    auto referenced = ui::ProjectDocument::prepareMaterialBatch(referenceJob);
    require(referenced.edit.ok && commit(referenced, referenceJob), document->error());
    require(ledger.load(db).owned.size() == 1 && fs::is_regular_file(placedInPlace),
            "the document callback adds no claim for an explicit use-in-place import");
    if (!configured) return;

    History history(document->store());
    const auto branches = history.branches();
    const auto departed = std::ranges::find_if(branches, [](const auto& branch) { return !branch.isCurrent; });
    require(departed != branches.end() && queued.empty() && history.dropBranch(departed->id).ok &&
            queued.size() == 1, "ordinary document import, Undo and branch drop dispatch one configured retirement");
    const std::chrono::sys_seconds now{std::chrono::seconds(123456)};
    require(queued.front().run({}, now).moved == 1 && !fs::exists(ownedPath) && fs::is_regular_file(placedInPlace),
            "the bound worker only moves the managed copied audio");
    const auto listing = document->store().listSongTrash();
    require(listing.error.empty() && listing.entries.size() == 1 &&
            listing.entries.front().source.relativePath == "audio/Outside.wav",
            "the document can list the managed bytes through its configured Store");
    if (testAge) {
        verifyConfiguredAgeMaintenance(document->store(), preferences, listing.entries.front(), now);
        require(fs::is_regular_file(placedInPlace), "age maintenance leaves the library source untouched");
    } else {
        require(document->store().emptySongTrash({}).removedCount == 1 && fs::is_regular_file(placedInPlace),
                "explicit configured Empty leaves the library source untouched");
    }
}
class CompactionObserver final : public AppliedObserver {
public:
    std::function<void()> afterEdit;
    void committed(std::shared_ptr<const AppliedBatch>) override { afterEdit(); }
    void sourceInvalidated(const AppliedSource&, AppliedSourceInvalidation) override {}
};

void editAutomaticallyRetiresCompactedAudio(bool grouped) {
    test::TempDirectory song{"automatic_retirement", "song"};
    test::TempDirectory library{"automatic_retirement", "library"};
    const auto project = song.path() / "Song.adi";
    const auto external = library.path() / "Outside.wav";
    const auto kept = song.path() / "audio" / "Outside.wav";
    writeTone(external, 0.25f);
    StoreError openError{};
    auto created = Store::createNewProject(project, openError);
    require(created != nullptr, toString(openError));
    created.reset();
    std::string error;
    auto document = ui::ProjectDocument::open(project, false, {}, error);
    require(document != nullptr, error);

    auto& store = document->store();
    auto& db = store.db();
    const auto origin = appliedSource(store);
    const auto ledger = media::MediaRetirementLedger::forStore("test.document.automatic-retirement", store);
    std::vector<media::SongTrashRetirementJob> queued;
    std::vector<std::string> order;
    bool refuseDispatch = grouped;
    auto observer = std::make_shared<CompactionObserver>();
    require(store.configureSongTrash({"FixtureVault", ledger, 33, [&](auto job) {
        StoreError observerError{};
        const auto reader = Store::open(project, observerError, true);
        if (!reader || ledger.forReopenedStore(*reader).load(reader->db()).pending.size() != 1 ||
            !fs::is_regular_file(kept))
            throw std::runtime_error("dispatch must see one committed intent before the move");
        order.emplace_back("dispatch");
        if (refuseDispatch) throw std::runtime_error("fixture enqueue refused");
        queued.push_back(std::move(job));
    }}), "opt in to retirement before default import");

    const auto track = db.execAndGet("SELECT id FROM tracks WHERE kind='audio' ORDER BY id LIMIT 1").getInt64();
    settings::AppSettings preferences(appdata::App::Daw, song.path() / "preferences.json");
    const auto job = document->materialBatchJob({{media::pathUtf8(external), "Outside"}},
        track, 0, false, ui::importChoicesFrom(preferences), {}, 1);
    auto copy = ui::ProjectDocument::prepareMaterialBatch(job);
    require(copy.edit.ok && document->commitMaterialBatch(copy, job), document->error());
    require(ledger.load(db).owned.size() == 1 && fs::is_regular_file(kept) && queued.empty(),
            "normal import enrolls the actual song-side copy");

    OpJournal journal(store);
    auto request = [](std::string type, Payload payload) {
        OpRequest op;
        op.opType = std::move(type);
        op.payload = std::move(payload);
        return op;
    };
    const auto clip = db.execAndGet("SELECT id FROM clips").getInt64();
    const auto mediaId = db.execAndGet("SELECT id FROM media_files").getInt64();
    require(journal.commit(request("clip.delete", {{"id", clip}})).ok &&
            journal.commit(request("media.unlink", {{"id", mediaId}})).ok &&
            journal.commit(request("project.setName", {{"name", "Before pressure"}})).ok,
            "drop the live references and place them behind a later journal edit");
    const auto inventory = media::referencedFiles(store);
    require(inventory && std::ranges::any_of(inventory.references, [](const auto& item) {
                return item.relativePath == fs::path("audio") / "Outside.wav";
            }) && ledger.load(db).pending.empty(), "Undo still protects the imported copy before compaction");
    {
        SQLite::Transaction writer(db);
        UndoRetentionPolicy policy;
        policy.maxTransactions = 1;
        history_detail::writeUndoPolicy(db, policy);
        writer.commit();
    }

    const auto headBefore = journal.headSeq();
    const auto sequenceBefore = origin.sequence();
    bool sawCommittedIntent = false;
    bool listenerReentryRefused = false;
    observer->afterEdit = [&] {
        if (ledger.load(db).pending.empty()) return;
        sawCommittedIntent = fs::is_regular_file(kept) && origin.sequence() > sequenceBefore;
        listenerReentryRefused = !journal.commit(request("project.setName", {{"name", "Illegal reentry"}})).ok;
        order.emplace_back("applied");
    };
    const auto observing = origin.observe(observer);
    require(observing.ok, observing.error);

    const std::array pressure{
        request("project.setName", {{"name", "Pressure"}}),
        request("project.setName", {{"name", "Grouped pressure"}})
    };
    const std::array<std::size_t, 2> groupEnds{1, 2};
    const auto submitPressure = [&](const CommitOptions& options = {}) {
        return grouped ? journal.commitGrouped(pressure, groupEnds, options)
                       : journal.commit(std::span(pressure).first(1), options);
    };
    bool sawTentativeIntent = false;
    CommitOptions veto;
    veto.beforeCommit = [&](SQLite::Database& writer, std::int64_t, std::string& refusal) {
        sawTentativeIntent = ledger.load(writer).pending.size() == 1;
        refusal = "veto outer edit";
        return false;
    };
    const auto vetoed = submitPressure(veto);
    require(!vetoed.ok && vetoed.error == "veto outer edit" && sawTentativeIntent &&
                journal.headSeq() == headBefore && origin.sequence() == sequenceBefore &&
                ledger.load(db).pending.empty() && fs::is_regular_file(kept) && order.empty() && queued.empty(),
            "outer edit veto rolls back a real tentative compaction intent and publishes nothing");

    const auto committed = submitPressure();
    const auto expectedJobs = grouped ? 0u : 1u;
    require(committed.ok && sawCommittedIntent && listenerReentryRefused &&
            order == std::vector<std::string>{"applied", "dispatch"} && queued.size() == expectedJobs &&
            ledger.load(db).pending.size() == 1,
            "normal edit-triggered compaction dispatches one durable intent after applied listeners");
    require(grouped ? committed.retentionWarning.find("fixture enqueue refused") != std::string::npos
                    : committed.retentionWarning.empty(),
            "enqueue refusal reports a warning while the grouped edit remains committed");
    require(journal.commit(request("project.setName", {{"name", "Further pressure"}})).ok &&
            order == std::vector<std::string>{"applied", "dispatch", "applied"} && queued.size() == expectedJobs &&
            ledger.load(db).pending.size() == 1,
            "compacting unrelated later edits leaves the one pending intent in the queue");
    if (grouped) {
        refuseDispatch = false;
        require(store.dispatchSongTrash() && queued.size() == 1 && order.back() == "dispatch",
                "the failed enqueue leaves a durable intent for explicit retry");
    }

    const std::chrono::sys_seconds now{std::chrono::seconds(123456)};
    require(queued.front().run({}, now).moved == 1 && !fs::exists(kept) && fs::is_regular_file(external) &&
            store.listSongTrash().entries.size() == 1,
            "the one queued job retires the discarded copy and leaves its external source");
}
void normalArrangementRecordingEnrolsOwnedAudio(bool configured) {
    test::TempDirectory song{"document_recording_ownership", "song"};
    const auto project = song.path() / "Song.adi";
    std::string error;
    auto document = ui::ProjectDocument::open(project, true, {}, error);
    require(document != nullptr, error);
    auto& store = document->store();
    auto& db = store.db();
    const auto ledger = media::MediaRetirementLedger::forStore("test.document.recording-ownership", store);
    if (configured)
        require(store.configureSongTrash({"FixtureVault", ledger, 43, [](auto) {}}),
                "configure ownership before the normal recording owner hands off its take");

    document->prepare(48000, 64);
    document->setInputChannels(1);
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", db.execAndGet("SELECT id FROM tracks WHERE kind='audio' ORDER BY id LIMIT 1").getInt64()},
                   {"armed", true}};
    require(document->ops().submit(arm).ok && document->synchronise(), "arm the default audio input");
    require(document->startRecording(0, 1, false), document->error());

    std::array<float, 64> input, left{}, right{};
    input.fill(0.125f);
    const float* inputs[]{input.data()};
    float* outputs[]{left.data(), right.data()};
    engine::AudioIo block;
    block.in = inputs;
    block.numIn = 1;
    block.out = outputs;
    block.numOut = 2;
    block.frames = 64;
    for (int index = 0; index != 6; ++index) {
        block.streamTimeSamples = index * block.frames;
        document->process(block);
    }
    document->stopRecording();
    document->release();
    require(document->settleRecording(), "settle the normal staged Arrangement take");
    const auto take = document->takeLanded();
    require(take && take->ok && take->clips.size() == 1, take ? take->message : "no Arrangement take landed");
    const auto path = media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files").getString());
    const auto file = media::projectFolder(store) / path;
    const auto proof = media::blake3FileWithRevision(file, {});
    const auto state = ledger.load(db);
    require(proof.hash && proof.revision && state.pending.empty() && state.owned.size() == (configured ? 1u : 0u),
            "configured staged Arrangement take enrolls exactly one fresh native WAV");
    if (configured) {
        const auto& owned = state.owned.front();
        require(owned.source.relativePath == path && owned.source.blake3 == proof.hash.hex &&
                owned.revision == *proof.revision,
                "the ordinary take stores its exact publication locator, BLAKE3 and native revision");
    }
    require(document->ops().undo().ok && fs::is_regular_file(file) &&
            ledger.load(db).owned.size() == state.owned.size() && document->ops().redo().ok,
            "Undo retains the owned take with its receipt for Redo");
}
} // namespace

int main() {
    try {
        defaultCopyEnrolsThroughTheDocument(false);
        defaultCopyEnrolsThroughTheDocument(true);
        defaultCopyEnrolsThroughTheDocument(true, true);
        editAutomaticallyRetiresCompactedAudio(false);
        editAutomaticallyRetiresCompactedAudio(true);
        normalArrangementRecordingEnrolsOwnedAudio(false);
        normalArrangementRecordingEnrolsOwnedAudio(true);
        std::puts("PASS project document import and recording enroll only owned publications");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}
