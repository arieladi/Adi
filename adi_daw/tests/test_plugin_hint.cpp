// SPDX-License-Identifier: AGPL-3.0-or-later
// The guard every plug-in path out of a file passes before anything opens it (adi/plugin_hint.hpp).
#include "adi/plugin_hint.hpp"
#include "temp_directory.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>

namespace {
namespace fs = std::filesystem;
using adi::scan::isNetworkPath;
using adi::scan::usablePluginHint;
using adi::scan::windowsLeadsToNetwork;
using adi::scan::windowsLinkTarget;
using adi::scan::windowsNormalPath;
using adi::scan::windowsSubstitutedPath;
int checks = 0, failures = 0;
void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what.c_str());
    }
}
std::string text(const fs::path& path) {
    const auto bytes = path.u8string();
    return {bytes.begin(), bytes.end()};
}
void module(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "module";
}
/// Refused, with nothing resolved and no link read on the test's server: links on this computer are read from
/// disk, and a path that names the server counts as touching it.
bool refusedUntouched(const std::string& hint, const std::vector<std::string>& allowed) {
    unsigned touched = 0;
    const auto resolve = [&](const fs::path&) {
        ++touched;
        return std::optional<fs::path>{};
    };
    const auto look = [&](const fs::path& path) -> std::optional<fs::path> {
        if (text(path).find("adi-test.invalid") != std::string::npos) {
            ++touched;
            return std::nullopt;
        }
        std::error_code error;
        if (!fs::is_symlink(fs::symlink_status(path, error))) return std::nullopt;
        auto target = fs::read_symlink(path, error);
        return error ? fs::path() : target;
    };
    const bool refused = !usablePluginHint(hint, allowed, resolve, look);
    if (touched != 0) std::printf("touched %u times: %s\n", touched, hint.c_str());
    return refused && touched == 0;
}

