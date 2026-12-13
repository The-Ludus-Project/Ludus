"""Cook the route, native behavior parameters, captions and collect chime into one pack."""
import io
import json
import math
import struct
import sys
import wave
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts" / "python"))
import localization
from pack_builder import build_bytes


def cook_chime() -> bytes:
    """Short mono sine with tapered endpoints for the collect action."""
    rate, frames = 16000, 2400
    samples = (round(6000 * math.sin(math.tau * 880 * i / rate) * math.sin(math.pi * i / frames))
               for i in range(frames))
    output = io.BytesIO()
    with wave.open(output, "wb") as clip:
        clip.setparams((1, 2, rate, frames, "NONE", ""))
        clip.writeframes(struct.pack(f"<{frames}h", *samples))
    return output.getvalue()


def cook(source: Path) -> bytes:
    scene = json.loads(source.read_text(encoding="utf-8"))
    height = scene["camera_height"]
    vertices = scene["actor_vertices"]
    texels = scene["actor_texels_rgba8"]
    if not 1 <= height <= 100 or len(vertices) != 6 or len(texels) != 4:
        raise ValueError("expected a bounded orthographic camera, six vertices and a 2×2 RGBA8 texture")
    behavior = scene["behavior"]
    step, threshold = behavior["step_distance"], behavior["collect_threshold"]
    if (behavior["profile"] != "route-v1" or
            not all(type(value) in (int, float) and 0 < value <= 1 and
                    struct.unpack("<f", struct.pack("<f", value))[0] > 0 for value in (step, threshold))):
        raise ValueError("expected route-v1 with step distance and collect threshold in (0, 1]")
    payload = bytearray(struct.pack("<IfIff", 2, height, 1, step, threshold))
    for x, y, u, v in vertices:
        if not (-1 <= x <= 1 and -1 <= y <= 1 and 0 <= u <= 1 and 0 <= v <= 1):
            raise ValueError("vertex positions and texture coordinates exceed the scene format bounds")
        payload.extend(struct.pack("<4f", x, y, u, v))
    for texel in texels:
        if not texel.startswith("#") or len(texel) != 9:
            raise ValueError("expected #RRGGBBAA texel")
        payload.extend(bytes.fromhex(texel[1:]))
    catalog = localization.cook({
        "version": 1, "domain": "mobile", "source_locale": "en-US", "profile": localization.PROFILE,
        "messages": [{"key": key, "source_revision": 1, "text": text, "context": "Route instruction"}
                     for key, text in scene["captions"].items()],
    })
    return build_bytes([("route.scene", bytes(payload)), ("route.catalog", catalog),
                        ("collect.wav", cook_chime())], block_size=8192)


if __name__ == "__main__":
    output = Path(sys.argv[2])
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(cook(Path(sys.argv[1])))
