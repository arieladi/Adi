// SPDX-License-Identifier: AGPL-3.0-or-later
// The guard every plug-in path out of a file passes before anything opens it (adi/plugin_hint.hpp).
#include "adi/plugin_hint.hpp"
#include "temp_directory.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <array>
#include <cstring>
#endif

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

namespace {
namespace fs = std::filesystem;
using adi::scan::Disk;
using adi::scan::isNetworkPath;
using adi::scan::usablePluginHint;
int checks = 0, failures = 0;
bool linuxPartRan = false;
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

#if defined(_WIN32)
const fs::path share = "\\\\adi-test.invalid\\share", server = "\\\\server\\plug-ins", local = "C:\\Plug-ins", song = "C:\\song";
#else
const fs::path share = "/net/adi-test.invalid/share", server = "/net/server/plug-ins", local = "/opt/plug-ins", song = "/opt/song";
#endif

/// Whether looking at this path could reach another computer or a device, by the test's own reading.
bool reachesOut(const fs::path& path) {
    auto name = text(path);
#if defined(_WIN32)
    return name.size() < 3 || name[1] != ':' || name[2] != '\\' || name.find(':', 2) != name.npos;
#else
    for (char& c : name)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return name.starts_with("//") || name.starts_with("/net/") || name.starts_with("/network/") || name.starts_with("/.") ||
           name.starts_with("/system/volumes/data/net");
#endif
}

/// A disk that holds the links it is given, where every other path is an ordinary file or folder. It writes
/// down each path it is asked about, so nothing is touched that does not stand here.
struct PretendDisk {
    std::map<fs::path, fs::path> links{};
    std::vector<fs::path> looked{}, resolved{};
    Disk disk() {
        return {[this](const fs::path& path) -> std::optional<fs::path> {
                    looked.push_back(path);
                    const auto link = links.find(path);
                    return link == links.end() ? fs::path{} : link->second;
                },
                [this](const fs::path& path) -> std::optional<fs::path> {
                    resolved.push_back(path);
                    return path.lexically_normal();
                }};
    }
    std::optional<fs::path> open(const std::string& hint, const std::vector<std::string>& folders) {
        looked.clear();
        resolved.clear();
        return usablePluginHint(hint, folders, disk());
    }
    /// Refused with nothing that could reach out looked at, and nothing at all opened.
    bool refuses(const std::string& hint, const std::vector<std::string>& folders) {
        return !open(hint, folders) && resolved.empty() && std::ranges::none_of(looked, reachesOut);
    }
};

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
    const auto doubled = usablePluginHint(text(plugins) + "//Maker//inside.vst3", allowed);
    check(doubled && *doubled == inside, "doubled separators name the same file");
    check(!usablePluginHint(text(plugins / (std::string(40000, 'x') + ".vst3")), allowed) &&
              !usablePluginHint(text(plugins) + [] {
                  std::string deep;
                  for (int i = 0; i < 200000; ++i) deep += "/d";
                  return deep;
              }(), allowed),
          "a path longer than any system opens");
#if defined(_WIN32)
    auto upper = text(inside), folder = text(plugins);
    for (auto* value : {&upper, &folder})
        for (char& c : *value)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    check(usablePluginHint(upper, allowed).has_value() && usablePluginHint(text(inside), {folder}).has_value(),
          "another letter case on Windows, of the path or of the folder");
    auto mixed = text(inside);
    for (std::size_t i = 3, slash = 0; i < mixed.size(); ++i)
        if (mixed[i] == '\\' && slash++ % 2 == 0) mixed[i] = '/';
    const auto slashes = usablePluginHint(mixed, allowed);
    check(slashes && *slashes == inside, "both kinds of slash in one path");
    for (const auto* ending : {".", " ", ". ."})
        if (const auto found = usablePluginHint(text(inside) + ending, allowed); found)
            check(*found == inside, "a trailing dot or space gives the file Windows opens for it, by its real name");
    const auto stream = root / "Plug-ins" / "notes.txt:hidden.vst3";
    std::ofstream(stream) << "module";
    check(fs::exists(stream) && !usablePluginHint(text(stream), allowed) &&
              !usablePluginHint(text(plugins) + "::$INDEX_ALLOCATION\\Maker\\inside.vst3", allowed),
          "a hidden stream of a file is no plug-in, and a folder has no second name");
    for (const auto* device : {"NUL", "CON.vst3", "COM1", "LPT1.vst3", "AUX", "CONIN$"})
        check(!usablePluginHint(text(plugins / device), allowed), std::string("a reserved device name: ") + device);
    std::array<wchar_t, 1024> shortName{};
    if (GetShortPathNameW(inside.c_str(), shortName.data(), static_cast<DWORD>(shortName.size())) != 0 && inside != shortName.data())
        check(is(shortName.data(), inside), "a short 8.3 name gives the file by its real name");
    else
        std::printf("no short names on this disk\n");
    std::array<wchar_t, 64> volume{};
    if (GetVolumeNameForVolumeMountPointW(root.root_path().c_str(), volume.data(), static_cast<DWORD>(volume.size())) != 0)
        check(!usablePluginHint(text(fs::path(std::wstring(volume.data()) + inside.relative_path().native())), allowed),
              "the same file by its volume's identifier is not taken");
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
    // Between the look and the opening someone turns the link to another folder. What was looked at counts.
    module(root / "other" / "Maker" / "inside.vst3");
    const auto turned = usablePluginHint(text(root / "song" / "in" / "Maker" / "inside.vst3"), allowed,
                                         {{}, [&](const fs::path& path) -> std::optional<fs::path> {
                                              fs::remove(root / "song" / "in");
                                              fs::create_directory_symlink(root / "other", root / "song" / "in");
                                              return fs::canonical(path);
                                          }});
    check(turned && *turned == inside, "a link turned after the look opens the file that was looked at");

