"""Copy the rectangular aperture example into an empty directory or a fresh Editor project."""

import argparse
import json
from pathlib import Path
import shutil


def stage(root: Path, profile: str, blank: bool) -> None:
    here = Path(__file__).resolve().parent
    package = root / "graphs" / "room"
    shaders = package / "main_shaders"
    files = ("aperture.world.json", "ludus.world-data.json")
    tags = root / "authoring" / "world.tags.json"
    destinations = (package, tags, *(root / name for name in files))
    if any(path.exists() or path.is_symlink() for path in destinations):
        raise FileExistsError("Choose a fresh project without graphs/room, project tags, aperture.world.json or World Data.")
    if tags.parent.is_symlink() or package.parent.is_symlink():
        raise ValueError("Use project-local directories for authoring and graphs.")
    graph = json.loads((here / "contours.lurender.json").read_text())
    if blank:
        # Keep Measure's read-only ports. The author creates the two producers and wires on the canvas.
        configuration = graph["configurations"][0]
        configuration["nodes"] = [
            node for node in configuration["nodes"] if not node.get("shader_struct", {}).get("world_data")
        ]
        configuration["edges"] = [
            edge for edge in configuration["edges"] if edge["from"] not in ("edges.buffer", "corners.buffer")
        ]
    else:
        root.mkdir(parents=True, exist_ok=True)
        for name in files:
            shutil.copyfile(here / name, root / name)
    tags.parent.mkdir(parents=True, exist_ok=True)
    tags.write_text(json.dumps({"version": 1, "tags": ["DiffractionGeometry"]}, indent=2) + "\n")
    shaders.mkdir(parents=True)
    for name in ("color.lusl", "depth.lusl", "geometry.lusl"):
        shutil.copyfile(here.parent / "rg2" / "planar_mask" / "main_shaders" / name, shaders / name)
    shutil.copyfile(here / "main_shaders/contour_probe.lusl", shaders / "boundary_probe.lusl")
    shutil.copyfile(here / "main_shaders/contour_probe.luslh", shaders / "contour_probe.luslh")
    manifest = (here / "main.lushader.json.in").read_text().replace("@RG2_TEST_PROFILES@", json.dumps([profile]))
    (package / "main.lushader.json").write_text(manifest)
    (package / "main.lurender.json").write_text(json.dumps(graph, indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("profile", choices=("metal", "spirv"))
    parser.add_argument("--blank", action="store_true", help="Start with just the unconnected pass and shaders.")
    arguments = parser.parse_args()
    stage(arguments.root, arguments.profile, arguments.blank)
