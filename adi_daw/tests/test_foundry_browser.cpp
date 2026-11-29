// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/browser.hpp"

#include "temp_directory.hpp"

#include <iostream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
using namespace adi::foundry;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void run(const fs::path& bundledSample) {
    const adi::test::TempDirectory fixture("foundry_browser", "verified");
    const auto root = fs::canonical(fixture.path());
    const auto session = root / ("foundry-" + std::string(64, 'a'));
    fs::create_directory(session);
    fs::create_directory(root / "ordinary-user-folder");
    const auto audio = session / "shot-01.wav";
    const auto recipe = makeRecipe(29, walkOneShot(29, 1).front(), bundledSample, "browser-test");
    std::vector<float> samples(2 * recipe.render.frames, 0);
    samples[0] = 0.25f;
    samples[1] = -0.25f;
    const auto wave = writeWave(audio, samples, 48000, 2);
    writeSoundRecord(session / "shot-01.wav.recipe.json", encodeSoundRecord({"shot-01.wav", wave, recipe}));
    (void)writeWave(session / "orphan.wav", samples, 48000, 2);
    writeSoundRecord(session / "missing.wav.recipe.json", encodeSoundRecord({"missing.wav", wave, recipe}));
    writeSoundRecord(root / "ordinary-user-folder" / "shot-02.wav.recipe.json",
                     encodeSoundRecord({"shot-02.wav", wave, recipe}));

    const auto source = scanBrowserSource(root);
    const auto& library = source.files();
    const auto& listing = library.listing();
    require(listing.places.size() == 1 && listing.places.front().name == "Foundry" && !listing.places.front().removable,
            "the Browser has a managed Foundry Place");
    const auto& volume = listing.places.front().volumeId;
    const auto folders = library.folders(volume);
    require(folders.size() == 2 && folders.back().path == session.filename(), "the verified session has its own group");
    std::vector<const adi::ui::LibraryFile*> results;
    library.appendSamples(adi::ui::LibraryQuery{"shot 01"}, &volume, results);
    require(listing.files.size() == 1 && results.size() == 1 && results.front()->path == audio,
            "the actual Browser query sees just the verified sample");
    const auto* record = source.recipeFor(audio);
    require(record && record->audio.blake3 == wave.blake3 && record->recipe == recipe,
            "the recipe and digest are readable by selected sound");
    adi::ui::LibraryListing combined;
    combined.places.push_back({"User Library", root / "ordinary-user-folder", "user"});
    source.appendTo(combined);
    const adi::ui::BrowserLibrarySnapshot appSnapshot(std::move(combined));
    require(appSnapshot.listing().places.size() == 2 && appSnapshot.folders(volume).size() == 2 &&
                appSnapshot.matchingFileAtPath(audio, adi::ui::LibraryQuery{"shot 01"}),
            "the native Browser worker merges the Foundry without replacing its existing Places");

    fs::remove(audio);
    samples[0] = 0.5f;
    (void)writeWave(audio, samples, 48000, 2);
    require(scanBrowserSource(root).files().listing().files.empty(), "same-size edits fail the recorded digest check");

    std::stop_source stop;
    (void)stop.request_stop();
    require(scanBrowserSource(root, stop.get_token()).files().listing().places.empty(), "a cancelled scan publishes nothing");
}

} // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        if (argc != 2) throw std::invalid_argument("supply the bundled Snare Dry fixture path");
        run(argv[1]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
