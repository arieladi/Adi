// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cerrno>
#include <cstdio>
#include <cwchar>
#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>

namespace {
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
using Desktop = std::unique_ptr<std::remove_pointer_t<HDESK>, decltype(&CloseDesktop)>;
using Window = std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)>;

HANDLE cancelled = nullptr;

BOOL WINAPI cancelTrial(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT)
        return FALSE;
    SetEvent(cancelled);
    return TRUE;
}

int windowsError(const wchar_t *operation) {
    const DWORD errorCode = GetLastError();
    std::fwprintf(stderr, L"SC-313 harness: %ls failed (Win32 %lu)\n", operation, errorCode);
    return 1;
}

void pumpMessages() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

bool isCancelled() {
    return WaitForSingleObject(cancelled, 0) == WAIT_OBJECT_0;
}

bool waitForForeground(HWND expectedForeground) {
    const auto started = GetTickCount64();
    ULONGLONG matchingSince = 0;
    while (!isCancelled() && GetTickCount64() - started < 5000) {
        pumpMessages();
        const auto now = GetTickCount64();
        if (GetForegroundWindow() != expectedForeground)
            matchingSince = 0;
        else if (matchingSince == 0)
            matchingSince = now;
        else if (now - matchingSince >= 150)
            return true;
        Sleep(15);
    }
    return false;
}

void reportForeground() {
    const HWND foreground = GetForegroundWindow();
    const DWORD testingProcess = GetCurrentProcessId();
    DWORD foregroundProcess = 0;
    if (foreground != nullptr)
        GetWindowThreadProcessId(foreground, &foregroundProcess);
    const wchar_t *state = foreground == nullptr ? L"none" : foregroundProcess == testingProcess ? L"self" : L"other";
    std::wprintf(L"SC-313 foreground=%ls foreground_pid=%lu test_pid=%lu\n", state, foregroundProcess, testingProcess);
}

int runCTest(const wchar_t *ctestPath, const wchar_t *buildDirectory, const wchar_t *outputPath,
             DWORD timeoutSeconds, std::wstring &desktopName) {
    SECURITY_ATTRIBUTES inherited{};
    inherited.nLength = static_cast<DWORD>(sizeof(inherited));
    inherited.bInheritHandle = TRUE;
    const HANDLE outputFile = CreateFileW(outputPath, GENERIC_WRITE, FILE_SHARE_READ, &inherited,
                                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (outputFile == INVALID_HANDLE_VALUE)
        return windowsError(L"CreateFileW for CTest output");
    const Handle output(outputFile, CloseHandle);
    const HANDLE inputFile = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited,
                                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (inputFile == INVALID_HANDLE_VALUE)
        return windowsError(L"CreateFileW for CTest input");
    const Handle input(inputFile, CloseHandle);

    // Closing the job ends CTest and its descendants if a trial times out or is cancelled.
    const Handle job(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    if (!job)
        return windowsError(L"CreateJobObjectW");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits,
                                 static_cast<DWORD>(sizeof(limits))))
        return windowsError(L"SetInformationJobObject");

    STARTUPINFOW startup{};
    startup.cb = static_cast<DWORD>(sizeof(startup));
    startup.lpDesktop = desktopName.data();
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input.get();
    startup.hStdOutput = startup.hStdError = output.get();
    PROCESS_INFORMATION processInfo{};
    auto command = std::wstring(L"\"") + ctestPath +
        L"\" -C Debug -R ^adi_ui_shell_tests$ --verbose --output-on-failure --no-tests=error";
    if (!CreateProcessW(ctestPath, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                        nullptr, buildDirectory, &startup, &processInfo))
        return windowsError(L"CreateProcessW for CTest");
    const Handle process(processInfo.hProcess, CloseHandle);
    const Handle primaryThread(processInfo.hThread, CloseHandle);
    if (!AssignProcessToJobObject(job.get(), process.get())) {
        windowsError(L"AssignProcessToJobObject");
        TerminateProcess(process.get(), 1);
        WaitForSingleObject(process.get(), 5000);
        return 1;
    }
    if (ResumeThread(primaryThread.get()) == static_cast<DWORD>(-1))
        return windowsError(L"ResumeThread for CTest");

    const auto started = GetTickCount64();
    for (;;) {
        const DWORD waitResult = WaitForSingleObject(process.get(), 25);
        if (waitResult == WAIT_OBJECT_0)
            break;
        if (waitResult == WAIT_FAILED)
            return windowsError(L"WaitForSingleObject for CTest");
        pumpMessages();
        if (isCancelled() || GetTickCount64() - started >= static_cast<ULONGLONG>(timeoutSeconds) * 1000) {
            std::fwprintf(stderr, L"SC-313 harness: CTest cancelled or timed out\n");
            return 1;
        }
    }
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(process.get(), &exitCode))
        return windowsError(L"GetExitCodeProcess for CTest");
    std::fwprintf(stdout, L"SC-313 harness ctest_exit=%lu\n", exitCode);
    return exitCode == 0 ? 0 : 1;
}

