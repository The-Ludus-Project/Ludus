"""Unwind a Linux x86-64 World dump, then resolve player lines with private build-ID-matched symbols."""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from pathlib import Path
import struct
import subprocess
import sys

from elftools.dwarf.callframe import FDE
from elftools.elf.elffile import ELFFile

from retain import PLAYER, build_id

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts/python"))
from world_minidump import EXCEPTION, MODULE, MODULES, THREAD, THREADS, read_streams, records

# Thanks to the Chromium authors, Crashpad minidump/minidump_context.h (AMD64)
# and util/misc/pdb_structures.h (CodeViewRecordBuildID). Map the exception
# context to DWARF register numbers. Never scan other threads for plausible PCs.
DWARF_REGISTERS = (0, 2, 1, 3, 7, 6, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15, 16)
RSP, RIP = 7, 16


def read_crash(dump):
    streams, region = read_streams(dump)
    modules = {}
    for base, size, name, length, offset in records(streams[MODULES], MODULE):
        name_size, = struct.unpack_from("<I", dump, name)
        filename = Path(bytes(region(name + 4, name_size)).decode("utf-16-le")).name
        if filename not in (PLAYER, "libc.so.6"):
            continue
        record = region(offset, length)
        if filename in modules or length <= 4 or record[:4] != b"LEpB":
            raise ValueError(f"Missing or ambiguous ELF identity for {filename}")
        modules[filename] = base, size, record[4:].hex()
    if PLAYER not in modules:
        raise ValueError("Missing World demo image")
    thread_id, length, offset = struct.unpack_from("<I156xII", streams[EXCEPTION])
    context = region(offset, length)
    flags, = struct.unpack_from("<I", context, 48)
    if flags & 0x100003 != 0x100003:
        raise ValueError("Missing AMD64 control or integer registers")
    registers = dict(zip(DWARF_REGISTERS, struct.unpack_from("<17Q", context, 120)))
    for thread, start, size, offset in records(streams[THREADS], THREAD):
        if thread == thread_id:
            return modules, registers, start, region(offset, size)
    raise ValueError("No exception thread stack")


def check_image(path, identifier):
    if not path.is_file() or build_id(path) != identifier:
        raise ValueError(f"Unresolved: retrieve {path.name} for ELF build ID {identifier}")


def caller(entries, pc, registers, read_word):
    # Only register + offset CFA and stack-saved return addresses are supported.
    # Stop on unfamiliar rows instead of guessing past a missing frame.
    for entry in entries:
        if not isinstance(entry, FDE):
            continue
        start = entry["initial_location"]
        if start <= pc < start + entry["address_range"]:
            row = next(row for row in reversed(entry.get_decoded().table) if row["pc"] <= pc)
            break
    else:
        return None
    rule = row["cfa"]
    if rule.reg not in registers or rule.expr is not None or RIP not in row or row[RIP].type != "OFFSET":
        return None
    cfa = registers[rule.reg] + rule.offset
    if cfa <= registers[RSP]:
        return None
    result = registers.copy()
    for number, saved in row.items():
        if not isinstance(number, int):
            continue
        if saved.type == "OFFSET":
            result[number] = read_word(cfa + saved.arg)
        elif saved.type != "SAME_VALUE":
            result.pop(number, None)
    result[RSP] = cfa
    return result


def unwind(dump, symbols, libc=None):
    modules, registers, stack_start, stack = read_crash(dump)
    identity = modules[PLAYER][2]
    player = symbols / identity / PLAYER
    check_image(player, identity)

    def read_word(address):
        offset = address - stack_start
        if not 0 <= offset <= len(stack) - 8:
            raise ValueError("Unwind left the captured thread stack")
        return struct.unpack_from("<Q", stack, offset)[0]

    frames = []
    with ExitStack() as files:
        tables = {}
        for index in range(64):
            # Use the call site to select the FDE, retaining the actual return PC as evidence.
            address = registers[RIP] - int(index != 0)
            for name, (base, size, identifier) in modules.items():
                if base <= address < base + size:
                    break
            else:
                break
            if name not in tables:
                if name != PLAYER and libc is None:
                    raise ValueError(f"Unresolved: retrieve libc.so.6 for ELF build ID {identifier}")
                image = player if name == PLAYER else libc
                check_image(image, identifier)
                elf = ELFFile(files.enter_context(image.open("rb")))
                if elf["e_type"] != "ET_DYN" or elf["e_machine"] != "EM_X86_64":
                    raise ValueError("Expected x86-64 position-independent executable or library")
                tables[name] = elf.get_dwarf_info().EH_CFI_entries()
            frames.append((name, registers[RIP] - base))
            registers = caller(tables[name], address - base, registers, read_word)
            if registers is None:
                break
    return identity, frames


def symbolize(identity, frames, debug):
    check_image(debug, identity)
    addresses = [hex(pc - int(index != 0)) for index, (module, pc) in enumerate(frames) if module == PLAYER]
    if not addresses:
        raise ValueError(f"Unresolved: no player frames for {identity}")
    return subprocess.check_output(["llvm-addr2line-23", "-Cfe", debug, *addresses], text=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path)
    parser.add_argument("symbols", type=Path)
    parser.add_argument("--libc", type=Path, help="Trusted matching libc.so.6 from the reporting system")
    args = parser.parse_args()
    try:
        identifier, trace = unwind(args.dump.read_bytes(), args.symbols, args.libc)
        print(identifier, [(module, hex(pc)) for module, pc in trace], flush=True)
        print(symbolize(identifier, trace, args.symbols / identifier / (PLAYER + ".debug")))
    except (KeyError, OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        sys.exit(f"Cannot resolve the World demo report: {error}")
