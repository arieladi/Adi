// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/runner.hpp"

#include "adi/foundry/journal.hpp"
#include "adi/foundry/kit.hpp"
#include "adi/foundry/quality.hpp"
#include "adi/foundry/sound_record.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/render/private_copy.hpp"
#include "adi/version.hpp"

#include <algorithm>
#include <stdexcept>

#ifndef ADI_FOUNDRY_BUILD_REVISION
#define ADI_FOUNDRY_BUILD_REVISION "packaged"
#endif

namespace adi::foundry {
namespace {

constexpr std::size_t candidateLimit = 96;
constexpr std::uint64_t kitOverhead = 32 * 1024 * 1024;

std::string shotName(std::size_t index) {
    return "shot-" + std::string(index < 10 ? "0" : "") + std::to_string(index) + ".wav";
}

void requireBudget(Work& work, std::uint64_t bytes) {
    if (!work.reserveBytes(bytes)) throw std::runtime_error("Foundry stopped before reserving output storage");
}

std::size_t writePair(const std::filesystem::path& folder, SoundRecord& record, const Pcm& pcm,
                      std::size_t recordAllowance, std::stop_token stop) {
    const auto stage = folder / ("." + record.audioName + ".pair");
    if (!std::filesystem::create_directory(stage)) throw std::runtime_error("the Foundry sound stage already exists");
    const auto sidecar = record.audioName + ".recipe.json";
    const auto stagedWav = stage / record.audioName;
    const auto stagedRecipe = stage / sidecar;
    struct Cleanup {
        const std::filesystem::path& wav;
        const std::filesystem::path& recipe;
        const std::filesystem::path& directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove(wav, ignored);
            std::filesystem::remove(recipe, ignored);
            std::filesystem::remove(directory, ignored);
        }
    } cleanup{stagedWav, stagedRecipe, stage};
    record.audio = writeWave(stagedWav, pcm.interleaved, pcm.sampleRate, pcm.channels, stop);
    const auto bytes = encodeSoundRecord(record);
    if (bytes.size() > recordAllowance) throw std::runtime_error("the Foundry record exceeded its storage allowance");
    writeSoundRecord(stagedRecipe, bytes, stop);
    if (stop.stop_requested()) throw RenderCancelled();
    // Publish the WAVE only after its recipe is in place. The index ignores
    // a recipe that has no matching audio if the second publication fails.
    const auto metadata = media::publishFile(stagedRecipe, folder / sidecar, {}, media::PublishPolicy::AtomicOnly);
    if (metadata.status != media::PublishStatus::published) throw std::runtime_error(metadata.error);
    const auto audio = media::publishFile(stagedWav, folder / record.audioName, {}, media::PublishPolicy::AtomicOnly);
    if (audio.status != media::PublishStatus::published) throw std::runtime_error(audio.error);
    return bytes.size();
}

} // namespace

