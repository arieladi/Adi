"""macOS helpers shared by the command bar and the recorder.

The macOS half of winutil.py: the same entry points returning the same shapes,
so recorder.py and logger_daemon.py never learn which machine they are on. See
osutil.py for the selector that picks between the two.

Where Windows has one API per job, macOS splits them:

* a *window* is a CGWindowID in the Quartz window list, which is what
  ``window_info()`` hands back as the opaque handle;
* but you cannot raise a window, only activate the *application* that owns one,
  which is what ``focus_window()`` does after looking the owner back up;
* and none of it works at all without three separate privacy grants, which is
  what ``check_permissions()`` is for.
"""
from __future__ import annotations

import ctypes
import ctypes.util
import sys

# IOKit's HID access verdicts (IOHIDCheckAccess, 10.15+).
_kIOHIDRequestTypeListenEvent = 1
_kIOHIDAccessTypeGranted = 0

# NSApplicationActivationOptions. Deprecated since macOS 14 but still honoured,
# and still the only way to jump the queue when another app is mid-activation.
_NS_ACTIVATE_IGNORING_OTHER_APPS = 1 << 1

_MAX_PARENT_WALK = 16
_APP_MARKER = ".app/Contents/MacOS/"


def enable_dpi_awareness() -> str:
    """Nothing to opt into: macOS never lies to us about the screen.

    winutil's counterpart exists because Windows hands a non-aware process a
    virtualised desktop while pynput reports real pixels. macOS has no such
    split -- pynput, Quartz and tkinter all speak logical points. The Retina
    backing-store factor is a property of the captured *image*, not of the
    process, so recorder._resolve_geometry() measures it from a probe grab
    rather than asking an API here. Returned for the startup banner only.
    """
    return "macos-native"


# ------------------------------------------------------------------- windows


def _frontmost_pid() -> int:
    """PID of the app the user is actually in, per NSWorkspace."""
    try:
        from AppKit import NSWorkspace

        app = NSWorkspace.sharedWorkspace().frontmostApplication()
    except Exception:
        return 0
    return int(app.processIdentifier()) if app is not None else 0


def _window_entry(window_id: int | None = None) -> dict | None:
    """One entry out of the Quartz window list, as a plain dict.

    With a window_id, that exact window (even if it is no longer frontmost).
    Without one, the frontmost *ordinary* window: CGWindowListCopyWindowInfo
    returns front-to-back, so the first eligible window belonging to the
    frontmost application is the one the user is looking at. Eligible means
    layer 0, which rules out the menu bar, the Dock, notification banners and
    the cursor window; a real size; and some opacity, because apps park
    fully transparent helper windows in front of their real ones (Electron ones
    keep a 1440x32 invisible sliver over the menu bar, and it sorts first).
    """
    import Quartz

    if window_id:
        entries = Quartz.CGWindowListCopyWindowInfo(
            Quartz.kCGWindowListOptionIncludingWindow, int(window_id)) or []
        return dict(entries[0]) if entries else None

    entries = Quartz.CGWindowListCopyWindowInfo(
        Quartz.kCGWindowListOptionOnScreenOnly
        | Quartz.kCGWindowListExcludeDesktopElements,
        Quartz.kCGNullWindowID,
    ) or []

    front_pid = _frontmost_pid()
    fallback = None
    for entry in entries:
        if int(entry.get("kCGWindowLayer", 0) or 0) != 0:
            continue
        bounds = entry.get("kCGWindowBounds") or {}
        if not (bounds.get("Width") and bounds.get("Height")):
            continue
        if float(entry.get("kCGWindowAlpha", 1.0) or 0.0) <= 0.0:
            continue
        if fallback is None:
            fallback = entry
        if front_pid and int(entry.get("kCGWindowOwnerPID", 0) or 0) == front_pid:
            return dict(entry)
    return dict(fallback) if fallback is not None else None


def window_info(window_id: int | None = None) -> tuple[int, dict] | tuple[None, None]:
    """Return (window_id, info); info matches the upstream window_change schema.

    The handle is a CGWindowID, this platform's answer to an HWND: opaque to
    everything above, and only ever fed back to focus_window().

    ``title`` comes from kCGWindowName, which macOS blanks out for other apps'
    windows unless Screen Recording has been granted -- one more reason
    check_permissions() refuses to start without it.
    """
    entry = _window_entry(window_id)
    if entry is None:
        return None, None

    number = int(entry.get("kCGWindowNumber", 0) or 0)
    if not number:
        return None, None

    pid = int(entry.get("kCGWindowOwnerPID", 0) or 0)

    # kCGWindowOwnerName is the application name ("Ableton Live 12 Suite"), the
    # closest thing macOS has to the "Live.exe" the Windows side records.
    process_name = entry.get("kCGWindowOwnerName") or ""
    if not process_name and pid:
        try:
            import psutil

            process_name = psutil.Process(pid).name()
        except Exception:
            process_name = ""

    bounds = entry.get("kCGWindowBounds") or {}
    # str(): Quartz hands back pyobjc_unicode, which serialises fine but keeps a
    # live ObjC object in the metadata dicts we compare and cache.
    info = {
        "title": str(entry.get("kCGWindowName") or ""),
        "process_name": str(process_name or "Unknown"),
        "pid": pid,
        "bounds": {
            "left": int(bounds.get("X", 0)),
            "top": int(bounds.get("Y", 0)),
            "width": int(bounds.get("Width", 0)),
            "height": int(bounds.get("Height", 0)),
        },
    }
    return number, info


