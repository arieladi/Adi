// SPDX-License-Identifier: GPL-3.0-or-later
#include "collect_export.hpp"
#include "media_ops.hpp"
#include "package_plugins.hpp"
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
namespace {
constexpr std::string_view packageManifest = "manifest.json";

struct ArchiveMember {
    fs::path source;
    std::string name, hash;
    std::uint64_t bytes = 0;
};

ArchiveMember captureArchiveMember(fs::path source, std::string name, std::stop_token stop) {
    const auto capture = blake3FileWithRevision(source, stop);
    if (stop.stop_requested()) throw ArchiveCancelled{};
    if (!capture.hash || !capture.revision) throw std::runtime_error("cannot verify staged entry: " + name);
    return {std::move(source), std::move(name), capture.hash.hex, capture.revision->size};
}

std::vector<ArchiveMember> preparePackageMembers(const fs::path& project, const fs::path& copyPath,
                                               const std::vector<detail::StagedAudioMember>& audio,
                                               const PackagePluginInventory& plugins,
                                               bool keepUndoHistory, std::stop_token stop) {
    std::vector<ArchiveMember> members;
    const auto root = fs::canonical(project);
    Payload files = Payload::array();
    for (const auto& sound : audio) {
        if (stop.stop_requested()) throw ArchiveCancelled{};
        const auto source = root / pathFromUtf8(sound.relativePath);
        std::error_code error;
        const auto revision = readFileRevision(source, error);
        if (!revision || fs::canonical(source, error) != source || error)
            throw std::runtime_error("cannot verify staged entry: " + sound.relativePath);
        files.push_back({{"path", sound.relativePath}, {"bytes", revision->size}, {"blake3", sound.hash},
                         {"sampleRate", sound.sampleRate > 0 ? Payload(sound.sampleRate) : Payload(nullptr)},
                         {"channels", sound.channels > 0 ? Payload(sound.channels) : Payload(nullptr)},
                         {"frames", sound.frames > 0 ? Payload(sound.frames) : Payload(nullptr)}});
        members.push_back({source, sound.relativePath, sound.hash, revision->size});
    }
    auto database = captureArchiveMember(copyPath, pathUtf8(copyPath.filename()), stop);
    files.push_back({{"path", database.name}, {"bytes", database.bytes}, {"blake3", database.hash}});
    members.push_back(std::move(database));

    const auto manifestPath = project / packageManifest;
    std::ofstream manifest(manifestPath, std::ios::binary);
    const auto pluginRows = [](const std::vector<PackagePlugin>& inventory) {
        auto rows = Payload::array();
        for (const auto& plugin : inventory) {
            Payload row{{"id", plugin.id}, {"name", plugin.name}, {"format", plugin.format}, {"version", plugin.version}};
            if (plugin.shellId) row["shellId"] = *plugin.shellId;
            rows.push_back(std::move(row));
        }
        return rows;
    };
    const Payload contents{{"project", members.back().name}, {"includesUndo", keepUndoHistory},
                           {"files", std::move(files)},
                           {"plugins", {{"current", pluginRows(plugins.current)},
                                        {"retainedOnly", pluginRows(plugins.retainedOnly)}}}};
    manifest << contents.dump(2) << '\n';
    manifest.close();
    if (!manifest) throw std::runtime_error("cannot write song package manifest");
    members.push_back(captureArchiveMember(manifestPath, std::string(packageManifest), stop));
    return members;
}

FileRevision verifyPackage(const fs::path& zipPath, const fs::path& databasePath, const std::string& databaseName,
                           const std::vector<ArchiveMember>& members, std::stop_token stop) {
    std::error_code revisionError;
    const auto revision = readFileRevision(zipPath, revisionError);
    if (!revision) throw std::runtime_error("cannot open staged song package: " + revisionError.message());
    std::ofstream recovered(databasePath, std::ios::binary);
    if (!recovered) throw std::runtime_error("cannot stage the archived project for verification");
    std::vector<ZipExpectedEntry> expected;
    expected.reserve(members.size());
    for (const auto& member : members)
        expected.push_back({member.name, member.bytes, member.hash, member.name == databaseName ? &recovered : nullptr});
    const auto verification = verifyStagedZip(zipPath, expected, stop);
    recovered.close();
    if (stop.stop_requested()) throw ArchiveCancelled{};
    if (!verification)
        throw std::runtime_error("song package verification failed" +
                                 (verification.path.empty() ? std::string{} : ": " + verification.path));
    if (!recovered) throw std::runtime_error("cannot close the recovered project");
    StoreError openError{};
    const auto archived = Store::open(databasePath, openError, true);
    if (!archived) throw std::runtime_error(std::string("cannot open archived project: ") + toString(openError));
    // Package media paths and hashes were verified against the contents above.
    const auto report = checkProject(*archived);
    if (!report.clean())
        throw std::runtime_error("archived project failed check: " + report.findings.front().detail);
    if (readFileRevision(zipPath, revisionError) != revision)
        throw std::runtime_error("staged song package changed during verification");
    return *revision;
}

FileResult collectArchive(const fs::path& input, const fs::path& output,
                          const ArchiveControl& control, bool keepUndoHistory, bool package,
                          const FileIdentity* expectedSource = nullptr) {
    std::string warning;
    try {
        const auto target = fs::absolute(output);
        if (fs::exists(target) || fs::is_symlink(fs::symlink_status(target))) return {false, "output already exists: " + pathUtf8(target)};
        advanceArchive(control, {ArchivePhase::Snapshot});
        StoreError error;
        if (expectedSource && control.expectedProject && *expectedSource != *control.expectedProject)
            return {false, "conflicting native archive source identities"};
        const auto* expected = control.expectedProject ? &*control.expectedProject : expectedSource;
        const auto sourcePath = fs::absolute(input);
        auto source = expected ? Store::openBound(sourcePath, *expected, error, true)
                               : Store::open(sourcePath, error, true);
        if (!source || error != StoreError::Ok) {
            if (expected) {
                std::error_code identityError;
                const auto current = readFileIdentity(sourcePath, identityError);
                if (current && *current != *expected) return {false, "the project was replaced before packaging"};
            }
            return {false, "cannot open source: " + pathUtf8(input) + ": " + toString(error)};
        }
        const auto originalFolder = projectFolder(*source);
        Stage stage(target.parent_path());
        const auto project = stage.path / "project"; fs::create_directory(project);
        const auto filename = input.extension() == ".adi" ? safeName(pathUtf8(input.filename()), 0) : std::string("project.adi");
        const auto copyPath = project / pathFromUtf8(filename);
        const auto policy = keepUndoHistory ? StoreCopyPolicy::shareWithUndo : StoreCopyPolicy::share;
        StoreFileResult saved;
        if (control.sizePreflight || control.packagePreflight) {
            StoreFileSave snapshot;
            saved = source->prepareFileSave(copyPath, StoreSaveKind::copy, snapshot,
                                            StoreFileCollision::Fail, nullptr, policy);
            if (saved.ok) saved = snapshot.measureCollection(control, keepUndoHistory);
            if (control.stop.stop_requested()) throw ArchiveCancelled{};
            if (saved.ok) saved = snapshot.write(control.stop);
        } else {
            saved = source->saveCopy(copyPath, StoreFileCollision::Fail, policy, control.stop);
        }
        if (control.stop.stop_requested()) throw ArchiveCancelled{};
        if(!saved.ok)throw std::runtime_error(saved.error);
        source.reset();
        advanceArchive(control, {ArchivePhase::CollectMedia});
        auto copy = Store::open(copyPath, error);
        if (!copy || copy->readOnly()) throw std::runtime_error("cannot open snapshot for relocation");
        const auto extraction = extractMedia(*copy);
        if (!extraction.ok) throw std::runtime_error(extraction.error);
        CollectionControl collection{originalFolder, control.stop, control.mediaPreflight};
        auto collected=copy->collectAllAndSave(collection);
        warning=std::move(collected.warning);
        if (control.stop.stop_requested()) throw ArchiveCancelled{};
        if(!collected.ok)throw std::runtime_error(collected.error);
        audioDirectory(project);
        const auto report = checkProject(*copy, true);
        if (!report.clean()) throw std::runtime_error("collected project failed check: " + report.findings.front().detail);
        const auto packagedAudio = package ? detail::stagedPackageAudio(*copy, control.stop) :
                                             std::vector<detail::StagedAudioMember>{};
        const auto plugins = package ? packagePlugins(*copy, keepUndoHistory, control.stop) : PackagePluginInventory{};
        if (control.stop.stop_requested()) throw ArchiveCancelled{};
        if (!plugins.error.empty()) throw std::runtime_error("song package plug-ins: " + plugins.error);
        if (!copy->close()) throw std::runtime_error("could not fold copied database WAL");
        copy.reset();
        if (fs::exists(pathFromUtf8(pathUtf8(copyPath) + "-wal"))) throw std::runtime_error("copied WAL survived close");
        const auto zipPath = stage.path / "archive.zip";
        advanceArchive(control, {ArchivePhase::WriteArchive});
        ZipWriter zip(zipPath);
        std::size_t entries = 0;
        const auto add = [&](const fs::path& memberPath, std::string_view name) {
            if (!zip.addFile(memberPath, name)) throw std::runtime_error("cannot archive " + std::string(name));
            advanceArchive(control, {ArchivePhase::WriteArchive, ++entries});
        };
        std::vector<ArchiveMember> members;
        if (package) {
            members = preparePackageMembers(project, copyPath, packagedAudio, plugins, keepUndoHistory, control.stop);
            for (const auto& member : members) add(member.source, member.name);
        } else {
            add(copyPath, filename);
            for (const auto& entry : fs::directory_iterator(project / "audio"))
                add(entry.path(), "audio/" + pathUtf8(entry.path().filename()));
        }
        if (!zip.finish()) throw std::runtime_error("ZIP finalization failed");
        advanceArchive(control, {ArchivePhase::Publish, entries});
        std::optional<FileRevision> packageRevision;
        if (package) packageRevision = verifyPackage(zipPath, stage.path / "archived.adi", filename, members, control.stop);
        if (control.stop.stop_requested()) throw ArchiveCancelled{};
        auto publication = packageRevision ? publishVerifiedFile(zipPath, target, *packageRevision) :
                                             publishFile(zipPath, target, {}, PublishPolicy::AtomicOnly);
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
}

FileResult collectExport(const fs::path& input, const fs::path& output,
                         const ArchiveControl& control, bool keepUndoHistory) {
    return collectArchive(input, output, control, keepUndoHistory, false);
}

FileResult collectExport(const fs::path& input, const fs::path& output,
                         const ArchiveControl& control, bool keepUndoHistory, const FileIdentity* expectedSource) {
    return collectArchive(input, output, control, keepUndoHistory, false, expectedSource);
}

FileResult packageSong(const fs::path& input, const fs::path& output,
                       const ArchiveControl& control, PackageContents contents) {
    switch (contents) {
    case PackageContents::WithUndo: return collectArchive(input, output, control, true, true);
    case PackageContents::PresentOnly: return collectArchive(input, output, control, false, true);
    }
    return {false, "unknown song package scope"};
}
} // namespace adi::media
