"""Original H5 dummy take with independent authoring poses, labels and visible floor marks."""

import json
import math
from pathlib import Path

from body import Camera, LANDMARKS, SIDES, add, rig
from preview import FLOOR, SIZE, render
from replay import sole

RATE = 20
SUPPORTS = [["right", 0, 3], ["left", 0, 0.35], ["left", 1.1, 3]]
LIMITS = dict(jointRmsPixels=4, rootPeakMm=6, plantDriftMm=10, floorMarkMm=10, holdJitterMm=5)


def author(t):
    step = rig.smooth((t - 0.35) / 0.75)
    turn = rig.smooth((t - 1.1) / 0.7)
    reach = rig.smooth((t - 1.8) / 0.75)
    delta = {
        "pelvis": rig.turn(y=0.48 * turn),
        "chest": rig.turn(y=0.17 * turn),
        "left-shoulder": rig.turn(x=1.15 * reach, z=0.28 * reach),
        "left-elbow": rig.turn(x=0.2 * reach),
    }
    offset = (0.09 * step, -0.048, 0)
    goals = {side: rig.REST[side + "-ankle"][1] for side in SIDES}
    goals["left"] = add(goals["left"], (0.18 * step, 0.12 * math.sin(math.pi * step), 0))
    rig.level_feet(delta, offset, goals)
    return rig.pose(delta, offset)


def settings():
    directions = {
        key: [[0, 1]]
        for key in ("hip", "shoulder", "left-knee", "right-knee", "right-elbow", "right-wrist", "left-wrist")
    }
    directions["left-elbow"] = [[0, -1], [2, 1]]
    directions["right-elbow"] = [[0, -1], [1.25, 1]]
    return dict(
        schema=1,
        subject="neutral",
        calibration=dict(FLOOR, originPixel=[340, 789], rightPixel=[740, 789]),
        rate=RATE,
        supports=SUPPORTS,
        directions=directions,
        edits=dict(smooth=True, floorMetres=0.0125, path=[[0, 0, 0, 0], [3, -0.0125, 0, 0]]),
    )


def generate(destination):
    import av
    import numpy as np

    destination.mkdir(parents=True, exist_ok=True)
    truth = dict(calibration=FLOOR, poses=[], marks=[], hold=[2.6, 3], limits=LIMITS)
    with av.open(str(destination / "step.mkv"), "w") as movie:
        stream = movie.add_stream("ffv1", rate=RATE)
        stream.width, stream.height = SIZE
        stream.pix_fmt = "bgr0"
        for i in range(3 * RATE + 1):
            t = i / RATE
            pose = author(t)
            pixels = {name: Camera(FLOOR).project(pose[name][1]) for name in LANDMARKS}
            truth["poses"].append(dict(seconds=t, pelvis=pose["pelvis"][1], pixels=pixels))
            for side, start, end in SUPPORTS:
                if start <= t <= end:
                    truth["marks"].append(dict(seconds=t, side=side, metres=sole(pose, side)))
            bias = round(5 * i / (RATE * 3)) + i % 3 - 1
            missing = ("right-wrist",) if i in (13, 14) else ()
            image = render(pose, True, bias, missing)
            frame = av.VideoFrame.from_ndarray(np.asarray(image), format="rgb24")
            frame.pts = i
            movie.mux(stream.encode(frame))
        movie.mux(stream.encode())
    for name, doc in (("marks", truth), ("setup", settings())):
        (destination / f"{name}.json").write_text(json.dumps(doc, indent=2), encoding="utf-8")


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    generate(parser.parse_args().directory)
