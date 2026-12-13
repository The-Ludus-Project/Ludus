"""Check that production targets build and link nothing from the World Demo sample.

ADR 0028 keeps World Demo a standalone sample: the Editor, supervised Play and
the engine reach it only through the optional LUDUS_EDITOR_WORLD_DEMO library
(docs/decisions/0028-hosted-world-presentation.md#world-demo-and-the-build-boundary).
This check reads a configured, and preferably built, Ninja tree and follows each
root target's transitive closure:

- CMake File API codemodel: build-order and link dependencies, each target's
  sources and include directories;
- compile_commands.json: every translation unit compiled for a closure target
  and its include flags;
- Ninja: every manifest input that rebuilding a root needs (`ninja -t inputs`,
  which covers custom commands such as resource compilation) and every header
  the compiler reported in its depfiles (`ninja -t deps`).

Any target, source, include directory or input under apps/world_demo fails the
check, naming the root, the offending target or translation unit and the input.
The sample's own targets stay configured as the positive control; they are only
outside the roots' closure.

The check is load-independent and needs no compiler. Before the first run in a
build tree it writes a File API query; configure the tree again to produce the
reply (`--configure` does so).
"""

import argparse
import functools
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FORBIDDEN_DIRECTORY = "apps/world_demo"
QUERY_CLIENT = "client-ludus-world-demo-closure"
TARGET_DIRECTORY = re.compile(r"CMakeFiles/([^/]+)\.dir/")
INCLUDE_FLAG = re.compile(r"^(?:-I|-isystem|-iquote|-idirafter|/I)(.*)$")
INCLUDE_FLAGS_WITH_VALUE = ("-I", "-isystem", "-iquote", "-idirafter", "/I")
# Production roots: the Editor and its Play acceptance tests, the hosted game, its provider and the renderer.
PRODUCTION_ROOTS = (
    "ludus_editor",
    "ludus_editor_application",
    "ludus_editor_tests",
    "ludus_game_host_app",
    "ludus_runtime_game_host",
    "ludus_world_provider",
    "ludus_graphics_renderer",
)
# Roots that link the optional sample library when LUDUS_EDITOR_WORLD_DEMO is ON.
OPTIONAL_SAMPLE_ROOTS = ("ludus_editor", "ludus_editor_tests")


class ClosureError(Exception):
    """The build tree cannot be checked; the message names the repair."""


def read_cache(build_root):
    """Returns the CMake cache entries of a configured tree."""
    cache = build_root / "CMakeCache.txt"
    if cache.is_file() is False:
        raise ClosureError(f"{cache} is missing; configure the build tree first")
    entries = {}
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        match = re.match(r"^([A-Za-z0-9_.+-]+):[A-Z]+=(.*)$", line)
        if match is not None:
            entries[match.group(1)] = match.group(2)
    return entries


def is_on(value):
    """CMake's truth test for a cache value."""
    return value.upper() in ("1", "ON", "YES", "TRUE", "Y") or (value.isdigit() and int(value) != 0)


def write_query(build_root):
    """Requests a codemodel-v2 reply at the next configure."""
    query = build_root / ".cmake" / "api" / "v1" / "query" / QUERY_CLIENT
    query.mkdir(parents=True, exist_ok=True)
    (query / "codemodel-v2").touch()


def find_codemodel(build_root):
    """Returns the newest codemodel-v2 reply, or None."""
    reply = build_root / ".cmake" / "api" / "v1" / "reply"
    indices = sorted(reply.glob("index-*.json"))
    if not indices:
        return None
    index = json.loads(indices[-1].read_text(encoding="utf-8"))
    responses = index.get("reply", {}).get(QUERY_CLIENT, {})
    codemodel = responses.get("codemodel-v2")
    if not isinstance(codemodel, dict) or "jsonFile" not in codemodel:
        return None
    return reply / codemodel["jsonFile"]


def load_targets(codemodel_path):
    """Returns {name: target JSON} for the first configuration of a codemodel reply."""
    codemodel = json.loads(codemodel_path.read_text(encoding="utf-8"))
    configuration = codemodel["configurations"][0]
    targets = {}
    for entry in configuration["targets"]:
        target = json.loads((codemodel_path.parent / entry["jsonFile"]).read_text(encoding="utf-8"))
        targets[target["name"]] = target
    return configuration.get("name", ""), targets


