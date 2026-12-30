"""Prepare the saved built-in Raster start for native Release packaging."""
from __future__ import annotations

import os
import plistlib
import re
import shutil
import sys
from dataclasses import dataclass
from functools import partial
from pathlib import Path

from . import behavior_cook, world_graph_tools
from .behavior_workspace import MAX_WORLD_PROBE_BYTES, arguments, cooked_package, has_world_bindings, load
from .package_verify import file_digest
from .release_model import DIGEST, ReleaseProfile, canonical, fail, fields, json_bytes, sha256

PROFILE = "macos-world-release"
SDK_FEATURE = "PlayableWorldRaster"
APP = "Ludus World.app"
EXECUTABLE = "ludus_first_person_player"
ENTRY_POINT = f"{APP}/Contents/MacOS/{EXECUTABLE}"
SNAPSHOT = f"{APP}/Contents/Resources/world.luplay"
SPAWN = f"{APP}/Contents/Resources/spawn.txt"
# WB5: a project with ludus.rendering.json ships the Starting World's bound choice beside the World. The player
# admits it against the table in place (apps/first_person_player/player_graph_selection.cpp).
BOUND_GRAPHS = f"{APP}/Contents/Resources/bound-graphs"
BOUND_GRAPH_FEATURE = "PlayableWorldBoundGraphs"
RENDER_LOGIC_FEATURE = "PlayableWorldRenderLogic"
BOUND_GRAPH_PROFILE = "metal"
FRAMEWORKS = f"{APP}/Contents/Frameworks"
# The player's install names the SDK runtime libraries it loads (apps/first_person_player/CMakeLists.txt).
PLAYER_RUNTIME = f"{EXECUTABLE}.runtime.json"
MAX_PLAYER_RUNTIME_BYTES = 16 * 1024
MAX_PLAYER_FRAMEWORKS = 32
START_FILE = "ludus.start.json"
MAX_PLAY_START_BYTES = 16 * 1024
MAX_WORLD_PATH_BYTES = 4096
MAX_SPAWN_BYTES = 128
MAX_SNAPSHOT_HEADER_BYTES = 8 * 1024 * 1024
# The same namespace as a project's own native release target (release_template.py).
IDENTIFIER_NAMESPACE = "org.ludus.game"
IDENTIFIER_DIGEST_CHARACTERS = 8


def profile_for_host() -> tuple[ReleaseProfile, str]:
    from .native import target_for_profile

    if sys.platform != "darwin":
        fail("Package the built-in Raster World on a macOS host.", "UnsupportedReleaseTarget")
    preset = "macos-clang-release"
    platform = "macos-arm64" if target_for_profile(preset) == "arm64-apple-darwin" else "macos-x64"
    profile = ReleaseProfile(platform, "release", EXECUTABLE, "", ENTRY_POINT, preset)
    return profile, sha256(canonical({"profile": PROFILE, "targetPlatform": platform, "schemaVersion": 1}))


def bundle_identifier(name: str) -> str:
    """Return the macOS bundle identifier for the project called name.

    macOS keeps an app's preferences under this identifier, so two games must not share one. It accepts ASCII
    letters, digits, hyphens and periods and ignores case. A name that needs any change to fit carries a
    digest of the original, which keeps "Room 1" and "Room-1" apart.
    """
    readable = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")
    if readable != name:
        digest = sha256(name.encode("utf-8"))[:IDENTIFIER_DIGEST_CHARACTERS]
        readable = f"{readable}-{digest}" if readable else f"game-{digest}"
    return f"{IDENTIFIER_NAMESPACE}.{readable}"


def application_info(name: str) -> dict[str, str]:
    """Return the packaged app's Info.plist, which presents the project rather than Ludus."""
    return {
        "CFBundleName": name,
        "CFBundleDisplayName": name,
        "CFBundleExecutable": EXECUTABLE,
        "CFBundleIdentifier": bundle_identifier(name),
        "CFBundlePackageType": "APPL",
        "LSMinimumSystemVersion": "14.0",
    }