void folders() {
    const adi::test::TempDirectory temp("plugin_hint", "folders");
    const auto root = fs::canonical(temp.path());
    const auto plugins = root / "Plug-ins";
    const auto inside = plugins / "Maker" / "inside.vst3";
    const auto beside = root / "Plug-ins Extra" / "beside.vst3", outside = root / "song" / "outside.vst3";
    for (const auto& path : {inside, beside, outside}) module(path);
    const std::vector<std::string> allowed{text(plugins)};
    const auto is = [&](const fs::path& hint, const fs::path& real) {
        const auto found = usablePluginHint(text(hint), allowed);
        return found && *found == real;
    };
    check(is(inside, inside), "a file inside the folder");
    check(is(plugins / "Maker" / ".." / "Maker" / "inside.vst3", inside), "dots that stay inside");
    check(is(root / "song" / ".." / "Plug-ins" / "Maker" / "inside.vst3", inside), "dots that end inside");
    check(!usablePluginHint(text(outside), allowed), "a file outside the folder");
    check(!usablePluginHint(text(plugins / ".." / "song" / "outside.vst3"), allowed), "dots that lead out");
    check(!usablePluginHint(text(beside), allowed), "a sibling whose name begins like the folder's");
    check(!usablePluginHint(text(plugins), allowed), "the folder itself is not a plug-in in it");
    check(!usablePluginHint(text(plugins / "absent.vst3"), allowed), "a file that is not there");
    check(!usablePluginHint(text(inside), {}) && !usablePluginHint("", allowed) &&
              !usablePluginHint("Plug-ins/Maker/inside.vst3", {"Plug-ins"}),
          "no folder, no path and a relative path");
    check(!usablePluginHint(text(inside) + std::string("\0.vst3", 6), allowed), "a path with a null byte");
    check(!usablePluginHint("\xff\xfe\xfd", allowed), "text that is no path");
    check(usablePluginHint(text(inside), {text(root / "absent"), text(plugins / "")}).has_value(),
          "a folder written with a trailing separator, after one that is not there");
#if defined(_WIN32)
    auto upper = text(inside), folder = text(plugins);
    for (auto* value : {&upper, &folder})
        for (char& c : *value)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    check(usablePluginHint(upper, allowed).has_value() && usablePluginHint(text(inside), {folder}).has_value(),
          "another letter case on Windows, of the path or of the folder");
#endif

    std::error_code error;
    fs::create_directory_symlink(plugins, root / "song" / "in", error);
    if (!error) fs::create_directory_symlink(root / "song", plugins / "out", error);
    if (error) {
        std::printf("links not made on this account: %s\n", error.message().c_str());
        return;
    }
    check(is(root / "song" / "in" / "Maker" / "inside.vst3", inside), "a link that ends inside");
    check(!usablePluginHint(text(plugins / "out" / "outside.vst3"), allowed), "a link inside that leads out");
#if defined(_WIN32)
    const fs::path share = "\\\\adi-test.invalid\\share";
#else
    const fs::path share = "/net/adi-test.invalid/share";
#endif
    fs::create_directory_symlink(share, root / "song" / "away", error);
    if (error) return;
    unsigned touched = 0;
    check(!usablePluginHint(text(root / "song" / "away" / "x.vst3"), allowed,
                            [&](const fs::path&) { ++touched; return std::optional<fs::path>{}; }) &&
              touched == 0,
          "a local link to a share is refused before anything goes through it");
    check(refusedUntouched(text(root / "song" / "away" / "x.vst3"), allowed),
          "a local link to a share is refused before its target is read");
    // Inside a folder on this computer a link can still lead to a share: the folder vouches for no link in it.
    fs::create_directories(plugins / "sub");
    fs::create_directory_symlink(share, plugins / "sub" / "away", error);
    if (!error)
        check(refusedUntouched(text(plugins / "sub" / "away" / "x.vst3"), allowed),
              "a link inside a local plug-in folder that leads to a share is refused before it is touched");
#if !defined(_WIN32)
    // The system reads dots and links its own way, so the guard reads them as it does, before it looks.
    fs::path up; // from the test's folder up to the top
    for (auto part = std::next(root.begin()); part != root.end(); ++part) up /= "..";
    const std::vector<std::string> remote{
        "/./net/adi-test.invalid/share/x.vst3", text(root / up / "net" / "adi-test.invalid" / "x.vst3"),
        "/./Network/Servers/adi-test.invalid/x.vst3", "/net/./adi-test.invalid/x.vst3",
        // macOS's disk ignores letter case, and so does the name of its automounter's folder.
        "/NET/adi-test.invalid/share/x.vst3", "/network/Servers/adi-test.invalid/x.vst3",
        // There KELVIN SIGN is the letter k too.
        "/Networ\xE2\x84\xAA/Servers/adi-test.invalid/x.vst3", "/\xE2\x84\xAA/../Networ\xE2\x84\xAA/Servers/adi-test.invalid"};
    for (const auto& hint : remote)
        check(refusedUntouched(hint, allowed), "refused before it is touched: " + hint);
    fs::create_directory_symlink(up / ".." / "net" / "adi-test.invalid" / "share", root / "song" / "rel_away", error);
    if (!error)
        check(refusedUntouched(text(root / "song" / "rel_away" / "x.vst3"), allowed),
              "a relative link to a share is refused before it is touched");
    // Dots after a link go up from where the link goes, not from where it is written.
    fs::create_directories(root / "a" / "b");
    fs::create_directory_symlink(share, root / "a" / "evil", error);
    if (!error) fs::create_directory_symlink(root / "a" / "b", root / "song" / "hop", error);
    if (!error)
        check(refusedUntouched(text(root / "song" / "hop" / ".." / "evil" / "x.vst3"), allowed),
              "dots after a link are read from where the link goes");
    fs::create_directory_symlink(fs::path("..") / "Plug-ins", root / "song" / "rel_in", error);
    if (!error) check(is(root / "song" / "rel_in" / "Maker" / "inside.vst3", inside), "a relative link that ends inside");
#endif
}