@functools.lru_cache(maxsize=None)
def name_path(path, source_root, build_root):
    """Names a path relative to the checkout, the build tree (<build>/...), or absolutely.

    Depfiles repeat the same headers for every object, so names are cached and
    lexically normalized; symbolic links are resolved only for paths outside both roots.
    """
    absolute = os.path.normpath(os.path.join(build_root, path))
    for candidate in (absolute, os.path.realpath(absolute)):
        if candidate == build_root or candidate.startswith(build_root + os.sep):
            return "<build>/" + Path(os.path.relpath(candidate, build_root)).as_posix()
        if candidate == source_root or candidate.startswith(source_root + os.sep):
            return Path(os.path.relpath(candidate, source_root)).as_posix()
    return Path(os.path.realpath(absolute)).as_posix()


def relative(path, source_root, build_root):
    """name_path for Path or string arguments."""
    return name_path(str(path), str(source_root), str(build_root))


def is_forbidden(name):
    """Whether a checkout-relative path is inside the World Demo sample."""
    return name == FORBIDDEN_DIRECTORY or name.startswith(FORBIDDEN_DIRECTORY + "/")


def resolve_closure(targets, roots):
    """Follows build-order and link dependencies from each root.

    Returns ({target: shortest dependency chain from a root}, [(dependent, dependency)]).
    """
    by_id = {target["id"]: name for name, target in targets.items()}
    chains = {}
    edges = set()
    pending = []
    for root in roots:
        chains[root] = [root]
        pending.append(root)
    while pending:
        name = pending.pop(0)
        for dependency in targets[name].get("dependencies", []):
            dependency_name = by_id.get(dependency["id"])
            if dependency_name is None:
                continue
            edges.add((name, dependency_name))
            if dependency_name not in chains:
                chains[dependency_name] = chains[name] + [dependency_name]
                pending.append(dependency_name)
    return chains, sorted(edges)


def check_codemodel(targets, chains, source_root, build_root):
    """Finds closure targets defined in, compiling or including from the sample."""
    violations = []
    for name, chain in sorted(chains.items()):
        target = targets[name]
        directory = target.get("paths", {}).get("source", "")
        if is_forbidden(directory):
            violations.append({"kind": "target", "target": name, "input": directory, "chain": chain})
        for source in target.get("sources", []):
            path = relative(source_root / source["path"], source_root, build_root)
            if is_forbidden(path):
                violations.append({"kind": "source", "target": name, "input": path, "chain": chain})
        for group in target.get("compileGroups", []):
            for include in group.get("includes", []):
                path = relative(include["path"], source_root, build_root)
                if is_forbidden(path):
                    violations.append({"kind": "include-directory", "target": name, "input": path, "chain": chain})
    return violations


def object_target(entry):
    """The CMake target that owns a compile_commands.json entry's object file."""
    output = entry.get("output", "")
    if not output:
        arguments = entry.get("arguments") or entry.get("command", "").split()
        if "-o" in arguments and arguments.index("-o") + 1 < len(arguments):
            output = arguments[arguments.index("-o") + 1]
    match = TARGET_DIRECTORY.search(output)
    return match.group(1) if match is not None else None


def include_paths(entry):
    """The include directories a compile command names."""
    arguments = entry.get("arguments") or entry.get("command", "").split()
    paths = []
    for index, argument in enumerate(arguments):
        if argument in INCLUDE_FLAGS_WITH_VALUE and index + 1 < len(arguments):
            paths.append(arguments[index + 1])
            continue
        match = INCLUDE_FLAG.match(argument)
        if match is not None and match.group(1):
            paths.append(match.group(1))
    return paths


def check_compile_database(build_root, chains, source_root):
    """Finds closure translation units that are sample sources or search sample directories."""
    database = build_root / "compile_commands.json"
    if database.is_file() is False:
        raise ClosureError(f"{database} is missing; configure with CMAKE_EXPORT_COMPILE_COMMANDS=ON")
    violations = []
    units = 0
    for entry in json.loads(database.read_text(encoding="utf-8")):
        target = object_target(entry)
        if target not in chains:
            continue
        units += 1
        directory = Path(entry.get("directory", build_root))
        unit = relative(directory / entry["file"], source_root, build_root)
        if is_forbidden(unit):
            violations.append({"kind": "compile-input", "target": target, "translation_unit": unit, "input": unit,
                               "chain": chains[target]})
        for include in include_paths(entry):
            path = relative(directory / include, source_root, build_root)
            if is_forbidden(path):
                violations.append({"kind": "include-flag", "target": target, "translation_unit": unit,
                                   "input": path, "chain": chains[target]})
    return units, violations


