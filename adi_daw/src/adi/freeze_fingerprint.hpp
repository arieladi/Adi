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
    std::string withoutVolumeHash; // without clip volume and Auto Fades
    Payload source;
    std::vector<std::int64_t> tracks, dependencies;
    // Dependencies whose fader, pan, mute, solo or lock enter the hash. A plug-in output source
    // is heard before its mixer, so its live controls are left out (ADR-0292).
    std::vector<std::int64_t> liveDependencies;
};
// Document owner, under a read/journal transaction. No filesystem or device
// loading. Canonical typed source state excludes UI and root live mix controls.
[[nodiscard]] Fingerprint fingerprint(Store &, const FingerprintSpec &);

enum class CacheMatch { Current, VolumeStale, SourceChanged };
// New captures with clip volume or Auto Fades retain the source hash without
// them alongside the captured device identities. A change to them alone makes
// the cache VolumeStale: kept, shown as stale, refused by offline renders.
[[nodiscard]] Payload cacheIdentities(Payload devices, const Fingerprint &);
[[nodiscard]] Payload cachedDeviceIdentities(const Payload &render);
[[nodiscard]] CacheMatch cacheMatch(const Payload &render, const Fingerprint &);
} // namespace adi::freeze
