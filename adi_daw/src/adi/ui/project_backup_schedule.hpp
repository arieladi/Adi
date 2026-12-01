// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <SQLiteCpp/SQLiteCpp.h>

#include <chrono>
#include <cstdint>
#include <optional>

namespace adi::backup {

class Schedule {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto interval = std::chrono::minutes(10);

    struct Revision {
        std::int64_t journal = 0;     // the journal's last entry that is not ephemeral
        std::int64_t dataVersion = 0; // SQLite's data version: a write by another connection
        std::int64_t head = 0;        // the current branch's head, which Undo and Redo move
        bool operator==(const Revision &) const = default;
    };

    void arm(Clock::time_point now, bool enabled) noexcept {
        lastBackup_.reset();
        if (enabled)
            next_ = now;
        else
            next_.reset();
    }

    [[nodiscard]] bool due(Clock::time_point now) const noexcept {
        return next_ && now >= *next_;
    }

    [[nodiscard]] bool claim(Clock::time_point now, Revision revision) noexcept {
        if (!due(now))
            return false;
        next_ = now + interval;
        return lastBackup_ != revision;
    }

    void recordSuccess(Revision revision) noexcept {
        lastBackup_ = revision;
    }

private:
    std::optional<Clock::time_point> next_;
    std::optional<Revision> lastBackup_;
};

// The revision of the open project on its owner's connection. A selection, Play or Stop writes to the project
// too (the session state, ephemeral transport entries), but changes none of these, so listening and clicking
// start no new backup: ten kept copies of one unchanged song would push the distinct ones out.
[[nodiscard]] inline Schedule::Revision revisionOf(SQLite::Database &db) {
    SQLite::Statement read(db, "SELECT (SELECT COALESCE(MAX(seq),0) FROM ops WHERE tags<>'ephemeral'),"
                               "(SELECT COALESCE(MAX(head_seq),0) FROM op_branches WHERE is_current=1)");
    Schedule::Revision revision;
    if (read.executeStep()) {
        revision.journal = read.getColumn(0).getInt64();
        revision.head = read.getColumn(1).getInt64();
    }
    revision.dataVersion = db.execAndGet("PRAGMA data_version").getInt64();
    return revision;
}

} // namespace adi::backup
