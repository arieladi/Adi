// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/kit.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/ops.hpp"
#include "adi/sample_slots.hpp"
#include "adi/sampler_declarations.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <array>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace adi::foundry {
namespace fs = std::filesystem;
namespace {

class KitStage {
public:
    explicit KitStage(const fs::path& root) {
        for (int attempt = 0; attempt < 128; ++attempt) {
            const auto directory = root / (".foundry-kit-stage-" + std::to_string(attempt));
            if (fs::create_directory(directory)) {
                path = directory;
                return;
            }
        }
        throw std::runtime_error("cannot reserve a kit staging directory");
    }
    KitStage(const KitStage&) = delete;
    KitStage& operator=(const KitStage&) = delete;
    ~KitStage() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    fs::path path;
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("kit cancelled");
}

fs::path sessionFile(const fs::path& root, const fs::path& relative) {
    if (relative.empty() || relative.has_root_path()) throw std::runtime_error("kit input is outside its session");
    auto path = root;
    for (const auto& component : relative) {
        if (component.empty() || component == "." || component == "..")
            throw std::runtime_error("kit input is outside its session");
        path /= component;
        if (fs::is_symlink(fs::symlink_status(path))) throw std::runtime_error("kit inputs must be session files");
    }
    std::error_code error;
    if (!media::readFileRevision(path, error)) throw std::runtime_error("a kit input must be a regular session file");
    const auto expected = fs::canonical(root) / relative;
    if (fs::canonical(path) != expected) throw std::runtime_error("a kit input resolved outside its session path");
    return path;
}

OpRequest edit(std::string type, Payload payload) {
    OpRequest result;
    result.opType = std::move(type);
    result.payload = std::move(payload);
    result.label = "Build Foundry Kit";
    result.actor = Actor::Import;
    return result;
}

void commit(Store& store, std::span<const OpRequest> requests) {
    const auto result = OpJournal(store).commit(requests);
    if (!result.ok) throw std::runtime_error(result.error);
}

void appendSlotKeys(PreparedSampleAssignment& assignment, Payload keys) {
    const Payload state{{"version", 1}, {"uid", device::samplerUid}, {"params", Payload::object()},
                        {"slotKeys", std::move(keys)}};
    auto bytes = Payload::to_cbor(state);
    const auto hash = media::blake3Bytes(std::as_bytes(std::span(bytes)));
    if (!hash) throw std::runtime_error("could not hash the kit instrument state");
    assignment.requests.push_back(edit("device.loadState", {{"dev", assignment.deviceId}, {"role", "state"},
                                                            {"hash", hash.hex}}));
    assignment.blobs.push_back({hash.hex, std::move(bytes)});
}

} // namespace

