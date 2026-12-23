// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/plugin_hint.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <istream>
#include <iterator>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <array>
#include <cstring>
#include <memory>
#elif defined(__APPLE__)
#include <sys/param.h>
#include <sys/mount.h>
#elif defined(__linux__)
#include <fstream>
#endif

namespace adi::scan {
namespace {
namespace fs = std::filesystem;

/// No system opens a longer path.
constexpr std::size_t kMaximumPath = 32767;
constexpr int kMaximumLinks = 40;

fs::path fromUtf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

bool isSlash(fs::path::value_type c) { return c == '/' || c == '\\'; }

#if defined(_WIN32)
bool sameText(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}
bool startsWith(std::wstring_view text, std::wstring_view prefix) {
    return text.size() >= prefix.size() && sameText(text.substr(0, prefix.size()), prefix);
}
/// "C:\", the one spelling of a place on this computer that is taken.
bool onDrive(std::wstring_view text) {
    return text.size() >= 3 && ((text[0] >= L'A' && text[0] <= L'Z') || (text[0] >= L'a' && text[0] <= L'z')) &&
           text[1] == L':' && isSlash(text[2]);
}

/// What a drive letter stands for in this computer's own table, which contacts nobody to answer.
struct Drive {
    enum class Kind { Local, Folder, Remote } kind = Kind::Local;
    fs::path target{}; ///< the folder or the share; empty for a share whose name the table does not give
};
Drive driveAt(wchar_t letter) {
    const std::wstring drive{letter, L':'};
    std::array<wchar_t, 1024> buffer{};
    if (QueryDosDeviceW(drive.c_str(), buffer.data(), static_cast<DWORD>(buffer.size())) == 0) {
        // No such drive has nothing to read; a longer or unreadable entry is not one to trust.
        if (GetLastError() == ERROR_FILE_NOT_FOUND) return {};
        return {Drive::Kind::Remote};
    }
    std::wstring_view target(buffer.data());
    if (startsWith(target, LR"(\??\)")) { // a substituted drive
        target.remove_prefix(4);
        if (onDrive(target)) return {Drive::Kind::Folder, fs::path(target)};
        if (startsWith(target, LR"(UNC\)")) return {Drive::Kind::Remote, fs::path(LR"(\\)" + std::wstring(target.substr(4)))};
        return {Drive::Kind::Remote};
    }
    // "\Device\<redirector>\;Z:<session>\server\share"
    if (const auto session = target.find(LR"(\;)"); session != target.npos) {
        const auto share = target.find(L'\\', session + 2);
        if (share == target.npos) return {Drive::Kind::Remote};
        return {Drive::Kind::Remote, fs::path(L"\\" + std::wstring(target.substr(share)))};
    }
    for (const std::wstring_view remote : {LR"(\Device\LanmanRedirector)", LR"(\Device\Mup)", LR"(\Device\WebDavRedirector)",
                                           LR"(\Device\RdpDr)"})
        if (startsWith(target, remote)) return {Drive::Kind::Remote};
    if (!startsWith(target, LR"(\Device\)") || GetDriveTypeW((drive + L'\\').c_str()) == DRIVE_REMOTE)
        return {Drive::Kind::Remote};
    return {};
}
#else
/// This computer's own table of mounts, which contacts nobody to answer.
std::vector<Mount> mountsHere() {
    std::vector<Mount> mounts;
#if defined(__APPLE__)
    const int expected = getfsstat(nullptr, 0, MNT_NOWAIT);
    if (expected <= 0) return mounts;
    std::vector<struct statfs> table(static_cast<std::size_t>(expected) + 8);
    const int written = getfsstat(table.data(), static_cast<int>(table.size() * sizeof(struct statfs)), MNT_NOWAIT);
    for (int i = 0; i < written; ++i) {
        const struct statfs& entry = table[static_cast<std::size_t>(i)];
        const bool local = (static_cast<unsigned long>(entry.f_flags) & static_cast<unsigned long>(MNT_LOCAL)) != 0;
        mounts.push_back({entry.f_mntonname, !local || std::string_view(entry.f_fstypename) == "autofs"});
    }
#elif defined(__linux__)
    std::ifstream table("/proc/self/mountinfo");
    mounts = linuxMounts(table);
#endif
    return mounts;
}
#endif

/// The spelling of a path that is compared with a mount's.
std::string mountSpelling(std::string text, PathRules rules) {
    if (rules != PathRules::Mac) return text;
    // On a Mac's own disk another letter case is the same name; these two letters outside ASCII count as an ASCII one.
    using Letter = std::pair<std::string_view, const char*>;
    for (const auto& [wide, plain] : {Letter{"\xE2\x84\xAA", "k"}, Letter{"\xC5\xBF", "s"}})
        for (auto at = text.find(wide); at != text.npos; at = text.find(wide, at)) text.replace(at, wide.size(), plain);
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    // Everything on the data volume has this second name, and a mount can stand in the table under either.
    constexpr std::string_view data = "/system/volumes/data/";
    while (text.starts_with(data)) text.erase(0, data.size() - 1);
    return text;
}

std::string unescaped(const std::string& text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 3 < text.size()) {
            out += static_cast<char>(std::strtol(text.substr(i + 1, 3).c_str(), nullptr, 8));
            i += 3;
        } else {
            out += text[i];
        }
    }
    return out;
}

