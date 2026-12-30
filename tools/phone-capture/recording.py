"""Bounded, presentation-ordered local decode shared by the fixed phone trials."""

from fractions import Fraction
import hashlib

MAX_PIXELS = 1920 * 1080
MAX_FRAMES = 1800
MAX_SECONDS = 30
MAX_BYTES = 256 * 1024**2


def digest_file(path, limit=MAX_BYTES):
    if not path.is_file() or path.stat().st_size > limit:
        raise ValueError(f"Choose a local file up to {limit // 1024**2} MiB")
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024**2), b""):
            digest.update(block)
    return digest.hexdigest()


def elapsed(pts, first, previous, clock):
    if (
        type(pts) is not int
        or clock <= 0
        or (previous is not None and (pts <= previous or (pts - first) * clock > MAX_SECONDS))
    ):
        raise ValueError("Trim to 30 seconds with strictly increasing presentation timestamps")
    return (pts - first) * clock if previous is not None else Fraction(0)


def decode(path, info, *, upright_only=False, pixel_limit=MAX_PIXELS):
    import av
    import numpy as np

    info["sourceSha256"] = digest_file(path)
    with (
        path.open("rb") as source,
        av.open(
            source, options={"protocol_whitelist": "file", "threads": "1", "max_pixels": str(MAX_PIXELS)}
        ) as media,
    ):
        if media.format.name not in ("mov,mp4,m4a,3gp,3g2,mj2", "matroska,webm"):
            raise ValueError("Use a local MP4, MOV or Matroska file")
        if len(media.streams.video) != 1 or len(media.streams) > 4:
            raise ValueError("Select a single video stream and remove extra tracks")
        stream = media.streams.video[0]
        width, height = stream.width, stream.height
        if not 0 < width * height <= min(pixel_limit, MAX_PIXELS) or max(width, height) > 4096:
            raise ValueError("Reduce frame size to fit the decoded memory budget and 1920 × 1080 pixels")
        stream.thread_count = 1
        clock = stream.time_base
        if not clock or clock <= 0:
            raise ValueError("Export with a positive video time base")
        info.update(
            decoder=av.__version__, stream=stream.index, timeBase=[clock.numerator, clock.denominator]
        )
        first = previous = None
        count = 0
        for frame in media.decode(stream):
            if frame.time_base != clock or count >= MAX_FRAMES:
                raise ValueError("Use a fixed time base and at most 1800 frames")
            seconds = elapsed(frame.pts, first, previous, clock)
            if count == 0:
                first = frame.pts
                info["rotation"] = frame.rotation
            if (
                (frame.width, frame.height) != (width, height)
                or frame.rotation != info["rotation"]
                or frame.rotation % 90
                or (upright_only and frame.rotation)
            ):
                raise ValueError("Export upright frames of one size with rotation applied once")
            image = frame.to_ndarray(format="rgb24")
            if frame.rotation:
                image = np.ascontiguousarray(np.rot90(image, frame.rotation // 90))
            info["size"] = [image.shape[1], image.shape[0]]
            count += 1
            previous = frame.pts
            yield frame.pts, seconds, image
        if count < 2:
            raise ValueError("Select a recording with at least two visible frames")