def run_ninja(ninja, build_root, arguments):
    """Runs a Ninja tool in the build tree and returns its standard output."""
    result = subprocess.run([ninja, "-C", str(build_root), *arguments], capture_output=True, text=True,
                            check=False)
    if result.returncode != 0:
        raise ClosureError(f"ninja {' '.join(arguments)} failed: {result.stderr.strip()}")
    return result.stdout


def parse_deps(text):
    """Parses `ninja -t deps` into {object path: [recorded inputs]}."""
    records = {}
    current = None
    for line in text.splitlines():
        if line and line[0].isspace() is False and ": #deps" in line:
            current = line.split(": #deps", 1)[0]
            records[current] = []
        elif line.strip() and current is not None:
            records[current].append(line.strip())
        elif line.strip() == "":
            current = None
    return records


def check_ninja(ninja, build_root, roots, chains, source_root):
    """Finds sample files among the roots' manifest inputs and their objects' depfile inputs."""
    violations = []
    inputs = 0
    for root in roots:
        for line in run_ninja(ninja, build_root, ["-t", "inputs", root]).splitlines():
            if not line.strip():
                continue
            inputs += 1
            path = relative(line.strip(), source_root, build_root)
            if is_forbidden(path):
                violations.append({"kind": "ninja-input", "target": root, "input": path, "chain": [root]})
    objects = 0
    objects_with_deps = 0
    for output, recorded in sorted(parse_deps(run_ninja(ninja, build_root, ["-t", "deps"])).items()):
        match = TARGET_DIRECTORY.search(output)
        if match is None or match.group(1) not in chains:
            continue
        objects += 1
        if recorded:
            objects_with_deps += 1
        for dependency in recorded:
            path = relative(dependency, source_root, build_root)
            if is_forbidden(path):
                violations.append({"kind": "depfile", "target": match.group(1), "translation_unit": output,
                                   "input": path, "chain": chains[match.group(1)]})
    return {"manifest_inputs": inputs, "depfile_objects": objects, "depfile_objects_with_inputs": objects_with_deps}, \
        violations


def select_roots(requested, targets, cache):
    """Returns (roots, notes): the requested roots, or the configured production roots."""
    notes = []
    if requested:
        missing = [root for root in requested if root not in targets]
        if missing:
            raise ClosureError(f"root targets are not configured: {', '.join(missing)}")
        return list(requested), notes
    roots = []
    is_sample_linked = is_on(cache.get("LUDUS_EDITOR_WORLD_DEMO", "OFF"))
    for root in PRODUCTION_ROOTS:
        if root not in targets:
            notes.append(f"{root} is not configured in this tree")
        elif is_sample_linked and root in OPTIONAL_SAMPLE_ROOTS:
            notes.append(f"{root} links the optional World Demo library (LUDUS_EDITOR_WORLD_DEMO=ON); "
                         "configure with it OFF to check this root")
        else:
            roots.append(root)
    if not roots:
        raise ClosureError("no production root target is configured")
    return roots, notes