def _require_regular(root: Path, relative: str, recovery: str) -> Path:
    path = root / relative
    if not path.is_file() or path.resolve() != path:
        fail(f"Cannot read {relative}. {recovery}", "InvalidRelease")
    return path


def _world_path(world: str) -> str:
    if (not isinstance(world, str) or len(world.encode("utf-8")) > MAX_WORLD_PATH_BYTES
            or not world.endswith(".world.json") or world == ".world.json" or "\\" in world or ":" in world
            or any(part in ("", ".", "..") for part in world.split("/"))
            or any(not character.isprintable() for character in world)):
        fail("Choose a project-relative .world.json file in Play Settings.")
    return world


@dataclass(frozen=True)
class SavedStart:
    relative_world: str
    spawn: str
    settings_digest: str
    world_digest: str


def read_start(root: Path) -> SavedStart:
    path = _require_regular(root, START_FILE, "Save a Starting World and spawn in Play Settings.")
    with path.open("rb") as handle:
        raw = handle.read(MAX_PLAY_START_BYTES + 1)
    settings = json_bytes(raw, START_FILE, maximum=MAX_PLAY_START_BYTES)
    fields(settings, {"version", "world", "controller", "spawn", "renderer"}, set(), START_FILE)
    if (type(settings["version"]) is not int or settings["version"] != 1
            or settings["controller"] != "firstPerson" or settings["renderer"] != "raster"):
        fail("Choose a first-person Raster World in Play Settings before packaging.")
    world = _world_path(settings["world"])
    spawn = settings["spawn"]
    if (not isinstance(spawn, str) or not spawn
            or len(spawn.encode("utf-8")) > MAX_SPAWN_BYTES
            or any(character.isspace() or not character.isprintable() for character in spawn)):
        fail("Choose a saved Starting World and First Person Player spawn in Play Settings.")
    world_path = _require_regular(root, world, "Restore the World file or select another Starting World in Play Settings.")
    if world_path.stat().st_size > MAX_WORLD_PROBE_BYTES:
        fail(f"{world} is too large to prepare. Save a World within the Editor's document limits.")
    return SavedStart(world, spawn, sha256(raw), file_digest(world_path))


def _prepared_header(snapshot: Path, *, world: str, spawn: str) -> dict:
    with snapshot.open("rb") as handle:
        line = handle.readline(MAX_SNAPSHOT_HEADER_BYTES + 2)
    if not line.endswith(b"\n"):
        fail("The prepared World does not have a bounded manifest.", "InvalidPackage")
    header = json_bytes(line[:-1], "prepared World manifest", maximum=MAX_SNAPSHOT_HEADER_BYTES)
    if header.get("source") != world or header.get("renderer") != "raster":
        fail("The prepared World does not match the saved Raster start.", "InvalidPackage")
    entities = header.get("entities")
    if not isinstance(entities, list) or not any(
            isinstance(entity, dict) and entity.get("id") == spawn and isinstance(entity.get("spawn"), dict)
            for entity in entities):
        fail(f"Spawn {spawn!r} is missing from {world}. Choose a First Person Player in Play Settings.")
    return header


def verify_start_record(root: Path, record: dict, inventory: list[dict]) -> None:
    fields(record, {"source", "spawn", "startSha256", "worldSha256", "snapshotSha256", "behavior"}, {"graph"},
           "World package metadata")
    world = _world_path(record["source"])
    spawn = record["spawn"]
    if (not isinstance(spawn, str) or not spawn
            or len(spawn.encode("utf-8")) > MAX_SPAWN_BYTES or type(record["behavior"]) is not bool
            or any(not isinstance(record[key], str) or not DIGEST.fullmatch(record[key])
                   for key in ("startSha256", "worldSha256", "snapshotSha256"))):
        fail("invalid saved World package identity", "InvalidPackage")
    digests = {entry["path"]: entry["sha256"] for entry in inventory}
    spawn_digest = sha256(spawn.encode("utf-8"))
    if digests.get(SNAPSHOT) != record["snapshotSha256"] or digests.get(SPAWN) != spawn_digest:
        fail("packaged World or spawn differs from the recorded start", "InvalidPackage")
    header = _prepared_header(root / SNAPSHOT, world=world, spawn=spawn)
    if (header.get("behaviorPackage") is not None) != record["behavior"]:
        fail("packaged Behavior data differs from the recorded World", "InvalidPackage")
    _verify_bound_graph(root, world, record.get("graph"), digests)


