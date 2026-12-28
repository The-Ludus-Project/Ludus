"""Exercise configured startup through the real host and real gameplay module."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from contextlib import closing


def bundle(layer, frames):
    return {"version": 1, "schema": "ludus.host.v1", "layer": layer, "values": [
        {"key": "host.headless", "type": "bool", "value": True, "source": "test", "line": 0},
        {"key": "host.max_frames", "type": "uint64", "value": str(frames), "source": "test", "line": 0},
    ]}


def write(destination, value):
    destination.write_text(json.dumps(value), encoding="utf-8")


def run(host, module, flags, *, rejection=None, env=None):
    result = subprocess.run([host, "--module", module, *flags], capture_output=True, timeout=5, env=env)
    if rejection is None and result.returncode != 0:
        raise RuntimeError(f"Configured host failed for {flags}: {result.stderr!r}")
    if rejection is not None and (result.returncode == 0 or rejection not in result.stderr):
        raise RuntimeError(f"Expected {rejection!r} for {flags}: {result.stderr!r}")


def run_standalone_checks(host, module):
    with tempfile.TemporaryDirectory() as directory:
        project = Path(directory) / "project.json"
        preference = Path(directory) / "preference.json"
        startup = Path(directory) / "startup.json"
        write(project, bundle("project", 1))
        write(preference, bundle("preference", 0))  # Unlimited unless Launch wins.
        run(host, module, ["--config", str(project)])
        run(host, module, ["--max-frames", "2", "--preferences", str(preference), "--config", str(project)])

        # For each startup rank the higher rank supplies the only finite limit.
        # Reverse JSON declaration order to exercise precedence independently of parsing.
        ranks = ("engine", "project", "profile", "device", "quality")
        startup_flags = ["--startup-config", str(startup)]
        for count in range(1, len(ranks) + 1):
            layers = {rank: bundle(rank, int(rank == ranks[count - 1])) for rank in reversed(ranks[:count])}
            write(startup, {"version": 1, "layers": layers})
            run(host, module, startup_flags)

        layers["quality"] = bundle("quality", 0)
        write(startup, {"version": 1, "layers": layers})
        write(preference, bundle("preference", 1))
        run(host, module, ["--preferences", str(preference), *startup_flags])
        write(preference, bundle("preference", 0))
        run(host, module, ["--max-frames", "1", *startup_flags, "--preferences", str(preference)])
        run(host, module, [*startup_flags, "--config", str(project)], rejection=b"Choose either --config")

        write(project, {})
        run(host, module, ["--headless", "--max-frames", "1", "--config", str(project)], rejection=b"recook the project layer")
        launch = ["--headless", "--max-frames", "1", *startup_flags]
        for document, message in (
            ({"version": 2, "layers": {}}, b"Invalid startup configuration"),
            ({"version": 1, "layers": {"preference": bundle("preference", 1)}}, b"Unsupported rank"),
            ({"version": 1, "layers": {"quality": bundle("project", 1)}}, b"recook the quality layer"),
            ({"version": 1, "layers": {"engine": bundle("engine", -1), "quality": bundle("quality", 1)}},
             b"recook the engine layer"),
        ):
            write(startup, document)
            run(host, module, launch, rejection=message)
        startup.write_text(" " * 262145, encoding="utf-8")
        run(host, module, launch, rejection=b"Cannot read configuration")


def prepare_project(project, *, with_startup=True):
    """Create metadata for the real Editor Play supervisor and a prebuilt fixture."""
    preset = "linux-clang-development"
    write(project / "ludus.project.json", dict(
        version=1, name="Configuration fixture", provider="cmake", source_dir=".", preset=preset,
        target="host", run=dict(cwd=".", args=[] if with_startup else ["--headless"])))
    write(project / "ludus.play.json", dict(version=1, host_target="host", module_target="game", watch_roots=["src"]))
    write(project / "CMakePresets.json", dict(
        version=3, cmakeMinimumRequired=dict(major=3, minor=29, patch=0),
        configurePresets=[dict(name=preset, generator="Ninja", binaryDir="${sourceDir}/out/build/" + preset)],
        buildPresets=[dict(name=preset, configurePreset=preset)],
        testPresets=[dict(name=preset, configurePreset=preset)]))
    (project / "CMakeLists.txt").write_text("# Fixture launches the prebuilt acceptance artifacts.\n", encoding="utf-8")
    (project / "src").mkdir()
    (project / "src/fixture.cpp").write_text("// Native fixture source identity.\n", encoding="utf-8")
    if not with_startup:
        return
    (project / "config").mkdir()
    (project / "config/startup.toml").write_text(
        'version = 1\nproject = ["game.toml"]\n[profiles.default]\nfiles = []\n', encoding="utf-8")
    (project / "config/game.toml").write_text("[host]\nheadless = true\nmax_frames = 5\n", encoding="utf-8")


# Thanks to Richard Kuhn, Dolores Wallace and Albert Gallo, "Software Fault Interactions and
# Implications for Software Testing", IEEE TSE 30(6), pp. 418–421 (https://doi.org/10.1109/TSE.2004.24),
# and Flávio Medeiros et al., "A Comparison of 10 Sampling Algorithms for Configurable Systems",
# ICSE 2016 (https://arxiv.org/abs/1602.02052). Cover all presence combinations of two admitted ranks.
# Thanks to David Spielmann et al., "Metamorphic Testing for Infrastructure-as-Code Engines",
# OOPSLA 2026, §§1 and 4 (https://doi.org/10.1145/3798226). Splitting a rank preserves values and ranks
# across launches, while provenance follows the moved assignment. The duplicate is a rejection case.
STARTUP_MATRIX = {
    "neither": {"frames": 1, "rank": "engine", "source": "engine.toml"},
    "project": {"frames": 5, "rank": "project", "source": "game.toml"},
    "profile": {"frames": 3, "rank": "profile", "source": "profile.toml"},
    "both": {"frames": 3, "rank": "profile", "source": "profile.toml"},
    "out-of-range": {"errors": ["project layer", "game.toml", "InvalidValue", "host.max_frames"]},
    "split": {"frames": 5, "rank": "project", "source": "frames.toml"},
    "duplicate": {"errors": ["duplicate project setting", "host.max_frames", "frames.toml", "game.toml"]},
    "restored": {"frames": 5, "rank": "project", "source": "frames.toml"},
}


def author_startup_case(project, case):
    """Change the existing fixture's authored inputs without cooking or modifying its accepted output."""
    config = project / "config"
    split = case in ("split", "duplicate", "restored")
    profile = case in ("profile", "both", "out-of-range")
    project_files = ["game.toml", "frames.toml"] if split else ["game.toml"]
    (config / "startup.toml").write_text(
        f'version = 1\nengine = ["engine.toml"]\nproject = {json.dumps(project_files)}\n'
        f'[profiles.default]\nfiles = {json.dumps(["profile.toml"] if profile else [])}\n',
        encoding="utf-8")
    (config / "engine.toml").write_text("[host]\nmax_frames = 1\n", encoding="utf-8")
    if profile:
        (config / "profile.toml").write_text("[host]\nmax_frames = 3\n", encoding="utf-8")
    if split:
        (config / "frames.toml").write_text("[host]\nmax_frames = 5\n", encoding="utf-8")
    game = "[host]\nheadless = true\n"
    if case in ("project", "both", "duplicate"):
        game += "max_frames = 5\n"
    if case == "out-of-range":
        game += "max_frames = -1\n"
    (config / "game.toml").write_text(game, encoding="utf-8")


