// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/digest.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/redo_media_probe.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace {
using namespace adi;
using namespace adi::media;
namespace fs = std::filesystem;
int checks = 0;
int failures = 0;

void check(bool value, const char* label) {
    ++checks;
    if (value) return;
    ++failures;
    std::printf("FAIL: %s\n", label);
}

void require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

struct Fixture {
    test::TempDirectory tmp{"redo_media_probe", "project"};
    fs::path root = fs::canonical(tmp.path());
    fs::path audio = root / "source.wav";
    std::unique_ptr<Store> store;
    std::string hash;

    Fixture() {
        StoreError error{};
        store = Store::createEmpty(root / "Song.adi", error);
        require(store != nullptr, "create probe fixture");
        store->db().exec("INSERT INTO project(id,name) VALUES(1,'Song');"
                         "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio');"
                         "INSERT OR IGNORE INTO mixer_strip(track_id) VALUES(1)");
        {
            audio::WavWriter writer(audio, 48000, 1, audio::WavFormat::Float32);
            constexpr std::uint32_t frameCount = 128;
            std::array<float, frameCount> pcm{};
            pcm.fill(0.25f);
            writer.write(pcm.data(), frameCount);
        }
        const auto imported = importMedia(*store, audio, 10, 0);
        require(imported.ok, "import pooled source: " + imported.error);
        hash = mediaRow(store->db(), 10).at("hash_blake3").get<std::string>();
        (void)commit("clip.create", {{"id", 5}, {"track", 1}, {"kind", "audio"}, {"pos", 0}, {"length", 5765760}});
    }

    CommitResult commit(const char* kind, Payload value) {
        OpRequest request;
        request.opType = kind;
        request.payload = std::move(value);
        const auto applied = OpJournal(*store).commit(request);
        require(applied.ok, "commit probe fixture edit: " + applied.error);
        return applied;
    }

    CommitResult attach() { return commit("clip.attachAudio", {{"id", 5}, {"media", 10}, {"frames", 128}}); }

    void changeOneByte() const {
        const auto size = fs::file_size(audio);
        const auto stamp = fs::last_write_time(audio);
        std::fstream stream(audio, std::ios::binary | std::ios::in | std::ios::out);
        stream.seekg(-1, std::ios::end);
        char byte = 0;
        stream.get(byte);
        stream.seekp(-1, std::ios::end);
        stream.put(static_cast<char>(byte ^ 1));
        stream.close();
        require(!stream.fail(), "change a byte in the existing WAV");
        fs::last_write_time(audio, stamp);
        require(fs::file_size(audio) == size, "the changed WAV has identical size");
    }
};

void changedExistingMedia() {
    Fixture f;
    History owner(*f.store);
    const auto attach = f.attach();
    require(owner.undo().ok, "undo just the clip attachment");
    const auto head = owner.head();
    const auto before = digestProject(*f.store).text;
    const auto writes = sqlite3_total_changes64(f.store->db().getHandle());
    f.changeOneByte();
    const auto next = owner.nextRedo();
    require(next && next->txnId == attach.txnId && next->opCount == 1, "Redo contains only the attachment");
    const auto result = probeNextRedoMedia(*f.store);
    check(result.error.empty() && result.ownerHead == head && result.redoTransaction == attach.txnId,
          "preflight captures the exact live next transaction using the original source root");
    check(result.sources.size() == 1 && result.sources.front().mediaId == 10 &&
          result.sources.front().expectedBlake3 == f.hash && result.sources.front().status == RedoMediaStatus::unavailable &&
          result.sources.front().detail.find("hash mismatch") != std::string::npos,
          "Redo of an attachment detects same-size changed bytes even when the existing pool row is unchanged");
    check(owner.head() == head && owner.nextRedo() && owner.nextRedo()->txnId == attach.txnId &&
          digestProject(*f.store).text == before && sqlite3_total_changes64(f.store->db().getHandle()) == writes,
          "probing a mismatch leaves the live connection, rows and Redo sequence untouched");
    check(mediaRow(f.store->db(), 10).at("hash_blake3") == f.hash &&
          f.store->db().execAndGet("SELECT COUNT(*) FROM audio_clips WHERE clip_id=5").getInt() == 0,
          "the probe neither updates the original identity nor makes the playback reference live");
}

