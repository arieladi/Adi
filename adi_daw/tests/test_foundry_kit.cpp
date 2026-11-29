// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"

#include "adi/audio/wav_file.hpp"
#include "adi/foundry/kit.hpp"
#include "adi/history.hpp"
#include "adi/media/blake3.hpp"
#include "adi/store.hpp"
#include "juce/builtin_host.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace {

using namespace adi;
using namespace adi::foundry;
namespace fs = std::filesystem;
constexpr std::uint32_t rate = 48000;
int failures = 0;

void check(bool value, const char* message) {
    if (value) return;
    ++failures;
    std::cerr << message << '\n';
}

bool refuses(const fs::path& directory, std::span<const KitSound> sounds, std::stop_token stop = {}) {
    try {
        (void)writeKit(directory, sounds, rate, stop);
        return false;
    } catch (const std::exception&) {
        return true;
    }
}

#if ADI_WITH_PD
double frequency(std::size_t slot) { return 187.5 * static_cast<double>(slot + 1); }

std::vector<KitSound> sources(const fs::path& directory) {
    fs::create_directory(directory / "sounds");
    fs::create_directory(directory / "recipes");
    std::vector<KitSound> files;
    for (std::size_t slot = 0; slot < kKitSounds; ++slot) {
        const auto label = "Sound " + std::to_string(slot + 1);
        const auto audio = fs::path("sounds") / (label + ".wav");
        const auto recipe = fs::path("recipes") / (label + ".json");
        std::array<float, 4096> tone{};
        for (std::size_t frame = 0; frame < tone.size(); ++frame) {
            const double phase = 2 * std::numbers::pi * frequency(slot) * static_cast<double>(frame) / rate;
            tone[frame] = static_cast<float>(.2 * std::sin(phase));
        }
        audio::WavWriter writer(directory / audio, rate, 1, audio::WavFormat::Float32);
        writer.write(tone.data(), static_cast<std::uint32_t>(tone.size()));
        writer.close();
        std::ofstream(directory / recipe) << Payload{{"fixture", slot}}.dump();
        const auto hash = media::blake3File(directory / audio);
        if (!hash) throw std::runtime_error("fixture audio hash failed");
        files.push_back({label, audio, recipe, hash.hex});
    }
    return files;
}

double bin(std::span<const float> frames, double hz) {
    double sinSum = 0, cosSum = 0;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const double phase = 2 * std::numbers::pi * hz * static_cast<double>(i) / rate;
        sinSum += frames[i] * std::sin(phase);
        cosSum += frames[i] * std::cos(phase);
    }
    return std::hypot(sinSum, cosSum) / static_cast<double>(frames.size());
}

double testNote(device::DeviceInstance& sampler, int key) {
    std::array<std::array<float, 128>, 2> audio{};
    float* out[]{audio[0].data(), audio[1].data()};
    engine::Event note;
    note.type = engine::EventType::NoteOn;
    note.noteId = 100;
    note.dim = static_cast<std::uint16_t>(key);
    note.value = 1;
    engine::NodeIo io;
    io.out = out;
    io.channels = 2;
    io.frames = static_cast<std::int32_t>(audio[0].size());
    io.events = {&note, 1};
    sampler.process(io);
    double peak = 0;
    for (const auto sample : audio[0]) peak = std::max(peak, std::abs(static_cast<double>(sample)));
    return peak;
}

