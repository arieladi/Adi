// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/digest.hpp"

#include <string>

namespace adi::test {

inline std::string pluginEditorProjectDigest(const Store &store) {
    auto digest = digestProject(store).text;
    // Redo still needs the immutable chunk bytes after Undo. Compare active
    // project rows, including their plugin_state references to those bytes.
    const auto first = digest.find("\n[state_blobs]\n");
    if (first != std::string::npos) {
        const auto next = digest.find("\n[", first + 1);
        digest.erase(first, next == std::string::npos ? std::string::npos : next - first);
    }
    return digest;
}

} // namespace adi::test
