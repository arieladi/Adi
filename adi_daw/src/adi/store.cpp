// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/store.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/freeze_state.hpp"
#include "adi/history_compaction.hpp"
#include "adi/history_content.hpp"
#include "adi/history_roots.hpp"
#include "adi/ops.hpp"
#include "adi/rack_auto_select.hpp"
#include "adi/blob.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/appdata.hpp"
#include "adi/clip_volume.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/gesture_navigation_detail.hpp"
#include "adi/applied_batches_detail.hpp"
#include "adi/track_recording.hpp"
#include "adi/track_colours.hpp"

#include "adi/schema_sql.hpp"  // generated from docs/format/schema.sql
#include "adi/schema_trigger.hpp"
#include "adi/session_schema.hpp"
#include "adi/version.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/mount.h>
#elif defined(__linux__)
#include <linux/magic.h>
#include <sys/vfs.h>
// Older Linux headers lack some filesystem IDs. Keep recognizing the same mounts.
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

namespace adi {

RackAutoSelect::RackAutoSelect(SQLite::Database& db) { merge(db); }

void RackAutoSelect::merge(SQLite::Database& db) {
    stored_ = db.tableExists("rack_auto_select");
    if (!stored_) return;
    SQLite::Statement rows(db, "SELECT device_id,enabled FROM rack_auto_select");
    while (rows.executeStep()) switches_.try_emplace(rows.getColumn(0).getInt64(), rows.getColumn(1).getInt() != 0);
}

std::set<std::int64_t> RackAutoSelect::enabledIds() const {
    std::set<std::int64_t> ids;
    for (const auto& [device, on] : switches_)
        if (on) ids.insert(device);
    return ids;
}

void RackAutoSelect::write(SQLite::Database& db) const {
    if (empty() || !db.tableExists("rack_auto_select")) return;
    // A rack may have been deleted since its last click.
    SQLite::Statement save(db, "INSERT INTO rack_auto_select(device_id,enabled) "
                               "SELECT id,? FROM devices WHERE id=? AND is_rack=1 "
                               "ON CONFLICT(device_id) DO UPDATE SET enabled=excluded.enabled "
                               "WHERE rack_auto_select.enabled<>excluded.enabled");
    for (const auto& [device, on] : switches_) {
        save.bind(1, on ? 1 : 0);
        save.bind(2, device);
        save.exec();
        save.reset();
    }
}

namespace {

std::string sqlitePath(const std::filesystem::path& path) {
    const auto bytes=path.generic_u8string();
    return {reinterpret_cast<const char*>(bytes.data()),bytes.size()};
}

namespace fs = std::filesystem;

#if defined(_WIN32)
// Whether this process's token may add a file to the folder by its ACL alone,
// without privileges. True when the answer is unknown: only a clear refusal counts.
bool folderAclGrantsNewFiles(const fs::path& folder) {
    constexpr SECURITY_INFORMATION parts =
        OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    DWORD needed = 0;
    if (GetFileSecurityW(folder.c_str(), parts, nullptr, 0, &needed) || GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return true;
    std::vector<unsigned char> descriptor(needed);
    if (!GetFileSecurityW(folder.c_str(), parts, descriptor.data(), needed, &needed))
        return true;
    HANDLE process = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &process))
        return true;
    HANDLE token = nullptr;
    const bool duplicated = DuplicateToken(process, SecurityImpersonation, &token) != FALSE;
    CloseHandle(process);
    if (!duplicated)
        return true;
    GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    DWORD desired = FILE_ADD_FILE;
    MapGenericMask(&desired, &mapping);
    PRIVILEGE_SET privileges{};
    DWORD privilegesLength = static_cast<DWORD>(sizeof privileges);
    DWORD granted = 0;
    BOOL allowed = FALSE;
    const bool checked = AccessCheck(descriptor.data(), token, desired, &mapping, &privileges, &privilegesLength,
                                     &granted, &allowed) != FALSE;
    CloseHandle(token);
    return !checked || allowed != FALSE;
}
#endif

bool folderRejectsJournals(const fs::path& project) {
    std::error_code error;
    const auto file = fs::canonical(project, error);
    if (error)
        return false;
    const auto folder = file.parent_path();
#if defined(_WIN32)
    const HANDLE directory = CreateFileW(folder.c_str(), FILE_ADD_FILE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (directory == INVALID_HANDLE_VALUE) {
        const DWORD failure = GetLastError();
        return failure == ERROR_ACCESS_DENIED || failure == ERROR_WRITE_PROTECT;
    }
    CloseHandle(directory);
    // A process with SeBackupPrivilege/SeRestorePrivilege enabled opens the
    // folder past its ACL, but SQLite creates its -journal, -wal and -shm
    // without backup semantics, so the ACL still refuses them. Ask the ACL.
    return !folderAclGrantsNewFiles(folder);
#else
    if (::access(folder.c_str(), W_OK | X_OK) == 0)
        return false;
    return errno == EACCES || errno == EPERM || errno == EROFS;
#endif
}

// The absolute file SQLite opens, beside which it looks for -wal and -shm:
// SQLite's unix VFS resolves symbolic links, its Windows VFS does not.
fs::path sqliteFilePath(const fs::path& path, std::error_code& error) {
#if defined(_WIN32)
    return fs::absolute(path, error).lexically_normal();
#else
    return fs::canonical(path, error);
#endif
}

// A project whose header says WAL but whose committed pages are all in the
// main file: no -wal beside it, or one without a single frame (a WAL header is
// 32 bytes). Opening it immutable then reads exactly what was saved.
bool walProjectWithoutFrames(const fs::path& project) {
    std::array<char, 20> header{};
    std::ifstream file(project, std::ios::binary);
    if (!file.read(header.data(), static_cast<std::streamsize>(header.size())))
        return false;
    if (std::string_view(header.data(), 16) != std::string_view("SQLite format 3\0", 16) || header[19] != 2)
        return false;
    std::error_code error;
    auto wal = project;
    wal += "-wal";
    const auto size = fs::file_size(wal, error);
    if (error)
        return error == std::errc::no_such_file_or_directory;
    return size <= 32;
}

// SQLite URI for an immutable, read-only open (SQLite "uri.html"). Every byte
// outside the unreserved set and the path separators is percent-encoded.
std::string immutableUri(const fs::path& project) {
    const auto bytes = project.generic_u8string();
    std::string uri = "file://";
    if (bytes.empty() || bytes.front() != u8'/')
        uri += '/'; // file:///C:/... on Windows; //server/share stays a UNC path
    constexpr char hex[] = "0123456789ABCDEF";
    for (const auto c8 : bytes) {
        const auto c = static_cast<unsigned char>(c8);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '.' || c == '_' || c == '~' || c == '/' || c == ':') {
            uri += static_cast<char>(c);
        } else {
            uri += '%';
            uri += hex[c >> 4];
            uri += hex[c & 0xF];
        }
    }
    return uri + "?mode=ro&immutable=1";
}

bool insideFolder(const fs::path& path, const fs::path& configuredRoot) {
    if (!configuredRoot.is_absolute()) return false;
    std::error_code error;
    const auto root = fs::canonical(configuredRoot, error);
    if (error) return false;
    auto part = path.begin();
    for (const auto& component : root) {
        if (part == path.end()) return false;
#if defined(_WIN32)
        if (CompareStringOrdinal(part->c_str(), -1, component.c_str(), -1, TRUE) != CSTR_EQUAL) return false;
#else
        if (*part != component) return false;
#endif
        ++part;
    }
    return true;
}

bool networkFolder(const fs::path& folder) {
#if defined(_WIN32)
    const auto& name = folder.native();
    if (name.starts_with(L"\\\\?\\UNC\\") ||
        (name.starts_with(L"\\\\") && !name.starts_with(L"\\\\?\\") && !name.starts_with(L"\\\\.\\")))
        return true;
    std::wstring volume(32768, L'\0');
    return GetVolumePathNameW(folder.c_str(), volume.data(), static_cast<DWORD>(volume.size())) &&
           GetDriveTypeW(volume.c_str()) == DRIVE_REMOTE;
#elif defined(__APPLE__)
    struct statfs volume{};
    return ::statfs(folder.c_str(), &volume) == 0 && (volume.f_flags & MNT_LOCAL) == 0;
#elif defined(__linux__)
    struct statfs volume{};
    if (::statfs(folder.c_str(), &volume) != 0) return false;
    switch (static_cast<std::uint32_t>(volume.f_type)) {
        case NFS_SUPER_MAGIC:
        case SMB_SUPER_MAGIC:
        case SMB2_SUPER_MAGIC:
        case CIFS_SUPER_MAGIC:
        case CEPH_SUPER_MAGIC:
        case AFS_SUPER_MAGIC:
        case NCP_SUPER_MAGIC:
        case CODA_SUPER_MAGIC:
            return true;
        default:
            return false;
    }
#else
    (void)folder;
    return false;
#endif
}

bool synchronizedProject(const fs::path& path) {
    if (path.empty() || path == fs::path(":memory:")) return false;
    std::error_code error;
    const auto canonical = fs::canonical(path, error);
    if (error) return false;
    for (const char* key : {"OneDrive", "OneDriveConsumer", "OneDriveCommercial", "ADI_SYNC_PROJECTS"})
        if (insideFolder(canonical, appdata::environmentPath(key))) return true;
#if defined(__APPLE__)
    const auto library = appdata::environmentPath("HOME") / "Library";
    if (insideFolder(canonical, library / "Mobile Documents" / "com~apple~CloudDocs") ||
        insideFolder(canonical, library / "CloudStorage")) return true;
#endif
    return networkFolder(canonical.parent_path());
}

void prepareSynchronizedJournal(SQLite::Database& db) {
    // EXTRA also syncs the containing directory when DELETE unlinks the rollback journal.
    db.exec("PRAGMA synchronous = EXTRA");
    if (db.execAndGet("PRAGMA journal_mode = DELETE").getString() != "delete")
        throw std::runtime_error("SQLite did not enter rollback journal mode");
}

std::int64_t nowUtcMicros() {
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

std::string newClientId();

std::string readProjectUuid(SQLite::Database& db) {
    SQLite::Statement row(db, "SELECT value FROM adi_meta WHERE key='project_uuid'");
    return row.executeStep() && !row.getColumn(0).isNull() ? row.getColumn(0).getString() : std::string{};
}

void writeProjectUuid(SQLite::Database& db, bool replace = false) {
    if (!replace && !readProjectUuid(db).empty()) return;
    auto hex = newClientId();
    hex[12] = '4';
    const char nibble = hex[16];
    const int bits = nibble <= '9' ? nibble - '0' : nibble - 'a' + 10;
    hex[16] = "89ab"[bits & 3];
    const auto uuid = hex.substr(0, 8) + '-' + hex.substr(8, 4) + '-' + hex.substr(12, 4) +
                      '-' + hex.substr(16, 4) + '-' + hex.substr(20);
    SQLite::Statement row(db, replace
        ? "INSERT INTO adi_meta(key,value) VALUES('project_uuid',?) "
          "ON CONFLICT(key) DO UPDATE SET value=excluded.value"
        : "INSERT INTO adi_meta(key,value) VALUES('project_uuid',?) "
          "ON CONFLICT(key) DO UPDATE SET value=excluded.value "
          "WHERE adi_meta.value IS NULL OR adi_meta.value=''");
    row.bind(1, uuid);
    row.exec();
}

std::vector<std::byte> toBytes(const void* p, std::size_t n) {
    std::vector<std::byte> v(n);
    if (n) std::memcpy(v.data(), p, n);
    return v;
}

void shadowBuiltinTables(SQLite::Database& db);

// v1 stores normalized positions. Convert all scopes and trimmed curve sources
// together with the reference version so a second open is a no-op. Keep frozen
// fingerprints aligned with the equivalent v2 values and rebase incompatible
// pre-upgrade history onto clean v2 stored baselines.
bool upgradeLiveV1Tables(Store& store, bool readOnly) {
    auto& db = store.db();
    if (!db.tableExists("plugin_refs")) return false;
    struct PendingBuiltin {
        const BuiltinInfo* info = nullptr;
        std::vector<std::int64_t> refs;
    };
    std::vector<PendingBuiltin> pending;
    for (const auto& info : builtinCatalog()) {
        if (info.oldRanges.empty()) continue;
        const std::string uid(info.uid);
        SQLite::Statement legacy(db,"SELECT id FROM plugin_refs WHERE format='internal' AND uid=? AND version IN ('','1')");
        legacy.bind(1,uid);
        std::vector<std::int64_t> refs;
        while (legacy.executeStep()) refs.push_back(legacy.getColumn(0).getInt64());
        if (!refs.empty()) pending.push_back({&info, std::move(refs)});
    }
    if (pending.empty()) return false;

    struct FrozenBefore {
        std::int64_t trackId = 0;
        bool subtree = false;
        freeze::CacheMatch match = freeze::CacheMatch::SourceChanged;
        Payload devices;
    };
    std::vector<FrozenBefore> frozenBefore;
    if (db.tableExists("frozen_renders")) {
        const auto scopes = freeze::groups(db);
        for (const auto& row : freeze::renders(db)) {
            FrozenBefore entry;
            entry.trackId = row.at("track_id").get<std::int64_t>();
            entry.subtree = scopes.contains(entry.trackId);
            freeze::FingerprintSpec spec;
            spec.root = entry.trackId;
            spec.subtree = entry.subtree;
            entry.match = freeze::cacheMatch(row, freeze::fingerprint(store, spec));
            if (entry.match != freeze::CacheMatch::SourceChanged) {
                entry.devices = freeze::cachedDeviceIdentities(row);
                frozenBefore.push_back(std::move(entry));
            }
        }
    }

    if (readOnly) shadowBuiltinTables(db);
    for (const auto& item : pending) {
        for (const auto ref : item.refs) {
            SQLite::Statement mark(db,"UPDATE plugin_refs SET version='2' WHERE id=?");
            mark.bind(1,ref);
            mark.exec();
        }
        for (const auto ref : item.refs) for (const auto& r : item.info->oldRanges) {
            const std::string devices = " IN (SELECT id FROM devices WHERE plugin_ref_id=?1)";
            const std::string lanes = "SELECT id FROM automation_lanes WHERE owner_kind='device' AND owner_id" + devices +
                " AND value_domain='normalized' AND param_ref NOT GLOB '*[^0-9]*' AND CAST(param_ref AS INTEGER) BETWEEN ?2 AND ?3";
            auto run = [&](const std::string& sql) {
                SQLite::Statement update(db,sql);
                update.bind(1,ref); update.bind(2,r.first); update.bind(3,r.last);
                update.bind(4,r.scale); update.bind(5,r.offset);
                update.exec();
            };
            run("UPDATE plugin_params SET normalized_value=max(0,min(1,normalized_value*?4+?5))"
                " WHERE device_id" + devices + " AND param_id NOT GLOB '*[^0-9]*'"
                " AND CAST(param_id AS INTEGER) BETWEEN ?2 AND ?3");
            run("UPDATE macro_mappings SET range_min=max(0,min(1,range_min*?4+?5)),range_max=max(0,min(1,range_max*?4+?5))"
                " WHERE target_device_id" + devices + " AND target_param_ref NOT GLOB '*[^0-9]*'"
                " AND CAST(target_param_ref AS INTEGER) BETWEEN ?2 AND ?3");
            run("UPDATE automation_lanes SET default_value=max(0,min(1,default_value*?4+?5)) WHERE id IN (" + lanes + ")");
            run("UPDATE automation_segment_ranges SET source_first=source_first*?4+?5,source_last=source_last*?4+?5"
                " WHERE data_id IN (SELECT id FROM automation_data WHERE lane_id IN (" + lanes + "))");
            SQLite::Statement rows(db,"SELECT id,data FROM automation_data WHERE lane_id IN (" + lanes + ")");
            rows.bind(1,ref); rows.bind(2,r.first); rows.bind(3,r.last);
            while (rows.executeStep()) {
                const auto id = rows.getColumn(0).getInt64();
                const auto col = rows.getColumn(1);
                auto bytes = toBytes(col.getBlob(),static_cast<std::size_t>(col.getBytes()));
                StreamReader<AutomationPoint> reader(bytes,FourCC::Automation);
                if (!reader.ok()) throw std::runtime_error("Invalid built-in envelope");
                double previous = 0;
                for (std::uint32_t i=0; i<reader.header().count; ++i) {
                    const double raw = reader.at(i)->value*r.scale+r.offset;
                    const double value = std::clamp(raw,0.,1.);
                    // Clamp at playback, after interpolation. Clipping the endpoints
                    // alone would change the slope even inside the supported range.
                    if (i && (raw!=value || previous<0 || previous>1)) {
                        SQLite::Statement slice(db,"INSERT INTO automation_segment_ranges"
                            "(data_id,clip_id,record_index,progress_begin,progress_end,source_first,source_last)"
                            " SELECT id,clip_id,?2,0,1,?3,?4 FROM automation_data WHERE id=?1 AND NOT EXISTS"
                            "(SELECT 1 FROM automation_segment_ranges WHERE data_id=?1 AND record_index=?2)");
                        slice.bind(1,id); slice.bind(2,i-1); slice.bind(3,previous); slice.bind(4,raw);
                        slice.exec();
                    }
                    previous = raw;
                    std::memcpy(bytes.data()+sizeof(StreamHeader)+std::size_t(i)*reader.header().rec_size+
                                offsetof(AutomationPoint,value),&value,sizeof value);
                }
                SQLite::Statement write(db,"UPDATE automation_data SET data=? WHERE id=?");
                write.bind(1,bytes.data(),static_cast<int>(bytes.size())); write.bind(2,id); write.exec();
            }
        }
    }

    for (const auto& entry : frozenBefore) {
        freeze::FingerprintSpec spec;
        spec.root = entry.trackId;
        spec.subtree = entry.subtree;
        const auto updated = freeze::fingerprint(store, spec);
        if (entry.match == freeze::CacheMatch::Current) {
            const auto blob = encodePayload(freeze::cacheIdentities(entry.devices, updated));
            SQLite::Statement upd(db, "UPDATE frozen_renders SET fingerprint=?,identities=? WHERE track_id=?");
            upd.bind(1, updated.hash);
            upd.bind(2, blob.data(), static_cast<int>(blob.size()));
            upd.bind(3, entry.trackId);
            upd.exec();
        } else {
            const auto blob = encodePayload(Payload{{"version", 1},
                                                    {"devices", entry.devices},
                                                    {"without_clip_volume", updated.withoutVolumeHash}});
            SQLite::Statement upd(db, "UPDATE frozen_renders SET identities=? WHERE track_id=?");
            upd.bind(1, blob.data(), static_cast<int>(blob.size()));
            upd.bind(2, entry.trackId);
            upd.exec();
        }
    }
    return true;
}

bool isLegacyBuiltinUid(std::string_view uid) {
    for (const auto& info : builtinCatalog())
        if (!info.oldRanges.empty() && info.uid == uid) return true;
    return false;
}

bool hasLegacyBuiltinRef(SQLite::Database& db) {
    if (!db.tableExists("plugin_refs")) return false;
    for (const auto& info : builtinCatalog()) {
        if (info.oldRanges.empty()) continue;
        SQLite::Statement legacy(db, "SELECT 1 FROM plugin_refs WHERE format='internal' AND uid=? AND version IN ('','1') LIMIT 1");
        legacy.bind(1, std::string(info.uid));
        if (legacy.executeStep()) return true;
    }
    return false;
}

bool checkpointHasLegacyBuiltin(const Payload& state) {
    const auto tables = state.find("tables");
    if (tables == state.end() || !tables->is_array()) return false;
    for (const auto& table : *tables) {
        if (!table.is_object() || table.value("name", std::string{}) != "plugin_refs") continue;
        const auto cols = table.find("columns");
        const auto rows = table.find("rows");
        if (cols == table.end() || !cols->is_array() || rows == table.end() || !rows->is_array()) continue;
        std::optional<std::size_t> fmtIdx, uidIdx, verIdx;
        for (std::size_t i = 0; i < cols->size(); ++i) {
            if (!(*cols)[i].is_string()) continue;
            const auto name = (*cols)[i].get<std::string>();
            if (name == "format") fmtIdx = i;
            else if (name == "uid") uidIdx = i;
            else if (name == "version") verIdx = i;
        }
        if (!fmtIdx || !uidIdx || !verIdx) continue;
        const auto limit = std::max({*fmtIdx, *uidIdx, *verIdx});
        const auto textCell = [](const Payload& cell) -> std::optional<std::string> {
            if (cell.is_array() && cell.size() == 2 && cell[0].is_string() &&
                cell[0].get<std::string>() == "text" && cell[1].is_string())
                return cell[1].get<std::string>();
            return std::nullopt;
        };
        for (const auto& row : *rows) {
            if (!row.is_array() || row.size() <= limit) continue;
            const auto fmt = textCell(row[*fmtIdx]);
            const auto uid = textCell(row[*uidIdx]);
            const auto ver = textCell(row[*verIdx]);
            const bool nullVer = row[*verIdx].is_array() && row[*verIdx].size() == 2 &&
                row[*verIdx][0].is_string() && row[*verIdx][0].get<std::string>() == "null";
            if (fmt && *fmt == "internal" && uid && isLegacyBuiltinUid(*uid) &&
                (nullVer || (ver && (ver->empty() || *ver == "1"))))
                return true;
        }
    }
    return false;
}

bool hasLegacyBuiltinHistory(SQLite::Database& db) {
    if (hasLegacyBuiltinRef(db)) return true;
    if (db.tableExists("ops")) {
        SQLite::Statement rows(db,
            "SELECT op_type, payload, inverse FROM ops "
            "WHERE tags<>'ephemeral' AND op_type IN ('pluginRef.register','pluginRef.unregister')");
        while (rows.executeStep()) {
            const auto opType = rows.getColumn(0).getString();
            const auto col = rows.getColumn(opType == "pluginRef.register" ? 1 : 2);
            if (col.isNull() || col.getBytes() <= 0) continue;
            std::string err;
            const auto* data = static_cast<const std::byte*>(col.getBlob());
            const auto decoded = decodeFromLog({data, static_cast<std::size_t>(col.getBytes())}, err);
            if (!decoded || !decoded->is_object()) continue;
            const auto row = decoded->find("row");
            if (row == decoded->end() || !row->is_object()) continue;
            const auto fmt = row->find("format");
            const auto uid = row->find("uid");
            const auto ver = row->find("version");
            const bool legacyVer = ver == row->end() || ver->is_null() ||
                (ver->is_string() && (ver->get<std::string>().empty() || ver->get<std::string>() == "1"));
            if (fmt != row->end() && fmt->is_string() && fmt->get<std::string>() == "internal" &&
                uid != row->end() && uid->is_string() && isLegacyBuiltinUid(uid->get<std::string>()) && legacyVer)
                return true;
        }
    }
    // Check stored baselines, kept branches and pending Redo tips. Self-upgrading
    // history.restoreState entries upgrade on install and do not force a rebase on open.
    try {
        std::set<std::string> hashes;
        const bool hasContent = db.tableExists("history_state_manifests") && db.tableExists("history_state_rows");
        if (hasContent && db.tableExists("op_branches")) {
            SQLite::Statement kept(db,
                "SELECT m.value FROM op_branches b JOIN adi_meta m ON m.key='history.kept_redo.' || b.id "
                "WHERE NOT EXISTS(SELECT 1 FROM adi_meta d WHERE d.key='history.dropped_branch.' || b.id) "
                "UNION SELECT m.value FROM ops o JOIN adi_meta m ON m.key='history.pending_redo.' || o.seq "
                "WHERE o.op_type<>'history.root'");
            while (kept.executeStep()) hashes.insert(kept.getColumn(0).getString());
        }
        bool hasRoots = false;
        if (hasContent && db.tableExists("history_roots")) {
            SQLite::Statement roots(db, "SELECT state_hash FROM history_roots");
            while (roots.executeStep()) {
                hasRoots = true;
                hashes.insert(roots.getColumn(0).getString());
            }
        }
        for (const auto& hash : hashes)
            if (checkpointHasLegacyBuiltin(history_detail::readCheckpointContent(db, hash))) return true;
        if (!hasRoots && db.tableExists("history_checkpoint")) {
            SQLite::Statement cp(db, "SELECT state FROM history_checkpoint WHERE id=1");
            if (cp.executeStep()) {
                const auto col = cp.getColumn(0);
                if (!col.isNull() && col.getBytes() > 0) {
                    std::string err;
                    const auto* data = static_cast<const std::byte*>(col.getBlob());
                    if (const auto decoded = decodeFromLog({data, static_cast<std::size_t>(col.getBytes())}, err);
                        decoded && checkpointHasLegacyBuiltin(*decoded))
                        return true;
                }
            }
        }
    } catch (const std::exception&) {
    }
    return false;
}

// Every saved point is read against the original log. Keep only the content
// hashes between points, even when many snapshots name different large states.
std::string upgradedContent(Store& store, Payload state) {
    auto& db = store.db();
    const bool deferred = db.execAndGet("PRAGMA defer_foreign_keys").getInt() != 0;
    const auto restore = [&] {
        db.exec("ROLLBACK TO adi_v1_upgrade_anchor");
        db.exec("RELEASE adi_v1_upgrade_anchor");
        if (!deferred) db.exec("PRAGMA defer_foreign_keys=OFF");
    };
    db.exec("SAVEPOINT adi_v1_upgrade_anchor");
    try {
        history_detail::installCheckpoint(store, state, true);
        if (upgradeLiveV1Tables(store, false)) {
            const bool hasRange = state.contains("loop_range");
            state = history_detail::checkpointState(store);
            if (!hasRange) state.erase("loop_range");
        }
    } catch (...) {
        restore();
        throw;
    }
    restore();
    return history_detail::storeCheckpointContent(db, state);
}

void rebaseBuiltinHistory(Store& store) {
    auto& db = store.db();
    using Point = std::optional<std::int64_t>;
    const Point current = OpJournal(store).headSeq();
    // Undo may have left an as yet unnamed Redo line. Retain its recorded
    // before-image as a branch before the incompatible deltas go away.
    std::vector<std::int64_t> pending;
    {
        SQLite::Statement q(db, "SELECT o.seq FROM ops o JOIN adi_meta m "
                                "ON m.key='history.pending_redo.' || o.seq");
        while (q.executeStep()) pending.push_back(q.getColumn(0).getInt64());
    }
    if (const auto tip = history_detail::redoTipOf(db, current);
        tip && tip != current && std::find(pending.begin(), pending.end(), *tip) == pending.end())
        pending.push_back(*tip);
    for (const auto tip : pending)
        (void)history_detail::keepRedoState(store, tip, "before built-in range upgrade", nowUtcMicros());

    // Use one new root per distinct point. Daily snapshot identities and
    // editor state belong to the snapshot, so only its op_seq changes.
    std::map<Point, std::string> states;
    Point origin = history_detail::originRoot(db);
    // Compaction can discard the initial point entirely. Do not try to
    // rewind through a missing origin or past an older checkpoint.
    if (!origin && !history_detail::hasStoredRoots(db)) {
        SQLite::Statement baseline(db, "SELECT base_seq FROM history_checkpoint WHERE id=1");
        if (baseline.executeStep()) origin = baseline.getColumn(0).getInt64();
        states.try_emplace(origin);
    } else if (origin) {
        states.try_emplace(origin);
    }
    states.try_emplace(current);
    {
        SQLite::Statement q(db, "SELECT head_seq FROM op_branches b WHERE NOT EXISTS("
                                "SELECT 1 FROM adi_meta WHERE key='history.dropped_branch.' || b.id) "
                                "UNION SELECT op_seq FROM history_snapshots");
        while (q.executeStep()) {
            Point seq;
            if (!q.getColumn(0).isNull()) seq = q.getColumn(0).getInt64();
            states.try_emplace(seq);
        }
    }
    for (auto& [seq, hash] : states) {
        if (seq == current) continue;
        const auto root = seq ? history_detail::storedRootHash(db, *seq) : std::nullopt;
        hash = upgradedContent(store, root ? history_detail::readCheckpointContent(db, *root)
                                           : history_detail::checkpointAt(store, seq));
    }
    std::vector<std::pair<std::string, std::string>> kept;
    {
        SQLite::Statement q(db, "SELECT m.key,m.value FROM op_branches b JOIN adi_meta m "
                                "ON m.key='history.kept_redo.' || b.id WHERE NOT EXISTS("
                                "SELECT 1 FROM adi_meta d WHERE d.key='history.dropped_branch.' || b.id)");
        while (q.executeStep()) kept.emplace_back(q.getColumn(0).getString(), q.getColumn(1).getString());
    }
    for (const auto& [key, hash] : kept) {
        const auto updated = upgradedContent(store, history_detail::readCheckpointContent(db, hash));
        if (updated != hash) {
            SQLite::Statement write(db, "UPDATE adi_meta SET value=? WHERE key=?");
            write.bind(1, updated);
            write.bind(2, key);
            write.exec();
        }
    }

    (void)upgradeLiveV1Tables(store, false);
    states.at(current) = history_detail::storeCheckpointContent(db, history_detail::checkpointState(store));
    const auto oldMax = db.execAndGet("SELECT coalesce(max(seq),0) FROM ops").getInt64();
    db.exec("UPDATE op_branches SET head_seq=NULL WHERE is_current=0 AND EXISTS("
            "SELECT 1 FROM adi_meta WHERE key='history.dropped_branch.' || op_branches.id)");
    db.exec("DELETE FROM adi_meta WHERE key GLOB 'history.kept_redo.*' AND EXISTS("
            "SELECT 1 FROM adi_meta d WHERE d.key='history.dropped_branch.' || "
            "substr(adi_meta.key, length('history.kept_redo.') + 1))");
    for (const auto& [seq, hash] : states) {
        const auto root = history_detail::materializeRoot(store, std::nullopt, hash);
        if (seq == origin) {
            SQLite::Statement set(db, "INSERT INTO history_origin_root(id,root_seq) VALUES(1,?) "
                                      "ON CONFLICT(id) DO UPDATE SET root_seq=excluded.root_seq");
            set.bind(1, root);
            set.exec();
        }
        for (const char* sql : {
                 "UPDATE op_branches SET head_seq=? WHERE head_seq IS ? AND NOT EXISTS("
                 "SELECT 1 FROM adi_meta WHERE key='history.dropped_branch.' || op_branches.id)",
                 "UPDATE history_snapshots SET op_seq=? WHERE op_seq IS ?"}) {
            SQLite::Statement update(db, sql);
            update.bind(1, root);
            if (seq) update.bind(2, *seq);
            else update.bind(2);
            update.exec();
        }
    }
    history_detail::syncCurrentRoot(store);
    // Newly materialized roots have fresh monotonic sequence numbers. Preserve
    // performance records, which are outside the Undo tree.
    for (const char* sql : {"UPDATE ops SET parent_seq=NULL WHERE seq<=?",
                            "DELETE FROM history_roots WHERE seq<=?",
                            "DELETE FROM ops WHERE seq<=? AND tags<>'ephemeral'"}) {
        SQLite::Statement prune(db, sql);
        prune.bind(1, oldMax);
        prune.exec();
    }
    db.exec("DELETE FROM agent_requests WHERE NOT EXISTS(SELECT 1 FROM ops WHERE ops.txn_id=agent_requests.txn_id)");
    db.exec("DELETE FROM adi_meta WHERE key GLOB 'history.pending_redo.*'");
    history_detail::pruneCheckpointContent(db, [] {});
}

void upgradeBuiltinRanges(Store& store, const std::function<void()>& beforeRebase) {
    auto& db = store.db();
    if (store.readOnly()) {
        if (!hasLegacyBuiltinRef(db)) return;
        // The TEMP tables reference parents in main. Suspend foreign keys
        // only for the shadow copy. Failure discards this private connection.
        const bool enabled = db.execAndGet("PRAGMA foreign_keys").getInt() != 0;
        if (enabled) db.exec("PRAGMA foreign_keys=OFF");
        {
            SQLite::Transaction tx(db);
            (void)upgradeLiveV1Tables(store, true);
            tx.commit();
        }
        if (enabled) db.exec("PRAGMA foreign_keys=ON");
        return;
    }
    if (!hasLegacyBuiltinHistory(db)) return;
    SQLite::Transaction tx(db, SQLite::TransactionBehavior::IMMEDIATE);
    if (db.execAndGet("SELECT EXISTS(SELECT 1 FROM ops WHERE tags<>'ephemeral')").getInt() != 0) {
        const auto policy = history_detail::undoPolicy(db);
        if (policy.collaboration &&
            db.execAndGet("SELECT max(seq) FROM ops").getInt64() > policy.uploadedThroughSeq.value_or(0))
            throw std::runtime_error("cannot retire unacknowledged project edits");
        beforeRebase();
        rebaseBuiltinHistory(store);
    } else {
        (void)upgradeLiveV1Tables(store, false);
    }
    tx.commit();
}

/// Every object in the embedded schema.sql, by name: its type and the exact
/// statement SQLite stored for it. Built once, from an in-memory database, so a
/// migration creates each object with the same statement a fresh file does.
struct SchemaObject {
    std::string type;
    std::string table;
    std::string sql;
};
const std::map<std::string, SchemaObject>& currentSchemaObjects() {
    static const std::map<std::string, SchemaObject> objects = [] {
        std::map<std::string, SchemaObject> out;
        SQLite::Database mem(":memory:", SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        mem.exec(std::string(kSchemaSql));
        SQLite::Statement st(mem,
            "SELECT name, type, tbl_name, sql FROM sqlite_master WHERE sql IS NOT NULL");
        while (st.executeStep())
            out[st.getColumn(0).getString()] = {st.getColumn(1).getString(),
                                                st.getColumn(2).getString(),
                                                st.getColumn(3).getString()};
        return out;
    }();
    return objects;
}

// Build the read-only shadows from ADI's embedded schema. A plain CREATE
// TABLE AS SELECT loses primary keys needed by the freeze fingerprint.
void shadowBuiltinTables(SQLite::Database& db) {
    const auto& objects = currentSchemaObjects();
    for (const std::string table : {"plugin_refs", "plugin_params", "automation_lanes", "automation_data",
                                    "automation_segment_ranges", "macro_mappings", "frozen_renders"}) {
        // An older minor can already have an empty stand-in for a missing table.
        SQLite::Statement temp(db, "SELECT 1 FROM sqlite_temp_master WHERE type='table' AND name=?");
        temp.bind(1, table);
        if (temp.executeStep()) continue;
        const auto& sql = objects.at(table).sql;
        constexpr std::string_view prefix = "CREATE TABLE ";
        if (!sql.starts_with(prefix)) throw std::runtime_error("unexpected DDL for " + table);
        db.exec("CREATE TEMP TABLE " + sql.substr(prefix.size()));
        db.exec("INSERT INTO temp." + table + " SELECT * FROM main." + table);
    }
}

bool validTimeSignatureDenominator(std::int64_t d) noexcept {
    switch (d) {
        case 1: case 2: case 4: case 8: case 16: case 32: case 64: case 128: return true;
        default: return false;
    }
}

bool hasInvalidTimingMaps(SQLite::Database& db) {
    if (db.tableExists("tempo_map")) {
        SQLite::Statement st(db, "SELECT pos_ticks, bpm, curve, tension FROM main.tempo_map ORDER BY pos_ticks, id");
        std::int64_t previousTick = -1;
        while (st.executeStep()) {
            if (st.getColumn(0).isNull() || st.getColumn(1).isNull() ||
                st.getColumn(2).isNull() || st.getColumn(3).isNull())
                return true;
            const auto pos = st.getColumn(0).getInt64();
            const auto bpm = st.getColumn(1).getDouble();
            const auto curve = st.getColumn(2).getInt64();
            const auto tension = st.getColumn(3).getDouble();
            if (pos < 0 || pos <= previousTick || !std::isfinite(bpm) || bpm <= 0.0 || bpm >= 1000.0 ||
                curve < 0 || curve > 2 || !std::isfinite(tension))
                return true;
            previousTick = pos;
        }
    }
    if (db.tableExists("time_signature_map")) {
        SQLite::Statement st(db, "SELECT pos_ticks, numerator, denominator FROM main.time_signature_map ORDER BY pos_ticks, id");
        std::int64_t previousTick = -1;
        while (st.executeStep()) {
            if (st.getColumn(0).isNull() || st.getColumn(1).isNull() || st.getColumn(2).isNull())
                return true;
            const auto pos = st.getColumn(0).getInt64();
            const auto num = st.getColumn(1).getInt64();
            const auto den = st.getColumn(2).getInt64();
            if (pos < 0 || pos <= previousTick || num < 1 || num > 255 || !validTimeSignatureDenominator(den))
                return true;
            previousTick = pos;
        }
    }
    return false;
}

// SC-211: the first format whose clips keep their own Warp settings (1.30).
constexpr int clipWarpSettingsVersion = kClipBeatOriginSchemaUserVersion;
std::string inspectEssentialExtensions(SQLite::Database& db, int readerVersion) {
    try {
        SQLite::Statement exists(db, "SELECT 1 FROM main.sqlite_master "
                                     "WHERE type='table' AND name='extensions'");
        if (!exists.executeStep())
            return {};
        SQLite::Statement rows(db, "SELECT ns, key, min_reader, scope_kind, scope_id FROM main.extensions "
                                   "WHERE criticality='essential' ORDER BY ns, key, min_reader, id");
        std::string problem;
        while (rows.executeStep()) {
            const auto ns = rows.getColumn(0).getString();
            const auto key = rows.getColumn(1).getString();
            const auto minimum = rows.getColumn(2).getInt64();
            if (const auto* info = findBuiltin(ns);
                info && info->parameterVersion == "2" && key == "parameter_version" &&
                readerVersion >= minimum && rows.getColumn(3).getString() == "project" && rows.getColumn(4).isNull())
                continue;
            if (ns == "org.adidaw.builtin.auto-filter" && key == "type_11" &&
                readerVersion >= minimum && rows.getColumn(3).getString() == "automation_lane" &&
                !rows.getColumn(4).isNull()) continue;
            if (ns == "org.adidaw.builtin.auto-filter" && key == "low_high" &&
                readerVersion >= minimum && rows.getColumn(3).getString() == "project" && rows.getColumn(4).isNull())
                continue;
            if (ns == "org.adidaw.session" && key == "clip_slots" &&
                readerVersion >= kSessionSchemaUserVersion && readerVersion >= minimum &&
                rows.getColumn(3).getString() == "project" && rows.getColumn(4).isNull())
                continue;
            if (ns == "org.adidaw.grooves" && key == "pool" &&
                readerVersion >= kGrooveSchemaUserVersion && readerVersion >= minimum &&
                rows.getColumn(3).getString() == "project" && rows.getColumn(4).isNull() &&
                db.tableExists("groove_pool") && db.tableExists("clip_grooves") && db.tableExists("groove_global"))
                continue;
            if (ns == "org.adidaw.clip-modulation" && key == "envelopes" &&
                readerVersion >= kClipModulationSchemaUserVersion && readerVersion >= minimum &&
                rows.getColumn(3).getString() == "project" && rows.getColumn(4).isNull() &&
                db.tableExists("clip_modulation"))
                continue;
            if (ns == "org.adidaw.clip-warp" && key == "settings" &&
                readerVersion >= clipWarpSettingsVersion && readerVersion >= minimum &&
                rows.getColumn(3).getString() == "project" && rows.getColumn(4).isNull() &&
                db.tableExists("clip_warp_settings"))
                continue;
            if (ns == "org.adidaw.track-routing" && key == "audio_io" &&
                readerVersion >= kTrackRoutingSchemaUserVersion && readerVersion >= minimum &&
                rows.getColumn(3).getString() == "project" && rows.getColumn(4).isNull() &&
                db.execAndGet("SELECT count(*) FROM main.sqlite_master WHERE type='table' "
                              "AND name IN ('track_inputs','track_outputs')").getInt() == 2)
                continue;
            const char* fadeTable = nullptr;
            if (ns == "org.adidaw.clip-volume" && key == "envelopes")
                fadeTable = clip_volume::kTable;
            else if (ns == "org.adidaw.clip-fade-shapes" && key == "shapes")
                fadeTable = "clip_fade_shapes";
            if (fadeTable && readerVersion >= minimum && rows.getColumn(3).getString() == "project" &&
                rows.getColumn(4).isNull()) {
                SQLite::Statement schema(db, "SELECT 1 FROM main.sqlite_master WHERE type='table' AND name=?");
                schema.bind(1, fadeTable);
                if (schema.executeStep())
                    continue;
            }
            problem += problem.empty() ? "Unsupported essential project extension " : ", ";
            problem += ns + "/" + key;
            if (minimum > 0)
                problem += " (minimum reader " + std::to_string(minimum / 1000) + "." +
                           std::to_string(minimum % 1000) + ")";
        }
        return problem;
    } catch (const std::exception& error) {
        return "Could not inspect essential project extensions: " + std::string(error.what());
    }
}

}  // namespace

namespace detail {
bool hasUntrustedViewsOrTriggers(SQLite::Database& db) {
    SQLite::Statement st(db,
        "SELECT type, name, sql FROM main.sqlite_master WHERE type IN ('trigger','view')");
    while (st.executeStep()) {
        if (st.getColumn(0).getString() != "trigger" || st.getColumn(2).isNull())
            return true;
        const auto name = st.getColumn(1).getString();
        const auto sql = st.getColumn(2).getString();
        if (!matchesSchemaTrigger(name, sql) && !isKnownSessionTrigger(name, sql))
            return true;
    }
    return false;
}

void hardenProjectDatabase(SQLite::Database& db) noexcept {
    auto* handle = db.getHandle();
    if (!handle) return;
    sqlite3_db_config(handle, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
    sqlite3_db_config(handle, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
    sqlite3_db_config(handle, SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, 0, nullptr);
    sqlite3_limit(handle, SQLITE_LIMIT_ATTACHED, 0);
}
}  // namespace detail

const std::vector<MigrationStep>& migrationSteps() {
    // One entry per minor, in order, each naming what that minor ADDED. A new
    // minor appends a row here and freezes the previous schema.sql under
    // docs/format/history/ -- validate_schema check 9 fails until both exist.
    static const std::vector<MigrationStep> steps = [] {
        std::vector<MigrationStep> released = {
        // 1.1 (ADR-0136): the lock on embedded media. The triggers refuse NEW
        // writes only; a 1.0 file's embedded rows stay until extracted.
        {1, {"media_never_embedded_insert", "media_never_embedded_update",
             "media_blobs_forbidden"}},
        // 1.2 (ADR-0131): remarks.
        {2, {"remarks", "idx_remarks_target"}},
        // 1.3 (ADR-0128, ADR-0140): history snapshots.
        {3, {"history_snapshots", "idx_hsnap_seq"}},
        // 1.4 (ADR-0146): the expression route a device plays with, and the
        // agent's request text beside its transaction (AI-AGENT §6.8).
        {4, {"device_expression_routes", "agent_requests"}},
        // 1.5 (ADR-0154): the plug-in panel a device shows.
        {5, {"device_panels", "device_panel_params", "idx_panel_ord"}},
        // 1.6 (ADR-0161): who wrote each op, and its Lamport clock.
        {6, {"op_clients", "op_clocks", "idx_opclk_lamport"}},
        // 1.7 (ADR-0174): native analog summing on a group.
        {7, {"group_summing"}},
        // 1.8 (ADR-0178): tuning systems, and a key's scale over one.
        {8, {"tuning_systems", "tuning_degrees", "key_map_tunings", "key_map_degrees"}},
        // 1.9 (ADR-0203 d18): project default changes; no objects added.
        {9, {}},
        // 1.10 (N25): literal marker notes/prompts.
        {10, {"marker_details"}},
        // 1.11: Split Stereo Pan, additive settings (ADR-0203 d9).
        {11, {"mixer_pan_settings"}},
        {12, {"clip_playback_details","automation_segment_ranges"}}, // continuous fade handles (N17)
        {13, {"clip_warp_fade_domains"}}, // retained musical Warp fades (N17)
        // 1.14: per-track Rec-Q / Play-Q and monitoring-latency policy.
        {14, {"track_recording_options"}},
        // 1.15: persistent return-owned send taps (ADR-0203 d3).
        {15, {"return_send_taps"}},
        {16, {"clip_properties"}},
        {17, {"frozen_renders"}},
        {18, {"frozen_groups"}},
        // 1.19 (ADR-0203 d13): retained undo root and replay checkpoint.
        {19, {"history_checkpoint"}},
        {20, {"history_state_rows", "history_state_manifests", "history_checkpoint_content"}},
        {21, {"history_roots", "history_origin_root"}},
        {22, {"routing_key_taps"}},
        {23, {"routing_send_taps"}}, // ADR-0245 d10: a tap on an individual send
        // 1.24 (ADR-0272, ADR-0278): the fade system's stored part. Three
        // empty tables and the two pairs of marker triggers; no existing
        // clip gains a curve, a shape or an Auto Fades setting.
        {24, {"auto_fade_settings", "clip_volume_envelopes", "clip_volume_mark_essential",
              "clip_volume_unmark_essential", "clip_fade_shapes", "clip_fade_shapes_mark_essential",
              "clip_fade_shapes_unmark_essential"}},
        // 1.25 (TM-SV-02, ADR-0318 d12): Session View's data. Three empty
        // tables, the scene index and five triggers; every existing clip stays
        // in the Arrangement. The first occupied slot writes the marker.
        {25, {"scenes", "clip_slots", "idx_clip_slots_scene", "clip_launch",
              "clip_slots_validate_insert", "clip_slots_validate_update",
              "clips_validate_session_insert", "clips_validate_session_update",
              "scenes_delete_clips"}},
        // 1.26 and 1.27 stay empty (ADR-0318 d12): no step, no file.
        // 1.28 (SC-406, ADR-0309 d6): a hardware MIDI output's channel_map may
        // hold an MPE zone. Optional keys only: no object, no row rewritten.
        {kMidiMpeSchemaUserVersion % 1000, {}},
        // 1.29 stays empty (ADR-0318 d12).
        // 1.30 (TM-WT-02): a clip's beat origin for Set 1.1.1 Here (SC-210)
        // and its own Warp settings (SC-211), one step. Two empty tables; the
        // step also writes the essential marker org.adidaw.clip-warp/settings
        // with minimum reader 1030, as staged (below, in migrateSchema()).
        {kClipBeatOriginSchemaUserVersion % 1000, {"clip_beat_origins", "clip_warp_settings"}},
        // 1.31 (SC-277, SC-331; ADR-0288 d7 to d9, ADR-0292): a track's Audio
        // From and its Audio To mode. Two empty tables and the source index;
        // the step also writes the essential marker
        // org.adidaw.track-routing/audio_io with minimum reader 1031, as
        // staged (below, in migrateSchema()). No route is written.
        {kTrackRoutingSchemaUserVersion % 1000, {"track_inputs", "track_inputs_source", "track_outputs"}},
        // 1.32 stays empty (ADR-0318 d12). SC-562's staged triplet table keeps
        // that number in docs/format/pending/ and is not released by it
        // (kRecordQuantizeTripletsReleased, DF-E136).
        // 1.33 (SC-56, ADR-0299): a MIDI clip's Bank, Sub-Bank and Program.
        // One empty table and no marker: every clip of an older song stays
        // without selectors and sends none.
        {kClipProgramSchemaUserVersion % 1000, {"midi_clip_programs"}},
        // 1.34 (SC-219): a clip's RAM flag. One table and no marker: a reader
        // without it streams the same sound from disk. The step copies the
        // RAM mode of Session clips into it (below, in migrateSchema()).
        {kClipRamSchemaUserVersion % 1000, {"clip_ram"}},
        };
        if constexpr (kRecordQuantizeTripletsReleased)
            released.push_back({kRecordQuantizeSchemaUserVersion % 1000, {"track_record_quantize_triplets"}});
        if constexpr (kUserVersion >= kClipModulationSchemaUserVersion)
            released.push_back({kClipModulationSchemaUserVersion % 1000, {"clip_modulation"}});
        if constexpr (kUserVersion >= kGrooveSchemaUserVersion)
            released.push_back({kGrooveSchemaUserVersion % 1000, {"groove_pool","clip_grooves","groove_global"}});
        if constexpr (kUserVersion >= kControllerLayoutSchemaUserVersion)
            released.push_back({kControllerLayoutSchemaUserVersion % 1000, {"track_controller_layouts"}});
        if constexpr (kUserVersion >= kTimeRulerSchemaUserVersion)
            released.push_back({kTimeRulerSchemaUserVersion % 1000, {"project_time_ruler"}});
        if constexpr (kUserVersion >= kScaleModeSchemaUserVersion)
            released.push_back({kScaleModeSchemaUserVersion % 1000, {"project_scale_mode"}});
        if constexpr (kUserVersion >= kInfoTextSchemaUserVersion)
            released.push_back({kInfoTextSchemaUserVersion % 1000, {"object_info"}});
        if constexpr (kUserVersion >= kChainColorSchemaUserVersion)
            released.push_back({kChainColorSchemaUserVersion % 1000, {"device_chain_colors"}});
        if constexpr (kUserVersion >= kRackChainMixSchemaUserVersion)
            released.push_back({kRackChainMixSchemaUserVersion % 1000, {"rack_chain_mix"}});
        if constexpr (kUserVersion >= kDrumRackSchemaUserVersion)
            released.push_back({kDrumRackSchemaUserVersion % 1000, {"rack_drum_chains", "rack_chain_sends"}});
        if constexpr (kUserVersion >= kNoteVariationSchemaUserVersion)
            released.push_back({kNoteVariationSchemaUserVersion % 1000, {"note_variations"}});
        if constexpr (kUserVersion >= kPanelAxesSchemaUserVersion)
            released.push_back({kPanelAxesSchemaUserVersion % 1000, {"device_panel_axes"}});
        if constexpr (kUserVersion >= kMidiTrackOutputSchemaUserVersion)
            released.push_back({kMidiTrackOutputSchemaUserVersion % 1000,
                {"midi_track_outputs", "midi_track_outputs_destination"}});
        if constexpr (kUserVersion >= kDeviceMpeZoneSchemaUserVersion)
            released.push_back({kDeviceMpeZoneSchemaUserVersion % 1000, {"device_mpe_zones"}});
        if constexpr (kUserVersion >= kRackAutoSelectSchemaUserVersion)
            released.push_back({kRackAutoSelectSchemaUserVersion % 1000, {"rack_auto_select"}});
        if constexpr (kUserVersion >= kCustomControllerLayoutSchemaUserVersion)
            released.push_back({kCustomControllerLayoutSchemaUserVersion % 1000, {"track_custom_controller_layouts"}});
        return released;
    }();
    return steps;
}

void writeSchemaMarkers(SQLite::Database& db, int minor) {
    // The marker is written outside the op log. Under max(id)+1 it could take
    // an id a saved inverse or a replayed edit puts a row back under. Below 0
    // it would become max(id) in a table with no other row, and SQLite would
    // then give the next row with no id -1029 where 1.28 gave 1, so the Redo
    // of an edit recorded before would fail. Under 0 neither can happen.
    static_assert(kClipWarpMarkerId == 0, "schema.sql writes the marker under id 0");
    if (minor >= clipWarpSettingsVersion % 1000)
        db.exec("INSERT INTO extensions(id,ns,key,criticality,min_reader) "
                "VALUES((SELECT CASE WHEN EXISTS(SELECT 1 FROM extensions WHERE id=0) "
                "THEN (SELECT min(id) FROM extensions)-1 ELSE 0 END),"
                "'org.adidaw.clip-warp','settings','essential',1030) "
                "ON CONFLICT(ns,key,scope_kind,IFNULL(scope_id,-1)) DO UPDATE SET "
                "criticality=excluded.criticality,min_reader=max(extensions.min_reader,excluded.min_reader)");
    // The 1.31 marker comes after the 1.30 marker, so a row at 0 or above is
    // always there and an id below 0 cannot become max(id). It takes -1031,
    // or one below the lowest id if another row already holds -1031; the
    // primary key would refuse a second row there before the upsert could
    // match the marker itself.
    static_assert(kTrackRoutingMarkerId == -1031, "schema.sql writes the marker under id -1031");
    if (minor >= kTrackRoutingSchemaUserVersion % 1000) {
        SQLite::Statement marker(db,
            "INSERT INTO extensions(id,ns,key,criticality,min_reader) "
            "VALUES((SELECT CASE WHEN EXISTS(SELECT 1 FROM extensions WHERE id=?1) "
            "THEN (SELECT min(id) FROM extensions)-1 ELSE ?1 END),"
            "'org.adidaw.track-routing','audio_io','essential',?2) "
            "ON CONFLICT(ns,key,scope_kind,IFNULL(scope_id,-1)) DO UPDATE SET "
            "criticality=excluded.criticality,min_reader=max(extensions.min_reader,excluded.min_reader)");
        marker.bind(1, kTrackRoutingMarkerId);
        marker.bind(2, kTrackRoutingSchemaUserVersion);
        marker.exec();
    }
}

std::vector<std::string> tablesAddedAfter(int fromMinor) {
    std::vector<std::string> out;
    const auto& objects = currentSchemaObjects();
    for (const auto& step : migrationSteps()) {
        if (step.toMinor <= fromMinor) continue;
        for (const auto& name : step.objects) {
            const auto it = objects.find(name);
            if (it != objects.end() && it->second.type == "table") out.push_back(name);
        }
    }
    return out;
}

namespace {
bool migrateSchema(SQLite::Database& db, int fromMinor, std::string& error,
                   const std::function<void()>& beforeUpgrade = {}, bool* diskFull = nullptr) {
    const auto& steps = migrationSteps();
    // The table must cover every used minor exactly once, in order; a gap would
    // leave a file claiming a version whose objects it lacks. The numbers that
    // ADR-0318 d12 leaves empty have no step and are passed over.
    int expected = 1;
    for (const auto& step : steps) {
        while (emptySchemaMinor(expected)) ++expected;
        if (step.toMinor != expected) {
            error = "migration table is not contiguous at minor " + std::to_string(expected);
            return false;
        }
        ++expected;
    }
    if (steps.empty() || steps.back().toMinor != kSchemaMinor) {
        error = "migration table does not reach minor " + std::to_string(kSchemaMinor);
        return false;
    }
    if (fromMinor < 0 || fromMinor >= kSchemaMinor) {
        error = "nothing to upgrade from minor " + std::to_string(fromMinor);
        return false;
    }
    if (emptySchemaMinor(fromMinor)) {
        error = "no ADI format is 1." + std::to_string(fromMinor) + ", so the file cannot be upgraded";
        return false;
    }

    try {
        const auto& objects = currentSchemaObjects();
        db.setBusyTimeout(5000);
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        if (db.execAndGet("PRAGMA application_id").getInt() != kApplicationId)
            throw std::runtime_error("application ID changed before upgrade");
        const auto version = db.execAndGet("PRAGMA user_version").getInt();
        // Another opener can finish the migration while we acquire the writer lock.
        if (version == kUserVersion) return true;
        if (version != kSchemaMajor * 1000 + fromMinor)
            throw std::runtime_error("project version changed before upgrade");
        if (beforeUpgrade) beforeUpgrade();
        for (const auto& step : steps) {
            if (step.toMinor <= fromMinor) continue;
            for (const auto& name : step.objects) {
                const auto it = objects.find(name);
                if (it == objects.end()) {
                    error = "schema.sql has no object '" + name + "' for minor " +
                            std::to_string(step.toMinor);
                    return false;   // rolls back
                }
                db.exec(it->second.sql);
            }
            if (step.toMinor == 9) {
                // SQLite cannot ALTER a column's default. No core table points
                // at project; refuse an extension that would cascade on DROP.
                if (db.execAndGet("SELECT count(*) FROM sqlite_master m, "
                        "pragma_foreign_key_list(m.name) f WHERE m.type='table' "
                        "AND f.\"table\" COLLATE NOCASE='project'").getInt() != 0)
                    throw std::runtime_error("cannot migrate project default with extension foreign keys");
                db.exec("CREATE TEMP TABLE adi_project_upgrade AS SELECT * FROM project");
                db.exec("DROP TABLE project");
                db.exec(objects.at("project").sql);
                // A nonstandard extra column fails here and rolls everything
                // back, rather than silently discarding its data.
                db.exec("INSERT INTO project SELECT * FROM temp.adi_project_upgrade");
                db.exec("DROP TABLE temp.adi_project_upgrade");
                // Rebuild only objects declared by ADI's own schema; never execute
                // SQL strings read out of an untrusted file's sqlite_master.
                for (const auto& [name, obj] : objects) {
                    (void)name;
                    if (obj.table == "project" && (obj.type == "index" || obj.type == "trigger"))
                        db.exec(obj.sql);
                }
            }
            if (step.toMinor == clipWarpSettingsVersion % 1000 ||
                step.toMinor == kTrackRoutingSchemaUserVersion % 1000)
                writeSchemaMarkers(db, step.toMinor);
            // 1.34: a Session audio clip in RAM mode keeps it as its own
            // flag, so a copy to the Arrangement keeps it (SPEC 6.4).
            if (step.toMinor == kClipRamSchemaUserVersion % 1000)
                db.exec("INSERT INTO clip_ram(clip_id) SELECT l.clip_id FROM clip_launch l "
                        "JOIN audio_clips a ON a.clip_id=l.clip_id WHERE l.ram_mode=1");
            if (step.toMinor == kGrooveSchemaUserVersion % 1000)
                db.exec("INSERT INTO extensions(ns,key,criticality,min_reader) "
                        "VALUES('org.adidaw.grooves','pool','essential',1036) "
                        "ON CONFLICT(ns,key,scope_kind,IFNULL(scope_id,-1)) DO UPDATE SET "
                        "criticality=excluded.criticality,min_reader=max(extensions.min_reader,excluded.min_reader)");
            if (step.toMinor == kClipModulationSchemaUserVersion % 1000)
                db.exec("INSERT INTO extensions(ns,key,criticality,min_reader) "
                        "VALUES('org.adidaw.clip-modulation','envelopes','essential',1035) "
                        "ON CONFLICT(ns,key,scope_kind,IFNULL(scope_id,-1)) DO UPDATE SET "
                        "criticality=excluded.criticality,min_reader=max(extensions.min_reader,excluded.min_reader)");
        }
        // Bookkeeping, then the version LAST: until this statement runs, the
        // file still says what it was, and a failure above rolls back to that.
        SQLite::Statement meta(db,
            "UPDATE adi_meta SET value = ? WHERE key = 'schema_minor'");
        meta.bind(1, std::to_string(kSchemaMinor));
        meta.exec();
        writeProjectUuid(db);
        db.exec("PRAGMA user_version = " + std::to_string(kUserVersion));
        txn.commit();
        return true;
    } catch (const SQLite::Exception& e) {
        error = e.what();
        if (diskFull) *diskFull = (e.getErrorCode() & 0xff) == SQLITE_FULL;
        return false;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

} // namespace

bool migrateToCurrent(SQLite::Database& db, int fromMinor, std::string& error) {
    return migrateSchema(db, fromMinor, error);
}

const char* toString(StoreError e) {
    switch (e) {
        case StoreError::Ok:            return "ok";
        case StoreError::AlreadyExists: return "a file already exists at that path";
        case StoreError::CannotCreate:  return "could not create the database";
        case StoreError::CannotOpen:    return "could not open the database";
        case StoreError::ExclusiveAccessRequired: return "the project requires exclusive access for headless Apply";
        case StoreError::NotAnAdiFile:  return "not a .adi file (application_id mismatch)";
        case StoreError::SchemaTooNew:  return "the project format is newer than this build";
        case StoreError::UnsupportedSchema: return "the project has an unsupported format version";
        case StoreError::SchemaCorrupt: return "schema present but unreadable";
        case StoreError::Damaged:
            return "the project file is damaged: some of it can no longer be read. Nothing was written to it. "
                   "Open one of its backups, or a copy made before the damage.";
        case StoreError::SqlError:      return "sql error";
        case StoreError::MigrationBackupFailed:
            return "could not save a safety copy before upgrade. The project was left unchanged.";
        case StoreError::MigrationFailed:
            return "an older 1.x file could not be upgraded; it was left unchanged";
        case StoreError::SyncJournalUnavailable:
            return "could not prepare single-file journaling in the synced or network folder";
        case StoreError::ProjectFolderReadOnly:
            return "the project folder does not allow SQLite to create its journal files. "
                   "Open it from a writable folder and keep the .adi and any matching -wal file together.";
    }
    return "unknown";
}

namespace {
// ADR-0161: 128 random bits, as 32 lowercase hex characters. Uniqueness is the
// whole requirement -- the id orders ties between two clients' equal Lamport
// clocks -- so it is drawn fresh for every Store rather than stored anywhere.
std::string newClientId() {
    std::random_device rd;
    static constexpr char kHex[] = "0123456789abcdef";
    std::string id;
    id.reserve(32);
    for (int word = 0; word < 4; ++word) {
        const std::uint32_t v = rd();
        for (int nibble = 0; nibble < 8; ++nibble)
            id.push_back(kHex[(v >> (4 * nibble)) & 0xFu]);
    }
    return id;
}

bool isClientId(const std::string& id) {
    if (id.size() != 32) return false;
    for (const char c : id)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}
}  // namespace

Store::Store(std::unique_ptr<SQLite::Database> db, std::filesystem::path p, bool ro,
             std::shared_ptr<media::ProjectFileLease> lease)
    : fileLease_(std::move(lease)), db_(std::move(db)), path_(std::move(p)), readOnly_(ro), clientId_(newClientId()) {
    appliedDomain_ = detail::makeAppliedDomain(*this);
}

bool Store::setClientId(std::string id) {
    if (!isClientId(id)) return false;
    clientId_ = std::move(id);
    return true;
}

std::string Store::projectUuid() const {
    try {
        if (db_) return readProjectUuid(*db_);
    } catch (const SQLite::Exception&) {
        // A read-only open of an unsupported major may have different metadata.
    }
    return {};
}

void Store::renewProjectUuid(SQLite::Database& db) {
    writeProjectUuid(db, true);
}

Store::~Store() {
    // Best effort. close() is where the result can actually be reported, which
    // is why it is public and why callers who care should call it.
    try {
        gesture::detail::invalidateSource(*this);
        detail::invalidateAppliedDomain(*this, AppliedSourceInvalidation::Closed);
        closeFinalized();
        if(untitledCleanupReady_)finishUntitledSave();
    } catch (...) {
    }
}

bool Store::applySessionPragmas() {
    // Local WAL lets a worker pin a snapshot while the owner keeps editing.
    // In a sync or network folder, each completed transaction belongs in the
    // main file. SQLite recovers any previous WAL before leaving WAL mode.
    // A newer minor skips mutating journal_mode on open so opening writes nothing.
    try {
        synchronizedLocation_ = synchronizedProject(path_);
        db_->exec("PRAGMA busy_timeout = 5000");
        const bool preserveNewerMinor = major_ == kSchemaMajor && minor_ > kSchemaMinor;
        if (!readOnly_ && !preserveNewerMinor && synchronizedLocation_) {
            prepareSynchronizedJournal(*db_);
        } else {
            if (!readOnly_ && !preserveNewerMinor) db_->exec("PRAGMA journal_mode = WAL");
            db_->exec("PRAGMA synchronous = NORMAL");
        }
        db_->exec("PRAGMA foreign_keys = ON");
        return true;
    } catch (const std::exception& e) {
        lastError_ = e.what();
        return false;
    }
}

std::unique_ptr<Store> Store::create(const std::filesystem::path& path, StoreError& err) {
    auto store = createEmpty(path, err);
    if (!store) return nullptr;
    try {
        // Initialization is the history's root, not a project.setName op.
        store->db().exec("INSERT INTO project(id,name) VALUES(1,'Untitled')");
        return store;
    } catch (const SQLite::Exception&) {
        const auto lease=store->fileLease_;
        store.reset();
        std::error_code ec;
        if(lease)(void)lease->removeCreated(ec);
        err = StoreError::CannotCreate;
        return nullptr;
    }
}

std::unique_ptr<Store> Store::createNewProject(const std::filesystem::path& path, StoreError& err) {
    return createNewProject(path,err,"1/16",true);
}
std::unique_ptr<Store> Store::createNewProject(const std::filesystem::path& path, StoreError& err,
    std::string_view recordChoice, bool keepMonitoringLatency,
    double defaultTempo, int defaultTimeSigNumerator, int defaultTimeSigDenominator) {
    const bool validDen = defaultTimeSigDenominator == 1 || defaultTimeSigDenominator == 2 ||
                          defaultTimeSigDenominator == 4 || defaultTimeSigDenominator == 8 ||
                          defaultTimeSigDenominator == 16 || defaultTimeSigDenominator == 32 ||
                          defaultTimeSigDenominator == 64 || defaultTimeSigDenominator == 128;
    if (!std::isfinite(defaultTempo) || defaultTempo <= 0.0 || defaultTempo >= 1000.0 ||
        defaultTimeSigNumerator < 1 || defaultTimeSigNumerator > 255 || !validDen) {
        err = StoreError::CannotCreate;
        return nullptr;
    }
    std::vector<OpRequest> captured;
    try {captured=trackRecordingDefaults(0,recordChoice,keepMonitoringLatency);}
    catch(const std::exception&){err=StoreError::CannotCreate;return nullptr;}
    auto store = create(path, err);
    if (!store) return nullptr;
    try {
        SQLite::Transaction root(store->db());
        // SC-437: New has four source tracks and Main. A saved project or template
        // supplies its own tracks, devices and routing when opened.
        // Store each colour so inserting or grouping a track does not recolour the rest.
        // The numbered names display as 1 MIDI … 4 Audio and follow later track order.
        const int seed = store->db().execAndGet("SELECT abs(random() % 136)").getInt();
        SQLite::Statement colours(store->db(),
            "INSERT INTO adi_meta(key,value) VALUES('track_colour_seed',?),('track_colour_sources',4),('track_colour_returns',0)");
        colours.bind(1, seed);
        colours.exec();
        SQLite::Statement seedTracks(store->db(),
            "INSERT INTO tracks(id,kind,name,index_in_parent,monitor_mode,color) VALUES"
            "(1,'master','Main',4,0,?),(2,'midi','# MIDI',0,2,?),(3,'midi','# MIDI',1,2,?),"
            "(4,'audio','# Audio',2,:audioMonitor,?),(5,'audio','# Audio',3,:audioMonitor,?)");
        seedTracks.bind(1, trackColourAt(seed, -1));
        seedTracks.bind(2, trackColourAt(seed, 0));
        seedTracks.bind(3, trackColourAt(seed, 1));
        seedTracks.bind(4, kNewAudioTrackMonitorMode);
        seedTracks.bind(5, trackColourAt(seed, 2));
        seedTracks.bind(6, trackColourAt(seed, 3));
        seedTracks.exec();
        store->db().exec("INSERT INTO mixer_strip(track_id) SELECT id FROM tracks;");
        {
            SQLite::Statement tempo(store->db(), "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,?)");
            tempo.bind(1, defaultTempo);
            tempo.exec();
            SQLite::Statement sig(store->db(),
                "INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) VALUES(1,0,?,?)");
            sig.bind(1, defaultTimeSigNumerator);
            sig.bind(2, defaultTimeSigDenominator);
            sig.exec();
        }
        SQLite::Statement recording(store->db(),
            "INSERT INTO track_recording_options(track_id,record_enabled,record_grid,keep_monitoring_latency) "
            "SELECT id,?,?,? FROM tracks WHERE id BETWEEN 2 AND 5");
        recording.bind(1,captured.front().payload.at("on").get<bool>()?1:0);
        recording.bind(2,captured.front().payload.value("grid",std::string("1/16")));
        recording.bind(3,keepMonitoringLatency?1:0);recording.exec();
        root.commit();
        return store;
    } catch (const SQLite::Exception&) {
        const auto lease=store->fileLease_;
        store.reset();
        std::error_code ec;
        if(lease)(void)lease->removeCreated(ec);
        err = StoreError::CannotCreate;
        return nullptr;
    }
}

namespace {
std::atomic<bool> failNextCreate{false};
}  // namespace

void Store::failNextCreateBeforeCommitForTest() noexcept {
    failNextCreate.store(true, std::memory_order_relaxed);
}

std::unique_ptr<Store> Store::createEmpty(const std::filesystem::path& path, StoreError& err) {
    if(audio::onAudioThread){err=StoreError::CannotCreate;return nullptr;}
    std::error_code ec;
    std::shared_ptr<media::ProjectFileLease> lease;
    if (std::filesystem::exists(path, ec)) {
        err = StoreError::AlreadyExists;
        return nullptr;
    }

    try {
        if(!path.empty() && path!=std::filesystem::path(":memory:")){
            lease=media::ProjectFileLease::createShared(path,ec);
            if(!lease){err=ec==std::errc::file_exists?StoreError::AlreadyExists:StoreError::CannotCreate;return nullptr;}
        }
        auto db = std::make_unique<SQLite::Database>(
            sqlitePath(lease?lease->path():path), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        detail::hardenProjectDatabase(*db);

        // SPEC §3.1. page_size must be set before the first write, so it goes
        // first — after any table exists it is silently ignored, which is the
        // sort of thing that is discovered years later in a profile.
        db->exec("PRAGMA page_size = 4096");
        db->exec("PRAGMA encoding = 'UTF-8'");
        db->exec("PRAGMA application_id = " + std::to_string(kApplicationId));
        db->exec("PRAGMA user_version = " + std::to_string(kUserVersion));
        db->exec("PRAGMA foreign_keys = ON");

        // ONE transaction for the schema and its seed. Before this, each of the
        // schema's ~100 statements committed on its own, in the rollback
        // journal with synchronous=FULL (WAL starts below), so a new project
        // cost ~100 journal create/flush/delete cycles. On Windows that was
        // most of every store-making test suite's time: adi_mixer_tests, which
        // makes 71 stores, spent 112 of its 145 s waiting on the disk. Same
        // bytes either way, and a create that fails part-way now leaves no
        // half-built schema behind. foreign_keys is set above because that
        // pragma is a no-op inside a transaction (schema.sql repeats it; that
        // repeat is harmless).
        SQLite::Transaction create(*db);

        // The DDL is the generated copy of docs/format/schema.sql, so there is
        // exactly one source of truth and the validator tests the same bytes.
        db->exec(std::string(kSchemaSql));

        const auto now = std::to_string(nowUtcMicros());
        SQLite::Statement meta(*db, "UPDATE adi_meta SET value = ? WHERE key = ?");
        const std::pair<const char*, std::string> seed[] = {
            {"created_utc", now},
            {"modified_utc", now},
            {"created_by", std::string("adi_tool ") + kVersion},
            {"modified_by", std::string("adi_tool ") + kVersion},
        };
        for (const auto& [k, v] : seed) {
            meta.reset();
            meta.bind(1, v);
            meta.bind(2, k);
            meta.exec();
        }
        writeProjectUuid(*db);
        if (failNextCreate.exchange(false, std::memory_order_relaxed))
            throw SQLite::Exception("injected create fault (test seam)", 1 /* SQLITE_ERROR */);
        create.commit();

        auto store = std::unique_ptr<Store>(new Store(std::move(db), path, false,lease));
        if (!store->applySessionPragmas()) {
            err = store->synchronizedLocation() ? StoreError::SyncJournalUnavailable : StoreError::SqlError;
            // As the catch below: no schema-only file left at the user's path.
            // Close SQLite first (on Windows it holds the file without
            // FILE_SHARE_DELETE); removeCreated still keeps a file another
            // reader has already opened.
            store.reset();
            if(lease)(void)lease->removeCreated(ec);
            return nullptr;
        }
        err = StoreError::Ok;
        return store;
    } catch (const std::exception&) {
        // Do not leave a half-built file behind for someone to open later.
        if(lease)(void)lease->removeCreated(ec);
        err = StoreError::CannotCreate;
        return nullptr;
    }
}

std::unique_ptr<Store> Store::open(const std::filesystem::path& path, StoreError& err,
                                   bool readOnly) {
    return openWithLease(path, err, readOnly, false);
}

void Store::adoptRecoveredUntitled(const media::FileIdentity& expected) noexcept {
    // Only the lease on the original file can clean up after a durable first Save.
    if (!readOnly_ && fileLease_ && !projectFileMoved())
        (void)fileLease_->adoptPublished(expected);
}

void Store::inheritUntitledLease(const Store& previous) noexcept {
    // Keep the new reader's own lock. Only carry creation rights across a
    // history reload if the original owner still names the same file.
    if (path_ == previous.path_ && previous.fileLease_ && previous.fileLease_->ownsCreatedFile() &&
        !previous.projectFileMoved())
        adoptRecoveredUntitled(previous.fileLease_->identity());
}

void Store::clearCreatedFileOwnership() noexcept {
    if (fileLease_)
        fileLease_->releaseCreatedOwnership();
}

bool Store::ownsCreatedFile() const noexcept {
    return !readOnly_ && fileLease_ && fileLease_->ownsCreatedFile() && !projectFileMoved();
}

std::unique_ptr<Store> Store::openForHeadlessApply(const std::filesystem::path& path, StoreError& err) {
    return openWithLease(path, err, false, true);
}

std::unique_ptr<Store> Store::openWithLease(const std::filesystem::path& path, StoreError& err,
                                           bool readOnly, bool exclusive,
                                           const media::FileIdentity* expectedPublished) {
    if(audio::onAudioThread){err=StoreError::CannotOpen;return nullptr;}
    std::shared_ptr<media::ProjectFileLease> lease;
    std::error_code leaseError;
    if(!path.empty() && path!=std::filesystem::path(":memory:")){
        lease = exclusive ? media::ProjectFileLease::openExclusive(path, leaseError)
                          : media::ProjectFileLease::openShared(path, leaseError);
        if (!lease) {
            err = exclusive && leaseError != std::errc::no_such_file_or_directory
                ? StoreError::ExclusiveAccessRequired : StoreError::CannotOpen;
            return nullptr;
        }
    }
    if (expectedPublished && (!lease || !lease->adoptPublished(*expectedPublished))) {
        err = StoreError::CannotOpen;
        return nullptr;
    }
    std::unique_ptr<SQLite::Database> db;
    const auto& openPath = lease ? lease->path() : path;
    const auto databasePath = sqlitePath(openPath);
    try {
        db = std::make_unique<SQLite::Database>(
            databasePath, readOnly ? SQLite::OPEN_READONLY : SQLite::OPEN_READWRITE);
        detail::hardenProjectDatabase(*db);
    } catch (const SQLite::Exception&) {
        if (!readOnly && !exclusive) {
            // Some VFSes refuse the requested write access rather than opening
            // read-only. A normal SQLite reader can recover a retained WAL
            // when it can create the shared index, without mutating the song.
            try {
                db = std::make_unique<SQLite::Database>(databasePath, SQLite::OPEN_READONLY);
                detail::hardenProjectDatabase(*db);
                readOnly = true;
            } catch (const SQLite::Exception&) {}
        }
        if (!db) {
            err = folderRejectsJournals(openPath) ? StoreError::ProjectFolderReadOnly : StoreError::CannotOpen;
            return nullptr;
        }
    }

    // SPEC §2: verify application_id BEFORE trusting any table. A SQLite file
    // with the wrong id is not a .adi, and parsing it partially to find out is
    // exactly what the check exists to avoid.
    std::int32_t appId = 0;
    std::int32_t userVersion = 0;
    const auto readHeader = [&] {
        appId = SQLite::Statement(*db, "PRAGMA application_id").executeStep()
                    ? db->execAndGet("PRAGMA application_id").getInt()
                    : 0;
        userVersion = db->execAndGet("PRAGMA user_version").getInt();
    };
    try {
        readHeader();
    } catch (const SQLite::Exception& error) {
        const auto code = error.getErrorCode() & 0xff;
        const bool folderRefuses =
            (code == SQLITE_CANTOPEN || code == SQLITE_IOERR || code == SQLITE_READONLY || code == SQLITE_PERM) &&
            folderRejectsJournals(openPath);
        bool immutable = false;
        std::error_code realError;
        const auto real = folderRefuses && !exclusive ? sqliteFilePath(openPath, realError) : fs::path{};
        if (!real.empty() && !realError && walProjectWithoutFrames(real)) {
            // A WAL-mode project (copied while open, or left by a crash after
            // its last checkpoint) needs a -shm that this folder cannot hold,
            // even to read. All its pages are in the main file, so it opens
            // read-only as immutable (SQLite "WAL mode on read-only media"),
            // as ADR-0278 d4 rules. A -wal holding frames is refused instead:
            // reading without it would show an older song and not say so.
            try {
                db = std::make_unique<SQLite::Database>(immutableUri(real),
                                                        SQLite::OPEN_READONLY | SQLite::OPEN_URI);
                detail::hardenProjectDatabase(*db);
                readHeader();
                readOnly = true;
                immutable = true;
            } catch (const SQLite::Exception&) {}
        }
        if (!immutable) {
            // A truncated file can report corruption before quick_check is reached.
            if (code == SQLITE_CORRUPT)
                err = StoreError::Damaged;
            else
                err = folderRefuses ? StoreError::ProjectFolderReadOnly : StoreError::SchemaCorrupt;
            return nullptr;
        }
    }

    if (appId != kApplicationId) {
        err = StoreError::NotAnAdiFile;
        return nullptr;
    }

    const int major = userVersion / 1000;
    const int minor = userVersion % 1000;
    if (major <= 0) {
        err = StoreError::UnsupportedSchema;
        return nullptr;
    }
    if (exclusive && userVersion > kUserVersion) {
        err = StoreError::SchemaTooNew;
        return nullptr;
    }

    // Refuse untrusted views or triggers and corrupt timing maps before any write.
    try {
        if (detail::hasUntrustedViewsOrTriggers(*db)) {
            err = StoreError::SchemaCorrupt;
            return nullptr;
        }
        if (major == kSchemaMajor && hasInvalidTimingMaps(*db)) {
            err = StoreError::SchemaCorrupt;
            return nullptr;
        }
    } catch (const std::exception&) {
        err = StoreError::SchemaCorrupt;
        return nullptr;
    }

    // SC-165: a damaged file is noticed before anything is written to it, not in the middle of an
    // edit. SQLite's quick check reads every page of every table and index (it leaves out only the
    // indexes' agreement with their tables), so pages zeroed by a failing disk or a broken copy are
    // found here. An open for writing is checked; ADI's own readers open read-only, many times, a
    // file its owner has already checked.
    if (!readOnly) {
        try {
            SQLite::Statement quick(*db, "PRAGMA quick_check(1)");
            if (!quick.executeStep() || quick.getColumn(0).getString() != "ok") {
                err = StoreError::Damaged;
                return nullptr;
            }
        } catch (const SQLite::Exception&) {
            err = StoreError::Damaged;
            return nullptr;
        }
    }

    // SPEC §11. A newer MAJOR opens read-only and never read-write: this build
    // does not know what a newer major means, and writing to it would destroy
    // whatever it did not understand. A newer MINOR is fine — unknown tables and
    // columns survive precisely because we never rewrite the file wholesale.
    bool effectiveReadOnly = readOnly;
    StoreError result = StoreError::Ok;
    if (major > kSchemaMajor) {
        if (!readOnly) {
            try {
                db = std::make_unique<SQLite::Database>(databasePath, SQLite::OPEN_READONLY);
                detail::hardenProjectDatabase(*db);
            } catch (const SQLite::Exception&) {
                err = StoreError::CannotOpen;
                return nullptr;
            }
        }
        effectiveReadOnly = true;
        result = StoreError::SchemaTooNew;
    }

    // Inspect essential extensions BEFORE any migration, WAL switch, or UUID write.
    const auto extensionProblem = inspectEssentialExtensions(*db, kUserVersion);
    const auto unsupportedExtension = inspectEssentialExtensions(*db, kPlaybackSchemaUserVersion);
    if (!unsupportedExtension.empty() || (!extensionProblem.empty() && major == kSchemaMajor && minor < kSchemaMinor)) {
        if (exclusive) {
            err = StoreError::SchemaTooNew;
            return nullptr;
        }
        if (!effectiveReadOnly) {
            try {
                db = std::make_unique<SQLite::Database>(databasePath, SQLite::OPEN_READONLY);
                detail::hardenProjectDatabase(*db);
            } catch (const SQLite::Exception&) {
                err = StoreError::CannotOpen;
                return nullptr;
            }
            effectiveReadOnly = true;
        }
    }

    // SQLite opens a file the system protects from writing (a read-only attribute, a read-only
    // medium) for reading even when asked to write. Such a project is read-only here too: entering
    // WAL mode below is a write, and it used to fail the whole open as "sql error". Save As then
    // makes an editable project of it. An exclusive open exists only to write, so it refuses.
    if (!effectiveReadOnly && sqlite3_db_readonly(db->getHandle(), "main") == 1) {
        if (exclusive) {
            err = StoreError::CannotOpen;
            return nullptr;
        }
        effectiveReadOnly = true;
    }
    const bool olderSupportedFormat = major == kSchemaMajor && minor < kSchemaMinor;
    if (!effectiveReadOnly && folderRejectsJournals(openPath)) {
        // SQLite cannot create its journal files in this folder, and an upgrade
        // could not publish its safety copy here. Such a project opens
        // read-only, as a write-protected file does (ADR-0278 d4), and is not
        // upgraded; Save As keeps changes. An exclusive open exists only to
        // write, so it refuses.
        if (exclusive) {
            err = olderSupportedFormat ? StoreError::MigrationBackupFailed : StoreError::ProjectFolderReadOnly;
            return nullptr;
        }
        try {
            db = std::make_unique<SQLite::Database>(databasePath, SQLite::OPEN_READONLY);
            detail::hardenProjectDatabase(*db);
        } catch (const SQLite::Exception&) {
            err = StoreError::ProjectFolderReadOnly;
            return nullptr;
        }
        effectiveReadOnly = true;
    }

    // ADR-0144: an older minor of OUR major. Opened for writing, it is upgraded
    // now, before anything else touches it, so every writer after this point
    // can assume the current schema. Opened read-only, it is never written:
    // the tables it lacks get empty TEMP stand-ins on this connection -- the one
    // place readers are protected, rather than a guard in every reader.
    // A newer minor is never touched (SPEC §11): `minor < kSchemaMinor` only.
    std::optional<int> upgradedFrom;
    SafetyCopy safetyCopy;
    std::string upgradeRefusal, upgradeRefusalCause;
    int openedMinor = minor;
    if (olderSupportedFormat && !effectiveReadOnly) {
        // Refuse a still-busy WAL before any schema writes can succeed and leave a
        // newer on-disk project after the application reports a failed open.
        if (synchronizedProject(path)) {
            try {
                prepareSynchronizedJournal(*db);
            } catch (const std::exception&) {
                err = StoreError::SyncJournalUnavailable;
                return nullptr;
            }
        }
        std::string why;
        bool copying = false, diskFull = false;
        if (migrateSchema(*db, minor, why, [&] {
            copying = true;
            copyBeforeMigration(*db, minor, nowUtcMicros(), lease, safetyCopy);
            copying = false;
        }, &diskFull)) {
            if (!safetyCopy.path.empty())
                upgradedFrom = minor;
            openedMinor = kSchemaMinor;
        } else {
            // Everything rolled back. Where the disk took no safety copy, or had no
            // room for the upgrade after it, the song opens read-only as it is, like
            // one in a folder that refuses new files. An exclusive open exists only
            // to write, and a song replaced under its name is not the one asked for.
            const auto refusal = copying ? StoreError::MigrationBackupFailed : StoreError::MigrationFailed;
            std::unique_ptr<SQLite::Database> reader;
            try {
                // Read before the writer closes: a WAL then stays as it is, too.
                reader = std::make_unique<SQLite::Database>(databasePath, SQLite::OPEN_READONLY);
                detail::hardenProjectDatabase(*reader);
                std::error_code identityError;
                if (reader->execAndGet("PRAGMA user_version").getInt() != userVersion ||
                    (lease && media::readFileIdentity(openPath, identityError) != lease->identity()))
                    reader.reset();
            } catch (const SQLite::Exception&) {
                reader.reset();
            }
            // The song is as it was, so a copy of it is only one more file at every try.
            if (reader && !copying) safetyCopy.remove();
            if (!reader || exclusive || (copying ? safetyCopy.sourceChanged : !diskFull)) {
                err = refusal;
                return nullptr;
            }
            db = std::move(reader);
            effectiveReadOnly = true;
            upgradeRefusalCause = std::move(why);
            if (!copying)
                upgradeRefusal = "This disk has too little space to upgrade this project, so it opened read-only. Free "
                                 "some space and open it again, or use Save As to save it on another disk.";
            else if (safetyCopy.diskFull)
                upgradeRefusal = "ADI could not save a safety copy of this project beside it, so the project was not "
                                 "upgraded and opened read-only. Free some space on this disk and open it again, or "
                                 "use Save As to save it on another disk.";
            else
                upgradeRefusal = "ADI could not save a safety copy of this project beside it, so the project was not "
                                 "changed and opened read-only. Open it again, or use Save As to save it in another "
                                 "place.";
        }
    }
    if (olderSupportedFormat && effectiveReadOnly) {
        try {
            const auto& objects = currentSchemaObjects();
            for (const auto& table : tablesAddedAfter(minor)) {
                std::string sql = objects.at(table).sql;
                const std::string prefix = "CREATE TABLE ";
                if (sql.rfind(prefix, 0) != 0) throw std::runtime_error("unexpected DDL for " + table);
                db->exec("CREATE TEMP TABLE " + sql.substr(prefix.size()));
            }
        } catch (const std::exception&) {
            err = StoreError::SqlError;
            return nullptr;
        }
    }

    auto store = std::unique_ptr<Store>(new Store(std::move(db), path, effectiveReadOnly,lease));
    store->major_ = major;
    store->minor_ = openedMinor;
    store->upgradedFrom_ = upgradedFrom;
    store->upgradeBackup_ = std::move(safetyCopy.path);
    if (!store->applySessionPragmas()) {
        err = store->synchronizedLocation() ? StoreError::SyncJournalUnavailable : StoreError::SqlError;
        return nullptr;
    }
    if (major == kSchemaMajor && openedMinor <= kSchemaMinor) {
        SafetyCopy rangeBackup;
        try {
            upgradeBuiltinRanges(*store, [&] {
                // Even the current schema can contain old normalized values.
                // Save the full journal before replacing incompatible steps.
                if (!store->upgradeBackup_.empty()) return;
                copyBeforeMigration(store->db(), minor, nowUtcMicros(), lease, rangeBackup);
            });
            if (!rangeBackup.path.empty()) store->upgradeBackup_ = std::move(rangeBackup.path);
        } catch (const std::exception&) {
            if (!rangeBackup.path.empty()) rangeBackup.remove();
            err = StoreError::MigrationFailed;
            return nullptr;
        }
    }
    if (!effectiveReadOnly && major == kSchemaMajor && minor == kSchemaMinor) {
        try {
            writeProjectUuid(store->db());
        } catch (const std::exception&) {
            err = StoreError::SqlError;
            return nullptr;
        }
    }
    store->lastError_ = upgradeRefusal.empty() ? extensionProblem : upgradeRefusal;
    store->upgradeRefusal_ = std::move(upgradeRefusal);
    store->upgradeRefusalCause_ = std::move(upgradeRefusalCause);
    err = result;
    return store;
}

std::string Store::essentialExtensionProblem(int readerVersion) const {
    if (!db_ || audio::onAudioThread)
        return {};
    return inspectEssentialExtensions(*db_, readerVersion);
}

std::unique_ptr<SQLite::Database> Store::openSaveReader(const fs::path& source) const {
    const auto* name = sqlite3_db_filename(db_->getHandle(), "main");
    const bool immutable = name && sqlite3_uri_boolean(name, "immutable", 0) != 0;
    // Only inherit the fallback used for a protected WAL folder. Never
    // ignore frames that appeared after the project was opened.
    if (immutable && !walProjectWithoutFrames(source))
        throw std::runtime_error("The project changed on disk. Reopen it before saving a copy.");
    const int flags = SQLite::OPEN_READONLY | SQLITE_OPEN_FULLMUTEX | (immutable ? SQLite::OPEN_URI : 0);
    return std::make_unique<SQLite::Database>(immutable ? immutableUri(source) : sqlitePath(source), flags);
}

bool Store::close() {
    if (detail::appliedDispatchActive(*this)) {
        lastError_ = "reentrant Store close during applied-batch delivery";
        return false;
    }
    if (closed_ || !db_) return true;
    auto change = gesture::detail::beginSourceChange(*this);
    if (!change.status.ok()) { lastError_ = change.status.message; return false; }
    const auto finished = gesture::detail::finishSourceChange(change.permit);
    if (!finished.ok()) { lastError_ = finished.message; return false; }
    gesture::detail::invalidateSource(*this);
    detail::invalidateAppliedDomain(*this, AppliedSourceInvalidation::Closed);
    return closeFinalized();
}

bool Store::closeFinalized() {
    if (closed_ || !db_) return true;
    // Release the export's native admission before dropping its file lease.
    endFileExport();
    closed_ = true;

    if (readOnly_) {
        db_.reset();
        fileLease_.reset();
        return true;
    }

    // SC-170: reclaim freed pages when closing the song, only when enough of the
    // file is free (>= 25% and >= 4 MiB) to justify a full rewrite.
    history_detail::reclaimDatabasePages(*this);

    if (synchronizedLocation_) {
        db_.reset();
        fileLease_.reset();
        return true;
    }

    // SPEC §3.3 — the WAL sidecar rule, and the single most user-visible thing
    // in this file.
    //
    // While open, SQLite keeps foo.adi-wal and foo.adi-shm beside the database.
    // Someone who copies or emails only foo.adi from that state gets a project
    // that opens CLEANLY but is missing everything since the last checkpoint —
    // strictly worse than an error, because nothing tells them.
    //
    // So: checkpoint everything into the main file, then leave WAL mode, which
    // deletes the sidecars. A cleanly closed .adi is exactly one file.
    bool ok = true;
    try {
        {
            SQLite::Statement ckpt(*db_, "PRAGMA wal_checkpoint(TRUNCATE)");
            if (!ckpt.executeStep()) {
                lastError_ = "WAL checkpoint returned no result";
                ok = false;
            } else {
                const int busy = ckpt.getColumn(0).getInt();
                const int logFrames = ckpt.getColumn(1).getInt();
                const int checkpointed = ckpt.getColumn(2).getInt();
                if (busy != 0 || checkpointed < logFrames) {
                    lastError_ = "WAL checkpoint did not complete";
                    ok = false;
                }
            }
        }
        {
            SQLite::Statement mode(*db_, "PRAGMA journal_mode = DELETE");
            if (!mode.executeStep()) {
                if (ok)
                    lastError_ = "PRAGMA journal_mode = DELETE returned no result";
                ok = false;
            } else {
                std::string active = mode.getColumn(0).getString();
                for (char& ch : active)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (active != "delete") {
                    if (ok)
                        lastError_ = "PRAGMA journal_mode = DELETE remained " + active;
                    ok = false;
                }
            }
        }
    } catch (const SQLite::Exception& e) {
        if (ok)
            lastError_ = e.what();
        ok = false;
    }
    db_.reset();
    fileLease_.reset();
    return ok;
}

// --- blob persistence --------------------------------------------------------

bool Store::putEventStream(std::int64_t clipId, const std::string& streamKind,
                           std::span<const std::byte> blob) {
    try {
        SQLite::Statement st(*db_,
            "INSERT INTO event_streams(clip_id, stream_kind, data) VALUES (?,?,?) "
            "ON CONFLICT(clip_id, stream_kind, IFNULL(channel,-1), IFNULL(controller,-1)) "
            "DO UPDATE SET data = excluded.data");
        st.bind(1, clipId);
        st.bind(2, streamKind);
        st.bindNoCopy(3, blob.data(), static_cast<int>(blob.size()));
        st.exec();
        return true;
    } catch (const SQLite::Exception& e) {
        lastError_ = e.what();
        return false;
    }
}

std::optional<std::vector<std::byte>>
Store::getEventStream(std::int64_t clipId, const std::string& streamKind) const {
    try {
        SQLite::Statement st(*db_,
            "SELECT data FROM event_streams WHERE clip_id = ? AND stream_kind = ?");
        st.bind(1, clipId);
        st.bind(2, streamKind);
        if (!st.executeStep()) return std::nullopt;
        const auto col = st.getColumn(0);
        return toBytes(col.getBlob(), static_cast<std::size_t>(col.getBytes()));
    } catch (const SQLite::Exception& e) {
        lastError_ = e.what();
        return std::nullopt;
    }
}

std::optional<std::vector<std::byte>>
Store::getStateBlob(const std::string& hashBlake3) const {
    try {
        SQLite::Statement st(*db_, "SELECT data FROM state_blobs WHERE hash_blake3 = ?");
        st.bind(1, hashBlake3);
        if (!st.executeStep()) return std::nullopt;
        const auto col = st.getColumn(0);
        return toBytes(col.getBlob(), static_cast<std::size_t>(col.getBytes()));
    } catch (const SQLite::Exception& e) {
        lastError_ = e.what();
        return std::nullopt;
    }
}

bool Store::putNoteExpression(std::int64_t clipId, std::uint64_t noteId, int dimension,
                              std::span<const std::byte> blob) {
    try {
        SQLite::Statement st(*db_,
            "INSERT INTO note_expression(clip_id, note_id, dimension, data) VALUES (?,?,?,?) "
            "ON CONFLICT(clip_id, note_id, dimension) DO UPDATE SET data = excluded.data");
        st.bind(1, clipId);
        st.bind(2, static_cast<std::int64_t>(noteId));
        st.bind(3, dimension);
        st.bindNoCopy(4, blob.data(), static_cast<int>(blob.size()));
        st.exec();
        return true;
    } catch (const SQLite::Exception& e) {
        lastError_ = e.what();
        return false;
    }
}

std::optional<std::vector<std::byte>>
Store::getNoteExpression(std::int64_t clipId, std::uint64_t noteId, int dimension) const {
    try {
        SQLite::Statement st(*db_,
            "SELECT data FROM note_expression "
            "WHERE clip_id = ? AND note_id = ? AND dimension = ?");
        st.bind(1, clipId);
        st.bind(2, static_cast<std::int64_t>(noteId));
        st.bind(3, dimension);
        if (!st.executeStep()) return std::nullopt;
        const auto col = st.getColumn(0);
        return toBytes(col.getBlob(), static_cast<std::size_t>(col.getBytes()));
    } catch (const SQLite::Exception& e) {
        lastError_ = e.what();
        return std::nullopt;
    }
}

bool Store::putAutomationData(std::int64_t laneId, std::optional<std::int64_t> clipId,
                              std::span<const std::byte> blob) {
    try {
        SQLite::Statement ranges(*db_,"SELECT 1 FROM automation_segment_ranges r JOIN automation_data d ON d.id=r.data_id WHERE d.lane_id=? AND d.clip_id IS ? LIMIT 1");
        ranges.bind(1,laneId);if(clipId)ranges.bind(2,*clipId);else ranges.bind(2);
        if(ranges.executeStep()){lastError_="replace automation with its captured curve ranges";return false;}
        SQLite::Statement st(*db_,
            "INSERT INTO automation_data(lane_id, clip_id, data) VALUES (?,?,?) "
            "ON CONFLICT(lane_id, IFNULL(clip_id,-1)) DO UPDATE SET data = excluded.data");
        st.bind(1, laneId);
        if (clipId) st.bind(2, *clipId); else st.bind(2);   // bind(i) binds NULL
        st.bindNoCopy(3, blob.data(), static_cast<int>(blob.size()));
        st.exec();
        return true;
    } catch (const SQLite::Exception& e) {
        lastError_ = e.what();
        return false;
    }
}

std::optional<std::vector<std::byte>>
Store::getAutomationData(std::int64_t laneId, std::optional<std::int64_t> clipId) const {
    try {
        SQLite::Statement st(*db_,
            "SELECT data FROM automation_data "
            "WHERE lane_id = ? AND IFNULL(clip_id,-1) = ?");
        st.bind(1, laneId);
        st.bind(2, clipId ? *clipId : static_cast<std::int64_t>(-1));
        if (!st.executeStep()) return std::nullopt;
        const auto col = st.getColumn(0);
        return toBytes(col.getBlob(), static_cast<std::size_t>(col.getBytes()));
    } catch (const SQLite::Exception& e) {
        lastError_ = e.what();
        return std::nullopt;
    }
}

namespace history_detail {
bool upgradeBuiltinRangesForCheckpoint(Store& store, bool navigating) {
    if (!hasLegacyBuiltinRef(store.db())) return false;
    (void)upgradeLiveV1Tables(store, false);
    if (!navigating) return true;

    // Only the restored line may contain old deltas. Give its upgraded
    // state a fresh baseline without discarding edits on any other line.
    auto& db = store.db();
    if (!hasStoredRoots(db))
        throw std::runtime_error("legacy checkpoint has no stored history baseline");
    const auto hash = storeCheckpointContent(db, checkpointState(store));
    const auto root = materializeRoot(store, std::nullopt, hash);
    SQLite::Statement move(db, "UPDATE op_branches SET head_seq=? WHERE is_current=1");
    move.bind(1, root);
    if (move.exec() != 1)
        throw std::runtime_error("could not install the upgraded checkpoint");
    syncCurrentRoot(store);
    return true;
}
}  // namespace history_detail

}  // namespace adi
