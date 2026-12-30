"""Check exported H2 landmarks in family metres against the authored hesitation keys."""
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile


def measure(frames, identity):
    # Hand-derived local targets from face.json, the two recipes and the prescribed beats.
    # At frame 4 the jaw is halfway to 0.35. Frame 29 holds contact with jaw still open.
    eye_x = {"a": 0.0362, "b": 0.0306}[identity]
    radius = math.hypot(0.0115, 0.0035)
    lowered = (eye_x + radius * math.sin(math.radians(11)) * math.cos(math.radians(20)),
               1.65 - radius * math.sin(math.radians(20)),
               0.089 + radius * math.cos(math.radians(11)) * math.cos(math.radians(20)))
    lip_z = {"a": 0.1225, "b": 0.1198}[identity]
    contact = (0, 1.581 - 0.012434 * 0.11, lip_z - 0.004739 * 0.11)
    corner_z = {"a": 0.1125, "b": 0.1116}[identity]
    targets = [
        (4, 1, "lower-teeth", (0, 1.577 - 0.011263 * 0.175, 0.11 - 0.005097 * 0.175)),
        (8, 2, "left-iris", lowered),
        (8, 2, "upper-lip", (0, 1.581, lip_z + 0.0018)),
        (8, 2, "right-brow", (-eye_x, 1.6702, 0.089)),
        (16, 6, "upper-teeth", (0, 1.584, 0.112)),
        (29, 8 - 9/7, "upper-lip", contact),
        (29, 8 - 9/7, "lower-lip", contact),
        (46, -3, "left-mouth-corner", (0.02565, 1.584125, corner_z)),
        (46, -3, "right-mouth-corner", (-0.02476, 1.5819, corner_z)),
    ]
    errors = []
    for index, yaw, name, (x, y, z) in targets:
        # Cylindrical coordinates about the neck, independently of the sampler's matrix.
        distance = math.hypot(x, z - 0.002)
        angle = math.atan2(x, z - 0.002) + math.radians(yaw)
        expected = distance * math.sin(angle), y, 0.002 + distance * math.cos(angle)
        error = math.dist(frames[index]["features"][name], expected)
        if not error <= 1e-9:
            raise ValueError(f"{identity} frame {index} {name} error {error} m")
        errors.append(error)
    print(f"{identity} max error {max(errors):.4g} m, "
          f"teeth clearance {min(f['minimumTeethClearance'] for f in frames)*1000:.4f} mm, "
          f"transition stretch {max(f['maximumTransitionStretch'] for f in frames):.6f}")


def main(executable, family):
    with tempfile.TemporaryDirectory(dir=".") as directory:
        for identity in ("a", "b"):
            output = Path(directory) / f"{identity}.json"
            command = [executable, family, "--dialogue", f"faces/{identity}.json",
                       "poses/hesitation.json", output.name]
            subprocess.run(command, cwd=directory, check=True, stdout=subprocess.PIPE)
            accepted = output.read_bytes()
            clip = json.loads(accepted)
            frames = clip["frames"]
            if clip["rate"] != 30 or len(frames) != 61 or frames[0] != frames[-1]:
                raise ValueError("Expected two seconds and an exact return to neutral")
            measure(frames, identity)
            # A second successful evaluation must not overwrite the creator's previous file.
            conflict = subprocess.run(command, cwd=directory, capture_output=True)
            if conflict.returncode != 1 or output.read_bytes() != accepted:
                raise ValueError("Preview did not protect the existing output")


if __name__ == "__main__":
    main(*sys.argv[1:])
