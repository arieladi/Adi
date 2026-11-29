// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/journal.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/foundry/session.hpp"
#include "adi/media/publish_file.hpp"

#include <algorithm>
#include <cerrno>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace adi::foundry {
namespace {

namespace fs = std::filesystem;
using control::Json;
constexpr std::size_t kMaximumReasonBytes = 512;

// One writer per admitted Foundry session. A reader can see the valid prefix
// while its last line is being written. The native open refuses aliases, and
// a second writer cannot interleave records with the current one.
class JournalFile {
public:
    JournalFile(const fs::path& path, bool append);
    ~JournalFile() { close(); }
    JournalFile(const JournalFile&) = delete;
    JournalFile& operator=(const JournalFile&) = delete;

    [[nodiscard]] bool missing() const noexcept { return missing_; }
    [[nodiscard]] std::optional<std::string> readAll() const;
    [[nodiscard]] bool append(std::string_view);

private:
    void close() noexcept;
    [[nodiscard]] bool valid() const noexcept;
#if defined(_WIN32)
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    int handle_ = -1;
#endif
    bool missing_ = false;
};

#if defined(_WIN32)
JournalFile::JournalFile(const fs::path& path, bool append) {
    handle_ = CreateFileW(path.c_str(), append ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ,
                          append ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, append ? OPEN_ALWAYS : OPEN_EXISTING,
                          FILE_FLAG_OPEN_REPARSE_POINT | (append ? FILE_FLAG_WRITE_THROUGH : 0u), nullptr);
    if (!valid()) {
        missing_ = GetLastError() == ERROR_FILE_NOT_FOUND;
        return;
    }
    BY_HANDLE_FILE_INFORMATION file{};
    if (GetFileType(handle_) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle_, &file) ||
        (file.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) || file.nNumberOfLinks != 1)
        close();
}

void JournalFile::close() noexcept {
    if (valid()) CloseHandle(handle_);
    handle_ = INVALID_HANDLE_VALUE;
}
bool JournalFile::valid() const noexcept { return handle_ != INVALID_HANDLE_VALUE; }

std::optional<std::string> JournalFile::readAll() const {
    LARGE_INTEGER size{};
    if (!valid() || !GetFileSizeEx(handle_, &size) || size.QuadPart < 0 ||
        static_cast<std::uint64_t>(size.QuadPart) > kMaxJournalBytes) return std::nullopt;
    if (!SetFilePointerEx(handle_, {}, nullptr, FILE_BEGIN)) return std::nullopt;
    std::string bytes(static_cast<std::size_t>(size.QuadPart), '\0');
    for (std::size_t at = 0; at < bytes.size();) {
        DWORD read = 0;
        if (!ReadFile(handle_, bytes.data() + at, static_cast<DWORD>(bytes.size() - at), &read, nullptr) ||
            read == 0) return std::nullopt;
        at += read;
    }
    return bytes;
}

bool JournalFile::append(std::string_view record) {
    if (!SetFilePointerEx(handle_, {}, nullptr, FILE_END)) return false;
    DWORD written = 0;
    return WriteFile(handle_, record.data(), static_cast<DWORD>(record.size()), &written, nullptr) &&
           written == record.size() && FlushFileBuffers(handle_);
}
#else
JournalFile::JournalFile(const fs::path& path, bool append) {
    const auto readFlags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    const auto writeFlags = O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_APPEND | O_CREAT;
    handle_ = ::open(path.c_str(), append ? writeFlags : readFlags, 0600);
    if (!valid()) {
        missing_ = errno == ENOENT;
        return;
    }
    struct stat file{};
    if (::fstat(handle_, &file) != 0 || !S_ISREG(file.st_mode) || file.st_nlink != 1 ||
        (append && ::flock(handle_, LOCK_EX | LOCK_NB) != 0)) close();
}

void JournalFile::close() noexcept {
    if (valid()) (void)::close(handle_);
    handle_ = -1;
}
bool JournalFile::valid() const noexcept { return handle_ >= 0; }

std::optional<std::string> JournalFile::readAll() const {
    struct stat file{};
    if (!valid() || ::fstat(handle_, &file) != 0 || file.st_size < 0 ||
        static_cast<std::uint64_t>(file.st_size) > kMaxJournalBytes) return std::nullopt;
    std::string bytes(static_cast<std::size_t>(file.st_size), '\0');
    for (std::size_t at = 0; at < bytes.size();) {
        const auto read = ::pread(handle_, bytes.data() + at, bytes.size() - at, static_cast<off_t>(at));
        if (read < 0 && errno == EINTR) continue;
        if (read <= 0) return std::nullopt;
        at += static_cast<std::size_t>(read);
    }
    return bytes;
}