def run_project(host, module, project, frames, tooling_root, validator=None, expect_rejection=False):
    sys.path.insert(0, str(tooling_root / "scripts/python"))
    from ludus_tools.project_configuration import launch_arguments
    from play_build import project_identity, source_inputs
    from play_documents import digest, read_play_descriptor
    from test_play_host_acceptance import Client, fixture_publisher

    descriptor = project / "ludus.project.json"
    sidecar = read_play_descriptor(project)
    descriptor_data = json.loads(descriptor.read_bytes())
    preset = descriptor_data["preset"]
    inputs = source_inputs(project, project, sidecar, project / "out/build" / preset)
    generation = fixture_publisher(project)(
        generations_root=project / ".ludus/generations" / preset, module_artifact=module, host_artifact=host,
        symbol_artifact=None, declared_source_inputs=inputs, authored_payload=None,
        manifest_fields=dict(project_id=project_identity(descriptor), game_id="0000000000000001",
                             host_target="host", module_target="game", build_request_revision="configuration"))
    counter = project / ".ludus/frame-count"
    env = dict(os.environ, LUDUS_FIXTURE_FRAME_COUNTER=str(counter), PYTHONDONTWRITEBYTECODE="1")
    counter.unlink(missing_ok=True)
    try:
        with closing(Client(tooling_root, env=env)) as client:
            start = dict(protocol=1, type="start", epoch="0000000000000001", request="0000000000000001",
                         project=str(descriptor), expected_sha256=digest(descriptor.read_bytes()),
                         generation_path=str(generation))
            if validator is not None:
                start["configuration_validator"] = str(validator)
            client.send(start)
            result = client.wait(lambda event: event["type"] == "result" and event.get("request") == start["request"])
            if expect_rejection:
                if (result["status"] != "InvalidProject" or counter.exists()
                        or any(event["type"] in ("host_started", "startup_recooked") for event in client.events)):
                    raise RuntimeError(f"Expected rejection before launch: {client.events}")
                print(result["message"])
                return
            if validator is not None and sum(event["type"] == "startup_recooked" for event in client.events) != 1:
                raise RuntimeError(f"Expected one startup recook: {client.events}")
            if result["status"] != "Ok":
                raise RuntimeError(f"Project Play failed: {result}")
            ended = client.wait(lambda event: event["type"] == "ended")
            if ended["exit_code"] != 0 or not ended["cleanup_confirmed"]:
                raise RuntimeError(f"Project GameHost failed: {ended}")
    finally:
        # The fixture owns this generation. Let QTemporaryDir remove its immutable payloads after Play ends.
        generation.chmod(0o700)
    if counter.read_bytes() != b"F" * frames:
        raise RuntimeError(f"Project Play executed {counter.stat().st_size} updates; expected {frames}")
    counter.unlink()
    run(host, module, launch_arguments(project, descriptor_data["run"]["args"]), env=env)
    if counter.read_bytes() != b"F" * frames:
        raise RuntimeError(f"Standalone GameHost executed {counter.stat().st_size} updates; expected {frames}")


