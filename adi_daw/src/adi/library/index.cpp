// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/library/sample_analysis.hpp"
#include "index.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/audio/io_audit.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <nlohmann/json.hpp>
#include <utf8proc.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <system_error>
#include <thread>
namespace adi::library {
namespace fs = std::filesystem;
using Json = nlohmann::json;
std::optional<std::string> detail::scanName(const fs::path& filename) {
    std::string text;
    try {
        text = media::pathUtf8(filename);
    } catch (const std::system_error&) {
        return std::nullopt;
    }
    // On byte-based filesystems generic_u8string may copy malformed bytes verbatim.
    const auto* data = reinterpret_cast<const utf8proc_uint8_t*>(text.data());
    for (std::size_t i = 0; i < text.size();) {
        utf8proc_int32_t cp = 0;
        const auto bytes = utf8proc_iterate(data + i, static_cast<utf8proc_ssize_t>(text.size() - i), &cp);
        if (bytes <= 0) return std::nullopt;
        i += static_cast<std::size_t>(bytes);
    }
    return text;
}
namespace {
using Key = std::pair<std::string, std::string>;
struct ScanCancelled {};
constexpr std::size_t maxLibraryJsonBytes=256*1024*1024;
constexpr std::size_t annotationJournalSize = 128;
class LibraryJsonGuard final:public nlohmann::json_sax<Json> {
    struct Context {bool object=false;std::set<std::string> keys;};
    std::vector<Context> stack_;
    std::size_t tokens_=0;
    bool token(){return ++tokens_<=16000000;}
    bool begin(bool object){if(stack_.size()>=16 || !token())return false;stack_.push_back({object,{}});return true;}
    bool end(bool object){if(stack_.empty() || stack_.back().object!=object || !token())return false;stack_.pop_back();return true;}
public:
    bool null()override{return token();}
    bool boolean(bool)override{return token();}
    bool number_integer(number_integer_t)override{return token();}
    bool number_unsigned(number_unsigned_t)override{return token();}
    bool number_float(number_float_t,const string_t&)override{return token();}
    bool string(string_t& value)override{return value.size()<=kMaxSampleWarpBytes*2+65536 && token();}
    bool binary(binary_t&)override{return false;}
    bool start_object(std::size_t)override{return begin(true);}
    bool key(string_t& value)override{return !stack_.empty() && stack_.back().object && value.size()<=256 && token() && stack_.back().keys.insert(value).second;}
    bool end_object()override{return end(true);}
    bool start_array(std::size_t)override{return begin(false);}
    bool end_array()override{return end(false);}
    bool parse_error(std::size_t,const std::string&,const nlohmann::detail::exception&)override{return false;}
};
Json libraryJson(const std::string& text) {
    if(text.size()>maxLibraryJsonBytes)throw std::length_error("library JSON exceeds 256 MiB");
    LibraryJsonGuard guard;
    if(!Json::sax_parse(text,&guard))throw std::invalid_argument("invalid, duplicate, excessively deep or oversized library JSON");
    return Json::parse(text);
}

std::optional<std::string> tryNormalized(const std::string& s, bool sensitive) {
    if (s.empty())
        return std::string{};
    if (s.size() > static_cast<std::size_t>(std::numeric_limits<utf8proc_ssize_t>::max()))
        return std::nullopt;
    utf8proc_uint8_t* data = nullptr;
    constexpr auto flags = static_cast<utf8proc_option_t>(UTF8PROC_STABLE | UTF8PROC_COMPOSE);
    const auto n = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(s.data()),
                                static_cast<utf8proc_ssize_t>(s.size()), &data, flags);
    std::unique_ptr<utf8proc_uint8_t, decltype(&std::free)> owned(data, &std::free);
    if (n == UTF8PROC_ERROR_INVALIDUTF8) return std::nullopt;
    if (n < 0) throw std::runtime_error(utf8proc_errmsg(n));
    if (sensitive)
        return std::string(reinterpret_cast<const char*>(data), static_cast<std::size_t>(n));
    // Case-insensitive keys must not expand a single letter into a second
    // filename (for example, German eszett into "ss").
    std::string folded;
    folded.reserve(static_cast<std::size_t>(n));
    utf8proc_ssize_t pos = 0;
    while (pos < n) {
        utf8proc_int32_t cp = -1;
        const auto step = utf8proc_iterate(data + pos, n - pos, &cp);
        if (step <= 0 || cp < 0)
            return std::nullopt;
        pos += step;
        const auto lower = (cp == 0x0130) ? cp : utf8proc_tolower(cp);
        utf8proc_uint8_t encoded[4]{};
        const auto written = utf8proc_encode_char(lower, encoded);
        if (written <= 0)
            return std::nullopt;
        folded.append(reinterpret_cast<const char*>(encoded), static_cast<std::size_t>(written));
    }
    return folded;
}
std::string normalized(const std::string& s, bool sensitive) {
    if (s.size() > static_cast<std::size_t>(std::numeric_limits<utf8proc_ssize_t>::max()))
        throw std::runtime_error("name too long");
    auto mapped = tryNormalized(s, sensitive);
    if (!mapped)
        throw std::runtime_error("invalid UTF-8 name");
    return *mapped;
}
bool validHash(const std::string& hash) {
    return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == std::string::npos;
}
using MetadataSource = audio::SampleKindSource;

bool validBpm(const Json& value) {
    return value.is_number() && std::isfinite(value.get<double>()) && value.get<double>() > 0 && value.get<double>() <= 1000;
}

Json writeKey(SampleKey key) {
    if (key.tonic >= 12) throw std::invalid_argument("invalid sample key");
    return {{"tonic", key.tonic}, {"minor", key.minor}};
}

std::optional<SampleKey> readKey(const Json& value) {
    if (!value.is_object() || value.size() != 2 || !value.contains("tonic") || !value.contains("minor") ||
        !value.at("tonic").is_number_integer() || !value.at("minor").is_boolean()) return {};
    const auto tonic = value.at("tonic");
    if (tonic < 0 || tonic > 11) return {};
    return SampleKey{tonic.get<std::uint8_t>(), value.at("minor").get<bool>()};
}

SampleAnalysisOverrides readAnalysisOverrides(const SQLite::Column& field) {
    try {
        if (field.getBytes() < 0 || static_cast<std::size_t>(field.getBytes()) > kMaxSampleWarpBytes * 2 + 65536)
            return {};
        const auto payload = libraryJson(field.getString());
        if (!payload.is_object()) return {};
        SampleAnalysisOverrides result;
        if (const auto bpm = payload.find("bpm"); bpm != payload.end() && bpm->is_number())
            result.classification.bpm = bpm->get<double>();
        if (const auto tags = payload.find("tags"); tags != payload.end() && tags->is_array())
            for (const auto& tag : *tags) if (tag.is_string()) result.tags.push_back(tag.get<std::string>());
        if (const auto key = payload.find("key"); key != payload.end()) result.key = readKey(*key);
        if (const auto settings = payload.find("sample_settings"); settings != payload.end()) {
            const auto saved = decodeSampleSettings(*settings);
            if (saved)
                result.classification.kind = saved.data->loopEnabled ? audio::SampleKind::Loop : audio::SampleKind::OneShot;
        }
        return result;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception&) {
        return {};
    }
}

const char* writeSource(MetadataSource value) {
    switch (value) {
    case MetadataSource::Detection: return "detected";
    case MetadataSource::Acid: return "acid";
    case MetadataSource::FileTag: return "file";
    case MetadataSource::User: break;
    }
    throw std::invalid_argument("an analysis observation needs a read-only source");
}

MetadataSource readSource(const Json& value) {
    if (value == "detected") return MetadataSource::Detection;
    if (value == "acid") return MetadataSource::Acid;
    if (value == "file") return MetadataSource::FileTag;
    throw std::invalid_argument("invalid sample analysis source");
}

Json writeAnalysisMetadata(const SampleAnalysisMetadata& value) {
    auto result = Json::object();
    if (value.tempoBpm) {
        if (!validBpm(*value.tempoBpm)) throw std::invalid_argument("invalid observed BPM");
        result["tempo"] = {{"bpm", *value.tempoBpm}, {"source", writeSource(value.tempoSource)}};
    }
    if (value.key) {
        if (!std::isfinite(value.keyStrength) || value.keyStrength < 0 || value.keyStrength > 1)
            throw std::invalid_argument("invalid observed key strength");
        result["key"] = {{"value", writeKey(*value.key)}, {"source", writeSource(value.keySource)},
                         {"strength", value.keyStrength}};
    }
    return result;
}

SampleAnalysisMetadata readAnalysisMetadata(const std::string& hash, const Json& value) {
    if (!value.is_object() || value.empty()) throw std::invalid_argument("invalid sample analysis metadata");
    SampleAnalysisMetadata result;
    result.contentHash = hash;
    for (const auto& [name, field] : value.items()) {
        if (name == "tempo" && field.is_object() && field.size() == 2 && validBpm(field.at("bpm"))) {
            result.tempoBpm = field.at("bpm").get<double>();
            result.tempoSource = readSource(field.at("source"));
        } else if (name == "key" && field.is_object() && field.size() == 3 && field.at("strength").is_number()) {
            result.key = readKey(field.at("value"));
            result.keySource = readSource(field.at("source"));
            const auto strength = field.at("strength").get<double>();
            if (!result.key || !std::isfinite(strength) || strength < 0 || strength > 1)
                throw std::invalid_argument("invalid observed key");
            result.keyStrength = static_cast<float>(strength);
        } else {
            throw std::invalid_argument("invalid sample analysis field");
        }
    }
    return result;
}

void mergeExchangedMetadata(SampleAnalysisMetadata& current, const SampleAnalysisMetadata& incoming) {
    if (incoming.tempoBpm && (!current.tempoBpm || incoming.tempoSource >= current.tempoSource)) {
        current.tempoBpm = incoming.tempoBpm;
        current.tempoSource = incoming.tempoSource;
    }
    if (incoming.key && (!current.key || incoming.keySource >= current.keySource)) {
        current.key = incoming.key;
        current.keySource = incoming.keySource;
        current.keyStrength = incoming.keyStrength;
    }
}
// The standard permits file_clock to expose either sys or UTC conversion.
// MSVC supplies to_utc; libstdc++/libc++ supply to_sys. Keep both dependent
// so an unused clock API need not exist on the other implementation.
template<class Clock, class Duration>
auto systemTime(std::chrono::time_point<Clock, Duration> value) {
    if constexpr (requires { Clock::to_sys(value); }) return Clock::to_sys(value);
    else {
        auto utc = Clock::to_utc(value);
        using UtcClock = typename decltype(utc)::clock;
        return UtcClock::to_sys(utc);
    }
}
struct Metadata { std::int64_t size, time; };
// True when the entry vanished after enumeration; every other error throws.
bool vanished(const std::error_code& ec, const char* operation, const fs::path& path) {
    if (!ec) return false;
    if (ec == std::errc::no_such_file_or_directory) return true;
    throw fs::filesystem_error(operation, path, ec);
}
// True when a child entry vanished or refuses access during traversal.
bool skippable(const std::error_code& ec, const char* operation, const fs::path& path) {
    if (!ec) return false;
    if (ec == std::errc::no_such_file_or_directory || detail::isScanAccessDenied(ec)) return true;
    throw fs::filesystem_error(operation, path, ec);
}
// Empty when the file was deleted or renamed (or unreadable during scan).
std::optional<Metadata> presentMetadata(const fs::path& path, bool skipDenied = false) {
    const auto ignore = [&](const std::error_code& ec, const char* operation) {
        return skipDenied ? skippable(ec, operation, path) : vanished(ec, operation, path);
    };
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ignore(ec, "file_size")) return std::nullopt;
    if (size > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max())) throw std::runtime_error("file too large");
    const auto written = fs::last_write_time(path, ec);
    if (ignore(ec, "last_write_time")) return std::nullopt;
    const auto time = std::chrono::duration_cast<std::chrono::nanoseconds>(systemTime(written).time_since_epoch()).count();
    return Metadata{static_cast<std::int64_t>(size), time};
}
Metadata metadata(const fs::path& path) {
    if (const auto found = presentMetadata(path)) return *found;
    throw fs::filesystem_error("file metadata", path, std::make_error_code(std::errc::no_such_file_or_directory));
}
bool sameTime(std::int64_t a, std::int64_t b) {
    // Avoid signed subtraction overflow for malformed/extreme timestamps.
    const auto distance = a >= b ? static_cast<std::uint64_t>(a) - static_cast<std::uint64_t>(b)
                                 : static_cast<std::uint64_t>(b) - static_cast<std::uint64_t>(a);
    return distance <= 2000000000ULL;
}
std::string relativeText(const fs::path& p) {
    if (p.is_absolute()) throw std::runtime_error("content folder must be relative to volume root");
    auto clean = p.lexically_normal();
    while (!clean.empty() && clean.filename().empty()) clean = clean.parent_path();
    for (const auto& part : clean) if (part == "..") throw std::runtime_error("content folder escapes volume");
    return clean.empty() || clean == "." ? "" : media::pathUtf8(clean);
}
}
struct Index::Impl {
    using Observations = std::map<std::string, SampleAnalysisMetadata, std::less<>>;
    std::unique_ptr<SQLite::Database> db;
    fs::path path;
    Hasher hash;
    mutable std::mutex mutex;
    std::mutex lifecycle;
    std::condition_variable cv;
    std::deque<Key> queue;
    std::set<Key> queued;
    std::jthread worker;
    WorkerStats counts;
    bool active = false;
    std::atomic<std::uint64_t> annotationRevision{0};
    std::uint64_t bulkAnnotationRevision = 0;
    std::array<std::array<char, 64>, annotationJournalSize> annotationHashes{};
    Observations observations;