bool produceKit(Work& work, const KitRequest& request, KitRun& result, std::string& error) {
    result = {};
    error.clear();
    const auto stop = work.stopToken();
    const char* phase = "could not pin the built-in sample";
    try {
        const auto& folder = work.directory();
        const auto source = folder / ".foundry-source.wav";
        detail::verifyBundledSample(request.bundledSample);
        requireBudget(work, std::filesystem::file_size(request.bundledSample));
        render::detail::copyPrivate(request.bundledSample, source, stop);
        detail::verifyBundledSample(source);

        const auto engineBuild = std::string(kVersion) + "+" + ADI_FOUNDRY_BUILD_REVISION;
        phase = "could not prepare the seeded instrument walk";
        const auto candidates = walkOneShot(request.seed, candidateLimit);
        std::vector<QualityFingerprint> fingerprints;
        std::vector<std::uint32_t> keptOrdinals;
        std::vector<KitSound> sounds;
        const auto updateProgress = [&] {
            const auto keptFraction = static_cast<double>(result.kept) / static_cast<double>(kKitSounds);
            const auto searchFraction = static_cast<double>(result.attempts) / static_cast<double>(candidateLimit);
            work.progress(0.9 * std::max(keptFraction, searchFraction));
        };
        for (const auto& candidate : candidates) {
            if (stop.stop_requested()) throw RenderCancelled();
            phase = "could not write the candidate start";
            auto recipe = makeRecipe(request.seed, candidate, source, engineBuild, request.sampleRate);
            if (!appendJournal(work, JournalStart{recipe}, error)) throw std::runtime_error(error);
            ++result.attempts;
            phase = "could not render or measure the candidate";
            const auto start = std::chrono::steady_clock::now();
            const auto pcm = renderOneShot(recipe, source, stop);
            result.renderTimes.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start));
            const auto renderTime = std::chrono::duration_cast<std::chrono::milliseconds>(result.renderTimes.back());
            auto quality = assessOneShot(pcm.interleaved, pcm.sampleRate, pcm.channels, fingerprints);
            if (!quality) {
                phase = "could not write the candidate rejection";
                const auto duplicate = quality.duplicateOf
                    ? std::optional{keptOrdinals.at(*quality.duplicateOf)} : std::nullopt;
                const JournalAttempt dropped{recipe, false, std::string(qualityReason(quality.rejection)),
                                             renderTime, {}, duplicate};
                if (!appendJournal(work, dropped, error)) throw std::runtime_error(error);
                updateProgress();
                continue;
            }

            phase = "could not publish the candidate and its recipe";
            const auto name = shotName(sounds.size() + 1);
            const auto sidecar = name + ".recipe.json";
            const auto waveAllowance = waveStorageBytes(pcm.interleaved.size());
            SoundRecord record{name, {waveAllowance, std::string(64, '0')}, std::move(recipe)};
            const auto recordAllowance = encodeSoundRecord(record).size();
            requireBudget(work, waveAllowance + recordAllowance);
            const auto recordBytes = writePair(folder, record, pcm, recordAllowance, stop);
            result.soundBytes += record.audio.bytes + recordBytes;
            phase = "could not write the kept candidate";
            const JournalAttempt kept{record.recipe, true, "passed the one-shot quality checks", renderTime, name, {}};
            if (!appendJournal(work, kept, error)) throw std::runtime_error(error);
            fingerprints.push_back(std::move(*quality.fingerprint));
            keptOrdinals.push_back(candidate.ordinal);
            sounds.push_back({name, name, sidecar, std::move(record.audio.blake3)});
            result.kept = sounds.size();
            updateProgress();
            if (sounds.size() == kKitSounds) break;
        }
        phase = "the Foundry walk did not produce twelve usable sounds";
        if (sounds.size() != kKitSounds) throw std::runtime_error(phase);

        // The Store builds a staged project, its SQLite journal and a share
        // copy before publishing the template. Reserve room for all of them.
        phase = "could not publish the kit template";
        requireBudget(work, kitOverhead + 12 * result.soundBytes);
        result.project = writeKit(folder, sounds, request.sampleRate, stop);
        phase = "could not write the session summary";
        const JournalSummary summary{JournalOutcome::Completed, "published the kit", static_cast<std::uint32_t>(result.attempts),
                                     static_cast<std::uint32_t>(result.kept)};
        if (!appendJournal(work, summary, error)) throw std::runtime_error(error);
        work.progress(1.0);
        return true;
    } catch (const std::exception& problem) {
        error = problem.what();
        // Stop and budget refusal prevent further writes. An interrupted
        // candidate already has its durable Started line in the journal.
        if (!stop.stop_requested()) {
            const JournalSummary summary{JournalOutcome::Failed, phase, static_cast<std::uint32_t>(result.attempts),
                                         static_cast<std::uint32_t>(result.kept)};
            std::string ignored;
            (void)appendJournal(work, summary, ignored);
        }
        return false;
    }
}

} // namespace adi::foundry
