"""MediaPipe observations in neutral-relative H2 channel conventions. No runtime downloads."""

import math
import time

from recording import decode, digest_file

MODEL_LIMIT = 32 * 1024**2


# Thanks to Google AI Edge, "Face landmark detection guide for Python", Output,
# https://ai.google.dev/edge/mediapipe/solutions/vision/face_landmarker/python
# Use the transformation matrix and expression scores, with our own H2 calibration.
def controls(result):
    if len(result.face_landmarks) != 1:
        return None
    scores = {category.category_name: category.score for category in result.face_blendshapes[0]}
    matrix = result.facial_transformation_matrixes[0]
    values = {
        "yaw-degrees": math.degrees(math.atan2(matrix[0, 2], matrix[2, 2])),
        "aim-x": (
            scores["eyeLookOutLeft"]
            + scores["eyeLookInRight"]
            - scores["eyeLookInLeft"]
            - scores["eyeLookOutRight"]
        )
        / 2,
        "aim-y": (
            scores["eyeLookUpLeft"]
            + scores["eyeLookUpRight"]
            - scores["eyeLookDownLeft"]
            - scores["eyeLookDownRight"]
        )
        / 2,
        "lip-seal": scores["mouthClose"],
        "round": max(scores["mouthPucker"], scores["mouthFunnel"]),
        "jaw-open": scores["jawOpen"],
    }
    for side in ("Left", "Right"):
        prefix = side.lower()
        values[prefix + "-lid"] = scores["eyeBlink" + side]
        values[prefix + "-corner"] = scores["mouthSmile" + side] - scores["mouthFrown" + side]
        values[prefix + "-brow"] = (scores["browOuterUp" + side] + scores["browInnerUp"]) / 2 - scores[
            "browDown" + side
        ]
    return values


def track(video, model, settings, check):
    if settings["allowLocalProcessing"] is not True:
        raise ValueError("Confirm performer permission for local processing before tracking")
    for field in ("sourceTerms", "modelTerms", "subject"):
        if not isinstance(settings[field], str) or not settings[field].strip():
            raise ValueError(f"Specify {field} in the private take settings")
    model_digest = digest_file(model, MODEL_LIMIT)
    if model_digest != settings["modelSha256"]:
        raise ValueError("Select the approved Face Landmarker model or verify its SHA-256 and terms")
    import mediapipe as mp

    start = time.perf_counter()
    vision = mp.tasks.vision
    options = vision.FaceLandmarkerOptions(
        base_options=mp.tasks.BaseOptions(model_asset_buffer=model.read_bytes()),
        num_faces=2,
        output_face_blendshapes=True,
        output_facial_transformation_matrixes=True,
    )
    frames = []
    info = dict(provider="MediaPipe Face Landmarker", version=mp.__version__, settings=settings)
    check()
    with vision.FaceLandmarker.create_from_options(options) as tracker:
        for pts, _, image in decode(video, info):
            check()
            result = tracker.detect(mp.Image(image_format=mp.ImageFormat.SRGB, data=image))
            frames.append(dict(pts=pts, values=controls(result)))
    info.update(frames=frames, trackingSeconds=time.perf_counter() - start)
    return info
