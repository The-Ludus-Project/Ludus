"""The shared-shader gate: template render graphs do not copy each other's shader definitions.

Templates under `modules/graphics/renderer/render_graphs/` are starting points that users copy, so a
function, struct or enum that two packages define identically belongs to the engine (FoundationMath or
Renderer shaders, see docs/development/render-graph-scene-shaders.md#reuse-engine-shader-functions). The
gate reads every package's shader sources, strips comments and whitespace, and groups top-level
definitions with the same kind, name and body. Entry functions that a package manifest names are
exempt: every package needs its own. `config/render_graph_duplicates.json` lists the copies that remain;
the gate rejects any other group and any stale entry, so the list can only shrink.

This is a lexical check. It does not find a copy whose identifiers were renamed or whose body was
edited, and it does not judge whether a single-package helper should be shared; review does.
"""

from __future__ import annotations

import json
import re
import subprocess
from pathlib import Path, PurePosixPath

TEMPLATES = "modules/graphics/renderer/render_graphs"
CONFIGURATION = "config/render_graph_duplicates.json"
SHADER_SUFFIXES = (".slang", ".slangh", ".lusl", ".luslh")
MANIFEST_SUFFIXES = (".lushader.json", ".lushader.json.in")
GUIDANCE = (
    "move it to the engine (FoundationMath or Renderer shaders) and call it from each package; "
    "see docs/development/render-graph-scene-shaders.md#reuse-engine-shader-functions"
)
COMMENTS = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
TYPE_DEFINITION = re.compile(r"^\s*(?:\[[^\]]*\]\s*)*(struct|enum|interface)\s+(\w+)")
FUNCTION_NAME = re.compile(r"(\w+)\s*(?:<[^<>()]*>)?\s*\($")
ATTRIBUTES = re.compile(r"\[[^\]]*\]")


def tree_files(root: Path, head: str | None) -> list[str]:
    """Template files of the PR head tree, or of the work tree including untracked files."""
    if head:
        command = ["git", "ls-tree", "-r", "--name-only", head, "--", TEMPLATES]
    else:
        command = ["git", "ls-files", "--cached", "--others", "--exclude-standard", "--", TEMPLATES]
    names = subprocess.run(
        command, cwd=root, text=True, capture_output=True, check=True
    ).stdout.splitlines()
    if head:
        return names
    return [name for name in names if (root / name).is_file()]


def read_text(root: Path, name: str, head: str | None) -> str | None:
    if head:
        shown = subprocess.run(
            ["git", "show", f"{head}:{name}"], cwd=root, text=True, capture_output=True
        )
        return shown.stdout if shown.returncode == 0 else None
    path = root / name
    return path.read_text(encoding="utf-8") if path.is_file() else None


def package_of(name: str) -> str:
    return PurePosixPath(name).relative_to(TEMPLATES).parts[0]


def entry_functions(manifest: str) -> set[str]:
    """Function names the manifest's programs and techniques bind; unparsable text binds none."""
    return set(re.findall(r'"function"\s*:\s*"(\w+)"', manifest))


def definitions(source: str) -> list[tuple[str, str, str]]:
    """Top-level (kind, name, normalized body) of every function, struct, enum and interface."""
    text = COMMENTS.sub("", source)
    found = []
    depth = 0
    start = 0
    for index, character in enumerate(text):
        if character == "{":
            if depth == 0:
                header = text[start:index]
                body_start = index
            depth += 1
        elif character == "}" and depth > 0:
            depth -= 1
            if depth == 0:
                header_text = " ".join(header.split())
                body = " ".join(text[body_start : index + 1].split())
                typed = TYPE_DEFINITION.match(header_text)
                if typed:
                    found.append((typed.group(1), typed.group(2), header_text + " " + body))
                else:
                    head, separator, _ = ATTRIBUTES.sub("", header_text).partition(")")
                    named = FUNCTION_NAME.search(head.split("(")[0] + "(") if separator else None
                    if named and "=" not in head.split("(")[0]:
                        found.append(("function", named.group(1), header_text + " " + body))
                start = index + 1
        elif character in ";" and depth == 0:
            start = index + 1
        elif character == "\n" and depth == 0 and text[start:index].lstrip().startswith("#"):
            start = index + 1
    return found


