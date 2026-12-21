// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"
#include <vector>

namespace adi::edit { class RowEdits; }

namespace adi::filter_scale {
// SC-480. A lane, including all its clip envelopes, has one saved Type scale.
bool isType(SQLite::Database&, const Payload& lane);
bool isMarker(const Payload&);
std::optional<Payload> marker(SQLite::Database&, std::int64_t lane);
bool expanded(SQLite::Database&, std::int64_t lane, const edit::RowEdits* = nullptr);
double previous(double menuPosition);
double current(double storedPosition);
void markNew(SQLite::Database&, edit::RowEdits&, std::int64_t lane, std::int64_t extension);
void promote(SQLite::Database&, edit::RowEdits&, std::int64_t lane, std::int64_t extension);
void prepare(Store&, std::vector<OpRequest>&);
// Maintain the derived compatibility marker inside the op transaction,
// including replay and preview. Never install schema objects in a song.
bool apply(const OpDescriptor&, OpContext&, const Payload&, std::string&);
} // namespace adi::filter_scale
