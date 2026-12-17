// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"
namespace adi::engine {
struct OfflineSourceInfo;
}
namespace adi::freeze {
struct FingerprintSpec {
    std::int64_t root = 0;
    bool subtree = false;
    // Prefix caches retain live audio inserts. Their actual ordered baked
    // prefix comes from Session::offlineSourceInfo after state restoration.
    bool prefixOnly = false;
    std::vector<std::int64_t> prefixDevices;
    bool clipsOnly = false; // Pre-FX clip playback has no mixer graph or upstream inputs.
};
struct Fingerprint {
    std::string hash;
    std::string withoutVolumeHash;
    Payload source;
    std::vector<std::int64_t> tracks, dependencies;
};
// Document owner, under a read/journal transaction. No filesystem or device
// loading. Canonical typed source state excludes UI and root live mix controls.
[[nodiscard]] Fingerprint fingerprint(Store &, const FingerprintSpec &);

enum class CacheMatch { Current, VolumeStale, SourceChanged };
// New captures with clip volume retain the original source hash without
// clip volume alongside the captured device identities.
[[nodiscard]] Payload cacheIdentities(Payload devices, const Fingerprint &);
[[nodiscard]] Payload cachedDeviceIdentities(const Payload &render);
[[nodiscard]] CacheMatch cacheMatch(const Payload &render, const Fingerprint &);
} // namespace adi::freeze
