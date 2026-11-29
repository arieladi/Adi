// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/media/song_trash.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/retirement_ledger.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string_view>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace adi::media {
namespace {
namespace fs = std::filesystem;
using namespace std::chrono;

constexpr std::string_view kEntryPrefix = ".adi-media-";
constexpr std::string_view kFormat = "ADI media retirement 1";
constexpr char kRecord[] = "record";
constexpr char kAudio[] = "audio";
constexpr auto kRecordBytes = 32768;

bool normalComponent(const fs::path& component) {
    if (component.empty() || component == "." || component == ".." || component.has_root_path() ||
        component.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
        return false;
#if defined(_WIN32)
    // Neither an alternate data stream nor a Win32 name changed by normalization.
    const auto& name = component.native();
    if (name.find(L':') != std::wstring::npos || name.back() == L'.' || name.back() == L' ')
        return false;
#endif
    return true;
}

bool relativeFile(const fs::path& path) {
    return !path.empty() && !path.has_root_path() &&
           std::all_of(path.begin(), path.end(), normalComponent);
}

bool verifiedDigest(std::string_view digest) {
    return digest.size() == 64 && std::ranges::all_of(digest, [](char digit) {
        return (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f');
    });
}

std::string asUtf8(const fs::path& path) {
    const auto utf8 = path.generic_u8string();
    return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
}

void requireDirectory(const fs::path& path) {
    if (!fs::is_directory(fs::symlink_status(path)) || fs::canonical(path) != path)
        throw std::runtime_error("unsafe directory for song trash: " + asUtf8(path));
}

struct Location {
    fs::path root;
    fs::path folder;
};

Location locate(const fs::path& songRoot, const fs::path& folderName) {
    if (!normalComponent(folderName) || folderName != folderName.filename())
        throw std::runtime_error("song trash must be a single directory name");
    auto root = fs::canonical(songRoot);
    requireDirectory(root);
    auto folder = root / folderName;
    if (fs::exists(fs::symlink_status(folder))) requireDirectory(folder);
    return {std::move(root), std::move(folder)};
}

void requireSourceParent(const Location& location, const fs::path& relative) {
    auto parent = location.root;
    for (const auto& component : relative.parent_path()) {
        parent /= component;
        requireDirectory(parent);
        if (parent == location.folder)
            throw std::runtime_error("audio is already in the song trash");
    }
}

std::string entryPrefix(const OwnedMediaRetirement& source, sys_seconds movedAt) {
    return std::string{kEntryPrefix} + std::to_string(movedAt.time_since_epoch().count()) +
           "-" + source.blake3 + "-";
}

void syncDirectory(const fs::path& path) {
    if (const auto error = detail::syncTrashDirectory(path))
        throw fs::filesystem_error("sync song trash directory", path, error);
}

void checkDirectoryBarrier(const fs::path& path, const detail::TrashDirectoryFault& fault,
                           detail::TrashDirectoryPhase phase) {
    if (fault)
        if (const auto error = fault(path, phase))
            throw fs::filesystem_error("sync song trash directory", path, error);
    syncDirectory(path);
}

FileRevision writeRecord(const fs::path& directory, const OwnedMediaRetirement& source, sys_seconds now) {
    const auto utf8 = asUtf8(source.relativePath);
    if (utf8.size() > static_cast<std::size_t>(kRecordBytes / 2))
        throw std::runtime_error("song trash source path exceeds its record limit");
    const auto stage = directory / "record.part";
    {
        std::ofstream out(stage, std::ios::binary);
        out << kFormat << '\n' << now.time_since_epoch().count() << '\n' << source.blake3 << '\n' << utf8;
        out.close();
        if (!out) throw std::runtime_error("cannot write song trash record");
    }
    const auto record = directory / kRecord;
    const auto result = publishFile(stage, record, {}, PublishPolicy::AtomicOnly);
    if (result.status != PublishStatus::published || !result.durabilityConfirmed)
        throw std::runtime_error("cannot publish song trash record: " +
                                 (result.error.empty() ? result.warning : result.error));
    std::error_code error;
    const auto revision = readFileRevision(record, error);
    if (!revision || revision->identity != result.identity)
        throw std::runtime_error("song trash record changed after publication");
    return *revision;
}

struct ParsedEntry {
    SongTrashEntry publicEntry;
    FileRevision recordRevision;
    FileRevision payloadRevision;
};

std::optional<ParsedEntry> readEntry(const fs::path& directory) {
    if (!fs::is_directory(fs::symlink_status(directory)) ||
        !asUtf8(directory.filename()).starts_with(kEntryPrefix))
        return {};
    requireDirectory(directory);
    std::error_code error;
    const auto record = directory / kRecord;
    const auto recordRevision = readFileRevision(record, error);
    if (!recordRevision || recordRevision->size > kRecordBytes) return {};
    std::array<char, kRecordBytes> bytes{};
    std::ifstream in(record, std::ios::binary);
    const auto count = static_cast<std::streamsize>(recordRevision->size);
    if (!in.read(bytes.data(), count) || in.peek() != std::char_traits<char>::eof() ||
        readFileRevision(record, error) != recordRevision)
        return {};

    std::string_view tail(bytes.data(), static_cast<std::size_t>(count));
    const auto next = [&tail] {
        const auto ending = tail.find('\n');
        if (ending == std::string_view::npos) return std::string_view{};
        const auto line = tail.substr(0, ending);
        tail.remove_prefix(ending + 1);
        return line;
    };
    if (next() != kFormat) return {};
    const auto moved = next();
    const auto digest = next();
    if (moved.empty() || !verifiedDigest(digest) || tail.empty()) return {};
    seconds::rep epoch = 0;
    const auto parsed = std::from_chars(moved.data(), moved.data() + moved.size(), epoch);
    if (parsed.ec != std::errc{} || parsed.ptr != moved.data() + moved.size()) return {};
    OwnedMediaRetirement source{fs::path(std::u8string(tail.begin(), tail.end())), std::string{digest}};
    if (!relativeFile(source.relativePath)) return {};
    const sys_seconds movedAt{seconds{epoch}};
    const auto name = asUtf8(directory.filename());
    const auto prefix = entryPrefix(source, movedAt);
    if (!name.starts_with(prefix) || name.size() == prefix.size()) return {};
    unsigned ordinal = 0;
    const auto suffix = std::string_view{name}.substr(prefix.size());
    const auto index = std::from_chars(suffix.data(), suffix.data() + suffix.size(), ordinal);
    if (index.ec != std::errc{} || index.ptr != suffix.data() + suffix.size() ||
        ordinal >= 1024 || suffix != std::to_string(ordinal))
        return {};
    const auto data = directory / kAudio;
    const auto revision = readFileRevision(data, error);
    if (!revision || readFileRevision(record, error) != recordRevision) return {};
    return ParsedEntry{{std::move(source), data, movedAt, revision->size}, *recordRevision, *revision};
}

template <typename Visit>
void visitEntries(const Location& location, const Visit& visit) {
    if (!fs::exists(fs::symlink_status(location.folder))) return;
    for (const auto& entry : fs::directory_iterator(location.folder))
        if (const auto parsed = readEntry(entry.path()))
            visit(*parsed);
}

template <typename Visible>
SongTrashListing listEntries(const Location& location, const Visible& visible) {
    SongTrashListing listing;
    visitEntries(location, [&](const ParsedEntry& parsed) {
        if (!visible(parsed)) return;
        const auto& entry = parsed.publicEntry;
        if (entry.sizeBytes > std::numeric_limits<std::uint64_t>::max() - listing.totalBytes)
            throw std::runtime_error("song trash byte total overflow");
        listing.totalBytes += entry.sizeBytes;
        listing.entries.push_back(entry);
    });
    std::ranges::sort(listing.entries, [](const SongTrashEntry& left, const SongTrashEntry& right) {
        if (left.movedAt != right.movedAt) return left.movedAt < right.movedAt;
        return left.storedPath < right.storedPath;
    });
    return listing;
}

bool expired(const SongTrashEntry& entry, days minimumAge, sys_seconds now) {
    if (now < entry.movedAt) return false;
    const auto elapsed = static_cast<std::uint64_t>(now.time_since_epoch().count()) -
                         static_cast<std::uint64_t>(entry.movedAt.time_since_epoch().count());
    return elapsed / (24u * 60u * 60u) >= static_cast<std::uint64_t>(minimumAge.count());
}

void cleanEntryRecord(const fs::path& entry, const FileRevision& expected) noexcept {
    try {
        requireDirectory(entry.parent_path());
        requireDirectory(entry);
        std::error_code ignored;
        if (readFileRevision(entry / kRecord, ignored) != expected) return;
        if (fs::remove(entry / kRecord, ignored))
            fs::remove(entry, ignored);
    } catch (const std::exception&) {
        // An interrupted or changed entry remains inspectable. Do not follow
        // path substitutions and never recursively remove a directory.
    }
}

SongTrashRemoval removeEntries(SQLite::Database& db, const MediaRetirementLedger& ledger,
                               const fs::path& root, const fs::path& folderName,
                               const MediaProtectionCheck& protection,
                               std::optional<days> minimumAge, sys_seconds now,
                               const detail::TrashDirectoryFault& fault = {}) {
    SongTrashRemoval result;
    if (audio::onAudioThread) return result;
    auto* handle = db.getHandle();
    if (sqlite3_get_autocommit(handle) == 0 || sqlite3_txn_state(handle, nullptr) != SQLITE_TXN_NONE ||
        sqlite3_db_readonly(handle, "main") != 0) {
        result.errors.emplace_back("song trash removal requires an idle writable project");
        return result;
    }
    if (!protection) {
        result.errors.emplace_back("song media protection is unavailable");
        return result;
    }
    try {
        const auto location = locate(root, folderName);
        if (fs::canonical(projectFolder(db)) != location.root)
            throw std::runtime_error("song trash belongs to a different project folder");
        const auto moved = ledger.load(db).acknowledged;
        std::vector<ParsedEntry> entries;
        visitEntries(location, [&](const ParsedEntry& parsed) { entries.push_back(parsed); });
        for (const auto& parsed : entries) {
            const auto& entry = parsed.publicEntry;
            if (minimumAge && !expired(entry, *minimumAge, now)) continue;
            try {
                std::error_code fsError;
                const auto revision = readFileRevision(entry.storedPath, fsError);
                if (!revision)
                    throw fs::filesystem_error("read vault payload revision", entry.storedPath, fsError);
                const MediaRetirementMoveReceipt receipt{
                    entry.source, entry.storedPath.lexically_relative(location.root), *revision};
                if (std::ranges::find(moved, receipt) == moved.end()) {
                    ++result.retainedCount;
                    continue;
                }
                const auto digest = blake3FileWithRevision(entry.storedPath, {});
                if (!digest.hash || digest.revision != revision || digest.hash.hex != entry.source.blake3)
                    throw std::runtime_error("song trash audio changed: " + asUtf8(entry.storedPath));
                SQLite::Transaction remove(db, SQLite::TransactionBehavior::IMMEDIATE);
                const auto current = ledger.load(db).acknowledged;
                if (std::ranges::find(current, receipt) == current.end()) {
                    ++result.retainedCount;
                    continue;
                }
                const auto directory = entry.storedPath.parent_path();
                checkDirectoryBarrier(location.folder, fault, detail::TrashDirectoryPhase::beforeRemove);
                checkDirectoryBarrier(directory, fault, detail::TrashDirectoryPhase::beforeRemove);
                auto lease = ProjectFileLease::openExclusive(entry.storedPath, fsError);
                if (!lease)
                    throw fs::filesystem_error("hold vault payload for removal", entry.storedPath, fsError);
                auto lastProtection = MediaProtection::clear;
                if (!lease->removeExclusive(receipt.storedRevision, fsError, [&]() -> std::error_code {
                    lastProtection = protection(entry.source, entry.storedPath);
                    if (lastProtection != MediaProtection::clear)
                        return std::make_error_code(std::errc::operation_canceled);
                    requireDirectory(location.folder);
                    requireDirectory(directory);
                    std::error_code recordError;
                    if (readFileRevision(directory / kRecord, recordError) != parsed.recordRevision)
                        return std::make_error_code(std::errc::state_not_recoverable);
                    return {};
                })) {
                    if (lastProtection != MediaProtection::clear) {
                        ++result.retainedCount;
                        continue;
                    }
                    throw fs::filesystem_error("remove changed or unavailable vault payload", entry.storedPath, fsError);
                }
                ++result.removedCount;
                result.removedBytes += receipt.storedRevision.size;
                checkDirectoryBarrier(directory, fault, detail::TrashDirectoryPhase::afterRemove);
                if (!ledger.forgetRemovedMove(db, receipt))
                    throw std::runtime_error("vault move acknowledgement changed during removal");
                remove.commit();
                cleanEntryRecord(directory, parsed.recordRevision);
                syncDirectory(location.folder);
            } catch (const std::exception& error) {
                result.errors.emplace_back(error.what());
                std::error_code statusError;
                if (fs::exists(fs::symlink_status(entry.storedPath, statusError))) ++result.retainedCount;
            }
        }
    } catch (const std::exception& error) {
        result.errors.emplace_back(error.what());
    }
    return result;
}

} // namespace

std::error_code detail::syncTrashDirectory(const fs::path& path) noexcept {
    if (audio::onAudioThread) return std::make_error_code(std::errc::operation_not_permitted);
#if defined(_WIN32)
    // MS-FSA Appendix A note 80. Some other filesystems report successful
    // directory flushes without persisting directory metadata.
    std::array<wchar_t, 32768> volume{};
    if (!GetVolumePathNameW(path.c_str(), volume.data(), static_cast<DWORD>(volume.size())))
        return {static_cast<int>(GetLastError()), std::system_category()};
    const auto drive = GetDriveTypeW(volume.data());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE)
        return std::make_error_code(std::errc::operation_not_supported);
    std::array<wchar_t, 32> format{};
    if (!GetVolumeInformationW(volume.data(), nullptr, 0, nullptr, nullptr, nullptr,
                               format.data(), static_cast<DWORD>(format.size())))
        return {static_cast<int>(GetLastError()), std::system_category()};
    if (std::wstring_view(format.data()) != L"NTFS")
        return std::make_error_code(std::errc::operation_not_supported);
#endif
    return syncPublishedDirectory(path);
}

TrashMoveResult detail::moveToSongTrashWithFault(const fs::path& root, const fs::path& folderName,
                                               const OwnedMediaRetirement& source,
                                               const FileRevision& expectedSource,
                                               const MediaProtectionCheck& protection, sys_seconds now,
                                               const TrashDirectoryFault& fault) {
    if (audio::onAudioThread) return {};
    if (!protection) return {TrashMoveStatus::retained, {}};
    fs::path entry;
    std::optional<FileRevision> recordRevision;
    bool moved = false;
    try {
        if (!relativeFile(source.relativePath) || !verifiedDigest(source.blake3))
            return {TrashMoveStatus::failed, "invalid verified song media reference"};
        const auto location = locate(root, folderName);
        requireSourceParent(location, source.relativePath);
        const auto path = location.root / source.relativePath;
        const auto verified = blake3FileWithRevision(path, {});
        if (!verified.hash || verified.hash.hex != source.blake3 || verified.revision != expectedSource)
            return {TrashMoveStatus::failed, "song media changed before retirement: " + asUtf8(path)};
        if (fs::create_directory(location.folder)) syncDirectory(location.root);
        requireDirectory(location.folder);
        const auto prefix = entryPrefix(source, now);
        for (unsigned ordinal = 0; ordinal < 1024; ++ordinal) {
            auto target = location.folder / (prefix + std::to_string(ordinal));
            if (fs::create_directory(target)) {
                entry = std::move(target);
                break;
            }
        }
        if (entry.empty())
            return {TrashMoveStatus::failed, "no available song trash entry"};
        recordRevision = writeRecord(entry, source, now);
        checkDirectoryBarrier(path.parent_path(), fault, TrashDirectoryPhase::beforeMove);
        checkDirectoryBarrier(location.root, fault, TrashDirectoryPhase::beforeMove);
        checkDirectoryBarrier(location.folder, fault, TrashDirectoryPhase::beforeMove);
        checkDirectoryBarrier(entry, fault, TrashDirectoryPhase::beforeMove);
        if (protection(source, path) != MediaProtection::clear) {
            cleanEntryRecord(entry, *recordRevision);
            return {TrashMoveStatus::retained, {}};
        }
        requireSourceParent(location, source.relativePath);
        requireDirectory(location.folder);
        requireDirectory(entry);
        std::error_code error;
        if (readFileRevision(entry / kRecord, error) != recordRevision)
            throw std::runtime_error("song trash record changed before retirement");
        if (readFileRevision(path, error) != expectedSource)
            throw std::runtime_error("song media changed during retirement: " + asUtf8(path));
        PublishHooks publication;
        publication.expectedSource = expectedSource;
        const auto published = publishFile(path, entry / kAudio, publication, PublishPolicy::AtomicOnly);
        if (published.status != PublishStatus::published)
            throw std::runtime_error("cannot move audio to song trash: " + published.error);
        moved = true;
        if (published.identity != expectedSource.identity || !published.durabilityConfirmed)
            throw std::runtime_error("could not confirm the song trash publication: " + published.warning);
        checkDirectoryBarrier(path.parent_path(), fault, TrashDirectoryPhase::afterMove);
        return {TrashMoveStatus::moved, {}};
    } catch (const std::exception& error) {
        if (recordRevision && !moved) cleanEntryRecord(entry, *recordRevision);
        return {moved ? TrashMoveStatus::moved : TrashMoveStatus::failed, error.what()};
    }
}

TrashMoveResult moveToSongTrash(const fs::path& root, const fs::path& folderName,
                               const OwnedMediaRetirement& source, const FileRevision& expectedSource,
                               const MediaProtectionCheck& protection, sys_seconds now) {
    return detail::moveToSongTrashWithFault(root, folderName, source, expectedSource, protection, now, {});
}

SongTrashListing detail::listSongTrashForRecovery(const fs::path& root, const fs::path& folderName) {
    if (audio::onAudioThread) return {};
    try {
        return listEntries(locate(root, folderName), [](const ParsedEntry&) { return true; });
    } catch (const std::exception& error) {
        return {{}, 0, error.what()};
    }
}

SongTrashListing listSongTrash(SQLite::Database& db, const MediaRetirementLedger& ledger,
                               const fs::path& root, const fs::path& folderName) {
    if (audio::onAudioThread) return {};
    try {
        if (sqlite3_txn_state(db.getHandle(), "main") == SQLITE_TXN_WRITE)
            throw std::runtime_error("song trash display requires a committed project view");
        const auto location = locate(root, folderName);
        if (fs::canonical(projectFolder(db)) != location.root)
            throw std::runtime_error("song trash belongs to a different project folder");
        const auto state = ledger.load(db);
        std::map<fs::path, const MediaRetirementMoveReceipt*> acknowledgedByPath;
        for (const auto& receipt : state.acknowledged)
            acknowledgedByPath.emplace(receipt.storedRelativePath, &receipt);
        return listEntries(location, [&](const ParsedEntry& parsed) {
            const auto& entry = parsed.publicEntry;
            const auto found = acknowledgedByPath.find(entry.storedPath.lexically_relative(location.root));
            return found != acknowledgedByPath.end() && found->second->source == entry.source &&
                   found->second->storedRevision == parsed.payloadRevision;
        });
    } catch (const std::exception& error) {
        return {{}, 0, error.what()};
    }
}

SongTrashRemoval emptySongTrash(SQLite::Database& db, const MediaRetirementLedger& ledger,
                               const fs::path& root, const fs::path& folderName,
                               const MediaProtectionCheck& protection) {
    return removeEntries(db, ledger, root, folderName, protection, {}, {});
}

SongTrashRemoval detail::emptySongTrashWithFault(SQLite::Database& db, const MediaRetirementLedger& ledger,
                                               const fs::path& root, const fs::path& folderName,
                                               const MediaProtectionCheck& protection,
                                               const TrashDirectoryFault& fault) {
    return removeEntries(db, ledger, root, folderName, protection, {}, {}, fault);
}

SongTrashRemoval purgeSongTrash(SQLite::Database& db, const MediaRetirementLedger& ledger,
                               const fs::path& root, const fs::path& folderName,
                               const MediaProtectionCheck& protection, days minimumAge, sys_seconds now) {
    if (minimumAge <= days::zero()) return {};
    return removeEntries(db, ledger, root, folderName, protection, minimumAge, now);
}

} // namespace adi::media
