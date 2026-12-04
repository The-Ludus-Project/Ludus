"""Check WindowServer metadata for a visible window owned by the launched process."""
from __future__ import annotations

import ctypes
import os


class GameWindowProbe:
    def __init__(self) -> None:
        graphics = ctypes.CDLL("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
        foundation = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        self._copy_windows = graphics.CGWindowListCopyWindowInfo
        self._copy_windows.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
        self._copy_windows.restype = ctypes.c_void_p
        self._count = foundation.CFArrayGetCount
        self._count.argtypes = [ctypes.c_void_p]
        self._count.restype = ctypes.c_long
        self._item = foundation.CFArrayGetValueAtIndex
        self._item.argtypes = [ctypes.c_void_p, ctypes.c_long]
        self._item.restype = ctypes.c_void_p
        self._value = foundation.CFDictionaryGetValue
        self._value.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        self._value.restype = ctypes.c_void_p
        self._number = foundation.CFNumberGetValue
        self._number.argtypes = [ctypes.c_void_p, ctypes.c_long, ctypes.POINTER(ctypes.c_int32)]
        self._number.restype = ctypes.c_bool
        self._release = foundation.CFRelease
        self._release.argtypes = [ctypes.c_void_p]
        self._release.restype = None
        self._owner_pid = ctypes.c_void_p.in_dll(graphics, "kCGWindowOwnerPID")
        self._layer = ctypes.c_void_p.in_dll(graphics, "kCGWindowLayer")

    def _read_number(self, window: int, key: ctypes.c_void_p) -> int | None:
        value = self._value(window, key)
        result = ctypes.c_int32()
        if value and self._number(value, 3, ctypes.byref(result)):  # kCFNumberSInt32Type
            return result.value
        return None

    def __call__(self, pid: int) -> bool:
        # kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID.
        windows = self._copy_windows(1 | 16, 0)
        if not windows:
            return False
        try:
            for index in range(self._count(windows)):
                window = self._item(windows, index)
                owner = self._read_number(window, self._owner_pid)
                if owner is None or owner <= 0 or self._read_number(window, self._layer) != 0:
                    continue
                try:
                    if owner == pid or os.getpgid(owner) == pid:
                        return True
                except (ProcessLookupError, PermissionError):
                    continue
            return False
        finally:
            self._release(windows)
