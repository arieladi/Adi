// SPDX-License-Identifier: AGPL-3.0-or-later
#include <windows.h>
#include <cstdio>
#include <string>
#include <string_view>

namespace {
struct Picker {
    DWORD pid;
    bool pressed = false, diagnostic = false;
    bool sawChild = false, sawDialog = false, sawTitle = false, sawReady = false, sawSave = false;
    DWORD postError = 0, enumerationError = 0;
};

// SC-506. Only confirm the fixture's own Export Audio dialog on its private
// desktop. The command ID for Save is independent of the Windows language.
BOOL CALLBACK confirmSave(HWND window, LPARAM param) {
    auto &picker = *reinterpret_cast<Picker *>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != picker.pid) return TRUE;
    picker.sawChild = true;
    wchar_t name[64]{};
    if (!GetClassNameW(window, name, 64) || std::wstring_view(name) != L"#32770") return TRUE;
    picker.sawDialog = true;
    const bool exporting = GetWindowTextW(window, name, 64) && std::wstring_view(name) == L"Export Audio";
    if (picker.diagnostic) {
        const auto button = GetDlgItem(window, IDOK);
        const auto owner = GetWindow(window, GW_OWNER);
        int children = 0, views = 0;
        for (auto item = GetWindow(window, GW_CHILD); item && children < 128; item = GetWindow(item, GW_HWNDNEXT)) {
            ++children;
            if (GetWindowLongPtrW(item, GWL_STYLE) & WS_VISIBLE) ++views;
        }
        std::fprintf(stderr, "Fixture dialog style visible %d, child count %d (%d visible), button style visible %d\n",
                     (GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE) != 0, children, views,
                     button && (GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE) != 0);
        DWORD ownerPid = 0;
        if (owner) GetWindowThreadProcessId(owner, &ownerPid);
        const bool overExport = ownerPid == picker.pid && GetWindowTextW(owner, name, 64) &&
                                std::wstring_view(name) == L"Export Audio";
        std::fprintf(stderr, "Fixture dialog: export %d, owned by export %d, visible %d, enabled %d, "
                             "hung %d, IDOK %d visible %d enabled %d, Cancel %d, direct UI %d, shell view %d\n",
                     exporting, overExport, IsWindowVisible(window), IsWindowEnabled(window), IsHungAppWindow(window),
                     button != nullptr, button && IsWindowVisible(button), button && IsWindowEnabled(button),
                     GetDlgItem(window, IDCANCEL) != nullptr,
                     FindWindowExW(window, nullptr, L"DirectUIHWND", nullptr) != nullptr,
                     FindWindowExW(window, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr);
    }
    if (!exporting) return TRUE;
    picker.sawTitle = true;
    if (!IsWindowVisible(window) || !IsWindowEnabled(window)) return TRUE;
    picker.sawReady = true;
    const auto save = GetDlgItem(window, IDOK);
    if (save) picker.sawSave = true;
    if (!save || !IsWindowVisible(save) || !IsWindowEnabled(save))
        return TRUE;
    picker.pressed = PostMessageW(save, BM_CLICK, 0, 0) != FALSE;
    if (!picker.pressed) picker.postError = GetLastError();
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
    // Inspect the fixture from its own desktop without displaying it on the screen.
    const auto original = GetThreadDesktop(GetCurrentThreadId());
    const bool attached = original && SetThreadDesktop(desktop);
    if (!attached) std::fprintf(stderr, "Cannot inspect the private desktop (%lu)\n", GetLastError());
    Picker picker{child.dwProcessId};
    const auto deadline = GetTickCount64() + 100000;
    DWORD status = 1;
    auto next = GetTickCount64() + 4000;
    while (WaitForSingleObject(child.hProcess, 50) == WAIT_TIMEOUT && GetTickCount64() < deadline) {
        picker.diagnostic = GetTickCount64() >= next;
        if (picker.diagnostic) next += 7000;
        if (!picker.pressed && !EnumDesktopWindows(desktop, confirmSave, reinterpret_cast<LPARAM>(&picker)) && !picker.pressed)
            picker.enumerationError = GetLastError();
    }
    if (WaitForSingleObject(child.hProcess, 0) == WAIT_OBJECT_0)
        GetExitCodeProcess(child.hProcess, &status);
    else {
        std::fprintf(stderr, "Export fixture timed out\n");
        TerminateProcess(child.hProcess, 1);
        WaitForSingleObject(child.hProcess, 5000);
    }
    CloseHandle(child.hProcess);
    if (attached && !SetThreadDesktop(original)) {
        std::fprintf(stderr, "Cannot leave the private desktop (%lu)\n", GetLastError());
        status = 1;
    }
    CloseDesktop(desktop);
    if (!picker.pressed)
        std::fprintf(stderr, "The native Save button was never pressed (child %d, dialog %d, title %d, ready %d, "
                             "Save %d, post error %lu, enumeration error %lu)\n",
                     picker.sawChild, picker.sawDialog, picker.sawTitle, picker.sawReady, picker.sawSave,
                     picker.postError, picker.enumerationError);
    return picker.pressed && status == 0 ? 0 : 1;
}
