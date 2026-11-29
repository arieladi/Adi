// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/browser.hpp"

#include "adi/appdata.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/foundry/kit.hpp"
#include "adi/media/publish_file.hpp"

#include <algorithm>
#include <fstream>
#include <utility>

namespace adi::foundry {
namespace {

namespace fs = std::filesystem;
constexpr auto volume = "foundry:sessions";
constexpr std::string_view prefix = "foundry-";
constexpr std::string_view suffix = ".recipe.json";

bool sessionName(std::string_view name) {
    return name.starts_with(prefix) && name.size() == prefix.size() + 64 &&
           std::ranges::all_of(name.substr(prefix.size()), [](char c) {
               return (c >= 'a' && c <= 'f') || (c >= '0' && c <= '9');
           });
}

std::optional<std::string> readRecord(const fs::path& path) {
    std::error_code error;
    const auto revision = media::readFileRevision(path, error);
    if (!revision || revision->size == 0 || revision->size > kMaxSoundRecordBytes) return std::nullopt;
    std::string text(static_cast<std::size_t>(revision->size), '\0');
    std::ifstream input(path, std::ios::binary);
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (!input || input.peek() != std::char_traits<char>::eof() ||
        media::readFileRevision(path, error) != revision) return std::nullopt;
    return text;
}

} // namespace

BrowserSource::BrowserSource(ui::LibraryListing listing, Recipes recipes)
    : files_(std::move(listing)), recipes_(std::move(recipes)) {}

const SoundRecord* BrowserSource::recipeFor(const fs::path& audio) const {
    const auto found = recipes_.find(audio);
    return found == recipes_.end() ? nullptr : &found->second;
}

void BrowserSource::appendTo(ui::LibraryListing& listing) const {
    const auto& foundry = files_.listing();
    if (foundry.places.empty() && foundry.error.empty()) return;
    listing.places.insert(listing.places.end(), foundry.places.begin(), foundry.places.end());
    listing.files.insert(listing.files.end(), foundry.files.begin(), foundry.files.end());
    if (listing.error.empty()) listing.error = foundry.error;
    ui::sortLibraryFiles(listing.files);
}

fs::path defaultSessionRoot() {
    const auto data = appdata::pathsFor(appdata::App::Daw).data;
    return data.empty() ? fs::path{} : data / "Foundry";
}

BrowserSource scanBrowserSource(const fs::path& sessionRoot, std::stop_token stop) {
    ui::LibraryListing listing;
    BrowserSource::Recipes recipes;
    if (audio::onAudioThread || stop.stop_requested() || sessionRoot.empty())
        return {std::move(listing), std::move(recipes)};

    std::error_code rootError;
    if (!fs::is_directory(fs::symlink_status(sessionRoot, rootError)))
        return {std::move(listing), std::move(recipes)};
    const auto root = fs::canonical(sessionRoot, rootError);
    if (rootError) return {std::move(listing), std::move(recipes)};
    ui::LibraryPlace place{"Foundry", root, volume};
    place.removable = false;
    const fs::directory_iterator end;
    for (fs::directory_iterator session(root, rootError); !rootError && session != end && !stop.stop_requested();
         session.increment(rootError)) {
        const auto path = session->path();
        if (!sessionName(media::pathUtf8(path.filename()))) continue;
        std::error_code sessionError;
        if (!fs::is_directory(session->symlink_status(sessionError)) || sessionError ||
            fs::canonical(path, sessionError) != path || sessionError) continue;

        std::size_t sounds = 0;
        for (fs::directory_iterator child(path, sessionError);
             !sessionError && child != end && !stop.stop_requested() && sounds < kKitSounds;
             child.increment(sessionError)) {
            const auto name = media::pathUtf8(child->path().filename());
            if (!name.ends_with(suffix)) continue;
            try {
                const auto text = readRecord(child->path());
                if (!text) continue;
                auto record = decodeSoundRecord(*text);
                if (name != record.audioName + std::string(suffix)) continue;
                const auto audioPath = path / record.audioName;
                std::error_code error;
                const auto revision = media::readFileRevision(audioPath, error);
                const auto sampleCount = static_cast<std::size_t>(record.recipe.render.frames) * record.recipe.render.channels;
                if (!revision || revision->size != record.audio.bytes || revision->size > waveStorageBytes(sampleCount))
                    continue;
                const auto digest = media::blake3FileWithRevision(audioPath, stop);
                if (digest.revision != revision || !digest.hash || digest.hash.hex != record.audio.blake3) continue;
                const audio::WavReader wave(audioPath);
                const auto& spec = record.recipe.render;
                if (wave.frames() != spec.frames || wave.sampleRate() != spec.sampleRate || wave.channels() != spec.channels ||
                    wave.format() != audio::WavFormat::Float32 || media::readFileRevision(audioPath, error) != revision)
                    continue;
                auto displayName = record.audioName;
                recipes.emplace(audioPath, std::move(record));
                listing.files.push_back({std::move(displayName), audioPath, volume, ui::LibraryFile::Kind::Audio});
                ++sounds;
            } catch (const std::exception&) {
                // A partial or edited recipe is not a verified playable row.
            }
        }
        if (sounds == 0) continue;
        place.directories.push_back(path.filename());
        const auto kit = path / kKitFilename;
        if (sounds == kKitSounds && media::readFileRevision(kit, sessionError))
            listing.files.push_back({kKitFilename, kit, volume, ui::LibraryFile::Kind::Project});
    }
    if (stop.stop_requested()) return {ui::LibraryListing{}, BrowserSource::Recipes{}};
    if (rootError) listing.error = "The Foundry session folder could not be read.";
    std::ranges::sort(place.directories);
    std::ranges::sort(listing.files, {}, &ui::LibraryFile::path);
    ui::sortLibraryFiles(listing.files);
    listing.places.push_back(std::move(place));
    return {std::move(listing), std::move(recipes)};
}

} // namespace adi::foundry
