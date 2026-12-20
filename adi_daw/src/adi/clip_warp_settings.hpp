// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>
#include <optional>

namespace SQLite { class Database; }
namespace adi {
struct ClipWarpSettings {
    int preserve=0, loopMode=2, transientEnvelope=100; // 0 transients, 1 bar, 2..32 note denominator
    double tonesGrain=30, textureGrain=65, fluctuation=25, formants=100;
    int envelope=128;
    std::uint64_t seed=0;
    bool operator==(const ClipWarpSettings&) const = default;
};
// A missing table denotes an older format. An absent row uses the defaults.
[[nodiscard]] std::map<std::int64_t,ClipWarpSettings> readClipWarpSettings(
    const SQLite::Database&, std::optional<std::int64_t> clip = {});
}
