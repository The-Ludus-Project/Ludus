"""Replay the accepted H5 motion on the original skinned mannequin, offline."""

import argparse
import json
import math
from pathlib import Path

from body import Camera, SIDES, add, mul, rig, sub
from markers import PALETTE
from replay import seek, sole

SIZE = (768, 864)
FLOOR = dict(originPixel=[340, 784], rightPixel=[740, 784], distanceMetres=1)
WEIGHTS = rig.make_weights()


def render(pose, markers=False, bias=0, missing=()):
    from PIL import Image, ImageDraw

    camera = Camera(FLOOR)
    image = Image.new("RGB", SIZE, "#172436")
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 748, SIZE[0], SIZE[1]), fill="#293b4c")
    for x in range(20, SIZE[0], 40):
        draw.line((x, 748, x, SIZE[1]), fill="#3b4e62")
    for y in range(754, SIZE[1], 15):
        draw.line((0, y, SIZE[0], y), fill="#3b4e62")
    draw.line((0, 784, SIZE[0], 784), fill="#beceda", width=2)
    for x in (340, 740, 289, 391, 463):
        draw.line((x, 774, x, 794), fill="#f3c789", width=4)
    draw.text((540, 822), "1 metre", anchor="mm", font_size=20, fill="#d3e1eb")
    draw.line((340, 805, 740, 805), fill="#d3e1eb", width=2)
    for side in SIDES:
        x, y = camera.project(sole(pose, side))
        draw.ellipse((x - 46, 781, x + 46, 790), fill="#142030")
    vertices = []
    for position, weights in zip(rig.POSITIONS, WEIGHTS):
        vertex = (0, 0, 0)
        for joint, weight in weights.items():
            vertex = add(vertex, mul(rig.place(pose, joint, position), weight))
        vertices.append(vertex)
    for tri in sorted(rig.MESH["triangles"], key=lambda f: sum(vertices[i][2] for i in f)):
        a, b, c = (vertices[i] for i in tri)
        normal = rig.cross(sub(b, a), sub(c, a))
        light = 0.55 + 0.45 * abs(rig.dot(normal, (-0.45, 0.6, 0.66))) / max(math.hypot(*normal), 1e-9)
        color = (158, 202, 222) if a[1] < 1.47 else (224, 211, 181)
        draw.polygon([camera.project(p) for p in (a, b, c)], fill=tuple(round(v * light) for v in color))
    if markers:
        for joint, color in PALETTE.items():
            if joint in missing:
                continue
            x, y = map(round, camera.project(pose[joint][1]))
            if joint.endswith("hip"):
                x += bias
            draw.ellipse((x - 5, y - 5, x + 5, y + 5), fill=color)
    return image


def movie(motion, path):
    import av
    import numpy as np

    with av.open(str(path), "w") as video:
        stream = video.add_stream("libx264", rate=motion["sampleRateHertz"])
        stream.width, stream.height = SIZE
        stream.pix_fmt = "yuv420p"
        for i in range(len(motion["rootOffsets"])):
            image = render(seek(motion, i / motion["sampleRateHertz"]))
            frame = av.VideoFrame.from_ndarray(np.asarray(image), format="rgb24")
            frame.pts = i
            video.mux(stream.encode(frame))
        video.mux(stream.encode())


def comparison(motion, source, path):
    import av
    from PIL import Image, ImageDraw

    board = Image.new("RGB", (1440, 896), "#0c1421")
    draw = ImageDraw.Draw(board)
    draw.text((38, 24), "Fixed camera   /   H5 body take", font_size=32, fill="white")
    draw.text((1400, 35), "SYNTHETIC   /   20 Hz", font_size=19, fill="#c4d4e6", anchor="ra")
    times = {0: "Reference", 0.75: "Step", 1.75: "Turn", 2.75: "Reach"}
    with av.open(str(source)) as media:
        for frame in media.decode(video=0):
            t = float(frame.time)
            if t not in times:
                continue
            x = 38 + list(times).index(t) * 344
            draw.text((x, 86), f"{times[t]}   {t:.2f} s", font_size=20, fill="#91dece")
            for y, image in ((122, frame.to_image()), (514, render(seek(motion, t)))):
                board.paste(image.resize((332, 374)), (x, y))
    for y, label in ((135, "Input markers"), (527, "Baked clip")):
        draw.text((50, y), label, fill="#ffcd87", font_size=16)
    board.save(path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("motion", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--fixture-video", type=Path, help="compare with the synthetic fixture at four times")
    args = parser.parse_args()
    if args.output.resolve() in {p.resolve() for p in (args.motion, args.fixture_video) if p}:
        parser.error("Choose a separate preview path")
    clip = json.loads(args.motion.read_bytes())
    if args.fixture_video:
        comparison(clip, args.fixture_video, args.output)
    else:
        movie(clip, args.output)