def _verify_bound_graph(root: Path, world: str, graph, digests: dict[str, str]) -> None:
    """The packaged bound graph is the recorded single choice, and nothing else ships under bound-graphs."""
    from . import render_graph_binding_cook as bound
    from .errors import ToolingError

    shipped = {path for path in digests if path.startswith(f"{BOUND_GRAPHS}/")}
    if graph is None:
        if shipped:
            fail("bound graph files are packaged without a recorded World graph", "InvalidPackage")
        return
    fields(graph, {"graph", "configuration", "binding", "table"}, {"tools"}, "World graph metadata")
    # Older packages predate the portable tool record.
    if "tools" in graph:
        world_graph_tools.verify_record(graph["tools"])
    if (not isinstance(graph["graph"], str) or not isinstance(graph["configuration"], str)
            or not isinstance(graph["table"], str) or not DIGEST.fullmatch(graph["table"])
            or not (graph["binding"] == "legacy"
                    or isinstance(graph["binding"], str) and DIGEST.fullmatch(graph["binding"]))):
        fail("invalid World graph metadata", "InvalidPackage")
    try:
        manifest = bound.verify_package(root / BOUND_GRAPHS, expected_identity=graph["table"])
        selection = bound.select_choice(manifest, "world", world)
    except ToolingError as error:
        fail(f"packaged bound graph is invalid: {error.message}", "InvalidPackage")
    binding = manifest["binding"]
    revision = binding["sha256"] if binding["source"] == "file" else "legacy"
    expected = {f"{BOUND_GRAPHS}/{bound.MANIFEST}"} | {f"{BOUND_GRAPHS}/{item['path']}" for item in manifest["payloads"]}
    if manifest.get("flavor", "shipping") != "shipping":
        fail("packaged render scripts were cooked for development. Package the World again", "InvalidPackage")
    if (manifest["scope"] != "choice" or manifest["profile"] != BOUND_GRAPH_PROFILE or revision != graph["binding"]
            or (selection["graph"], selection["configuration"]) != (graph["graph"], graph["configuration"])
            or selection["artifact"] is None or shipped != expected):
        fail("packaged bound graph differs from the recorded World graph", "InvalidPackage")


