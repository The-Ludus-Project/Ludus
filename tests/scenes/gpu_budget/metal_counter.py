"""Read the M5 GPU Energy model counter. Private macOS interface, offline pilot only."""
from ctypes import (CDLL, POINTER, byref, c_char_p, c_int, c_long, c_longlong,
                    c_uint, c_void_p, create_string_buffer)
import time


# Thanks to vladkens, macmon, https://github.com/vladkens/macmon, and
# si-software-lab, SiliconScope, "Verified IOReport channel map",
# https://github.com/si-software-lab/siliconscope/blob/main/docs/ioreport-channels.md
# for the Energy Model group and the need to distinguish units and overlapping rails.
# We keep one named nJ channel. Its numerical increment is not a calibration.
def bind(library, name, result, *arguments):
    function = getattr(library, name)
    function.argtypes = arguments
    function.restype = result
    return function


class Meter:
    def __init__(self):
        cf = CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        io = CDLL("/usr/lib/libIOReport.dylib")
        pointer = c_void_p
        self.release = bind(cf, "CFRelease", None, pointer)
        self.get = bind(cf, "CFDictionaryGetValue", pointer, pointer, pointer)
        self.size = bind(cf, "CFArrayGetCount", c_long, pointer)
        self.item = bind(cf, "CFArrayGetValueAtIndex", pointer, pointer, c_long)
        self.read = bind(cf, "CFStringGetCString", c_int, pointer, c_char_p, c_long, c_uint)
        self.sample = bind(io, "IOReportCreateSamples", pointer, pointer, pointer, pointer)
        self.name = bind(io, "IOReportChannelGetChannelName", pointer, pointer)
        self.units = bind(io, "IOReportChannelGetUnitLabel", pointer, pointer)
        self.amount = bind(io, "IOReportSimpleGetIntegerValue", c_longlong, pointer, c_int)
        string = bind(cf, "CFStringCreateWithCString", pointer, pointer, c_char_p, c_uint)
        channels = bind(io, "IOReportCopyChannelsInGroup", pointer, pointer, pointer, c_long, c_long, c_long)
        subscribe = bind(io, "IOReportCreateSubscription", pointer, pointer, pointer, POINTER(pointer), c_long, pointer)
        self.utf8 = 0x08000100
        self.key = string(None, b"IOReportChannels", self.utf8)
        group = string(None, b"Energy Model", self.utf8)
        self.channels = channels(group, None, 0, 0, 0)
        self.release(group)
        self.selected = pointer()
        if not self.channels:
            raise ValueError("Energy Model unavailable. Use a supported external meter.")
        self.subscription = subscribe(None, self.channels, byref(self.selected), 0, None)
        if not self.subscription:
            raise ValueError("Cannot subscribe to Energy Model. Use an external meter.")

        # Reading the whole group can take longer than a frame. Request the
        # same nJ channel alone, then verify its name and unit on every read.
        copy_group = bind(cf, "CFDictionaryCreateMutableCopy", pointer, pointer, c_long, pointer)
        copy_array = bind(cf, "CFArrayCreateMutableCopy", pointer, pointer, c_long, pointer)
        remove = bind(cf, "CFArrayRemoveValueAtIndex", None, pointer, c_long)
        replace = bind(cf, "CFDictionarySetValue", None, pointer, pointer, pointer)
        all_entries = self.get(self.channels, self.key)
        if not all_entries:
            raise ValueError("Missing channel list. Use a supported meter.")
        entries = copy_array(None, 0, all_entries)
        for index in reversed(range(self.size(entries))):
            if not self.is_gpu_energy(self.item(entries, index)):
                remove(entries, index)
        if self.size(entries) != 1:
            raise ValueError("Expected one GPU Energy channel in nJ. Check channel availability.")
        self.request = copy_group(None, 0, self.channels)
        replace(self.request, self.key, entries)
        self.release(entries)

    def is_gpu_energy(self, entry):
        return self.decode(self.name(entry)) == "GPU Energy" and self.decode(self.units(entry)) == "nJ"

    def decode(self, value):
        buffer = create_string_buffer(256)
        if value and self.read(value, buffer, len(buffer), self.utf8):
            return buffer.value.decode()
        return ""

    def snapshot(self):
        before = time.monotonic_ns()
        data = self.sample(self.subscription, self.request, None)
        after = time.monotonic_ns()
        if not data:
            raise ValueError("Missing Energy Model sample. Repeat the capture.")
        try:
            entries = self.get(data, self.key)
            matches = []
            for index in range(self.size(entries) if entries else 0):
                entry = self.item(entries, index)
                if self.is_gpu_energy(entry):
                    matches.append(self.amount(entry, 0))
            if len(matches) != 1 or matches[0] < 0:
                raise ValueError("Expected one GPU Energy channel in nJ. Check counter availability and units.")
            return [before, after, matches[0]]
        finally:
            self.release(data)
