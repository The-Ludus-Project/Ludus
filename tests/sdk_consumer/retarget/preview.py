"""Side view of the SDK trace for review. No motion is reconstructed from the labels."""
from PIL import Image, ImageDraw

WIDTH, HEIGHT = 384, 396
FLOOR = 354
SCALE = 354


def panel(pose, label):
    image = Image.new("RGB", (2 * WIDTH, 2 * HEIGHT), "#142434")
    draw = ImageDraw.Draw(image)

    def point(joint):
        # Orthographic projection along X. Positive Z points right.
        return (round(2 * (WIDTH / 2 + (joint[2] - 0.144) * SCALE)), round(2 * (FLOOR - joint[1] * SCALE)))

    for i in range(-4, 5):
        x = round(WIDTH + i * SCALE / 5)
        draw.line((x, 100, x, 2 * FLOOR), fill="#213548", width=2)
        draw.line((x, 2 * FLOOR, x, 2 * FLOOR + 14), fill="#8798ab", width=2)
    draw.line((0, 2 * FLOOR, WIDTH * 2, 2 * FLOOR), fill="#b6c8d5", width=3)
    draw.polygon([(WIDTH, 2 * FLOOR + 2), (WIDTH - 12, 2 * FLOOR + 22),
                  (WIDTH + 12, 2 * FLOOR + 22)], fill="#ffba65")
    draw.text((34, 24), label, fill="#f2f7fc", font_size=42)
    for start, color in ((4, "#577691"), (1, "#79e1d2")):
        hip, knee, ankle = map(point, pose[start:start + 3])
        for a, b in ((hip, knee), (knee, ankle)):
            draw.line((a, b), fill=color, width=30)
        for x, y in (hip, knee, ankle):
            draw.ellipse((x - 19, y - 19, x + 19, y + 19), fill="#152433", outline=color, width=9)
        x, y = ankle
        bottom = y + round(2 * 0.08 * SCALE)
        draw.polygon([(x - 19, y), (x + 18, y), (x + 28, bottom - 25),
                      (x + 86, bottom - 13), (x + 88, bottom - 2), (x - 24, bottom - 2)], fill=color)
        if start == 1:
            draw.line((x, bottom - 21, x, bottom), fill="#122330", width=6)
    return image.resize((WIDTH, HEIGHT), Image.Resampling.LANCZOS)


def board(clips, names, ticks):
    result = Image.new("RGB", ((WIDTH + 8) * len(ticks) - 8, (HEIGHT + 8) * len(names) - 8), "#091522")
    for row, (key, title) in enumerate(names):
        for column, tick in enumerate(ticks):
            label = f"{title}     {tick / 32:.3f} s"
            result.paste(panel(clips[key][tick], label), ((WIDTH + 8) * column, (HEIGHT + 8) * row))
    return result


def render(clips, output):
    output.mkdir(exist_ok=True, parents=True)
    board(clips, [("basis", "Basis"), ("B", "Corrected")], [0, 15, 32]).save(output / "step.png")
    for key in "ABC":
        frames = [panel(pose, key) for pose in clips[key]]
        frames[0].save(output / f"{key}.gif", save_all=True, append_images=frames[1:],
                       duration=[30, 30, 30, 30, 30, 30, 30, 40] * 4 + [400], loop=0)
