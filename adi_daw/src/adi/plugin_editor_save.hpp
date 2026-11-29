// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/param_ops.hpp"

namespace SQLite { class Database; }

namespace adi::plugin_editor_save {

// Owned text ready to write to the active Store or a private file-save stage.
// A null entry removes an older capture when a window returns to its baseline.
struct Image {
    Payload head;
    std::map<std::int64_t, std::optional<std::string>> editors;
};

[[nodiscard]] Image prepare(Store&, std::span<const engine::ParamOps::PluginEditorState>);
// The caller owns the SQLite transaction.
void write(SQLite::Database&, const Image&);
void discard(Store&, std::int64_t device);
// A named save stores its own editor images, even when several names share a head.
void bookmark(SQLite::Database&, std::int64_t snapshot, const Image&);
[[nodiscard]] bool hasSnapshot(SQLite::Database&, std::int64_t snapshot);
void activateSnapshot(SQLite::Database&, std::int64_t snapshot);
void discardSnapshot(SQLite::Database&, std::int64_t snapshot);
// Apply active editor state in a private stage before it is opened read-only.
// The caller owns the transaction.
void materialize(SQLite::Database&);
// A fresh sharing copy promotes saved state to its new, independent baseline.
void materializeShared(SQLite::Database&);
// Each changed device and its exact saved record are consumed in one commit.
void recover(Store&);

} // namespace adi::plugin_editor_save
