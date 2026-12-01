"""Cook the two-room gameplay traversal fixture into ordinary, independently readable pack entries."""
from pathlib import Path
import json
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts/python"))
from pack_builder import build_bytes


def symbol(text):
    encoded = text.encode("ascii")
    if not encoded or len(encoded) >= 32 or not all(c.isalnum() or c == "-" for c in text):
        raise ValueError(f"Invalid room symbol {text!r}")
    return encoded.ljust(32, b"\0")


def half_metres(*coordinates):
    values = [2 * value for value in coordinates]
    if any(int(value) != value for value in values):
        raise ValueError("The traversal fixture needs coordinates on its half-metre grid")
    return struct.pack(f"{len(values)}b", *map(int, values))


def cook(levels):
    entries = []
    for cell, room in enumerate(("first-room", "second-room")):
        world = json.loads((levels / f"{room}.world.json").read_text())
        entities = world["entities"]

        def one(component):
            entity, = (entity for entity in entities if component in entity["components"])
            return entity

        player = one("player")
        enemy = one("enemy")
        if enemy["components"]["enemy"]["target"] != player["id"]:
            raise ValueError("The guard must reference the persistent player")
        floor = one("collision")["components"]["collision"]
        spawn = player["components"]["transform"]
        recipes = symbol(player["id"]) + symbol(enemy["id"]) + symbol(enemy["components"]["enemy"]["target"])
        recipes += half_metres(spawn["x"], spawn["y"])
        collision = half_metres(*(floor[key] for key in ("x", "y", "half_x", "half_y")))
        variant = next(row["components"]["scatter_variant"] for row in entities if "scatter_variant" in row["components"])
        visual = bytes(round(255 * variant[key]) for key in ("red", "green", "blue"))
        for kind, (name, payload) in enumerate((("entities", recipes), ("collision", collision), ("visual", visual))):
            entries.append((f"{room}/{name}", b"LC01" + bytes((cell, kind, 1)) + payload))
    return build_bytes(entries)


if __name__ == "__main__":
    Path(sys.argv[2]).write_bytes(cook(Path(sys.argv[1])))
