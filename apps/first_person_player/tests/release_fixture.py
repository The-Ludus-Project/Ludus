"""Exercise the Editor Release adapter and run the signed World app away from its inputs."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "scripts/python"))

import editor_tool
from ludus_tools import world_release
from ludus_tools.identity import load_prefix_manifest
from ludus_tools.package_verify import extract_archive, file_digest
from test_editor_tool import ProtocolClient

from native_fixture import require_rendered_toggle


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def make_project(project, sdk):
    project.mkdir()
    identity = load_prefix_manifest(sdk)
    write_json(project / "ludus.project.json", dict(
        version=2, name="Luau Release Switch", provider="cmake", source_dir=".", preset="macos-clang-development",
        target="Game", run=dict(cwd=".", args=[]), engine=dict(version=identity.engine_version, components=[], features=[]),
        template=dict(id="minimal", version=7)))
    write_json(project / "ludus.lock.json", dict(schema_version=1, resolved=False,
        engine=dict(version=identity.engine_version, revision=""), template_version=7, packages=[]))
    world = json.loads((REPO / "tests/fixtures/first_play/first-play.world.json").read_text())
    sun = next(entity for entity in world["entities"] if entity["id"] == "sun")
    fill = json.loads(json.dumps(sun))
    fill.update(id="fill", name="Fill")
    fill["components"]["light"].update(intensity=1)
    world["entities"].append(fill)
    world["entities"].append(dict(id="switch", name="Test Switch", components=dict(
        transform=dict(x=0, y=1.6, z=0, rx=0, ry=0, rz=0, sx=1, sy=1, sz=1),
        interactBehavior=dict(asset="0000000000000001", revision="1", light="sun", reach=2))))
    world_file = project / "switch.world.json"
    write_json(world_file, world)
    write_json(project / "ludus.start.json", dict(version=1, world=world_file.name, controller="firstPerson",
                                                   spawn="entrance", renderer="raster"))
    shutil.copytree(REPO / "apps/first_person_player/behaviors", project / "scripts")
    write_json(project / "ludus.scripts.json", dict(version=1, name="world", contract="scripts/contract.json",
                                                     package="scripts/package.json"))
    return world, world_file


def package(project, sdk, editor, version, *, should_succeed=True):
    descriptor = project / "ludus.project.json"
    context = editor_tool._make_context(REPO)
    context.editor_executable = editor
    client = ProtocolClient(context)
    try:
        client.send(dict(protocol=1, job="0000000000000001", operation="package", project=str(descriptor),
                         expected_sha256=hashlib.sha256(descriptor.read_bytes()).hexdigest(),
                         profile=world_release.PROFILE, version=version, sdk=str(sdk)))
        events = client.events(timeout=180)
    finally:
        client.cleanup()
    result = events[-1]
    if should_succeed:
        if result["code"] != "Ok":
            raise RuntimeError(f"Release failed: {events[-12:]}")
        output = project / "out/packages" / world_release.PROFILE
        return next(candidate for candidate in output.iterdir() if (candidate / "package.json").is_file()
                    and json.loads((candidate / "package.json").read_text())["version"] == version)
    if result["code"] != "ReleaseFailed" or "Restore the World file" not in json.dumps(events):
        raise RuntimeError(f"Missing World did not produce a repairable diagnostic: {events[-12:]}")
    return None


def replay(package_dir, work, expected_intensity, expected_world, *, offline=False):
    archive = package_dir / "game.zip"
    with tempfile.TemporaryDirectory(prefix="ludus-world-extract-") as directory:
        original = Path(directory) / "extracted"
        original.mkdir()
        manifest = extract_archive(archive, original)
        runtime = work / "moved app"
        work.mkdir()
        shutil.move(original, runtime)
    if manifest["world"]["worldSha256"] != expected_world or manifest["world"]["spawn"] != "entrance":
        raise RuntimeError("The manifest did not identify the saved World and spawn")
    entries = {entry["path"] for entry in manifest["files"]}
    if any(name.endswith((".luau", ".world.json", ".lupack")) for name in entries):
        raise RuntimeError("The package includes authoring files or an extra script package")
    argv = [str(runtime / manifest["entryPoint"]), "--verify-fixture"]
    if offline:
        argv = ["/usr/bin/sandbox-exec", "-p", "(version 1) (allow default) (deny network*)", *argv]
    run = subprocess.run(argv, cwd=work, env={"PATH": "/usr/bin:/bin"}, capture_output=True, text=True, timeout=180)
    output = run.stdout + run.stderr
    (work / "play.log").write_text(output)
    if run.returncode or "World ready." not in run.stdout:
        raise RuntimeError(f"The moved app could not play: {output[-3000:]}")
    effects = [float(value) for value in re.findall(r"switch / Interact Behavior asset 1: light intensity (\S+)\.", output)]
    if effects != [0, expected_intensity]:
        raise RuntimeError(f"Expected the saved target to toggle twice, including its authored intensity: {effects}")
    require_rendered_toggle(output)
    poses = {int(frame): tuple(map(float, values)) for frame, *values in re.findall(
        r"Fixture frame (\d+) eye (\S+) (\S+) (\S+) yaw (\S+) pitch (\S+)", output)}
    if (abs(poses[0][1] - 1.6) > 0.02 or abs(poses[0][2]) > 0.02 or not -3.10 < poses[59][2] < -2.70
            or poses[120][0] < 3.5):
        raise RuntimeError(f"The saved spawn, gate collision, or clear strafe differed: {poses[0]}, {poses[59]}, {poses[120]}")
    print(f"{archive.parent.name} | {'network denied' if offline else 'normal'} | "
          f"spawn={poses[0][:3]} blocked={poses[59][2]:.3f} clear={poses[120][0]:.3f} lights={effects}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--sdk", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--workspace", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--offline", action="store_true", help="also exercise a launch with sandbox-exec denying network")
    args = parser.parse_args()
    args.workspace.mkdir()
    project = args.workspace / "project"
    world, world_file = make_project(project, args.sdk)
    digest_a = file_digest(world_file)
    first = package(project, args.sdk, args.editor, "fixture-a")
    archive_a = file_digest(first / "game.zip")
    replay(first, args.workspace / "run-a", 3, digest_a)
    if args.offline:
        replay(first, args.workspace / "run-a-offline", 3, digest_a, offline=True)

    backup = world_file.rename(world_file.with_suffix(".backup"))
    before = set(first.parent.iterdir())
    package(project, args.sdk, args.editor, "missing-world", should_succeed=False)
    if set(first.parent.iterdir()) != before or file_digest(first / "game.zip") != archive_a:
        raise RuntimeError("Failed Release changed the previous package")
    backup.rename(world_file)
    world["entities"][-1]["components"]["interactBehavior"]["light"] = "fill"
    write_json(world_file, world)
    second = package(project, args.sdk, args.editor, "fixture-b")
    if first == second or file_digest(first / "game.zip") != archive_a:
        raise RuntimeError("The saved retarget did not publish independently of the first package")
    replay(second, args.workspace / "run-b", 1, file_digest(world_file))


if __name__ == "__main__":
    main()
