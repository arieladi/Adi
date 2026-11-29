// SPDX-License-Identifier: GPL-3.0-or-later
#include "collect_export.hpp"
#include "media_ops.hpp"
#include "blake3.hpp"
#include "zip_writer.hpp"
#include "publish_file.hpp"
#include "published_rollback.hpp"
#include "adi/store.hpp"
#include "adi/check.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <SQLiteCpp/Backup.h>
#include <sqlite3.h>
#include <utf8proc.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>
#include <algorithm>
namespace adi::media {
namespace fs = std::filesystem;
std::string detail::portableFilename(std::string name, std::string_view fallback) {
    for (char& c : name) if (static_cast<unsigned char>(c) < 32 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) c = '_';
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    if (name.empty() || name.size() > 180) name = fallback;
    auto stem = name.substr(0, name.find('.'));
    for (char& c : stem) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
        (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' && stem[3] <= '9')) name = "_" + name;
    return name;
}
std::string detail::portableFilenameKey(const fs::path& filename) {
    const auto name = pathUtf8(filename);
    // Reserve aliases on platforms that fold case or normalize filenames.
    utf8proc_uint8_t* data = nullptr;
    const auto flags = static_cast<utf8proc_option_t>(UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_CASEFOLD);
    const auto size = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(name.data()),
                                  static_cast<utf8proc_ssize_t>(name.size()), &data, flags);
    const std::unique_ptr<utf8proc_uint8_t, decltype(&std::free)> owned(data, &std::free);
    return size < 0 ? name : std::string(reinterpret_cast<const char*>(data), static_cast<std::size_t>(size));
}
fs::path detail::portableMediaFilename(const fs::path& source, const std::string& original,
                                       const std::string& hash) {
    auto extension = pathUtf8(source.extension());
    if (extension.empty() || extension.size() > 16 ||
        extension.find_first_not_of(".abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos)
        extension = ".bin";
    return pathFromUtf8(portableFilename(original, "Sample-" + hash.substr(0, 8) + extension));
}
fs::path detail::numberedFilename(const fs::path& filename, unsigned ordinal) {
    if (ordinal == 1) return filename;
    return pathFromUtf8(pathUtf8(filename.stem()) + " (" + std::to_string(ordinal) + ")" +
                        pathUtf8(filename.extension()));
}
detail::MediaNames detail::occupiedMediaNames(const fs::path& directory) {
    MediaNames names;
    for (const auto& item : fs::directory_iterator(directory)) {
        const auto [entry, inserted] = names.try_emplace(portableFilenameKey(item.path().filename()), item.path());
        if (!inserted) entry->second.clear(); // leave an existing ambiguity alone
    }
    return names;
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
    return detail::portableFilename(original, "media-" + std::to_string(id) + ".bin");
}
void audioDirectory(const fs::path& folder) {
    const auto audio = folder / "audio";
    std::error_code ec;
    const auto status = fs::symlink_status(audio, ec);
    if (fs::is_symlink(status)) throw std::runtime_error("audio/ must not be a symlink");
    if (ec && ec != std::errc::no_such_file_or_directory) throw fs::filesystem_error("inspect audio", audio, ec);
    fs::create_directories(audio);
}
fs::path publish(const fs::path& staged, const fs::path& folder, const std::string& original,
                 std::int64_t id, detail::PublishedRollback& owned) {
    const auto name = safeName(original, id);
    for (unsigned i = 0; i < 10000; ++i) {
        const auto target = folder / "audio" / pathFromUtf8(i == 0 ? name : std::to_string(id) + "-" + std::to_string(i) + "-" + name);
        owned.files.push_back({target,{}});
        const auto result = publishFile(staged, target, {}, PublishPolicy::VerifiedCopyFallback);
        if (result.status == PublishStatus::published) {owned.files.back().identity=result.identity;return target;}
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
        SQLite::Transaction transaction(store.db());
        const auto ids = embeddedIds(store.db());
        if (ids.empty()) { transaction.commit(); return {true, {}}; }
        const auto folder = projectFolder(store); audioDirectory(folder);
        Stage stage(folder / "audio");
        for (const auto id : ids) {
            const auto row = mediaRow(store.db(), id);
            const auto name = row.at("orig_name").get<std::string>();
            const auto staged = stage.path / pathFromUtf8(safeName(name, id));
            streamChunks(store.db(), id, staged);
            verify(staged, row.at("hash_blake3").get<std::string>());
            const auto target = publish(staged, folder, name, id, published);
            relocate(store.db(), id, folder, target);
            SQLite::Statement erase(store.db(), "DELETE FROM media_blobs WHERE media_id=?"); erase.bind(1, id); erase.exec();
        }
        transaction.commit(); published.committed = true; return {true, {}};
    } catch (const std::exception& e) { return {false, e.what(),published.rollback()}; }
}
FileResult collectExport(const fs::path& input, const fs::path& output,
                         const ArchiveControl& control, bool keepUndoHistory) {
    return collectExport(input, output, control, keepUndoHistory, nullptr);
}

FileResult collectExport(const fs::path& input, const fs::path& output,
                         const ArchiveControl& control, bool keepUndoHistory, const FileIdentity* expectedSource) {
    std::string warning;
    try {
        const auto target = fs::absolute(output);
        if (fs::exists(target) || fs::is_symlink(fs::symlink_status(target))) return {false, "output already exists: " + pathUtf8(target)};
        advanceArchive(control, {ArchivePhase::Snapshot});
        StoreError error;
        const auto sourcePath = fs::absolute(input);
        auto source = expectedSource ? Store::openBound(sourcePath, *expectedSource, error, true)
                                     : Store::open(sourcePath, error, true);
        if (!source || error != StoreError::Ok) return {false, "cannot open source: " + pathUtf8(input) + ": " + toString(error)};
        const auto originalFolder = projectFolder(*source);
        Stage stage(target.parent_path());
        const auto project = stage.path / "project"; fs::create_directory(project);
        const auto filename = input.extension() == ".adi" ? safeName(pathUtf8(input.filename()), 0) : std::string("project.adi");
        const auto copyPath = project / pathFromUtf8(filename);
        const auto policy = keepUndoHistory ? StoreCopyPolicy::shareWithUndo : StoreCopyPolicy::share;
        const auto saved = source->saveCopy(copyPath, StoreFileCollision::Fail, policy, control.stop);
        if (control.stop.stop_requested()) throw ArchiveCancelled{};
        if(!saved.ok)throw std::runtime_error(saved.error);
        source.reset();
        advanceArchive(control, {ArchivePhase::CollectMedia});
        auto copy = Store::open(copyPath, error);
        if (!copy || copy->readOnly()) throw std::runtime_error("cannot open snapshot for relocation");
        const auto extraction = extractMedia(*copy);
        if (!extraction.ok) throw std::runtime_error(extraction.error);
        auto collected=copy->collectAllAndSave({originalFolder, control.stop, control.mediaPreflight});
        warning=std::move(collected.warning);
        if (control.stop.stop_requested()) throw ArchiveCancelled{};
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
        if (!publication.warning.empty()) {
            if (!warning.empty()) warning+='\n';
            warning+=publication.warning;
        }
        return {true, {}, std::move(warning)};
    } catch (const ArchiveCancelled&) {
        return {false, "collection export cancelled", std::move(warning), true};
    } catch (const std::exception& e) { return {false, e.what(), std::move(warning)}; }
}
} // namespace adi::media