def focus_window(window_id: int | None) -> bool:
    """Hand focus back to the window the user was in before the bar opened.

    macOS activates applications, not windows, so this raises the *owner* of
    that window; the app then restores its own key window, which is the one we
    latched, because we only ever latch the frontmost one. Like Windows'
    SetForegroundWindow this is only permitted while we are still the active
    app -- exactly the case when the bar calls it -- so again no synthetic
    keystroke is needed and none lands in the recording.
    """
    if not window_id:
        return False
    entry = _window_entry(window_id)
    pid = int((entry or {}).get("kCGWindowOwnerPID", 0) or 0)
    if not pid:
        return False
    try:
        from AppKit import NSRunningApplication

        app = NSRunningApplication.runningApplicationWithProcessIdentifier_(pid)
    except Exception:
        return False
    if app is None:
        return False
    return bool(app.activateWithOptions_(_NS_ACTIVATE_IGNORING_OTHER_APPS))


def activate_self() -> bool:
    """Bring our own process to the front so the bar can take the keyboard.

    A Tk window opened from a process that is not the active application gets
    drawn but never becomes key, and every keystroke keeps going to whatever the
    user was in. Windows needs no equivalent: showing a topmost window there is
    enough. Returns False, harmlessly, if AppKit is unavailable.
    """
    try:
        from AppKit import NSApplication

        NSApplication.sharedApplication().activateIgnoringOtherApps_(True)
    except Exception:
        return False
    return True


# --------------------------------------------------------------- permissions


def permission_host() -> str:
    """The binary macOS attributes our privacy grants to.

    TCC follows the *responsible* process, not the one calling the API: a script
    run from a terminal inherits the terminal's grants, and a python binary
    added to the Screen Recording list does nothing at all. Naming the wrong one
    sends you to the wrong row in System Settings, so walk up to the outermost
    ancestor that is an app bundle and name that.
    """
    host = sys.executable
    try:
        import psutil

        proc = psutil.Process()
    except Exception:
        return host

    for _ in range(_MAX_PARENT_WALK):
        try:
            exe = proc.exe()
        except Exception:
            exe = ""
        if _APP_MARKER in exe:
            host = exe[: exe.index(_APP_MARKER) + len(".app")].rsplit("/", 1)[-1]
        try:
            proc = proc.parent()
        except Exception:
            break
        if proc is None:
            break
    return host


def _screen_recording_granted() -> bool:
    try:
        import Quartz

        return bool(Quartz.CGPreflightScreenCaptureAccess())
    except Exception:
        return True  # cannot tell; do not block on our own ignorance


def _accessibility_granted() -> bool:
    try:
        import ApplicationServices

        return bool(ApplicationServices.AXIsProcessTrusted())
    except Exception:
        return True


def _input_monitoring_granted() -> bool:
    """IOHIDCheckAccess: 0 granted, 1 denied, 2 never asked."""
    try:
        path = ctypes.util.find_library("IOKit")
        iokit = ctypes.cdll.LoadLibrary(path)
        iokit.IOHIDCheckAccess.restype = ctypes.c_int
        iokit.IOHIDCheckAccess.argtypes = [ctypes.c_uint32]
        verdict = iokit.IOHIDCheckAccess(_kIOHIDRequestTypeListenEvent)
    except Exception:
        return True
    return verdict == _kIOHIDAccessTypeGranted


_CHECKS = (
    ("Screen Recording", _screen_recording_granted,
     "without it every captured frame is just your wallpaper, "
     "and window titles come back blank"),
    ("Accessibility", _accessibility_granted,
     "without it the hotkey never fires"),
    ("Input Monitoring", _input_monitoring_granted,
     "without it no clicks or keystrokes are recorded"),
)


def check_permissions() -> list[str]:
    """Printable complaints about missing privacy grants; empty means good to go.

    Every one of these fails silently -- pynput's listeners simply never call
    back and mss quietly hands over the desktop picture -- so a session recorded
    without them is an empty directory and no error. Worth refusing to start.
    """
    missing = [(name, why) for name, granted, why in _CHECKS if not granted()]
    if not missing:
        return []

    host = permission_host()
    lines = [
        f"missing macOS permissions. Grant them to {host} in",
        "System Settings > Privacy & Security, then start this again:",
    ]
    width = max(len(name) for name, _ in missing)
    lines += [f"  - {name:<{width}}  ({why})" for name, why in missing]
    return lines