    // The caller holds the database mutex for both inputs.
    SampleAnalysisResolution resolve(std::string_view contentHash, SampleAnalysisOverrides authored) const {
        const auto found = observations.find(contentHash);
        if (found == observations.end()) return {std::move(authored), {}};
        return {std::move(authored), found->second};
    }

    // The database mutex serializes these calls. Publish the revision only
    // after COMMIT, with no allocation that can fail after the durable write.
    void annotationsChanged(std::span<const std::string_view> hashes, bool bulk = false) noexcept {
        auto next = annotationRevision.load(std::memory_order_relaxed);
        if (bulk) {
            bulkAnnotationRevision = ++next;
        } else {
            for (const auto changedHash : hashes) {
                auto& entry = annotationHashes[static_cast<std::size_t>(next % annotationHashes.size())];
                std::copy(changedHash.begin(), changedHash.end(), entry.begin());
                ++next;
            }
        }
        annotationRevision.store(next, std::memory_order_release);
    }

    void enqueue(const Key& key) {
        const auto [position, inserted] = queued.insert(key);
        if (!inserted) return;
        try {
            queue.push_back(key);
        } catch (...) {
            queued.erase(position);
            throw;
        }
    }
    void run(std::stop_token stop) {
        const bool priority = lowerWorkerPriority();
        std::unique_lock lock(mutex); counts.lowPriority = priority;
        while (!stop.stop_requested()) {
            cv.wait(lock, [&] { return stop.stop_requested() || !queue.empty(); });
            if (stop.stop_requested()) break;
            const auto key = queue.front(); queue.pop_front(); active = true; bool rescheduled = false;
            try {
                fs::path source; std::int64_t size = 0, time = 0, generation = 0; bool found = false;
                {
                    SQLite::Statement q(*db, "SELECT v.root,f.rel_path,f.size,f.mtime,f.generation FROM files f JOIN volumes v ON f.volume=v.id WHERE f.volume=? AND f.path_key=? AND f.hash IS NULL AND f.present=1");
                    q.bind(1,key.first); q.bind(2,key.second);
                    if (q.executeStep()) {
                        source = media::pathFromUtf8(q.getColumn(0).getString()) / media::pathFromUtf8(q.getColumn(1).getString());
                        size = q.getColumn(2).getInt64(); time = q.getColumn(3).getInt64(); generation = q.getColumn(4).getInt64(); found = true;
                    }
                }
                if (found) {
                    lock.unlock();
                    media::HashResult result; std::string failure;
                    try {
                        const auto before = metadata(source);
                        if (before.size != size || before.time != time) throw std::runtime_error("file changed before hashing; rescan needed");
                        result = hash(source, stop);
                        if (!result) throw std::runtime_error(stop.stop_requested() ? "cancelled" : "hash read failed");
                        const auto after = metadata(source);
                        if (after.size != size || after.time != time) throw std::runtime_error("file changed during hashing; rescan needed");
                        if (!validHash(result.hex)) throw std::runtime_error("hasher returned invalid digest");
                    } catch (const std::exception& e) { failure = e.what(); }
                    lock.lock();
                    if (!stop.stop_requested()) {
                        if (failure.empty()) ++counts.hashed; else ++counts.failed;
                        SQLite::Statement update(*db,"UPDATE files SET hash=?,error=? WHERE volume=? AND path_key=? AND generation=? AND present=1");
                        if (failure.empty()) update.bind(1,result.hex); else update.bind(1);
                        update.bind(2,failure); update.bind(3,key.first); update.bind(4,key.second); update.bind(5,generation); update.exec();
                        // A concurrent scan changed this row; schedule its new metadata.
                        SQLite::Statement again(*db,"SELECT 1 FROM files WHERE volume=? AND path_key=? AND generation<>? AND hash IS NULL AND present=1");
                        again.bind(1,key.first); again.bind(2,key.second); again.bind(3,generation);
                        if (again.executeStep()) { queued.erase(key); enqueue(key); rescheduled = true; }
                    }
                }
            } catch (const std::exception&) { ++counts.failed; }
            // Keep a rescheduled key in the set while its queued copy remains.
            if (!rescheduled) queued.erase(key);
            active = false; cv.notify_all();
        }
        active = false; cv.notify_all();
    }
};
Index::Index(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
Index::~Index() { cancel(); }
std::unique_ptr<Index> Index::open(const fs::path& path, std::string& error, bool autoStart, Hasher testHasher) {
    try {
        if (path.empty()) throw std::runtime_error("library path is empty");
        const auto absolute = fs::absolute(path); fs::create_directories(absolute.parent_path());
        auto p = std::make_unique<Impl>(); p->path = fs::weakly_canonical(absolute);
        p->hash = testHasher ? std::move(testHasher) : Hasher([](const fs::path& file, std::stop_token stop) { return media::blake3File(file,stop); });
        p->db = std::make_unique<SQLite::Database>(media::pathUtf8(absolute),SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        p->db->setBusyTimeout(5000);
        const auto app = p->db->execAndGet("PRAGMA application_id").getInt();
        const auto ver = p->db->execAndGet("PRAGMA user_version").getInt();
        const bool fresh = app == 0 && ver == 0 && p->db->execAndGet("SELECT COUNT(*) FROM sqlite_master WHERE name NOT LIKE 'sqlite_%'").getInt() == 0;
        if (!fresh && (app != applicationId || ver != version)) throw std::runtime_error("not a supported library database");
        if (fresh) {
            SQLite::Transaction tx(*p->db);
            p->db->exec("CREATE TABLE volumes(id TEXT PRIMARY KEY,root TEXT NOT NULL,case_sensitive INTEGER NOT NULL) STRICT;"
                "CREATE TABLE files(volume TEXT NOT NULL REFERENCES volumes(id),path_key TEXT NOT NULL,rel_path TEXT NOT NULL,size INTEGER NOT NULL,mtime INTEGER NOT NULL,hash TEXT,error TEXT NOT NULL DEFAULT '',present INTEGER NOT NULL DEFAULT 1,generation INTEGER NOT NULL DEFAULT 1,PRIMARY KEY(volume,path_key)) STRICT, WITHOUT ROWID;"
                "CREATE INDEX files_hash ON files(hash);"
                "CREATE TABLE annotations(hash TEXT PRIMARY KEY,payload TEXT NOT NULL) STRICT;"
                "PRAGMA application_id=1094994252; PRAGMA user_version=1;");
            tx.commit();
        }
        p->db->exec("PRAGMA journal_mode=WAL; PRAGMA foreign_keys=ON;");
        auto result = std::unique_ptr<Index>(new Index(std::move(p)));
        if (autoStart) result->start();
        error.clear(); return result;
    } catch (const std::exception& e) { error=e.what(); return {}; }
}
void Index::start() {
    std::lock_guard life(impl_->lifecycle); std::lock_guard lock(impl_->mutex);
    if (impl_->worker.joinable()) return;
    SQLite::Statement pending(*impl_->db,"SELECT volume,path_key FROM files WHERE hash IS NULL AND present=1");
    while (pending.executeStep()) impl_->enqueue({pending.getColumn(0).getString(),pending.getColumn(1).getString()});
    impl_->worker = std::jthread([this](std::stop_token stop){ impl_->run(stop); });
}
void Index::cancel() {
    std::lock_guard life(impl_->lifecycle);
    if (impl_->worker.joinable()) {
        // Change the wait predicate under its mutex: otherwise notification
        // can arrive between predicate evaluation and entering cv.wait.
        { std::lock_guard lock(impl_->mutex); impl_->worker.request_stop(); }
        impl_->cv.notify_all(); impl_->worker.join();
    }
    std::lock_guard lock(impl_->mutex); impl_->queue.clear(); impl_->queued.clear(); impl_->cv.notify_all();
}
void Index::waitIdle() {
    std::unique_lock lock(impl_->mutex);
    impl_->cv.wait(lock,[&]{return impl_->queue.empty() && !impl_->active;});
}
WorkerStats Index::stats() const { std::lock_guard lock(impl_->mutex); return impl_->counts; }
ScanResult Index::scan(const Volume &volume, const fs::path &relativeFolder, std::stop_token stop,
                       ScanObserver observer) {
    ScanResult result;
    ScanProgress progress;
    const auto checkpoint = [&] {
        if (stop.stop_requested())
            throw ScanCancelled{};
    };
    const auto report = [&] {
        checkpoint();
        if (observer) {
            try {
                observer(progress);
            } catch (const std::exception &e) {
                throw std::runtime_error(std::string("Library scan progress observer failed: ") +
                                         e.what());
            } catch (...) {
                throw std::runtime_error("Library scan progress observer failed");
            }
        }
        checkpoint();
    };
    try {
        checkpoint();
        if (volume.id.empty()) throw std::runtime_error("volume identity is empty");
        const auto folder = relativeText(relativeFolder);
        const auto root = fs::canonical(volume.root);
        const auto start = folder.empty() ? root : root / media::pathFromUtf8(folder);
        auto componentPath = root;
        for (const auto& part : media::pathFromUtf8(folder)) {
            checkpoint();
            componentPath /= part;
            if (fs::is_symlink(fs::symlink_status(componentPath))) throw std::runtime_error("content folder traverses symlink");
        }
        const auto canonicalStart = fs::canonical(start);
        struct Item { std::string path,key; Metadata meta; };
        std::vector<Item> items; std::set<std::string> keys;
        std::vector<fs::path> foundDirectories;
        report();
        std::vector<fs::directory_iterator> directories;
        directories.emplace_back(start);
        const fs::directory_iterator end;
        while (!directories.empty()) {
            checkpoint();
            auto& parent = directories.back();
            if (parent == end) {
                directories.pop_back();
                continue;
            }
            const auto file = *parent;
            std::error_code ec;
            parent.increment(ec);
            if (directories.size() == 1) {
                if (ec)
                    throw fs::filesystem_error("read directory", start, ec);
            } else {
                (void)skippable(ec, "read directory", file.path().parent_path());
            }
            ++progress.visited;
            const auto status = file.symlink_status(ec);
            if (skippable(ec, "file status", file.path())) {
                report();
                continue;
            }
            if (fs::is_directory(status)) {
                report();
                if (!detail::scanName(file.path().filename())) continue;
                // Recheck after the observer. A removed or unreadable child must not close
                // its surviving parent iterator or follow a replacement symlink.
                const auto current = fs::symlink_status(file.path(), ec);
                if (!skippable(ec, "directory status", file.path()) && fs::is_directory(current)) {
                    fs::directory_iterator child(file.path(), ec);
                    if (!skippable(ec, "open directory", file.path())) {
                        foundDirectories.push_back(file.path().lexically_relative(root));
                        if (child != end)
                            directories.push_back(std::move(child));
                    }
                }
                continue;
            }
            if (!fs::is_regular_file(status)) {
                report();
                continue;
            }
            const auto path = file.path();
            std::string rel, full;
            try {
                rel = media::pathUtf8(path.lexically_relative(root));
                full = media::pathUtf8(path);
            } catch (const std::system_error&) {
                report();
                continue;
            }
            if (rel == ".adi-volume-id" || rel.starts_with(".adi-volume-probe-")) {
                report();
                continue;
            }
            const auto database = media::pathUtf8(impl_->path);
            if (full == database || full == database + "-wal" || full == database + "-shm") {
                report();
                continue;
            }
            const auto key = tryNormalized(rel, volume.caseSensitive);
            if (!key) {
                report();
                continue;
            }
            // A file gone or unreadable since enumeration stays out of keys: publication marks it missing.
            const auto meta = presentMetadata(path, true);
            if (!meta) {
                report();
                continue;
            }
            if (!keys.insert(*key).second) throw std::runtime_error("ambiguous normalized filenames: " + rel);
            items.push_back({rel, *key, *meta});
            ++progress.files;
            report();
        }
        const auto verifyScanRoot = [&] {
            std::error_code rootEc;
            const auto rootStatus = fs::symlink_status(start, rootEc);
            if (rootEc || !fs::is_directory(rootStatus))
                throw fs::filesystem_error("read directory", start,
                                           rootEc ? rootEc : std::make_error_code(std::errc::no_such_file_or_directory));
            const auto currentCanonical = fs::canonical(start, rootEc);
            if (rootEc || currentCanonical != canonicalStart)
                throw fs::filesystem_error("read directory", start,
                                           rootEc ? rootEc : std::make_error_code(std::errc::no_such_file_or_directory));
        };
        progress.phase = ScanProgress::Phase::Publishing;
        report();
        verifyScanRoot();
        std::unique_lock lock(impl_->mutex, std::defer_lock);
        if (stop.stop_possible()) {
            while (!lock.try_lock()) {
                checkpoint();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        } else
            lock.lock();
        checkpoint();
        SQLite::Transaction tx(*impl_->db);
        {
            SQLite::Statement existing(*impl_->db,"SELECT case_sensitive FROM volumes WHERE id=?"); existing.bind(1,volume.id);
            if (existing.executeStep() && (existing.getColumn(0).getInt()!=0) != volume.caseSensitive) throw std::runtime_error("volume case behavior changed; explicit rebuild needed");
            SQLite::Statement q(*impl_->db,"INSERT INTO volumes VALUES(?,?,?) ON CONFLICT(id) DO UPDATE SET root=excluded.root WHERE root<>excluded.root");
            q.bind(1,volume.id); q.bind(2,media::pathUtf8(root)); q.bind(3,volume.caseSensitive?1:0); q.exec();
        }
        const auto prefix = folder.empty() ? std::string{} : normalized(folder,volume.caseSensitive)+"/";
        SQLite::Statement old(*impl_->db,"SELECT size,mtime,hash,rel_path,present FROM files WHERE volume=? AND path_key=?");
        SQLite::Statement keep(*impl_->db,"UPDATE files SET rel_path=?,present=1 WHERE volume=? AND path_key=?");
        SQLite::Statement change(*impl_->db,"INSERT INTO files(volume,path_key,rel_path,size,mtime) VALUES(?,?,?,?,?) ON CONFLICT(volume,path_key) DO UPDATE SET rel_path=excluded.rel_path,size=excluded.size,mtime=excluded.mtime,hash=NULL,error='',present=1,generation=files.generation+1");
        std::vector<Key> pending;
        for (const auto& item : items) {
            checkpoint();
            ++result.files; old.reset(); old.clearBindings(); old.bind(1,volume.id); old.bind(2,item.key);
            const bool found = old.executeStep();
            // A previous index may have expanded a character in its key. Do
            // not reuse that file's hash for a distinct, equally sized sibling.
            const bool unchanged = found && !old.getColumn(2).isNull() &&
                old.getColumn(0).getInt64() == item.meta.size && sameTime(old.getColumn(1).getInt64(),item.meta.time) &&
                (old.getColumn(3).getString() == item.path ||
                 normalized(old.getColumn(3).getString(),volume.caseSensitive) == item.key);
            if (unchanged) {
                ++result.unchanged;
                if (old.getColumn(3).getString()!=item.path || old.getColumn(4).getInt()==0) {
                    keep.reset(); keep.bind(1,item.path); keep.bind(2,volume.id); keep.bind(3,item.key); keep.exec();
                }
            } else {
                change.reset(); change.bind(1,volume.id); change.bind(2,item.key); change.bind(3,item.path); change.bind(4,item.meta.size); change.bind(5,item.meta.time); change.exec();
                pending.emplace_back(volume.id,item.key); ++result.queued;
            }
        }
        // Range uses the composite primary key, including for a partial scan.
        // A trailing slash's successor is '0'; all descendants sort between.
        std::string upper = prefix;
        if (!upper.empty()) upper.back() = '0';
        SQLite::Statement prior(*impl_->db, prefix.empty()
            ? "SELECT path_key FROM files WHERE volume=? AND present=1"
            : "SELECT path_key FROM files WHERE volume=? AND path_key>=? AND path_key<? AND present=1");
        prior.bind(1,volume.id);
        if (!prefix.empty()) { prior.bind(2,prefix); prior.bind(3,upper); }
        SQLite::Statement missing(*impl_->db,"UPDATE files SET present=0 WHERE volume=? AND path_key=?");
        while (prior.executeStep()) {
            checkpoint();
            const auto key=prior.getColumn(0).getString();
            if (!keys.contains(key)) { missing.reset(); missing.bind(1,volume.id); missing.bind(2,key); missing.exec(); }
        }
        // Stage the fallible queue writes before commit, while the worker is
        // excluded by the database mutex. A refusal removes only these jobs.
        const auto beforeQueue=impl_->queue.size();
        try {
            for (const auto& key : pending) {
                checkpoint();
                impl_->enqueue(key);
            }
            checkpoint();
            verifyScanRoot();
            tx.commit();
        } catch (...) {
            while (impl_->queue.size() > beforeQueue) {
                impl_->queued.erase(impl_->queue.back());
                impl_->queue.pop_back();
            }
            throw;
        }
        result.directories = std::move(foundDirectories);
        result.ok=true; impl_->cv.notify_all(); return result;
    } catch (const ScanCancelled &) {
        // The transaction and mutex have already unwound. These are committed
        // counts: cancelled publication never advertises queued/hash work.
        result.files = result.unchanged = result.queued = 0;
        result.cancelled = true;
        result.error = "Library scan cancelled";
        return result;
    } catch (const std::exception &e) {
        // A failed publication rolled back: no rows were committed or queued.
        result.files = result.unchanged = result.queued = 0;
        result.error = e.what();
        return result;
    }
}
bool Index::editTag(const std::string &volume, const std::string &relative, const std::string &tag,
                    bool assigned, std::string &error) {
    if (audio::onAudioThread)
        return false;
    try {
        const auto name = normalized(tag, true);
        if (name.empty())
            throw std::runtime_error("Choose a tag name.");
        fs::path file;
        std::int64_t generation = 0, size = 0, time = 0;
        std::string key;
        {
            std::lock_guard lock(impl_->mutex);
            SQLite::Statement read(*impl_->db, "SELECT v.root,f.path_key,f.generation,f.size,f.mtime FROM files f "
                "JOIN volumes v ON v.id=f.volume WHERE f.volume=? AND f.rel_path=? AND f.present=1");
            read.bind(1, volume);
            read.bind(2, relative);
            if (!read.executeStep())
                throw std::runtime_error("Rescan the file's folder before tagging it.");
            file = media::pathFromUtf8(read.getColumn(0).getString()) / media::pathFromUtf8(relative);
            key = read.getColumn(1).getString();
            generation = read.getColumn(2).getInt64();
            size = read.getColumn(3).getInt64();
            time = read.getColumn(4).getInt64();
        }
        const auto before = metadata(file);
        const auto result = media::blake3File(file);
        const auto after = metadata(file);
        if (!result || before.size != size || after.size != size || before.time != time || after.time != time)
            throw std::runtime_error("The file changed. Rescan before editing its tags.");
        std::lock_guard lock(impl_->mutex);
        SQLite::Transaction tx(*impl_->db, SQLite::TransactionBehavior::IMMEDIATE);
        SQLite::Statement update(*impl_->db, "UPDATE files SET hash=?,error='' WHERE volume=? AND path_key=? "
                                            "AND generation=? AND present=1");
        update.bind(1, result.hex);
        update.bind(2, volume);
        update.bind(3, key);
        update.bind(4, generation);
        if (update.exec() != 1)
            throw std::runtime_error("The indexed file changed while tagging it.");
        Json payload = {{"tags", Json::array()}, {"bpm", nullptr}, {"rating", nullptr}};
        SQLite::Statement read(*impl_->db, "SELECT payload FROM annotations WHERE hash=?");
        read.bind(1, result.hex);
        if (read.executeStep())
            payload = libraryJson(read.getColumn(0).getString());
        auto tags = payload.at("tags").get<std::set<std::string>>();
        if (assigned)
            tags.insert(name);
        else
            tags.erase(name);
        payload["tags"] = tags;
        const auto serialized = payload.dump();
        if (serialized.size() > kMaxSampleWarpBytes * 2 + 65536)
            throw std::length_error("sample annotation exceeds bounds");
        SQLite::Statement put(*impl_->db, "INSERT INTO annotations VALUES(?,?) "
                                          "ON CONFLICT(hash) DO UPDATE SET payload=excluded.payload");
        put.bind(1, result.hex);
        put.bind(2, serialized);
        put.exec();
        tx.commit();
        const std::string_view changed = result.hex;
        impl_->annotationsChanged({&changed, 1});
        error.clear();
        return true;
    } catch (const std::exception &problem) {
        error = problem.what();
        return false;
    }
}
std::vector<Entry> Index::entries() const {
    std::lock_guard lock(impl_->mutex); std::vector<Entry> result;
    SQLite::Statement q(*impl_->db, "SELECT volume,rel_path,size,mtime,coalesce(f.hash,''),error,present,a.payload "
                                    "FROM files f LEFT JOIN annotations a ON a.hash=f.hash ORDER BY volume,path_key");
    while (q.executeStep()) {
        result.push_back({q.getColumn(0).getString(), q.getColumn(1).getString(), q.getColumn(4).getString(),
                          q.getColumn(5).getString(), static_cast<std::uintmax_t>(q.getColumn(2).getInt64()),
                          q.getColumn(3).getInt64(), q.getColumn(6).getInt() != 0});
        if (!q.getColumn(7).isNull())
            result.back().tags = readAnalysisOverrides(q.getColumn(7)).tags;
    }
    return result;
}
SampleAnalysisOverrides Index::analysisOverrides(const std::string& hash) const {
    if (audio::onAudioThread) return {};
    return analysisResolution(hash).authored;
}
SampleAnalysisResolution Index::analysisResolution(const std::string& hash) const {
    if (audio::onAudioThread || !validHash(hash)) return {};
    try {
        std::lock_guard lock(impl_->mutex);
        SQLite::Statement query(*impl_->db, "SELECT payload FROM annotations WHERE hash=?");
        query.bind(1, hash);
        auto authored = query.executeStep() ? readAnalysisOverrides(query.getColumn(0)) : SampleAnalysisOverrides{};
        return impl_->resolve(hash, std::move(authored));
    } catch (const std::exception&) {
        return {};
    }
}
SampleAnalysisResolutionChanges Index::analysisResolutionSince(std::uint64_t revision) const {
    if (audio::onAudioThread || revision == impl_->annotationRevision.load(std::memory_order_acquire))
        return {revision, false, {}};
    try {
        std::lock_guard lock(impl_->mutex);
        SampleAnalysisResolutionChanges result;
        result.revision = impl_->annotationRevision.load(std::memory_order_relaxed);
        result.fullSnapshot = revision > result.revision || revision < impl_->bulkAnnotationRevision ||
                              result.revision - revision > annotationJournalSize;
        if (result.fullSnapshot) {
            result.entries.reserve(impl_->observations.size());
            for (const auto& [hash, metadata] : impl_->observations)
                result.entries.emplace_back(hash, SampleAnalysisResolution{{}, metadata});
            const auto observedCount = static_cast<std::ptrdiff_t>(result.entries.size());
            SQLite::Statement query(*impl_->db, "SELECT hash,payload FROM annotations");
            while (query.executeStep()) {
                auto authored = readAnalysisOverrides(query.getColumn(1));
                if (authored.empty()) continue;
                auto hash = query.getColumn(0).getString();
                // The observed rows came from an ordered map. Merge authored
                // fields with that prefix even after appending authored-only rows.
                const auto end = result.entries.begin() + observedCount;
                const auto found = std::lower_bound(result.entries.begin(), end, hash,
                    [](const auto& entry, const std::string& key) { return entry.first < key; });
                if (found != end && found->first == hash) found->second.authored = std::move(authored);
                else result.entries.emplace_back(std::move(hash), SampleAnalysisResolution{std::move(authored), {}});
            }
        } else {
            std::set<std::string> changed;
            for (auto entry = revision; entry < result.revision; ++entry) {
                const auto& hash = impl_->annotationHashes[static_cast<std::size_t>(entry % annotationJournalSize)];
                changed.emplace(hash.data(), hash.size());
            }
            SQLite::Statement query(*impl_->db, "SELECT payload FROM annotations WHERE hash=?");
            for (const auto& hash : changed) {
                query.bind(1, hash);
                auto authored = query.executeStep() ? readAnalysisOverrides(query.getColumn(0)) : SampleAnalysisOverrides{};
                result.entries.emplace_back(hash, impl_->resolve(hash, std::move(authored)));
                query.reset();
            }
        }
        return result;
    } catch (const std::exception&) {
        // Keep the old publication and retry the same revision on the next poll.
        return {revision, false, {}};
    }
}
SampleSettingsResult Index::sampleSettings(const std::string& hash) const {
    if(audio::onAudioThread)return {SampleSettingsProblem::Realtime,{},{}};
    if(!validHash(hash))return {SampleSettingsProblem::Invalid,"invalid sample content hash",{}};
    try {
        std::lock_guard lock(impl_->mutex);
        SQLite::Statement query(*impl_->db,"SELECT payload FROM annotations WHERE hash=?");query.bind(1,hash);
        if(!query.executeStep())return {SampleSettingsProblem::Missing,{},{}};
        const auto field=query.getColumn(0);
        if(field.getBytes()<0 || static_cast<std::size_t>(field.getBytes())>kMaxSampleWarpBytes*2+65536)return {SampleSettingsProblem::Resource,"sample annotation exceeds bounds",{}};
        const auto payload=libraryJson(field.getString());
        if(!payload.is_object())return {SampleSettingsProblem::Invalid,"invalid library annotation",{}};
        if(!payload.contains("sample_settings"))return {SampleSettingsProblem::Missing,{},{}};
        return decodeSampleSettings(payload.at("sample_settings"));
    }catch(const std::bad_alloc&){return {SampleSettingsProblem::Resource,{},{}};}
    catch(const std::exception& e){return {SampleSettingsProblem::Database,e.what(),{}};}
}
SampleSettingsProblem Index::saveSampleSettings(const std::string& hash,const SampleSettings& settings,std::string& error) {
    if(audio::onAudioThread)return SampleSettingsProblem::Realtime;
    if(!validHash(hash)){error="invalid sample content hash";return SampleSettingsProblem::Invalid;}
    const auto valid=validateSampleSettings(settings,error);if(valid!=SampleSettingsProblem::None)return valid;
    try {
        const auto encoded=encodeSampleSettings(settings);
        std::lock_guard lock(impl_->mutex);SQLite::Transaction transaction(*impl_->db,SQLite::TransactionBehavior::IMMEDIATE);
        Json payload={{"tags",Json::array()},{"bpm",nullptr},{"rating",nullptr}};
        SQLite::Statement query(*impl_->db,"SELECT payload FROM annotations WHERE hash=?");query.bind(1,hash);
        if(query.executeStep()) {
            const auto field=query.getColumn(0);
            if(field.getBytes()<0 || static_cast<std::size_t>(field.getBytes())>kMaxSampleWarpBytes*2+65536){error="sample annotation exceeds bounds";return SampleSettingsProblem::Resource;}
            payload=libraryJson(field.getString());if(!payload.is_object()){error="invalid library annotation";return SampleSettingsProblem::Invalid;}
            if(payload.contains("sample_settings")) {
                const auto old=decodeSampleSettings(payload.at("sample_settings"));
                if(!old){error="existing sample settings are not editable: "+old.error;return old.problem;}
                if(payload.at("sample_settings")==encoded){transaction.commit();error.clear();return SampleSettingsProblem::None;}
            }
        }
        payload["sample_settings"]=encoded;
        SQLite::Statement put(*impl_->db,"INSERT INTO annotations(hash,payload) VALUES(?,?) ON CONFLICT(hash) DO UPDATE SET payload=excluded.payload");const auto serialized=payload.dump();if(serialized.size()>kMaxSampleWarpBytes*2+65536){error="sample annotation exceeds bounds";return SampleSettingsProblem::Resource;}
        put.bind(1,hash);put.bind(2,serialized);put.exec();transaction.commit();
        impl_->annotationsChanged(std::array{std::string_view(hash)});
        error.clear();return SampleSettingsProblem::None;
    }catch(const std::bad_alloc&){return SampleSettingsProblem::Resource;}
    catch(const std::exception& e){error=e.what();return SampleSettingsProblem::Database;}
}
SampleSettingsProblem Index::clearSampleSettings(const std::string& hash,std::string& error) {
    if(audio::onAudioThread)return SampleSettingsProblem::Realtime;
    if(!validHash(hash)){error="invalid sample content hash";return SampleSettingsProblem::Invalid;}
    try {
        std::lock_guard lock(impl_->mutex);SQLite::Transaction transaction(*impl_->db,SQLite::TransactionBehavior::IMMEDIATE);
        bool changed = false;
        SQLite::Statement query(*impl_->db,"SELECT payload FROM annotations WHERE hash=?");query.bind(1,hash);
        if(query.executeStep()) {
            const auto field=query.getColumn(0);
            if(field.getBytes()<0 || static_cast<std::size_t>(field.getBytes())>kMaxSampleWarpBytes*2+65536){error="sample annotation exceeds bounds";return SampleSettingsProblem::Resource;}
            auto payload=libraryJson(field.getString());if(!payload.is_object()){error="invalid library annotation";return SampleSettingsProblem::Invalid;}
            if(payload.erase("sample_settings")) {
                SQLite::Statement update(*impl_->db,"UPDATE annotations SET payload=? WHERE hash=?");update.bind(1,payload.dump());update.bind(2,hash);update.exec();
                changed = true;
            }
        }
        transaction.commit();
        if (changed) impl_->annotationsChanged(std::array{std::string_view(hash)});
        error.clear();return SampleSettingsProblem::None;
    }catch(const std::bad_alloc&){return SampleSettingsProblem::Resource;}
    catch(const std::exception& e){error=e.what();return SampleSettingsProblem::Database;}
}
std::string Index::exportJson(std::span<const SampleAnalysisMetadata> observations) const {
    if(audio::onAudioThread)return {};
    std::lock_guard lock(impl_->mutex); Json media = Json::object();
    SQLite::Statement q(*impl_->db,"SELECT hash,payload FROM annotations ORDER BY hash");
    int exchangeVersion = 1;
    while(q.executeStep()) {
        auto payload=libraryJson(q.getColumn(1).getString());
        if (payload.contains("key")) exchangeVersion = 3;
        else if (payload.contains("sample_settings")) exchangeVersion = std::max(exchangeVersion, 2);
        media[q.getColumn(0).getString()]=std::move(payload);
    }
    for (const auto& observation : observations) {
        if (!validHash(observation.contentHash)) throw std::invalid_argument("invalid analysis content hash");
        auto metadata = writeAnalysisMetadata(observation);
        if (metadata.empty()) continue;
        auto& fields = media[observation.contentHash];
        if (fields.contains("analysis_metadata")) throw std::invalid_argument("duplicate analysis content hash");
        fields["analysis_metadata"] = std::move(metadata);
        exchangeVersion = 3;
    }
    auto encoded=Json{{"version",exchangeVersion},{"media",std::move(media)}}.dump(2);
    if(encoded.size()>maxLibraryJsonBytes)throw std::length_error("library JSON export exceeds 256 MiB");
    return encoded;
}
bool Index::importJson(const std::string& text,std::string& error,std::vector<SampleAnalysisMetadata>* observations) {
    if(audio::onAudioThread)return false;
    try {
        const auto document=libraryJson(text);
        if (!document.is_object() || document.size()!=2 || !document.at("version").is_number_integer() ||
            document.at("version") < 1 || document.at("version") > 3 || !document.at("media").is_object())
            throw std::runtime_error("invalid library JSON envelope");
        const auto exchangeVersion = document.at("version").get<int>();
        std::vector<SampleAnalysisMetadata> received;
        Impl::Observations stagedObservations;
        std::array<std::string_view, annotationJournalSize> changed{};
        std::size_t changedCount = 0;
        bool bulk = false;
        std::lock_guard lock(impl_->mutex); SQLite::Transaction tx(*impl_->db,SQLite::TransactionBehavior::IMMEDIATE);
        for (const auto& [hash, incoming] : document.at("media").items()) {
            if (!validHash(hash) || !incoming.is_object()) throw std::runtime_error("metadata must be keyed by BLAKE3 hash");
            const bool updateAuthored = incoming.size() != 1 || !incoming.contains("analysis_metadata");
            Json merged;
            if (updateAuthored) {
                merged = {{"tags",Json::array()},{"bpm",nullptr},{"rating",nullptr}};
                SQLite::Statement old(*impl_->db,"SELECT payload FROM annotations WHERE hash=?");old.bind(1,hash);
                if (old.executeStep()) {
                    const auto field=old.getColumn(0);if(field.getBytes()<0 || static_cast<std::size_t>(field.getBytes())>kMaxSampleWarpBytes*2+65536)throw std::length_error("sample annotation exceeds bounds");
                    merged=libraryJson(field.getString());
                }
            }
            bool updateObservation = false;
            for(const auto& [key,value] : incoming.items()) {
                if (key == "analysis_metadata") {
                    if (exchangeVersion != 3) throw std::runtime_error("analysis metadata requires library JSON version 3");
                    auto imported = readAnalysisMetadata(hash, value);
                    if (observations) received.push_back(imported);
                    const auto previous = impl_->observations.find(hash);
                    if (previous == impl_->observations.end()) {
                        stagedObservations.emplace(hash, std::move(imported));
                        updateObservation = true;
                    } else {
                        auto nextObservation = previous->second;
                        mergeExchangedMetadata(nextObservation, imported);
                        if (nextObservation != previous->second) {
                            stagedObservations.emplace(hash, std::move(nextObservation));
                            updateObservation = true;
                        }
                    }
                    continue;
                }
                if (key=="tags") {
                    if(!value.is_array()) throw std::runtime_error("tags must be an array");
                    std::set<std::string> tags=merged.at("tags").get<std::set<std::string>>();
                    for(const auto& tag:value) { if(!tag.is_string()) throw std::runtime_error("tag must be text"); tags.insert(normalized(tag.get<std::string>(),true)); }
                    merged["tags"]=tags;
                } else if(key=="bpm") {
                    if(!value.is_null() && !validBpm(value)) throw std::runtime_error("invalid BPM");
                    merged[key]=value;
                } else if (key=="key") {
                    if (exchangeVersion != 3) throw std::runtime_error("authored key requires library JSON version 3");
                    if (value.is_null()) merged.erase(key);
                    else if (const auto parsed = readKey(value)) merged[key] = writeKey(*parsed);
                    else throw std::runtime_error("invalid authored key");
                } else if(key=="rating") {
                    if(!value.is_null() && (!value.is_number_integer() || value.get<std::int64_t>()<0 || value.get<std::int64_t>()>5)) throw std::runtime_error("invalid rating");
                    merged[key]=value;
                } else if(key=="sample_settings") {
                    if(exchangeVersion<2)throw std::runtime_error("sample defaults require library JSON version 2 or later");
                    const auto decoded=decodeSampleSettings(value);if(!decoded)throw std::runtime_error("invalid imported sample defaults: "+decoded.error);
                    if(merged.contains(key)) {
                        const auto oldSettings=decodeSampleSettings(merged.at(key));if(!oldSettings)throw std::runtime_error("existing sample defaults are not editable by this version");
                    }
                    merged[key]=encodeSampleSettings(*decoded.data);
                } else throw std::runtime_error("unknown metadata field");
            }
            if (updateAuthored) {
                SQLite::Statement put(*impl_->db,"INSERT INTO annotations VALUES(?,?) ON CONFLICT(hash) DO UPDATE SET payload=excluded.payload"); const auto serialized=merged.dump();if(serialized.size()>kMaxSampleWarpBytes*2+65536)throw std::length_error("sample annotation exceeds bounds");
                put.bind(1,hash);put.bind(2,serialized);put.exec();
            }
            if (!updateAuthored && !updateObservation) continue;
            if (changedCount < changed.size()) changed[changedCount++] = hash;
            else bulk = true;
        }
        tx.commit();
        // Node transfer and replacing an existing value require no allocation.
        // Readers see the durable and in-process portions at the same revision.
        impl_->observations.merge(stagedObservations);
        for (auto& [hash, metadata] : stagedObservations)
            impl_->observations.find(hash)->second = std::move(metadata);
        if (changedCount > 0) impl_->annotationsChanged(std::span(changed).first(changedCount), bulk);
        if (observations) observations->swap(received);
        error.clear(); return true;
    } catch(const std::exception& e) { error=e.what(); return false; }
}
}
