"""Check all repository LUSL sources with this checkout's compiler, without writing them."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/python"))

import host_luslc  # noqa: E402
from lusl_layout_mirrors import generator_outputs  # noqa: E402

# Paths one luslc call accepts: shader_compiler::MAX_SOURCE_FILES, the snapshot file limit.
MAX_FORMAT_FILES = 256
FORMAT_HINT = ": not formatted; run luslc format --write"


def diagnostics(root: Path, compiler: Path, stderr: str) -> str:
    """Keep native style and parse diagnostics. Never suggest overwriting a generated view."""
    layouts = generator_outputs(ROOT) or set()
    executable = compiler.relative_to(root) if compiler.is_relative_to(root) else compiler
    lines = []
    for line in stderr.splitlines():
        if line.endswith(FORMAT_HINT):
            name = line.removesuffix(FORMAT_HINT)
            if name in layouts:
                repair = "edit the owner and run python3 cmake/shaders/generate_lusl_layouts.py"
            elif name.endswith(".luslh") and (root / (name + ".in")).is_file():
                repair = f"edit {name}.in and regenerate it with cmake/shaders/generate_luslh.py"
            else:
                repair = shlex.join([str(executable), "format", "--write", "--root", ".", name])
            line = f"{name}: not formatted; from the repository root, {repair}"
        lines.append(line)
    return "\n".join(lines)


def check(root: Path, compiler: Path) -> None:
    """Use the same root, complete inventory and first failing batch in CI and the CLI test."""
    if not compiler.is_file():
        raise RuntimeError(f"Missing candidate compiler {compiler}. Build the luslc target or run "
                           "python3 tools/luslc/check_format.py without --luslc.")
    sources = []
    for directory, children, files in os.walk(root):
        # Prune build trees before descending, including nested project outputs.
        children[:] = [child for child in children if child not in ("out", ".git")]
        for name in files:
            if os.path.normcase(name).endswith((".lusl", ".luslh")):
                sources.append((Path(directory) / name).relative_to(root).as_posix())
    sources.sort()
    if not sources:
        raise RuntimeError(f"No LUSL sources found under {root}. Check the repository root.")
    for start in range(0, len(sources), MAX_FORMAT_FILES):
        batch = sources[start:start + MAX_FORMAT_FILES]
        result = subprocess.run([compiler, "format", "--check", "--root", root, *batch],
                                capture_output=True, text=True, check=False)
        if result.returncode:
            raise RuntimeError(diagnostics(root, compiler, result.stderr) or
                               f"{compiler} format --check exited with status {result.returncode}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--luslc", type=Path, help="already built candidate compiler (default: build host luslc)")
    arguments = parser.parse_args()
    try:
        compiler = arguments.luslc.absolute() if arguments.luslc else host_luslc.ensure(ROOT)
        check(ROOT, compiler)
    except (RuntimeError, OSError) as error:
        message = str(error)
        if os.environ.get("GITHUB_ACTIONS") == "true":
            # One advisory annotation. Keep paths and compiler output inside its data.
            message = message.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")
            message = f"::warning title=LUSL formatting::{message}"
        print(message, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
