// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
// ADR-0269 d10: no undoable operation reads a value outside the journal. This
// test-only net records every session-layer table (session_state, ui_view,
// window_state) that a statement names while it is armed. SQLite calls the
// authorizer when a statement is prepared, so every read, insert, update and
// delete is seen. The observer only denies a statement if it cannot record it.
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace adi::test {

class SessionLayerNet {
public:
    enum class Access { readsAndWrites, writesOnly };

    explicit SessionLayerNet(Store& store) : db_(store.db().getHandle()) {
        if (sqlite3_set_authorizer(db_, &SessionLayerNet::callback, this) != SQLITE_OK)
            throw std::runtime_error("could not install the session-layer authorizer");
    }
    ~SessionLayerNet() { sqlite3_set_authorizer(db_, nullptr, nullptr); }
    SessionLayerNet(const SessionLayerNet&) = delete;
    SessionLayerNet& operator=(const SessionLayerNet&) = delete;

    /// Names what runs from now on; every touch is recorded under that name.
    /// `excusedLeadingReads` session-layer reads are not recorded when they come
    /// first, before any other session-layer access; everything after them is.
    void arm(std::string what, Access access = Access::readsAndWrites, int excusedLeadingReads = 0) {
        current_ = std::move(what);
        access_ = access;
        reads_ = 0;
        excused_ = excusedLeadingReads;
        armed_ = true;
    }
    void disarm() { armed_ = false; }
    /// Session-layer reads seen since the last arm, recorded or not.
    [[nodiscard]] int reads() const noexcept { return reads_; }
    /// "<what> -> <table>" for every touch while armed.
    [[nodiscard]] const std::set<std::string>& touched() const {
        if (failed_) throw std::runtime_error("the session-layer authorizer could not record a touch");
        return touched_;
    }
    /// The exact accesses of one phase, e.g. "read session_state key" or
    /// "delete session_state". A phase that only runs the Arm cleanup can be
    /// excused for that statement alone instead of for the whole table.
    [[nodiscard]] std::set<std::string> touches(const std::string& phase) const {
        if (failed_) throw std::runtime_error("the session-layer authorizer could not record a touch");
        const auto found = detailed_.find(phase);
        return found == detailed_.end() ? std::set<std::string>{} : found->second;
    }

private:
    static int callback(void* self, int action, const char* first, const char* second, const char*,
                        const char*) noexcept {
        auto& net = *static_cast<SessionLayerNet*>(self);
        if (!net.armed_ || !first) return SQLITE_OK;
        if (action != SQLITE_READ && action != SQLITE_INSERT && action != SQLITE_UPDATE &&
            action != SQLITE_DELETE)
            return SQLITE_OK;
        const std::string_view table(first);
        if (table == "session_state" || table == "ui_view" || table == "window_state") {
            std::string detail;
            if (action == SQLITE_READ) {
                ++net.reads_;
                if (net.access_ == Access::writesOnly) return SQLITE_OK;
                if (net.excused_ > 0) {
                    --net.excused_;
                    return SQLITE_OK;
                }
                detail = "read " + std::string(first) + " " + (second ? second : "");
            } else {
                net.excused_ = 0; // excused reads only lead
                const char* verb = action == SQLITE_INSERT ? "insert " :
                                   action == SQLITE_UPDATE ? "update " : "delete ";
                detail = verb + std::string(first);
                if (action == SQLITE_UPDATE && second) detail += std::string(" ") + second;
            }
            try {
                net.touched_.insert(net.current_ + " -> " + first);
                net.detailed_[net.current_].insert(std::move(detail));
            } catch (...) {
                net.failed_ = true;
                return SQLITE_DENY;
            }
        }
        return SQLITE_OK;
    }

    sqlite3* db_;
    std::string current_;
    Access access_ = Access::readsAndWrites;
    int reads_ = 0, excused_ = 0;
    bool armed_ = false;
    bool failed_ = false;
    std::set<std::string> touched_;
    std::map<std::string, std::set<std::string>> detailed_;
};

} // namespace adi::test
