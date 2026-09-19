"""Which platform helpers to use. Import this, never winutil/macutil directly.

The three functions the recorder and the bar have always needed --
``enable_dpi_awareness()``, ``window_info()``, ``focus_window()`` -- plus two
that only macOS has anything to do:

``check_permissions()``  the privacy grants macOS needs and Windows does not
``activate_self()``      claim the keyboard before showing the bar

Both are no-ops on Windows rather than conditionals at every call site, so the
code above this module stays free of ``sys.platform`` tests.
"""
from __future__ import annotations

import sys

PLATFORM = sys.platform

if PLATFORM == "win32":
    from winutil import enable_dpi_awareness, focus_window, window_info

    def check_permissions() -> list[str]:
        """Windows asks for no privacy grants to watch input or the screen."""
        return []

    def activate_self() -> bool:
        """A topmost Toplevel already takes the keyboard on Windows."""
        return True

elif PLATFORM == "darwin":
    from macutil import (
        activate_self,
        check_permissions,
        enable_dpi_awareness,
        focus_window,
        window_info,
    )

else:
    raise ImportError(
        f"the interaction logger has a Windows and a macOS backend; {PLATFORM} "
        "would need its own winutil/macutil equivalent"
    )

__all__ = [
    "PLATFORM",
    "activate_self",
    "check_permissions",
    "enable_dpi_awareness",
    "focus_window",
    "window_info",
]