bool samePart(const fs::path& a, const fs::path& b) {
#if defined(_WIN32)
    return sameText(a.native(), b.native());
#else
    return a == b;
#endif
}

/// How many parts of `path` are `folder` when it lies strictly inside it, by whole parts; otherwise none.
std::size_t partsOfFolder(const fs::path& path, const fs::path& folder) {
    std::size_t parts = 0;
    auto part = path.begin();
    for (const auto& expected : folder) {
        if (expected.empty()) continue; // a trailing separator
        if (part == path.end() || !samePart(*part, expected)) return 0;
        ++part;
        ++parts;
    }
    return part != path.end() && !part->empty() ? parts : 0;
}

/// The path as the system will read it, from the text alone, or nothing for one no plug-in has.
std::optional<fs::path> spelledOut(const fs::path& path) {
    const auto& text = path.native();
    if (text.size() > kMaximumPath) return std::nullopt;
#if defined(_WIN32)
    const auto isShare = [](std::wstring_view name) {
        return name.size() > 2 && isSlash(name[0]) && isSlash(name[1]) && !isSlash(name[2]) && name[2] != L'?' && name[2] != L'.';
    };
    const bool drive = onDrive(text);
    if (!drive && !isShare(text)) return std::nullopt;
    std::wstring full(kMaximumPath + 1, L'\0');
    const auto size = GetFullPathNameW(text.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
    if (size == 0 || size >= full.size()) return std::nullopt;
    full.resize(size);
    // A device's reserved name turns the whole path into that device.
    if (drive ? !(onDrive(full) && sameText(full.substr(0, 1), text.substr(0, 1))) : !isShare(full)) return std::nullopt;
    fs::path result(std::move(full));
    // A part with a colon is a hidden stream of a file; one that ends in a dot or a space is read differently
    // alone and inside a longer path.
    for (const auto& part : result.relative_path())
        if (const auto& name = part.native(); !name.empty() && (name.find(L':') != name.npos || name.back() == L'.' || name.back() == L' '))
            return std::nullopt;
    return result;
#else
    if (!path.is_absolute()) return std::nullopt;
    return path;
#endif
}

#if defined(_WIN32)
/// Reads what a link stores for the system to follow, not the text it stores for people: the two can differ.
std::optional<fs::path> linkAt(const fs::path& path) {
    const HANDLE opened = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (opened == INVALID_HANDLE_VALUE) return std::nullopt;
    struct Close {
        void operator()(void* handle) const noexcept { CloseHandle(handle); }
    };
    const std::unique_ptr<void, Close> file(opened);
    BY_HANDLE_FILE_INFORMATION about{};
    if (GetFileInformationByHandle(opened, &about) == 0) return std::nullopt;
    if ((about.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) return fs::path{};

    // REPARSE_DATA_BUFFER, which only the driver kit declares: tag, length, reserved, then the offset and
    // length of the stored name and of the one for people, a symbolic link's flags, and the names.
    alignas(DWORD) std::array<std::byte, MAXIMUM_REPARSE_DATA_BUFFER_SIZE> data{};
    DWORD size = 0;
    if (DeviceIoControl(opened, FSCTL_GET_REPARSE_POINT, nullptr, 0, data.data(), static_cast<DWORD>(data.size()), &size, nullptr) == 0)
        return std::nullopt;
    const auto word = [&](std::size_t at) {
        USHORT value = 0;
        std::memcpy(&value, data.data() + at, sizeof value);
        return static_cast<std::size_t>(value);
    };
    DWORD tag = 0;
    if (size < sizeof tag) return std::nullopt;
    std::memcpy(&tag, data.data(), sizeof tag);
    const bool symbolic = tag == IO_REPARSE_TAG_SYMLINK;
    if (!symbolic && tag != IO_REPARSE_TAG_MOUNT_POINT) {
        if (IsReparseTagNameSurrogate(tag)) return std::nullopt; // another kind of link
        return fs::path{};
    }
    const std::size_t names = symbolic ? 20 : 16;
    if (size < names || names + word(8) + word(10) > size) return std::nullopt;
    std::wstring stored(word(10) / sizeof(wchar_t), L'\0');
    std::memcpy(stored.data(), data.data() + names + word(8), stored.size() * sizeof(wchar_t));
    if (symbolic && (word(16) & 1u) != 0) return stored.empty() ? std::nullopt : std::optional(fs::path(stored));

    std::wstring_view target(stored);
    if (!startsWith(target, LR"(\??\)") && !startsWith(target, LR"(\\?\)")) return std::nullopt;
    target.remove_prefix(4);
    if (onDrive(target)) return fs::path(target);
    if (startsWith(target, LR"(UNC\)")) return fs::path(LR"(\\)" + std::wstring(target.substr(4)));
    // A disk of this computer mounted in a folder: what is on it is looked at through that folder.
    if (startsWith(target, L"Volume{") && target.find(L'\\') == target.size() - 1) return fs::path{};
    return std::nullopt;
}
#else
std::optional<fs::path> linkAt(const fs::path& path) {
    std::error_code error;
    const auto type = fs::symlink_status(path, error).type();
    if (error || type == fs::file_type::not_found || type == fs::file_type::none) return std::nullopt;
    if (type != fs::file_type::symlink) return fs::path{};
    auto target = fs::read_symlink(path, error);
    if (error || target.empty()) return std::nullopt;
    return target;
}
#endif

std::optional<fs::path> realAt(const fs::path& path) {
    std::error_code error;
    auto real = fs::canonical(path, error);
    if (error) return std::nullopt;
    return real;
}

class Guard {
public:
    Guard(const std::vector<std::string>& folders, const Disk& disk) : disk_(disk) {
        if (!disk_.link) disk_.link = linkAt;
        if (!disk_.real) disk_.real = realAt;
        for (const auto& text : folders) {
            const auto folder = fromUtf8(text);
            if (!folder.is_absolute()) continue;
            auto root = folder.lexically_normal();
            if (remote(root)) addShare(root);
            roots_.push_back(std::move(root));
        }
    }

    [[nodiscard]] std::optional<fs::path> realPath(const fs::path& hint) {
        // A server reads dots its own way: past the share's name they do not leave the share.
        if (remote(hint) && std::any_of(hint.begin(), hint.end(), [](const fs::path& part) { return part == ".."; }))
            return std::nullopt;
        const auto end = follow(hint, false);
        if (!end) return std::nullopt;
        const auto real = disk_.real(*end);
        if (!real) return std::nullopt;
        const bool realIsRemote = remote(*real);
        for (const auto& root : roots_) {
            // A server that is away must not hold up a song whose plug-in is on this computer.
            const auto rootEnd = follow(root, true);
            if (!rootEnd || remote(*rootEnd) != realIsRemote) continue;
            if (const auto realRoot = disk_.real(*rootEnd); realRoot && partsOfFolder(*real, *realRoot) != 0) return real;
        }
        return std::nullopt;
    }

    [[nodiscard]] bool remote(const fs::path& path) const {
        const auto& text = path.native();
        if (text.size() >= 2 && isSlash(text[0]) && isSlash(text[1])) return true;
#if defined(_WIN32)
        if (!text.empty() && isSlash(text[0])) return true; // "\??\" and its like
        if (text.size() < 2 || text[1] != L':') return false;
        return driveAt(text[0]).kind == Drive::Kind::Remote;
#else
#if defined(__APPLE__)
        return onOtherComputer(text, mounts_, PathRules::Mac);
#else
        return onOtherComputer(text, mounts_, PathRules::Linux);
#endif
#endif
    }

private:
    /// Where a path ends, each link on the way read before anything goes through it. A step on another
    /// computer is taken only inside a folder of the user's there; with `untilShare` the way ends at it.
    std::optional<fs::path> follow(fs::path path, bool untilShare) {
        for (int links = 0; links <= kMaximumLinks; ++links) {
            auto spelled = spelledOut(path);
            if (!spelled) return std::nullopt;
            path = std::move(*spelled);
#if defined(_WIN32)
            if (onDrive(path.native()))
                if (const auto drive = driveAt(path.native()[0]); !drive.target.empty()) {
                    path = drive.target / path.relative_path();
                    if (drive.kind == Drive::Kind::Folder) continue;
                }
#endif
            std::size_t given = 0; // the leading parts nobody has to look at
            const bool away = remote(path);
            if (away) {
                if (untilShare) return path;
                given = partsOfShare(path);
                if (given == 0) return std::nullopt;
            } else {
                const auto root = path.root_path();
                given = static_cast<std::size_t>(std::distance(root.begin(), root.end()));
            }

            fs::path walked;
            std::optional<fs::path> next;
            for (auto part = path.begin(); part != path.end(); ++part) {
                if (given > 0) {
                    --given;
                    walked /= *part;
                    continue;
                }
                if (part->empty() || *part == ".") continue;
                if (*part == "..") {
                    if (away) return std::nullopt;
                    walked = walked.parent_path();
                    continue;
                }
                walked /= *part;
                if (!away && remote(walked)) {
                    if (!untilShare) return std::nullopt;
                    for (++part; part != path.end(); ++part) walked /= *part;
                    return walked;
                }
                const auto target = disk_.link(walked);
                if (!target) return std::nullopt;
                if (target->empty()) continue;
                next = target->is_absolute() ? *target : walked.parent_path() / *target;
                if (away) next = next->lexically_normal();
                for (++part; part != path.end(); ++part) *next /= *part;
                break;
            }
            if (!next) return walked;
            path = std::move(*next);
        }
        return std::nullopt; // links that lead round in a ring
    }

    std::size_t partsOfShare(const fs::path& path) {
        const auto find = [&]() -> std::size_t {
            for (const auto& share : shares_)
                if (const auto parts = partsOfFolder(path, share); parts != 0) return parts;
            return 0;
        };
        if (const auto parts = find(); parts != 0 || linksRead_) return parts;
        // One of the user's folders on this computer can itself be a link to one on another.
        linksRead_ = true;
        for (const auto& root : roots_)
            if (const auto end = follow(root, true); end && remote(*end)) addShare(*end);
        return find();
    }

    void addShare(const fs::path& folder) {
        auto share = folder;
#if defined(_WIN32)
        // By the share's own name, as a saved path is compared, whichever drive letter it has here.
        if (onDrive(share.native()))
            if (const auto drive = driveAt(share.native()[0]); !drive.target.empty()) share = drive.target / share.relative_path();
#endif
        shares_.push_back(std::move(share));
    }

    Disk disk_;
    std::vector<fs::path> roots_, shares_;
    bool linksRead_ = false;
#if !defined(_WIN32)
    std::vector<Mount> mounts_ = mountsHere();
#endif
};
} // namespace

std::vector<Mount> linuxMounts(std::istream& table) {
    // "36 35 98:0 /root /mounted/on rw,noatime master:1 - type source rw", spaces written as \040.
    std::vector<Mount> mounts;
    for (std::string line; std::getline(table, line);) {
        const auto dash = line.find(" - ");
        if (dash == line.npos) continue;
        std::istringstream before(line), after(line.substr(dash + 3));
        std::string skipped, folder, type;
        before >> skipped >> skipped >> skipped >> skipped >> folder;
        after >> type;
        // "fuse" alone does not say whose files it shows; "fuseblk" is a disk of this computer.
        const std::initializer_list<std::string_view> network{"autofs", "nfs", "nfs4", "cifs", "smb3", "smbfs", "ncpfs", "9p", "afs",
                                                              "ceph", "coda", "davfs", "glusterfs", "lustre", "ocfs2", "gfs2", "fuse"};
        const bool away = type.starts_with("fuse.") || std::find(network.begin(), network.end(), type) != network.end();
        if (!folder.empty()) mounts.push_back({unescaped(folder), away});
    }
    return mounts;
}

bool onOtherComputer(const std::string& path, const std::vector<Mount>& mounts, PathRules rules) {
    const auto name = mountSpelling(path, rules);
    if (name.starts_with("/net/") || name.starts_with("/Network/")) return true;
    // "/.vol/", "/.nofollow/" and "/.resolve/" name any file by a second route.
    if (rules == PathRules::Mac && (name.starts_with("/.") || name.starts_with("/network/"))) return true;
    std::size_t longest = 0;
    bool result = false;
    for (const auto& mount : mounts) { // of two on one folder the later stands on top
        const auto folder = mountSpelling(mount.folder, rules);
        const bool within = folder == "/" || name == folder ||
                            (name.size() > folder.size() && name.starts_with(folder) && name[folder.size()] == '/');
        if (folder.empty() || !within || folder.size() < longest) continue;
        longest = folder.size();
        // The disk the system itself runs from is this computer's, whatever carries it.
        result = mount.away && folder != "/";
    }
    return result;
}

bool isNetworkPath(const fs::path& path) { return Guard({}, {}).remote(path); }

std::optional<fs::path> usablePluginHint(const std::string& hint, const std::vector<std::string>& folders, const Disk& disk) {
    if (hint.empty() || hint.find('\0') != std::string::npos) return std::nullopt;
    try {
        const auto path = fromUtf8(hint);
        if (path.is_absolute()) return Guard(folders, disk).realPath(path);
    } catch (const std::exception&) {
        // Text that is no path at all names no plug-in.
    }
    return std::nullopt;
}

} // namespace adi::scan
