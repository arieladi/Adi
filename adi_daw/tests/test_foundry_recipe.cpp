// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/foundry/recipe.hpp"
#include "adi/foundry/sound_record.hpp"
#include "temp_directory.hpp"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace {

using namespace adi;
using namespace adi::foundry;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Modify>
void requireRefusal(const control::Json& original, Modify modify) {
    auto bad = original;
    modify(bad);
    try {
        (void)parseRecipe(bad);
        throw std::runtime_error("a malformed recipe was accepted");
    } catch (const std::invalid_argument&) {}
}

std::string wavBytes(const std::filesystem::path& path, const Pcm& pcm) {
    {
        audio::WavWriter writer(path, pcm.sampleRate, pcm.channels, audio::WavFormat::Float32);
        writer.write(pcm.interleaved.data(), static_cast<std::uint32_t>(pcm.interleaved.size() / pcm.channels));
        writer.close();
    }
    std::ifstream stream(path, std::ios::binary);
    require(stream.good(), "open replayed WAV");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

int run(const std::filesystem::path& sample) {
    constexpr auto seed = std::numeric_limits<std::uint64_t>::max();
    const auto recipe = makeRecipe(seed, walkOneShot(seed, 1).front(), sample, "test-engine-build", 44100);
    const auto document = recipeJson(recipe);
    const auto encoded = document.dump();
    require(document.at("seed").get<std::string>() == "18446744073709551615" &&
                document.at("instrumentVersion").get<std::string>() == kInstrumentVersion &&
                document.at("source").at("asset").get<std::string>() == kBundledSample &&
                document.at("source").at("blake3").get<std::string>() == kBundledSampleBlake3,
            "the recipe preserves the full seed and pins portable sample identity");
    const auto replay = parseRecipe(control::Json::parse(encoded));
    require(replay == recipe && recipeJson(replay).dump() == encoded, "the exact recipe survives serialization");
    require(replay.render.frames == 44100 && replay.render.note.endFrame == 22050,
            "the note and output bounds retain the project's sample rate");

    const test::TempDirectory temp("foundry", "recipe");
    const auto original = wavBytes(temp.path() / "original.wav", renderOneShot(recipe, sample));
    const auto regenerated = wavBytes(temp.path() / "replayed.wav", renderOneShot(replay, sample));
    require(original.size() > 100000 && original == regenerated, "independent native renders give identical WAV bytes");
    const SoundRecord sound{"shot-01.wav", {original.size(), std::string(64, 'a')}, recipe};
    const auto sidecar = temp.path() / "shot-01.wav.recipe.json";
    writeSoundRecord(sidecar, encodeSoundRecord(sound));
    std::ifstream soundFile(sidecar, std::ios::binary);
    const std::string soundBytes{std::istreambuf_iterator<char>(soundFile), std::istreambuf_iterator<char>()};
    const auto recorded = decodeSoundRecord(soundBytes);
    require(recorded.audioName == sound.audioName && recorded.audio.bytes == sound.audio.bytes &&
                recorded.audio.blake3 == sound.audio.blake3 && recorded.recipe == recipe,
            "the published sidecar binds the readable recipe to the WAVE digest");

    requireRefusal(document, [](auto& json) { json["version"] = 2; });
    requireRefusal(document, [](auto& json) { json["instrumentVersion"] = "unknown"; });
    requireRefusal(document, [](auto& json) { json["seed"] = "01"; });
    requireRefusal(document, [](auto& json) { json["source"]["blake3"] = "foreign sample"; });
    requireRefusal(document, [](auto& json) { json["source"]["asset"] = "../outside.wav"; });
    requireRefusal(document, [](auto& json) { json["audio"]["sampleRate"] = 0; });
    requireRefusal(document, [](auto& json) { json["note"]["key"] = 256; });
    requireRefusal(document, [](auto& json) { json["patch"]["parameters"][0]["real"] = 2; });
    requireRefusal(document, [](auto& json) { json["patch"]["parameters"][1]["real"] = 15; });
    requireRefusal(document, [](auto& json) { json["extra"] = "unrecognized"; });
    try {
        (void)renderOneShot(recipe, temp.path() / "original.wav");
        throw std::runtime_error("render used bytes other than the bundled sample");
    } catch (const std::invalid_argument&) {}

    std::puts("PASS: Foundry portable recipe with byte-exact WAV replay");
    return 0;
}

} // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        if (argc != 2) throw std::invalid_argument("supply the bundled Snare Dry fixture path");
        return run(argv[1]);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
