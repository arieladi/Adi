// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The one guard between a plug-in path that came out of a file and any code that opens it. A song, preset,
// rack, template or library clip names its plug-ins by full path; that text is a stranger's, and scanning
// or loading what it names runs it. So a saved path counts only when it really ends inside a folder the
// user keeps plug-ins in.
#pragma once

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace adi::scan {

/// The guard's only two ways to the disk, so a test can stand in for them and see every path they are given.
/// One left empty is this computer's own.
struct Disk {
    using Look = std::function<std::optional<std::filesystem::path>(const std::filesystem::path&)>;
    /// Where the link standing at a path leads, itself not followed: an empty path for an ordinary file or
    /// folder, nothing for one that is absent, unreadable or a kind of link this guard cannot name.
    Look link;
    /// Where a path really ends, in the spelling on disk; nothing when it does not exist.
    Look real;
};

/// A folder where another disk stands, or files that are not this computer's.
struct Mount {
    std::string folder;
    bool away = false;
};

/// The mounts in a table written as Linux's /proc/self/mountinfo.
[[nodiscard]] std::vector<Mount> linuxMounts(std::istream& table);

/// How a system other than Windows reads names. A Mac's disk takes another letter case for the same name and
/// has a second name for its data volume.
enum class PathRules { Linux, Mac };

/// Whether an absolute path lies on another computer, by these mounts and the names such a system keeps for the
/// network. It asks no system, so any computer can test it for any other.
[[nodiscard]] bool onOtherComputer(const std::string& path, const std::vector<Mount>& mounts, PathRules rules);

/// True for a path on another computer, or one that may be: two leading slashes of either kind (a share or a
/// device path), on Windows any leading slash and a drive letter that stands for a share, elsewhere an
/// automatic network mount or a mounted share. Decided from the text and from this computer's own tables of
/// drives and mounts; the path itself is never touched.
[[nodiscard]] bool isNetworkPath(const std::filesystem::path&);

/// The real path of a saved plug-in path that lies inside one of `folders` (absolute, UTF-8), or nothing.
/// Whole path parts are compared, without regard to case on Windows. The path is followed link by link, and
/// every step is looked at only once it is known to be on this computer or inside a folder of the user's
/// that is on another one. What comes back has no link in it: open that, never the saved text.
[[nodiscard]] std::optional<std::filesystem::path> usablePluginHint(const std::string& hint,
                                                                    const std::vector<std::string>& folders,
                                                                    const Disk& disk = {});

} // namespace adi::scan
