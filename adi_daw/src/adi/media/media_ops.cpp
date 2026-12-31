// SPDX-License-Identifier: GPL-3.0-or-later
#include "media_ops.hpp"
#include "blake3.hpp"
#include "publish_file.hpp"
#include "adi/store.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/pcm_stream.hpp"
#include "adi/audio/progressive_decode.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/audio/io_audit.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <array>
#include <algorithm>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>
#include <unordered_map>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/param.h>
#include <sys/ucred.h>
#include <sys/mount.h>
#elif defined(__linux__)
#include <fstream>
#include <linux/magic.h>
#include <sys/vfs.h>
#ifndef CEPH_SUPER_MAGIC
#define CEPH_SUPER_MAGIC 0x00c36400
#endif
#ifndef CIFS_SUPER_MAGIC
#define CIFS_SUPER_MAGIC 0xFF534D42
#endif
#ifndef SMB2_SUPER_MAGIC
#define SMB2_SUPER_MAGIC 0xFE534D42
#endif
#endif
namespace adi::media {
namespace fs = std::filesystem;
#if defined(__linux__)
// The synchronous transfer tests simulate a mount without touching a real share.
namespace detail { thread_local std::string testNetworkMount; }
#endif
namespace {
constexpr bool isSlash(char c) noexcept { return c == '/' || c == '\\'; }
constexpr char asciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}
bool hasDrivePrefix(std::string_view raw) noexcept {
    return raw.size() >= 2 &&
           ((raw[0] >= 'A' && raw[0] <= 'Z') || (raw[0] >= 'a' && raw[0] <= 'z')) && raw[1] == ':';
}
std::string rawPathUtf8(const fs::path& path) {
    const auto u = path.u8string();
    return {reinterpret_cast<const char*>(u.data()), u.size()};
}
struct UncParsed {
    std::string shareKey;
    std::size_t restOffset = 0;
};
std::optional<UncParsed> parseUnc(std::string_view raw) {
    if (!isUncPath(raw)) return std::nullopt;
    if (raw.size() < 3 || isSlash(raw[2])) return std::nullopt;
    const auto sep1 = raw.find_first_of("/\\", 2);
    if (sep1 == std::string_view::npos) return std::nullopt;
    const auto server = raw.substr(2, sep1 - 2);
    if (server.empty() || server == "." || server == "..") return std::nullopt;
    const auto shareStart = sep1 + 1;
    if (shareStart >= raw.size() || isSlash(raw[shareStart])) return std::nullopt;
    const auto sep2 = raw.find_first_of("/\\", shareStart);
    const auto share = sep2 == std::string_view::npos
                           ? raw.substr(shareStart)
                           : raw.substr(shareStart, sep2 - shareStart);
    if (share.empty() || share == "." || share == "..") return std::nullopt;
    std::string key;
    key.reserve(server.size() + 1 + share.size());
    for (char c : server) key.push_back(asciiLower(c));
    key.push_back('/');
    for (char c : share) key.push_back(asciiLower(c));
    const auto rest = sep2 == std::string_view::npos ? raw.size() : sep2 + 1;
    return UncParsed{std::move(key), rest};
}
bool walkDepthNonNegative(std::string_view tail, int& depth) noexcept {
    std::size_t start = 0;
    while (start <= tail.size()) {
        const auto sep = tail.find_first_of("/\\", start);
        const auto part = sep == std::string_view::npos ? tail.substr(start) : tail.substr(start, sep - start);
        if (!part.empty() && part != ".") {
            if (part == "..") {
                --depth;
                if (depth < 0) return false;
            } else {
                ++depth;
            }
        }
        if (sep == std::string_view::npos) break;
        start = sep + 1;
    }
    return true;
}
#if defined(__linux__)
std::string unescapeMountField(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 3 < raw.size() &&
            raw[i + 1] >= '0' && raw[i + 1] <= '7' &&
            raw[i + 2] >= '0' && raw[i + 2] <= '7' &&
            raw[i + 3] >= '0' && raw[i + 3] <= '7') {
            const int value = (raw[i + 1] - '0') * 64 + (raw[i + 2] - '0') * 8 + (raw[i + 3] - '0');
            out.push_back(static_cast<char>(value));
            i += 3;
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}
bool isNetworkFsType(std::string_view fsType) noexcept {
    return fsType == "nfs" || fsType == "nfs4" || fsType == "cifs" || fsType == "smb3" ||
           fsType == "smbfs" || fsType == "ceph" || fsType == "afs" || fsType == "ncpfs" ||
           fsType == "coda" || fsType == "davfs" || fsType == "9p" ||
           fsType == "fuse.sshfs" || fsType == "fuse.rclone" || fsType == "fuse.s3fs" ||
           fsType == "fuse.gcsfuse" || fsType == "fuse.gvfsd-fuse" ||
           fsType.starts_with("nfs.") || fsType.starts_with("smb") || fsType.starts_with("cifs");
}
bool isMountPrefix(std::string_view mountPoint, std::string_view pathText) noexcept {
    if (mountPoint.empty() || pathText.empty()) return false;
    if (mountPoint == "/") return pathText[0] == '/';
    if (!pathText.starts_with(mountPoint)) return false;
    return pathText.size() == mountPoint.size() || pathText[mountPoint.size()] == '/';
}
struct MountMatch {
    bool valid = false;
    bool network = false;
    std::string id;
    std::string mountPoint;
};
MountMatch linuxMountForPath(const fs::path& path) {
    if (path.empty()) return {};
    const auto norm = pathUtf8(path.lexically_normal());
    if (norm.empty() || norm[0] != '/') return {};
    if (isMountPrefix(detail::testNetworkMount, norm))
        return {true, true, "fixture", detail::testNetworkMount};
    std::ifstream in("/proc/self/mountinfo");
    if (!in) return {};
    MountMatch best;
    std::string line;
    while (std::getline(in, line)) {
        std::vector<std::string_view> tokens;
        std::size_t pos = 0;
        while (pos < line.size()) {
            while (pos < line.size() && line[pos] == ' ') ++pos;
            if (pos >= line.size()) break;
            const auto end = line.find(' ', pos);
            tokens.push_back(end == std::string::npos
                                 ? std::string_view(line).substr(pos)
                                 : std::string_view(line).substr(pos, end - pos));
            if (end == std::string::npos) break;
            pos = end + 1;
        }
        if (tokens.size() < 7) continue;
        std::size_t sep = 6;
        while (sep < tokens.size() && tokens[sep] != "-") ++sep;
        if (sep + 1 >= tokens.size()) continue;
        const auto mp = unescapeMountField(tokens[4]);
        if (!isMountPrefix(mp, norm)) continue;
        if (!best.valid || mp.size() >= best.mountPoint.size()) {
            best.valid = true;
            best.network = isNetworkFsType(tokens[sep + 1]);
            best.id = std::string(tokens[0]);
            best.mountPoint = mp;
        }
    }
    return best;
}
#elif defined(__APPLE__)
bool isMacNetworkFsType(std::string_view fsType) noexcept {
    return fsType == "smbfs" || fsType == "nfs" || fsType == "afpfs" ||
           fsType == "webdav" || fsType == "cifs" || fsType == "ftp";
}
bool isMountPrefix(std::string_view mountPoint, std::string_view pathText) noexcept {
    if (mountPoint.empty() || pathText.empty()) return false;
    if (mountPoint == "/") return pathText[0] == '/';
    if (!pathText.starts_with(mountPoint)) return false;
    return pathText.size() == mountPoint.size() || pathText[mountPoint.size()] == '/';
}
struct MacMountMatch {
    bool valid = false;
    bool network = false;
    std::string mountPoint;
};
MacMountMatch macMountForPath(const fs::path& path) {
    if (path.empty()) return {};
    const auto norm = pathUtf8(path.lexically_normal());
    if (norm.empty() || norm[0] != '/') return {};
    struct statfs* mounts = nullptr;
    const int count = ::getmntinfo(&mounts, MNT_NOWAIT);
    if (count <= 0 || !mounts) return {};
    MacMountMatch best;
    for (int i = 0; i < count; ++i) {
        const std::string_view mp(mounts[i].f_mntonname);
        if (!isMountPrefix(mp, norm)) continue;
        if (!best.valid || mp.size() >= best.mountPoint.size()) {
            best.valid = true;
            best.network = isMacNetworkFsType(mounts[i].f_fstypename);
            best.mountPoint = std::string(mp);
        }
    }
    return best;
}
#endif
bool symlinkTargetAllowed(const fs::path& folder, const fs::path& path, std::string& error) {
    fs::path current = path;
    for (int depth = 0; depth < 16; ++depth) {
        std::error_code ec;
        const auto st = fs::symlink_status(current, ec);
        if (ec || !fs::is_symlink(st)) return true;
        const auto target = fs::read_symlink(current, ec);
        if (ec) return true;
        const auto targetRaw = rawPathUtf8(target);
        if (isDevicePath(targetRaw) || isDriveRelativePath(targetRaw)) {
            error = "network or device media symlink target is invalid";
            return false;
        }
        const auto next = isAbsolutePathText(targetRaw, target) ? target : (current.parent_path() / target);
        if (!pathAllowedFromProject(folder, next, targetRaw, error)) return false;
        current = next;
    }
    return true;
}
constexpr std::array<const char*, 14> columns{
    "hash_blake3", "orig_name", "rel_path", "abs_path_hint", "sample_rate",
    "channels", "frames", "duration_ns", "format", "bit_depth", "size_bytes",
    "missing", "imported_utc", "peaks"};
bool textColumn(std::size_t i) { return i < 4 || i == 8; }
bool validHash(const std::string& h) {
    return h.size() == 64 && std::all_of(h.begin(), h.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
std::string columnList() {
    std::string result;
    for (const auto* name : columns) { if (!result.empty()) result += ','; result += name; }
    return result;
}
void validateRow(const Payload& row) {
    if (!row.is_object() || row.size() != columns.size()) throw std::runtime_error("invalid media row shape");
    for (std::size_t i = 0; i < columns.size(); ++i) {
        const auto& v = row.at(columns[i]);
        if (v.is_null() && i != 0 && i != 1 && i != 8 && i != 11) continue;
        if (i == 13) {
            if (!v.is_array()) throw std::runtime_error("peaks must be a byte array or null");
            for (const auto& byte : v)
                if (!byte.is_number_integer() || byte.get<std::int64_t>() < 0 || byte.get<std::int64_t>() > 255)
                    throw std::runtime_error("invalid peaks byte");
        } else if (textColumn(i) ? !v.is_string() : !v.is_number_integer()) {
            throw std::runtime_error(std::string("invalid media column: ") + columns[i]);
        }
    }
    if (!validHash(row.at("hash_blake3").get<std::string>())) throw std::runtime_error("invalid BLAKE3 hash");
    const auto missing = row.at("missing").get<std::int64_t>();
    if (missing != 0 && missing != 1) throw std::runtime_error("invalid missing flag");
}
Payload capturedPaths(const Store& store, const fs::path& input) {
    const auto folder = projectFolder(store);
    const auto source = fs::weakly_canonical(input.is_absolute() ? input : folder / input);
    std::error_code ec;
    const auto relative = fs::relative(source, folder, ec);
    const auto relText = (!ec && !relative.empty()) ? pathUtf8(relative) : std::string{};
    const bool insideProject = !relText.empty() && !relative.is_absolute() && !hasParentComponent(relText);
    return {{"rel_path", insideProject ? Payload(relText) : Payload(nullptr)},
            {"abs_path_hint", insideProject ? Payload(nullptr) : Payload(pathUtf8(source))},
            {"missing", 0}};
}
bool noEmbedded(SQLite::Database& db, std::int64_t id, std::string& error) {
    SQLite::Statement q(db, "SELECT embedded OR EXISTS(SELECT 1 FROM media_blobs WHERE media_id=m.id) FROM media_files m WHERE id=?");
    q.bind(1, id);
    if (!q.executeStep()) { error = "no such media"; return false; }
    if (q.getColumn(0).getInt() != 0) { error = "extract embedded media first"; return false; }
    return true;
}
std::optional<AudioInfo> captureAudio(const fs::path& source, Payload& row, audio::DecodeCache* supplied,std::stop_token stop,bool headerOnly) {
    const auto format=audio::sniff(source);
    if (format==audio::SourceFormat::Unknown) return std::nullopt;
    const auto read=[&](const fs::path& playable, bool native) {
        audio::WavReader wave(playable);
        if (!wave.frames() || wave.frames()>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
            !wave.sampleRate() || wave.sampleRate()>audio::kMaxDecodeRate ||
            !wave.channels() || wave.channels()>audio::kMaxDecodeChannels)
            throw std::runtime_error("unsupported audio dimensions");
        AudioInfo info{wave.sampleRate(),wave.channels(),static_cast<std::int64_t>(wave.frames())};
        constexpr std::int64_t billion=1000000000;
        const auto seconds=info.frames/info.sampleRate;
        if (seconds>(std::numeric_limits<std::int64_t>::max()-billion)/billion)
            throw std::runtime_error("audio duration exceeds the supported timeline");
        row["sample_rate"]=info.sampleRate;row["channels"]=info.channels;row["frames"]=info.frames;
        row["duration_ns"]=seconds*billion+(info.frames%info.sampleRate)*billion/info.sampleRate;
        if (native) row["bit_depth"]=wave.format()==audio::WavFormat::Pcm16 ? 16 : wave.format()==audio::WavFormat::Pcm24 ? 24 : 32;
        return info;
    };
    switch (format) {
        case audio::SourceFormat::Riff:row["format"]="wav";break;
        case audio::SourceFormat::Aiff:row["format"]="aiff";break;
        case audio::SourceFormat::Flac:row["format"]="flac";break;
        case audio::SourceFormat::Mp3:row["format"]="mp3";break;
        case audio::SourceFormat::Ogg:row["format"]="ogg";break;
        case audio::SourceFormat::Mp4:row["format"]="m4a";break;
        case audio::SourceFormat::Adts:row["format"]="aac";break;
        case audio::SourceFormat::Unknown:break;
    }
    if (format==audio::SourceFormat::Riff) {
        try {return read(source,true);} catch (const std::exception&) {
            // PCM encodings outside WavReader's subset use the same decoding
            // path as playback. A corrupt source still fails that path.
        }
    }
    if(headerOnly) {
        try {
            const auto metadata=audio::inspectPcm(source,stop);
            if(metadata.frames && *metadata.frames && *metadata.frames<=static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                const bool complete = format==audio::SourceFormat::Mp4 || format==audio::SourceFormat::Adts ||
                                      audio::checkPcmBounds(source,stop)==audio::PcmHeaderCheck::Valid;
                if(complete) {
                    AudioInfo info{metadata.sampleRate,metadata.channels,static_cast<std::int64_t>(*metadata.frames)};
                    constexpr std::int64_t billion=1000000000;
                    const auto seconds=info.frames/info.sampleRate;
                    if(seconds>(std::numeric_limits<std::int64_t>::max()-billion)/billion)throw std::runtime_error("audio duration exceeds the supported timeline");
                    row["sample_rate"]=info.sampleRate;row["channels"]=info.channels;row["frames"]=info.frames;
                    row["duration_ns"]=seconds*billion+(info.frames%info.sampleRate)*billion/info.sampleRate;
                    return info;
                }
            }
        }catch(const audio::DecodeError& e) {
            if(format==audio::SourceFormat::Mp4 && e.problem()==audio::DecodeProblem::NoAudio){row["format"]="mp4";return std::nullopt;}
            throw;
        }
    }
    auto& cache=supplied ? *supplied : audio::defaultDecodeCache();
    fs::path playable;
    try {playable=cache.playable(source,stop);}
    catch(const audio::DecodeError& error) {
        if(format==audio::SourceFormat::Mp4 && error.problem()==audio::DecodeProblem::NoAudio){row["format"]="mp4";return std::nullopt;}
        throw;
    }
    struct Release {
        audio::DecodeCache& cache;
        const fs::path& path;
        ~Release(){cache.release(path);}
    } release{cache,playable};
    return read(playable,false);
}
}
std::string pathUtf8(const fs::path& path) {
    const auto u = path.generic_u8string();
    return {reinterpret_cast<const char*>(u.data()), u.size()};
}
fs::path pathFromUtf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }
bool isDevicePath(std::string_view raw) noexcept {
    return raw.size() >= 3 && isSlash(raw[0]) && isSlash(raw[1]) &&
           (raw[2] == '.' || raw[2] == '?') && (raw.size() == 3 || isSlash(raw[3]));
}
bool isDriveRelativePath(std::string_view raw) noexcept {
    return hasDrivePrefix(raw) && (raw.size() == 2 || !isSlash(raw[2]));
}
bool isUncPath(std::string_view raw) noexcept {
    return raw.size() >= 2 && isSlash(raw[0]) && isSlash(raw[1]) && !isDevicePath(raw);
}
bool hasParentComponent(std::string_view raw) noexcept {
    std::size_t start = 0;
    while (start <= raw.size()) {
        const auto sep = raw.find_first_of("/\\", start);
        const auto part = sep == std::string_view::npos ? raw.substr(start) : raw.substr(start, sep - start);
        if (part == "..") return true;
        if (sep == std::string_view::npos) break;
        start = sep + 1;
    }
    return false;
}
bool isAbsolutePathText(std::string_view raw, const fs::path& parsed) noexcept {
    return parsed.is_absolute() || isUncPath(raw) || isDevicePath(raw) ||
           (hasDrivePrefix(raw) && raw.size() >= 3 && isSlash(raw[2]));
}
NetworkMediaAction networkMediaAction(const fs::path& sourceFolder, const fs::path& physicalFolder,
                                      const fs::path& physicalFile, const fs::path& destination) {
    // A mapped drive or a referral can resolve to a different share name.
    // A link from an unrelated share must never authorize the source.
    const auto raw = rawPathUtf8(physicalFile);
    std::string error;
    if (!pathAllowedFromProject(sourceFolder, physicalFile, raw, error) &&
        !(isProjectNetworkLocation(physicalFolder) && pathAllowedFromProject(physicalFolder, physicalFile, raw, error)))
        return NetworkMediaAction::Refuse;
    return pathAllowedFromProject(destination, physicalFile, raw, error)
        ? NetworkMediaAction::Link : NetworkMediaAction::Copy;
}
bool isProjectNetworkLocation(const fs::path& folder) noexcept {
    if (folder.empty()) return false;
    try {
        const auto raw = rawPathUtf8(folder);
        if (isUncPath(raw)) return true;
#if defined(_WIN32)
        if (hasDrivePrefix(raw) && raw.size() >= 3 && isSlash(raw[2])) {
            const wchar_t root[4] = {static_cast<wchar_t>(asciiLower(raw[0]) - 'a' + 'A'), L':', L'\\', L'\0'};
            return GetDriveTypeW(root) == DRIVE_REMOTE;
        }
        return false;
#elif defined(__APPLE__)
        const auto match = macMountForPath(folder);
        return match.valid && match.network;
#elif defined(__linux__)
        const auto match = linuxMountForPath(folder);
        return match.valid && match.network;
#else
        return false;
#endif
    } catch (...) {
        return false;
    }
}
bool pathAllowedFromProject(const fs::path& folder, const fs::path& candidate,
                            std::string_view rawText, std::string& error) {
    const auto candRaw = candidate.empty() ? std::string{} : rawPathUtf8(candidate);
    if (isDevicePath(rawText) || isDevicePath(candRaw)) {
        error = "device media path is invalid";
        return false;
    }
    if (isDriveRelativePath(rawText) || isDriveRelativePath(candRaw)) {
        error = "drive-relative media path is invalid";
        return false;
    }
    if (!rawText.empty() && rawText[0] == '\\' && !isUncPath(rawText)) {
        error = "root-relative media path is invalid";
        return false;
    }
    const auto folderRaw = folder.empty() ? std::string{} : rawPathUtf8(folder);
    const auto projUnc = parseUnc(folderRaw);
    const bool rawUnc = isUncPath(rawText);
    const bool candUnc = isUncPath(candRaw);
    if (rawUnc || candUnc) {
        if (!projUnc) {
            error = "network media path is outside the project share";
            return false;
        }
        if (rawUnc) {
            const auto targetUnc = parseUnc(rawText);
            if (!targetUnc || targetUnc->shareKey != projUnc->shareKey) {
                error = "network media path is outside the project share";
                return false;
            }
            int depth = 0;
            if (!walkDepthNonNegative(rawText.substr(targetUnc->restOffset), depth)) {
                error = "network media path escapes the project share";
                return false;
            }
        }
        if (candUnc) {
            const auto targetUnc = parseUnc(candRaw);
            if (!targetUnc || targetUnc->shareKey != projUnc->shareKey) {
                error = "network media path is outside the project share";
                return false;
            }
            int depth = 0;
            if (!walkDepthNonNegative(candRaw.substr(targetUnc->restOffset), depth)) {
                error = "network media path escapes the project share";
                return false;
            }
        }
        if (!rawUnc && !rawText.empty()) {
            const auto parsedRaw = pathFromUtf8(std::string(rawText));
            if (!isAbsolutePathText(rawText, parsedRaw)) {
                int depth = 0;
                if (!walkDepthNonNegative(std::string_view(folderRaw).substr(projUnc->restOffset), depth) ||
                    !walkDepthNonNegative(rawText, depth)) {
                    error = "network media path escapes the project share";
                    return false;
                }
            }
        }
        return true;
    }
    if (projUnc && !rawText.empty()) {
        const auto parsedRaw = pathFromUtf8(std::string(rawText));
        if (!isAbsolutePathText(rawText, parsedRaw)) {
            int depth = 0;
            if (!walkDepthNonNegative(std::string_view(folderRaw).substr(projUnc->restOffset), depth) ||
                !walkDepthNonNegative(rawText, depth)) {
                error = "network media path escapes the project share";
                return false;
            }
        }
    }
#if defined(_WIN32)
    if (hasDrivePrefix(candRaw) && candRaw.size() >= 3 && isSlash(candRaw[2])) {
        const wchar_t root[4] = {static_cast<wchar_t>(asciiLower(candRaw[0]) - 'a' + 'A'), L':', L'\\', L'\0'};
        if (GetDriveTypeW(root) == DRIVE_REMOTE) {
            const bool sameDrive = hasDrivePrefix(folderRaw) && folderRaw.size() >= 3 && isSlash(folderRaw[2]) &&
                                   asciiLower(folderRaw[0]) == asciiLower(candRaw[0]);
            if (!sameDrive) {
                error = "network media path is outside the project drive";
                return false;
            }
        }
    }
#elif defined(__APPLE__)
    const auto candMount = macMountForPath(candidate);
    if (candMount.valid && candMount.network) {
        const auto projMount = macMountForPath(folder);
        if (!projMount.valid || !projMount.network || projMount.mountPoint != candMount.mountPoint) {
            error = "network media path is outside the project mount";
            return false;
        }
    }
#elif defined(__linux__)
    const auto candMount = linuxMountForPath(candidate);
    if (candMount.valid && candMount.network) {
        const auto projMount = linuxMountForPath(folder);
        if (!projMount.valid || !projMount.network ||
            projMount.mountPoint != candMount.mountPoint || projMount.id != candMount.id) {
            error = "network media path is outside the project mount";
            return false;
        }
    }
#endif
    return true;
}
fs::path projectFolder(const SQLite::Database& db) {
    const auto* filename = sqlite3_db_filename(db.getHandle(), "main");
    if (!filename || !*filename) throw std::runtime_error("media needs a disk-backed project");
    return pathFromUtf8(filename).parent_path();
}
fs::path projectFolder(const Store& store) { return projectFolder(store.db()); }
Payload mediaRow(SQLite::Database& db, std::int64_t id) {
    SQLite::Statement q(db, "SELECT " + columnList() + " FROM media_files WHERE id=?");
    q.bind(1, id);
    if (!q.executeStep()) throw std::runtime_error("no such media");
    Payload row = Payload::object();
    for (std::size_t i = 0; i < columns.size(); ++i) {
        const auto c = q.getColumn(static_cast<int>(i));
        if (c.isNull()) row[columns[i]] = nullptr;
        else if (i == 13) {
            const auto* bytes = static_cast<const unsigned char*>(c.getBlob());
            row[columns[i]] = Payload::array();
            for (int n = 0; n < c.getBytes(); ++n) row[columns[i]].push_back(bytes[n]);
        } else if (textColumn(i)) row[columns[i]] = c.getString();
        else row[columns[i]] = c.getInt64();
    }
    return row;
}
namespace {
struct MediaCandidate {
    fs::path path;
    std::string raw;
    bool invalidHint = false;
};
struct MediaPaths {
    std::vector<MediaCandidate> candidates;
    bool distinctHint = false;
};
MediaPaths mediaPaths(const fs::path& folder, const fs::path& relative, const fs::path& hint,
                      const std::string& originalName, std::string& error) {
    const auto relRaw = relative.empty() ? std::string{} : rawPathUtf8(relative);
    fs::path preferred;
    if (!relRaw.empty()) {
        if (isDevicePath(relRaw)) { error = "device rel_path is invalid"; return {}; }
        if (isDriveRelativePath(relRaw)) { error = "drive-relative rel_path is invalid"; return {}; }
        preferred = isAbsolutePathText(relRaw, relative) ? relative : (folder / relative);
        if (isUncPath(relRaw) && !pathAllowedFromProject(folder, preferred, relRaw, error))
            return {};
    }
    const auto hintRaw = hint.empty() ? std::string{} : rawPathUtf8(hint);
    const bool hintAbs = !hintRaw.empty() && isAbsolutePathText(hintRaw, hint) && !isDevicePath(hintRaw);
    const bool differing = preferred.lexically_normal() != hint.lexically_normal();
    MediaPaths paths;
    paths.distinctHint = !hint.empty() && hintAbs && differing;
    if (!preferred.empty()) paths.candidates.push_back({preferred, relRaw, false});
    const auto basename = pathFromUtf8(originalName).filename();
    const auto baseRaw = basename.empty() ? std::string{} : rawPathUtf8(basename);
    if (!basename.empty() && basename != "." && basename != ".." &&
        baseRaw.find_first_of("/\\") == std::string::npos) {
        const auto audioCand = folder / "audio" / basename;
        paths.candidates.push_back({audioCand, rawPathUtf8(audioCand), false});
    }
    if (!hint.empty() && differing) {
        if (!hintAbs && !isDevicePath(hintRaw))
            paths.candidates.push_back({fs::path{}, hintRaw, true});
        else
            paths.candidates.push_back({hint, hintRaw, false});
    }
    return paths;
}

class PlaybackDigests {
  public:
    HashResult operator()(const fs::path& path, std::stop_token stop) {
        std::error_code error;
        const auto revision = readFileRevision(path, error);
        if (!revision)
            return blake3File(path, stop);
        {
            const std::lock_guard lock(mutex_);
            const auto found = entries_.find(path);
            if (found != entries_.end() && found->second.revision == *revision) {
                found->second.lastUse = ++use_;
                return {found->second.hash};
            }
        }
        auto verified = blake3FileWithRevision(path, stop);
        if (!verified.revision)
            return std::move(verified.hash);

        const std::lock_guard lock(mutex_);
        entries_.insert_or_assign(path, Entry{*verified.revision, verified.hash.hex, ++use_});
        if (entries_.size() > capacity) {
            const auto oldest = std::min_element(entries_.begin(), entries_.end(), [](const auto& a, const auto& b) {
                return a.second.lastUse < b.second.lastUse;
            });
            entries_.erase(oldest);
        }
        return std::move(verified.hash);
    }

