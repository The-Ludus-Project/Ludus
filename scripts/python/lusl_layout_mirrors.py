"""The LUSL layout mirror gate: a C/C++/Slang layout macro has one owner, never a hand-written LUSL copy.

LUSL reads a shared C header's macros through a view that `cmake/shaders/generate_lusl_layouts.py`
renders from the owner and the generated-source check keeps current
(docs/modules/tooling/shader-language.md#shared-layout-headers). A hand-written `.luslh` that
defines a `LUDUS_*` macro a C, C++ or Slang header also defines is a second copy nothing compares,
so a later edit to one silently diverges from the other. A `.luslh` that names the layout generator
as its source must also be one of the generator's OWNERS, or it is an unchecked copy too.

The check reads the whole tree, not only changed files; the repository has no existing mirror, so
there is no baseline. It is lexical: a value repeated under another name, or as a literal, remains a
review item.
"""

from __future__ import annotations

import importlib.util
import re
import subprocess
from pathlib import Path

from lusl_migration import tree_files

LAYOUT_GENERATOR = "cmake/shaders/generate_lusl_layouts.py"
LAYOUT_GENERATOR_NAME = Path(LAYOUT_GENERATOR).name
# Both LUSL header generators start their output with this line; generate_luslh.py renders
# reflection-checked declarations from a .luslh.in template, which is not a macro copy.
GENERATED_PREFIX = "// Generated from "
HOST_SUFFIXES = (".h", ".hpp", ".inc", ".slang", ".slangh")
DEFINE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(LUDUS_[A-Z0-9_]+)\b", re.M)
GUIDANCE = (
    f"generate the LUSL view from that owner (add it to OWNERS in {LAYOUT_GENERATOR}) "
    "instead of copying the macro"
)


def read(root: Path, name: str, head: str | None) -> str:
    if head:
        return subprocess.run(
            ["git", "show", f"{head}:{name}"], cwd=root, text=True, capture_output=True, check=True
        ).stdout
    return (root / name).read_text(encoding="utf-8")


def generator_outputs(root: Path) -> set[str] | None:
    """The .luslh views the checkout's generator renders, or None when the tree has no generator."""
    path = root / LAYOUT_GENERATOR
    if not path.is_file():
        return None
    specification = importlib.util.spec_from_file_location("generate_lusl_layouts", path)
    module = importlib.util.module_from_spec(specification)
    specification.loader.exec_module(module)
    return {module.output_path(owner).as_posix() for owner, _ in module.OWNERS}


def host_definitions(root: Path, head: str | None) -> dict[str, str]:
    """Map each LUDUS_* macro a C, C++ or Slang header defines to the first header defining it."""
    pattern = r"^[[:space:]]*#[[:space:]]*define[[:space:]]+LUDUS_[A-Z0-9_]+"
    pathspecs = [f"*{suffix}" for suffix in HOST_SUFFIXES]
    options = [] if head else ["--untracked"]
    trees = [head] if head else []
    grep = subprocess.run(
        ["git", "grep", "-I", *options, "-E", pattern, *trees, "--", *pathspecs],
        cwd=root, text=True, capture_output=True,
    )
    # git grep exits 1 when nothing matches.
    if grep.returncode not in (0, 1):
        raise subprocess.CalledProcessError(grep.returncode, grep.args, grep.stdout, grep.stderr)
    owners = {}
    for line in sorted(grep.stdout.splitlines()):
        if head:
            line = line.removeprefix(f"{head}:")
        name, _, text = line.partition(":")
        match = DEFINE.match(text)
        if match is not None:
            owners.setdefault(match[1], name)
    return owners


def check_layout_mirrors(root: Path, head: str | None = None) -> list[str]:
    """Report hand-written LUSL headers that copy a host macro, and unregistered generated views."""
    files = tree_files(root, head)
    outputs = generator_outputs(root)
    failures = []
    handwritten = []
    for name in sorted(files):
        if not name.endswith(".luslh"):
            continue
        source = read(root, name, head)
        first_line = source.partition("\n")[0]
        if not first_line.startswith(GENERATED_PREFIX):
            handwritten.append((name, source))
        elif LAYOUT_GENERATOR_NAME in first_line and outputs is not None and name not in outputs:
            failures.append(
                f"{name}:1: names {LAYOUT_GENERATOR_NAME} as its source but is not one of its OWNERS; "
                f"register the owner in {LAYOUT_GENERATOR} so the generated-source check compares it"
            )
    if not handwritten:
        return failures
    owners = host_definitions(root, head)
    for name, source in handwritten:
        for match in DEFINE.finditer(source):
            owner = owners.get(match[1])
            if owner is not None:
                line = source.count("\n", 0, match.start()) + 1
                failures.append(f"{name}:{line}: {match[1]} copies the macro {owner} defines; {GUIDANCE}")
    return failures