def package_bound_graph(*, root: Path, start: SavedStart, payload: Path, scratch: Path, features,
                        tool_resolver=None, root_compiler=None, script_compiler=None,
                        track_scripts=None) -> dict | None:
    """Cook the Starting World's default bound graph into the app, or None to play Engine Raster.

    A project without ludus.rendering.json, or whose Starting World defaults to Engine Raster, ships no
    table, as before bindings existed. Otherwise the one admitted choice is cooked for Metal and copied
    flat into Resources/bound-graphs. An SDK whose player cannot read the table is refused before cooking,
    so the package never silently substitutes Engine Raster for the bound graph.
    """
    from . import render_graph_binding_cook as bound
    from . import render_graph_bindings as bindings
    from .errors import ToolingError

    if not (root / bindings.FILE_NAME).is_file():
        return None
    world = start.relative_world
    try:
        resolved = bindings.resolve(root, "world", world)
    except ToolingError as error:
        fail(f"{world} cannot start with its bound render graph: {error.message} Open World > Render Graphs to "
             "repair the binding, then package again.", "GraphUnavailable")
    if resolved["graph"] == bindings.RASTER:
        return None
    if BOUND_GRAPH_FEATURE not in features:
        fail(f"{world} draws with {resolved['graph']}#{resolved['configuration']}, but the selected macOS Release "
             "SDK's player only draws Engine Raster. Select an SDK with PlayableWorldBoundGraphs, or bind Engine "
             "Raster as the Starting World's default.", "SdkIncompatible")
    output = scratch / "bound-graphs"
    if root_compiler is None:
        root_compiler = partial(bound.compile_root, runtime_profile=BOUND_GRAPH_PROFILE)
    try:
        result = bound.cook(project=root, output=output, worlds=(world,), graph=resolved["graph"],
                            configuration=resolved["configuration"], profile=BOUND_GRAPH_PROFILE,
                            tool_resolver=tool_resolver, root_compiler=root_compiler, is_shipping=True,
                            script_compiler=script_compiler)
    except ToolingError as error:
        fail(f"Could not cook {resolved['graph']}#{resolved['configuration']} for {world}: {error.message}",
             "GraphUnavailable")
    if result["logic"]:
        manifest = bound.verify_package(Path(result["package"]))
        if track_scripts:
            track_scripts(manifest)
        if RENDER_LOGIC_FEATURE not in features:
            fail(f"{world} runs project render scripts, but the selected macOS Release SDK's player cannot. Select an "
                 f"SDK with {RENDER_LOGIC_FEATURE}, or set the scripts to Development.", "SdkIncompatible")
        if any(record["registry"] is not None for record in manifest["logic"].values()):
            fail(f"{world} needs C++ render callbacks, and the SDK's prebuilt player contains none. Write the required "
                 "callbacks in Luau, set them to Development, or ship a player built from source with "
                 "LUDUS_PLAYER_CALLBACKS_PROJECT.", "SdkIncompatible")
    shutil.copytree(result["package"], payload / BOUND_GRAPHS)
    binding = result["binding"]
    return {"graph": resolved["graph"], "configuration": resolved["configuration"],
            "binding": binding["sha256"] if binding["source"] == "file" else "legacy", "table": result["identity"]}


def copy_player_frameworks(prefix: Path, payload: Path, runner, env) -> list[str]:
    """Copy the SDK runtime libraries the player names into the app's Frameworks.

    Each copy also searches its own directory, so its package-relative @rpath dependencies resolve
    beside it. An SDK whose player names no libraries, or predates the record, copies nothing.
    """
    record = prefix / "share/Ludus/players" / PLAYER_RUNTIME
    if not record.exists():
        return []
    if not record.is_file() or record.is_symlink():
        fail(f"Cannot read the player's runtime record {PLAYER_RUNTIME}. Reinstall the matching macOS Release SDK.",
             "MissingTools")
    with record.open("rb") as handle:
        raw = handle.read(MAX_PLAYER_RUNTIME_BYTES + 1)
    runtime = json_bytes(raw, PLAYER_RUNTIME, maximum=MAX_PLAYER_RUNTIME_BYTES)
    fields(runtime, {"schemaVersion", "frameworks"}, set(), PLAYER_RUNTIME)
    names = runtime["frameworks"]
    if (type(runtime["schemaVersion"]) is not int or runtime["schemaVersion"] != 1 or not isinstance(names, list)
            or len(names) > MAX_PLAYER_FRAMEWORKS
            or any(not isinstance(name, str) or not name.endswith(".dylib") or "/" in name or name.startswith(".")
                   for name in names)):
        fail(f"The player's runtime record {PLAYER_RUNTIME} is invalid. Reinstall the matching macOS Release SDK.",
             "MissingTools")
    if not names:
        return []
    destination = payload / FRAMEWORKS
    destination.mkdir(parents=True)
    for name in names:
        source = prefix / "lib" / name
        if not source.is_file():
            fail(f"The selected SDK is missing {name}, which its Raster player loads. "
                 "Reinstall the matching macOS Release SDK.", "MissingTools")
        copy = destination / name
        shutil.copyfile(source, copy)
        copy.chmod(0o755)
        if runner(["/usr/bin/install_name_tool", "-add_rpath", "@loader_path", str(copy)], cwd=payload, env=env) != 0:
            fail(f"Cannot prepare {name} for the app. Check that the Xcode command-line tools are installed.",
                 "BuildFailed")
    return names