def find_duplicates(files: dict[str, str]) -> dict[tuple[str, str], list[str]]:
    """Map (kind, name) of each definition two or more packages repeat to those packages."""
    exempt: dict[str, set[str]] = {}
    for name, text in files.items():
        if name.endswith(MANIFEST_SUFFIXES):
            exempt.setdefault(package_of(name), set()).update(entry_functions(text))
    bodies: dict[tuple[str, str, str], set[str]] = {}
    for name, text in files.items():
        if not name.endswith(SHADER_SUFFIXES):
            continue
        package = package_of(name)
        for kind, identifier, body in definitions(text):
            if kind == "function" and identifier in exempt.get(package, set()):
                continue
            bodies.setdefault((kind, identifier, body), set()).add(package)
    groups: dict[tuple[str, str], list[str]] = {}
    for (kind, identifier, _), packages in bodies.items():
        if len(packages) < 2:
            continue
        # One name may have several copied bodies; report each package that shares any of them.
        merged = groups.setdefault((kind, identifier), [])
        merged.extend(package for package in packages if package not in merged)
    return {key: sorted(packages) for key, packages in groups.items()}


def baseline_findings(configuration: object) -> tuple[list[str], dict[tuple[str, str], list[str]]]:
    if not isinstance(configuration, dict) or not isinstance(configuration.get("duplicates"), list):
        return [f"{CONFIGURATION}: expected an object with a 'duplicates' list"], {}
    failures = []
    baseline = {}
    for index, entry in enumerate(configuration["duplicates"]):
        where = f"{CONFIGURATION}: duplicates[{index}]"
        if not isinstance(entry, dict) or not all(
            isinstance(entry.get(key), str) for key in ("kind", "name")
        ):
            failures.append(f"{where}: needs string 'kind' and 'name'")
            continue
        packages = entry.get("packages")
        if not isinstance(packages, list) or not all(isinstance(item, str) for item in packages):
            failures.append(f"{where}: 'packages' must be a list of package directories")
            continue
        key = (entry["kind"], entry["name"])
        if key in baseline:
            failures.append(f"{where}: {entry['kind']} {entry['name']} is listed twice")
        baseline[key] = sorted(packages)
    return failures, baseline


def check_duplicates(root: Path, head: str | None = None) -> list[str]:
    """Report copied template definitions that the baseline does not list, and stale entries."""
    text = read_text(root, CONFIGURATION, head)
    if text is None:
        return []
    try:
        configuration = json.loads(text)
    except json.JSONDecodeError as error:
        return [f"{CONFIGURATION}: invalid JSON: {error}"]
    failures, baseline = baseline_findings(configuration)
    if failures:
        return failures
    files = {}
    for name in tree_files(root, head):
        if name.endswith(SHADER_SUFFIXES + MANIFEST_SUFFIXES):
            source = read_text(root, name, head)
            if source is not None:
                files[name] = source
    duplicates = find_duplicates(files)
    for (kind, identifier), packages in sorted(duplicates.items()):
        listed = baseline.get((kind, identifier))
        if listed is None:
            failures.append(
                f"{TEMPLATES}: {kind} {identifier} is copied in {', '.join(packages)}; {GUIDANCE}"
            )
        elif set(packages) - set(listed):
            added = ", ".join(sorted(set(packages) - set(listed)))
            failures.append(
                f"{TEMPLATES}: {kind} {identifier} is copied into {added} beyond {CONFIGURATION}; {GUIDANCE}"
            )
        elif set(listed) - set(packages):
            failures.append(
                f"{CONFIGURATION}: {kind} {identifier} lists packages that no longer copy it; "
                f"set 'packages' to {packages}"
            )
    for kind, identifier in sorted(set(baseline) - set(duplicates)):
        failures.append(
            f"{CONFIGURATION}: {kind} {identifier} is no longer copied; remove the stale entry"
        )
    return failures


def write_baseline(root: Path) -> None:
    """Regenerate the baseline from the work tree; review the diff, which may only remove entries."""
    files = {}
    for name in tree_files(root, None):
        if name.endswith(SHADER_SUFFIXES + MANIFEST_SUFFIXES):
            files[name] = (root / name).read_text(encoding="utf-8")
    duplicates = find_duplicates(files)
    entries = [
        {"kind": kind, "name": identifier, "packages": packages}
        for (kind, identifier), packages in sorted(duplicates.items())
    ]
    document = {
        "$comment": [
            "Shader definitions that template render graphs still copy, checked by",
            "scripts/python/render_graph_duplicates.py through source_policy.py. The list may only shrink:",
            "move a definition to the engine and remove its entry in the same change",
            "(docs/development/render-graph-scene-shaders.md#reuse-engine-shader-functions).",
        ],
        "duplicates": entries,
    }
    (root / CONFIGURATION).write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    import sys

    repository = Path(__file__).resolve().parents[2]
    if sys.argv[1:] == ["--write-baseline"]:
        write_baseline(repository)
        raise SystemExit(0)
    problems = check_duplicates(repository)
    for problem in problems:
        print(problem)
    raise SystemExit(bool(problems))