fs::path writeKit(const fs::path& sessionDirectory, std::span<const KitSound> sounds, std::uint32_t rate,
                  std::stop_token stop) {
    checkStop(stop);
    if (audio::onAudioThread || sounds.size() != kKitSounds || rate < 8000 || rate > 768000 ||
        !sessionDirectory.is_absolute() || !fs::is_directory(fs::symlink_status(sessionDirectory)))
        throw std::runtime_error("a kit needs twelve sounds in a session directory with a supported sample rate");
    const auto* samplerInfo = findBuiltin(device::samplerUid);
    if (!samplerInfo || !samplerInfo->available) throw std::runtime_error("the built-in Sampler is unavailable");

    const auto destination = sessionDirectory / kKitFilename;
    if (fs::exists(fs::symlink_status(destination))) throw std::runtime_error("the session already has a kit");
    std::set<std::string> audioHashes;
    std::set<fs::path> recipePaths;
    Payload soundsTrace = Payload::array(), keys = Payload::array();
    for (std::size_t i = 0; i < sounds.size(); ++i) {
        checkStop(stop);
        const auto& sound = sounds[i];
        const auto audioPath = sessionFile(sessionDirectory, sound.audio);
        const auto recipePath = sessionFile(sessionDirectory, sound.recipe);
        if (sound.name.empty() || audioPath.extension() != ".wav" || recipePath.extension() != ".json" ||
            sound.audioBlake3.size() != 64 ||
            !audioHashes.insert(sound.audioBlake3).second || !recipePaths.insert(recipePath).second)
            throw std::runtime_error("the kit needs twelve distinct sounds and their recipes");
        const auto recipeHash = media::blake3File(recipePath, stop);
        checkStop(stop);
        if (!recipeHash) throw std::runtime_error("a kit recipe could not be hashed");
        const auto key = kFirstKitKey + static_cast<int>(i);
        keys.push_back(key);
        soundsTrace.push_back({{"name", sound.name}, {"slot", i + 1}, {"key", key},
                               {"audio", media::pathUtf8(sound.audio)}, {"audioBlake3", sound.audioBlake3},
                               {"recipe", media::pathUtf8(sound.recipe)}, {"recipeBlake3", recipeHash.hex}});
    }

    const KitStage stage(sessionDirectory);
    StoreError error = StoreError::Ok;
    auto store = Store::create(stage.path / "kit.adi", error);
    if (!store) throw std::runtime_error("could not create the staged kit project");
    {
        SQLite::Statement name(store->db(), "UPDATE project SET name='Foundry Kit',sample_rate=? WHERE id=1");
        name.bind(1, static_cast<std::int64_t>(rate));
        name.exec();
        store->db().exec("INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                         "INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) VALUES(1,0,4,4);");
    }
    constexpr std::int64_t trackId = 2, clipId = 1;
    const std::array tracks{edit("track.create", {{"id", 1}, {"kind", "master"}, {"name", "Main"}, {"index", 1}}),
                            edit("track.create", {{"id", trackId}, {"kind", "midi"}, {"name", "Foundry Kit"}})};
    commit(*store, tracks);
    const auto instrument = prepareBuiltinInsert(*store, device::samplerUid, trackId);
    const auto inserted = commitBuiltinInsert(*store, instrument, Actor::Import);
    if (!inserted.ok) throw std::runtime_error(inserted.error);

    for (std::size_t i = 0; i < sounds.size(); ++i) {
        checkStop(stop);
        const auto& sound = sounds[i];
        auto assignment = prepareSampleAssignment(*store, instrument.deviceId, static_cast<std::int32_t>(i + 1),
            sessionDirectory / sound.audio, rate, 0, nullptr, sound.audioBlake3);
        if (!assignment.ok) throw std::runtime_error(assignment.error);
        // The draft is one level below the owned session. Its relative path
        // works there and Save a Copy rebases it to the final kit's folder.
        // The import's absolute fallback is unnecessary for session-owned media.
        for (auto& request : assignment.requests) {
            if (request.opType == "media.import") request.payload.at("row")["abs_path_hint"] = nullptr;
        }
        if (i + 1 == sounds.size()) appendSlotKeys(assignment, std::move(keys));
        const auto assigned = commitSampleAssignment(*store, assignment, Actor::Import);
        if (!assigned.ok) throw std::runtime_error(assigned.error);
    }

    constexpr auto spacing = 2 * textproj::kPPQ;
    std::vector<OpRequest> audition{edit("clip.create", {{"id", clipId}, {"track", trackId}, {"kind", "midi"},
        {"name", "Audition the kit"}, {"pos", 0}, {"length", spacing * static_cast<std::int64_t>(kKitSounds)}})};
    for (std::size_t i = 0; i < sounds.size(); ++i) {
        audition.push_back(edit("note.insert", {{"clip", clipId}, {"note", i + 1}, {"dur", spacing},
            {"start", spacing * static_cast<std::int64_t>(i)}, {"key", kFirstKitKey + static_cast<int>(i)}, {"vel", 127}}));
    }
    commit(*store, audition);
    {
        const Payload trace{{"version", 1}, {"track", trackId}, {"device", instrument.deviceId},
                            {"sounds", std::move(soundsTrace)}};
        SQLite::Statement meta(store->db(), "INSERT INTO adi_meta(key,value) VALUES(?,?),('template','1')");
        meta.bind(1, kKitMetadata);
        meta.bind(2, trace.dump());
        meta.exec();
    }
    checkStop(stop);
    const auto saved = store->saveCopy(destination, StoreFileCollision::Fail, StoreCopyPolicy::share, stop);
    if (!saved.ok) throw std::runtime_error(saved.error);
    return destination;
}

} // namespace adi::foundry