bool JournalFile::append(std::string_view record) {
    while (!record.empty()) {
        const auto written = ::write(handle_, record.data(), record.size());
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        record.remove_prefix(static_cast<std::size_t>(written));
    }
    int synced;
#if defined(__APPLE__)
    do { synced = ::fcntl(handle_, F_FULLFSYNC); } while (synced != 0 && errno == EINTR);
#else
    do { synced = ::fsync(handle_); } while (synced != 0 && errno == EINTR);
#endif
    return synced == 0;
}
#endif

bool validFilename(std::string_view name) {
    return name.size() <= 64 && name.ends_with(".wav") && name.front() != '.' &&
           std::ranges::all_of(name, [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
           });
}

bool valid(const JournalAttempt& attempt) {
    return attempt.reason.size() <= kMaximumReasonBytes && attempt.renderTime.count() >= 0 &&
           (attempt.accepted || !attempt.reason.empty()) &&
           (!attempt.keptFilename || (attempt.accepted && validFilename(*attempt.keptFilename))) &&
           (!attempt.duplicateOf || (!attempt.accepted && *attempt.duplicateOf > 0 &&
                                    *attempt.duplicateOf < attempt.recipe.candidate.ordinal));
}

std::string_view outcomeName(JournalOutcome outcome) {
    switch (outcome) {
        case JournalOutcome::Completed: return "completed";
        case JournalOutcome::Failed: return "failed";
        case JournalOutcome::Stopped: return "stopped";
    }
    return {};
}

JournalOutcome parseOutcome(const std::string& name) {
    for (const auto outcome : {JournalOutcome::Completed, JournalOutcome::Failed, JournalOutcome::Stopped})
        if (name == outcomeName(outcome)) return outcome;
    throw std::invalid_argument("invalid Foundry summary outcome");
}

void requireFields(const Json& object, std::initializer_list<const char*> fields) {
    if (!object.is_object() || object.size() != fields.size() ||
        !std::ranges::all_of(fields, [&](const char* field) { return object.contains(field); }))
        throw std::invalid_argument("invalid Foundry journal fields");
}

template<class Integer>
Integer nonnegativeInteger(const Json& value) {
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() >
        static_cast<std::uint64_t>(std::numeric_limits<Integer>::max()))
        throw std::invalid_argument("invalid Foundry journal integer");
    return value.get<Integer>();
}

Json recordJson(const JournalStart& start) {
    return {{"type", "started"}, {"ordinal", start.recipe.candidate.ordinal}, {"recipe", recipeJson(start.recipe)}};
}

Json recordJson(const JournalAttempt& attempt) {
    if (!valid(attempt)) throw std::invalid_argument("invalid Foundry attempt");
    return {{"type", "attempt"}, {"ordinal", attempt.recipe.candidate.ordinal}, {"accepted", attempt.accepted},
            {"reason", attempt.reason}, {"renderMs", attempt.renderTime.count()}, {"recipe", recipeJson(attempt.recipe)},
            {"keptFilename", attempt.keptFilename ? Json(*attempt.keptFilename) : Json(nullptr)},
            {"duplicateOf", attempt.duplicateOf ? Json(*attempt.duplicateOf) : Json(nullptr)}};
}

Json recordJson(const JournalSummary& summary) {
    const auto outcome = outcomeName(summary.outcome);
    if (outcome.empty() || summary.reason.size() > kMaximumReasonBytes || summary.kept > summary.attempts)
        throw std::invalid_argument("invalid Foundry summary");
    return {{"type", "summary"}, {"outcome", outcome}, {"reason", summary.reason},
            {"attempts", summary.attempts}, {"kept", summary.kept}};
}

JournalRecord parseRecord(std::string_view text) {
    if (text.size() >= kMaxJournalRecordBytes || control::nestingDepth(text, 16) > 16)
        throw std::invalid_argument("Foundry journal record exceeds its read limit");
    const auto json = Json::parse(text);
    const auto type = json.at("type").get<std::string>();
    if (type == "started") {
        requireFields(json, {"type", "ordinal", "recipe"});
        auto recipe = parseRecipe(json.at("recipe"));
        if (recipe.candidate.ordinal != nonnegativeInteger<std::uint32_t>(json.at("ordinal")))
            throw std::invalid_argument("invalid Foundry candidate start");
        return JournalStart{std::move(recipe)};
    }
    if (type == "attempt") {
        requireFields(json, {"type", "ordinal", "accepted", "reason", "renderMs", "recipe", "keptFilename", "duplicateOf"});
        JournalAttempt attempt;
        attempt.recipe = parseRecipe(json.at("recipe"));
        attempt.accepted = json.at("accepted").get<bool>();
        attempt.reason = json.at("reason").get<std::string>();
        attempt.renderTime = std::chrono::milliseconds(nonnegativeInteger<std::chrono::milliseconds::rep>(
            json.at("renderMs")));
        if (const auto& name = json.at("keptFilename"); !name.is_null()) attempt.keptFilename = name.get<std::string>();
        if (const auto& duplicate = json.at("duplicateOf"); !duplicate.is_null())
            attempt.duplicateOf = nonnegativeInteger<std::uint32_t>(duplicate);
        if (!valid(attempt) || attempt.recipe.candidate.ordinal != nonnegativeInteger<std::uint32_t>(json.at("ordinal")))
            throw std::invalid_argument("invalid Foundry attempt");
        return attempt;
    }
    if (type != "summary") throw std::invalid_argument("invalid Foundry journal record type");
    requireFields(json, {"type", "outcome", "reason", "attempts", "kept"});
    JournalSummary summary{parseOutcome(json.at("outcome").get<std::string>()), json.at("reason").get<std::string>(),
                           nonnegativeInteger<std::uint32_t>(json.at("attempts")),
                           nonnegativeInteger<std::uint32_t>(json.at("kept"))};
    if (summary.reason.size() > kMaximumReasonBytes || summary.kept > summary.attempts)
        throw std::invalid_argument("invalid Foundry summary");
    return summary;
}