    unsigned touched = 0;
    const Disk counting{{}, [&](const fs::path&) { ++touched; return std::optional<fs::path>{}; }};
    fs::create_directory_symlink(share, root / "song" / "away", error);
    if (!error) fs::create_directory_symlink(share, plugins / "Maker" / "away", error);
    if (error) return;
    check(!usablePluginHint(text(root / "song" / "away" / "x.vst3"), allowed, counting) && touched == 0,
          "a local link to a share is refused before anything goes through it");
    check(!usablePluginHint(text(plugins / "Maker" / "away" / "x.vst3"), allowed, counting) && touched == 0,
          "so is one inside the user's own local folder");
#if !defined(_WIN32)
    fs::path up;
    for (const auto& part : root / "song")
        if (part != "/") up /= "..";
    fs::create_directory_symlink(up / share.relative_path(), root / "song" / "relative", error);
    check(!error && !usablePluginHint(text(root / "song" / "relative" / "x.vst3"), allowed, counting) && touched == 0,
          "and one written with dots");
#endif
}

// Paths that must be refused with nothing looked at that could reach another computer or a device.
void hostilePaths() {
    PretendDisk disk;
    const std::vector<std::string> allowed{text(local), text(server)};
    std::vector<std::string> hostile{text(share / "x.vst3"),
                                     text(server / ".." / "x" / "y.vst3"),
                                     text(server.parent_path() / "other" / ".." / "plug-ins" / "x.vst3"),
                                     text(server) + "-2/x.vst3",
                                     text(server.parent_path() / "plug" / "x.vst3"),
                                     "//server/share/x.vst3",
                                     "///server/share/x.vst3",
                                     "~somebody/x.vst3",
                                     "",
                                     text(local) + "/" + std::string(40000, 'x')};
#if defined(_WIN32)
    for (const auto* path : {
             // a share, by every spelling Windows has for one
             R"(\\server\share\x.vst3)", R"(\/server\share\x.vst3)", R"(/\server/share/x.vst3)", R"(\\other\plug-ins\x.vst3)",
             R"(\\127.0.0.1\C$\Plug-ins\x.vst3)", R"(\\localhost\C$\Plug-ins\x.vst3)", R"(\\server@SSL\DavWWWRoot\x.vst3)",
             R"(\\?\UNC\server\share\x.vst3)", R"(\\?\UNC\server\plug-ins\x.vst3)", R"(\\.\UNC\server\share\x.vst3)",
             R"(\??\UNC\server\share\x.vst3)", R"(/??/UNC/server/share/x.vst3)", R"(//?/UNC/server/share/x.vst3)",
             // devices and the kernel's own names
             R"(\\?\C:\Plug-ins\x.vst3)", R"(\\.\C:\Plug-ins\x.vst3)", R"(\??\C:\Plug-ins\x.vst3)",
             R"(\\?\GLOBALROOT\Device\Mup\server\share\x.vst3)", R"(\\.\GLOBALROOT\Device\Mup\server\share\x.vst3)",
             R"(\\?\Volume{00000000-0000-0000-0000-000000000000}\Plug-ins\x.vst3)", R"(\\.\pipe\x.vst3)",
             R"(\Device\Mup\server\share\x.vst3)",
             // paths that depend on where the program stands
             R"(\Plug-ins\x.vst3)", R"(/Plug-ins/x.vst3)", R"(C:Plug-ins\x.vst3)", R"(C:)", R"(Plug-ins\x.vst3)",
             // streams, and names read differently alone and inside a longer path
             R"(C:\Plug-ins\x.txt:x.vst3)", R"(C:\Plug-ins::$INDEX_ALLOCATION\x.vst3)", R"(C:\Plug-ins \x.vst3)",
             R"(C:\Plug-ins\.. \x.vst3)", R"(C:\Plug-ins\Maker \x.vst3)"})
        hostile.emplace_back(path);
#else
    for (const auto* path : {"/net/server/share/x.vst3", "/./net/server/share/x.vst3", "/tmp/../net/server/share/x.vst3",
                             "/net/./server/share/x.vst3", "/opt/plug-ins/../../net/server/share/x.vst3",
                             "/../net/server/share/x.vst3", "/Network/Servers/server/x.vst3",
                             "/./Network/Servers/server/x.vst3", "/net/server/plug-ins/../../../opt/plug-ins/x.vst3",
                             "\\\\server\\share\\x.vst3", "C:\\Plug-ins\\x.vst3"})
        hostile.emplace_back(path);
#endif
#if defined(__APPLE__)
    for (const auto* path : {"/NET/server/share/x.vst3", "/network/Servers/server/x.vst3", "/Networ\xE2\x84\xAA/Servers/server/x.vst3",
                             "/System/Volumes/Data/net/server/share/x.vst3", "/system/volumes/data/Net/server/share/x.vst3",
                             "/.vol/1/2/net/server/share/x.vst3", "/.nofollow/net/server/share/x.vst3"})
        hostile.emplace_back(path);
#endif
    for (const auto& hint : hostile)
        check(disk.refuses(hint, allowed), "refused without a touch: " + hint.substr(0, 90));

    const auto maker = local / "Maker", away = maker / "away", x = away / "x.vst3";
    const auto linked = [&](std::map<fs::path, fs::path> links, const fs::path& hint) {
        disk.links = std::move(links);
        return disk.refuses(text(hint), allowed);
    };
    check(linked({{away, share}}, x), "a link in the user's local folder that leads to a share");
    check(linked({{song / "a", song / "b"}, {song / "b", away}, {away, share}}, song / "a" / "x.vst3"), "the third link of a chain");
    check(linked({{song / "a", song / "b"}, {song / "b", song / "a"}}, song / "a" / "x.vst3"), "links that lead round in a ring");
    check(linked({{maker, server.parent_path() / "other"}}, maker / "x.vst3"), "a link to another folder on the user's server");
#if defined(_WIN32)
    check(linked({{away, "\\\\?\\GLOBALROOT\\Device\\Mup\\adi-test.invalid\\share"}}, x), "a link to the kernel's name of a share");
    check(linked({{away, "..\\..\\song\\on"}, {song / "on", share}}, x), "a relative link to a link to a share");
    check(linked({{away, "\\on"}, {"C:\\on", share}}, x), "a link from the top of the drive");
    // Windows takes dots off as text before it follows a link: they go up from where the link stands.
    check(linked({{song / "deep", maker / "deep"}, {song / "away", share}}, song / "deep" / ".." / "away" / "x.vst3"), "dots after a link");
    disk.links = {{away, share}};
    const auto past = disk.open(text(away / ".." / "x.vst3"), allowed);
    check(past && *past == maker / "x.vst3" && std::ranges::count(disk.looked, away) == 0, "a link that the dots take off again");
#else
    check(linked({{away, "../../../net/adi-test.invalid/share"}}, x), "a relative link to a share");
    check(linked({{maker, server / ".." / "x"}}, maker / "x.vst3"), "a link into the user's server and out of its folder by dots");
    check(linked({{away, "/opt/./song/../../net/adi-test.invalid/share"}}, x), "a link written with dots");
    check(linked({{away, "/proc/self/root"}, {"/proc/self/root", "/"}}, away / "net" / "server" / "x.vst3"), "a second name of the whole disk");
    // Dots go up from where a link has led, not from where it stands.
    disk.links = {{song / "deep", local / "Maker" / "deep"}};
    const auto above = disk.open(text(song / "deep" / ".." / "x.vst3"), allowed);
    check(above && *above == maker / "x.vst3", "dots after a link");
#endif
#if defined(__linux__)
    check(!usablePluginHint("/proc/self/root/net/adi-test.invalid/share/x.vst3", allowed, {{}, [](const fs::path& path) {
              check(false, "nothing is opened through /proc: " + text(path));
              return std::optional<fs::path>{};
          }}), "the real second name of the whole disk");
    linuxPartRan = true;
#endif

    // The user's own server: its folder is used, and a link on it is followed only while it stays there.
    disk.links = {{server / "out", share}, {server / "up", ".."}, {server / "current", "versions"}, {server / "back", local}};
    const auto opens = [&](const fs::path& hint, const fs::path& real) {
        const auto found = disk.open(text(hint), allowed);
        return found && *found == real;
    };
    check(opens(server / "Maker" / "x.vst3", server / "Maker" / "x.vst3"), "a share the user configured is used");
    check(opens(server / "current" / "x.vst3", server / "versions" / "x.vst3"), "a link that stays in it");
    check(opens(server / "back" / "x.vst3", local / "x.vst3"), "a link back to the user's folder on this computer");
    for (const auto* name : {"out", "up"}) {
        const auto found = disk.open(text(server / name / "x.vst3"), allowed);
        check(!found && disk.resolved.empty() &&
                  std::ranges::all_of(disk.looked, [](const fs::path& path) { return !reachesOut(path) || text(path).starts_with(text(server)); }),
              std::string("a link that leaves it: ") + name);
    }
    disk.links = {{song / "in", fs::path("..") / local.filename()}};
    check(opens(song / "in" / "x.vst3", local / "x.vst3"), "a relative link into the user's folder on this computer");
    // One of the user's folders on this computer can itself be a link to a share; that share is then the user's.
    disk.links = {{local, share}};
    check(opens(local / "x.vst3", share / "x.vst3") && opens(share / "x.vst3", share / "x.vst3"), "a configured folder that is a link to a share");
    // A path on this computer does not wait for the user's server.
    disk.links = {};
    check(opens(local / "x.vst3", local / "x.vst3") && std::ranges::count(disk.resolved, server) == 0,
          "a plug-in on this computer does not ask the server");
}