def check(build_root, source_root, requested_roots, ninja, should_require_depfiles):
    """Runs every check and returns the report."""
    cache = read_cache(build_root)
    write_query(build_root)
    codemodel = find_codemodel(build_root)
    if codemodel is None:
        raise ClosureError(f"no CMake File API codemodel reply in {build_root}; the query is written now, configure "
                           "the tree again (or pass --configure) and retry")
    configuration, targets = load_targets(codemodel)
    roots, notes = select_roots(requested_roots, targets, cache)
    chains, edges = resolve_closure(targets, roots)
    violations = check_codemodel(targets, chains, source_root, build_root)
    units, compile_violations = check_compile_database(build_root, chains, source_root)
    violations += compile_violations
    ninja_counts = {}
    if ninja is not None:
        ninja_counts, ninja_violations = check_ninja(ninja, build_root, roots, chains, source_root)
        violations += ninja_violations
        if should_require_depfiles and ninja_counts["depfile_objects_with_inputs"] == 0:
            violations.append({"kind": "missing-depfiles", "target": ", ".join(roots), "input": "build the roots first",
                               "chain": []})
    return {
        "build_directory": str(build_root),
        "configuration": configuration,
        "generator": cache.get("CMAKE_GENERATOR", ""),
        "world_demo_library": cache.get("LUDUS_EDITOR_WORLD_DEMO", "<unset>"),
        "forbidden": FORBIDDEN_DIRECTORY,
        "roots": roots,
        "notes": notes,
        "closure_targets": sorted(chains),
        "edges": [list(edge) for edge in edges],
        "inspected": {"targets": len(chains), "translation_units": units, **ninja_counts},
        "violations": violations,
    }


def format_violation(violation):
    """One line naming the offending target or translation unit and the input."""
    where = violation.get("translation_unit") or violation["target"]
    chain = " -> ".join(violation["chain"])
    via = f" (via {chain})" if len(violation["chain"]) > 1 else ""
    return f"{violation['kind']}: {violation['target']}: {where} uses {violation['input']}{via}"


def format_summary(report):
    """The console summary."""
    inspected = report["inspected"]
    lines = [f"World Demo closure: {len(report['roots'])} roots, {inspected['targets']} targets, "
             f"{inspected['translation_units']} translation units"]
    if "manifest_inputs" in inspected:
        lines[0] += (f", {inspected['manifest_inputs']} Ninja inputs, {inspected['depfile_objects_with_inputs']}/"
                     f"{inspected['depfile_objects']} objects with depfile inputs")
    lines.append(f"Roots: {', '.join(report['roots'])} (LUDUS_EDITOR_WORLD_DEMO={report['world_demo_library']})")
    lines.extend(f"Note: {note}" for note in report["notes"])
    lines.extend(format_violation(violation) for violation in report["violations"])
    lines.append("World Demo closure: " + ("FAILED" if report["violations"] else "OK"))
    return "\n".join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build_directory", type=Path, help="configured Ninja build tree")
    parser.add_argument("--root", action="append", default=[], help="root target (default: production roots)")
    parser.add_argument("--source-root", type=Path, default=ROOT)
    parser.add_argument("--configure", action="store_true", help="configure the tree again when the reply is missing")
    parser.add_argument("--no-ninja", action="store_true", help="skip Ninja inputs and depfiles (configure-only tree)")
    parser.add_argument("--require-depfiles", action="store_true",
                        help="fail unless the roots' objects have depfile inputs (the tree was built)")
    parser.add_argument("--report", type=Path, help="write the report as JSON")
    parser.add_argument("--summary", type=Path, help="append the summary as Markdown (for example $GITHUB_STEP_SUMMARY)")
    arguments = parser.parse_args(argv)
    build_root = arguments.build_directory.resolve()
    source_root = arguments.source_root.resolve()
    try:
        cache = read_cache(build_root)
        write_query(build_root)
        if arguments.configure and find_codemodel(build_root) is None:
            subprocess.run([cache.get("CMAKE_COMMAND", "cmake"), str(build_root)], check=True,
                           stdout=subprocess.DEVNULL)
        ninja = None if arguments.no_ninja else cache.get("CMAKE_MAKE_PROGRAM")
        if ninja is not None and Path(ninja).name.startswith("ninja") is False:
            raise ClosureError(f"{ninja} is not Ninja; pass --no-ninja for other generators")
        report = check(build_root, source_root, arguments.root, ninja, arguments.require_depfiles)
    except (ClosureError, subprocess.CalledProcessError, OSError, ValueError, KeyError) as error:
        print(f"World Demo closure: cannot check {build_root}: {error}", file=sys.stderr)
        return 2
    summary = format_summary(report)
    print(summary)
    if arguments.report is not None:
        arguments.report.parent.mkdir(parents=True, exist_ok=True)
        arguments.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if arguments.summary is not None:
        with arguments.summary.open("a", encoding="utf-8") as summary_file:
            summary_file.write("### World Demo closure\n\n```text\n" + summary + "\n```\n")
    return 1 if report["violations"] else 0


if __name__ == "__main__":
    sys.exit(main())
