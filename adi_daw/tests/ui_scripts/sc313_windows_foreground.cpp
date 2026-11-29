// SPDX-License-Identifier: AGPL-3.0-or-later
#include "juce/ui_floating.hpp"
#include "../ui_test_hygiene.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <optional>
#include <string_view>

namespace {
using namespace adi;
using namespace adi::ui;

int fail(const char *reason) {
    std::fprintf(stderr, "SC-313 FAIL: %s\n", reason);
    return 1;
}

template <class Predicate>
bool waitFor(Predicate ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        if (ready())
            return true;
        MSG message{};
        if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT)
                return false;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        } else {
            (void)MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

constexpr wchar_t coverClassName[] = L"AdiSc313Cover";

struct CoverSearch {
    DWORD process;
    HWND window = nullptr;
};

BOOL CALLBACK findCover(HWND candidate, LPARAM data) {
    auto &search = *reinterpret_cast<CoverSearch *>(data);
    DWORD process = 0;
    (void)GetWindowThreadProcessId(candidate, &process);
    if (process != search.process || !IsWindowVisible(candidate) || GetWindow(candidate, GW_OWNER) != nullptr ||
        (GetWindowLongPtrW(candidate, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0)
        return TRUE;
    wchar_t className[32]{};
    if (GetClassNameW(candidate, className, 32) == 0 || std::wstring_view(className) != coverClassName)
        return TRUE;
    search.window = candidate;
    return FALSE;
}

HWND nativeHandle(juce::Component &component) {
    auto *peer = component.getPeer();
    return peer != nullptr ? static_cast<HWND>(peer->getNativeHandle()) : nullptr;
}

HWND hit(POINT point) {
    const auto window = WindowFromPoint(point);
    return window != nullptr ? GetAncestor(window, GA_ROOT) : nullptr;
}

// Switch like a user on the isolated input desktop. SetForegroundWindow is
// subject to the foreground lock and can leave an automated check inconclusive.
bool clickWindow(HWND window, POINT point) {
    POINT cursor{};
    if (!waitFor([&] { return hit(point) == window; }) || !SetCursorPos(point.x, point.y) ||
        !GetCursorPos(&cursor) || hit(cursor) != window)
        return false;
    INPUT events[2]{};
    events[0].type = events[1].type = INPUT_MOUSE;
    events[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    events[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    return SendInput(2, events, static_cast<int>(sizeof(INPUT))) == 2;
}

bool foregroundCase(const char *label, HWND foreground, std::optional<POINT> click, HWND expectedHit, POINT overlap,
                    HWND editor) {
    const auto reached = (!click || clickWindow(foreground, *click)) && waitFor([&] {
        return GetForegroundWindow() == foreground && hit(overlap) == expectedHit &&
               IsWindowVisible(editor) && !IsIconic(editor);
    });
    if (!reached) {
        std::fprintf(stderr, "SC-313 FAIL: %s; foreground=%p (wanted %p), overlap=%p (wanted %p)\n",
                     label, static_cast<void *>(GetForegroundWindow()), static_cast<void *>(foreground),
                     static_cast<void *>(hit(overlap)), static_cast<void *>(expectedHit));
        return false;
    }
    std::printf("SC-313 PASS: %s\n", label);
    return true;
}

int serveCover() {
    // A visible, normal non-topmost window in a separate process, without an ADI owner.
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    windowClass.lpszClassName = coverClassName;
    if (RegisterClassW(&windowClass) == 0)
        return fail("the covering process could not register its window class");
    const auto cover = CreateWindowExW(0, windowClass.lpszClassName, L"SC-313 covering window", WS_OVERLAPPEDWINDOW,
                                       CW_USEDEFAULT, CW_USEDEFAULT, 320, 280, nullptr, nullptr, windowClass.hInstance,
                                       nullptr);
    if (cover == nullptr)
        return fail("the covering process could not create its window");
    ShowWindow(cover, SW_SHOWNOACTIVATE);
    MSG message{};
    BOOL received = 0;
    while ((received = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return received == -1 ? 1 : 0;
}

int run(DWORD coverProcess) {
    std::puts("SC-313 probe: checking the input desktop");
    const auto inputDesktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (inputDesktop == nullptr)
        return fail("an interactive Windows input desktop is required");
    (void)CloseDesktop(inputDesktop);

    CoverSearch coverSearch{coverProcess};
    if (!waitFor([&] {
            EnumWindows(findCover, reinterpret_cast<LPARAM>(&coverSearch));
            return coverSearch.window != nullptr;
        }))
        return fail("the independent covering window never became visible");
    const auto cover = coverSearch.window;

    RECT area{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0) ||
        area.right - area.left < 650 || area.bottom - area.top < 400)
        return fail("the Windows work area is too small for the three test windows");

    // Use live JUCE peers with no project UI. The ownership operation is the same one
    // used by FloatingHost::setAlwaysOnTop, and the native desktop supplies the z-order.
    juce::DocumentWindow ownerWindow("ADI SC-313", juce::Colours::black, 0, true);
    juce::DocumentWindow editor("SC-313 editor", juce::Colours::darkgrey, 0, true);
    ownerWindow.setVisible(true);
    editor.setVisible(true);
    const auto ownerHandle = nativeHandle(ownerWindow);
    const auto editorHandle = nativeHandle(editor);
    if (ownerHandle == nullptr || editorHandle == nullptr)
        return fail("ADI and the editor need real HWNDs");

    const auto position = [&](HWND window, int x, int y, int width, int height) {
        return SetWindowPos(window, HWND_TOP, static_cast<int>(area.left) + x, static_cast<int>(area.top) + y, width, height,
                            SWP_NOACTIVATE) != FALSE;
    };
    if (!position(cover, 300, 98, 320, 280) || !position(ownerHandle, 28, 40, 520, 330) ||
        !position(editorHandle, 190, 115, 260, 170))
        return fail("the three window rectangles could not be arranged");

    // Click inside the windows, away from their shared rectangle and native title bars.
    const POINT ownerClick{area.left + 100, area.top + 304};
    const POINT coverClick{area.left + 590, area.top + 180};
    const POINT overlap{area.left + 360, area.top + 170};
    for (const auto window : {ownerHandle, cover, editorHandle}) {
        RECT bounds{};
        if (!GetWindowRect(window, &bounds) || !PtInRect(&bounds, overlap))
            return fail("the test point is outside a window's actual bounds");
    }

    if (!FloatingHost::floatAboveOwner(editor, &ownerWindow, false) ||
        GetWindow(editorHandle, GW_OWNER) != nullptr || FloatingHost::nativelyTopmost(editor))
        return fail("the legacy control needs an initially unowned, non-topmost editor");
    if (!clickWindow(ownerHandle, ownerClick) || !waitFor([&] { return GetForegroundWindow() == ownerHandle; }))
        return fail("ADI could not take the foreground before the legacy promotion");
    // Before SC-313, JUCE promoted the editor globally. Use that path as a positive control.
    editor.setAlwaysOnTop(true);
    if (!FloatingHost::nativelyTopmost(editor))
        return fail("JUCE did not set WS_EX_TOPMOST for the control case");
    if (!foregroundCase("ADI starts in the foreground", ownerHandle, std::nullopt, editorHandle, overlap, editorHandle) ||
        !foregroundCase("JUCE topmost editor covers the foreground program", cover, coverClick, editorHandle, overlap,
                        editorHandle))
        return 1;

    if (!FloatingHost::floatAboveOwner(editor, &ownerWindow, true))
        return fail("the production setting could not apply native ownership");
    editor.setAlwaysOnTop(false); // Clear JUCE's component flag as FloatingHost does.
    if (!FloatingHost::nativelyOwnedBy(editor, ownerWindow) || FloatingHost::nativelyTopmost(editor))
        return fail("the production setting did not make the editor ADI-owned and non-topmost");
    const bool passed =
        foregroundCase("owned editor stays above active ADI", ownerHandle, ownerClick, editorHandle, overlap,
                       editorHandle) &&
        foregroundCase("the other foreground program covers the visible editor", cover, coverClick, cover, overlap,
                       editorHandle) &&
        foregroundCase("returning to ADI restores the editor above it", ownerHandle, ownerClick, editorHandle, overlap,
                       editorHandle);
    return passed ? 0 : 1;
}
} // namespace

int main(int argc, char **argv) {
    adi::uitest::noDialogs();
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc == 2 && std::string_view(argv[1]) == "--cover")
        return serveCover();
    if (argc == 3 && std::string_view(argv[1]) == "--cover-pid") {
        const std::string_view pid(argv[2]);
        DWORD process = 0;
        const auto parsed = std::from_chars(pid.data(), pid.data() + pid.size(), process);
        if (parsed.ec == std::errc{} && parsed.ptr == pid.data() + pid.size() && process != 0 &&
            process != GetCurrentProcessId())
            return run(process);
    }
    return fail("use sc313-windows-foreground.ps1 to run the two-process probe");
}