/// The mount tables of Linux and macOS, made up, so every computer tests them.
void mountTables() {
    using adi::scan::PathRules;
    std::istringstream table(
        "22 1 259:2 / / rw,relatime shared:1 - ext4 /dev/disk rw\n"
        "31 22 0:44 / /home/user/plain rw,nosuid - fuse remote:/files rw,user_id=1000\n"
        "32 22 0:45 / /home/user/typed rw,nosuid shared:7 master:2 - fuse.sshfs remote:/files rw\n"
        "33 22 8:17 / /media/user/own rw,nosuid shared:8 - fuseblk /dev/other rw\n"
        "34 22 0:46 / /media/user/two\\040words rw - cifs //server/share rw\n"
        "35 22 0:47 / /srv/auto rw - autofs systemd-1 rw\n"
        "36 31 8:18 / /home/user/plain/disk rw - ext4 /dev/third rw\n"
        "37 22 8:19 / /srv/covered rw - ext4 /dev/fourth rw\n"
        "38 37 0:48 / /srv/covered rw - nfs4 server:/share rw\n"
        "39 22 0:49 / /sys/fs/fuse/connections rw - fusectl fusectl rw\n"
        "a line that is no mount\n");
    const auto linuxTable = adi::scan::linuxMounts(table);
    check(linuxTable.size() == 10, "every mount of the table is read");
    const auto onLinux = [&](const char* path) { return adi::scan::onOtherComputer(path, linuxTable, PathRules::Linux); };
    for (const auto* path : {"/home/user/plain", "/home/user/plain/x.vst3", "/home/user/typed/x.vst3", "/media/user/two words/x.vst3",
                             "/srv/auto/x.vst3", "/srv/covered/x.vst3", "/net/server/x.vst3"})
        check(onLinux(path), std::string("Linux, on another computer: ") + path);
    for (const auto* path : {"/", "/home/user/x.vst3", "/home/user/plainer/x.vst3", "/home/user/PLAIN/x.vst3", "/media/user/own/x.vst3",
                             "/home/user/plain/disk/x.vst3", "/sys/fs/fuse/connections"})
        check(!onLinux(path), std::string("Linux, on this computer: ") + path);

    const std::vector<adi::scan::Mount> mac{{"/", false},
                                            {"/System/Volumes/Data", false},
                                            {"/System/Volumes/Data/home", true},
                                            {"/Volumes/Share", true},
                                            {"/Users/user/mnt/share", true},
                                            {"/System/Volumes/Data/Users/user/other", true},
                                            {"/Volumes/Own", false}};
    const auto onMac = [&](const char* path) { return adi::scan::onOtherComputer(path, mac, PathRules::Mac); };
    for (const auto* path : {"/Volumes/Share", "/Volumes/Share/x.vst3", "/volumes/SHARE/x.vst3", "/System/Volumes/Data/Volumes/Share/x.vst3",
                             "/system/volumes/DATA/Volumes/share/x.vst3", "/System/Volumes/Data/System/Volumes/Data/Volumes/Share/x.vst3",
                             "/Users/user/mnt/share/x.vst3", "/System/Volumes/Data/Users/user/mnt/share/x.vst3",
                             "/Users/user/other/x.vst3", "/System/Volumes/Data/Users/user/other/x.vst3", "/home/x.vst3",
                             "/System/Volumes/Data/home/x.vst3", "/System/Volumes/Data/net/server/x.vst3", "/Network/Servers/x.vst3",
                             "/.vol/1/2/x.vst3"})
        check(onMac(path), std::string("macOS, on another computer: ") + path);
    for (const auto* path : {"/", "/System/Volumes/Data", "/Library/Audio/Plug-Ins/VST3/x.vst3", "/System/Volumes/Data/Library/x.vst3",
                             "/Users/user/mnt/shared/x.vst3", "/Volumes/Own/x.vst3", "/System/Volumes/Data/Volumes/Own/x.vst3"})
        check(!onMac(path), std::string("macOS, on this computer: ") + path);
}

