"""Local, single-person marker provider. Colour identities are fixed across the take."""

import hashlib
import math

from body import Camera, LANDMARKS, SIDES, rig, vector

# All colours have a saturated channel, distinct from the neutral wardrobe and set.
PALETTE = dict(
    zip(
        LANDMARKS,
        (
            (255, 0, 0),
            (255, 96, 0),
            (255, 190, 0),
            (255, 255, 0),
            (160, 255, 0),
            (0, 255, 0),
            (0, 255, 180),
            (0, 255, 255),
            (0, 135, 255),
            (0, 0, 255),
            (150, 0, 255),
            (255, 0, 255),
        ),
    )
)
MAX_PIXELS = 1920 * 1080


def locate(image):
    import numpy as np

    pixels = image.astype(np.int16)
    y, x = np.nonzero((pixels.max(axis=2) > 211) & (pixels.min(axis=2) < 44))
    if len(x) > 50000:
        raise ValueError("Too many marker-coloured pixels. Use a neutral backdrop and smaller markers")
    candidates = pixels[y, x]
    points = {}
    for name, rgb in PALETTE.items():
        match = np.max(np.abs(candidates - rgb), axis=1) <= 40
        if match.sum() < 8:
            continue
        xs, ys = x[match], y[match]
        if np.ptp(xs) > 48 or np.ptp(ys) > 48:
            raise ValueError(f"Ambiguous {name} marker. Remove competing colours or annotate manually")
        clipped = (
            xs.min() == 0 or ys.min() == 0 or xs.max() == image.shape[1] - 1 or ys.max() == image.shape[0] - 1
        )
        points[name] = [float(xs.mean()), float(ys.mean()), 0.0, 0.0 if clipped else 1.0]
    return points


def depth_hints(points, camera, directions):
    """Resolve the two possible depths with authored bend directions, never truth coordinates."""

    def depth(a, b):
        length = math.dist(rig.REST[a][1], rig.REST[b][1])
        projected = math.dist(points[a][:2], points[b][:2]) / camera.scale
        return math.sqrt(max(0, length**2 - projected**2))

    for joint in ("hip", "shoulder"):
        a, b = "left-" + joint, "right-" + joint
        if a in points and b in points:
            half = depth(a, b) * directions[joint] / 2
            points[a][2], points[b][2] = -half, half
        else:
            points.pop(a, None)
            points.pop(b, None)
    for side in SIDES:
        for parent, child in (("hip", "knee"), ("shoulder", "elbow"), ("elbow", "wrist")):
            a, b = side + "-" + parent, side + "-" + child
            if a in points and b in points:
                points[b][2] = points[a][2] + directions[b] * depth(a, b)
            else:
                points.pop(b, None)


def track(path, settings):
    import av

    if not path.is_file() or path.stat().st_size > 256 * 1024**2:
        raise ValueError("Choose one local recording up to 256 MiB")
    digest = hashlib.sha256()
    for name, keys in settings["directions"].items():
        if not 1 <= len(keys) <= 256 or keys[0][0] != 0:
            raise ValueError(f"Start {name} depth directions at zero with at most 256 keys")
        previous = -1
        for key in keys:
            start, sign = vector(key, 2, "depth branch")
            if not previous < start <= 30 or sign not in (-1, 1):
                raise ValueError("Order signed depth keys by time and use +1 or -1")
            previous = start
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024**2), b""):
            digest.update(block)
        source.seek(0)
        with av.open(source, options={"protocol_whitelist": "file", "threads": "1"}) as media:
            if media.format.name not in ("mov,mp4,m4a,3gp,3g2,mj2", "matroska,webm"):
                raise ValueError("Use a local MP4, MOV or Matroska file")
            if len(media.streams.video) != 1 or len(media.streams) > 4:
                raise ValueError("Select a single video stream and remove extra tracks")
            stream = media.streams.video[0]
            width, height = stream.width, stream.height
            if not 0 < width * height <= MAX_PIXELS or max(width, height) > 4096:
                raise ValueError("Reduce the recording to at most 1920 × 1080 pixels")
            stream.thread_count = 1
            clock = stream.time_base
            camera = Camera(settings["calibration"])
            frames = []
            for frame in media.decode(stream):
                if (
                    frame.pts is None
                    or frame.time_base != clock
                    or len(frames) >= 1800
                    or (
                        frames
                        and (frame.pts <= frames[-1]["pts"] or (frame.pts - frames[0]["pts"]) * clock > 30)
                    )
                ):
                    raise ValueError("Trim to 30 seconds and 1800 frames with strictly increasing PTS")
                if (frame.width, frame.height) != (width, height) or frame.rotation:
                    raise ValueError("Export upright frames of one size with rotation applied once")
                t = float((frame.pts - frames[0]["pts"]) * clock) if frames else 0
                points = locate(frame.to_ndarray(format="rgb24"))
                directions = {}
                for name, keys in settings["directions"].items():
                    for start, sign in keys:
                        if start <= t:
                            directions[name] = sign
                depth_hints(points, camera, directions)
                # A vanished ankle near the image edge is ambiguous. Flag both cases for review.
                for side in SIDES:
                    name = side + "-ankle"
                    if name not in points or points[name][3] == 0:
                        points[name] = None
                frames.append(dict(pts=frame.pts, joints=points))
            if len(frames) < 2:
                raise ValueError("Select a recording with at least two visible frames")
            return dict(
                settings,
                provider="h5-colours-v1",
                decoder=av.__version__,
                sourceSha256=digest.hexdigest(),
                stream=stream.index,
                timeBase=[clock.numerator, clock.denominator],
                size=[width, height],
                frames=frames,
            )
