"""Resolve the controlled arm64 World demo caller from a retained Crashpad dump and package."""

import argparse
from pathlib import Path
import re
import struct
import subprocess
import sys
from uuid import UUID

from macos_editor_symbols import macho_uuids

# Thanks to the Chromium authors, Crashpad, compat/non_win/dbghelp.h (module, thread
# and exception streams), minidump/minidump_context.h (ARM64) and
# minidump/minidump_module_writer.cc (CodeView PDB70 UUID).
# https://chromium.googlesource.com/crashpad/crashpad/+/main/minidump/
# Only the qualification fixture's frame-pointer chain is supported here.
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


def read_crash(dump):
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

    images = []
    for base, size, name, length, offset in records(streams[MODULES], MODULE):
        name_size, = struct.unpack_from("<I", dump, name)
        path = bytes(region(name + 4, name_size)).decode("utf-16-le")
        if Path(path).name == PLAYER:
            codeview = region(offset, length)
            if codeview[:4] != b"RSDS":
                raise ValueError("Missing player CodeView UUID")
            images.append((UUID(bytes_le=bytes(codeview[4:20])), base, size))
    if len(images) != 1:
        raise ValueError("Expected exactly one World demo image in the report")
    (identifier, base, size), = images

    # The exception context identifies the crashing thread, not a worker or the handler.
    thread_id, length, offset = struct.unpack_from("<I156xII", streams[EXCEPTION])
    flags, frame = struct.unpack_from("<I236xQ", region(offset, length))
    if flags & 0x00400001 != 0x00400001:
        raise ValueError("Expected an ARM64 control context")
    addresses = []
    for thread, start, stack_size, stack_offset in records(streams[THREADS], THREAD):
        if thread != thread_id:
            continue
        stack = region(stack_offset, stack_size)
        while start <= frame <= start + stack_size - 16 and len(addresses) < 64:
            parent, link = struct.unpack_from("<QQ", stack, frame - start)
            # Strip pointer authentication bits and step back to the ARM64 call instruction.
            caller = (link & 0x0000FFFFFFFFFFFF) - 4
            if base <= caller < base + size:
                addresses.append(caller)
            if parent <= frame:
                break
            frame = parent
        break
    return identifier, base, addresses


def resolve(dump, package, symbols):
    identifier, base, addresses = read_crash(dump.read_bytes())
    executable = package / f"{PLAYER}.app/Contents/MacOS/{PLAYER}"
    dwarf = symbols / "Contents/Resources/DWARF" / PLAYER
    for artifact in (executable, dwarf):
        if not artifact.is_file():
            raise ValueError(f"Unresolved: retrieve {artifact} for arm64 UUID {identifier}")
        actual = macho_uuids(artifact).get("arm64")
        if actual != identifier:
            raise ValueError(f"Unresolved: {artifact} has {actual}, need arm64 UUID {identifier}")
    if not addresses:
        raise ValueError(f"Unresolved: no player caller on the captured stack for {identifier}")
    frames = subprocess.check_output(
        ["xcrun", "atos", "-arch", "arm64", "-o", dwarf, "-l", hex(base), *map(hex, addresses)], text=True
    )
    for frame in frames.splitlines():
        if "TriggerWorldQualificationCrash" in frame and re.search(r"crash_reporting\.mm:[1-9]\d*", frame):
            return f"{identifier} {frame}"
    raise ValueError(f"Unresolved: no controlled caller line for {identifier}. Check the retained DWARF line table.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path)
    parser.add_argument("package", type=Path)
    parser.add_argument("symbols", type=Path, help="Path to the candidate .app.dSYM bundle")
    arguments = parser.parse_args()
    try:
        print(resolve(arguments.dump, arguments.package, arguments.symbols))
    except (KeyError, OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        sys.exit(f"Cannot resolve the World demo report: {error}")