void mixerDoesNotCheckMedia() {
    Fixture f;
    (void)f.attach();
    const auto mixer = f.commit("mixer.setVolume", {{"id", 1}, {"db", -6.0}});
    History owner(*f.store);
    require(owner.undo().ok, "undo only the mixer change");
    fs::remove(f.audio);
    const auto before = digestProject(*f.store).text;
    const auto result = probeNextRedoMedia(*f.store);
    check(result.error.empty() && result.redoTransaction == mixer.txnId && result.sources.empty(),
          "mixer Redo checks no media even when a currently attached source is absent");
    check(digestProject(*f.store).text == before && owner.nextRedo() && owner.nextRedo()->txnId == mixer.txnId,
          "mixer data and history stay on the owner’s original step");
}

void unchangedAndMovedOriginal() {
    Fixture f;
    (void)f.attach();
    History owner(*f.store);
    require(owner.undo().ok, "undo verified attachment");
    const auto original = probeNextRedoMedia(*f.store);
    check(original.error.empty() && original.sources.size() == 1 &&
          original.sources.front().status == RedoMediaStatus::matches &&
          original.sources.front().resolvedPath == f.audio,
          "unchanged source bytes verify from the song's original folder");
    fs::create_directory(f.root / "audio");
    const auto moved = f.root / "audio" / "source.wav";
    fs::rename(f.audio, moved);
    const auto fallback = probeNextRedoMedia(*f.store);
    check(fallback.error.empty() && fallback.sources.size() == 1 &&
          fallback.sources.front().status == RedoMediaStatus::matches && fallback.sources.front().resolvedPath == moved,
          "byte-identical fallback resolves by the existing hash policy");
    check(mediaRow(f.store->db(), 10).at("rel_path") == "source.wav", "the probe never relinks a fallback path");
}

void recordedStateRedo() {
    Fixture f;
    (void)f.attach();
    History owner(*f.store);
    require(owner.undo().ok, "undo the attachment before a fork");
    const auto diverged = f.commit("project.setName", {{"name", "Fork"}});
    require(diverged.keptRedoBranch.has_value(), "record kept Redo state containing the attachment");
    constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
    const auto restored = owner.restoreKeptRedo(*diverged.keptRedoBranch, prepared);
    require(restored.ok && owner.undo(prepared).ok, "return to the fork before Redo of the stored restore");
    f.changeOneByte();
    const auto head = owner.head();
    const auto result = probeNextRedoMedia(*f.store);
    check(result.error.empty() && result.redoTransaction == restored.txnId && result.sources.size() == 1 &&
          result.sources.front().status == RedoMediaStatus::unavailable && result.sources.front().expectedBlake3 == f.hash,
          "Redo of a recorded state uses the same source-delta proof");
    check(owner.head() == head && f.store->db().execAndGet("SELECT count(*) FROM audio_clips").getInt() == 0,
          "probing the stored state does not install it on the live Store");
    bool inspected = false;
    const History::RedoVerifier verification = [&](const History::RedoCandidate& candidate, std::string& why) {
        const auto observed = probeNextRedoMedia(*f.store);
        inspected = candidate.head == head && candidate.step.txnId == restored.txnId &&
                    candidate.step.sessionReloadRequired && observed.error.empty() &&
                    observed.redoTransaction == candidate.step.txnId && observed.sources.size() == 1 &&
                    observed.sources.front().expectedBlake3 == f.hash &&
                    observed.sources.front().status == RedoMediaStatus::unavailable;
        if (inspected) why = "caller declined the stored restore";
        return false;
    };
    const auto unprepared = owner.redoVerified(verification);
    check(!unprepared.ok && unprepared.sessionReloadRequired && !inspected && owner.head() == head,
          "stored Redo still requires session reload preparation before preflight");
    const auto declined = owner.redoVerified(verification, prepared);
    check(inspected && !declined.ok && declined.error == "caller declined the stored restore" &&
          owner.head() == head && owner.nextRedo() && owner.nextRedo()->txnId == restored.txnId,
          "the verifier receives the exact stored candidate without installing it");
}

