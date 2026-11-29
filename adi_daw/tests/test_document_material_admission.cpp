// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/engine/pending_arrangement.hpp"
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/sample_slots.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace {
using namespace adi;
using adi::ui::ProjectDocument;
namespace fs = std::filesystem;
constexpr std::uint32_t domain = 59;

int failures = 0;
void check(bool good, const char* description) {
    if (good) return;
    ++failures;
    std::printf("FAIL: %s\n", description);
}

void require(bool good, const std::string& description) {
    if (!good) throw std::runtime_error(description);
}

std::unique_ptr<ProjectDocument> open(const fs::path& path, bool configured, bool create = true) {
    ProjectDocument::SongTrashFactory policy;
    if (configured) {
        policy = [](const Store& store) {
            return media::SongTrashConfiguration{"test-vault",
                media::MediaRetirementLedger::forStore("test.material.admission", store),
                domain, [](media::SongTrashRetirementJob){}};
        };
    }
    std::string error;
    auto document = ProjectDocument::open(path, create, {}, error, nullptr, policy);
    require(bool(document), error);
    return document;
}

void writeSource(const fs::path& path) {
    std::array<float, 4096> pcm{};
    pcm.fill(0.2f);
    audio::WavWriter wav(path, 44100, 1, audio::WavFormat::Float32);
    wav.write(pcm.data(), static_cast<std::uint32_t>(pcm.size()));
    wav.close();
}

ProjectDocument::MaterialBatchJob capture(ProjectDocument& document, const fs::path& source,
                                          bool copyIn = false) {
    auto& db = document.store().db();
    const auto track = db.execAndGet("SELECT id FROM tracks WHERE kind='audio' ORDER BY id LIMIT 1").getInt64();
    ui::ImportChoices choices{};
    choices.copyIn = copyIn;
    return document.materialBatchJob({{media::pathUtf8(source), "Input"}}, track, 0, false, choices, {}, 1);
}

std::unique_ptr<media::ProjectJobAdmission> exclude(const Store& store) {
    std::error_code error;
    const auto* lease = store.boundFileLease();
    require(lease != nullptr, "fixture needs a native project");
    auto admission = media::ProjectJobAdmission::acquire(lease->path(), lease->identity(), domain,
                                                         media::ProjectJobAdmissionMode::exclusive, error);
    require(bool(admission), error.message());
    return admission;
}

struct Result {
    std::shared_ptr<const engine::PendingArrangementClip> pending;
    clip_edit::MaterialEdit material;
};

Result work(const ProjectDocument::MaterialBatchJob& job,
            std::shared_ptr<const engine::PendingArrangementClip> prior = {}) {
    Result result;
    std::jthread worker([&] {
        result.pending = ProjectDocument::capturePendingMaterial(job);
        result.material = ProjectDocument::prepareMaterialBatch(job, {}, prior ? prior : result.pending);
    });
    worker.join();
    return result;
}

void configuredCapture() {
    test::TempDirectory temp{"material_native_admission", "configured"};
    const auto origin = temp.path() / "Original.adi";
    const auto source = temp.path() / "Input.wav";
    const auto destination = temp.path() / "Destination.adi";
    writeSource(source);
    auto document = open(origin, true);
    require(document->store().songTrashAdmissionDomain() == domain, "fixture uses configured retirement");

    const auto job = capture(*document, source, true);
    auto accept = work(job);
    require(accept.pending && accept.material.edit.ok, accept.material.edit.error);
    auto held = exclude(document->store());
    auto blocked = work(job, accept.pending);
    check(!blocked.pending, "exclusive retirement keeps the pending capture from reading the source");
    check(!blocked.material.edit.ok, "exclusive retirement defers verification and import preparation");

    held.reset();
    require(document->commitMaterialBatch(accept.material, job) && document->synchronise(), document->error());
    require(document->ops().undo().ok && document->synchronise(), document->error());
    const auto reusedJob = capture(*document, source, true);
    held = exclude(document->store());
    blocked = work(reusedJob);
    check(!blocked.material.edit.ok, "exclusive retirement also defers the normal dedup search");

    require(document->saveAs(destination, false), document->error());
    require(document->store().songTrashAdmissionDomain() == domain, "Save As rebinds retirement");
    const auto newJob = capture(*document, source, true);
    auto newCapture = work(newJob);
    check(newCapture.pending && newCapture.material.edit.ok, "new jobs follow Save As despite the held old gate");
    blocked = work(reusedJob);
    check(!blocked.pending && !blocked.material.edit.ok, "old jobs still honor the gate for their captured song");
    held.reset();
    auto oldCapture = work(reusedJob);
    require(oldCapture.pending && oldCapture.material.edit.ok, oldCapture.material.edit.error);
    check(!document->commitMaterialBatch(oldCapture.material, reusedJob), "an old worker cannot commit to the new song");
    check(document->commitMaterialBatch(newCapture.material, newJob), "the new job still commits normally after releasing");
}

void pathReplacement(bool configured) {
    test::TempDirectory temp{"material_native_admission", configured ? "bound" : "legacy"};
    const auto origin = temp.path() / "Original.adi";
    const auto snapshot = temp.path() / "Copy.adi";
    const auto parked = temp.path() / "Parked.adi";
    const auto source = temp.path() / "Input.wav";
    writeSource(source);
    auto document = open(origin, configured);
    const auto job = capture(*document, source);
    Result prepared;
    if (configured) {
        prepared = work(job);
        require(prepared.pending && prepared.material.edit.ok, prepared.material.edit.error);
    } else {
        const auto held = exclude(document->store());
        const auto result = work(job);
        check(result.pending && result.material.edit.ok, "unconfigured jobs keep the legacy admission-free routes");
    }
    require(document->saveCopy(snapshot, true), document->error());
    document.reset();
    fs::rename(origin, parked);
    fs::rename(snapshot, origin);

    const auto result = work(job);
    if (configured) {
        check(!result.pending, "an equal-head replacement cannot supply pending audio");
        check(!result.material.edit.ok, "an equal-head replacement cannot supply import preparation");
        auto replacement = open(origin, true, false);
        check(!replacement->presentPendingMaterial(job, prepared.pending),
              "an equal-head replacement cannot present a clip captured by the original song");
        check(!replacement->commitMaterialBatch(prepared.material, job),
              "an equal-head replacement cannot commit material prepared for the original song");
    } else {
        check(result.pending && result.material.edit.ok, "unconfigured jobs keep their path-based reopen behavior");
    }
}

#if defined(ADI_WITH_PD)
std::int64_t insertColorCab(ProjectDocument& document) {
    const auto track = document.store().db().execAndGet(
        "SELECT id FROM tracks WHERE kind='audio' ORDER BY id LIMIT 1").getInt64();
    require(document.insertBuiltin("org.adidaw.builtin.color-cab", track, std::nullopt), document.error());
    return document.store().db().execAndGet(
        "SELECT d.id FROM devices d JOIN plugin_refs p ON p.id=d.plugin_ref_id "
        "WHERE p.uid='org.adidaw.builtin.color-cab'").getInt64();
}

PreparedSampleAssignment captureSample(const ProjectDocument::SampleEditJob& job) {
    PreparedSampleAssignment prepared;
    std::jthread worker([&] { prepared = ProjectDocument::captureSampleEdit(job); });
    worker.join();
    return prepared;
}

void sampleAdmission(bool configured) {
    test::TempDirectory temp{"sample_native_admission", configured ? "configured" : "legacy"};
    const auto source = temp.path() / "Impulse.wav";
    writeSource(source);
    auto document = open(temp.path() / "Song.adi", configured);
    const auto device = insertColorCab(*document);
    const auto job = document->sampleEditJob(device, 1, source, 1);
    auto held = exclude(document->store());
    const auto blocked = captureSample(job);
    if (configured)
        check(!blocked.ok && blocked.requests.empty() && blocked.blobs.empty() && !blocked.error.empty(),
              "a configured Color Cab worker refuses while retirement has exclusive admission");
    else
        check(blocked.ok && !blocked.requests.empty(), "unconfigured Color Cab keeps its admission-free behavior");
    check(OpJournal(document->store()).headSeq() == job.head, "sample preparation leaves project history unchanged");
    held.reset();
    auto accepted = captureSample(job);
    require(accepted.ok && !accepted.requests.empty(), accepted.error);
    const auto applied = document->applySampleEdit(std::move(accepted), job);
    require(applied, document->error());
    check(document->store().db().execAndGet("SELECT count(*) FROM plugin_state WHERE stream_role='sample:1'").getInt() == 1,
          "a normally admitted worker assigns the Color Cab sample through the owner");
    auto resize = document->colorCabSizeJob(device, 512);
    auto resized = captureSample(resize);
    require(resized.ok, resized.error);
    const auto sizeApplied = document->applySampleEdit(std::move(resized), resize);
    require(sizeApplied, document->error());
}

void samplePathReplacement(bool configured) {
    test::TempDirectory temp{"sample_native_replacement", configured ? "configured" : "legacy"};
    const auto origin = temp.path() / "Song.adi";
    const auto snapshot = temp.path() / "Copy.adi";
    const auto parked = temp.path() / "Parked.adi";
    const auto source = temp.path() / "Impulse.wav";
    writeSource(source);
    auto document = open(origin, configured);
    const auto device = insertColorCab(*document);
    const auto identity = document->store().boundFileLease()->identity();
    const auto job = document->sampleEditJob(device, 1, source, 1);
    auto original = captureSample(job);
    require(original.ok && !original.requests.empty(), original.error);
    require(document->saveCopy(snapshot, true), document->error());
    document.reset();
    fs::rename(origin, parked);
    fs::rename(snapshot, origin);
    auto replacement = open(origin, configured, false);
    require(replacement->store().boundFileLease()->identity() != identity &&
            OpJournal(replacement->store()).headSeq() == job.head,
            "the replacement is a different native song with the same Undo head");

    const auto prepared = captureSample(job);
    const auto applied = replacement->applySampleEdit(std::move(original), job);
    if (configured) {
        check(!prepared.ok && prepared.requests.empty() && !prepared.error.empty(),
              "an equal-head replacement cannot supply a configured Color Cab job");
        check(!applied && OpJournal(replacement->store()).headSeq() == job.head &&
              replacement->store().db().execAndGet("SELECT count(*) FROM plugin_state WHERE stream_role='sample:1'").getInt() == 0,
              "an equal-head replacement cannot apply a Color Cab edit prepared for the original song");
    } else {
        check(prepared.ok && applied, "unconfigured sample jobs retain their existing equal-head path-based behavior");
    }
}
#endif
} // namespace

int main() {
    try {
        configuredCapture();
        pathReplacement(true);
        pathReplacement(false);
#if defined(ADI_WITH_PD)
        sampleAdmission(true);
        sampleAdmission(false);
        samplePathReplacement(true);
        samplePathReplacement(false);
#endif
    } catch (const std::exception& error) {
        ++failures;
        std::printf("FAIL: %s\n", error.what());
    }
    std::printf("material capture native admission: %d failures\n", failures);
    return failures != 0;
}