void networkPaths() {
#if defined(_WIN32)
    const std::string own = R"(\\SERVER\Plug-ins\Maker\x.vst3)";
#else
    const std::string own = "/net/server/plug-ins/Maker/x.vst3";
#endif
    check(!isNetworkPath(fs::temp_directory_path()), "a folder on this computer's own drive");
    check(isNetworkPath(own) && isNetworkPath(share), "a share by its name");
    PretendDisk disk;
    check(disk.open(own, {text(local), text(server)}).has_value() && std::ranges::count(disk.resolved, fs::path(own)) == 1,
          "a share the user configured is used, in any letter case where that is the same name");
    // The user's server may be away: a plug-in on this computer does not wait for it.
    const adi::test::TempDirectory temp("plugin_hint", "local");
    const auto here = fs::canonical(temp.path());
    check(disk.open(text(here / "x.vst3"), {text(server), text(here)}).has_value() && std::ranges::count(disk.resolved, server) == 0,
          "a plug-in on this computer does not ask the server");
}

#if defined(_WIN32)
/// A drive letter that stands for something for as long as this lives. Nothing is contacted by making one.
class DriveLetter {
public:
    explicit DriveLetter(const std::wstring& target) : target_(target) {
        for (wchar_t letter = L'Z'; letter > L'C' && name_.empty(); --letter) {
            const std::wstring name{letter, L':'};
            std::array<wchar_t, 512> used{};
            if (QueryDosDeviceW(name.c_str(), used.data(), static_cast<DWORD>(used.size())) != 0 || GetLastError() != ERROR_FILE_NOT_FOUND) continue;
            if (DefineDosDeviceW(flags, name.c_str(), target_.c_str()) != 0) name_ = name;
        }
    }
    ~DriveLetter() {
        if (!name_.empty()) DefineDosDeviceW(flags | DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE, name_.c_str(), target_.c_str());
    }
    DriveLetter(const DriveLetter&) = delete;
    DriveLetter& operator=(const DriveLetter&) = delete;
    [[nodiscard]] fs::path folder() const { return name_ + L"\\"; }
    [[nodiscard]] bool made() const { return !name_.empty(); }

private:
    static constexpr DWORD flags = DDD_RAW_TARGET_PATH | DDD_NO_BROADCAST_SYSTEM;
    std::wstring target_, name_{};
};