/// Windows' own spellings, read as plain text so that every platform tests them; the drive table is the test's.
void windowsSpellings() {
    // A link's target in the kernel's spelling: only a drive or a volume of this computer is local.
    for (const std::wstring target : {LR"(\??\GLOBALROOT\Device\Mup\adi-test.invalid\share)",
                                      LR"(\??\globalroot\Device\LanmanRedirector\adi-test.invalid\share)",
                                      LR"(\\?\GLOBALROOT\Device\Mup\adi-test.invalid\share)",
                                      LR"(\??\Device\WebDavRedirector\adi-test.invalid\share)",
                                      LR"(\??\UNC\adi-test.invalid\share)", LR"(\??\1:\x)",
                                      LR"(\??\Volume{0}\adi-test.invalid)"})
        check(isNetworkPath(fs::path(windowsLinkTarget(target))), "a device path is a network path");
    check(windowsLinkTarget(LR"(\??\UNC\adi-test.invalid\share)") == LR"(\\adi-test.invalid\share)" &&
              windowsLinkTarget(LR"(\??\C:\Plug-ins)") == LR"(C:\Plug-ins)" &&
              windowsLinkTarget(LR"(\\?\d:\Plug-ins)") == LR"(d:\Plug-ins)" &&
              windowsLinkTarget(LR"(\??\Volume{0}\)").empty() && windowsLinkTarget(LR"(\\?\Volume{0})").empty() &&
              windowsLinkTarget(LR"(..\x)") == LR"(..\x)",
          "a share, a drive, a mounted volume and a relative target keep their meaning");

    // Win32 takes the dots off as text before it follows any link.
    check(windowsNormalPath(LR"(C:\Users\All Users\..\u)") == LR"(C:\Users\u)" &&
              windowsNormalPath(LR"(c:/a/./b//c/)") == LR"(c:\a\b\c)" && windowsNormalPath(LR"(C:\..\..\x)") == LR"(C:\x)" &&
              windowsNormalPath(LR"(C:\)") == LR"(C:\)" && windowsNormalPath(LR"(..\x\..\..\y)") == LR"(..\..\y)" &&
              windowsNormalPath(LR"(\a\..\b)") == LR"(\b)" &&
              windowsNormalPath(LR"(\\adi-test.invalid\s\..\x)") == LR"(\\adi-test.invalid\s\..\x)",
          "dots are read as text, and a share is left to its server");

    std::vector<wchar_t> asked;
    const adi::scan::DosDevice table = [&](wchar_t drive) -> std::optional<std::wstring> {
        asked.push_back(drive);
        switch (drive) {
        case L'X': return LR"(\??\C:\dir\link)";
        case L'Y': return LR"(\??\X:\deeper\)";
        case L'R': return LR"(\??\C:\)";
        case L'Z': return LR"(\Device\LanmanRedirector\;Z:0000\adi-test.invalid\share)";
        case L'L': return LR"(\??\L:\loop)";
        default: return std::nullopt;
        }
    };
    const auto substituted = [&](std::wstring_view path) {
        return windowsSubstitutedPath(path, table).value_or(L"refused");
    };
    check(substituted(LR"(X:\x.vst3)") == LR"(C:\dir\link\x.vst3)", "a substituted drive is the whole folder it stands for");
    check(substituted(LR"(Y:\x.vst3)") == LR"(C:\dir\link\deeper\x.vst3)" && substituted(LR"(R:\x.vst3)") == LR"(C:\x.vst3)",
          "a drive substituted for a substituted drive, and for a drive's root");
    check(substituted(LR"(Z:\x.vst3)") == LR"(Z:\x.vst3)" && substituted(LR"(C:\x.vst3)") == LR"(C:\x.vst3)",
          "a mapped drive and a drive of its own stay as written");
    check(substituted(LR"(L:\x.vst3)") == L"refused", "a drive substituted for itself is refused");
    check(substituted(LR"(X:\..\evil\x.vst3)") == LR"(C:\dir\link\evil\x.vst3)" &&
              substituted(LR"(Y:\..\..\x.vst3)") == LR"(C:\dir\link\deeper\x.vst3)",
          "dots stop at a substituted drive's root, as Win32 reads them before it looks the drive up");
    asked.clear();
    check(substituted(LR"(\\adi-test.invalid\share\x.vst3)") == LR"(\\adi-test.invalid\share\x.vst3)" && asked.empty(),
          "a share is no drive");

    // The walk on Windows, over a disk of the test's: each link and the target the kernel stores for it.
    const std::map<std::wstring, std::wstring> links{
        {LR"(C:\Users\All Users)", LR"(C:\ProgramData)"},
        {LR"(C:\Users\u\nas)", LR"(\??\UNC\adi-test.invalid\share)"},
        {LR"(C:\dir\link\evil)", LR"(\??\UNC\adi-test.invalid\share)"},
        {LR"(C:\mnt\data)", LR"(\??\Volume{0}\)"},
        {LR"(C:\mnt\data\nas)", LR"(\??\UNC\adi-test.invalid\share)"},
        {LR"(C:\mnt\data\up)", LR"(..\..\Plug-ins)"},
        {LR"(C:\a\hop)", LR"(b\..\..\Users\u\nas)"},
        {LR"(C:\a\in)", LR"(b\..\..\Plug-ins)"},
        {LR"(C:\a\via)", LR"(\??\X:\evil)"},
        {LR"(C:\a\top)", LR"(\Users\u\nas)"},
    };
    std::vector<std::wstring> looked;
    const adi::scan::WindowsReadLink readLink = [&](const std::wstring& path) -> std::optional<std::wstring> {
        looked.push_back(path);
        const auto link = links.find(path);
        if (link == links.end()) return std::nullopt;
        return link->second;
    };
    const auto remote = [](wchar_t drive) { return drive == L'Z'; };
    const auto reaches = [&](std::wstring_view path) {
        looked.clear();
        const bool network = windowsLeadsToNetwork(path, table, remote, readLink);
        const bool named = std::ranges::any_of(looked, [](const std::wstring& at) {
            return at.find(L"adi-test.invalid") != std::wstring::npos;
        });
        return network && !named;
    };
    check(reaches(LR"(C:\Users\All Users\..\u\nas\x.vst3)"),
          "dots after a link are read as Win32 reads them, as text, before the link is followed");
    check(reaches(LR"(X:\..\evil\x.vst3)"), "dots before a substituted drive's folder stay inside it");
    check(reaches(LR"(C:\mnt\data\nas\x.vst3)"), "a link on a mounted volume is read through the folder it is mounted on");
    check(reaches(LR"(C:\a\hop\x.vst3)") && reaches(LR"(C:\a\via\x.vst3)") && reaches(LR"(C:\a\top\x.vst3)"),
          "a relative, a substituted and a root target are read as the kernel reads them");
    check(reaches(LR"(C:\mnt\data\up\x.vst3)"), "a relative link that would leave a mounted volume is refused");
    check(reaches(LR"(Z:\x.vst3)") && reaches(LR"(\\adi-test.invalid\share\x.vst3)"), "a mapped drive and a share");
    for (const std::wstring_view local : {LR"(C:\Plug-ins\Maker\x.vst3)", LR"(C:\Users\All Users\..\u\plug\x.vst3)",
                                          LR"(C:\mnt\data\Maker\x.vst3)", LR"(C:\a\in\Maker\x.vst3)",
                                          LR"(X:\x.vst3)", LR"(C:\Users\u\nas\..\x.vst3)", LR"(C:\..\..)"})
        check(!windowsLeadsToNetwork(local, table, remote, readLink), "stays on this computer");
}

