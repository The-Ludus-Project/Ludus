"""Cook the mobile route's orthographic camera, mesh and RGBA8 texture into a Ludus pack."""
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts" / "python"))
from pack_builder import build_bytes


def cook(source: Path) -> bytes:
    scene = json.loads(source.read_text(encoding="utf-8"))
    height = scene["camera_height"]
    vertices = scene["actor_vertices"]
    texels = scene["actor_texels_rgba8"]
    if not 1 <= height <= 100 or len(vertices) != 6 or len(texels) != 4:
        raise ValueError("expected a bounded orthographic camera, six vertices and a 2×2 RGBA8 texture")
    payload = bytearray(struct.pack("<If", 1, height))
    for x, y, u, v in vertices:
        if not (-1 <= x <= 1 and -1 <= y <= 1 and 0 <= u <= 1 and 0 <= v <= 1):
            raise ValueError("vertex positions and texture coordinates exceed the scene format bounds")
        payload.extend(struct.pack("<4f", x, y, u, v))
    for texel in texels:
        if not texel.startswith("#") or len(texel) != 9:
            raise ValueError("expected #RRGGBBAA texel")
        payload.extend(bytes.fromhex(texel[1:]))
    return build_bytes([("route.scene", bytes(payload))], block_size=256)


if __name__ == "__main__":
    output = Path(sys.argv[2])
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(cook(Path(sys.argv[1])))
