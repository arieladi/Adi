// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/engine/recording_recovery_plan.hpp"
#include "adi/engine/recording_recovery_wave.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/appdata.hpp"
#include "adi/media/media_ops.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <limits>
#include <random>
#include <set>
#include <stdexcept>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "adi/media/windows_file.hpp"
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace adi::engine::recording_recovery {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr std::size_t maxJsonBytes = 256U * 1024U;
constexpr std::size_t maxMidiJournalBytes = 16U * 1024U * 1024U;
constexpr std::size_t maxTargets = 256;
constexpr std::string_view stagePrefix = ".adi-take-stage-";
constexpr std::string_view sessionPrefix = "session-";
constexpr std::string_view registrationPrefix = "recording-";

[[noreturn]] void refuse(std::string message) {
    throw std::runtime_error("recording recovery plan: " + message);
}
void ownerOnly() {
    if (audio::onAudioThread)
        refuse("metadata I/O is not allowed on the audio callback");
    audio::fileIoPoint();
}
bool hexId(std::string_view value) {
    return value.size() == 32 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
std::string newId() {
    std::random_device random;
    constexpr char hex[] = "0123456789abcdef";
    std::string value;
    value.reserve(32);
    for (unsigned word = 0; word < 4; ++word) {
        const auto bits = static_cast<std::uint32_t>(random());
        for (unsigned nibble = 0; nibble < 8; ++nibble)
            value.push_back(hex[(bits >> (4U * nibble)) & 15U]);
    }
    return value;
}
void ordinary(const fs::path& path, bool directory) {
    const auto status = fs::symlink_status(path);
    if (directory ? !fs::is_directory(status) : !fs::is_regular_file(status))
        refuse("expected an ordinary " + std::string(directory ? "directory" : "file"));
#if defined(_WIN32)
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) refuse("inaccessible recovery path");
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        const auto handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) refuse("inaccessible recovery path");
        const bool allowed = media::detail::permitsWindowsFilter(handle);
        (void)CloseHandle(handle);
        if (!allowed) refuse("reparse links are not recovery inputs");
    }
#endif
}
fs::path checkedDirectory(const fs::path& directory) {
    ownerOnly();
    if (!directory.is_absolute() || directory != directory.lexically_normal())
        refuse("take directory must be absolute and normalized");
    fs::path walked;
    for (const auto& component : directory) {
        walked /= component;
        if (!walked.has_root_directory())
            continue;
        ordinary(walked, true);
    }
    const auto resolved = fs::canonical(directory);
    if (resolved != directory || resolved == resolved.root_path())
        refuse("take directory must already have its canonical spelling");
    return resolved;
}
bool absent(const fs::path& path) {
    std::error_code error;
    const auto status = fs::symlink_status(path, error);
    if (error == std::errc::no_such_file_or_directory)
        return true;
    if (error)
        throw fs::filesystem_error("inspect recording metadata", path, error);
    return status.type() == fs::file_type::not_found;
}
std::string takeName(std::size_t index) {
    return "take-" + std::to_string(index) + ".wav";
}
bool stageName(std::string_view name) {
    return name.starts_with(stagePrefix) && name.ends_with(".tmp") &&
        hexId(name.substr(stagePrefix.size(), name.size() - stagePrefix.size() - 4));
}
void shape(const fs::path& directory, std::size_t targets, bool prepared) {
    std::set<fs::path> expected;
    for (std::size_t i = 0; i < targets; ++i)
        expected.insert(fs::path(takeName(i)));
    if (prepared) {
        expected.insert(fs::path("owner.lock"));
        expected.insert(fs::path("take.json"));
    }
    std::size_t count = 0;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (++count > targets + 12)
            refuse("too many files in the take directory");
        const auto name = entry.path().filename();
        // keepWrittenPrefix stages repaired WAVs under prefix/ without
        // touching take-i.wav; ignore that child dir while refusing links/others.
        if (prepared && name == fs::path("prefix") && fs::is_directory(fs::symlink_status(entry.path()))) {
            ordinary(entry.path(), true);
            continue;
        }
        ordinary(entry.path(), false);
        if (expected.erase(name) != 0)
            continue;
        if (prepared && (name == fs::path("start.json") || name == fs::path("gaps.json") || name == fs::path("midi.jsonl")))
            continue;
        // A killed atomic metadata publication can leave a private stage. It
        // is never read as a plan or deleted by inspection. Refuse all others.
        if (prepared && stageName(media::pathUtf8(name)))
            continue;
        refuse("unexpected file in the take directory");
    }
    if (!expected.empty())
        refuse("a required owned take file is missing");
}

// Native no-follow final opens keep a link swapped between inspection and open
// from redirecting metadata I/O. Ancestor checks are conservative observations,
// not an atomic filesystem namespace snapshot against noncooperating writers.
class NativeFile final {
public:
#if defined(_WIN32)
    HANDLE value = INVALID_HANDLE_VALUE;
    ~NativeFile() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
#else
    int value = -1;
    ~NativeFile() { if (value >= 0) (void)::close(value); }
#endif
    NativeFile() = default;
    NativeFile(const NativeFile&) = delete;
    NativeFile& operator=(const NativeFile&) = delete;
};
std::string readText(const fs::path& path) {
    ordinary(path, false);
    NativeFile file;
#if defined(_WIN32)
    file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.value == INVALID_HANDLE_VALUE)
        refuse("cannot open metadata for reading");
    if (!media::detail::openWindowsContents(file.value, path, FILE_SHARE_READ))
        refuse("metadata is not an ordinary file");
#else
    file.value = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (file.value < 0)
        refuse("cannot open metadata for reading");
    struct stat info{};
    if (::fstat(file.value, &info) != 0 || !S_ISREG(info.st_mode))
        refuse("metadata is not an ordinary file");
