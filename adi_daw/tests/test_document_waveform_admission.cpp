// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <array>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace {
using namespace adi;
using namespace std::chrono_literals;
using adi::ui::ProjectDocument;
namespace fs = std::filesystem;

int checks = 0, failures = 0;
void check(bool good, const char* description) {
    ++checks;
    if (good) return;
    ++failures;
    std::printf("FAIL: %s\n", description);
}

void require(bool good, const std::string& description) {
    if (!good) throw std::runtime_error(description);
}

bool waitIdle(ui::WaveformCache& cache) {
    for (int attempt = 0; attempt != 3000 && !cache.idle(); ++attempt) std::this_thread::sleep_for(1ms);
    return cache.idle();
}

engine::AudioClipSource importTone(Store& store, const fs::path& path, std::int64_t id, float peak) {
    std::array<float, 4096> buffer{};
    for (std::size_t i = 1024; i < 2048; ++i) buffer[i] = peak;
    {
        audio::WavWriter wav(path, 44100, 1, audio::WavFormat::Float32);
        wav.write(buffer.data(), static_cast<std::uint32_t>(buffer.size()));
        wav.close();
    }
    const auto imported = media::importMedia(store, path, id, 0);
    require(imported.ok, imported.error);
    engine::AudioClipSource source;
    source.mediaId = imported.mediaId;
    source.mediaInfo.emplace();
    source.mediaInfo->contentHash = media::mediaRow(store.db(), imported.mediaId).at("hash_blake3").get<std::string>();
    return source;
}

std::unique_ptr<media::ProjectJobAdmission> exclude(const Store& store, std::uint32_t domain) {
    std::error_code error;
    const auto* bound = store.boundFileLease();
    require(bound != nullptr, "the document has a native binding");
    auto result = media::ProjectJobAdmission::acquire(bound->path(), bound->identity(), domain,
                                                       media::ProjectJobAdmissionMode::exclusive, error);
    require(bool(result), error.message());
    return result;
}

bool bothDelivered(ui::WaveformCache& cache, const engine::AudioClipSource& source) {
    for (int attempt = 0; attempt != 3000; ++attempt) {
        const auto peaks = cache.peaks(source);
        const auto onsets = cache.transients(source);
        if (peaks && onsets) return peaks->finest().contentHash == source.mediaInfo->contentHash;
        std::this_thread::sleep_for(1ms);
    }
    return false;
}

void conflict(ui::WaveformCache& cache, const engine::AudioClipSource& source, const char* description) {
    (void)cache.peaks(source);
    (void)cache.transients(source);
    require(waitIdle(cache), "both read attempts finish while retirement holds admission");
    check(!cache.holds(source.mediaInfo->contentHash) && !cache.transients(source), description);
    require(waitIdle(cache), "a second deferred attempt settles too");
}

void nativeReads() {
    constexpr std::uint32_t domain = 37;
    test::TempDirectory tmp{"waveform_native_admission", "song"};
    const auto original = tmp.path() / "Original.adi";
    const auto destination = tmp.path() / "Destination.adi";
    std::string error;
    auto document = ProjectDocument::open(original, true, {}, error, nullptr,
        [](const Store& store) -> std::optional<media::SongTrashConfiguration> {
            return media::SongTrashConfiguration{"test-vault",
                media::MediaRetirementLedger::forStore("test.waveform.admission", store),
                domain, [](media::SongTrashRetirementJob){}};
        });
    require(bool(document), error);
    require(document->store().songTrashAdmissionDomain() == domain, "the fixture opted into real admission");
    auto& cache = document->waveforms();
    const auto first = importTone(document->store(), tmp.path() / "First.wav", 12, 0.15f);
    auto hold = exclude(document->store(), domain);
    conflict(cache, first, "fresh waveform and transient readers both defer under native retirement admission");
    hold.reset();
    check(bothDelivered(cache, first), "the first request retries after retirement releases its lease");

    const auto second = importTone(document->store(), tmp.path() / "Second.wav", 13, 0.25f);
    hold = exclude(document->store(), domain);
    conflict(cache, second, "the idle cached Store also needs fresh admission before either build");
    hold.reset();
    check(bothDelivered(cache, second), "both builds retry on the reused reader after release");

    hold = exclude(document->store(), domain);
    require(document->saveAs(destination), document->error());
    require(document->store().songTrashAdmissionDomain() == domain, "Save As rebinds the configured document");
    const auto third = importTone(document->store(), tmp.path() / "Third.wav", 14, 0.35f);
    check(bothDelivered(cache, third), "the old project's exclusion does not block the new native Save As reader");
}
} // namespace

int main() {
    try {
        nativeReads();
    } catch (const std::exception& failure) {
        std::printf("Fixture failure: %s\n", failure.what());
        return 1;
    }
    std::printf("document waveform admission: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
