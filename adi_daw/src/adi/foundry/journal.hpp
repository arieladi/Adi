// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/foundry/recipe.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace adi::foundry {

class Work;

inline constexpr std::string_view kJournalFilename = "journal.jsonl";
inline constexpr std::size_t kMaxJournalRecordBytes = 16 * 1024;
inline constexpr std::size_t kMaxJournalBytes = 4 * 1024 * 1024;

struct JournalStart {
    Recipe recipe;
    friend bool operator==(const JournalStart&, const JournalStart&) = default;
};

struct JournalAttempt {
    Recipe recipe;
    bool accepted = false;
    std::string reason;
    std::chrono::milliseconds renderTime{0};
    std::optional<std::string> keptFilename;
    /// Ordinal of an earlier accepted candidate.
    std::optional<std::uint32_t> duplicateOf;
    friend bool operator==(const JournalAttempt&, const JournalAttempt&) = default;
};

enum class JournalOutcome { Completed, Failed, Stopped };

struct JournalSummary {
    JournalOutcome outcome = JournalOutcome::Completed;
    std::string reason;
    std::uint32_t attempts = 0;
    std::uint32_t kept = 0;
    friend bool operator==(const JournalSummary&, const JournalSummary&) = default;
};

using JournalRecord = std::variant<JournalStart, JournalAttempt, JournalSummary>;
enum class JournalTail { Clean, Truncated, Malformed };

struct JournalContents {
    std::vector<JournalRecord> records;
    JournalTail tail = JournalTail::Clean;
};

/// Reserves a complete encoded line before any writable open. Success means
/// the whole record was written and flushed. A terminal summary closes the journal.
[[nodiscard]] bool appendJournal(Work&, const JournalStart&, std::string& error);
[[nodiscard]] bool appendJournal(Work&, const JournalAttempt&, std::string& error);
[[nodiscard]] bool appendJournal(Work&, const JournalSummary&, std::string& error);

/// Validated prefix in write order. A final line without LF is uncommitted.
/// Missing is an empty journal. Unsafe, inaccessible or oversized files refuse.
[[nodiscard]] std::optional<JournalContents> readJournal(const std::filesystem::path& directory);

} // namespace adi::foundry