#endif
    std::string result;
    std::array<char, 8192> buffer{};
    for (;;) {
#if defined(_WIN32)
        DWORD received = 0;
        if (!ReadFile(file.value, buffer.data(), static_cast<DWORD>(buffer.size()), &received, nullptr))
            refuse("metadata read failed");
        const auto count = static_cast<std::size_t>(received);
#else
        ssize_t received;
        do { received = ::read(file.value, buffer.data(), buffer.size()); }
        while (received < 0 && errno == EINTR);
        if (received < 0)
            refuse("metadata read failed");
        const auto count = static_cast<std::size_t>(received);
#endif
        if (count == 0)
            break;
        if (count > maxJsonBytes - result.size())
            refuse("metadata exceeds its byte limit");
        result.append(buffer.data(), count);
    }
    return result;
}
Json parse(const std::string& text) {
    if (text.empty() || text.size() > maxJsonBytes || text.find('\0') != std::string::npos)
        refuse("invalid metadata bytes");
    std::vector<std::set<std::string>> keys;
    bool valid = true;
    const auto callback = [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > 8) {
            valid = false;
            return false;
        }
        if (event == Json::parse_event_t::object_start)
            keys.emplace_back();
        else if (event == Json::parse_event_t::object_end) {
            if (keys.empty())
                valid = false;
            else
                keys.pop_back();
        } else if (event == Json::parse_event_t::key) {
            if (keys.empty() || !keys.back().insert(value.get<std::string>()).second)
                valid = false;
        }
        return true;
    };
    const auto value = Json::parse(text, callback);
    if (!valid || !keys.empty() || !value.is_object())
        refuse("duplicate fields or excessive metadata nesting");
    return value;
}
void fields(const Json& object, std::initializer_list<std::string_view> names) {
    if (!object.is_object() || object.size() != names.size())
        refuse("unknown or missing metadata field");
    for (const auto name : names) {
        if (!object.contains(std::string(name)))
            refuse("unknown or missing metadata field");
    }
}
std::uint64_t unsignedInteger(const Json& value) {
    if (value.is_number_unsigned())
        return value.get<std::uint64_t>();
    if (value.is_number_integer()) {
        const auto number = value.get<std::int64_t>();
        if (number >= 0)
            return static_cast<std::uint64_t>(number);
    }
    refuse("expected a nonnegative integer");
}
std::int64_t sampleInteger(const Json& value) {
    const auto number = unsignedInteger(value);
    if (number > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        refuse("sample or track number exceeds int64");
    return static_cast<std::int64_t>(number);
}
std::int64_t offsetInteger(const Json& value) {
    if (value.is_number_unsigned()) return sampleInteger(value);
    if (value.is_number_integer()) return value.get<std::int64_t>();
    refuse("expected a signed recording offset");
}
std::string textField(const Json& value, std::size_t limit = 128) {
    if (!value.is_string())
        refuse("expected a text field");
    const auto text = value.get<std::string>();
    if (text.empty() || text.size() > limit || std::any_of(text.begin(), text.end(), [](char c) {
        return static_cast<unsigned char>(c) < 32U;
    }))
        refuse("invalid bounded identity text");
    return text;
}
std::string formatName(audio::WavFormat format) {
    switch (format) {
    case audio::WavFormat::Pcm16: return "pcm16";
    case audio::WavFormat::Pcm24: return "pcm24";
    case audio::WavFormat::Float32: return "float32";
    }
    refuse("unsupported recording encoding");
}
std::string schemeName(media::FileIdentityScheme scheme) {
    switch (scheme) {
    case media::FileIdentityScheme::Posix: return "posix";
    case media::FileIdentityScheme::Windows128: return "windows128";
    case media::FileIdentityScheme::WindowsLegacy64: return "windows64";
    }
    refuse("unsupported file identity namespace");
}
Json encodeFileIdentity(const media::FileIdentity& id) {
    return {{"scheme", schemeName(id.scheme)}, {"volume", id.volume}, {"file", id.file}, {"fileHigh", id.fileHigh}};
}
media::FileIdentity decodeFileIdentity(const Json& id) {
    fields(id, {"scheme", "volume", "file", "fileHigh"});
    media::FileIdentity identity;
    identity.volume = unsignedInteger(id.at("volume"));
    identity.file = unsignedInteger(id.at("file"));
    identity.fileHigh = unsignedInteger(id.at("fileHigh"));
    const auto scheme = textField(id.at("scheme"));
    if (scheme == "posix")
        identity.scheme = media::FileIdentityScheme::Posix;
    else if (scheme == "windows128")
        identity.scheme = media::FileIdentityScheme::Windows128;
    else if (scheme == "windows64")
        identity.scheme = media::FileIdentityScheme::WindowsLegacy64;
    else
        refuse("unsupported file identity namespace");
    if (identity.scheme != media::FileIdentityScheme::Windows128 && identity.fileHigh != 0)
        refuse("invalid high half of a recording file identity");
    return identity;
}
void validate(const TakePlan& plan) {
    if (!hexId(plan.recordingId))
        refuse("invalid recording ID");
    (void)textField(Json(plan.projectUuid));
    (void)textField(Json(plan.sourceProject), 65536);
    (void)formatName(plan.format);
    const bool hasMidi = plan.midi && !plan.midi->tracks.empty();
    if (plan.sampleRate < 8000 || plan.sampleRate > 768000 || (plan.targets.empty() && !hasMidi) ||
        plan.targets.size() > maxTargets || plan.identities.size() != plan.targets.size())
        refuse("invalid recording rate or targets");
    if (plan.midi) {
        if (plan.midi->tracks.empty() || plan.midi->tracks.size() > maxTargets)
            refuse("invalid MIDI recovery target list");
        if (plan.midi->loop && (plan.midi->loopBeginTick < 0 || plan.midi->loopEndTick <= plan.midi->loopBeginTick))
            refuse("invalid MIDI recovery loop");
        std::set<std::int64_t> midiTracks;
        for (const auto& mt : plan.midi->tracks) {
            if (mt.trackId <= 0 || !midiTracks.insert(mt.trackId).second || mt.quantizeGrid < 0 || mt.quantizeAlternate < 0)
                refuse("invalid or duplicate MIDI recovery track");
        }
    }
    std::set<std::int64_t> tracks;
    std::set<media::FileIdentity> identities;
    for (std::size_t i = 0; i < plan.targets.size(); ++i) {
        const auto& target = plan.targets[i];
        if (target.trackId <= 0 || !tracks.insert(target.trackId).second ||
            target.channels.empty() || target.channels.size() > 64)
            refuse("invalid or duplicate recording target");
        std::set<std::uint32_t> channels;
        for (const auto channel : target.channels) {
            if (channel >= 64 || !channels.insert(channel).second)
                refuse("invalid or duplicate input channel");
        }
        const auto& identity = plan.identities[i];
        (void)schemeName(identity.scheme);
        if ((identity.scheme != media::FileIdentityScheme::Windows128 && identity.fileHigh != 0) ||
            !identities.insert(identity).second)
            refuse("invalid or aliased take file identities");
    }
    if (plan.loop && (plan.loop->beginSample < 0 || plan.loop->endSample <= plan.loop->beginSample ||
        plan.loop->maxPasses == 0 || plan.loop->maxPasses > 65536))
        refuse("invalid frozen loop");
}
Json encode(const TakePlan& plan) {
    validate(plan);
    Json value{{"schema", 2}, {"phase", "prepared"}, {"recordingId", plan.recordingId},
        {"projectUuid", plan.projectUuid}, {"sourceProject", plan.sourceProject}, {"sampleRate", plan.sampleRate},
        {"format", formatName(plan.format)}, {"targets", Json::array()}, {"loop", nullptr},
        {"placementOffsetSamples", plan.placementOffsetSamples}};
    // A take beside a slow device keeps the song's delay, so a recovered take lands as it would
    // have (SC-694). Without one the plan stays at schema 2.
    if (plan.midi) {
        value["schema"] = 4;
        value["songDelaySamples"] = plan.songDelaySamples;
        auto mtracks = Json::array();
        for (const auto& mt : plan.midi->tracks)
            mtracks.push_back({{"trackId", mt.trackId}, {"grid", mt.quantizeGrid}, {"alternate", mt.quantizeAlternate}});
        value["midi"] = {{"loop", plan.midi->loop}, {"overdub", plan.midi->overdub},
                         {"loopBeginTick", plan.midi->loopBeginTick}, {"loopEndTick", plan.midi->loopEndTick},
                         {"tracks", std::move(mtracks)}};
    } else if (plan.songDelaySamples != 0) {
        value["schema"] = 3;
        value["songDelaySamples"] = plan.songDelaySamples;
    }
    for (std::size_t i = 0; i < plan.targets.size(); ++i) {
        const auto& target = plan.targets[i];
        const auto& id = plan.identities[i];
        value["targets"].push_back({{"trackId", target.trackId}, {"channels", target.channels},
            {"file", takeName(i)}, {"identity", encodeFileIdentity(id)},
            {"placementOffsetSamples", target.placementOffsetSamples ? Json(*target.placementOffsetSamples) : Json(nullptr)}});
    }
    if (plan.loop)
        value["loop"] = {{"beginSample", plan.loop->beginSample}, {"endSample", plan.loop->endSample},
                         {"maxPasses", plan.loop->maxPasses}};
    return value;
}
TakePlan decode(const Json& value) {
    const auto schema = unsignedInteger(value.at("schema"));
    const bool hasMidiSchema = schema == 4;
    const bool delayed = schema == 3 || hasMidiSchema;
    const bool placed = schema == 2 || delayed;
    if (schema == 1)
        fields(value, {"schema", "phase", "recordingId", "projectUuid", "sourceProject", "sampleRate", "format", "targets", "loop"});
    else if (hasMidiSchema)
        fields(value, {"schema", "phase", "recordingId", "projectUuid", "sourceProject", "sampleRate", "format", "targets", "loop",
                       "placementOffsetSamples", "songDelaySamples", "midi"});
    else if (delayed)
        fields(value, {"schema", "phase", "recordingId", "projectUuid", "sourceProject", "sampleRate", "format", "targets", "loop",
                       "placementOffsetSamples", "songDelaySamples"});
    else if (placed)
        fields(value, {"schema", "phase", "recordingId", "projectUuid", "sourceProject", "sampleRate", "format", "targets", "loop", "placementOffsetSamples"});
    if ((schema != 1 && !placed) || value.at("phase") != "prepared")
        refuse("unsupported plan version or phase");
    TakePlan plan;
    if (placed) plan.placementOffsetSamples = offsetInteger(value.at("placementOffsetSamples"));
    if (delayed) plan.songDelaySamples = offsetInteger(value.at("songDelaySamples"));
    plan.recordingId = textField(value.at("recordingId"));
    plan.projectUuid = textField(value.at("projectUuid"));
    plan.sourceProject = textField(value.at("sourceProject"), 65536);
    const auto rate = unsignedInteger(value.at("sampleRate"));
    if (rate > 768000)
        refuse("invalid recording rate");
    plan.sampleRate = static_cast<std::uint32_t>(rate);
    const auto format = textField(value.at("format"));
    if (format == "pcm16")
        plan.format = audio::WavFormat::Pcm16;
    else if (format == "pcm24")
        plan.format = audio::WavFormat::Pcm24;
    else if (format == "float32")
        plan.format = audio::WavFormat::Float32;
    else
        refuse("unsupported recording encoding");
    if (hasMidiSchema) {
        const auto& m = value.at("midi");
        fields(m, {"loop", "overdub", "loopBeginTick", "loopEndTick", "tracks"});
        if (!m.at("loop").is_boolean() || !m.at("overdub").is_boolean())
            refuse("invalid MIDI recovery flags");
        MidiRecoveryPlan mp;
        mp.loop = m.at("loop").get<bool>();
        mp.overdub = m.at("overdub").get<bool>();
        mp.loopBeginTick = sampleInteger(m.at("loopBeginTick"));
        mp.loopEndTick = sampleInteger(m.at("loopEndTick"));
        const auto& mtracks = m.at("tracks");
        if (!mtracks.is_array() || mtracks.empty() || mtracks.size() > maxTargets)
            refuse("invalid MIDI recovery tracks");
        for (const auto& mt : mtracks) {
            fields(mt, {"trackId", "grid", "alternate"});
            mp.tracks.push_back({sampleInteger(mt.at("trackId")), sampleInteger(mt.at("grid")),
                                 sampleInteger(mt.at("alternate"))});
        }
        plan.midi = std::move(mp);
    }
    const auto& targets = value.at("targets");
    if (!targets.is_array() || (targets.empty() && !plan.midi) || targets.size() > maxTargets)
        refuse("invalid target list");
    for (const auto& item : targets) {
        if (placed) fields(item, {"trackId", "channels", "file", "identity", "placementOffsetSamples"});
        else fields(item, {"trackId", "channels", "file", "identity"});
        if (item.at("file") != takeName(plan.targets.size()))
            refuse("take filename must match its fixed target index");
        RecordingTarget target;
        target.trackId = sampleInteger(item.at("trackId"));
        if (placed && !item.at("placementOffsetSamples").is_null())
            target.placementOffsetSamples = offsetInteger(item.at("placementOffsetSamples"));
        const auto& channels = item.at("channels");
        if (!channels.is_array() || channels.empty() || channels.size() > 64)
            refuse("invalid channel mapping");
        for (const auto& channel : channels) {
            const auto number = unsignedInteger(channel);
            if (number >= 64)
                refuse("invalid input channel");
            target.channels.push_back(static_cast<std::uint32_t>(number));
        }
        plan.targets.push_back(std::move(target));
        plan.identities.push_back(decodeFileIdentity(item.at("identity")));
    }
    const auto& loop = value.at("loop");
    if (!loop.is_null()) {
        fields(loop, {"beginSample", "endSample", "maxPasses"});
        const auto passes = unsignedInteger(loop.at("maxPasses"));
        if (passes > 65536)
            refuse("invalid loop capacity");
        plan.loop = AudioRecordingLoop{sampleInteger(loop.at("beginSample")),
            sampleInteger(loop.at("endSample")), static_cast<std::uint32_t>(passes)};
    }
    validate(plan);
    return plan;
}
media::FileIdentity takeIdentity(const fs::path& path) {
    ordinary(path, false);
    std::error_code error;
    const auto identity = media::readFileIdentity(path, error);
    if (!identity)
        refuse("cannot identify owned take: " + error.message());
    ordinary(path, false);
    return *identity;
}
void writeExclusive(const fs::path& path, const std::string& text) {
    NativeFile file;
#if defined(_WIN32)
    file.value = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.value == INVALID_HANDLE_VALUE)
        refuse("cannot create private metadata stage");
    DWORD written = 0;
    if (!WriteFile(file.value, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
        static_cast<std::size_t>(written) != text.size())
        refuse("metadata stage write failed");
    const auto handle = file.value;
    file.value = INVALID_HANDLE_VALUE;
    if (!CloseHandle(handle))
        refuse("metadata stage close failed");
#else
    file.value = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (file.value < 0)
        refuse("cannot create private metadata stage");
    std::size_t offset = 0;
    while (offset < text.size()) {
        const auto written = ::write(file.value, text.data() + offset, text.size() - offset);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            refuse("metadata stage write failed");
        offset += static_cast<std::size_t>(written);
    }
    const int descriptor = file.value;
    file.value = -1;
    if (::close(descriptor) != 0)
        refuse("metadata stage close failed");
#endif
}
std::string publish(const fs::path& directory, const char* name, const Json& value) {
    const auto text = value.dump();
    if (text.size() > maxJsonBytes)
        refuse("metadata exceeds its byte limit");
    const auto stage = directory / (std::string(stagePrefix) + newId() + ".tmp");
    writeExclusive(stage, text);
    // Leave private stages after failure as evidence; never unlink a path that
    // might have been substituted. The owning directory's discard owns cleanup.
    auto result = media::publishFile(stage, directory / name, {}, media::PublishPolicy::AtomicOnly);
    if (result.status != media::PublishStatus::published)
        refuse("atomic metadata publication failed: " + result.error);
    return std::move(result.warning);
}
TakeStart decodeStart(const Json& value, std::string_view recordingId) {
    const auto schema = unsignedInteger(value.at("schema"));
    if (schema == 1) fields(value, {"schema", "recordingId", "startSample"});
    else if (schema == 2) fields(value, {"schema", "recordingId", "startSample", "punchIn", "punchOut"});
    if (!hexId(recordingId) || (schema != 1 && schema != 2) ||
        textField(value.at("recordingId")) != recordingId)
        refuse("start metadata does not belong to this recording");
    TakeStart start{sampleInteger(value.at("startSample")), {}};
    if (schema == 2) {
        const auto boundary = [](const Json& point) -> std::optional<RecordingPunchWindow::Boundary> {
            if (point.is_null()) return {};
            fields(point, {"sample", "tick"});
            return RecordingPunchWindow::Boundary{sampleInteger(point.at("sample")), sampleInteger(point.at("tick"))};
        };
        start.punch = {boundary(value.at("punchIn")), boundary(value.at("punchOut"))};
        if (start.punch.in && start.punch.out && start.punch.in->sample >= start.punch.out->sample)
            refuse("punch boundaries are reversed");
    }
    return start;
}
fs::path sessionRoot() {
    const auto data=appdata::pathsFor(appdata::App::Daw).data;
    return data.empty()?fs::path{}:data/"recording-sessions";
}
struct LaunchSession {
    fs::path directory;
    std::shared_ptr<media::ProjectFileLease> lease;
};
LaunchSession& launchSession() {
    static LaunchSession session=[] {
        const auto root=sessionRoot();
        if(root.empty())refuse("no application data directory for launch recovery");
        fs::create_directories(root);
        const auto directory=fs::canonical(root)/(std::string(sessionPrefix)+newId());
        if(!fs::create_directory(directory))refuse("cannot reserve launch session directory");
        const auto path=directory/"owner.lock";
        std::error_code error;
        const auto marker=media::ProjectFileLease::createShared(path,error);
        if(!marker)refuse("cannot create launch owner marker: "+error.message());
        // The shared lease excludes the scanner's exclusive lease. The
        // app never replaces this file, even as recordings come and go.
#if defined(_WIN32)
        const auto pid=static_cast<std::uint64_t>(GetCurrentProcessId());
#else
        const auto pid=static_cast<std::uint64_t>(::getpid());
#endif
        // Older readers require a nonnegative start time.
        const auto seconds=std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const auto started=std::max<std::int64_t>(0,static_cast<std::int64_t>(seconds));
        (void)publish(directory,"session.json",{{"schema",1},{"pid",pid},{"started",started}});
        return LaunchSession{directory,marker};
    }();
    return session;
}
std::string registrationName(std::string_view id) {
    return std::string(registrationPrefix)+std::string(id)+".json";
}
}

