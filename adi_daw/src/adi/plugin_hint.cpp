// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/plugin_hint.hpp"

#include <algorithm>
#include <exception>
#include <system_error>
#include <type_traits>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
#include <string_view>
#endif

namespace adi::scan {
namespace {
namespace fs = std::filesystem;

fs::path fromUtf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

bool isSlash(fs::path::value_type c) { return c == '/' || c == '\\'; }

/// The system's own prefixes are ASCII, and read without regard to case.
template <typename Char>
bool startsWithAscii(std::basic_string_view<Char> text, std::type_identity_t<std::basic_string_view<Char>> prefix) {
    const auto lower = [](Char c) { return c >= 'A' && c <= 'Z' ? static_cast<Char>(c - 'A' + 'a') : c; };
    return text.size() >= prefix.size() &&
           std::equal(prefix.begin(), prefix.end(), text.begin(), [&](Char a, Char b) { return lower(a) == lower(b); });
}

bool isWideSlash(wchar_t c) { return c == L'/' || c == L'\\'; }

/// A drive letter and its colon, alone or before a separator.
bool isDrive(std::wstring_view text) {
    return text.size() >= 2 && ((text[0] >= L'A' && text[0] <= L'Z') || (text[0] >= L'a' && text[0] <= L'z')) &&
           text[1] == L':' && (text.size() == 2 || isWideSlash(text[2]));
}

#if defined(_WIN32)
bool sameText(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}
bool startsWith(std::wstring_view text, std::wstring_view prefix) {
    return text.size() >= prefix.size() && sameText(text.substr(0, prefix.size()), prefix);
}

/// Reads the drive table, which contacts nobody. A substituted drive is followed to the folder it stands for.
bool isMappedDrive(wchar_t letter) {
    for (int hops = 0; hops < 26; ++hops) {
        const std::wstring drive{letter, L':'};
        std::array<wchar_t, 1024> buffer{};
        if (QueryDosDeviceW(drive.c_str(), buffer.data(), static_cast<DWORD>(buffer.size())) == 0)
            // No such drive has nothing to read; a longer or unreadable entry is not one to trust.
            return GetLastError() != ERROR_FILE_NOT_FOUND;
        const std::wstring_view target(buffer.data());
        for (const std::wstring_view remote : {LR"(\Device\LanmanRedirector)", LR"(\Device\Mup)", LR"(\Device\WebDavRedirector)",
                                               LR"(\Device\RdpDr)", LR"(\??\UNC\)"})
            if (startsWith(target, remote)) return true;
        constexpr std::wstring_view substituted = LR"(\??\)";
        if (startsWith(target, substituted) && target.size() > substituted.size() + 1 &&
            target[substituted.size() + 1] == L':') {
            letter = target[substituted.size()];
            continue;
        }
        return GetDriveTypeW((drive + L'\\').c_str()) == DRIVE_REMOTE;
    }
    return true;
}

/// This computer's drive table, which contacts nobody.
std::optional<std::wstring> queryDosDevice(wchar_t letter) {
    const std::wstring drive{letter, L':'};
    std::array<wchar_t, 1024> buffer{};
    if (QueryDosDeviceW(drive.c_str(), buffer.data(), static_cast<DWORD>(buffer.size())) == 0) return std::nullopt;
    return std::wstring(buffer.data());
}
#endif

bool samePart(const fs::path& a, const fs::path& b) {
#if defined(_WIN32)
    return sameText(a.native(), b.native());
#else
    return a == b;
#endif
}

/// Strictly inside, by whole parts. Both paths are absolute.
bool isInside(const fs::path& path, const fs::path& folder) {
    auto part = path.begin();
    for (const auto& expected : folder) {
        if (expected.empty()) continue; // a trailing separator
        if (part == path.end() || !samePart(*part, expected)) return false;
        ++part;
    }
    return part != path.end() && !part->empty();
}

#if defined(_WIN32)
fs::path linkTarget(const fs::path& target) { return fs::path(windowsLinkTarget(target.native())); }
#else
fs::path linkTarget(const fs::path& target) { return target; }
#endif

std::optional<fs::path> linkOnDisk(const fs::path& path) {
    std::error_code error;
    const auto type = fs::symlink_status(path, error).type();
#if defined(_MSC_VER)
    const bool link = type == fs::file_type::symlink || type == fs::file_type::junction;
#else
    const bool link = type == fs::file_type::symlink;
#endif
    if (!link) return std::nullopt;
    auto target = fs::read_symlink(path, error);
    if (error) return fs::path();
    return target;
}

/// Walks `path` part by part as the system will, from `real`, where the walk stands with every link resolved, and
/// says whether any step is on another computer. Each step is judged by its text before its link is read, and a
/// link's target is walked in its place, so that dots after a link go up from where it leads.
bool walk(const fs::path& path, const ReadLink& readLink, fs::path& real, int& links) {
#if defined(_WIN32)
    const auto spelled = windowsSubstitutedPath(path.native(), queryDosDevice);
    if (!spelled) return true;
    const fs::path whole(*spelled);
#else
    const fs::path& whole = path;
#endif
    if (whole.has_root_name()) real = whole.root_path();
    else if (whole.has_root_directory()) real = real.root_name() / whole.root_directory();
    if (isNetworkPath(real)) return true;
    for (const auto& part : whole.relative_path()) {
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            real = real.parent_path();
            continue;
        }
        auto next = real / part;
        if (isNetworkPath(next)) return true;
        const auto target = readLink(next);
        if (!target) {
            real = std::move(next);
            continue;
        }
        if (target->empty() || ++links > 32 || walk(linkTarget(*target), readLink, real, links)) return true;
    }
    return false;
}

/// Follows a local path link by link, looking at each target before anything goes through it.
bool leadsToNetwork(const fs::path& path, const ReadLink& readLink) {
    if (isNetworkPath(path)) return true;
    fs::path real;
    int links = 0;
    return walk(path, readLink, real, links);
}

std::optional<fs::path> onDisk(const fs::path& path) {
    std::error_code error;
    auto real = fs::canonical(path, error);
    if (error) return std::nullopt;
    return real;
}
} // namespace