void callerControlsTheObservedMismatch() {
    Fixture refused;
    const auto attach = refused.attach();
    History history(*refused.store);
    require(history.undo().ok, "undo to the media verification boundary");
    const auto before = history.head();
    refused.changeOneByte();
    bool mismatch = false;
    bool sameCandidate = false;
    const auto result = history.redoVerified([&](const History::RedoCandidate& expected, std::string& why) {
        const auto inspected = probeNextRedoMedia(*refused.store);
        sameCandidate = inspected.error.empty() && inspected.ownerHead == expected.head &&
            inspected.redoTransaction == expected.step.txnId && expected.step.firstSeq == attach.seqs.front() &&
            expected.step.lastSeq == attach.seqs.back() && sqlite3_get_autocommit(refused.store->db().getHandle()) != 0;
        mismatch = inspected.sources.size() == 1 && inspected.sources.front().status == RedoMediaStatus::unavailable &&
                   inspected.sources.front().detail.find("hash mismatch") != std::string::npos;
        if (mismatch) why = "caller declined the changed media";
        return !mismatch;
    });
    check(mismatch && sameCandidate && !result.ok && result.error == "caller declined the changed media" &&
          history.head() == before && history.nextRedo() && history.nextRedo()->txnId == attach.txnId,
          "a caller sees hash mismatch on the exact prepared Redo and can decline without consuming it");
    check(history.redo().ok,
          "ordinary Redo retains its existing behavior without a verifier");

    Fixture accepted;
    (void)accepted.attach();
    History alternate(*accepted.store);
    require(alternate.undo().ok, "undo for an alternate caller decision");
    accepted.changeOneByte();
    bool observed = false;
    const auto allowed = alternate.redoVerified([&](const History::RedoCandidate&, std::string&) {
        const auto inspected = probeNextRedoMedia(*accepted.store);
        observed = inspected.error.empty() && inspected.sources.size() == 1 &&
            inspected.sources.front().status == RedoMediaStatus::unavailable;
        return observed;
    });
    check(observed && allowed.ok && !alternate.nextRedo(),
          "the headless caller can allow the same finding without adding a policy to History");
}

void staleBindingWithUnchangedHeadAndStep() {
    Fixture f;
    const auto attach = f.attach();
    History history(*f.store);
    require(history.undo().ok, "undo before independent Store revision");
    const auto head = history.head();
    StoreError error{};
    auto writer = Store::open(f.store->path(), error);
    require(writer != nullptr, toString(error));
    bool sawMatching = false;
    const auto stale = history.redoVerified([&](const History::RedoCandidate& expected, std::string&) {
        const auto checked = probeNextRedoMedia(*f.store);
        sawMatching = checked.error.empty() && checked.ownerHead == expected.head &&
            checked.redoTransaction == expected.step.txnId && checked.sources.size() == 1 &&
            checked.sources.front().status == RedoMediaStatus::matches;
        writer->db().exec("UPDATE project SET name='Other native writer changed the project'");
        return sawMatching;
    });
    check(sawMatching && !stale.ok && stale.error.find("changed") != std::string::npos &&
          history.head() == head && history.nextRedo() && history.nextRedo()->txnId == attach.txnId &&
          f.store->db().execAndGet("SELECT COUNT(*) FROM audio_clips WHERE clip_id=5").getInt() == 0,
          "approval expires if another connection changes the pinned revision even with the exact same head and step");
}
} // namespace

int main() {
    try {
        callerControlsTheObservedMismatch();
        staleBindingWithUnchangedHeadAndStep();
        changedExistingMedia();
        mixerDoesNotCheckMedia();
        unchangedAndMovedOriginal();
        recordedStateRedo();
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("Redo media probe: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
