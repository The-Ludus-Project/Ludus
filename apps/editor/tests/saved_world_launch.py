"""Check interdependent saved launch settings against the native World player."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts/python"))
import editor_project
import editor_tool


def check_launches(player: Path, cmake: Path, project: Path) -> None:
    levels = ROOT / "apps/world_demo/levels"
    first = "first-room.world.json"
    second = "second-room.world.json"
    for directory in ("A", "B"):
        (project / directory).mkdir()
    shutil.copyfile(levels / first, project / "A" / first)
    shutil.copyfile(levels / second, project / "A" / second)
    shutil.copyfile(levels / second, project / "B" / first)
    (project / "CMakeLists.txt").touch()
    (project / "CMakePresets.json").write_text('{"version": 3}', encoding="utf-8")
    descriptor = project / "ludus.project.json"
    # This v1 external project exercises the saved run plan with an already-built player.
    environment = os.environ.copy()
    environment.pop("LUDUS_SDK_PREFIX", None)
    engine = SimpleNamespace(cmake=lambda _: cmake, tool_env=lambda _: environment.copy())
    context = editor_tool.ToolContext(ROOT, engine, None)

    def launch(directory: str, room: str, *, missing: bool = False) -> str:
        descriptor.write_text(json.dumps({
            "version": 1, "provider": "cmake", "name": "Studio", "preset": "linux-clang-development",
            "target": "ludus_world_demo", "source_dir": ".",
            "run": {"cwd": directory, "args": ["--level", room, "--headless", "--frames", "12"]},
        }), encoding="utf-8")
        plan = editor_tool.build_plan(context, editor_project.parse_descriptor_file(descriptor), project)
        result = subprocess.run([player, *plan.descriptor.run_args], cwd=plan.run_cwd, env=plan.env,
                                capture_output=True, text=True, timeout=30)
        output = result.stdout + result.stderr
        if missing and result.returncode != 0 and not (plan.run_cwd / room).exists():
            return ""
        replay = re.search(r"Headless reference: ticks=12 hash=(\d+)", output)
        if missing or result.returncode != 0 or replay is None:
            raise RuntimeError(f"Unexpected launch result for {directory}/{room}: {output}")
        return replay[1]

    baseline = launch("A", first)
    changed_argument = launch("A", second)
    changed_directory = launch("B", first)
    if baseline == changed_argument or changed_directory != changed_argument:
        raise RuntimeError("The independent saved settings did not select the expected rooms.")
    launch("B", second, missing=True)
    if launch("B", first) != changed_directory:
        raise RuntimeError("The compatible saved pair did not reopen the expected room.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="Ludus saved launch ") as temporary:
        check_launches(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(temporary))
