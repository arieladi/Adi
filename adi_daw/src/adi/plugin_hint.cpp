// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/plugin_hint.hpp"

#include <algorithm>
#include <exception>
#include <system_error>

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
/// A link's target is stored in the kernel's spelling; a local volume or drive there is not a device path.
fs::path linkTarget(const fs::path& target) {
    std::wstring_view text(target.native());
    if (!startsWith(text, LR"(\??\)") && !startsWith(text, LR"(\\?\)")) return target;
    text.remove_prefix(4);
    if (startsWith(text, LR"(UNC\)")) return fs::path(LR"(\\)" + std::wstring(text.substr(4)));
    if (startsWith(text, L"Volume{")) return fs::path(L"\\");
    return fs::path(text);
}
#else
fs::path linkTarget(const fs::path& target) { return target; }
#endif

/// Follows a local path link by link, looking at each target before anything goes through it.
bool leadsToNetwork(const fs::path& path, int links = 0) {
    if (isNetworkPath(path) || links > 32) return true;
    fs::path walked;
    for (const auto& part : path) {
        walked /= part;
        std::error_code error;
        const auto type = fs::symlink_status(walked, error).type();
#if defined(_MSC_VER)
        const bool link = type == fs::file_type::symlink || type == fs::file_type::junction;
#else
        const bool link = type == fs::file_type::symlink;
#endif
        if (!link) continue;
        const auto target = fs::read_symlink(walked, error);
        if (error || leadsToNetwork(walked.parent_path() / linkTarget(target), links + 1)) return true;
    }
    return false;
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
    return text.starts_with("/net/") || text.starts_with("/Network/");
#endif
}

std::optional<fs::path> usablePluginHint(const std::string& hint, const std::vector<std::string>& folders,
                                         const RealPath& realPath) {
    if (hint.empty() || hint.find('\0') != std::string::npos) return std::nullopt;
    try {
        const auto path = fromUtf8(hint);
        if (!path.is_absolute()) return std::nullopt;
        std::vector<fs::path> roots;
        for (const auto& folder : folders)
            if (auto root = fromUtf8(folder); root.is_absolute()) roots.push_back(root.lexically_normal());
        const auto written = path.lexically_normal();
        const bool writtenInside =
            std::ranges::any_of(roots, [&](const auto& root) { return isInside(written, root); });
        // A server reads dots its own way: past the share's name they do not leave the share.
        const bool dots = std::any_of(path.begin(), path.end(), [](const fs::path& part) { return part == ".."; });
        if ((!writtenInside || dots) && leadsToNetwork(path)) return std::nullopt;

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

} // namespace adi::scan
