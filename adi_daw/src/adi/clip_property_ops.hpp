// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"

namespace adi::clip_properties {
inline constexpr const char* scaleMemoryNamespace = "org.adidaw.clip-scale";
inline constexpr const char* scaleMemoryKey = "last-local-scale";
std::optional<Payload> scaleMemoryRow(SQLite::Database&, std::int64_t clipId);
std::optional<Payload> readScaleMemory(SQLite::Database&, std::int64_t clipId);
bool isScaleMemoryRow(const Payload&);
bool start(OpContext&, const Payload&, std::string&);
bool end(OpContext&, const Payload&, std::string&);
bool loop(OpContext&, const Payload&, std::string&);
bool signature(OpContext&, const Payload&, std::string&);
bool scale(OpContext&, const Payload&, std::string&);
bool inverse(OpContext&, const Payload&, Payload&, std::string&);
bool inverseStart(OpContext&, const Payload&, Payload&, std::string&);
bool program(OpContext&, const Payload&, std::string&);
bool inverseProgram(OpContext&, const Payload&, Payload&, std::string&);
bool inverseScale(OpContext&, const Payload&, Payload&, std::string&);
} // namespace adi::clip_properties