void playsEveryAssignedSlot(Store& store, std::int64_t samplerId) {
    constexpr std::size_t block = 128;
    engine::Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(store, device::withBuiltinDevices(), {2, rate, block}))
        throw std::runtime_error("could not open kit for playback: " + session.error());
    auto* sampler = session.instanceFor(samplerId);
    if (!sampler) throw std::runtime_error("opened kit has no live Sampler");
    const auto state = sampler->saveState("state");
    auto malformed = Payload::from_cbor(state);
    malformed["slotKeys"][0] = -1;
    check(!sampler->loadState("state", Payload::to_cbor(malformed)) && sampler->saveState("state") == state,
          "invalid slot key refuses the whole state");
    check(testNote(*sampler, 60) == 0, "a key outside the kit cannot play its samples");

    session.transport().play();
    std::array<std::array<float, block>, 2> audio{};
    float* out[]{audio[0].data(), audio[1].data()};
    engine::AudioIo io;
    io.out = out;
    io.numOut = 2;
    io.frames = static_cast<std::int32_t>(block);
    std::vector<float> recorded;
    const auto totalFrames = (kKitSounds - 1) * rate + 8192;
    recorded.reserve(totalFrames + block);
    while (recorded.size() < totalFrames) {
        (void)session.clips()->prime();
        session.process(io);
        recorded.insert(recorded.end(), audio[0].begin(), audio[0].end());
    }
    for (std::size_t slot = 0; slot < kKitSounds; ++slot) {
        const auto sound = std::span(recorded).subspan(slot * rate + 512, 1024);
        const auto root = bin(sound, frequency(slot));
        double other = 0;
        for (std::size_t candidate = 0; candidate < kKitSounds; ++candidate)
            if (candidate != slot) other = std::max(other, bin(sound, frequency(candidate)));
        check(root > .01 && root > 5 * other, "each audition note plays its one sample at original pitch");
    }
    auto legacy = Payload::from_cbor(state);
    legacy.erase("slotKeys");
    check(sampler->loadState("state", Payload::to_cbor(legacy)) && testNote(*sampler, 60) > .01,
          "legacy Sampler state restores full-range slot playback");
}

void createsPlayableKit() {
    const test::TempDirectory directory("foundry_kit", "run");
    const auto files = sources(directory.path());
    std::stop_source cancelled;
    cancelled.request_stop();
    auto wrong = files;
    wrong.back().audioBlake3 = std::string(64, '0');
    check(refuses(directory.path(), files, cancelled.get_token()) && refuses(directory.path(), wrong) &&
              !fs::exists(directory.path() / kKitFilename), "cancellation and a changed sound refuse publication");
    wrong = files;
    wrong.back().recipe = "../recipe.json";
    check(refuses(directory.path(), wrong), "a recipe path may not escape the session");
    std::error_code linkError;
    fs::create_directory_symlink(directory.path() / "recipes", directory.path() / "recipe-alias", linkError);
    if (!linkError) {
        wrong = files;
        wrong.back().recipe = fs::path("recipe-alias") / files.back().recipe.filename();
        check(refuses(directory.path(), wrong), "a recipe path may not traverse a redirected directory");
        fs::remove(directory.path() / "recipe-alias");
    }
    const auto result = writeKit(directory.path(), files, rate);
    check(result == directory.path() / kKitFilename && refuses(directory.path(), files), "existing kit is never replaced");

    StoreError error = StoreError::Ok;
    auto store = Store::open(result, error, false);
    if (!store) throw std::runtime_error("could not reopen the kit");
    auto& db = store->db();
    check(db.execAndGet("SELECT count(*) FROM devices").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM plugin_state WHERE stream_role LIKE 'sample:%'").getInt() == 12,
          "one instrument owns twelve persisted sample slots");
    check(db.execAndGet("SELECT count(*) FROM media_files WHERE abs_path_hint IS NULL AND rel_path LIKE 'sounds/%'")
              .getInt() == 12, "kit media resolves relative to the session");
    check(!History(*store).canUndo() && db.execAndGet("SELECT value FROM adi_meta WHERE key='template'").getString() == "1",
          "template opens at an editable baseline without generation steps in Undo");

    SQLite::Statement meta(db, "SELECT value FROM adi_meta WHERE key=?");
    meta.bind(1, kKitMetadata);
    if (!meta.executeStep()) throw std::runtime_error("kit recipe trace was lost");
    const auto trace = Payload::parse(meta.getColumn(0).getString());
    for (std::size_t i = 0; i < files.size(); ++i) {
        const auto& row = trace.at("sounds").at(i);
        const auto recipeHash = media::blake3File(directory.path() / files[i].recipe);
        check(row.at("slot") == i + 1 && row.at("key") == kFirstKitKey + static_cast<int>(i) &&
                  row.at("recipe") == files[i].recipe.generic_string() && row.at("recipeBlake3") == recipeHash.hex &&
                  row.at("audioBlake3") == files[i].audioBlake3,
              "slot and key resolve to the exact recipe and audio digests");
    }
    playsEveryAssignedSlot(*store, trace.at("device").get<std::int64_t>());
}
#endif

} // namespace

int main() {
    const test::TempDirectory directory("foundry_kit", "empty");
    check(refuses(directory.path(), {}), "a stray or partial kit cannot publish");
#if ADI_WITH_PD
    try {
        createsPlayableKit();
    } catch (const std::exception& error) {
        ++failures;
        std::cerr << error.what() << '\n';
    }
#endif
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
