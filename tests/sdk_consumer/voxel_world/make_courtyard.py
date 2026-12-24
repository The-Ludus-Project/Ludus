#!/usr/bin/env python3
"""Write Voxel Courtyard, the named voxel World's MagicaVoxel source. The same bytes on every host."""
import argparse
import hashlib
from pathlib import Path
import struct

# MagicaVoxel axes: X right, Y into the page, Z up. The importer gives each voxel a 0.1 m edge.
WIDTH = DEPTH = 128
HEIGHT = 48
GROUND = 4
VERSION = 200
STONE, GRASS, PATH, BRICK, ROOF, LEAF, TRUNK, WATER = range(1, 9)
PALETTE = {
    STONE: (150, 146, 138), GRASS: (88, 132, 62), PATH: (186, 166, 128), BRICK: (164, 84, 62),
    ROOF: (70, 82, 110), LEAF: (52, 104, 48), TRUNK: (96, 68, 44), WATER: (60, 120, 170),
}


def make_courtyard():
    """Return {(x, y, z): palette index} for a walled court with towers, an arcade, trees and a pond."""
    voxels = {}

    def fill(x0, x1, y0, y1, z0, z1, index):
        for z in range(z0, z1):
            for y in range(y0, y1):
                for x in range(x0, x1):
                    voxels[x, y, z] = index

    fill(0, WIDTH, 0, DEPTH, 0, GROUND, GRASS)
    fill(58, 70, 0, DEPTH, GROUND - 1, GROUND, PATH)
    fill(0, WIDTH, 58, 70, GROUND - 1, GROUND, PATH)
    # Outer walls with a gate on each side and battlements.
    for x0, x1, y0, y1 in ((0, 128, 0, 4), (0, 128, 124, 128), (0, 4, 0, 128), (124, 128, 0, 128)):
        fill(x0, x1, y0, y1, GROUND, 20, BRICK)
        for y in range(y0, y1):
            for x in range(x0, x1):
                if (x + y) // 4 % 2 == 0:
                    voxels[x, y, 20] = voxels[x, y, 21] = BRICK
    for x0, x1, y0, y1 in ((58, 70, 0, 4), (58, 70, 124, 128), (0, 4, 58, 70), (124, 128, 58, 70)):
        for z in range(GROUND, 18):
            for y in range(y0, y1):
                for x in range(x0, x1):
                    del voxels[x, y, z]
    # Corner towers with stepped roofs.
    for cx in (0, WIDTH - 20):
        for cy in (0, DEPTH - 20):
            fill(cx, cx + 20, cy, cy + 20, GROUND, 32, STONE)
            for step in range(8):
                fill(cx + step, cx + 20 - step, cy + step, cy + 20 - step, 32 + 2 * step, 34 + 2 * step, ROOF)
    # An arcade of columns along two sides of the court.
    for column in range(24, 104, 8):
        for y in (24, 100):
            fill(column, column + 3, y, y + 3, GROUND, 16, STONE)
        fill(column, column + 8, 24, 27, 16, 19, STONE)
        fill(column, column + 8, 100, 103, 16, 19, STONE)
    # Trees: a trunk and a rounded crown with holes, so many small faces stay exposed.
    for cx, cy in ((42, 42), (86, 42), (42, 86), (86, 86)):
        fill(cx - 1, cx + 2, cy - 1, cy + 2, GROUND, 18, TRUNK)
        for z in range(14, 32):
            for y in range(cy - 9, cy + 10):
                for x in range(cx - 9, cx + 10):
                    distance = (x - cx) ** 2 + (y - cy) ** 2 + (z - 23) ** 2
                    if distance <= 81 and (x * 7 + y * 13 + z * 5) % 11 > 2:
                        voxels[x, y, z] = LEAF
    # A pond where the paths cross.
    for y in range(52, 76):
        for x in range(52, 76):
            if (x - 63.5) ** 2 + (y - 63.5) ** 2 <= 121:
                voxels[x, y, GROUND - 1] = WATER
    return voxels


def encode(voxels):
    def chunk(tag, content, children=b""):
        return tag + struct.pack("<II", len(content), len(children)) + content + children

    colors = bytearray()
    for entry in range(256):
        colors.extend((*PALETTE.get(entry + 1, (0, 0, 0)), 255))
    records = b"".join(bytes((*cell, index)) for cell, index in sorted(voxels.items()))
    body = (chunk(b"SIZE", struct.pack("<III", WIDTH, DEPTH, HEIGHT))
            + chunk(b"XYZI", struct.pack("<I", len(voxels)) + records) + chunk(b"RGBA", bytes(colors)))
    return b"VOX " + struct.pack("<I", VERSION) + chunk(b"MAIN", b"", body)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="the .vox file to write")
    args = parser.parse_args()
    voxels = make_courtyard()
    data = encode(voxels)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(data)
    print(f"{args.output}: {len(voxels)} voxels, {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()}")


if __name__ == "__main__":
    main()