std::string registerLaunchTake(const fs::path& directory,const TakePlan& plan,
                               std::optional<media::FileIdentity> untitledSource) {
    ownerOnly();
    if(!hexId(plan.recordingId))refuse("invalid launch recording ID");
    const auto capture=checkedDirectory(directory);
    const auto name=registrationName(plan.recordingId);
    // SC-743. Only an unnamed song needs the second launch registration version.
    // Neither the song nor the take plan carries this application state.
    Json record{{"schema",1},{"recordingId",plan.recordingId},{"directory",media::pathUtf8(capture)}};
    if(untitledSource) {
        record["schema"]=2;
        record["untitledSource"]=encodeFileIdentity(*untitledSource);
    }
    return publish(launchSession().directory,name.c_str(),record);
}
void forgetLaunchTake(std::string_view id) noexcept {
    if(audio::onAudioThread || !hexId(id))return;
    try {
        std::error_code error;
        fs::remove(launchSession().directory/registrationName(id),error);
    } catch(...) {
        // A stale registration cannot restore a missing take.
    }
}
bool hasLaunchRegistry() {
    const auto root = sessionRoot();
    if (root.empty())
        return false;
    std::error_code error;
    return fs::exists(root, error) || static_cast<bool>(error);
}
std::vector<LaunchTake> findLaunchTakes() {
    ownerOnly();
    std::vector<LaunchTake> result;
    auto root=sessionRoot();
    if(root.empty() || absent(root))return result;
    root=checkedDirectory(fs::canonical(root));
    std::set<std::string> seen;
    for(const auto& session:fs::directory_iterator(root)) {
        try {
            const auto name=media::pathUtf8(session.path().filename());
            if(!name.starts_with(sessionPrefix) || !hexId(std::string_view(name).substr(sessionPrefix.size())))
                continue;
            const auto directory=checkedDirectory(session.path());
            ordinary(directory/"owner.lock",false);
            std::error_code error;
            auto lease=media::ProjectFileLease::openExclusive(directory/"owner.lock",error);
            if(!lease)continue;
            const auto header=parse(readText(directory/"session.json"));
            fields(header,{"schema","pid","started"});
            if(unsignedInteger(header.at("schema"))!=1 || unsignedInteger(header.at("pid"))==0)
                continue;
            // Sessions written before a clock correction can predate the epoch.
            (void)offsetInteger(header.at("started"));
            for(const auto& registration:fs::directory_iterator(directory)) {
                try {
                    const auto leaf=media::pathUtf8(registration.path().filename());
                    if(!leaf.starts_with(registrationPrefix) || !leaf.ends_with(".json"))
                        continue;
                    const auto record=parse(readText(registration.path()));
                    const auto schema=unsignedInteger(record.at("schema"));
                    std::optional<media::FileIdentity> untitledSource;
                    if(schema==1) {
                        fields(record,{"schema","recordingId","directory"});
                    } else if(schema==2) {
                        fields(record,{"schema","recordingId","directory","untitledSource"});
                        untitledSource=decodeFileIdentity(record.at("untitledSource"));
                    } else continue;
                    const auto id=textField(record.at("recordingId"));
                    if(!hexId(id) || leaf!=registrationName(id) || seen.contains(id))
                        continue;
                    const auto target=media::pathFromUtf8(textField(record.at("directory"),65536));
                    auto take=openInactive(target);
                    if(take.plan.recordingId!=id)
                        continue;
                    bool hasAudio=!take.plan.targets.empty() && !absent(target/"start.json");
                    if(hasAudio) {
                        for(std::size_t i=0;i<take.plan.targets.size();++i) {
                            const auto channels=static_cast<std::uint16_t>(take.plan.targets[i].channels.size());
                            if(inspectWave(target/takeName(i),take.plan.identities[i],
                                           {take.plan.sampleRate,channels,take.plan.format}).frames==0) {
                                hasAudio=false;
                                break;
                            }
                        }
                    }
                    bool hasMidi=false;
                    if(take.plan.midi.has_value()) {
                        try {
                            hasMidi=hasRecoverableMidi(target,id);
                        } catch(const std::exception&) {
                            if(!hasAudio)throw;
                        }
                    }
                    if(!hasAudio && !hasMidi)continue;
                    auto& item=result.emplace_back(LaunchTake{target,take.plan.sourceProject,take.plan.projectUuid,id,{}});
                    item.hasAudio=hasAudio;
                    item.untitledSource=untitledSource;
                    for(const auto& track:take.plan.targets)item.tracks.push_back(track.trackId);
                    if(hasMidi) {
                        for(const auto& mt:take.plan.midi->tracks)
                            if(std::find(item.tracks.begin(),item.tracks.end(),mt.trackId)==item.tracks.end())
                                item.tracks.push_back(mt.trackId);
                    }
                    seen.insert(id);
                } catch(const std::exception&) {
                    // A replaced, malformed or incomplete take is neither
                    // repaired nor exposed as a launch candidate.
                }
            }
        } catch(const std::exception&) {
            // One incomplete marker does not hide other interrupted sessions.
        }
    }
    return result;
}

