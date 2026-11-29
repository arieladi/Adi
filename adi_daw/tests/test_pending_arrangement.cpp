// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/io_audit.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/aac_codec.hpp"
#include "adi/digest.hpp"
#include "adi/engine/pending_arrangement.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <future>
#include <stdexcept>

namespace {
using namespace adi;
namespace fs = std::filesystem;
int checks = 0;
int failures = 0;
void check(bool valid, const char* name) {
    ++checks;
    if (!valid) {
        std::printf("FAIL %s\n", name);
        ++failures;
    }
}
void writeWave(const fs::path& path, float value) {
    audio::WavWriter writer(path, 48000, 1, audio::WavFormat::Float32);
    std::array<float, 4096> samples;
    samples.fill(value);
    writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    writer.close();
}
bool plays(engine::Session& session, float value) {
    session.transport().locate(0);
    session.transport().play();
    auto* clips = session.clips();
    if (!clips || !clips->prime()) return false;
    std::array<float, 64> left{}, right{};
    float* out[]{left.data(), right.data()};
    engine::AudioIo io;
    io.out = out;
    io.numOut = 2;
    io.frames = 64;
    const auto before = audio::callbackFileIo.load();
    session.process(io);
    return before == audio::callbackFileIo.load() && left == right &&
        std::ranges::all_of(left, [value](float sample) { return sample == value; });
}
struct Gate {
    explicit Gate(std::promise<void>& opened) : opened_(opened) {}
    ~Gate() { release(); }
    void release() noexcept {
        if (!released_) {
            released_ = true;
            opened_.set_value();
        }
    }
private:
    std::promise<void>& opened_;
    bool released_ = false;
};
OpRequest op(const char* name, Payload payload) {
    OpRequest request;
    request.opType = name;
    request.payload = std::move(payload);
    return request;
}
void previewWhileHashIsBlocked(const fs::path& folder) {
    StoreError storeError{};
    auto store = Store::createEmpty(folder / "Song.adi", storeError);
    if (!store) throw std::runtime_error("create pending Arrangement project");
    store->db().exec("INSERT INTO project(id,name) VALUES(1,'Pending');"
                     "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                     "(1,'audio','Audio',0),(9,'master','Main',1)");
    const auto path = folder / "Incoming.wav";
    writeWave(path, 0.25f);
    std::error_code error;
    const auto pending = media::capturePendingWaveform(path, error);
    if (!pending) throw std::runtime_error(error.message());
    const auto placement = std::make_shared<const engine::PendingArrangementClip>(
        engine::PendingArrangementClip{1, 5, 10, 0, *pending});
    const auto before = digestProject(*store).text;
    const auto opCount = OpJournal(*store).count();

    engine::Session session;
    engine::SessionSpec spec;
    spec.maxFrames = 64;
    check(session.load(*store, {}, spec), "load a clean Arrangement audio track");
    session.graph().setFadeFrames(0);
    check(plays(session, 0), "the committed Arrangement is silent");

    std::promise<void> entered, allowHash;
    auto started = entered.get_future();
    auto worker = std::async(std::launch::async, [placement, &entered, ready = allowHash.get_future()] {
        entered.set_value();
        ready.wait();
        return media::verifyPendingWaveform(placement->waveform);
    });
    Gate gate(allowHash);
    started.get();
    const auto installed = session.presentPendingArrangementClip(*store, placement);
    check(installed, "publish an unwarped Arrangement clip while verification is blocked");
    if (!installed) std::printf("session: %s\n", session.error().c_str());
    check(plays(session, 0.25f) && worker.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout,
          "the real Arrangement track produces exact PCM before the BLAKE3 worker can run");
    check(session.model().clips.empty() && session.clips() && session.clips()->externalSources().empty() &&
              digestProject(*store).text == before && OpJournal(*store).count() == opCount,
          "the temporary source does not enter committed rows, history or the verified export set");
    if (!installed) return;
    gate.release();
    const auto verified = worker.get();
    check(verified.hash && verified.revision == pending->revision, "the blocked worker can verify the same source after play");

    const std::vector<OpRequest> requests{
        op("media.import", {{"id", 10}, {"row", {
            {"hash_blake3", verified.hash.hex}, {"orig_name", "Incoming.wav"}, {"rel_path", "Incoming.wav"},
            {"abs_path_hint", nullptr}, {"sample_rate", 48000}, {"channels", 1}, {"frames", 4096},
            {"duration_ns", 85333333}, {"format", "wav"}, {"bit_depth", 32},
            {"size_bytes", static_cast<std::int64_t>(pending->revision.size)}, {"missing", 0},
            {"imported_utc", 0}, {"peaks", nullptr}}}}),
        op("clip.create", {{"id", 5}, {"track", 1}, {"kind", "audio"}, {"pos", 0}, {"length", 5765760}}),
        op("clip.attachAudio", {{"id", 5}, {"media", 10}, {"frames", 4096}}),
    };
    const auto landed = OpJournal(*store).commit(requests);
    check(landed.ok && session.refresh(*store) && plays(session, 0.25f) &&
              !session.clearPendingArrangementClip(*placement) && session.clips()->externalSources().size() == 1,
          "a committed refresh replaces the preview with one verified source");
    const auto overlapping = std::make_shared<const engine::PendingArrangementClip>(
        engine::PendingArrangementClip{1, 6, 11, 0, *pending});
    check(!session.presentPendingArrangementClip(*store, overlapping) && plays(session, 0.25f),
          "a preview does not mix over a span that needs the durable placement planner");
    check(History(*store).undo().ok && session.refresh(*store) && plays(session, 0) &&
              digestProject(*store).text == before,
          "the one committed import undoes without retaining the preview");

    const auto next = std::make_shared<const engine::PendingArrangementClip>(*placement);
    check(session.presentPendingArrangementClip(*store, next) && !session.clearPendingArrangementClip(*placement) &&
              plays(session, 0.25f),
          "a completion from another job cannot withdraw the current preview");
    check(session.clearPendingArrangementClip(*next) && plays(session, 0) && digestProject(*store).text == before,
          "cancelling the current job withdraws the audio without a journal edit");

    const auto later = std::make_shared<const engine::PendingArrangementClip>(*placement);
    check(session.presentPendingArrangementClip(*store, later) && plays(session, 0.25f),
          "a later job can independently present the same uncommitted source");
    const auto originalTime = fs::last_write_time(path);
    {
        // Windows can retain a non-delete-shared handle from a retired graph.
        // Mutate the source in place while the pending reader is still open.
        std::fstream body(path, std::ios::binary | std::ios::in | std::ios::out);
        body.seekp(-1, std::ios::end);
        body.put('\x3f');
        body.close();
        if (!body) throw std::runtime_error("change pending WAV bytes");
    }
    fs::last_write_time(path, originalTime + std::chrono::seconds(2));
    const auto stale = media::verifyPendingWaveform(later->waveform);
    check(!stale.hash && session.clearPendingArrangementClip(*later) && plays(session, 0) &&
              digestProject(*store).text == before,
          "a changed source withdraws its pending playback without committing replacement bytes");
    check(!session.presentPendingArrangementClip(*store, placement) && plays(session, 0) &&
              digestProject(*store).text == before,
          "a stale exact path cannot fall through to the ordinary WAV or decoder path");
}
void plainDropPreview(const fs::path& folder) {
    StoreError storeError{};
    const auto project = folder / "Plain.adi";
    auto store = Store::createEmpty(project, storeError);
    if (!store) throw std::runtime_error("create plain Arrangement project");
    store->db().exec("INSERT INTO project(id,name) VALUES(1,'Plain');"
                     "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                     "(1,'audio','Audio',0),(9,'master','Main',1)");
    store.reset();
    std::string documentError;
    auto document = ui::ProjectDocument::open(project, false, {}, documentError);
    if (!document) throw std::runtime_error(documentError);
    document->prepare(48000, 64);
    document->session().graph().setFadeFrames(0);
    auto& db = document->store().db();
    const auto file = folder / "PlainSource.wav";
    const auto path = media::pathUtf8(file);
    const std::vector<std::pair<std::string,std::string>> files{{path,"Plain Source"}};
    const auto preview = [&](std::int64_t position) {
        const auto job = document->materialBatchJob(files, 1, position, false, {}, {}, 1);
        auto pending = ui::ProjectDocument::capturePendingMaterial(job);
        check(pending && document->presentPendingMaterial(job, pending), "plain drop publishes its native preview");
        return pending;
    };
    struct Captured {
        ui::AudioImport import;
        std::string why;
        bool ok = false;
    };
    const auto read = [&](const std::shared_ptr<const engine::PendingArrangementClip>& pending,
                          std::stop_token stop = {}) {
        Captured capture;
        capture.ok = ui::ProjectDocument::captureImport(project, path, 1, capture.import, capture.why, stop, {}, pending);
        return capture;
    };
    const auto land = [&](Captured capture, std::int64_t position) {
        auto edit = ui::dropAudio(*document->view().current(), 1, position, "Plain Source", std::move(capture.import));
        return document->ops().commitPrepared(edit.ops, [&](Store& target, Actor) {
            return OpJournal(target).commit(edit.ops, edit.commitOptions);
        });
    };

    writeWave(file, 0.25f);
    const auto pending = preview(0);
    if (!pending) return;
    std::promise<void> dispatch;
    auto blocked = dispatch.get_future();
    auto worker = std::async(std::launch::async, [&] { blocked.wait(); return read(pending); });
    Gate gate(dispatch);
    check(plays(document->session(), 0.25f) && worker.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout &&
              db.execAndGet("SELECT count(*) FROM media_files").getInt() == 0,
          "ordinary Arrangement playback reads the original while the plain worker is blocked");
    gate.release();
    const auto verified = worker.get();
    const auto expectedHash = media::blake3File(file);
    const auto landed = land(verified, 0);
    check(verified.ok && verified.import.verifyPending && expectedHash && landed.ok &&
              document->synchronise() && db.execAndGet("SELECT hash_blake3 FROM media_files").getString() == expectedHash.hex,
          "the normal in-place drop commits one exact verified source");
    document->clearPendingMaterial(pending);
    check(document->ops().undo().ok && document->synchronise() && plays(document->session(), 0),
          "plain drop Undo removes the verified placement and its temporary playback");

    const auto cancelPending = preview(0);
    std::stop_source cancel;
    const auto capturedForCancel = read(cancelPending, cancel.get_token());
    cancel.request_stop();
    const auto head = OpJournal(document->store()).headSeq();
    const auto cancelled = land(capturedForCancel, 0);
    document->clearPendingMaterial(cancelPending);
    check(capturedForCancel.ok && !cancelled.ok && OpJournal(document->store()).headSeq() == head &&
              plays(document->session(), 0), "cancelling after hashing still refuses the ordinary drop and clears playback");

    const auto changedPending = preview(textproj::kWhole);
    const auto capturedForChange = read(changedPending);
    const auto originalTime = fs::last_write_time(file);
    {
        std::fstream body(file, std::ios::binary | std::ios::in | std::ios::out);
        body.seekp(-1, std::ios::end);
        body.put('\x3f');
        body.close();
        if (!body) throw std::runtime_error("change the verified plain WAV at the same length");
    }
    fs::last_write_time(file, originalTime + std::chrono::seconds(2));
    const auto beforeChange = OpJournal(document->store()).headSeq();
    const auto changed = land(capturedForChange, textproj::kWhole);
    document->clearPendingMaterial(changedPending);
    check(capturedForChange.ok && !changed.ok && OpJournal(document->store()).headSeq() == beforeChange,
          "a same-size source change between verification and the plain transaction leaves no edit");
    document->release();
}
bool audibleAt(engine::Session& session, std::int64_t position) {
    session.transport().locate(position);
    session.transport().play();
    auto* clips = session.clips();
    if (!clips || !clips->prime()) return false;
    std::array<float, 64> left{}, right{};
    float* out[]{left.data(), right.data()};
    engine::AudioIo io;
    io.out = out;
    io.numOut = 2;
    io.frames = 64;
    const auto before = audio::callbackFileIo.load();
    session.process(io);
    const auto hasSignal = [](const auto& channel) {
        return std::ranges::all_of(channel, [](float sample) { return std::isfinite(sample); }) &&
               std::ranges::any_of(channel, [](float sample) { return std::abs(sample) > 0.005f; });
    };
    return before == audio::callbackFileIo.load() && hasSignal(left) && hasSignal(right);
}

void configuredPreviewAdmission(const fs::path& folder, const fs::path& compressed = {}) {
    fs::create_directories(folder);
    const auto path = folder / (compressed.empty() ? fs::path("Incoming.wav") : compressed.filename());
    if (compressed.empty()) writeWave(path, 0.25f);
    else fs::copy_file(compressed, path);

    constexpr std::uint32_t domain = 67;
    std::string error;
    auto document = ui::ProjectDocument::open(folder / "Song.adi", true, {}, error, nullptr,
        [](const Store& store) {
            return media::SongTrashConfiguration{"test-vault",
                media::MediaRetirementLedger::forStore("test.pending.preview.admission", store),
                domain, [](media::SongTrashRetirementJob){}};
        });
    if (!document || document->store().songTrashAdmissionDomain() != domain)
        throw std::runtime_error("open a configured pending-preview song: " + error);
    document->prepare(48000, 64);
    auto& store = document->store();
    const auto track = store.db().execAndGet("SELECT id FROM tracks WHERE kind='audio' ORDER BY id LIMIT 1").getInt64();
    const auto job = document->materialBatchJob({{media::pathUtf8(path), "Incoming"}}, track, 0, false, {}, {}, 1);
    const auto exclude = [&] {
        std::error_code failure;
        const auto& bound = *store.boundFileLease();
        return media::ProjectJobAdmission::acquire(bound.path(), bound.identity(), domain,
                                                   media::ProjectJobAdmissionMode::exclusive, failure);
    };
    auto pending = std::async(std::launch::async, [&] {
        return ui::ProjectDocument::capturePendingMaterial(job);
    }).get();
    if (!pending) throw std::runtime_error("capture a native-revision pending preview");
    check(!exclude(), "the captured preview retains shared admission before owner presentation");
    auto& session = document->session();
    session.graph().setFadeFrames(0);
    if (!document->presentPendingMaterial(job, pending))
        throw std::runtime_error("present the configured pending preview: " + session.error());
    check(audibleAt(session, 0), "configured pending pages play through the real graph without callback I/O");

    const std::weak_ptr<const engine::PendingArrangementClip> original = pending;
    document->clearPendingMaterial(std::move(pending));
    (void)session.graph().collect();
    check(!original.expired() && !exclude(),
          "a retired pending graph still owns its preview and admission before driver handoff");
    check(plays(session, 0), "the next callback adopts the cleared graph without callback I/O");
    check(!original.expired() && !exclude(),
          "driver handoff leaves the old preview and admission for owner reclamation");
    (void)session.graph().collect();
    check(original.expired() && bool(exclude()),
          "owner reclamation closes pending page readers and releases shared native admission");
    document->release();
}

void compressedDropPreview(const fs::path& folder, const fs::path& fixture, std::uint32_t sourceRate = 48000) {
    fs::create_directory(folder);
    const auto project = folder / "Original.adi";
    StoreError storeError{};
    auto store = Store::createEmpty(project, storeError);
    if (!store) throw std::runtime_error("create native compressed preview project");
    store->db().exec("INSERT INTO project(id,name) VALUES(1,'Native');"
                     "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                     "(1,'audio','Audio',0),(9,'master','Main',1)");
    store.reset();
    std::string documentError;
    auto document = ui::ProjectDocument::open(project, false, {}, documentError);
    if (!document) throw std::runtime_error(documentError);
    document->prepare(48000, 64);
    auto& session = document->session();
    session.graph().setFadeFrames(0);
    const auto path = folder / fixture.filename();
    fs::copy_file(fixture, path);
    const auto source = media::pathUtf8(path);
    const auto job = document->materialBatchJob({{source, "Incoming"}}, 1, 0, false, {}, {}, 1);
    const auto before = digestProject(document->store()).text;
    const auto opCount = OpJournal(document->store()).count();
    const auto pending = ui::ProjectDocument::capturePendingMaterial(job);
    if (!pending) std::printf("pending compressed fixture: %s\n", source.c_str());
    check(bool(pending), "capture a bounded exact native prefix before any import hashing");
    if (!pending) return;
    check(pending->waveform.sampleRate == sourceRate, "preview receipt retains the native source rate");
    const auto& cache = audio::defaultDecodeCache();
    const auto cacheBefore = cache.stats();
    const auto presented = document->presentPendingMaterial(job, pending);
    if (!presented) std::printf("pending compressed session: %s\n", session.error().c_str());
    check(presented, "publish the compressed audition on the existing Arrangement track");

    std::promise<void> allowHash;
    struct Captured {
        ui::AudioImport import;
        std::string why;
        bool ok = false;
    };
    auto worker = std::async(std::launch::async, [&, ready = allowHash.get_future()] {
        ready.wait();
        Captured result;
        result.ok = ui::ProjectDocument::captureImport(project, source, 1, result.import, result.why, {}, {}, pending);
        return result;
    });
    Gate gate(allowHash);
    check(audibleAt(session, 2048) &&
          worker.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout &&
          session.model().clips.empty() && session.clips()->externalSources().empty() &&
          digestProject(document->store()).text == before && OpJournal(document->store()).count() == opCount,
          "existing Arrangement track renders native compressed PCM while full hashing is blocked");
    const auto cacheAfter = cache.stats();
    check(cacheBefore.decodes == cacheAfter.decodes && cacheBefore.hits == cacheAfter.hits,
          "pending compressed playback does not consult or populate the verified PCM cache");
    gate.release();
    auto captured = worker.get();
    const auto physical = media::blake3FileAtRevision(path, pending->waveform.revision, {});
    if (!captured.ok) std::printf("compressed verifier: %s\n", captured.why.c_str());
    check(captured.ok && captured.import.verifyPending && physical.hash && physical.revision == pending->waveform.revision,
          "ordinary import verify callback binds the decoded audition to the same native revision");

    const auto originalTime = fs::last_write_time(path);
    {
        std::fstream bytes(path, std::ios::binary | std::ios::in | std::ios::out);
        bytes.seekg(-1, std::ios::end);
        char last = 0;
        bytes.get(last);
        bytes.seekp(-1, std::ios::end);
        bytes.put(static_cast<char>(last ^ 1));
        bytes.close();
        if (!bytes) throw std::runtime_error("change verified compressed bytes in place");
    }
    fs::last_write_time(path, originalTime);
    std::error_code revisionError;
    const auto changed = media::readFileRevision(path, revisionError);
    check(changed && changed->identity == pending->waveform.revision.identity &&
          changed->size == pending->waveform.revision.size && *changed != pending->waveform.revision,
          "native receipt detects the same-size in-place edit even with restored modification time");

    if (captured.ok) {
        auto edit = ui::dropAudio(*document->view().current(), 1, 0, "Incoming", std::move(captured.import));
        const auto committed = document->ops().commitPrepared(edit.ops, [&](Store& target, Actor) {
            return OpJournal(target).commit(edit.ops, edit.commitOptions);
        });
        document->clearPendingMaterial(pending);
        check(!committed.ok && plays(session, 0) &&
                  digestProject(document->store()).text == before && OpJournal(document->store()).count() == opCount,
              "a changed exact compressed source cannot commit and the audition is withdrawn");
    }
    check(!document->presentPendingMaterial(job, pending),
          "the stale compressed receipt cannot fall through to ordinary decode or cached PCM");
    if (sourceRate != 48000) {
        fs::copy_file(fixture, path, fs::copy_options::overwrite_existing);
        const auto fresh = ui::ProjectDocument::capturePendingMaterial(job);
        ui::AudioImport exact;
        std::string why;
        bool committed = false;
        if (fresh && ui::ProjectDocument::captureImport(project, source, 1, exact, why, {}, {}, fresh)) {
            auto edit = ui::dropAudio(*document->view().current(), 1, 0, "Incoming", std::move(exact));
            committed = document->ops().commitPrepared(edit.ops, [&](Store& target, Actor) {
                return OpJournal(target).commit(edit.ops, edit.commitOptions);
            }).ok;
        }
        check(committed && document->store().db().execAndGet("SELECT sample_rate FROM media_files").getInt() ==
                               static_cast<int>(sourceRate),
              "verified cross-rate import commits original-rate media metadata");
    }
    document->release();
}
} // namespace

int main() {
    try {
        adi::test::TempDirectory temp{"pending_arrangement", "project"};
        previewWhileHashIsBlocked(temp.path());
        plainDropPreview(temp.path());
        auto& cache = audio::defaultDecodeCache();
        const auto limits = cache.limits();
        cache.setLimits({limits.maxBytes, 0});
        const auto fixtures = fs::path(ADI_PENDING_AUDIO_FIXTURES);
        configuredPreviewAdmission(temp.path() / "admitted-wav");
        configuredPreviewAdmission(temp.path() / "admitted-aiff", fixtures / "decode/tone.aiff");
        compressedDropPreview(temp.path() / "aiff", fixtures / "decode/tone.aiff");
        compressedDropPreview(temp.path() / "aifc", fixtures / "decode/tone.aifc");
        compressedDropPreview(temp.path() / "mp3", fixtures / "decode/tone.mp3");
        compressedDropPreview(temp.path() / "mp3-no-xing", fixtures / "pcm_stream/no-xing.mp3");
        compressedDropPreview(temp.path() / "flac-44100", fixtures / "decode/tone24.flac", 44100);
        compressedDropPreview(temp.path() / "ogg-vorbis", fixtures / "pcm_stream/long.ogg");
        compressedDropPreview(temp.path() / "ogg-flac", fixtures / "pcm_stream/tone-flac.oga");
        if (audio::aacCodecAvailable()) {
            compressedDropPreview(temp.path() / "aac-m4a", fixtures / "aac_import/mono.m4a", 44100);
            compressedDropPreview(temp.path() / "aac-adts", fixtures / "aac_import/stereo.aac");
        } else {
            check(!audio::aacPlatformDecoderPresent(), "a registered AAC decoder enables pending audition");
            std::printf("AAC pending fixtures skipped: %s\n", audio::aacUnavailableReason().c_str());
        }
    } catch (const std::exception& error) {
        std::printf("FAIL %s\n", error.what());
        ++failures;
    }
    std::printf("%s pending Arrangement playback -- %d checks, %d failures\n",
                failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
