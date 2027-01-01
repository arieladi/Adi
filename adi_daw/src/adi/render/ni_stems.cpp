// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/aac_codec.hpp"
#include "adi/render/admitted_render.hpp"
#include "adi/audio/stem_manifest.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/render/background_budget.hpp"
#include "adi/render/disk_admission.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/render/queue.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/Backup.h>
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <atomic>
#include <chrono>
#include <sqlite3.h>
#include <stdexcept>
namespace adi::render {
namespace fs = std::filesystem;
namespace {
using detail::Cancelled;
void tick(const Control &control) {
    if (control.stop.stop_requested())
        throw Cancelled{};
    if (control.serviceHost) {
        if (control.onHost)
            control.onHost(control.serviceHost);
        else
            control.serviceHost();
    }
    if (control.stop.stop_requested())
        throw Cancelled{};
}
struct Stage {
    fs::path path;
    std::optional<StageCleanupFailure>& failure;
    Stage(const fs::path &parent, Result& result) : failure(result.stageCleanup) {
        static std::atomic<std::uint64_t> serial{0};
        for (int i = 0; i < 128; ++i) {
            auto candidate =
                parent /
                (".adi-ni-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                 "-" + std::to_string(serial.fetch_add(1)));
            std::error_code error;
            if (fs::create_directory(candidate, error)) {
                path = std::move(candidate);
                return;
            }
            if (error && error != std::errc::file_exists)
                throw fs::filesystem_error("NI staging", candidate, error);
        }
        throw std::runtime_error("cannot reserve NI Stems stage");
    }
    ~Stage() { detail::discardStage(std::move(path), failure); }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;
};
fs::path captureProject(Store& source, const Stage &stage) {
    StoreError error{};
    const auto path = stage.path / "snapshot.adi";
    {
        SQLite::Database copy(media::pathUtf8(path), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        SQLite::Backup backup(copy, source.db());
        if (backup.executeStep() != SQLITE_DONE)
            throw std::runtime_error("NI project snapshot is busy or incomplete");
    }
    auto copy = Store::open(path, error);
    if (!copy)
        throw std::runtime_error("cannot open NI project snapshot");
    const auto folder = media::projectFolder(source);
    SQLite::Transaction rewrite(copy->db());
    // A missing pool entry can be irrelevant to every stream. Keep the
    // refusal for any recording or frozen cache the song still references.
    SQLite::Statement rows(copy->db(),
        "SELECT id,embedded,id IN (SELECT media_id FROM audio_clips "
        "UNION SELECT freeze_media_id FROM tracks WHERE freeze_media_id IS NOT NULL "
        "UNION SELECT pre_media_id FROM frozen_renders UNION SELECT post_media_id FROM frozen_renders) "
        "FROM media_files ORDER BY id");
    while (rows.executeStep()) {
        if (rows.getColumn(1).getInt() != 0)
            continue; // embedded bytes live in the same backup
        const auto id = rows.getColumn(0).getInt64();
        std::string why;
        const auto resolved = media::resolveMedia(folder, media::mediaRow(source.db(), id), why);
        if (!resolved.empty()) {
            SQLite::Statement set(copy->db(), "UPDATE media_files SET rel_path=NULL,abs_path_hint=? WHERE id=?");
            set.bind(1, media::pathUtf8(fs::absolute(resolved)));
            set.bind(2, id);
            set.exec();
        } else if (rows.getColumn(2).getInt() != 0) {
            throw std::runtime_error("NI snapshot media: " + why);
        }
    }
    rewrite.commit();
    return path;
}
} // namespace
void validateNiStems(const Job &job) {
    if (!job.niStems)
        return;
    if (job.normalization.mode != NormalizeMode::Off)
        throw std::invalid_argument(
            "NI Stems normalization is unavailable until the encoded audio can be verified; choose Off");
    const auto &ni = *job.niStems;
    if (ni.stems.empty() || ni.stems.size() > 4 || job.session.channels != 2 ||
        (job.session.sampleRate != 44100 && job.session.sampleRate != 48000) || ni.bitRate < 64000 ||
        ni.bitRate > 320000)
        throw std::invalid_argument(
            "NI Stems requires one to four stereo sources, 44.1/48 kHz and 64000..320000 bit/s per track");
    if (job.source.trackId != 0 || job.source.tap != engine::OfflineTap::PostFader)
        throw std::invalid_argument("NI Stems master must select the Main post-fader output");
    for (const auto &stem : ni.stems)
        if (stem.source.trackId <= 0 ||
            (stem.source.tap != engine::OfflineTap::PreFader &&
             stem.source.tap != engine::OfflineTap::PostFader) ||
            stem.name.size() > 1024 || !audio::stemColorValid(stem.color))
            throw std::invalid_argument("invalid NI Stems source/name/color");
}
Result renderNiStems(Job job, engine::DeviceLoader loader, Control control, JobId id, std::uint64_t counter) {
    Result result;
    try {
        const detail::RenderAdmission admission(control, "NI Stems render");
        const bool background = control.offlineAdmission == OfflineAdmission::Background;
        BackgroundBudget budget;
        const auto service = [&] {
            tick(control);
            if (background) budget.yieldIfNeeded();
        };
        if (!job.niStems)
            throw std::invalid_argument("NI Stems options are required");
        // Apply the ordinary queue's complete job validation as well.
        Queue validation;
        (void)validation.add(job);
        validateNiStems(job);
        if (background) detail::checkBackgroundOutput(job);
        tick(control);
        if (!audio::aacEncoderAvailable())
            throw std::runtime_error("NI Stems AAC codec is unavailable or cannot verify sample alignment on this system");
        std::unique_ptr<Store> source;
        std::optional<SQLite::Transaction> revision;
        if (!control.pinnedProject || (background && job.regionId)) {
            StoreError error{};
            source = Store::open(control.pinnedProject ? control.pinnedProject->path() : job.project, error, true);
            if (!source || !source->readOnly()) throw std::runtime_error("cannot read NI Stems project");
            // Hold the same revision for region admission and the private backup.
            revision.emplace(source->db(), SQLite::TransactionBehavior::DEFERRED);
            (void)source->db().execAndGet("SELECT COUNT(*) FROM project").getInt64();
            if (background) {
                const auto privateBytes = control.pinnedProject ? 0 : detail::backgroundImageBytes(*source);
                if (job.regionId) {
                    const auto model = rows::readModel(*source);
                    detail::checkBackgroundOutput(job, &model, privateBytes);
                } else {
                    detail::checkBackgroundOutput(job, nullptr, privateBytes);
                }
            }
        }
        Stage stage(job.directory, result);
        if (!control.pinnedProject) job.project = captureProject(*source, stage);
        if (revision) revision->commit();
        revision.reset();
        source.reset();
        const auto ni = *job.niStems;
        const auto collision = job.collision;
        const auto mainStage = stage.path / "main";
        fs::create_directory(mainStage);
        job.directory = mainStage;
        job.niStems.reset();
        job.collision = Collision::Fail; // private intermediates never inherit delivery renumbering
        job.encoding.format = audio::WavFormat::Float32;
        job.encoding.dither = audio::WavDither::None;
        Control renderControl = control;
        renderControl.publicationHooks = {}; // internal WAVs are private staging outputs
        renderControl.revisionCurrent = {};
        renderControl.wavProgress = {};
        renderControl.deferredDelivery = nullptr;
        renderControl.progress = [&](JobId current, std::uint64_t done, std::uint64_t total) {
            if (total > 999990ULL * 1024)
                throw std::runtime_error("NI export exceeds AAC packet limit");
            if (control.progress)
                control.progress(current, done, total * 5);
        };
        auto rendered = detail::renderWavPrepared(job, loader, renderControl, id, counter,
            [&](const Result& prepared) {
                result.snapshot=prepared.snapshot;
                result.output=stage.path.parent_path()/prepared.output.filename();
                result.output.replace_extension(".stem.mp4");
                detail::prepareOutput(result,collision,".stem.mp4","NI Stems destination already exists",
                                      control.deferredDelivery);
            });
        if (rendered.state == JobState::Cancelled)
            throw Cancelled{};
        if (rendered.state != JobState::Completed) {
            result.admissionError = std::move(rendered.admissionError);
            throw std::runtime_error(rendered.error);
        }
        if (!rendered.snapshot)
            throw std::runtime_error("NI Main render has no captured project snapshot");
        detail::retainIntermediateMedia(result, rendered);
        result.snapshot = std::move(rendered.snapshot);
        result.framesWritten = rendered.framesWritten;
        std::vector<audio::AacTrack> tracks;
        std::vector<audio::StemLabel> labels;
        auto encode = [&](const fs::path &wave, unsigned ordinal) {
            service();
            tracks.push_back(audio::encodeAac(wave, stage.path / ("aac-" + std::to_string(ordinal)),
                                              ni.bitRate, service));
            if (control.progress)
                control.progress(id, (ordinal + 1) * result.framesWritten, 5 * result.framesWritten);
        };
        encode(rendered.output, 0);
        job.directory = stage.path;
        for (unsigned index = 0; index < 4; ++index) {
            fs::path wave;
            if (index < ni.stems.size()) {
                job.source = ni.stems[index].source;
                job.nameTemplate = "stem-" + std::to_string(index);
                renderControl.progress = [&, index](JobId current, std::uint64_t done, std::uint64_t total) {
                    if (control.progress)
                        control.progress(current, (index + 1) * result.framesWritten + done, total * 5);
                };
                rendered = renderWav(job, loader, renderControl, id, counter);
                if (rendered.state == JobState::Cancelled)
                    throw Cancelled{};
                if (rendered.state != JobState::Completed) {
                    result.admissionError = std::move(rendered.admissionError);
                    throw std::runtime_error(rendered.error);
                }
                if (rendered.framesWritten != result.framesWritten)
                    throw std::runtime_error("NI Stems render ranges diverged");
                if (!rendered.snapshot || rendered.snapshot->journalHead != result.snapshot->journalHead ||
                    rendered.snapshot->beginSample != result.snapshot->beginSample ||
                    rendered.snapshot->endSample != result.snapshot->endSample ||
                    rendered.snapshot->sampleRate != result.snapshot->sampleRate ||
                    rendered.snapshot->regionId != result.snapshot->regionId)
                    throw std::runtime_error("NI Stems project snapshots diverged");
                detail::retainIntermediateMedia(result, rendered);
                result.stemSnapshots.push_back(std::move(*rendered.snapshot));
                wave = rendered.output;
                labels.push_back({ni.stems[index].name.empty() ? "Stem " + std::to_string(index + 1)
                                                               : ni.stems[index].name,
                                  ni.stems[index].color});
            } else {
                wave = stage.path / ("unused-" + std::to_string(index) + ".wav");
                audio::WavWriter silence(wave, static_cast<std::uint32_t>(job.session.sampleRate), 2,
                                         audio::WavFormat::Float32);
                std::array<float, 8192> zeros{};
                for (std::uint64_t done = 0; done < result.framesWritten;) {
                    service();
                    const auto n = static_cast<std::uint32_t>(
                        (std::min)(result.framesWritten - done, std::uint64_t{4096}));
                    silence.write(zeros.data(), n);
                    done += n;
                }
                silence.close();
                labels.push_back({"Unused " + std::to_string(index + 1), "#808080"});
            }
            encode(wave, index + 1);
        }
        const auto output = stage.path / "final.stem.mp4";
        if (control.heavyJob) control.heavyJob->setStage(HeavyJobPhase::finalizing);
        service();
        audio::writeAacMovie(output, tracks, audio::makeStemManifest(labels), service);
        service();
        detail::deliverStagedOutput(output, stage.path, result, control, "NI Stems destination already exists", id);
    } catch (const Cancelled &) {
        result.state = JobState::Cancelled;
    } catch (const detail::BackgroundDiskRefusal& error) {
        result.state = JobState::Failed;
        result.error = result.admissionError = error.what();
    } catch (const std::exception &error) {
        result.state = JobState::Failed;
        result.error = error.what();
    }
    return result;
}
} // namespace adi::render
