// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/wave.hpp"

#include "adi/audio/wav_file.hpp"
#include "adi/media/blake3.hpp"
#include "temp_directory.hpp"

#include <array>
#include <iostream>
#include <stdexcept>

int main() {
    try {
        const adi::test::TempDirectory fixture("foundry_wave", "publication");
        const auto destination = fixture.path() / "sound.wav";
        const std::array<float, 6> pcm{0.5f, -0.5f, 0.25f, -0.125f, 0.0f, 0.0f};
        const auto file = adi::foundry::writeWave(destination, pcm, 44100, 2);
        if (file.blake3 != adi::media::blake3File(destination).hex ||
            file.bytes != std::filesystem::file_size(destination) ||
            file.bytes > adi::foundry::waveStorageBytes(pcm.size()))
            throw std::runtime_error("publication did not bind the exact file and budget");
        {
            adi::audio::WavReader in(destination);
            std::array<float, pcm.size()> decoded{};
            if (in.sampleRate() != 44100 || in.channels() != 2 || in.frames() != 3 ||
                in.format() != adi::audio::WavFormat::Float32 || in.read(decoded.data(), 3) != 3 || decoded != pcm)
                throw std::runtime_error("the file changed project rate or samples");
        }
        bool refused = false;
        try {
            const std::array<float, 2> different{0.8f, 0.0f};
            (void)adi::foundry::writeWave(destination, different, 48000, 2);
        } catch (const std::runtime_error&) {
            refused = true;
        }
        if (!refused || file.blake3 != adi::media::blake3File(destination).hex ||
            std::filesystem::exists(fixture.path() / "sound.wav.stage"))
            throw std::runtime_error("a colliding publication changed the sound or left a stage");

        std::stop_source cancel;
        (void)cancel.request_stop();
        const auto cancelled = fixture.path() / "cancelled.wav";
        refused = false;
        try {
            (void)adi::foundry::writeWave(cancelled, pcm, 44100, 2, cancel.get_token());
        } catch (const std::runtime_error&) {
            refused = true;
        }
        if (!refused || std::filesystem::exists(cancelled) ||
            std::filesystem::exists(fixture.path() / "cancelled.wav.stage"))
            throw std::runtime_error("a cancelled WAVE was published");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
