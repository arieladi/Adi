// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/digest.hpp"
#include "adi/foundry/browser.hpp"
#include "adi/foundry/journal.hpp"
#include "adi/foundry/kit.hpp"
#include "adi/foundry/runner.hpp"
#include "adi/foundry/sound_record.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using namespace adi;
using namespace adi::foundry;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

constexpr std::uint64_t seed = 20261129;
constexpr std::uint32_t rate = 48000;

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

std::string bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    require(input.good(), "open produced file: " + media::pathUtf8(path));
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::uintmax_t directoryBytes(const fs::path& path) {
    std::uintmax_t total = 0;
    for (const auto& entry : fs::recursive_directory_iterator(path)) {
        const auto status = entry.symlink_status();
        if (fs::is_regular_file(status)) total += entry.file_size();
        else require(fs::is_directory(status), "the kit contains an unexpected non-file entry");
    }
    return total;
}

struct OutputStats {
    std::uintmax_t wavBytes = 0;
    std::uintmax_t recipeBytes = 0;
};

OutputStats verifyKit(const KitRun& result, const fs::path& session, const fs::path& replayDirectory,
                      const fs::path& sample, std::string_view sourceUuid) {
    require(result.project == session / kKitFilename, "the session published its own template");

    StoreError status{};
    auto kit = Store::open(result.project, status, true);
    require(kit && status == StoreError::Ok && !kit->projectUuid().empty() && kit->projectUuid() != sourceUuid,
            "the template independently reopens with a fresh project identity");
    auto& db = kit->db();
    require(db.execAndGet("SELECT sample_rate FROM project").getInt64() == rate &&
                db.execAndGet("SELECT value FROM adi_meta WHERE key='template'").getString() == "1",
            "the kit is an editable template at the source project rate");
    const auto trace = control::Json::parse(db.execAndGet("SELECT value FROM adi_meta WHERE key='foundry.kit'").getString());
    const auto& sounds = trace.at("sounds");
    require(sounds.is_array() && sounds.size() == kKitSounds &&
                db.execAndGet("SELECT count(*) FROM plugin_state WHERE stream_role LIKE 'sample:%'").getInt64() ==
                    static_cast<std::int64_t>(kKitSounds),
            "the kit references exactly twelve persisted Sampler sounds");

    std::size_t wavFiles = 0, recipeFiles = 0;
    for (const auto& entry : fs::directory_iterator(session)) {
        const auto name = media::pathUtf8(entry.path().filename());
        if (name.starts_with("shot-") && name.ends_with(".wav")) ++wavFiles;
        if (name.starts_with("shot-") && name.ends_with(".wav.recipe.json")) ++recipeFiles;
    }
    require(wavFiles == kKitSounds && recipeFiles == kKitSounds, "the session contains twelve output pairs");

    OutputStats storage;
    std::set<std::string> hashes;
    const auto walk = walkOneShot(seed, result.attempts);
    for (const auto& sound : sounds) {
        const auto name = sound.at("audio").get<std::string>();
        const auto recipeName = sound.at("recipe").get<std::string>();
        require(fs::path(name).filename() == fs::path(name) && recipeName == name + ".recipe.json",
                "each template sound names a WAV and recipe within the session");
        const auto wav = session / name;
        const auto recipeFile = session / recipeName;
        const auto recipeBytes = bytes(recipeFile);
        const auto recorded = decodeSoundRecord(recipeBytes);
        const auto wavHash = media::blake3File(wav);
        const auto recipeHash = media::blake3File(recipeFile);
        require(wavHash && recipeHash && recorded.audioName == name &&
                    recorded.audio.blake3 == wavHash.hex && recorded.audio.bytes == fs::file_size(wav) &&
                    sound.at("audioBlake3").get<std::string>() == wavHash.hex &&
                    sound.at("recipeBlake3").get<std::string>() == recipeHash.hex &&
                    hashes.insert(wavHash.hex).second, "the template and recipe attest each unique sound's actual bytes");

        const auto& recipe = recorded.recipe;
        require(recipe.seed == seed && recipe.render.sampleRate == rate && recipe.instrumentVersion == kInstrumentVersion &&
                    !recipe.engineBuild.empty() && recipe.sourceBlake3 == kBundledSampleBlake3 &&
                    recipe.candidate.ordinal > 0 && recipe.candidate.ordinal <= walk.size() &&
                    recipe.candidate == walk[recipe.candidate.ordinal - 1] && recipe.candidate.settings.size() == 41,
                "the recipe records the seed, source, builds, rate and complete settings of the attempted sound");
        {
            audio::WavReader reader(wav);
            require(reader.sampleRate() == recipe.render.sampleRate && reader.channels() == recipe.render.channels &&
                        reader.frames() == recipe.render.frames,
                    "published WAVE format matches the recipe");
        }

        const auto pcm = renderOneShot(recipe, sample);
        const auto replayPath = replayDirectory / name;
        (void)writeWave(replayPath, pcm.interleaved, pcm.sampleRate, pcm.channels);
        require(bytes(wav) == bytes(replayPath), "a fresh render of the saved recipe reproduces its exact WAVE bytes");
        storage.wavBytes += recorded.audio.bytes;
        storage.recipeBytes += recipeBytes.size();
    }
    require(storage.wavBytes + storage.recipeBytes == result.soundBytes, "the runner's sound byte count matches disk");
    return storage;
}

