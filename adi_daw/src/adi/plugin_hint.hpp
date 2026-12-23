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
/// a network itself. The path is read as the system reads it: on POSIX dots after a link go up from where the link
/// leads, and on Windows dots are taken off as text before any link is followed.
[[nodiscard]] std::optional<std::filesystem::path> usablePluginHint(const std::string& hint,
                                                                    const std::vector<std::string>& folders,
                                                                    const RealPath& realPath = {},
                                                                    const ReadLink& readLink = {});

/// Windows' own spellings, read as plain text so that every platform can test them. Only Windows uses them.
///
/// A drive's entry in this computer's drive table (QueryDosDevice), nothing when it has none.
using DosDevice = std::function<std::optional<std::wstring>(wchar_t drive)>;

/// A link's target as the kernel stores it, spelled as a path: a drive of this computer stays on this computer, and
/// the root of a volume (a folder where a volume is mounted) is spelled as nothing at all: the walk stays at the link,
/// which the system goes through to that volume. Every other device path (a share, GLOBALROOT, a redirector, a folder
/// named by its volume's GUID) is spelled as a share.
[[nodiscard]] std::wstring windowsLinkTarget(std::wstring_view target);

/// `path` as Win32 reads it before any link is followed: "." dropped and ".." taking off the part before it, as text,
/// never above the root; separators written as '\'. A share or device path (two leading separators) stays as written.
[[nodiscard]] std::wstring windowsNormalPath(std::wstring_view path);

/// `path`, read as Win32 reads it, with a substituted drive written out as the whole folder it stands for, so that
/// every link on the way is seen; nothing when the drive table goes round in circles.
[[nodiscard]] std::optional<std::wstring> windowsSubstitutedPath(std::wstring_view path, const DosDevice& dosDevice);

/// Whether a drive letter is mapped to a share (on Windows, from this computer's drive table).
using RemoteDrive = std::function<bool(wchar_t drive)>;

/// A link's target as stored, read without going through it, as ReadLink.
using WindowsReadLink = std::function<std::optional<std::wstring>(const std::wstring& path)>;

/// The guard's walk on Windows: whether opening `path` (absolute, with a drive) may reach another computer. Win32
/// takes the dots off as text before any link is followed, and after a link the kernel starts again from the top
/// with the link's target in its place, a relative target's dots going up as text from the link's folder. The walk
/// reads `path` the same way, judging each step by its text before it reads its link. A relative link that would go
/// up out of a mounted volume is refused, as is anything the walk cannot spell as a drive path.
[[nodiscard]] bool windowsLeadsToNetwork(std::wstring_view path, const DosDevice& dosDevice,
                                         const RemoteDrive& remoteDrive, const WindowsReadLink& readLink);

} // namespace adi::scan