OwnedPlan begin(const AudioRecordingSpec& spec, const fs::path& directory, std::string_view projectUuid) {
    const auto owned = checkedDirectory(directory);
    TakePlan plan;
    plan.recordingId = newId();
    plan.projectUuid = std::string(projectUuid);
    plan.sourceProject = spec.sourceProject;
    plan.sampleRate = spec.sampleRate;
    plan.format = spec.format;
    plan.placementOffsetSamples = spec.placementOffsetSamples;
    plan.songDelaySamples = spec.songDelaySamples;
    plan.targets = spec.targets;
    plan.loop = spec.loop;
    plan.midi = spec.midi;
    if ((plan.targets.empty() && (!plan.midi || plan.midi->tracks.empty())) || plan.targets.size() > maxTargets)
        refuse("invalid target list");
    shape(owned, plan.targets.size(), false);
    for (std::size_t i = 0; i < plan.targets.size(); ++i)
        plan.identities.push_back(takeIdentity(owned / takeName(i)));
    const auto document = encode(plan);
    std::error_code error;
    auto marker = media::ProjectFileLease::createShared(owned / "owner.lock", error);
    if (!marker)
        refuse("cannot create take ownership marker: " + error.message());
    const auto markerIdentity = marker->identity();
    marker.reset();
    // No plan exists in this create-to-exclusive interval. Another inspector
    // cannot admit an incomplete folder; contention conservatively refuses.
    auto ownership = media::ProjectFileLease::openExclusive(owned / "owner.lock", error);
    if (!ownership)
        refuse("cannot own take marker: " + error.message());
    ordinary(owned / "owner.lock", false);
    if (ownership->identity() != markerIdentity || fs::file_size(owned / "owner.lock") != 0)
        refuse("ownership marker changed before plan publication");
    auto warning = publish(owned, "take.json", document);
    return {std::move(plan), std::move(ownership), std::move(warning)};
}
TakeStart readStart(const fs::path& directory, std::string_view recordingId) {
    const auto owned = checkedDirectory(directory);
    return decodeStart(parse(readText(owned / "start.json")), recordingId);
}
std::string writeStart(const fs::path& directory, std::string_view recordingId, std::int64_t startSample,
                       const RecordingPunchWindow& punch) {
    const auto owned = checkedDirectory(directory);
    if (!hexId(recordingId) || startSample < 0)
        refuse("invalid first accepted sample");
    const auto plan = decode(parse(readText(owned / "take.json")));
    if (plan.recordingId != recordingId)
        refuse("cannot place another recording's start");
    if (!absent(owned / "start.json")) {
        if (readStart(owned, recordingId) != TakeStart{startSample, punch})
            refuse("first accepted sample is already frozen");
        return {};
    }
    const auto boundary = [](const std::optional<RecordingPunchWindow::Boundary>& value) {
        return value ? Json{{"sample", value->sample}, {"tick", value->tick}} : Json(nullptr);
    };
    return publish(owned, "start.json", {{"schema", 2},
        {"recordingId", std::string(recordingId)}, {"startSample", startSample},
        {"punchIn", boundary(punch.in)}, {"punchOut", boundary(punch.out)}});
}
void writeGaps(const fs::path& directory, std::string_view recordingId, std::span<const RecordedGap> gaps) {
    const auto owned = checkedDirectory(directory);
    if (!hexId(recordingId) || gaps.size() > maxNotedGaps)
        refuse("invalid recording gaps");
    auto list = Json::array();
    for (const auto& gap : gaps) {
        if (gap.frames == 0 || gap.timelineStartSample < 0)
            refuse("invalid recording gap");
        list.push_back(Json::array({gap.sourceStartFrame, gap.frames, gap.timelineStartSample, gap.diskBacklog}));
    }
    const auto text = Json{{"schema", 2}, {"recordingId", std::string(recordingId)}, {"gaps", std::move(list)}}.dump();
    if (text.size() > maxJsonBytes)
        refuse("metadata exceeds its byte limit");
    // A replaced note is never authoritative (the silence is in the audio), so the
    // cache file's atomic replacement is enough. A failed stage is left as evidence.
    const auto stage = owned / (std::string(stagePrefix) + newId() + ".tmp");
    writeExclusive(stage, text);
    if (const auto error = media::replaceCacheFile(stage, owned / "gaps.json"))
        refuse("cannot replace the gaps note: " + error.message());
}
std::vector<RecordedGap> readGaps(const fs::path& directory, std::string_view recordingId) {
    const auto owned = checkedDirectory(directory);
    if (absent(owned / "gaps.json"))
        return {};
    const auto value = parse(readText(owned / "gaps.json"));
    fields(value, {"schema", "recordingId", "gaps"});
    const auto schema = unsignedInteger(value.at("schema"));
    if ((schema != 1 && schema != 2) || !hexId(recordingId) ||
        textField(value.at("recordingId")) != recordingId)
        refuse("gaps note does not belong to this recording");
    const auto& list = value.at("gaps");
    if (!list.is_array() || list.size() > maxNotedGaps)
        refuse("invalid gaps note");
    std::vector<RecordedGap> result;
    result.reserve(list.size());
    std::uint64_t end = 0;
    for (const auto& item : list) {
        if (!item.is_array() || item.size() != (schema == 1 ? 3U : 4U) ||
            (schema == 2 && !item.at(3).is_boolean()))
            refuse("invalid gap in the gaps note");
        const RecordedGap gap{unsignedInteger(item.at(0)), unsignedInteger(item.at(1)), sampleInteger(item.at(2)),
                              schema == 1 || item.at(3).get<bool>()};
        // In file order, apart, and representable.
        if (gap.frames == 0 || gap.sourceStartFrame < end ||
            gap.frames > std::numeric_limits<std::uint64_t>::max() - gap.sourceStartFrame)
            refuse("gaps in the gaps note overlap or are empty");
        end = gap.sourceStartFrame + gap.frames;
        result.push_back(gap);
    }
    return result;
}
OwnedPlan openInactive(const fs::path& directory) {
    const auto owned = checkedDirectory(directory);
    ordinary(owned / "owner.lock", false);
    if (fs::file_size(owned / "owner.lock") != 0)
        refuse("ownership marker has unexpected data");
    std::error_code error;
    auto ownership = media::ProjectFileLease::openExclusive(owned / "owner.lock", error);
    if (!ownership)
        refuse("take is active or inaccessible: " + error.message());
    (void)checkedDirectory(owned);
    ordinary(owned / "owner.lock", false);
    auto plan = decode(parse(readText(owned / "take.json")));
    shape(owned, plan.targets.size(), true);
#if !defined(_WIN32)
    const auto planIdentity = takeIdentity(owned / "take.json");
    const bool sameRecordedVolume = plan.identities.empty() || std::all_of(
        plan.identities.begin(), plan.identities.end(), [&](const auto& item) {
            return item.scheme == media::FileIdentityScheme::Posix &&
                   item.fileHigh == 0 && item.volume == plan.identities.front().volume;
        });
#endif
    for (std::size_t i = 0; i < plan.targets.size(); ++i) {
        const auto current = takeIdentity(owned / takeName(i));
        if (current == plan.identities[i])
            continue;
#if !defined(_WIN32)
        // POSIX st_dev can change across a reboot or remount (Btrfs, USB, FUSE)
        // while st_ino stays unchanged on the same mounted volume as take.json.
        if (sameRecordedVolume && planIdentity.scheme == media::FileIdentityScheme::Posix &&
            current.scheme == media::FileIdentityScheme::Posix &&
            current.volume == planIdentity.volume &&
            current.file == plan.identities[i].file && current.fileHigh == 0) {
            plan.identities[i].volume = current.volume;
            continue;
        }
#endif
        refuse("owned take identity changed");
    }
    if (!absent(owned / "start.json"))
        (void)readStart(owned, plan.recordingId);
    return {std::move(plan), std::move(ownership), {}};
}

