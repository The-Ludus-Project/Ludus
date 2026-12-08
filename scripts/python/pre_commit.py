"""Format staged C/C++ and regenerate staged LUSL layout views without including unstaged edits."""
from __future__ import annotations

import importlib.util
import subprocess
from pathlib import Path
from types import ModuleType

from engine import EngineError, FORMAT_SUFFIXES, find_system_tool, load_tool_versions, repo_root
from formatting import FormattingError, format_source

# Lists the owner of each generated .luslh layout view and renders it (docs/modules/tooling/shader-language.md).
LAYOUT_GENERATOR = Path("cmake/shaders/generate_lusl_layouts.py")
REGULAR_FILE_MODES = ("100644", "100755")


def git(*args: str, input: bytes | None = None) -> bytes:
    return subprocess.run(["git", *args], input=input, capture_output=True, check=True).stdout


def staged_entry(relative: str) -> tuple[str, str] | None:
    """Return the index mode and stage of a path, or None when the index has no entry."""
    entry = git("ls-files", "--stage", "-z", "--", relative).split(b"\0", 1)[0]
    if entry == b"":
        return None
    mode, _, stage = entry.split(b"\t", 1)[0].decode().split()
    return mode, stage


def stage_bytes(relative: str, mode: str, content: bytes) -> None:
    blob = git("hash-object", "-w", "--stdin", input=content).decode().strip()
    git("update-index", "--add", "--cacheinfo", f"{mode},{blob},{relative}")


def format_staged(root: Path, names: list[str]) -> None:
    files = [root / name for name in names]
    files = [path for path in files if path.suffix in FORMAT_SUFFIXES
             and path.relative_to(root).parts[0] in ("modules", "apps", "tests")]
    if not files:
        return
    formatter = find_system_tool(root, "clang-format", load_tool_versions(root))
    for path in files:
        relative = str(path.relative_to(root))
        entry = staged_entry(relative)
        if entry is None or entry[0] not in REGULAR_FILE_MODES or entry[1] != "0":
            continue
        staged = git("show", f":{relative}")
        formatted = format_source(staged.decode("utf-8"), path, formatter).encode("utf-8")
        if formatted == staged:
            continue
        stage_bytes(relative, entry[0], formatted)
        # Sync fully staged files only. Partial staging retains every unstaged byte.
        if not path.is_symlink() and path.is_file() and path.read_bytes() == staged:
            path.write_bytes(formatted)
        print(f"Auto-formatted staged {relative}")


def load_layout_generator(root: Path) -> ModuleType | None:
    """Load the checkout's layout generator, or None in a tree without one."""
    path = root / LAYOUT_GENERATOR
    if not path.is_file():
        return None
    specification = importlib.util.spec_from_file_location("generate_lusl_layouts", path)
    module = importlib.util.module_from_spec(specification)
    specification.loader.exec_module(module)
    return module


def regenerate_staged_layouts(root: Path, names: list[str]) -> None:
    """Stage the LUSL view of every staged layout owner, rendered from the owner's staged bytes.

    A change to an owner such as probe_volume_layout.h then commits its regenerated
    probe_volume_layout.luslh, which the generated-source check would otherwise reject in CI.
    The work-tree view is rewritten only when it cannot hold unstaged work: its owner is fully
    staged and the view itself has no unstaged edit.
    """
    staged = set(names)
    generator = load_layout_generator(root)
    if generator is None:
        return
    for owner, includes in generator.OWNERS:
        relative = owner.as_posix()
        if relative not in staged:
            continue
        entry = staged_entry(relative)
        if entry is None or entry[0] not in REGULAR_FILE_MODES or entry[1] != "0":
            continue
        source = git("show", f":{relative}")
        try:
            expected = generator.render(source.decode("utf-8"), owner, includes).encode()
        except ValueError as error:
            raise EngineError(f"{error}; keep the owner to the generator's shared layout forms") from error
        output = generator.output_path(owner).as_posix()
        output_entry = staged_entry(output)
        previous = git("show", f":{output}") if output_entry is not None else None
        if previous == expected:
            continue
        stage_bytes(output, output_entry[0] if output_entry is not None else "100644", expected)
        owner_path = root / relative
        output_path = root / output
        is_owner_synced = owner_path.is_file() and owner_path.read_bytes() == source
        if previous is None:
            is_output_unchanged = not output_path.exists()
        else:
            is_output_unchanged = output_path.is_file() and output_path.read_bytes() == previous
        if is_owner_synced and is_output_unchanged and not output_path.is_symlink():
            output_path.write_bytes(expected)
        print(f"Regenerated staged {output} from {relative}")


def main() -> None:
    root = repo_root()
    paths = git("diff", "--cached", "--name-only", "--diff-filter=ACMR", "-z").split(b"\0")
    names = [path.decode("utf-8") for path in paths if path]
    format_staged(root, names)
    # Formatting first, so the view is rendered from the owner bytes this commit records.
    regenerate_staged_layouts(root, names)


if __name__ == "__main__":
    try:
        main()
    except (EngineError, FormattingError, OSError, UnicodeError, subprocess.CalledProcessError) as error:
        print(f"Pre-commit hook failed: {error}")
        raise SystemExit(1) from error
