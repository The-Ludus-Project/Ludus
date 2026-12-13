"""Build the single-instance fixture's runtime payload from its saved World."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def read_scene_slot(entity):
    """The entity's imported mesh slot: its canonical Renderable or a legacy scene member, else None."""
    if isinstance(entity.get("scene"), dict):
        return entity["scene"]
    renderable = entity.get("components", {}).get("renderable", {})
    if str(renderable.get("mesh", "")).startswith("mesh/"):
        return {key: value for key, value in renderable.items() if key != "visible"}
    return None


def project_level(world):
    """Project the fixture's one root instance with identity rotation and unit scale."""
    [entity] = [entity for entity in world["entities"] if read_scene_slot(entity) is not None]
    scene = read_scene_slot(entity)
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
        # PublishLevel's scene record points to the Editor's import provenance,
        # which carries the authoring path. The runtime scene is the assembled
        # bundle. Keep its logical ID and exact dependency bindings, with the
        # source-bearing import record and level retained on the build side.
        release = json.loads((published / "scene-release.json").read_text())
        catalog = json.loads((published / "assets/catalog.json").read_text())
        resources = catalog["resources"]
        [identity] = [key for key, record in resources.items() if record["kind"] == "scene"]
        dependencies = resources.pop(identity)["dependency_keys"]
        payload = temporary / "payload"
        payload.mkdir()
        shutil.copy2(published / "scene.luscn", payload)
        for record in resources.values():
            relative = record["path"]
            target = payload / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(published / relative, target)
        (payload / "assets/catalog.json").write_text(json.dumps(catalog, sort_keys=True), encoding="utf-8")
        [instance] = release["level"]["objects"]
        lineage = {"scene": identity, "path": "scene.luscn", "dependencies": dependencies,
                   "instance": {key: instance[key] for key in ("id", "mesh", "material")}}
        (payload / "instances.json").write_text(json.dumps(lineage, sort_keys=True), encoding="utf-8")
        if output.exists():
            shutil.rmtree(output)
        payload.rename(output)


if __name__ == "__main__":
    stage(*(Path(value).resolve() for value in sys.argv[1:4]), sys.argv[4])
