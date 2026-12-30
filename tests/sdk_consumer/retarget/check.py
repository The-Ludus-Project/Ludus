"""Check the actual native playback trace. The optional preview needs Pillow."""
import argparse
import math
from pathlib import Path
import subprocess

TICKS = 32
LIMIT = 0.001  # metres
NAMES = ("source", "basis", "A", "B", "C")


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def evaluate(values):
    """Independent sagittal FK in metres, using signed planar angles instead of engine matrices."""
    require(len(values) == 53 and all(map(math.isfinite, values)), "Expected seven finite joint transforms")
    time, x, y, z = values[:4]
    poses = []
    for index, parent in enumerate((-1, 0, 1, 2, 0, 4, 5)):
        px, py, pz, angle = poses[parent] if parent >= 0 else (x, y, z, 0)
        dx, dy, dz, qx, qy, qz, qw = values[4 + 7 * index:11 + 7 * index]
        require(abs(qy) + abs(qz) < 1e-6 and abs(math.hypot(qx, qw) - 1) < 1e-6, "Unexpected tilt")
        c, s = math.cos(angle), math.sin(angle)
        poses.append((px + dx, py + dy * c - dz * s, pz + dy * s + dz * c,
                      angle + 2 * math.atan2(qx, qw)))
    return time, (x, y, z), poses


def sole(joint):
    x, y, z, angle = joint
    return x, y - 0.08 * math.cos(angle), z - 0.08 * math.sin(angle)


def inspect(executable):
    result = subprocess.run([executable], check=True, capture_output=True, text=True)
    clips = {name: [] for name in NAMES}
    for line in result.stdout.splitlines():
        name, *fields = line.split()
        time, root, pose = evaluate(list(map(float, fields)))
        require(time == len(clips[name]) / TICKS, f"{name} missing sample at {time}")
        travel = 0.32 if name == "source" else 0.288
        require(math.dist(root, (0, 0, travel * time)) < 1e-6, f"{name} trajectory at {time}")
        height = 0.96 if name == "source" else 0.8
        require(math.dist(pose[0][:3], (0, height, travel * time)) < 1e-6, f"{name} double root at {time}")
        clips[name].append(pose)
    require(all(len(poses) == TICKS + 1 for poses in clips.values()), "Missing endpoint")
    for tick, (source, basis, target) in enumerate(zip(clips["source"], clips["basis"], clips["B"])):
        for joint, mapped in enumerate((0, 4, 5, 6, 1, 2, 3)):
            angle = source[mapped][3] + (0.2 if joint in (2, 5) else 0)
            require(abs(basis[joint][3] - angle) < 2e-6, f"Reference basis at {tick}, joint {joint}")
            if joint >= 4:
                require(math.dist(basis[joint], target[joint]) < 1e-6, "Swing leg changed")
        if tick % 2 == 0:
            # Check both exact boundary poses as well as the interior keys. Intersect two
            # circles to select the forward knee, independently of the engine's pole solver.
            dy, dz = -0.72, 0.144 - target[0][2]
            distance = math.hypot(dy, dz)
            along = (0.48**2 - 0.32**2 + distance**2) / (2 * distance)
            across = math.sqrt(0.48**2 - along**2)
            knee = (0.1, 0.8 + (dy * along + dz * across) / distance,
                    target[0][2] + (dz * along - dy * across) / distance)
            require(math.dist(target[2][:3], knee) < 2e-6, f"Knee at {tick}")
            require(math.dist(sole(target[3]), (0.1, 0, 0.144)) < 2e-6, f"Support at {tick}")
            require(math.dist(sole(source[6]), (0.1, 0, 0.16)) < 2e-6, f"Source support at {tick}")
    return clips


def duration(errors):
    # Count the time above threshold, interpolating each crossing between measured samples.
    total = 0
    for a, b in zip(errors, errors[1:]):
        if min(a, b) > LIMIT:
            total += 1
        elif max(a, b) > LIMIT:
            total += (max(a, b) - LIMIT) / abs(a - b)
    return total / TICKS


def check(clips):
    for name, poses in clips.items():
        points = [sole(pose[6 if name == "source" else 3]) for pose in poses]
        height = [abs(p[1]) for p in points]
        slip = [math.dist(p[::2], points[0][::2]) for p in points]
        print(f"{name} | height {max(height)*1000:.3f} mm ({duration(height):.3f} s)"
              f" | slip {max(slip)*1000:.3f} mm ({duration(slip):.3f} s)")
        if name == "basis":
            require(max(height) > LIMIT and max(slip) > LIMIT, "Basis must expose both defects")
        else:
            expected_height = 0.04 if name == "C" else 0
            expected_slip = 0.12 if name == "A" else 0
            require(abs(max(height) - expected_height) < LIMIT, f"{name} clearance")
            require(abs(max(slip) - expected_slip) < LIMIT, f"{name} slip")
            require(abs(duration(height) - (1 if name == "C" else 0)) < 1e-5, f"{name} float duration")
            require(abs(duration(slip) - (1 - LIMIT / 0.12 if name == "A" else 0)) < 0.0001, f"{name} slide duration")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--preview", type=Path, help="Write an unlabelled A/B/C animation and matched comparison")
    args = parser.parse_args()
    samples = inspect(args.executable.resolve())
    check(samples)
    if args.preview:
        from preview import render
        render(samples, args.preview)