void report(const KitRun& result, const OutputStats& storage, std::uintmax_t fullBytes,
            std::chrono::steady_clock::duration elapsed) {
    using Milliseconds = std::chrono::duration<double, std::milli>;
    const auto renderTotal = std::accumulate(result.renderTimes.begin(), result.renderTimes.end(), 0ns);
    const auto renderMs = Milliseconds(renderTotal).count();
    const auto measured = std::minmax_element(result.renderTimes.begin(), result.renderTimes.end());
    constexpr auto kitMultiplier = 300 / kKitSounds;
    std::printf("attempts=%zu kept=%zu wall_ms=%.3f\n", result.attempts, result.kept, Milliseconds(elapsed).count());
    std::printf("render_first_ms=%.3f render_mean_ms=%.3f render_min_ms=%.3f render_max_ms=%.3f render_total_ms=%.3f\n",
                Milliseconds(result.renderTimes.front()).count(), renderMs / static_cast<double>(result.renderTimes.size()),
                Milliseconds(*measured.first).count(), Milliseconds(*measured.second).count(), renderMs);
    std::printf("storage_wav_bytes=%ju storage_recipe_bytes=%ju storage_wav_and_recipe_bytes=%ju storage_full_session_bytes=%ju\n",
                storage.wavBytes, storage.recipeBytes, result.soundBytes, fullBytes);
    std::printf("storage_300_wav_and_recipe_bytes=%ju storage_300_as_25_sessions_bytes=%ju\n",
                result.soundBytes * kitMultiplier, fullBytes * kitMultiplier);
}

