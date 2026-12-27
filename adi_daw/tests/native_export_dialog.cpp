// SPDX-License-Identifier: AGPL-3.0-or-later
#include <windows.h>
#include <cstdio>
#include <string>
#include <string_view>

namespace {
struct Picker {
    DWORD pid;
    bool pressed = false;
};

// On a noninteractive window station IsWindowVisible can report false for
// the whole private desktop. Only the top-level picker and its direct Save
// child qualify here. Both still have to be shown and enabled by the fixture.
bool shown(HWND window) {
    if (!IsWindowEnabled(window)) return false;
    if (IsWindowVisible(window)) return true;
    USEROBJECTFLAGS flags{};
    return GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &flags, sizeof(flags), nullptr) &&
           (flags.dwFlags & WSF_VISIBLE) == 0 && (GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE) != 0;
}

// SC-506. Only confirm the fixture's own Export Audio dialog on its private
// desktop. The command ID for Save is independent of the Windows language.
BOOL CALLBACK confirmSave(HWND window, LPARAM param) {
    auto &picker = *reinterpret_cast<Picker *>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != picker.pid || !shown(window))
        return TRUE;
    wchar_t name[64]{};
    if (!GetClassNameW(window, name, 64) || std::wstring_view(name) != L"#32770" ||
        !GetWindowTextW(window, name, 64) || std::wstring_view(name) != L"Export Audio")
        return TRUE;
    const auto save = GetDlgItem(window, IDOK);
    DWORD savePid = 0;
    if (!save || !GetWindowThreadProcessId(save, &savePid) || savePid != picker.pid ||
        GetParent(save) != window || !shown(save))
        return TRUE;
    picker.pressed = PostMessageW(save, BM_CLICK, 0, 0) != FALSE;
    return picker.pressed ? FALSE : TRUE;
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    if (argc != 3) return 2;
    auto name = L"AdiExportTest" + std::to_wstring(GetCurrentProcessId());
    auto command = std::wstring(L"\"") + argv[1] + L"\" --control-test --no-audio --export-native-probe \"" + argv[2] + L"\"";
    const auto desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop) {
        std::fprintf(stderr, "Cannot create the export test desktop (%lu)\n", GetLastError());
        return 2;
    }
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    info.lpDesktop = name.data();
    // Preserve the probe's specific failure message even if the options
    // never reach the file picker on the private desktop.
    info.dwFlags = STARTF_USESTDHANDLES;
    info.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    info.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    info.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(argv[1], command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &info, &child)) {
        std::fprintf(stderr, "Cannot start the export fixture (%lu)\n", GetLastError());
        CloseDesktop(desktop);
        return 2;
    }
    CloseHandle(child.hThread);
    Picker picker{child.dwProcessId};
    const auto deadline = GetTickCount64() + 100000;
    DWORD status = 1;
    while (WaitForSingleObject(child.hProcess, 50) == WAIT_TIMEOUT && GetTickCount64() < deadline)
        if (!picker.pressed)
            EnumDesktopWindows(desktop, confirmSave, reinterpret_cast<LPARAM>(&picker));
    if (WaitForSingleObject(child.hProcess, 0) == WAIT_OBJECT_0)
        GetExitCodeProcess(child.hProcess, &status);
    else {
        std::fprintf(stderr, "Export fixture timed out\n");
        TerminateProcess(child.hProcess, 1);
        WaitForSingleObject(child.hProcess, 5000);
    }
    CloseHandle(child.hProcess);
    CloseDesktop(desktop);
    if (!picker.pressed) std::fprintf(stderr, "The native Save button was never pressed\n");
    return picker.pressed && status == 0 ? 0 : 1;
}
