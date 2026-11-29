// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/retirement_ledger.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace adi::media {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

bool sameSource(const OwnedMediaRetirement& left, const OwnedMediaRetirement& right) {
    return left.relativePath == right.relativePath && left.blake3 == right.blake3;
}

bool sameClaim(const OwnedMediaRevision& left, const OwnedMediaRevision& right) {
    return sameSource(left.source, right.source) && left.revision == right.revision;
}

bool localPath(const fs::path& path) {
    return !path.empty() && !path.has_root_path() && !std::ranges::any_of(path, [](const fs::path& component) {
            return component.empty() || component == "." || component == ".." ||
                   component.native().find(fs::path::value_type{}) != fs::path::string_type::npos;
        });
}

void validateClaim(const OwnedMediaRevision& claim) {
    if (!localPath(claim.source.relativePath) || claim.source.blake3.size() != 64 ||
        claim.source.blake3.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::runtime_error("invalid song-local media ownership proof");
}

fs::path decodePath(const Json& value) {
    const auto text = value.get<std::string>();
    return fs::path(std::u8string(text.begin(), text.end()));
}

void requireTransaction(SQLite::Database& db) {
    if (sqlite3_get_autocommit(db.getHandle()) != 0)
        throw std::logic_error("media retirement ledger requires its caller's project transaction");
}

std::string utf8(const fs::path& path) {
    const auto text = path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

std::uint64_t unsignedInteger(const Json& value) {
    if (!value.is_number_unsigned()) throw std::runtime_error("invalid unsigned retirement-ledger integer");
    return value.get<std::uint64_t>();
}

std::int64_t signedInteger(const Json& value) {
    if (!value.is_number_integer() ||
        (value.is_number_unsigned() && unsignedInteger(value) >
            static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())))
        throw std::runtime_error("invalid signed retirement-ledger integer");
    return value.get<std::int64_t>();
}

std::array<std::int64_t, 2> timestamps(const Json& value) {
    if (!value.is_array() || value.size() != 2)
        throw std::runtime_error("invalid retirement-ledger timestamps");
    return {signedInteger(value[0]), signedInteger(value[1])};
}

Json encode(const OwnedMediaRevision& claim) {
    const auto& revision = claim.revision;
    return Json::array({utf8(claim.source.relativePath), claim.source.blake3,
                        static_cast<unsigned>(revision.identity.scheme), revision.identity.volume,
                        revision.identity.file, revision.identity.fileHigh, revision.size,
                        revision.modified, revision.changed});
}

OwnedMediaRevision decode(const Json& value) {
    if (!value.is_array() || value.size() != 9)
        throw std::runtime_error("invalid retirement-ledger claim");
    const auto scheme = unsignedInteger(value[2]);
    if (scheme > static_cast<unsigned>(FileIdentityScheme::WindowsLegacy64))
        throw std::runtime_error("unknown retirement-ledger native identity");
    OwnedMediaRevision claim{
        {decodePath(value[0]), value[1].get<std::string>()},
        {{unsignedInteger(value[3]), unsignedInteger(value[4]), unsignedInteger(value[5]),
          static_cast<FileIdentityScheme>(scheme)},
         unsignedInteger(value[6]), timestamps(value[7]), timestamps(value[8])}};
    validateClaim(claim);
    return claim;
}

std::vector<MediaRetirementMoveReceipt> decodeReceipts(const Json& values) {
    if (!values.is_array()) throw std::runtime_error("invalid acknowledged retirement moves");
    std::vector<MediaRetirementMoveReceipt> result;
    std::set<fs::path> locations;
    result.reserve(values.size());
    for (const auto& value : values) {
        if (!value.is_array() || value.size() != 2)
            throw std::runtime_error("invalid acknowledged retirement move");
        auto path = decodePath(value[0]);
        auto moved = decode(value[1]);
        if (!localPath(path) || path == moved.source.relativePath || !locations.insert(path).second)
            throw std::runtime_error("invalid or ambiguous vault location");
        result.push_back({std::move(moved.source), std::move(path), moved.revision});
    }
    return result;
}

std::vector<OwnedMediaRevision> decodeClaims(const Json& values) {
    if (!values.is_array()) throw std::runtime_error("invalid retirement-ledger claims");
    std::vector<OwnedMediaRevision> claims;
    claims.reserve(values.size());
    for (const auto& value : values)
        claims.push_back(decode(value));
    return claims;
}

std::optional<Json> readImage(SQLite::Database& db, const std::string& key) {
    SQLite::Statement query(db, "SELECT value FROM main.adi_meta WHERE key=?");
    query.bind(1, key);
    if (!query.executeStep()) return {};
    return Json::parse(query.getColumn(0).getString());
}

Json authorityToken(const FileIdentity& identity, const std::array<std::int64_t, 2>& birth) {
    return Json::array({static_cast<unsigned>(identity.scheme), identity.volume, identity.file, identity.fileHigh, birth});
}

Json* scopeOf(Json& image, const Json& authority) {
    if (!image.is_array() || image.size() != 2 || unsignedInteger(image[0]) != 3 || !image[1].is_array())
        throw std::runtime_error("retirement requires a native-bound ledger; existing metadata was left intact");
    Json* result = nullptr;
    for (auto& scope : image[1]) {
        if (!scope.is_array() || scope.size() != 2 || !scope[0].is_array() || scope[0].size() != 5)
            throw std::runtime_error("invalid media retirement authority");
        if (scope[0] != authority) continue;
        if (result) throw std::runtime_error("duplicate media retirement authority");
        result = &scope[1];
    }
    return result;
}

MediaRetirementLedgerState decodeImage(const Json& image) {
    if (!image.is_array() || image.empty())
        throw std::runtime_error("unsupported media retirement ledger");
    const auto version = unsignedInteger(image[0]);
    if ((version != 1 || image.size() != 3) && (version != 2 || image.size() != 4))
        throw std::runtime_error("unsupported media retirement ledger");
    auto owned = decodeClaims(image[1]);
    std::set<fs::path> locators;
    for (const auto& claim : owned)
        if (!locators.insert(claim.source.relativePath).second)
            throw std::runtime_error("ambiguous locator in media retirement ledger");
    return {std::move(owned), decodeClaims(image[2]),
            version == 2 ? decodeReceipts(image[3]) : std::vector<MediaRetirementMoveReceipt>{}};
}

} // namespace