def prepare_payload(*, editor: Path | None, root: Path, resolution, graph_tools,
                    start: SavedStart, payload: Path, scratch: Path, name: str, runner, env) -> tuple[Path, dict]:
    if editor is None or not editor.is_absolute() or not editor.is_file() or not os.access(editor, os.X_OK):
        fail("Open Release in an installed Ludus Editor, or pass its absolute executable path with --editor.", "MissingTools")
    if SDK_FEATURE not in resolution.identity.features:
        fail("The selected Release SDK has no built-in Raster World player. Select one that includes it, or run 'ludus "
             "project repair <project> --tools <Ludus checkout> --profile macos-clang-release' to prepare one.",
             "SdkIncompatible")
    share = resolution.prefix / "share/Ludus"
    player = share / "players" / EXECUTABLE
    if not player.is_file() or not os.access(player, os.X_OK):
        fail("The selected SDK is missing the Raster player. Reinstall the matching macOS Release SDK.", "MissingTools")
    graph = package_bound_graph(root=root, start=start, payload=payload, scratch=scratch,
                                features=resolution.identity.features, tool_resolver=graph_tools,
                                script_compiler=graph_tools.script_compiler, track_scripts=graph_tools.track_scripts)
    resources = (payload / SNAPSHOT).parent
    resources.mkdir(parents=True, exist_ok=True)
    snapshot = payload / SNAPSHOT
    prepare = [str(editor), "--prepare-world", str(root), start.relative_world, "raster", str(snapshot)]
    needs_behavior = has_world_bindings(root, start.relative_world)
    if needs_behavior:
        if "Behavior" not in resolution.identity.features:
            fail("Select a macOS Release SDK with the optional Behavior provider to package this World.", "SdkIncompatible")
        try:
            metadata = load(root)
            schema = behavior_cook.contract(metadata["contract"])
            programs = behavior_cook.package(metadata["package"])
            cook_args = arguments(root, scratch, resolution.prefix)
            action = [sys.executable, str(share / "behavior/behavior_cook.py"), *cook_args]
            if runner(action, cwd=root, env=env) != 0:
                fail("The project's Luau scripts did not cook. Fix the Scripts diagnostics and retry.", "BuildFailed")
            package = cooked_package(scratch / metadata["name"])
            if (load(root) != metadata or behavior_cook.contract(metadata["contract"]) != schema
                    or behavior_cook.package(metadata["package"]) != programs):
                fail("The Behavior inputs changed during cooking. Save and package again.", "Conflict")
            prepare.append(str(package))
        except (OSError, ValueError) as exc:
            fail(str(exc))
    if runner(prepare, cwd=root, env=env) != 0:
        fail("The saved World could not be prepared. Check the World preparation diagnostic and retry.", "BuildFailed")
    header = _prepared_header(snapshot, world=start.relative_world, spawn=start.spawn)
    if (header.get("behaviorPackage") is not None) != needs_behavior:
        fail("The prepared World does not match the saved project's Behavior inputs.", "InvalidPackage")
    entry = payload / ENTRY_POINT
    entry.parent.mkdir(parents=True)
    shutil.copy2(player, entry)
    copy_player_frameworks(resolution.prefix, payload, runner, env)
    (payload / SPAWN).write_bytes(start.spawn.encode("utf-8"))
    (payload / APP / "Contents/Info.plist").write_bytes(plistlib.dumps(application_info(name)))
    shutil.copytree(share / "licenses", payload / "licenses/Ludus")
    notice = root / "NOTICE.txt"
    if notice.is_file() and notice.resolve() == notice and notice.stat().st_size != 0:
        shutil.copyfile(notice, payload / "NOTICE.txt")
    else:
        (payload / "NOTICE.txt").write_text("Built with Ludus. See licenses/Ludus for engine and third-party notices.\n",
                                             encoding="utf-8")
    record = {"source": start.relative_world, "spawn": start.spawn, "startSha256": start.settings_digest,
              "worldSha256": start.world_digest, "snapshotSha256": file_digest(snapshot), "behavior": needs_behavior}
    if graph is not None:
        record["graph"] = {**graph, "tools": graph_tools.record}
    return player, record
