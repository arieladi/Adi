// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
// ADR-0269 d10: no undoable operation reads a value outside the journal. This
// test-only net records every session-layer table (session_state, ui_view,
// window_state) that a statement names while it is armed. SQLite calls the
// authorizer when a statement is prepared, so every read, insert, update and
// delete is seen. It never denies anything: the program runs as it would.
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <set>
#include <string>
#include <utility>

namespace adi::test {

class SessionLayerNet {
public:
    explicit SessionLayerNet(Store& store) : db_(store.db().getHandle()) {
        sqlite3_set_authorizer(db_, &SessionLayerNet::callback, this);
    }
    ~SessionLayerNet() { sqlite3_set_authorizer(db_, nullptr, nullptr); }
    SessionLayerNet(const SessionLayerNet&) = delete;
    SessionLayerNet& operator=(const SessionLayerNet&) = delete;

    /// Names what runs from now on; every touch is recorded under that name.
    void arm(std::string what) {
        current_ = std::move(what);
        armed_ = true;
    }
    void disarm() { armed_ = false; }
    /// "<what> -> <table>" for every touch while armed.
    [[nodiscard]] const std::set<std::string>& touched() const { return touched_; }

private:
    static int callback(void* self, int action, const char* first, const char*, const char*,
                        const char*) {
        auto& net = *static_cast<SessionLayerNet*>(self);
        if (!net.armed_ || !first) return SQLITE_OK;
        if (action != SQLITE_READ && action != SQLITE_INSERT && action != SQLITE_UPDATE &&
            action != SQLITE_DELETE)
            return SQLITE_OK;
        const std::string table(first);
        if (table == "session_state" || table == "ui_view" || table == "window_state")
            net.touched_.insert(net.current_ + " -> " + table);
        return SQLITE_OK;
    }

    sqlite3* db_;
    std::string current_;
    bool armed_ = false;
    std::set<std::string> touched_;
};

} // namespace adi::test
