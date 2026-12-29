"""Draw the neutral-adult head and H2 feature guides from two inspector exports (Pillow 10.1+)."""
import argparse
import json
import math
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

FAMILY = Path(__file__).resolve().parents[1] / "tests/scenes/characters/neutral-human"
SHOTS = [(0, "Neutral"), (8, "Look down"), (16, "Blink"), (29, "Press"), (46, "Smile")]
WIDTH, HEIGHT = 264, 292
SCALE = 3
BACKGROUND = "#142430"


def arc(start, middle, end):
    """Quadratic through three projected landmarks, including the actual midpoint."""
    control = [2 * m - (a + b) / 2 for a, m, b in zip(start, middle, end)]
    return [tuple(a * (1-t)**2 + 2 * c * t * (1-t) + b * t*t
                  for a, c, b in zip(start, control, end))
            for t in (i / 32 for i in range(33))]


def eye(image, features, side):
    inner, outer, top, bottom, iris, brow = (
        features[f"{side}-{key}"] for key in
        ("inner-canthus", "outer-canthus", "upper-lid", "lower-lid", "iris", "brow"))
    upper = arc(inner, top, outer)
    lower = arc(inner, bottom, outer)
    draw = ImageDraw.Draw(image)
    if bottom[1] - top[1] > 0.5 * SCALE:
        mask = Image.new("L", image.size)
        ImageDraw.Draw(mask).polygon(upper + lower[::-1], 255)
        globe = Image.new("RGB", image.size, "#fff2de")
        paint = ImageDraw.Draw(globe)
        x, y = iris
        for radius, color in [(6, "#243333"), (5, "#41746d"), (3, "#172230"), (1.3, "#fff7eb")]:
            if radius < 2:
                x -= 1.6 * SCALE
                y -= 2 * SCALE
            r = radius * SCALE
            paint.ellipse((x-r, y-r, x+r, y+r), color)
        image.paste(globe, mask=mask)
        draw.line(lower, "#895447", SCALE)
    draw.line(upper, "#45292b", 2 * SCALE)
    x, y = brow
    draw.line(arc((x-16*SCALE, y+4*SCALE), brow, (x+16*SCALE, y+4*SCALE)), "#543331", 4*SCALE)


def portrait(frame, triangles):
    # The low-poly H2 skin has no cutouts. Project its guide curves on top, just like the landmarks.
    image = Image.new("RGB", (WIDTH*SCALE, HEIGHT*SCALE), "#27404d")
    draw = ImageDraw.Draw(image)

    def project(point):
        return ((WIDTH/2 + point[0]*1160)*SCALE, (16 + (1.76-point[1])*1160)*SCALE)

    points = frame["points"]
    facets = []
    for triangle in triangles:
        a, b, c = (points[index] for index in triangle)
        if max(a[1], b[1], c[1]) < 1.51:
            continue
        u, v, w = (x-y for x, y in zip(b, a))
        i, j, k = (x-y for x, y in zip(c, a))
        normal = (v*k-w*j, w*i-u*k, u*j-v*i)
        if normal[2] <= 0:
            continue
        light = sum(x*y for x, y in zip(normal, (-0.45, 0.45, 0.77))) / math.hypot(*normal)
        color = tuple(round(base + light*delta) for base, delta in [(175, 74), (115, 75), (95, 62)])
        facets.append((a[2]+b[2]+c[2], [project(a), project(b), project(c)], color))
    for _, vertices, color in sorted(facets):
        draw.polygon(vertices, color)
    features = {key: project(value) for key, value in frame["features"].items()}
    for side in ("left", "right"):
        eye(image, features, side)
    x, y = project(points[130])
    draw.line(arc((x-8*SCALE, y), (x, y+3*SCALE), (x+8*SCALE, y)), "#945543", 2*SCALE)
    left, right, top, bottom = (features[key] for key in
                                ("left-mouth-corner", "right-mouth-corner", "upper-lip", "lower-lip"))
    upper = arc(left, top, right)
    lower = arc(left, bottom, right)
    draw.line(lower, "#c36c62", 5*SCALE)
    draw.line(upper, "#8a423e", 4*SCALE)
    draw.polygon(upper + lower[::-1], "#491e2a")
    draw.line(upper, "#602b30", SCALE)
    return image.resize((WIDTH, HEIGHT), Image.Resampling.LANCZOS)


def render_pair(clips, triangles, shots):
    panel = Image.new("RGB", (56 + (WIDTH + 6)*len(shots), 2*HEIGHT + 62), BACKGROUND)
    draw = ImageDraw.Draw(panel)
    title = ImageFont.load_default(size=21)
    label = ImageFont.load_default(size=16)
    for row, name in enumerate("AB"):
        draw.text((16, 50 + row*(HEIGHT+6) + HEIGHT/2), name, "#83e0ce", font=title, anchor="lm")
    for index, (frame, caption) in enumerate(shots):
        x = 50 + index*(WIDTH+6)
        draw.text((x+4, 13), caption, "#fff5e6", font=title)
        draw.text((x+WIDTH-4, 17), f"F{frame:02}", "#83e0ce", font=label, anchor="rt")
        for row, clip in enumerate(clips):
            panel.paste(portrait(clip["frames"][frame], triangles), (x, 50 + row*(HEIGHT+6)))
    return panel


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("a", type=Path)
    parser.add_argument("b", type=Path)
    parser.add_argument("output", type=Path, help="PNG contact sheet or animated GIF")
    args = parser.parse_args()
    clips = [json.loads(path.read_text(encoding="utf-8")) for path in (args.a, args.b)]
    triangles = json.loads((FAMILY / "mesh.json").read_text(encoding="utf-8"))["triangles"]
    if any(clip["rate"] != 30 or len(clip["frames"]) != 61 for clip in clips):
        parser.error("Use the 61-frame hesitation.json exports at 30 fps.")
    if args.output.suffix.lower() == ".gif":
        frames = [render_pair(clips, triangles, [(frame, "Hesitation")]) for frame in range(61)]
        frames[0].save(args.output, save_all=True, append_images=frames[1:], loop=0,
                       duration=[30, 40, 30]*20 + [500])
    else:
        render_pair(clips, triangles, SHOTS).save(args.output)


if __name__ == "__main__":
    main()
