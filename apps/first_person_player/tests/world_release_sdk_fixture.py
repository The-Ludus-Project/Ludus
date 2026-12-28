"""Package a scripted World with Release alone and replay its signed app on Metal."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

import render_logic_route_fixture as scripted
from bound_graph_fixture import GREEN, channels, first_sample, is_dimmer
from release_fixture import extract_moved, file_digest, read_poses, write_descriptor, write_json
from ludus_tools import lockfile, release, render_graph_binding_cook as bound, world_release
from ludus_tools import render_graph_bindings as bindings, render_graph_scripts as scripts
from ludus_tools.identity import load_prefix_manifest
from ludus_tools.sdkstore import SdkStore


def stage(project, sdk, compiler):
    write_descriptor(project, sdk, "Release graph selection")
    scripted.stage_project(project, sdk / "share/Ludus/render-graphs/default")
    write_json(project / world_release.START_FILE, dict(version=1, world=GREEN, spawn="entrance",
                                                        controller="firstPerson", renderer="raster"))
    # This project still opens with Development by default, but that SDK has gone away.
    settings = lockfile.LocalSettings()
    settings.set_override(load_prefix_manifest(sdk).target_triple, "Development", str(project.parent / "removed"))
    (project / ".ludus/local.json").write_bytes(settings.serialize())
    preset = dict(name="macos-clang-release", cacheVariables={"LUDUS_SLANG_COMPILER": str(compiler)})
    write_json(project / "CMakeUserPresets.json", dict(version=6, configurePresets=[preset]))


def replay(work, runtime, manifest, *, scripted_graph, capture):
    player = runtime / manifest["entryPoint"]
    command = [player, "--verify-fixture", "--trace-render-logic"]
    env = {"PATH": "/usr/bin:/bin"}
    result = subprocess.run(command, cwd=work, env=env, capture_output=True, text=True, timeout=180)
    output = result.stdout + result.stderr
    (work / "play.log").write_text(output)
    poses = read_poses(output)
    if result.returncode or 0 not in poses or max(abs(a - b) for a, b in zip(poses[0], (0, 1.6, 0))) > .02:
        raise RuntimeError(f"The moved app failed to start at entrance: {output[-3000:]}")
    trace = scripted.read_trace(output)
    if scripted_graph:
        graph = manifest["world"]["graph"]
        table = bound.verify_package(runtime / world_release.BOUND_GRAPHS, expected_identity=graph["table"])
        choice = bound.select_choice(table, "world", GREEN)
        expected = f"World graph look#Default for {GREEN} (artifact {choice['artifact']}, binding {graph['binding']})"
        finished = {row[4] for row in trace if row[0] == "finish" and row[5] == scripted.OPERATION_READY}
        exposures = [scripted.float_of(row[6]) for row in trace if row[0] == "finish" and row[4] == "exposure"]
        if (expected not in output or not choice["logic"] or finished != {"meter", "exposure"}
                or not exposures or exposures[0] != scripted.FIRST_EXPOSURE
                or "debug.luau" in table["scripts"]):
            raise RuntimeError(f"The moved app did not run its shipping graph and scripts: {output[-3000:]}")
        traces = work / "metal"
        traces.mkdir()
        recorded = subprocess.run([player, "--capture-next-frame", traces], cwd=work,
                                  env={**env, "MTL_CAPTURE_ENABLED": "1"}, capture_output=True,
                                  text=True, timeout=180)
        if recorded.returncode or "Captured frame" not in recorded.stdout + recorded.stderr:
            raise RuntimeError(f"The moved app could not capture a frame: {recorded.stdout} {recorded.stderr}")
    elif trace or "graph" in manifest["world"] or (runtime / world_release.BOUND_GRAPHS).exists():
        raise RuntimeError("The unbound Raster control included a bound graph or executed render scripts.")
    if capture:
        # This separate launch requires a device with frame and pass timestamps.
        frames = work / "capture"
        frames.mkdir()
        subprocess.run([player, "--raster-trial", frames], cwd=work, env=env, check=True, timeout=180)
        size = json.loads((frames / "timings.json").read_text())
        if (frames / "frame.rgba").stat().st_size != size["width"] * size["height"] * 4:
            raise RuntimeError("Incomplete Metal frame readback.")
    return first_sample(output)


def verify(editor, sdk, compiler, workspace, *, capture):
    workspace.mkdir(parents=True)
    packages = {}
    with tempfile.TemporaryDirectory(prefix="world-release-") as directory:
        root = Path(directory).resolve()
        project = root / "Game"
        stage(project, sdk, compiler)
        store = SdkStore(root / "custom store")
        for name in ("bound", "raster"):
            if name == "raster":
                (project / bindings.FILE_NAME).unlink()
            package = release.package_project(project, profile=world_release.PROFILE, version=name,
                                              store=store, sdk=sdk, editor=editor)
            work = workspace / name
            runtime, manifest = extract_moved(package, work, file_digest(project / GREEN))
            if file_digest(package / "game.zip") != package.name:
                raise RuntimeError("The package identity differs from its archive.")
            if name == "bound":
                graph = manifest["world"]["graph"]
                table = bound.verify_package(runtime / world_release.BOUND_GRAPHS, expected_identity=graph["table"])
                sources = (scripts.FILE_NAME, "exposure.luau", "meter.luau")
                if (table["scripts"] != {name: file_digest(project / name) for name in sources}
                        or graph["binding"] != file_digest(project / bindings.FILE_NAME)):
                    raise RuntimeError("The deployed scripts or binding differ from the saved project.")
                helper = sdk / "lib/cmake/Ludus/shaders"
                expected = {"slangcSha256": compiler, "stageHelperSha256": helper / "compile_graph_stage.py",
                            "recipesSha256": helper / "recipes.json", "luslcSha256": sdk / "bin/luslc"}
                if any(graph["tools"].get(key) != file_digest(path) for key, path in expected.items()):
                    raise RuntimeError(f"The graph used another toolchain: {graph}")
            print(name, package.name, manifest["world"], flush=True)
            packages[name] = work, runtime, manifest
    # No project, staging tree, or build caches remain. Launch with an empty SDK environment.
    pixels = {name: replay(*paths, scripted_graph=name == "bound", capture=capture)
              for name, paths in packages.items()}
    if not is_dimmer(pixels["bound"], pixels["raster"]):
        raise RuntimeError(f"Expected first exposure to darken the bound World: {pixels}")
    print("Metal frame 0", {name: channels(value) for name, value in pixels.items()})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("editor", "sdk", "compiler", "workspace"):
        parser.add_argument("--" + argument, type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--capture", action="store_true", help="save both RGBA frames on a timestamp-capable Mac")
    verify(**vars(parser.parse_args()))