bool isNetworkPath(const fs::path& path) {
    const auto& text = path.native();
    if (text.size() >= 2 && isSlash(text[0]) && isSlash(text[1])) return true;
#if defined(_WIN32)
    if (text.size() >= 2 && text[1] == L':') return isMappedDrive(text[0]);
    return false;
#else
    // The automounter's folders, however the path spells them; macOS's disk ignores letter case.
    const auto normal = path.lexically_normal();
    const std::string_view spelled(normal.native());
    return startsWithAscii(spelled, "/net/") || startsWithAscii(spelled, "/Network/");
#endif
}

std::optional<fs::path> usablePluginHint(const std::string& hint, const std::vector<std::string>& folders,
                                         const RealPath& realPath, const ReadLink& readLink) {
    if (hint.empty() || hint.find('\0') != std::string::npos) return std::nullopt;
    try {
        const auto path = fromUtf8(hint);
        if (!path.is_absolute()) return std::nullopt;
        std::vector<fs::path> roots;
        for (const auto& folder : folders)
            if (auto root = fromUtf8(folder); root.is_absolute()) roots.push_back(root.lexically_normal());
        const auto written = path.lexically_normal();
        // A path written inside a share the user configured goes to that server, as the user asked. On this
        // computer a folder's name vouches for no link inside it, and a link can lead anywhere.
        const bool onUsersShare =
            std::ranges::any_of(roots, [&](const auto& root) { return isNetworkPath(root) && isInside(written, root); });
        // A server reads dots its own way: past the share's name they do not leave the share.
        const bool dots = std::any_of(path.begin(), path.end(), [](const fs::path& part) { return part == ".."; });
        if ((!onUsersShare || dots) && leadsToNetwork(path, readLink ? readLink : ReadLink(linkOnDisk))) return std::nullopt;

        const auto resolve = [&](const fs::path& value) { return realPath ? realPath(value) : onDisk(value); };
        const auto real = resolve(path);
        if (!real) return std::nullopt;
        const bool realIsRemote = isNetworkPath(*real);
        for (const auto& root : roots) {
            // A server that is away must not hold up a song whose plug-in is on this computer.
            if (!realIsRemote && isNetworkPath(root)) continue;
            if (const auto realRoot = resolve(root); realRoot && isInside(*real, *realRoot)) return real;
        }
    } catch (const std::exception&) {
        // Text that is no path at all names no plug-in.
    }
    return std::nullopt;
}

std::wstring windowsLinkTarget(std::wstring_view target) {
    if (!startsWithAscii(target, LR"(\??\)") && !startsWithAscii(target, LR"(\\?\)")) return std::wstring(target);
    target.remove_prefix(4);
    if (startsWithAscii(target, LR"(UNC\)")) return LR"(\\)" + std::wstring(target.substr(4));
    if (startsWithAscii(target, L"Volume{")) return L"\\";
    if (isDrive(target)) return std::wstring(target);
    // GLOBALROOT, a device or a redirector: the kernel reads them its own way, and the guard takes them for a share.
    return LR"(\\)" + std::wstring(target);
}

std::optional<std::wstring> windowsSubstitutedPath(std::wstring_view path, const DosDevice& dosDevice) {
    std::wstring whole(path);
    for (int hops = 0; hops < 26; ++hops) {
        if (whole.size() < 2 || !isDrive(std::wstring_view(whole).substr(0, 2))) return whole;
        const auto entry = dosDevice(whole[0]);
        std::wstring_view folder = entry ? std::wstring_view(*entry) : std::wstring_view();
        if (!startsWithAscii(folder, LR"(\??\)")) return whole;
        folder.remove_prefix(4);
        // A share there (\??\UNC\) makes a mapped drive, which isNetworkPath reads from the table itself.
        if (!isDrive(folder)) return whole;
        while (folder.size() > 2 && isWideSlash(folder.back())) folder.remove_suffix(1);
        auto rest = whole.substr(2);
        if (!rest.empty() && !isWideSlash(rest.front())) rest.insert(rest.begin(), L'\\');
        whole = std::wstring(folder) + rest;
    }
    return std::nullopt;
}

} // namespace adi::scan
