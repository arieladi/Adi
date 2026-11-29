// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace adi {
class Store;
namespace media {

struct PackagePlugin {
    std::string id;
    std::string name;
    std::string format;
    std::string version;
    std::optional<std::int64_t> shellId;
    bool operator==(const PackagePlugin&) const = default;
};

struct PackagePluginInventory {
    std::vector<PackagePlugin> current;
    std::vector<PackagePlugin> retainedOnly;
    std::string error;
};

// Read the same staged project image that will be packaged. A caller's
// existing read transaction stays open. This never writes the staged Store.
[[nodiscard]] PackagePluginInventory packagePlugins(Store&, bool keepUndoHistory, std::stop_token = {});
} // namespace media
} // namespace adi
