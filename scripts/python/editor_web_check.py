"""Advisory Editor object builds using the browser target's own Ninja rules."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import time

EDITOR = Path("apps/editor")
SOURCES = {".c", ".cc", ".cpp", ".cxx"}
INCOMPLETE = 2
UNRELATED = 3


def changed_paths(root: Path, base: str) -> list[Path]:
    """Compare the working tree with an explicit commit, including both sides of renames."""
    revision = subprocess.check_output(
        ["git", "rev-parse", "--verify", "--end-of-options", base + "^{commit}"], cwd=root, text=True
    ).strip()
    paths = subprocess.check_output(
        ["git", "diff", "--no-renames", "--name-only", "-z", revision, "--", EDITOR], cwd=root
    )
    paths += subprocess.check_output(
        ["git", "ls-files", "--others", "--exclude-standard", "-z", "--", EDITOR], cwd=root
    )
    return sorted(Path(os.fsdecode(path)) for path in paths.split(b"\0") if path)


def candidates(root: Path, paths: list[Path]) -> list[Path]:
    selected = []
    for path in paths:
        if not (root / path).is_file():
            reason = "deleted or missing"
        elif path.suffix not in SOURCES:
            reason = "no standalone browser compile (header, build input or unsupported file)"
        else:
            selected.append(path)
            continue
        print(f"Uncovered: {path} ({reason})")
    return selected


def object_targets(root: Path, build: Path, sources: list[Path]) -> dict[Path, list[str]]:
    """Use CMake's output field, including multiple object variants for one input."""
    targets = {source: [] for source in sources}
    for entry in json.loads((build / "compile_commands.json").read_text()):
        directory = Path(entry["directory"])
        path = Path(os.path.abspath(directory / entry["file"]))
        if not path.is_relative_to(root) or path.relative_to(root) not in targets:
            continue
        output = entry.get("output")
        if not output:
            raise ValueError(f"Missing object output for {path}. Reconfigure with pinned CMake.")
        absolute = directory / output
        target = absolute.relative_to(build)
        if absolute.resolve() != absolute or not target.is_relative_to(EDITOR) or target.suffix not in (".o", ".obj"):
            raise ValueError(f"Unexpected Editor object target {target}. Inspect compile_commands.json.")
        targets[path.relative_to(root)].append(target.as_posix())
    return targets


def compile_selected(root: Path, build: Path, ninja: Path, env: dict, sources: list[Path],
                     changed_count: int) -> int:
    targets = object_targets(root, build, sources)
    objects = []
    for source, outputs in targets.items():
        if outputs:
            print(f"Selected: {source} (browser compile database) -> {', '.join(outputs)}")
            objects.extend(outputs)
        else:
            print(f"Uncovered: {source} (no browser Editor command, e.g. native-only or test source)")
    if not objects:
        print("Incomplete: no matching browser objects. Run the relevant native or full build.")
        return INCOMPLETE

    # A direct compiler replay skips order-only prerequisites such as Qt's generated headers.
    # Keep incremental prerequisites in this check's private build. Always
    # rebuild the selected objects, even for an edit with a restored timestamp.
    started = time.monotonic()
    for target in objects:
        (build / target).unlink(missing_ok=True)
    print(f"Building {len(objects)} browser object(s), including generated prerequisites", flush=True)
    result = subprocess.run([ninja, "-C", build, "-v", "-k", "0", "-j",
                             env.get("CMAKE_BUILD_PARALLEL_LEVEL", "2"), *objects], env=env)
    print(f"Browser object build: {time.monotonic() - started:.2f} s")
    if result.returncode:
        print("Browser build failed. Inspect the first failed generator or compiler command above.")
        return 1
    for target in objects:
        if not (build / target).is_file():
            raise ValueError(f"Missing expected object {target}. Inspect the Ninja build log.")
    compiled = sum(bool(outputs) for outputs in targets.values())
    print(f"Compiled {compiled}/{changed_count} changed Editor paths. No link, package or non-Editor coverage.")
    if compiled != changed_count:
        print("Incomplete: run the full build for uncovered changes.")
        return INCOMPLETE
    return 0