int run(const fs::path& sample, const fs::path& outputRoot) {
    const test::TempDirectory temp("foundry_run", "independent");
    const auto originalPath = temp.path() / "Untouched source.adi";
    StoreError storeError{};
    auto original = Store::createNewProject(originalPath, storeError);
    require(static_cast<bool>(original), "create a project separate from the Foundry session");
    OpRequest label;
    label.opType = "project.setName";
    label.payload = {{"name", "Leave this song alone"}};
    require(OpJournal(*original).commit(label).ok, "give the original song a real user edit");
    const auto originalUuid = original->projectUuid();
    const auto originalDigest = digestProject(*original).text;
    const auto originalHead = OpJournal(*original).headSeq();
    require(!originalUuid.empty() && originalHead.has_value() && original->close(), "close the original project");
    original.reset();
    const auto originalBytes = bytes(originalPath);

    control::JobBook jobs;
    const auto root = outputRoot.empty() ? temp.path() : outputRoot;
    const SessionOptions options{root, "foundry-run-test", originalUuid, {90s, 256ULL * 1024 * 1024}};
    std::string error;
    unsigned confirmations = 0;
    auto session = Session::create(jobs, options, [&](const StartConsent& consent) {
        ++confirmations;
        require(consent.directory.parent_path() == fs::canonical(root) && !fs::exists(consent.directory) &&
                    consent.limits.wallTime == options.limits.wallTime && consent.limits.diskBytes == options.limits.diskBytes,
                "consent names the new output folder and its complete budgets before any writes");
        return true;
    }, error);
    require(static_cast<bool>(session), "create the Foundry session: " + error);
    require(confirmations == 1, "the user is asked exactly once");

    KitRun result;
    const KitRequest request{sample, seed, rate};
    const auto worker = [&](Work& work, std::string& failure) { return produceKit(work, request, result, failure); };
    auto occupied = render::tryStartHeavyJob("Other export");
    require(static_cast<bool>(occupied), "hold the ordinary render lease before trying Foundry");
    const bool deferred = !session->start(worker, error);
    const auto pending = session->status();
    require(deferred && !error.empty() && pending && pending->state == control::JobState::Pending &&
                fs::is_empty(session->directory()),
            "an existing ordinary render defers the actual Foundry job without creating output");
    occupied.reset();
    const auto start = std::chrono::steady_clock::now();
    const bool started = session->start(worker, error);
    require(started, "start the actual Foundry worker: " + error);
    session->wait();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto completed = session->status();
    require(completed && completed->state == control::JobState::Completed && completed->progress == 1 &&
                confirmations == 1, "the session and template finish under one consent grant: " +
                (completed ? completed->error : std::string("missing job")));
    require(result.kept == kKitSounds && result.attempts >= result.kept &&
                result.renderTimes.size() == result.attempts &&
                std::ranges::all_of(result.renderTimes, [](auto duration) { return duration > 0ns; }),
            "record actual render times for every attempted sample");

    const auto replayDirectory = temp.path() / "independent-replay";
    require(fs::create_directory(replayDirectory), "create temporary storage for replay verification");
    const auto storage = verifyKit(result, session->directory(), replayDirectory, sample, originalUuid);
    const auto browser = scanBrowserSource(session->directory().parent_path());
    const auto& files = browser.files();
    require(files.matchingFileAtPath(result.project, ui::LibraryQuery{"Foundry Kit"}),
            "the generated template is available through the Browser index");
    std::size_t listedSamples = 0;
    for (const auto& file : files.listing().files) {
        if (file.path.parent_path() != session->directory() || !file.isSample()) continue;
        require(browser.recipeFor(file.path), "a listed session sound can open its exact recipe");
        ++listedSamples;
    }
    require(listedSamples == kKitSounds, "all twelve retained sounds are listed");
    const auto journal = readJournal(session->directory());
    require(journal && journal->tail == JournalTail::Clean && journal->records.size() == 2 * result.attempts + 1,
            "the completed run durably journals the start and disposition of each attempt");
    std::size_t accepted = 0;
    for (std::size_t attemptIndex = 0; attemptIndex < result.attempts; ++attemptIndex) {
        const auto& beginning = std::get<JournalStart>(journal->records.at(2 * attemptIndex));
        const auto& outcome = std::get<JournalAttempt>(journal->records.at(2 * attemptIndex + 1));
        require(beginning.recipe == outcome.recipe && !outcome.reason.empty() &&
                    outcome.accepted == outcome.keptFilename.has_value(), "each candidate has a named outcome");
        if (!outcome.keptFilename) continue;
        const auto* record = browser.recipeFor(session->directory() / *outcome.keptFilename);
        require(record && record->recipe == beginning.recipe, "the journal links the actual listed sound to the attempt");
        ++accepted;
    }
    const auto& summary = std::get<JournalSummary>(journal->records.back());
    require(summary.outcome == JournalOutcome::Completed && summary.attempts == result.attempts &&
                summary.kept == accepted && accepted == kKitSounds, "the terminal summary matches the retained kit");
    require(bytes(originalPath) == originalBytes, "the original project file is byte-for-byte unchanged");
    original = Store::open(originalPath, storeError, true);
    require(original && original->projectUuid() == originalUuid && digestProject(*original).text == originalDigest &&
                OpJournal(*original).headSeq() == originalHead,
            "the original project identity, musical state and journal head stayed fixed");

    const auto fullBytes = directoryBytes(session->directory());
    require(fullBytes > result.soundBytes, "full-session storage includes the template");
    report(result, storage, fullBytes, elapsed);
    if (!outputRoot.empty())
        std::printf("session_directory=%s\n", media::pathUtf8(session->directory()).c_str());
    std::puts("PASS: Foundry generated twelve unique and byte-reproducible sounds in an isolated kit");
    return 0;
}

} // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        if (argc != 2 && (argc != 4 || fs::path(argv[2]) != "--output-root"))
            throw std::invalid_argument("usage: adi_foundry_run_tests <bundled-sample.wav> [--output-root <directory>]");
        return run(fs::absolute(argv[1]), argc == 4 ? fs::absolute(argv[3]) : fs::path{});
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "FAIL: %s\n", failure.what());
        return 1;
    }
}
