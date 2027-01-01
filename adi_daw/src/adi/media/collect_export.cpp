// SPDX-License-Identifier: GPL-3.0-or-later
#include "collect_export.hpp"
#include "media_ops.hpp"
#include "blake3.hpp"
#include "zip_writer.hpp"
#include "publish_file.hpp"
#include "published_rollback.hpp"
#include "adi/store.hpp"
#include "adi/rack_auto_select.hpp"
#include "adi/check.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <SQLiteCpp/Backup.h>
#include <sqlite3.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <set>
#include <stdexcept>
#include <algorithm>
#include <utility>
namespace adi::media {
namespace fs = std::filesystem;
namespace {
std::string_view portableExtension(std::string_view name) noexcept {
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= name.size())
        return {};
    const auto ext = name.substr(dot);
    if (ext.size() > 12)
        return {};
    for (std::size_t i = 1; i < ext.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(ext[i]);
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
            return {};
    }
    return ext;
}
std::string truncateUtf8Bytes(std::string_view text, std::size_t limit) {
    if (text.size() <= limit)
        return std::string(text);
    std::size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u)
        --end;
    return std::string(text.substr(0, end));
}
}
std::string detail::portableFilename(std::string name, std::string_view fallback) {
    for (char& c : name) if (static_cast<unsigned char>(c) < 32 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) c = '_';
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    if (name.empty()) name = fallback;
    auto stem = name.substr(0, name.find('.'));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (char& c : stem) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$" ||
        (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' && stem[3] <= '9')) name.insert(name.begin(), '_');
    constexpr std::size_t maxBytes = 180;
    if (name.size() > maxBytes) {
        const auto ext = portableExtension(name);
        auto trimmed = truncateUtf8Bytes(name, maxBytes - ext.size());
        while (!trimmed.empty() && (trimmed.back() == '.' || trimmed.back() == ' ')) trimmed.pop_back();
        if (trimmed.empty()) return std::string(fallback);
        trimmed += ext;
        // Trimming can expose a reserved stem (for example CON followed
        // by a run of spaces). The shortened name is now within the limit.
        return portableFilename(std::move(trimmed), fallback);
    }
    return name;
}
namespace {
struct ArchiveCancelled {};

void advanceArchive(const ArchiveControl& control, ArchiveProgress progress) {
    if (control.stop.stop_requested()) throw ArchiveCancelled{};
    if (control.progress) control.progress(progress);
    // A caller may request cancellation from its own progress handler.
    if (control.stop.stop_requested()) throw ArchiveCancelled{};
}

struct Stage {
    fs::path path;
    explicit Stage(const fs::path& parent) {
        static std::atomic<unsigned long long> serial{0};
        const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned i = 0; i < 128; ++i) {
            const auto next = parent / (".adi-media-" + std::to_string(tick) + "-" + std::to_string(serial.fetch_add(1)));
            std::error_code ec;
            if (fs::create_directory(next, ec)) { path = next; return; }
            if (ec && ec != std::errc::file_exists) throw fs::filesystem_error("create staging directory", next, ec);
        }
        throw std::runtime_error("cannot reserve staging directory");
    }
    ~Stage() { std::error_code ec; fs::remove_all(path, ec); }
};
std::string safeName(const std::string& original, std::int64_t id) {
    const auto ext = portableExtension(original);
    return detail::portableFilename(original, "media-" + std::to_string(id) + (ext.empty() ? std::string(".bin") : std::string(ext)));
}
void audioDirectory(const fs::path& folder) {
    const auto audio = folder / "audio";
    std::error_code ec;
    const auto status = fs::symlink_status(audio, ec);
    if (fs::is_symlink(status)) throw std::runtime_error("audio/ must not be a symlink");
    if (ec && ec != std::errc::no_such_file_or_directory) throw fs::filesystem_error("inspect audio", audio, ec);
    fs::create_directory(audio);
}
fs::path publish(const fs::path& staged, const fs::path& folder, const std::string& original,
                 std::int64_t id, const std::string& expectedHash, detail::PublishedRollback& owned) {
    const auto name = safeName(original, id);
    PublishHooks hooks;
    hooks.digest = expectedHash;
    for (unsigned i = 0; i < 10000; ++i) {
        const auto target = folder / "audio" / pathFromUtf8(i == 0 ? name : std::to_string(id) + "-" + std::to_string(i) + "-" + name);
        owned.files.push_back({target,{},{}});
        const auto result = publishFile(staged, target, hooks, PublishPolicy::VerifiedCopyFallback);
        if (result.status == PublishStatus::published) {
            owned.files.back().identity = result.identity;
            owned.files.back().digest = result.digest;
            return target;
        }
        owned.files.pop_back();
        if (result.status != PublishStatus::exists) throw std::runtime_error("publish media: " + pathUtf8(target) + ": " + result.error);
    }
    throw std::runtime_error("too many filename collisions for " + original);
}
void verify(const fs::path& path, const std::string& expected) {
    const auto hash = blake3File(path);
    if (!hash || hash.hex != expected) throw std::runtime_error("hash mismatch or unreadable media: " + pathUtf8(path));
}
void relocate(SQLite::Database& db, std::int64_t id, const fs::path& folder, const fs::path& path) {
    SQLite::Statement q(db, "UPDATE media_files SET embedded=0,rel_path=?,abs_path_hint=NULL,missing=0 WHERE id=?");
    q.bind(1, pathUtf8(path.lexically_relative(folder))); q.bind(2, id); q.exec();
}
std::vector<std::int64_t> embeddedIds(SQLite::Database& db) {
    SQLite::Statement q(db, "SELECT id FROM media_files m WHERE embedded<>0 OR EXISTS(SELECT 1 FROM media_blobs WHERE media_id=m.id) ORDER BY id");
    std::vector<std::int64_t> ids;
    while (q.executeStep()) ids.push_back(q.getColumn(0).getInt64());
    return ids;
}
void streamChunks(SQLite::Database& db, std::int64_t id, const fs::path& target) {
    std::ofstream out(target, std::ios::binary);
    if (!out) throw std::runtime_error("cannot write " + pathUtf8(target));
    SQLite::Statement chunks(db, "SELECT chunk_index,length(data) FROM media_blobs WHERE media_id=? ORDER BY chunk_index");
    chunks.bind(1, id); std::int64_t expectedIndex = 0;
    while (chunks.executeStep()) {
        const auto index = chunks.getColumn(0).getInt64();
        if (index != expectedIndex++) throw std::runtime_error("non-contiguous media chunks: " + pathUtf8(target));
        const auto length = chunks.getColumn(1).getInt64();
        for (std::int64_t pos = 0; pos < length;) {
            const auto count = std::min<std::int64_t>(65536, length - pos);
            SQLite::Statement piece(db, "SELECT substr(data,?,?) FROM media_blobs WHERE media_id=? AND chunk_index=?");
            piece.bind(1, pos + 1); piece.bind(2, count); piece.bind(3, id); piece.bind(4, index);
            if (!piece.executeStep() || piece.getColumn(0).getBytes() != count) throw std::runtime_error("truncated media chunk");
            out.write(static_cast<const char*>(piece.getColumn(0).getBlob()), static_cast<std::streamsize>(count));
            if (!out) throw std::runtime_error("write failed: " + pathUtf8(target));
            pos += count;
        }
    }
    out.close(); if (!out) throw std::runtime_error("close failed: " + pathUtf8(target));
}
}
FileResult extractMedia(Store& store) {
    detail::PublishedRollback published;
    try {
        if (store.readOnly()) return {false, "project is read-only"};
        if (store.projectFileMoved()) return {false, kProjectMoved};
        SQLite::Transaction transaction(store.db());
        const auto ids = embeddedIds(store.db());
        if (ids.empty()) { transaction.commit(); return {true, {}}; }
        if (store.projectFileMoved()) throw std::runtime_error(kProjectMoved);
        const auto folder = projectFolder(store); audioDirectory(folder);
        Stage stage(folder / "audio");
        for (const auto id : ids) {
            const auto row = mediaRow(store.db(), id);
            const auto name = row.at("orig_name").get<std::string>();
            const auto staged = stage.path / pathFromUtf8(safeName(name, id));
            streamChunks(store.db(), id, staged);
            const auto expectedHash = row.at("hash_blake3").get<std::string>();
            verify(staged, expectedHash);
            const auto target = publish(staged, folder, name, id, expectedHash, published);
            relocate(store.db(), id, folder, target);
            SQLite::Statement erase(store.db(), "DELETE FROM media_blobs WHERE media_id=?"); erase.bind(1, id); erase.exec();
        }
        if (store.projectFileMoved()) throw std::runtime_error(kProjectMoved);
        transaction.commit(); published.committed = true; return {true, {}};
    } catch (const std::exception& e) { return {false, e.what(),published.rollback()}; }
}
FileResult collectExport(const fs::path& input, const fs::path& output,
                         const ArchiveControl& control, bool keepUndoHistory, const RackAutoSelect* switches) {
    try {
        const auto target = fs::absolute(output);
        if (fs::exists(target) || fs::is_symlink(fs::symlink_status(target))) return {false, "output already exists: " + pathUtf8(target)};
        advanceArchive(control, {ArchivePhase::Snapshot});
        StoreError error;
        auto source = Store::open(fs::absolute(input), error, true);
        if (!source || error != StoreError::Ok) return {false, "cannot open source: " + pathUtf8(input) + ": " + toString(error)};
        // Report the source locations before rebasing the private snapshot,
        // where even a local sample would appear to be outside the project.
        const auto outside = mediaUsedInPlace(*source, keepUndoHistory);
        Stage stage(target.parent_path());
        const auto project = stage.path / "project"; fs::create_directory(project);
        const auto filename = input.extension() == ".adi"
            ? detail::portableFilename(pathUtf8(input.filename()), "project.adi")
            : std::string("project.adi");
        const auto copyPath = project / pathFromUtf8(filename);
        const auto policy = keepUndoHistory ? StoreCopyPolicy::shareWithUndo : StoreCopyPolicy::share;
        const auto saved = source->saveCopy(copyPath, StoreFileCollision::Fail, policy, control.stop);
        if (control.stop.stop_requested()) throw ArchiveCancelled{};
        if(!saved.ok)throw std::runtime_error(saved.error);
        source.reset();
        advanceArchive(control, {ArchivePhase::CollectMedia});
        auto copy = Store::open(copyPath, error);
        if (!copy || copy->readOnly()) throw std::runtime_error("cannot open snapshot for relocation");
        // Only the archive's private copy gets the switches frozen by the owner.
        if (switches) switches->write(copy->db());
        const auto extraction = extractMedia(*copy);
        if (!extraction.ok) throw std::runtime_error(extraction.error);
        const auto collected=copy->collectAllAndSave();
        if(!collected.ok)throw std::runtime_error(collected.error);
        audioDirectory(project);
        const auto report = checkProject(*copy, true);
        if (!report.clean()) throw std::runtime_error("collected project failed check: " + report.findings.front().detail);
        if (!copy->close()) throw std::runtime_error("could not fold copied database WAL");
        copy.reset();
        if (fs::exists(pathFromUtf8(pathUtf8(copyPath) + "-wal"))) throw std::runtime_error("copied WAL survived close");
        const auto zipPath = stage.path / "archive.zip";
        advanceArchive(control, {ArchivePhase::WriteArchive});
        ZipWriter zip(zipPath);
        if (!zip.addFile(copyPath, filename)) throw std::runtime_error("cannot archive copied database");
        std::size_t entries = 1;
        advanceArchive(control, {ArchivePhase::WriteArchive, entries});
        for (const auto& entry : fs::directory_iterator(project / "audio")) {
            if (!zip.addFile(entry.path(), "audio/" + pathUtf8(entry.path().filename()))) throw std::runtime_error("cannot archive " + pathUtf8(entry.path()));
            advanceArchive(control, {ArchivePhase::WriteArchive, ++entries});
        }
        if (!zip.finish()) throw std::runtime_error("ZIP finalization failed");
        advanceArchive(control, {ArchivePhase::Publish, entries});
        auto publication = publishFile(zipPath, target, {}, PublishPolicy::AtomicOnly);
        if (publication.status != PublishStatus::published) throw std::runtime_error("publish archive: " + publication.error);
        if (!outside.empty()) {
            if (!publication.warning.empty()) publication.warning += " ";
            publication.warning += "Collected files used in place: ";
            for (const auto& file : outside) {
                if (&file != &outside.front()) publication.warning += ", ";
                publication.warning += file;
            }
        }
        return {true, {}, std::move(publication.warning)};
    } catch (const ArchiveCancelled&) {
        return {false, "collection export cancelled", {}, true};
    } catch (const std::exception& e) { return {false, e.what()}; }
}
} // namespace adi::media
