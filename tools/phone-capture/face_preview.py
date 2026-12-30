"""Muted native Take 0 portraits, with optional private source and curve comparison."""

from fractions import Fraction
import json
from pathlib import Path
import sys

from face_motion import CHANNELS, RATE, RIG, poses
from recording import decode

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from preview_dialogue import BACKGROUND, HEIGHT, WIDTH, portrait

PANEL = 440


def source_frames(video, count):
    frames = decode(video, {})
    current = next(frames)
    following = next(frames, None)
    for i in range(count):
        while following and following[1] <= Fraction(i, RATE):
            current = following
            following = next(frames, None)
        yield current[2]


def traces(bake, curves):
    from PIL import Image, ImageDraw, ImageFont

    image = Image.new("RGB", (PANEL, HEIGHT), BACKGROUND)
    draw = ImageDraw.Draw(image)
    font = ImageFont.load_default(size=13)
    x0 = 135
    step = (PANEL - x0 - 12) / (len(curves["aim-x"]) - 1)
    for frame in bake["flaggedFrames"]:
        x = x0 + step * frame
        draw.line((x, 8, x, HEIGHT - 8), "#733b3e", max(1, round(step)))
    for row, name in enumerate(CHANNELS):
        y = 20 + row * 23
        label = {0: "Head", 1: "Gaze", 3: "Face"}.get(row, "")
        draw.text((8, y), label, "#9eadca", font, anchor="lm")
        draw.text((48, y), name, "#fff5e6", font, anchor="lm")
        draw.line((x0, y, PANEL - 12, y), "#395061")
        scale = 1 if row == 0 else 10
        for values, color in ((bake["variants"]["raw"][name], "#ffb672"), (curves[name], "#83e0ce")):
            draw.line([(x0 + i * step, y - value * scale) for i, value in enumerate(values)], color, 2)
    return image, x0, step


def render(bake, inspector, path, variant, video, check):
    import av
    from PIL import Image, ImageDraw, ImageFont, ImageOps

    mesh = json.loads((RIG / "mesh.json").read_bytes())["triangles"]
    curves = bake["variants"][variant]
    count = len(curves["aim-x"])
    if video:
        sources = source_frames(video, count)
        chart, x0, step = traces(bake, curves)
        font = ImageFont.load_default(size=15)
    with av.open(str(path), "w", format="mp4") as movie:
        stream = movie.add_stream("libx264", rate=RATE)
        stream.width, stream.height = (WIDTH * 2 + PANEL, HEIGHT + 40) if video else (WIDTH, HEIGHT)
        stream.pix_fmt = "yuv420p"
        for i, pose in enumerate(poses(curves, inspector, path.parent, check)):
            check()
            image = portrait(pose, mesh)
            if video:
                panel = Image.new("RGB", (stream.width, stream.height), BACKGROUND)
                source = Image.fromarray(next(sources))
                panel.paste(ImageOps.pad(source, (WIDTH, HEIGHT), color=BACKGROUND), (0, 40))
                panel.paste(image, (WIDTH, 40))
                panel.paste(chart, (WIDTH * 2, 40))
                draw = ImageDraw.Draw(panel)
                x = WIDTH * 2 + x0 + i * step
                draw.line((x, 46, x, stream.height - 6), "#ffffff")
                draw.text((10, 10), f"Source    {i / RATE:.3f} s    F{i}", "#fff5e6", font)
                draw.text((WIDTH + 10, 10), f"H2    {variant}", "#83e0ce", font)
                draw.text((WIDTH * 2 + 10, 10), "Raw", "#ffb672", font)
                draw.text((WIDTH * 2 + 58, 10), variant.title(), "#83e0ce", font)
                if i in bake["flaggedFrames"]:
                    draw.text((WIDTH * 2 + 162, 10), "Face missing · review keys", "#ff9582", font)
                image = panel
            for packet in stream.encode(av.VideoFrame.from_image(image)):
                movie.mux(packet)
        for packet in stream.encode():
            movie.mux(packet)
