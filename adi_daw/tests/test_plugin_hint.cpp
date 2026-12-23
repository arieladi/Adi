// SPDX-License-Identifier: AGPL-3.0-or-later
// The guard every plug-in path out of a file passes before anything opens it (adi/plugin_hint.hpp).
#include "adi/plugin_hint.hpp"
#include "temp_directory.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>

namespace {
namespace fs = std::filesystem;
using adi::scan::isNetworkPath;
using adi::scan::usablePluginHint;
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
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("plug-in hints: %d checks, %d failures\n", checks, failures);
    return failures != 0 ? 1 : 0;
}