void drives() {
    const adi::test::TempDirectory temp("plugin_hint", "drives");
    const auto root = fs::canonical(temp.path());
    const auto plugins = root / "Plug-ins", inside = plugins / "inside.vst3", outside = root / "song" / "outside.vst3";
    for (const auto& path : {inside, outside}) module(path);
    PretendDisk disk;
    {
        // As Windows writes one down for "net use".
        const DriveLetter mapped(LR"(\Device\LanmanRedirector\;Z:0000000000012345\server\plug-ins)");
        if (!mapped.made()) {
            std::printf("no drive letter could be made on this account\n");
            return;
        }
        const auto hint = text(mapped.folder() / "x.vst3");
        check(isNetworkPath(mapped.folder()) && disk.refuses(hint, {text(plugins)}), "a mapped drive is refused without a touch");
        check(disk.open(hint, {text(mapped.folder())}).has_value() && disk.open(hint, {text(server)}).has_value() &&
                  disk.open(text(server / "x.vst3"), {text(mapped.folder())}).has_value(),
              "unless the user configured it, by its letter or by the share's name");
        disk.links = {{root / "song" / "away", mapped.folder()}};
        check(disk.refuses(text(root / "song" / "away" / "x.vst3"), {text(plugins)}), "nor is one reached through a link");
        disk.links.clear();
    }
    for (const auto* target : {LR"(\??\UNC\server\share)", LR"(\Device\Mup\server\share)", LR"(\??\GLOBALROOT\Device\Mup\server\share)",
                               LR"(\Device\WebDavRedirector\;Y:0000000000012345\server@SSL\share)"}) {
        const DriveLetter other(target);
        check(other.made() && isNetworkPath(other.folder()) && disk.refuses(text(other.folder() / "x.vst3"), {text(plugins)}),
              "another way a letter can stand for a share");
    }
    {
        const DriveLetter substituted(LR"(\??\)" + plugins.native());
        const auto found = usablePluginHint(text(substituted.folder() / "inside.vst3"), {text(plugins)});
        check(found && *found == inside, "a substituted drive that stands for the user's folder");
        const auto back = usablePluginHint(text(inside), {text(substituted.folder())});
        check(back && *back == inside, "and a substituted drive the user configured");
    }
    {
        const DriveLetter substituted(LR"(\??\)" + (root / "song" / "away").native());
        disk.links = {{root / "song" / "away", share}};
        check(!isNetworkPath(substituted.folder()) && disk.refuses(text(substituted.folder() / "x.vst3"), {text(plugins)}),
              "a substituted drive is followed with its whole path, and a link in that is seen");
    }
    {
        // Dots stop at the top of a drive before Windows looks up what the letter stands for.
        const DriveLetter substituted(LR"(\??\)" + (plugins / "deep").native());
        disk.links = {{plugins / "deep" / "away", share}};
        check(disk.refuses(text(substituted.folder() / ".." / "away" / "x.vst3"), {text(plugins)}), "dots do not lead out of a substituted drive");
    }
    {
        const DriveLetter first(LR"(\??\)" + (plugins / "deep").native());
        const DriveLetter second(LR"(\??\)" + (first.folder() / "in").native());
        disk.links = {{plugins / "deep" / "in" / "away", share}};
        check(disk.refuses(text(second.folder() / "away" / "x.vst3"), {text(plugins)}), "a drive that stands for a folder on another such drive");
    }
}