MediaRetirementLedger::MediaRetirementLedger(std::string metadataKey) : key_(std::move(metadataKey)) {
    if (key_.empty() || key_.find('\0') != std::string::npos)
        throw std::invalid_argument("media retirement ledger requires a distinct metadata key");
}

MediaRetirementLedger MediaRetirementLedger::forStore(std::string metadataKey, const Store& song) {
    if (!song.db_ || !song.fileLease_)
        throw std::runtime_error("media retirement requires a Store with a native database");
    const auto& lease = song.fileLease_;
    std::error_code error;
    const auto birth = lease->birthTime(error);
    if (!birth) throw fs::filesystem_error("cannot prove the retirement database's creation time", lease->path(), error);
    MediaRetirementLedger result(std::move(metadataKey));
    result.authority_ = Authority{song.db_.get(), lease, lease->identity(), *birth};
    result.checkAuthority(*song.db_);
    return result;
}

MediaRetirementLedger MediaRetirementLedger::forReopenedStore(const Store& song) const {
    if (!authority_) return *this;
    auto reopened = forStore(key_, song);
    if (reopened.authority_->identity != authority_->identity || reopened.authority_->birth != authority_->birth)
        throw std::runtime_error("reopened media retirement database has a different native authority");
    return reopened;
}

void MediaRetirementLedger::checkAuthority(SQLite::Database& db) const {
    if (!authority_) return;
    const auto lease = authority_->lease.lock();
    if (!lease || &db != authority_->database)
        throw std::runtime_error("media retirement ledger belongs to a different database connection");
    std::error_code error;
    if (lease->birthTime(error) != authority_->birth)
        throw std::runtime_error("media retirement database was replaced or its creation time could not be proved");
#if !defined(_WIN32)
    int moved = 0;
    if (sqlite3_file_control(db.getHandle(), "main", SQLITE_FCNTL_HAS_MOVED, &moved) != SQLITE_OK || moved)
        throw std::runtime_error("SQLite no longer holds the database bound to this retirement ledger");
#endif
}