MidiOwnedTake beginMidiTake(const AudioRecordingSpec& spec, const fs::path& workFolder, std::string_view projectUuid) {
    ownerOnly();
    if (!spec.midi || spec.midi->tracks.empty())
        refuse("MIDI recovery take has no armed tracks");
    if (workFolder.empty())
        refuse("MIDI recovery work folder is empty");
    fs::create_directories(workFolder);
    const auto root = checkedDirectory(fs::canonical(workFolder));
    fs::path owned;
    for (int attempt = 0; attempt < 16; ++attempt) {
        auto candidate = root / ("adi-rec-" + newId());
        if (fs::create_directory(candidate)) {
            owned = checkedDirectory(fs::canonical(candidate));
            break;
        }
    }
    if (owned.empty())
        refuse("cannot reserve private MIDI recording directory");
    std::string registeredId;
    try {
        auto plan = begin(spec, owned, projectUuid);
        auto pendingId = plan.plan.recordingId;
        auto launchWarning = registerLaunchTake(owned, plan.plan, spec.untitledSource);
        registeredId.swap(pendingId);
        if (!launchWarning.empty() && plan.warning != launchWarning)
            plan.warning = plan.warning.empty() ? std::move(launchWarning) : plan.warning + " " + launchWarning;
        return {std::move(plan), std::move(owned)};
    } catch (...) {
        if (!registeredId.empty()) forgetLaunchTake(registeredId);
        std::error_code cleanup;
        fs::remove_all(owned, cleanup);
        throw;
    }
}