int runTrial(bool useCompanion, const wchar_t *const *arguments, DWORD timeoutSeconds,
             std::wstring &desktopName) {
    Window companion(nullptr, DestroyWindow);
    if (useCompanion) {
        companion.reset(CreateWindowExW(0, L"STATIC", L"ADI SC-313 foreground companion", WS_OVERLAPPEDWINDOW,
                                        CW_USEDEFAULT, CW_USEDEFAULT, 360, 140, nullptr, nullptr,
                                        GetModuleHandleW(nullptr), nullptr));
        if (!companion)
            return windowsError(L"CreateWindowExW for the foreground companion");
        ShowWindow(companion.get(), SW_SHOWNORMAL);
        SetForegroundWindow(companion.get());
    }
    if (!waitForForeground(companion.get())) {
        DWORD observedProcess = 0;
        if (const HWND observedForeground = GetForegroundWindow())
            GetWindowThreadProcessId(observedForeground, &observedProcess);
        std::fwprintf(stderr, L"SC-313 harness: mode %ls unavailable (foreground_pid=%lu)\n",
                      useCompanion ? L"other" : L"none", observedProcess);
        return 1;
    }
    std::fwprintf(stdout, L"SC-313 harness mode=%ls holder_pid=%lu foreground_pid=%lu\n",
                  useCompanion ? L"other" : L"none", GetCurrentProcessId(),
                  useCompanion ? GetCurrentProcessId() : 0UL);
    std::fflush(stdout);
    return runCTest(arguments[2], arguments[3], arguments[4], timeoutSeconds, desktopName);
}
} // namespace

int wmain(int argumentCount, wchar_t **arguments) {
    if (argumentCount == 2 && std::wcscmp(arguments[1], L"--report-foreground") == 0) {
        reportForeground();
        return 0;
    }
    const bool useCompanion = argumentCount == 6 && std::wcscmp(arguments[1], L"other") == 0;
    if (argumentCount != 6 || (!useCompanion && std::wcscmp(arguments[1], L"none") != 0)) {
        std::fwprintf(stderr, L"usage: sc313-windows-repeat --report-foreground\n"
                              L"       sc313-windows-repeat none|other CTestExe BuildDir TestLog TimeoutSeconds\n");
        return 1;
    }
    wchar_t *end = nullptr;
    errno = 0;
    const DWORD timeoutSeconds = std::wcstoul(arguments[5], &end, 10);
    if (end == arguments[5] || *end != L'\0' || errno != 0 || timeoutSeconds < 10 || timeoutSeconds > 3600) {
        std::fwprintf(stderr, L"SC-313 harness: timeout must be between 10 and 3600 seconds\n");
        return 1;
    }

    const Desktop original(OpenInputDesktop(0, FALSE, DESKTOP_SWITCHDESKTOP), CloseDesktop);
    if (!original)
        return windowsError(L"OpenInputDesktop");
    auto desktopName = std::wstring(L"ADI_SC313_") + std::to_wstring(GetCurrentProcessId()) +
                       L"_" + std::to_wstring(GetTickCount64());
    const Desktop privateDesktop(CreateDesktopW(desktopName.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr),
                                 CloseDesktop);
    if (!privateDesktop)
        return windowsError(L"CreateDesktopW");

    const Handle cancelEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    if (!cancelEvent)
        return windowsError(L"CreateEventW");
    cancelled = cancelEvent.get();
    if (!SetConsoleCtrlHandler(cancelTrial, TRUE))
        return windowsError(L"SetConsoleCtrlHandler");
    int status = 1;
    bool switched = false;
    try {
        std::thread trial([&] {
            if (!SetThreadDesktop(privateDesktop.get())) {
                windowsError(L"SetThreadDesktop");
                return;
            }
            if (!SwitchDesktop(privateDesktop.get())) {
                windowsError(L"SwitchDesktop for trial");
                return;
            }
            switched = true;
            try {
                status = runTrial(useCompanion, arguments, timeoutSeconds, desktopName);
            } catch (const std::exception &failure) {
                std::fwprintf(stderr, L"SC-313 harness: trial failed: %hs\n", failure.what());
            }
        });
        trial.join();
    } catch (const std::exception &failure) {
        std::fwprintf(stderr, L"SC-313 harness: could not run desktop thread: %hs\n", failure.what());
    }
    if (switched && !SwitchDesktop(original.get()))
        status = windowsError(L"SwitchDesktop restoring original input");
    SetConsoleCtrlHandler(cancelTrial, FALSE);
    return status;
}