void networkPaths() {
    std::vector<std::string> touched;
    const auto record = [&](const fs::path& path) -> std::optional<fs::path> {
        touched.push_back(text(path));
        return path.lexically_normal();
    };
#if defined(_WIN32)
    const std::vector<std::string> shares{
        R"(\\server\share\x.vst3)",
        "//server/share/x.vst3",
        R"(\/server\share\x.vst3)",
        R"(\\?\UNC\server\share\x.vst3)",
        R"(\\?\C:\Plug-ins\x.vst3)",
        R"(\\.\C:\Plug-ins\x.vst3)",
        R"(\\server\plug-ins\..\x\y.vst3)",
        R"(\\server\other\..\plug-ins\x.vst3)",
        R"(\\server\plug-ins-2\x.vst3)",
        R"(\\other\plug-ins\x.vst3)",
    };
    const std::string configured = R"(\\server\plug-ins)", own = R"(\\SERVER\Plug-ins\Maker\x.vst3)", local = R"(C:\Plug-ins)";
    check(!isNetworkPath(fs::temp_directory_path()), "a folder on this computer's own drive");
#else
    const std::vector<std::string> shares{"//server/share/x.vst3", "/net/server/share/x.vst3",
                                          "/Network/Servers/server/x.vst3", "/net/server/plug-ins/../x/y.vst3",
                                          "/net/server/other/../plug-ins/x.vst3"};
    const std::string configured = "/net/server/plug-ins", own = "/net/server/plug-ins/Maker/x.vst3", local = "/opt/plug-ins";
#endif
    for (const auto& share : shares) {
        const bool refused = !usablePluginHint(share, {local, configured}, record);
        check(refused && touched.empty(), "refused without being touched: " + share);
        touched.clear();
    }
    check(usablePluginHint(own, {local, configured}, record).has_value() && std::ranges::count(touched, own) == 1,
          "a share the user configured is used");
    touched.clear();
    // The user's server may be away: a plug-in on this computer does not wait for it.
    const adi::test::TempDirectory temp("plugin_hint", "local");
    const auto here = fs::canonical(temp.path());
    check(usablePluginHint(text(here / "x.vst3"), {configured, text(here)}, record).has_value() &&
              std::ranges::count(touched, configured) == 0,
          "a plug-in on this computer does not ask the server");
}
} // namespace

int main() {
    try {
        folders();
        networkPaths();
        windowsSpellings();
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("plug-in hints: %d checks, %d failures\n", checks, failures);
    return failures != 0 ? 1 : 0;
}
