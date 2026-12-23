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
#include <string_view>
#include <vector>

namespace adi::scan {

/// Where a path really ends, with links and junctions resolved; nothing when it does not exist. The guard
/// resolves every path through this, so a test can show which ones it opened.
using RealPath = std::function<std::optional<std::filesystem::path>(const std::filesystem::path&)>;

/// A link's own target, read without going through it: nothing when the path is no link, an empty path when it is
/// one whose target cannot be read. The guard reads every link through this before it follows one.
using ReadLink = std::function<std::optional<std::filesystem::path>(const std::filesystem::path&)>;

/// True for a path on another computer, or one that may be: two leading slashes of either kind (a share or a
/// device path), a drive letter mapped to a share, or an automatic network mount. Decided from the text and
/// from this computer's own table of drives; the path itself is never touched.
[[nodiscard]] bool isNetworkPath(const std::filesystem::path&);

/// The real path of a saved plug-in path that lies inside one of `folders` (absolute, UTF-8), or nothing.
/// Whole path parts are compared, without regard to case on Windows. A network path, or a link that leads to
/// one, is refused before it is touched, unless it is written, without dots, inside one of `folders` that is on
/// a network itself. The path is read as the system reads it: dots after a link go up from where the link leads.
[[nodiscard]] std::optional<std::filesystem::path> usablePluginHint(const std::string& hint,
                                                                    const std::vector<std::string>& folders,
                                                                    const RealPath& realPath = {},
                                                                    const ReadLink& readLink = {});

/// Windows' own spellings, read as plain text so that every platform can test them. Only Windows uses them.
///
/// A drive's entry in this computer's drive table (QueryDosDevice), nothing when it has none.
using DosDevice = std::function<std::optional<std::wstring>(wchar_t drive)>;

/// A link's target as the kernel stores it, spelled as a path: a drive or a volume of this computer stays on this
/// computer, and every other device path (a share, GLOBALROOT, a redirector) is spelled as a share.
[[nodiscard]] std::wstring windowsLinkTarget(std::wstring_view target);

/// `path` with a substituted drive written out as the whole folder it stands for, so that every link on the way is
/// seen; nothing when the drive table goes round in circles.
[[nodiscard]] std::optional<std::wstring> windowsSubstitutedPath(std::wstring_view path, const DosDevice& dosDevice);

} // namespace adi::scan
