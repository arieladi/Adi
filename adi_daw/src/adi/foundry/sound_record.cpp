// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/sound_record.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/media/publish_file.hpp"

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace adi::foundry {
namespace {

bool validAudio(const std::string& name, const WaveFile& audio) {
    return name.ends_with(".wav") && name.size() <= 64 && name.front() != '.' &&
           std::ranges::all_of(name, [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
           }) && audio.bytes > 0 && audio.blake3.size() == 64 &&
           std::ranges::all_of(audio.blake3, [](char c) {
               return (c >= 'a' && c <= 'f') || (c >= '0' && c <= '9');
           });
}

} // namespace

std::string encodeSoundRecord(const SoundRecord& record) {
    if (!validAudio(record.audioName, record.audio)) throw std::invalid_argument("invalid Foundry sound reference");
    const control::Json document = {{"audio", {{"file", record.audioName}, {"bytes", record.audio.bytes},
                                               {"blake3", record.audio.blake3}}},
                                    {"recipe", recipeJson(record.recipe)}};
    auto encoded = document.dump(2) + '\n';
    if (encoded.size() > kMaxSoundRecordBytes) throw std::length_error("Foundry recipe exceeds its file limit");
    return encoded;
}

SoundRecord decodeSoundRecord(std::string_view encoded) {
    if (encoded.size() > kMaxSoundRecordBytes || control::nestingDepth(encoded, 16) > 16)
        throw std::invalid_argument("Foundry recipe exceeds its read limit");
    const auto document = control::Json::parse(encoded);
    const auto& audio = document.at("audio");
    if (!audio.at("bytes").is_number_unsigned()) throw std::invalid_argument("invalid Foundry sound size");
    SoundRecord record{audio.at("file").get<std::string>(),
                       {audio.at("bytes").get<std::uintmax_t>(), audio.at("blake3").get<std::string>()},
                       parseRecipe(document.at("recipe"))};
    if (!validAudio(record.audioName, record.audio)) throw std::invalid_argument("invalid Foundry sound reference");
    return record;
}

void writeSoundRecord(const std::filesystem::path& destination, std::string_view encoded, std::stop_token stop) {
    if (audio::onAudioThread || encoded.empty() || encoded.size() > kMaxSoundRecordBytes || !destination.has_parent_path())
        throw std::invalid_argument("cannot write the Foundry sound record");
    if (stop.stop_requested()) throw RenderCancelled();
    auto stage = destination;
    stage += ".stage";
    if (!std::filesystem::create_directory(stage)) throw std::runtime_error("the Foundry recipe stage already exists");
    const auto temporary = stage / "record.json";
    struct Cleanup {
        const std::filesystem::path& file;
        const std::filesystem::path& directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove(file, ignored);
            std::filesystem::remove(directory, ignored);
        }
    } cleanup{temporary, stage};
    {
        std::ofstream out(temporary, std::ios::binary);
        out.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
        out.close();
        if (!out) throw std::runtime_error("cannot write the Foundry recipe");
    }
    if (stop.stop_requested()) throw RenderCancelled();
    const auto published = media::publishFile(temporary, destination, {}, media::PublishPolicy::AtomicOnly);
    if (published.status != media::PublishStatus::published)
        throw std::runtime_error("cannot publish the Foundry recipe: " + published.error);
}

} // namespace adi::foundry