std::error_code discardMidiTake(std::string_view recordingId, const fs::path& directory,
                                std::shared_ptr<media::ProjectFileLease>& ownership) noexcept {
    ownership.reset();
    if (!recordingId.empty())
        forgetLaunchTake(recordingId);
    if (directory.empty())
        return {};
    std::error_code error;
    fs::remove_all(directory, error);
    return error;
}

void appendMidiRecords(const fs::path& directory, std::string_view recordingId,
                       std::span<const MidiJournalRecord> records) {
    if (records.empty())
        return;
    const auto owned = checkedDirectory(directory);
    if (!hexId(recordingId))
        refuse("invalid MIDI journal recording ID");
    std::size_t existingBytes = 0;
    {
        const auto journalPath = owned / "midi.jsonl";
        if (!absent(journalPath)) {
            ordinary(journalPath, false);
            const auto size = fs::file_size(journalPath);
            if (size >= maxMidiJournalBytes)
                return;
            existingBytes = static_cast<std::size_t>(size);
        }
    }
    std::string payload;
    for (const auto& rec : records) {
        Json line{{"schema", 1}, {"recordingId", std::string(recordingId)}};
        switch (rec.kind) {
        case MidiJournalRecord::Kind::Span:
            line["kind"] = "span";
            line["capturedStart"] = rec.span.capturedStart;
            line["capturedEnd"] = rec.span.capturedEnd;
            line["starts"] = rec.span.starts;
            line["ends"] = rec.span.ends;
            break;
        case MidiJournalRecord::Kind::Wrap:
            line["kind"] = "wrap";
            break;
        case MidiJournalRecord::Kind::NoteOn:
            line["kind"] = "on";
            line["track"] = rec.note.track;
            line["pass"] = rec.note.pass;
            line["index"] = rec.note.index;
            line["start"] = rec.note.startTicks;
            line["key"] = rec.note.key;
            line["vel"] = rec.note.velocity;
            line["ch"] = rec.note.channel;
            line["cents"] = rec.note.cents;
            break;
        case MidiJournalRecord::Kind::NoteOff:
            line["kind"] = "off";
            line["track"] = rec.note.track;
            line["pass"] = rec.note.pass;
            line["index"] = rec.note.index;
            line["dur"] = rec.note.duration;
            line["rvel"] = rec.note.releaseVelocity;
            break;
        case MidiJournalRecord::Kind::NoteDrop:
            line["kind"] = "drop";
            line["track"] = rec.note.track;
            line["pass"] = rec.note.pass;
            line["index"] = rec.note.index;
            break;
        case MidiJournalRecord::Kind::Expression:
            line["kind"] = "expr";
            line["track"] = rec.expr.track;
            line["pass"] = rec.expr.pass;
            line["index"] = rec.expr.index;
            line["dim"] = rec.expr.dim;
            line["time"] = rec.expr.timeTicks;
            line["val"] = rec.expr.value;
            break;
        case MidiJournalRecord::Kind::Controller:
            line["kind"] = "cc";
            line["track"] = rec.cc.track;
            line["pass"] = rec.cc.pass;
            line["ch"] = rec.cc.channel;
            line["cc"] = rec.cc.controller;
            line["time"] = rec.cc.timeTicks;
            line["val"] = rec.cc.value;
            break;
        }
        const auto encoded = line.dump();
        const auto room = maxMidiJournalBytes - existingBytes - payload.size();
        // A partial last line marks truncation without changing the format.
        // Fill the unused tail once so smaller records cannot follow the gap.
        if (encoded.size() >= room) {
            payload.append(room, ' ');
            break;
        }
        payload += encoded;
        payload.push_back('\n');
    }
    if (payload.empty())
        return;
    const auto path = owned / "midi.jsonl";
    NativeFile file;
#if defined(_WIN32)
    file.value = CreateFileW(path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.value == INVALID_HANDLE_VALUE)
        refuse("cannot open MIDI journal for append");
    if (!media::detail::openWindowsContents(file.value, path, FILE_SHARE_READ, true))
        refuse("MIDI journal is not an ordinary file");
    DWORD written = 0;
    if (!WriteFile(file.value, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) ||
        static_cast<std::size_t>(written) != payload.size())
        refuse("MIDI journal write failed");
#else
    file.value = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (file.value < 0)
        refuse("cannot open MIDI journal for append");
    struct stat info{};
    if (::fstat(file.value, &info) != 0 || !S_ISREG(info.st_mode))
        refuse("MIDI journal is not an ordinary file");
    std::size_t offset = 0;
    while (offset < payload.size()) {
        const auto written = ::write(file.value, payload.data() + offset, payload.size() - offset);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            refuse("MIDI journal write failed");
        offset += static_cast<std::size_t>(written);
    }
#endif
}

