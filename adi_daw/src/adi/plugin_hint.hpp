// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The one guard between a plug-in path that came out of a file and any code that opens it. A song, preset,
// rack, template or library clip names its plug-ins by full path; that text is a stranger's, and scanning
// or loading what it names runs it. So a saved path counts only when it really ends inside a folder the
// user keeps plug-ins in.
#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace adi::scan {

/// Where a path really ends, with links and junctions resolved; nothing when it does not exist. The guard
/// resolves every path through this, so a test can show which ones it opened.
using RealPath = std::function<std::optional<std::filesystem::path>(const std::filesystem::path&)>;

/// True for a path on another computer, or one that may be: two leading slashes of either kind (a share or a
/// device path), a drive letter mapped to a share, or an automatic network mount. Decided from the text and
/// from this computer's own table of drives; the path itself is never touched.
[[nodiscard]] bool isNetworkPath(const std::filesystem::path&);

/// The real path of a saved plug-in path that lies inside one of `folders` (absolute, UTF-8), or nothing.
/// Whole path parts are compared, without regard to case on Windows. A network path, or a link that leads to
/// one, is refused before it is touched, unless it is written inside one of `folders`.
[[nodiscard]] std::optional<std::filesystem::path> usablePluginHint(const std::string& hint,
                                                                    const std::vector<std::string>& folders,
                                                                    const RealPath& realPath = {});

} // namespace adi::scan