struct Sequence {
    std::uint32_t lastOrdinal = 0;
    std::uint32_t attempts = 0;
    std::optional<Recipe> active;
    std::vector<std::uint32_t> kept;
    bool finished = false;

    bool add(const JournalRecord& record) {
        if (finished) return false;
        if (const auto* start = std::get_if<JournalStart>(&record)) {
            const auto ordinal = start->recipe.candidate.ordinal;
            if (active || ordinal <= lastOrdinal) return false;
            lastOrdinal = ordinal;
            active = start->recipe;
            ++attempts;
        } else if (const auto* attempt = std::get_if<JournalAttempt>(&record)) {
            if (!active || attempt->recipe != *active || (attempt->duplicateOf &&
                std::find(kept.begin(), kept.end(), *attempt->duplicateOf) == kept.end())) return false;
            if (attempt->accepted) kept.push_back(attempt->recipe.candidate.ordinal);
            active.reset();
        } else {
            const auto& summary = std::get<JournalSummary>(record);
            if (summary.attempts != attempts || summary.kept != kept.size() ||
                (summary.outcome == JournalOutcome::Completed && active)) return false;
            finished = true;
        }
        return true;
    }
};

JournalContents readPrefix(std::string_view bytes, Sequence& sequence) {
    JournalContents contents;
    while (!bytes.empty()) {
        const auto end = bytes.find('\n');
        if (end == std::string_view::npos) {
            contents.tail = JournalTail::Truncated;
            break;
        }
        try {
            auto record = parseRecord(bytes.substr(0, end));
            if (!sequence.add(record)) throw std::invalid_argument("Foundry journal record is out of order");
            contents.records.push_back(std::move(record));
        } catch (const std::exception&) {
            contents.tail = JournalTail::Malformed;
            break;
        }
        bytes.remove_prefix(end + 1);
    }
    return contents;
}

bool append(Work& work, const JournalRecord& record, std::string& error) {
    error.clear();
    if (audio::onAudioThread) return false;
    try {
        auto encoded = std::visit([](const auto& value) { return recordJson(value); }, record).dump();
        encoded += '\n';
        if (encoded.size() > kMaxJournalRecordBytes || !work.reserveBytes(encoded.size())) {
            error = "Foundry cannot reserve the journal record";
            return false;
        }
        JournalFile journal(work.directory() / kJournalFilename, true);
        const auto bytes = journal.readAll();
        Sequence sequence;
        if (!bytes || encoded.size() > kMaxJournalBytes - bytes->size() ||
            readPrefix(*bytes, sequence).tail != JournalTail::Clean || !sequence.add(record)) {
            error = "Foundry journal cannot accept this record";
            return false;
        }
        if (work.stopToken().stop_requested()) {
            error = "Foundry stopped before appending the journal record";
            return false;
        }
        if (!journal.append(encoded)) {
            error = "Foundry could not append and flush the journal record";
            return false;
        }
#if !defined(_WIN32)
        if (bytes->empty() && media::syncPublishedDirectory(work.directory())) {
            error = "Foundry could not flush the journal directory";
            return false;
        }
#endif
        return true;
    } catch (const std::exception&) {
        error = "Foundry could not encode or write the journal record";
        return false;
    }
}

} // namespace

bool appendJournal(Work& work, const JournalStart& record, std::string& error) {
    return append(work, record, error);
}

bool appendJournal(Work& work, const JournalAttempt& record, std::string& error) {
    return append(work, record, error);
}

bool appendJournal(Work& work, const JournalSummary& record, std::string& error) {
    return append(work, record, error);
}

std::optional<JournalContents> readJournal(const fs::path& directory) {
    if (audio::onAudioThread || directory.empty()) return std::nullopt;
    try {
        const JournalFile journal(directory / kJournalFilename, false);
        if (journal.missing()) return JournalContents{};
        const auto bytes = journal.readAll();
        if (!bytes) return std::nullopt;
        Sequence sequence;
        return readPrefix(*bytes, sequence);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

} // namespace adi::foundry