  private:
    struct Entry {
        FileRevision revision;
        std::string hash;
        std::uint64_t lastUse;
    };
    static constexpr std::size_t capacity = 4096;
    std::mutex mutex_;
    std::unordered_map<fs::path, Entry> entries_;
    std::uint64_t use_ = 0;
};

template<class ReadDigest>
fs::path resolveMediaPaths(const fs::path& folder, const fs::path& relative, const fs::path& hint,
                           const std::string& originalName, const std::string& expectedHash,
                           std::string& error, std::stop_token stop, ReadDigest&& readDigest) {
    error.clear();
    const auto paths = mediaPaths(folder, relative, hint, originalName, error);
    for (const auto& candidate : paths.candidates) {
        if (stop.stop_requested()) return {};
        if (candidate.invalidHint) {
            error = isDriveRelativePath(candidate.raw) ? "drive-relative abs_path_hint is invalid"
                                                       : "abs_path_hint is not absolute";
            return {};
        }
        const auto fail = [&](std::string detail) {
            if (error.empty()) error = std::move(detail);
        };
        std::string gateError;
        if (!pathAllowedFromProject(folder, candidate.path, candidate.raw, gateError)) {
            fail(std::move(gateError));
            if (!paths.distinctHint) return {};
            continue;
        }
        if (!symlinkTargetAllowed(folder, candidate.path, gateError)) {
            fail(std::move(gateError));
            if (!paths.distinctHint) return {};
            continue;
        }
        std::error_code ec;
        const bool exists = fs::exists(candidate.path, ec);
        if (!exists && !ec) continue;
        if (ec) fail("cannot inspect " + pathUtf8(candidate.path));
        else {
            const auto hash = readDigest(candidate.path, stop);
            if (hash.error == HashError::cancelled) return {};
            if (hash && hash.hex == expectedHash) { error.clear(); return candidate.path; }
            fail((hash ? "hash mismatch: " : "cannot hash ") + pathUtf8(candidate.path));
        }
        if (!paths.distinctHint) return {};
    }
    return {};
}
} // namespace
fs::path resolveMedia(const fs::path& folder, const Payload& row, std::string& error) {
    return resolveMedia(folder, row, error, {});
}
fs::path resolveMedia(const fs::path& folder, const Payload& row, std::string& error,
                      std::stop_token stop) {
    error.clear();
    if (stop.stop_requested()) return {};
    const auto path = [&](const char* column) {
        const auto& value = row.at(column);
        return value.is_null() ? fs::path{} : pathFromUtf8(value.get<std::string>());
    };
    const auto name = row.at("orig_name").get<std::string>();
    const auto resolved = resolveMedia(folder, path("rel_path"), path("abs_path_hint"),
                                       name, row.at("hash_blake3").get<std::string>(), error, stop);
    if (resolved.empty() && error.empty() && !stop.stop_requested()) error = "missing media: " + name;
    return resolved;
}
fs::path resolveMedia(const fs::path& folder, const fs::path& relative, const fs::path& hint,
                      const std::string& originalName, const std::string& expectedHash,
                      std::string& error, std::stop_token stop) {
    return resolveMediaPaths(folder, relative, hint, originalName, expectedHash, error, stop,
                             [](const fs::path& path, std::stop_token token) { return blake3File(path, token); });
}
fs::path resolvePlaybackMedia(const fs::path& folder, const fs::path& relative, const fs::path& hint,
                              const std::string& originalName, const std::string& expectedHash, std::string& error) {
    static PlaybackDigests digests;
    return resolveMediaPaths(folder, relative, hint, originalName, expectedHash, error, {}, digests);
}
fs::path mediaPathForBrowser(const Store& store, std::int64_t id, std::string& error) {
    error.clear();
    try {
        SQLite::Statement query(store.db(),
            "SELECT orig_name,rel_path,abs_path_hint,hash_blake3 FROM media_files WHERE id=?");
        query.bind(1, id);
        if (!query.executeStep()) { error = "no such media"; return {}; }
        const auto pathAt = [&](int index) {
            const auto column = query.getColumn(index);
            return column.isNull() ? fs::path{} : pathFromUtf8(column.getString());
        };
        const auto name = query.getColumn(0).getString();
        const auto hash = query.getColumn(3).getString();
        if (!validHash(hash)) { error = "invalid BLAKE3 hash"; return {}; }
        const auto resolved = resolveMedia(projectFolder(store), pathAt(1), pathAt(2), name, hash, error, {});
        if (resolved.empty()) {
            if (error.empty()) error = "missing media: " + name;
            return {};
        }
        std::error_code ec;
        if (fs::is_regular_file(resolved, ec)) return fs::weakly_canonical(resolved);
        error = "not a sample file: " + pathUtf8(resolved);
    } catch (const std::exception& e) { error = e.what(); }
    return {};
}
bool importApply(OpContext& c, const Payload& p, std::string& error) {
    try {
        const auto& row = p.at("row"); validateRow(row);
        SQLite::Statement q(c.db, "INSERT INTO media_files(id," + columnList() + ",embedded) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,0)");
        q.bind(1, p.at("id").get<std::int64_t>());
        for (std::size_t i = 0; i < columns.size(); ++i) {
            const auto& v = row.at(columns[i]); const auto index = static_cast<int>(i) + 2;
            if (v.is_null()) q.bind(index);
            else if (i == 13) {
                const auto bytes = v.get<std::vector<unsigned char>>();
                if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) throw std::runtime_error("peaks too large");
                const unsigned char empty = 0;
                q.bind(index, bytes.empty() ? &empty : bytes.data(), static_cast<int>(bytes.size()));
            } else if (textColumn(i)) q.bind(index, v.get<std::string>());
            else q.bind(index, v.get<std::int64_t>());
        }
        q.exec(); return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
bool importInverse(OpContext&, const Payload& p, Payload& inverse, std::string&) {
    inverse = {{"id", p.at("id")}}; return true;
}
bool unlinkApply(OpContext& c, const Payload& p, std::string& error) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        if (!noEmbedded(c.db, id, error)) return false;
        SQLite::Statement refs(c.db, "SELECT (SELECT COUNT(*) FROM audio_clips WHERE media_id=?) + (SELECT COUNT(*) FROM tracks WHERE freeze_media_id=?)");
        refs.bind(1, id); refs.bind(2, id); refs.executeStep();
        if (refs.getColumn(0).getInt64() != 0) { error = "media is still referenced"; return false; }
        SQLite::Statement q(c.db, "DELETE FROM media_files WHERE id=?"); q.bind(1, id); q.exec(); return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
bool unlinkInverse(OpContext& c, const Payload& p, Payload& inverse, std::string& error) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        if (!noEmbedded(c.db, id, error)) return false;
        const auto row = mediaRow(c.db, id); validateRow(row);
        inverse = {{"id", id}, {"row", row}}; return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
bool relinkApply(OpContext& c, const Payload& p, std::string& error) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        if (!noEmbedded(c.db, id, error)) return false;
        const auto old = mediaRow(c.db, id);
        if (p.at("hash") != old.at("hash_blake3")) { error = "relink hash differs from media identity"; return false; }
        const auto& paths = p.at("paths");
        if (!paths.is_object() || paths.size() != 3 || !paths.contains("missing")) throw std::runtime_error("invalid captured paths");
        const auto missing = paths.at("missing").get<std::int64_t>();
        if (missing != 0 && missing != 1) throw std::runtime_error("invalid missing flag");
        SQLite::Statement q(c.db, "UPDATE media_files SET rel_path=?,abs_path_hint=?,missing=? WHERE id=?");
        int index = 1;
        for (const auto* key : {"rel_path", "abs_path_hint"}) {
            if (paths.at(key).is_null()) q.bind(index); else q.bind(index, paths.at(key).get<std::string>());
            ++index;
        }
        q.bind(3, missing); q.bind(4, id); q.exec(); return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
bool relinkInverse(OpContext& c, const Payload& p, Payload& inverse, std::string& error) {
    try {
        const auto row = mediaRow(c.db, p.at("id").get<std::int64_t>());
        inverse = {{"id", p.at("id")}, {"hash", row.at("hash_blake3")},
            {"paths", {{"rel_path", row.at("rel_path")}, {"abs_path_hint", row.at("abs_path_hint")}, {"missing", row.at("missing")}}}};
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
MediaResult prepareImport(Store& store, const fs::path& path, std::int64_t id, std::int64_t time, OpRequest& request,
                          audio::DecodeCache* cache) {return prepareImport(store,path,id,time,request,cache,{});}
MediaResult prepareImport(Store& store, const fs::path& path, std::int64_t id, std::int64_t time, OpRequest& request,
                          audio::DecodeCache* cache,std::stop_token stop) {return prepareImport(store,path,id,time,request,cache,stop,false);}
namespace {
// SC-390: why a file cannot be imported, in plain words and by its name, never the engine's words after its
// full path (a decoder's error number, "unsupported audio dimensions", "cannot hash" for a folder).
std::string plainly(const std::string& name, audio::DecodeProblem problem) {
    const auto quoted = "\u201c" + name + "\u201d";
    switch (problem) {
    case audio::DecodeProblem::Unreadable:
        return quoted + " could not be read: it is a folder, it is gone, or another program holds it.";
    case audio::DecodeProblem::UnknownFormat:
        return quoted + " is not an audio file ADI reads (WAV, AIFF, FLAC, MP3, Ogg Vorbis, AAC or M4A).";
    case audio::DecodeProblem::Corrupt:
        return quoted + " is damaged or cut short: its audio does not decode.";
    case audio::DecodeProblem::Unsupported:
        return quoted + " has a sample rate or channel count ADI cannot play.";
    case audio::DecodeProblem::NoSpace:
        return quoted + " is too large for the decoding cache: free disk space, or raise the cache's limit in Settings.";
    case audio::DecodeProblem::CacheWrite:
        return quoted + " could not be prepared: the decoding cache's folder cannot be written.";
    case audio::DecodeProblem::CodecUnavailable:
        return quoted + " needs a codec this computer cannot use.";
    case audio::DecodeProblem::NoAudio:
        return quoted + " holds no audio.";
    case audio::DecodeProblem::Cancelled:
        return "Cancelled.";
    case audio::DecodeProblem::AudioThread:
        break;
    }
    return quoted + " could not be imported.";
}
} // namespace
MediaResult prepareImport(Store& store, const fs::path& path, std::int64_t id, std::int64_t time, OpRequest& request,
                          audio::DecodeCache* cache,std::stop_token stop,bool headerOnly,const HashResult* privateHash) {
    if(audio::onAudioThread)return {};
    request = {};
    const auto name = pathUtf8(path.filename());
    try {
        // Capture only reads the media rows. The eventual journal commit
        // still requires a writable Store.
        const auto source = path.is_absolute() ? path : projectFolder(store) / path;
        if(stop.stop_requested())throw std::runtime_error("media import cancelled");
        const auto hash = privateHash ? *privateHash : blake3File(source,stop);
        if (!hash)
            return {false, stop.stop_requested() ? std::string("Cancelled.") : plainly(name, audio::DecodeProblem::Unreadable)};
        Payload row = Payload::object(); for (const auto* key : columns) row[key] = nullptr;
        row["format"]="";
        const auto info=captureAudio(source,row,cache,stop,headerOnly);
        // SC-387: a file of more than two channels (5.1, a multitrack recording) is refused in plain words, not
        // imported to play its first two channels without a word.
        if (info && info->channels > 2)
            return {false, pathUtf8(source.filename()) + " has " + std::to_string(info->channels) +
                               " channels: ADI plays mono and stereo files. Split it into mono or stereo files to "
                               "import it."};
        const auto verified = privateHash ? *privateHash : blake3File(source,stop);
        if(stop.stop_requested())throw std::runtime_error("media import cancelled");
        if (!verified || hash.hex!=verified.hex) return {false,"\u201c" + name + "\u201d changed while it was read: drop it again."};
        SQLite::Statement existing(store.db(), "SELECT id FROM media_files WHERE hash_blake3=?"); existing.bind(1, hash.hex);
        if (existing.executeStep()) {
            const auto found = existing.getColumn(0).getInt64(); std::string error;
            if (!noEmbedded(store.db(), found, error)) return {false, error};
            const auto old=mediaRow(store.db(),found);
            if (old.at("missing")!=0 || resolveMedia(projectFolder(store),old,error).empty()) {
                request.opType="media.relink";
                request.payload={{"id",found},{"hash",hash.hex},{"paths",capturedPaths(store,source)}};
            }
            return {true, {}, found, true, info};
        }
        row.update(capturedPaths(store, source)); row["hash_blake3"] = hash.hex;
        row["orig_name"] = pathUtf8(source.filename());
        const auto size = fs::file_size(source);
        if (size > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max())) return {false, "media size exceeds signed 64-bit range"};
        row["size_bytes"] = static_cast<std::int64_t>(size); row["imported_utc"] = time;
        request.opType = "media.import"; request.payload = {{"id", id}, {"row", row}};
        return {true, {}, id, false, info};
    } catch (const audio::DecodeError& e) {
        return {false, plainly(name, e.problem())};
    } catch (const std::exception& e) {
        const std::string what = e.what();
        if (what == "unsupported audio dimensions")
            return {false, plainly(name, audio::DecodeProblem::Unsupported)};
        if (what == "media import cancelled")
            return {false, "Cancelled."};
        if (what == "media changed during import capture")
            return {false, "\u201c" + name + "\u201d changed while it was read: drop it again."};
        return {false, what};
    }
}
MediaResult importMedia(Store& store, const fs::path& path, std::int64_t id, std::int64_t time, Actor actor) {
    if (audio::onAudioThread) return {};
    if (store.readOnly()) return {false, "project is read-only"};
    OpRequest request;
    auto prepared=prepareImport(store,path,id,time,request);
    if (!prepared.ok || request.opType.empty()) return prepared;
    request.actor=actor;
    const auto result=OpJournal(store).commit(request);
    prepared.ok=result.ok;prepared.error=result.error;
    return prepared;
}
MediaResult relinkMedia(Store& store, std::int64_t id, const fs::path& path, Actor actor) {
    if(audio::onAudioThread)return {};
    try {
        const RelinkTarget target{id,path};
        return relinkMediaBatch(store,{&target,1},actor);
    } catch(const std::exception& error) {return {false,error.what()};}
}
MediaResult relinkMediaBatch(Store& store, std::span<const RelinkTarget> targets, Actor actor) {
    if(audio::onAudioThread)return {};
    try {
        if(store.readOnly())return {false,"project is read-only"};
        if(targets.empty())return {false,"no media selected for relink"};
        const auto folder=projectFolder(store);
        std::set<std::int64_t> ids;
        std::vector<OpRequest> requests;requests.reserve(targets.size());
        for(const auto& target:targets) {
            if(!ids.insert(target.mediaId).second)return {false,"duplicate media id in relink selection"};
            std::string error;
            if(!noEmbedded(store.db(),target.mediaId,error))return {false,error};
            const auto row=mediaRow(store.db(),target.mediaId);
            // Resolve the selected alias before hashing and capture that
            // canonical spelling. External files are not locked by capture.
            const auto source=fs::weakly_canonical(target.path.is_absolute()?target.path:folder/target.path);
            const auto hash=blake3File(source);
            if(!hash || hash.hex!=row.at("hash_blake3").get<std::string>())
                return {false,"hash mismatch or unreadable file: "+pathUtf8(source)};
            OpRequest request;request.opType="media.relink";request.actor=actor;
            request.payload={{"id",target.mediaId},{"hash",hash.hex},{"paths",capturedPaths(store,source)}};
            requests.push_back(std::move(request));
        }
        const auto result=OpJournal(store).commit(requests);
        return {result.ok,result.error,targets.size()==1?targets.front().mediaId:0};
    } catch (const std::exception& e) { return {false, e.what()}; }
}
} // namespace adi::media
