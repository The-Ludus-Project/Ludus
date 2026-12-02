"""Validate the positional LWDS tombstone history before emitting its C++ layout."""
import json
from pathlib import Path
import re
import sys


def render(versions):
    lines = ['#pragma once', '#include <ludus/foundation/base/types.h>',
             'namespace ludus::world_demo::checkpoint {', 'using namespace ludus::foundation;']
    previous = {}
    retired = set()
    schema = "LWDS.tombstone"
    wire_types = {"uint8": ("uint8", 1), "uint64": ("uint64", 8), "bytes32": ("uint8", 32)}
    for version, definition in enumerate(versions, 1):
        where = f"{schema} version {version}"
        if definition["schema"] != schema or definition["version"] != version:
            raise ValueError(f"{where}: unexpected schema or version")
        reservation = definition["reserved"]
        if (not isinstance(reservation, list)
                or any(type(identity) is not int or not 0 < identity < 2**32 for identity in reservation)
                or len(set(reservation)) != len(reservation)):
            raise ValueError(f"{where}: invalid reserved field IDs")
        reserved = set(reservation)
        names = set()
        fields = {}
        offset = 0
        lines.extend([f"namespace v{version} {{", f"inline constexpr uint32 VERSION = {version};"])
        for identity, name, kind in definition["fields"]:
            if identity in retired or identity in reserved:
                raise ValueError(f"{where}: retired field ID {identity} used by {name}")
            if type(identity) is not int or not 0 < identity < 2**32 or identity in fields:
                raise ValueError(f"{where}: invalid or duplicate field ID {identity}")
            if identity in previous and previous[identity] != (name, kind):
                raise ValueError(f"{where}: field ID {identity} changed meaning or wire type")
            if (name in names or not re.fullmatch(r"[A-Z][a-zA-Z0-9]*", name)
                    or kind not in wire_types):
                raise ValueError(f"{where}: invalid field {name} or width {kind}")
            names.add(name)
            fields[identity] = (name, kind)
            element, width = wire_types[kind]
            lines.extend([f"namespace {name} {{", f"using Value = {element};",
                          f"inline constexpr uint32 ID = {identity};",
                          f"inline constexpr usize OFFSET = {offset};",
                          f"inline constexpr usize WIDTH = {width};", "}"])
            offset += width
        if not (retired | (previous.keys() - fields.keys())) <= reserved:
            raise ValueError(f"{where}: removed IDs must remain reserved")
        lines.extend([f"inline constexpr usize BYTES = {offset};", "}"])
        retired, previous = reserved, fields
    return "\n".join([*lines, "}", ""])


if __name__ == "__main__":
    output = Path(sys.argv[1])
    try:
        header = render([json.loads(Path(path).read_text()) for path in sys.argv[2:]])
    except (KeyError, TypeError, ValueError) as error:
        sys.exit(str(error))
    if not output.exists() or output.read_text() != header:
        output.write_text(header)