/// Makes a folder into a junction with exactly these two names: the one Windows follows, the one it shows.
bool junction(const fs::path& path, const std::wstring& stored, const std::wstring& shown) {
    fs::create_directory(path);
    const HANDLE folder = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (folder == INVALID_HANDLE_VALUE) return false;
    const auto bytes = [](const std::wstring& name) { return static_cast<USHORT>(name.size() * sizeof(wchar_t)); };
    const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
    const std::array<USHORT, 6> head{static_cast<USHORT>(8 + bytes(stored) + bytes(shown) + 4), 0, 0, bytes(stored),
                                     static_cast<USHORT>(bytes(stored) + 2), bytes(shown)};
    std::vector<char> data(16u + bytes(stored) + bytes(shown) + 4u);
    std::memcpy(data.data(), &tag, sizeof tag);
    std::memcpy(data.data() + 4, head.data(), sizeof head);
    std::memcpy(data.data() + 16, stored.data(), bytes(stored));
    std::memcpy(data.data() + 16 + bytes(stored) + 2, shown.data(), bytes(shown));
    DWORD returned = 0;
    const bool made = DeviceIoControl(folder, FSCTL_SET_REPARSE_POINT, data.data(), static_cast<DWORD>(data.size()), nullptr, 0, &returned, nullptr) != 0;
    CloseHandle(folder);
    return made;
}

