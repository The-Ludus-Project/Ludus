"""Build the single-instance fixture's runtime payload from its saved World."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def project_level(world):
    """Project the fixture's one root instance with identity rotation and unit scale."""
    [entity] = [entity for entity in world["entities"] if "scene" in entity]
    scene = entity["scene"]
    if scene["parent"] != "" or scene["rotation"] != [0, 0, 0] or scene["scale"] != [1, 1, 1]:
        raise ValueError("The glTF qualification fixture requires a root instance with identity rotation and unit scale")
    placement = scene["position"]
    return {**world["scene"], "objects": [{
        "id": entity["id"], "name": entity["name"], "parent": scene["parent"],
        "mesh": scene["mesh"], "material": scene["material"], "transform": scene["basis"] + placement,
    }]}


def stage(cooker, project, output, mode):
    world = project / "sign.world.json"
    with tempfile.TemporaryDirectory(prefix="gltf-delivery-", dir=output.parent) as temporary:
        temporary = Path(temporary)
        published = temporary / "published"
        if mode == "world":
            level = temporary / "sign.lulevel"
            level.write_text(json.dumps(project_level(json.loads(world.read_text()))), encoding="utf-8")
            root = project
            entry = level
        else:
            root = temporary
            entry = str(project / "source")
        subprocess.run([cooker, root, entry, published, mode], check=True)
        # The content catalog is already pruned by SceneCook. The source-bearing
        # level and release dump stay on the build side.
        payload = temporary / "payload"
        payload.mkdir()
        shutil.copy2(published / "scene.luscn", payload)
        shutil.copytree(published / "assets", payload / "assets", ignore=shutil.ignore_patterns(".scene-writer.lock"))
        level = json.loads((published / "scene-release.json").read_text())["level"]
        lineage = [{"id": item["id"], "mesh": item["mesh"], "material": item["material"]}
                   for item in level["objects"]]
        (payload / "instances.json").write_text(json.dumps(lineage), encoding="utf-8")
        if output.exists():
            shutil.rmtree(output)
        payload.rename(output)


if __name__ == "__main__":
    stage(*(Path(value).resolve() for value in sys.argv[1:4]), sys.argv[4])