MediaRetirementLedgerState MediaRetirementLedger::load(SQLite::Database& db) const {
    checkAuthority(db);
    auto image = readImage(db, key_);
    if (!image) return {};
    if (!authority_) return decodeImage(*image);
    const auto* attached = scopeOf(*image, authorityToken(authority_->identity, authority_->birth));
    return attached ? decodeImage(*attached) : MediaRetirementLedgerState{};
}

void MediaRetirementLedger::save(SQLite::Database& db, const MediaRetirementLedgerState& state) const {
    checkAuthority(db);
    auto owned = Json::array();
    auto pending = Json::array();
    auto acknowledged = Json::array();
    for (const auto& claim : state.owned) owned.push_back(encode(claim));
    for (const auto& claim : state.pending) pending.push_back(encode(claim));
    for (const auto& receipt : state.acknowledged)
        acknowledged.push_back(Json::array({utf8(receipt.storedRelativePath),
                                           encode({receipt.source, receipt.storedRevision})}));
    auto image = Json::array({2, std::move(owned), std::move(pending), std::move(acknowledged)});
    if (authority_) {
        auto stored = readImage(db, key_);
        if (!stored) stored = Json::array({3U, Json::array()});
        const auto token = authorityToken(authority_->identity, authority_->birth);
        if (auto* active = scopeOf(*stored, token)) *active = std::move(image);
        else (*stored)[1].push_back(Json::array({token, std::move(image)}));
        image = std::move(*stored);
    }
    SQLite::Statement update(db, "INSERT INTO main.adi_meta(key,value) VALUES(?,?) "
                                 "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    update.bind(1, key_);
    update.bind(2, image.dump());
    update.exec();
}

bool MediaRetirementLedger::recordPublication(SQLite::Database& db, const OwnedMediaRevision& claim,
                                              const PublishResult& receipt) const {
    requireTransaction(db);
    validateClaim(claim);
    if (receipt.status != PublishStatus::published || !receipt.durabilityConfirmed ||
        receipt.identity != claim.revision.identity)
        return false;
    auto state = load(db);
    const auto found = std::ranges::find_if(state.owned, [&](const auto& owned) {
        return owned.source.relativePath == claim.source.relativePath;
    });
    if (found == state.owned.end())
        state.owned.push_back(claim);
    else
        *found = claim;
    // A new exclusive publication can occupy the old name. The previous
    // inode's already queued intent can still resolve to its private receipt.
    save(db, state);
    return true;
}

void MediaRetirementLedger::stage(SQLite::Database& db, const MediaRetirementPlan& plan) const {
    requireTransaction(db);
    if (!plan) throw std::runtime_error(plan.error);
    if (plan.candidates.empty()) return;
    auto state = load(db);
    bool changed = false;
    for (const auto& candidate : plan.candidates) {
        const auto matches = [&](const auto& stored) { return sameClaim(stored, candidate); };
        if (std::ranges::any_of(state.pending, matches)) continue;
        if (!std::ranges::any_of(state.owned, matches))
            throw std::runtime_error("retirement has no matching managed publication");
        state.pending.push_back(candidate);
        changed = true;
    }
    if (changed) save(db, state);
}

bool MediaRetirementLedger::acknowledgeMove(SQLite::Database& db, const OwnedMediaRevision& candidate,
                                            const MediaRetirementMoveReceipt& receipt) const {
    requireTransaction(db);
    if (!sameSource(candidate.source, receipt.source) ||
        candidate.revision.identity != receipt.storedRevision.identity ||
        candidate.revision.size != receipt.storedRevision.size ||
        !localPath(receipt.storedRelativePath) || receipt.storedRelativePath == candidate.source.relativePath)
        return false;
    auto state = load(db);
    const auto matches = [&](const auto& stored) { return sameClaim(stored, candidate); };
    if (std::erase_if(state.pending, matches) == 0) return false;
    std::erase_if(state.owned, matches);
    std::erase_if(state.acknowledged, [&](const auto& previous) {
        return previous.storedRelativePath == receipt.storedRelativePath;
    });
    state.acknowledged.push_back(receipt);
    save(db, state);
    return true;
}

bool MediaRetirementLedger::forgetRemovedMove(SQLite::Database& db,
                                              const MediaRetirementMoveReceipt& receipt) const {
    requireTransaction(db);
    auto state = load(db);
    if (std::erase(state.acknowledged, receipt) == 0) return false;
    save(db, state);
    return true;
}

} // namespace adi::media
