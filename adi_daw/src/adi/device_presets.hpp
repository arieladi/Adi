// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/mpe_output.hpp"
#include "adi/rack_zones.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace adi::preset {
struct Identity {
    std::string format, uid;
    std::optional<std::int64_t> shellId;
    bool operator==(const Identity &) const = default;
};

struct RackChain;
struct Preset {
    Identity device;
    std::string name, deviceName;
    std::map<std::string, double> parameters;
    std::map<std::string, std::vector<std::byte>> state;
    // The plug-in panel's control IDs in order. An empty list is an explicitly empty panel.
    std::optional<std::vector<std::string>> panel;
    std::optional<std::string> infoText{};
    // No initialiser here: RackChain is still incomplete at this point, and one
    // would make the compiler build the vector before the type exists (clang).
    std::vector<RackChain> chains;
    std::optional<engine::MpeOutputZone> mpeZone{};
    std::array<std::string, 2> axes{};
    std::optional<double> chainSelector{};
};

// A saved chain is filed under its rack type. Its children carry their own
// presets, never project-local IDs or paths to plug-in binaries.
using Zone = std::array<std::uint8_t, 4>;
struct ChainDevice {
    std::string name;
    bool enabled = true;
    Preset preset;
    std::string route, presetName;
};
struct RackChain {
    std::string name;
    std::optional<std::int64_t> color;
    bool muted = false, soloed = false;
    std::optional<Zone> keyZone, velZone, chainZone;
    std::vector<ChainDevice> devices;
    std::optional<std::string> infoText{};
    double volumeDb = 0.0, pan = 0.0;
    std::optional<rack::DrumMapping> drum{};
    // Pad sends address sibling chains. A return chain addresses a song
    // return by its position (A, B, ...). Both are zero-based.
    std::map<std::size_t, double> sends{};
};

struct Entry {
    std::string deviceKey, name;
    std::filesystem::path path;
};

// A stable, filesystem-safe key for an authored device identity.
[[nodiscard]] std::string deviceKey(const Identity &);
// Enumerate User Library presets without opening their payloads.
[[nodiscard]] std::vector<Entry> list(const std::filesystem::path &library);
[[nodiscard]] Preset read(const std::filesystem::path &file);
// Publish a new file, selecting a numbered name if the preferred name exists.
[[nodiscard]] std::filesystem::path write(const std::filesystem::path &library, const Preset &);
// A User Library has at most one default for an exact device identity. It is separate from the
// Browser's list of named presets. A missing default returns nullopt, and an invalid file throws.
// A song's own folder is read the same way, before the User Library (SC-668).
[[nodiscard]] std::optional<Preset> readDefault(const std::filesystem::path &library, const Identity &);
// Atomically create or replace the device's default.
[[nodiscard]] std::filesystem::path writeDefault(const std::filesystem::path &library, const Preset &);

// Track defaults are ordered device presets in the library, separate from the song.
// An empty chain is a deliberate override of the User Library's chain.
struct TrackDevice {
    Preset preset;
    bool enabled = true;
};
using TrackDefault = std::vector<TrackDevice>;
[[nodiscard]] std::optional<TrackDefault> readTrackDefault(const std::filesystem::path &library, bool midi);
void writeTrackDefault(const std::filesystem::path &library, bool midi, const TrackDefault &);
[[nodiscard]] std::optional<Preset> readSampleDrop(const std::filesystem::path &library, bool drumRack);
void writeSampleDrop(const std::filesystem::path &library, bool drumRack, const Preset &);
} // namespace adi::preset