void junctions() {
    const adi::test::TempDirectory temp("plugin_hint", "junctions");
    const auto root = fs::canonical(temp.path());
    const auto plugins = root / "Plug-ins", inside = plugins / "inside.vst3", outer = root / "song";
    for (const auto& path : {inside, outer / "outside.vst3"}) module(path);
    std::vector<fs::path> resolved;
    // The links are this disk's own; nothing is opened, only written down.
    const Disk disk{{}, [&](const fs::path& path) -> std::optional<fs::path> { resolved.push_back(path); return std::nullopt; }};
    const auto kernel = [](const fs::path& path) { return LR"(\??\)" + path.native(); };
    if (!junction(outer / "in", kernel(plugins), plugins.native())) {
        std::printf("no junction could be made here\n");
        return;
    }
    const auto found = usablePluginHint(text(outer / "in" / "inside.vst3"), {text(plugins)});
    check(found && *found == inside, "a junction that ends in the user's folder");
    int number = 0;
    for (const auto* stored : {LR"(\??\UNC\adi-test.invalid\share\)", LR"(\??\GLOBALROOT\Device\Mup\adi-test.invalid\share\)",
                               LR"(\??\GLOBALROOT\Device\LanmanRedirector\adi-test.invalid\share\)", LR"(\Device\Mup\adi-test.invalid\share\)",
                               LR"(\??\pipe\)"}) {
        // It says that it leads into the user's folder.
        const auto name = plugins / ("away" + std::to_string(number++));
        resolved.clear();
        const bool made = junction(name, stored, plugins.native());
        check(made && !usablePluginHint(text(name / "inside.vst3"), {text(plugins)}, disk) && resolved.empty(),
              "a junction is read by the name Windows follows: " + text(fs::path(stored)));
        RemoveDirectoryW(name.c_str());
    }
    resolved.clear();
    check(junction(plugins / "far", kernel(outer), plugins.native()) &&
              !usablePluginHint(text(plugins / "far" / "outside.vst3"), {text(plugins)}),
          "a junction that shows one local folder and leads to another");
    std::array<wchar_t, 64> volume{};
    if (GetVolumeNameForVolumeMountPointW(root.root_path().c_str(), volume.data(), static_cast<DWORD>(volume.size())) != 0) {
        const std::wstring name(volume.data());
        check(junction(outer / "disk", LR"(\??\)" + name.substr(4), name), "mount this disk in a folder");
        const auto mounted = usablePluginHint(text(outer / "disk" / inside.relative_path()), {text(plugins)});
        check(mounted && *mounted == inside, "a disk mounted in a folder is one of this computer's");
        check(!usablePluginHint(text(outer / "disk" / (outer / "outside.vst3").relative_path()), {text(plugins)}), "and is no way out");
        resolved.clear();
        check(junction(plugins / "nas", LR"(\??\UNC\adi-test.invalid\share\)", plugins.native()) &&
                  !usablePluginHint(text(outer / "disk" / (plugins / "nas" / "inside.vst3").relative_path()), {text(plugins)}, disk) &&
                  resolved.empty(),
              "a link on it to a share is seen through that folder");
    }
    for (const auto& name : {outer / "in", outer / "disk", plugins / "far", plugins / "nas"}) RemoveDirectoryW(name.c_str());
}
#endif
} // namespace

int main() {
    try {
        folders();
        hostilePaths();
        networkPaths();
        mountTables();
        // Asked of the running system, so that part cannot be compiled out unseen.
        check(linuxPartRan == fs::exists("/proc/self/mountinfo"), "the part for Linux runs there, and only there");
#if defined(_WIN32)
        drives();
        junctions();
#endif
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("plug-in hints: %d checks, %d failures\n", checks, failures);
    return failures != 0 ? 1 : 0;
}
