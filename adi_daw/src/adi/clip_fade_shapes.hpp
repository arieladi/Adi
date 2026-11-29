// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/clip_fade.hpp"
#include "adi/ops.hpp"
#include <map>

namespace adi::clip_fade_shapes {
inline constexpr char kTable[] = "clip_fade_shapes";
using Sides = engine::FadeShapes;

[[nodiscard]] Payload payload(std::span<const engine::FadeShapePoint>);
void validate(std::span<const engine::FadeShapePoint>);
[[nodiscard]] engine::FadeShape parse(const Payload&);
[[nodiscard]] Sides read(const SQLite::Database&, std::int64_t clipId);
[[nodiscard]] std::map<std::int64_t, Sides> readProject(const SQLite::Database&);
void write(SQLite::Database&, std::int64_t clipId, const Sides&);
[[nodiscard]] bool isKnownTrigger(std::string_view name, std::string_view sql) noexcept;
} // namespace adi::clip_fade_shapes