def run_one_frame_check(host, module):
    with tempfile.TemporaryDirectory() as directory:
        project = Path(directory).resolve()
        prepare_project(project, with_startup=False)
        descriptor = project / "ludus.project.json"
        configuration = json.loads(descriptor.read_bytes())
        configuration["run"]["args"].extend(["--max-frames", "1"])
        write(descriptor, configuration)
        run_project(host.resolve(), module.resolve(), project, 1, Path(__file__).resolve().parents[4])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", type=Path)
    parser.add_argument("module", type=Path)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--prepare-project", type=Path)
    action.add_argument("--launch-project", type=Path)
    action.add_argument("--startup-matrix", action="store_true")
    action.add_argument("--author-case", choices=STARTUP_MATRIX)
    parser.add_argument("--project", type=Path)
    parser.add_argument("--frames", type=int)
    parser.add_argument("--recook-with", type=Path)
    parser.add_argument("--expect-rejection", action="store_true")
    parser.add_argument("--tooling-root", type=Path)
    args = parser.parse_args()
    if args.prepare_project is not None:
        prepare_project(args.prepare_project)
    elif args.startup_matrix:
        print(json.dumps(list(STARTUP_MATRIX.items())))
    elif args.author_case is not None:
        if args.project is None:
            parser.error("--author-case requires --project")
        author_startup_case(args.project, args.author_case)
    elif args.launch_project is not None:
        if args.frames is None or args.tooling_root is None:
            parser.error("--launch-project requires --frames and --tooling-root")
        run_project(args.host.resolve(), args.module.resolve(), args.launch_project.resolve(),
                    args.frames, args.tooling_root.resolve(), args.recook_with, args.expect_rejection)
    else:
        run_standalone_checks(args.host, args.module)
        run_one_frame_check(args.host, args.module)


if __name__ == "__main__":
    main()
