// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/freeze_state.hpp"
#include "adi/media/retirement_ledger.hpp"
#include "adi/ui/project_document.hpp"
#include "freeze_fixture.hpp"
#include <algorithm>
#include <chrono>
#include <thread>

namespace {
void finishTrackRender(ui::ProjectDocument& document, std::int64_t& tick, std::string_view message) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (document.trackRenderRunning() && std::chrono::steady_clock::now() < deadline) {
        document.tick(++tick);
        if (document.trackRenderRunning())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto status = document.takeTrackRenderStatus();
    if (!status || *status != message)
        throw std::runtime_error(status.value_or("Track render did not settle"));
}

bool ownedAndVerified(Store& store, const media::MediaRetirementLedger& ledger, std::int64_t id) {
    const auto row = media::mediaRow(store.db(), id);
    const auto claims = ledger.load(store.db()).owned;
    const auto relative = media::pathFromUtf8(row.at("rel_path").get<std::string>());
    const auto hash = row.at("hash_blake3").get<std::string>();
    const auto found = std::ranges::find_if(claims, [&](const auto& claim) {
        return claim.source.relativePath == relative && claim.source.blake3 == hash;
    });
    if (found == claims.end()) return false;
    const auto current = media::blake3FileWithRevision(
        media::projectFolder(store) / found->source.relativePath, {});
    return current.hash && current.hash.hex == found->source.blake3 && current.revision == found->revision;
}

void documentFreezeRecipe() {
    Project fixture;
    const auto file = fixture.store->path();
    fixture.store.reset();
    Counts counts;
    bool alternateOutput = false;
    const auto baseLoader = fixture.loader(counts);
    const auto loader = [&](const engine::DeviceRequest& request, std::string& loadError) {
        auto instance = baseLoader(request, loadError);
        // Model a plug-in returning different audio under the same identity and recipe.
        if (alternateOutput && request.device->id == 3)
            static_cast<Delayed&>(*instance).index = 1;
        return instance;
    };
    std::string error;
    auto document = ui::ProjectDocument::open(file, false, loader, error);
    if (!document)
        throw std::runtime_error(error);
    document->prepare(48000, 128);
    document->configureFreezeTail(0.015625);
    const auto ledger = std::make_shared<media::MediaRetirementLedger>("tests.document.freeze.recipe");
    document->configureTrackRenderRetirement(ledger);
    std::int64_t tick = 0;
    const auto freezeTrack = [&](bool again = false) {
        if (!(again ? document->freezeTrackAgain(1) : document->freezeTrack(1)))
            throw std::runtime_error(document->error());
        finishTrackRender(*document, tick, "Freeze Track complete.");
        return freeze::state(document->store().db(), 1).at("render");
    };
    const auto verifiedTaps = [&document](const Payload& frozen) {
        for (const auto* field : {"pre_media_id", "post_media_id"}) {
            const auto row = media::mediaRow(document->store().db(), frozen.at(field).get<std::int64_t>());
            std::string reason;
            if (media::resolveMedia(media::projectFolder(document->store()), row, reason).empty()) return false;
        }
        return true;
    };
    const auto first = freezeTrack();
    const auto initiallyProcessed = counts.frames;
    check(initiallyProcessed[2] > 0 && verifiedTaps(first),
          "document Freeze processes a real effect and keeps verified WAVs on its first job");
    const auto ownsTaps = [&](const Payload& render) {
        return ownedAndVerified(document->store(), *ledger, render.at("pre_media_id").get<std::int64_t>()) &&
               ownedAndVerified(document->store(), *ledger, render.at("post_media_id").get<std::int64_t>());
    };
    const auto ownedBefore = ledger->load(document->store().db()).owned.size();
    check(ownsTaps(first) && ownedBefore == 2, "first Freeze enrolls each newly published native revision");
    if (!document->unfreezeTrack(1))
        throw std::runtime_error(document->error());

    const auto headBeforeSecond = OpJournal(document->store()).headSeq();
    const auto second = freezeTrack();
    check(counts.frames == initiallyProcessed && first == second && verifiedTaps(second),
          "an independent document Freeze reuses both verified kept taps and processes zero DSP frames");
    check(ownsTaps(second) && ledger->load(document->store().db()).owned.size() == ownedBefore,
          "refreeze reuses existing enrollment without replacing either native revision");
    const auto headAfterSecond = OpJournal(document->store()).headSeq();
    check(headBeforeSecond != headAfterSecond && document->ops().undo().ok && document->synchronise() &&
              OpJournal(document->store()).headSeq() == headBeforeSecond &&
              freeze::state(document->store().db(), 1).at("render").is_null(),
          "the reused Freeze commits exactly one Undo step");
    const auto processedBeforeRedo = counts.frames;
    check(document->ops().redo().ok && document->synchronise() &&
              OpJournal(document->store()).headSeq() == headAfterSecond &&
              freeze::state(document->store().db(), 1).at("render") == second && counts.frames == processedBeforeRedo,
          "Redo restores the kept taps without calling the render worker");
    check(ownsTaps(second) && ledger->load(document->store().db()).pending.empty(),
          "Undo and Redo preserve the kept freeze receipts without creating a retirement intent");
    if (!document->unfreezeTrack(1))
        throw std::runtime_error(document->error());

    alternateOutput = true;
    const auto beforeAgain = OpJournal(document->store()).headSeq();
    const auto fresh = freezeTrack(true);
    const auto processedAgain = counts.frames;
    const auto againHead = OpJournal(document->store()).headSeq();
    check(processedAgain[1] > processedBeforeRedo[1] && fresh != second && verifiedTaps(fresh),
          "explicit Render Again skips the same recipe's kept output and runs DSP");
    check(beforeAgain != againHead && document->ops().undo().ok && document->synchronise() &&
          freeze::state(document->store().db(), 1).at("render").is_null() &&
          OpJournal(document->store()).headSeq() == beforeAgain && document->ops().redo().ok &&
          document->synchronise() && OpJournal(document->store()).headSeq() == againHead &&
          freeze::state(document->store().db(), 1).at("render") == fresh && counts.frames == processedAgain,
          "Render Again writes one ordinary Freeze step and Undo or Redo never runs DSP");
    check(ownsTaps(second) && ownsTaps(fresh) && ledger->load(document->store().db()).pending.empty(),
          "Render Again keeps both revisions available to history");

    if (!document->unfreezeTrack(1))
        throw std::runtime_error(document->error());
    alternateOutput = false;
    const auto regular = freezeTrack();
    check(counts.frames == processedAgain && regular == fresh && regular != second && verifiedTaps(regular),
          "ordinary Freeze next reuses the newly committed recipe without processing DSP");
}

void documentBounceRetirement() {
    Project fixture;
    const auto file = fixture.store->path();
    fixture.store.reset();
    Counts counts;
    std::string error;
    auto document = ui::ProjectDocument::open(file, false, fixture.loader(counts), error);
    if (!document) throw std::runtime_error(error);
    document->prepare(48000, 128);
    document->configureFreezeTail(0.015625);
    const auto ledger = std::make_shared<media::MediaRetirementLedger>("tests.document.bounce.ownership");
    document->configureTrackRenderRetirement(ledger);
    auto& store = document->store();
    const auto head = OpJournal(store).headSeq();
    if (!document->bounceTrackToNewTrack(1)) throw std::runtime_error(document->error());
    document->configureTrackRenderRetirement({});
    std::int64_t tick = 0;
    finishTrackRender(*document, tick, "Bounce to New Track complete.");
    const auto id = store.db().execAndGet("SELECT media_id FROM audio_clips ORDER BY clip_id DESC LIMIT 1").getInt64();
    const auto row = media::mediaRow(store.db(), id);
    const auto path = media::pathFromUtf8(row.at("rel_path").get<std::string>());
    const auto hash = row.at("hash_blake3").get<std::string>();
    const auto before = media::blake3FileWithRevision(media::projectFolder(store) / path, {});
    check(id != 1 && before.hash && before.hash.hex == hash && ownedAndVerified(store, *ledger, id),
          "document Bounce uses the enrollment retained at admission and verifies its new song-owned WAV");
    check(document->ops().undo().ok && document->synchronise() && OpJournal(store).headSeq() == head,
          "Undo removes the bounced arrangement in one step");
    const auto references = media::referencedFiles(store);
    const auto after = media::blake3FileWithRevision(media::projectFolder(store) / path, {});
    check(references && std::ranges::any_of(references.references, [&](const auto& ref) {
              return ref.relativePath == path && ref.blake3 == hash;
          }) && before.hash && after.hash && after.hash.hex == before.hash.hex && after.revision == before.revision,
          "the bounced WAV still has exact bytes and native identity while Undo may restore it");
}
} // namespace

int main() {
    try {
        documentFreezeRecipe();
        documentBounceRetirement();
    } catch (const std::exception& failure) {
        check(false, failure.what());
    }
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
