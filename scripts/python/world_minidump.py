"""Bounded directory and record decoding shared by the World demo handoff tools."""

import struct

# Thanks to the Chromium authors, Crashpad, compat/non_win/dbghelp.h (module, thread
# and exception streams), minidump/minidump_context.h (ARM64) and
# minidump/minidump_module_writer.cc (CodeView PDB70 UUID).
# https://chromium.googlesource.com/crashpad/crashpad/+/main/minidump/
PLAYER = "ludus_world_demo"
MODULE = struct.Struct("<QI8xI52xII24x")
THREAD = struct.Struct("<I20xQII8x")
DIRECTORY = struct.Struct("<III")
THREADS, MODULES, EXCEPTION = 3, 4, 6


def records(data, layout):
    count, = struct.unpack_from("<I", data)
    if len(data) != 4 + count * layout.size:
        raise ValueError("Invalid minidump list size")
    return layout.iter_unpack(data[4:])


def read_streams(dump):
    def region(offset, size):
        if offset + size > len(dump):
            raise ValueError("Truncated minidump")
        return memoryview(dump)[offset:offset + size]

    magic, count, directory = struct.unpack_from("<4s4xII", dump)
    if magic != b"MDMP":
        raise ValueError("Expected a Crashpad minidump")
    streams = {}
    for kind, size, offset in DIRECTORY.iter_unpack(region(directory, count * DIRECTORY.size)):
        if kind in (THREADS, MODULES, EXCEPTION):
            if kind in streams:
                raise ValueError("Duplicate crash stream")
            streams[kind] = region(offset, size)
    return streams, region
