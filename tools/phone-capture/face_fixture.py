"""Two original fifteen-second H2 controls for private, reproducible Take 1 checks."""

import argparse
from fractions import Fraction
import json
from pathlib import Path

from face_motion import CHANNELS, RATE, RIG, correct, poses
from face_preview import HEIGHT, WIDTH, portrait
from recording import digest_file


def authored(relief):
    edits = []

    def key(name, *keys):
        edits.append(dict(channel=name, keys=keys))

    key("yaw-degrees", (55, 0), (85, -7), (162, -7), (215, 3), (370, 3), (412, 0))
    key("aim-x", (42, 0), (53, -0.95), (149, -0.95), (165, 0.35), (330, 0.35), (380, 0))
    key("aim-y", (52, 0), (70, -0.85), (150, -0.85), (180, 0))
    key("jaw-open", (180, 0), (201, 0.75), (219, 0.15), (233, 0.35), (254, 0.9), (272, 0))
    key("lip-seal", (203, 0), (215, 1), (224, 1), (236, 0))
    key("round", (177, 0), (191, 0.75), (212, 0))
    for side in ("left", "right"):
        key(side + "-lid", (93, 0), (98, 1), (101, 1), (106, 0))
        key(side + "-brow", (50, 0), (65, 0.8), (121, -0.6), (190, 0.5 if relief else -0.4), (410, 0))
        strength = 1 if relief or side == "left" else 0.15
        start = 162 if relief else 288
        key(side + "-corner", (start, 0), (start + 32, strength), (355, strength), (410, 0))
    return edits


def generate(destination, inspector, model):
    import av
    from PIL import ImageDraw

    destination.mkdir()
    mesh = json.loads((RIG / "mesh.json").read_bytes())["triangles"]
    for label in ("hesitation", "relief"):
        control = authored(label == "relief")
        curves = correct({name: [0] * (15 * RATE) for name in CHANNELS}, control)
        settings = dict(
            allowLocalProcessing=True,
            neutral=0,
            subject="synthetic H2 A",
            gains={"jaw-open": 3, "left-lid": 1.6, "right-lid": 1.6},
            sourceTerms="MIT Ludus mannequin",
            modelTerms="Local evaluation, no redistribution",
            modelSha256=digest_file(model),
        )
        marks = dict(
            authored=control,
            hold=[115, 140],
            beats=[
                dict(channel="aim-x", threshold=-0.15, direction="down", seconds=44 / RATE, window=[30, 90]),
                dict(
                    channel="jaw-open", threshold=0.08, direction="up", seconds=183 / RATE, window=[166, 215]
                ),
                dict(
                    channel="left-corner",
                    threshold=0.4,
                    direction="up",
                    seconds=(175 if label == "relief" else 301) / RATE,
                    window=[161, 350],
                ),
            ],
            artistMinutes=0,
            edits=[
                dict(channel="aim-x", keys=[[148, -0.44], [164, 0.13]]),
                dict(channel="jaw-open", keys=[[180, 0], [201, 0.68], [218, 0], [254, 0.8], [272, 0]]),
                dict(
                    channel="left-corner",
                    keys=[
                        [162 if label == "relief" else 288, 0],
                        [194 if label == "relief" else 320, 1],
                        [355, 1],
                        [410, 0],
                    ],
                ),
            ],
        )
        for suffix, data in (("settings", settings), ("marks", marks)):
            (destination / f"{label}-{suffix}.json").write_text(json.dumps(data, indent=2), encoding="utf-8")
        with av.open(str(destination / f"{label}.mkv"), "w") as movie:
            stream = movie.add_stream("ffv1", rate=RATE)
            stream.width, stream.height = WIDTH, HEIGHT
            stream.pix_fmt = "bgr0"
            stream.codec_context.time_base = Fraction(1, 1000)
            for i, pose in enumerate(poses(curves, inspector, destination, lambda: None)):
                image = portrait(pose, mesh)
                if 148 <= i <= 157:
                    ImageDraw.Draw(image).rectangle((0, 52, WIDTH, 245), "#415367")
                frame = av.VideoFrame.from_image(image)
                frame.pts = round(i * 1000 / RATE) + (4 if i % 2 else 0)
                frame.time_base = stream.codec_context.time_base
                for packet in stream.encode(frame):
                    movie.mux(packet)
            for packet in stream.encode():
                movie.mux(packet)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("destination", "inspector", "model"):
        parser.add_argument(name, type=Path)
    generate(**vars(parser.parse_args()))