RecoveredMidiJournal readMidiJournal(const fs::path& directory, std::string_view recordingId) {
    const auto owned = checkedDirectory(directory);
    if (!hexId(recordingId))
        refuse("invalid MIDI journal recording ID");
    const auto path = owned / "midi.jsonl";
    if (absent(path))
        return {};
    ordinary(path, false);
    NativeFile file;
#if defined(_WIN32)
    file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.value == INVALID_HANDLE_VALUE)
        refuse("cannot open MIDI journal for reading");
    if (!media::detail::openWindowsContents(file.value, path, FILE_SHARE_READ))
        refuse("MIDI journal is not an ordinary file");
#else
    file.value = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (file.value < 0)
        refuse("cannot open MIDI journal for reading");
    struct stat info{};
    if (::fstat(file.value, &info) != 0 || !S_ISREG(info.st_mode))
        refuse("MIDI journal is not an ordinary file");
#endif
    std::string content;
    std::array<char, 8192> buffer{};
    for (;;) {
#if defined(_WIN32)
        DWORD received = 0;
        if (!ReadFile(file.value, buffer.data(), static_cast<DWORD>(buffer.size()), &received, nullptr))
            refuse("MIDI journal read failed");
        const auto count = static_cast<std::size_t>(received);
#else
        ssize_t received;
        do { received = ::read(file.value, buffer.data(), buffer.size()); }
        while (received < 0 && errno == EINTR);
        if (received < 0)
            refuse("MIDI journal read failed");
        const auto count = static_cast<std::size_t>(received);
#endif
        if (count == 0)
            break;
        const auto room = maxMidiJournalBytes - content.size();
        content.append(buffer.data(), std::min<std::size_t>(room, count));
        if (content.size() == maxMidiJournalBytes) break;
    }
    RecoveredMidiJournal result;
    // At the limit even a complete final line may have later records omitted.
    result.truncatedTail = content.size() == maxMidiJournalBytes;
    std::size_t pos = 0;
    while (pos < content.size()) {
        const auto nl = content.find('\n', pos);
        if (nl == std::string::npos) {
            // Partial line left by a crash mid-write: keep every earlier complete record.
            result.truncatedTail = true;
            break;
        }
        const auto line = content.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.empty())
            continue;
        Json obj;
        try {
            obj = parse(line);
        } catch (const std::exception&) {
            if (pos >= content.size()) {
                result.truncatedTail = true;
                break;
            }
            throw;
        }
        if (unsignedInteger(obj.at("schema")) != 1 || textField(obj.at("recordingId")) != recordingId)
            refuse("MIDI journal line does not belong to this recording");
        const auto kind = textField(obj.at("kind"));
        MidiJournalRecord rec;
        if (kind == "span") {
            fields(obj, {"schema", "recordingId", "kind", "capturedStart", "capturedEnd", "starts", "ends"});
            rec.kind = MidiJournalRecord::Kind::Span;
            rec.span.capturedStart = sampleInteger(obj.at("capturedStart"));
            rec.span.capturedEnd = sampleInteger(obj.at("capturedEnd"));
            const auto& starts = obj.at("starts");
            const auto& ends = obj.at("ends");
            if (!starts.is_array() || !ends.is_array() || starts.size() != ends.size() || starts.size() > maxTargets)
                refuse("invalid MIDI span tracks");
            for (const auto& s : starts) rec.span.starts.push_back(sampleInteger(s));
            for (const auto& e : ends) rec.span.ends.push_back(sampleInteger(e));
        } else if (kind == "wrap") {
            fields(obj, {"schema", "recordingId", "kind"});
            rec.kind = MidiJournalRecord::Kind::Wrap;
        } else if (kind == "on") {
            fields(obj, {"schema", "recordingId", "kind", "track", "pass", "index", "start", "key", "vel", "ch", "cents"});
            rec.kind = MidiJournalRecord::Kind::NoteOn;
            rec.note.track = static_cast<std::size_t>(unsignedInteger(obj.at("track")));
            rec.note.pass = static_cast<std::size_t>(unsignedInteger(obj.at("pass")));
            rec.note.index = static_cast<std::size_t>(unsignedInteger(obj.at("index")));
            rec.note.startTicks = offsetInteger(obj.at("start"));
            rec.note.key = static_cast<int>(unsignedInteger(obj.at("key")));
            rec.note.velocity = static_cast<int>(unsignedInteger(obj.at("vel")));
            rec.note.channel = static_cast<int>(unsignedInteger(obj.at("ch")));
            rec.note.cents = obj.at("cents").is_number() ? obj.at("cents").get<double>() : 0.0;
            if (!std::isfinite(rec.note.cents) || rec.note.key > 127 || rec.note.velocity < 1 || rec.note.velocity > 127 || rec.note.channel > 15)
                refuse("invalid MIDI note-on record");
        } else if (kind == "off") {
            fields(obj, {"schema", "recordingId", "kind", "track", "pass", "index", "dur", "rvel"});
            rec.kind = MidiJournalRecord::Kind::NoteOff;
            rec.note.track = static_cast<std::size_t>(unsignedInteger(obj.at("track")));
            rec.note.pass = static_cast<std::size_t>(unsignedInteger(obj.at("pass")));
            rec.note.index = static_cast<std::size_t>(unsignedInteger(obj.at("index")));
            rec.note.duration = std::max<std::int64_t>(1, sampleInteger(obj.at("dur")));
            rec.note.releaseVelocity = static_cast<int>(unsignedInteger(obj.at("rvel")));
            if (rec.note.releaseVelocity > 127)
                refuse("invalid MIDI note-off record");
        } else if (kind == "drop") {
            fields(obj, {"schema", "recordingId", "kind", "track", "pass", "index"});
            rec.kind = MidiJournalRecord::Kind::NoteDrop;
            rec.note.track = static_cast<std::size_t>(unsignedInteger(obj.at("track")));
            rec.note.pass = static_cast<std::size_t>(unsignedInteger(obj.at("pass")));
            rec.note.index = static_cast<std::size_t>(unsignedInteger(obj.at("index")));
        } else if (kind == "expr") {
            fields(obj, {"schema", "recordingId", "kind", "track", "pass", "index", "dim", "time", "val"});
            rec.kind = MidiJournalRecord::Kind::Expression;
            rec.expr.track = static_cast<std::size_t>(unsignedInteger(obj.at("track")));
            rec.expr.pass = static_cast<std::size_t>(unsignedInteger(obj.at("pass")));
            rec.expr.index = static_cast<std::size_t>(unsignedInteger(obj.at("index")));
            rec.expr.dim = static_cast<std::uint16_t>(unsignedInteger(obj.at("dim")));
            rec.expr.timeTicks = sampleInteger(obj.at("time"));
            if (!obj.at("val").is_number())
                refuse("invalid MIDI expression value");
            rec.expr.value = static_cast<float>(obj.at("val").get<double>());
            if (!std::isfinite(rec.expr.value))
                refuse("nonfinite MIDI expression value");
        } else if (kind == "cc") {
            fields(obj, {"schema", "recordingId", "kind", "track", "pass", "ch", "cc", "time", "val"});
            rec.kind = MidiJournalRecord::Kind::Controller;
            rec.cc.track = static_cast<std::size_t>(unsignedInteger(obj.at("track")));
            rec.cc.pass = static_cast<std::size_t>(unsignedInteger(obj.at("pass")));
            rec.cc.channel = static_cast<int>(unsignedInteger(obj.at("ch")));
            rec.cc.controller = static_cast<int>(unsignedInteger(obj.at("cc")));
            rec.cc.timeTicks = offsetInteger(obj.at("time"));
            if (!obj.at("val").is_number())
                refuse("invalid MIDI controller value");
            rec.cc.value = obj.at("val").get<double>();
            if (!std::isfinite(rec.cc.value) || rec.cc.value < 0.0 || rec.cc.value > 1.0 || rec.cc.channel > 15)
                refuse("invalid MIDI controller record");
        } else {
            refuse("unknown MIDI journal record kind");
        }
        result.records.push_back(std::move(rec));
    }
    return result;
}

bool hasRecoverableMidi(const fs::path& directory, std::string_view recordingId) {
    const auto journal = readMidiJournal(directory, recordingId);
    return std::any_of(journal.records.begin(), journal.records.end(), [](const MidiJournalRecord& rec) {
        return rec.kind == MidiJournalRecord::Kind::NoteOn || rec.kind == MidiJournalRecord::Kind::Controller;
    });
}
}
