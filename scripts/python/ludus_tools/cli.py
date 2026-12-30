"""The installed ``ludus`` CLI: SDK and project commands (P07).

This is one client of the shared backend; the Editor is the other. The CLI works
without Qt or a Ludus checkout. No command string is ever passed through a shell.
Human output uses stable exit statuses; ``--json`` emits a versioned structured
result for scripting (the Editor does not parse human text — it uses the private
streaming protocol in editor_tool.py).

Commands:

    ludus tools install-butler <destination>
    ludus capture run [--tool metal|external] <destination> <executable> [<argument>...]
    ludus capture pack <manifest> <destination> [--evidence <producer.json>]
    ludus capture verify <bundle>
    ludus sdk list
    ludus sdk install --archive <sdk-archive> [--repair] [--store <dir>]
    ludus sdk remove --digest <sha256> [--force]
    ludus sdk prune [--apply] [--force]
    ludus project create <destination> --name <name> --template minimal|first-person
                         (--engine <release> | --sdk <prefix>)
                         [--platform <platform>]... [--ci github --tools-ref <commit>]
    ludus project configure <project> [--profile <preset>] [--sdk <prefix>]
    ludus project build     <project> [--profile <preset>] [--sdk <prefix>]
    ludus project run       <project> [--profile <preset>] [--sdk <prefix>]
    ludus project check     <project> --tools <checkout> [--profile <preset>]
    ludus project repair    <project> --tools <checkout> [--profile <preset>]
    ludus project update    <project> --tools <checkout> [--profile <preset>]
                                       [--sdk <prefix>] [--web-sdk <prefix> | --no-web]
    ludus project engine    <project> (--sdk <prefix> | --clear-override)
                                       [--profile <preset>]
    ludus project engine    <project> --status --tools <checkout> [--profile <preset>]
    ludus project engine    <project> --list   --tools <checkout> [--profile <preset>]
    ludus project migrate   <project> --engine <release>
    ludus project ci init   <project> --tools-ref <commit> [--platform <platform>]...
    ludus project ci pin    <project> --tools-ref <commit> [--refresh] [--offline]
    ludus project platforms <project> [--add <platform>]... [--remove <platform>]...
"""

from __future__ import annotations

import argparse
import contextlib
import json as _json
import sys
import os
from pathlib import Path
from typing import Optional

from . import __version__, create
from .target_platforms import PLATFORMS
from .templates import available_templates
from .errors import (
    EXIT_CANCELLED,
    EXIT_FAILED,
    EXIT_OK,
    EXIT_UNAVAILABLE,
    EXIT_USAGE,
    INSTALL_CANCELLED,
    SDK_NOT_FOUND,
    UNRESOLVED_LOCK,
    ToolingError,
)
from .lockfile import parse_local_settings_file
from .sdkstore import SdkStore


def _encode_payload(payload: dict) -> str:
    return _json.dumps({"schema": 1, **payload}, ensure_ascii=False)


def _emit(args, payload: dict) -> None:
    if getattr(args, "json", False):
        print(_encode_payload(payload))


def _add_editor_resource_uses(payload, plan, render_graph):
    """The Editor can request an additive report without changing older CLI arguments."""
    limit = os.environ.get("LUDUS_EDITOR_RENDER_GRAPH_OUTPUT_LIMIT", "")
    if not limit.isascii() or not limit.isdecimal() or len(limit) > 9:
        return
    limit = int(limit)
    # Include the line ending on Windows. If details do not fit, preserve the
    # original response and send the omission reason when there is room.
    candidate = {**payload, "resource_uses": render_graph.describe_resource_uses(plan)}
    if len(_encode_payload(candidate).encode("utf-8")) + 2 <= limit:
        payload["resource_uses"] = candidate["resource_uses"]
    elif len(_encode_payload({**payload, "resource_uses_omitted": True}).encode("utf-8")) + 2 <= limit:
        payload["resource_uses_omitted"] = True


def _store(args) -> SdkStore:
    root = Path(args.store) if getattr(args, "store", None) else None
    return SdkStore(root)


def _exit_for_code(code: str) -> int:
    if code in (INSTALL_CANCELLED, "DeviceDemoCancelled", "RenderGraphBindingCookCancelled"):
        return EXIT_CANCELLED
    if code in (SDK_NOT_FOUND, UNRESOLVED_LOCK, "MissingTools", "DeviceDemoTools"):
        return EXIT_UNAVAILABLE
    return EXIT_FAILED


# --- sdk commands ------------------------------------------------------------


def cmd_sdk_list(args) -> int:
    store = _store(args)
    installed = store.list_installed()
    _emit(args, {"sdks": [
        {"flavor": s.identity.flavor, "variant": s.identity.sdk_variant,
         "version": s.identity.engine_version, "revision": s.identity.source_revision,
         "digest": s.digest, "prefix": str(s.prefix)}
        for s in installed
    ]})
    if not getattr(args, "json", False):
        if not installed:
            print(f"No SDKs installed under {store.sdk_root}")
        for s in installed:
            print(f"{s.identity.flavor:12} {s.identity.engine_version:10} "
                  f"rev={s.identity.source_revision or '?':12} {s.digest[:16]}  {s.prefix}")
    return EXIT_OK


def cmd_sdk_install(args) -> int:
    store = _store(args)
    if args.archive:
        installed = store.install_archive(
            Path(args.archive), expected_digest=args.digest, repair=args.repair
        )
    elif args.version:
        from .catalog import download_entry, parse_catalog_file

        if not args.catalog:
            raise ToolingError("MissingTools", "--version install requires --catalog <catalog.json>")
        catalog = parse_catalog_file(Path(args.catalog))
        entry = catalog.find(args.version, args.target, args.flavor)
        if entry is None:
            raise ToolingError(
                "SdkNotFound",
                f"catalog has no {args.version}/{args.target}/{args.flavor} package",
            )
        archive = download_entry(entry, store.tmp_root)
        try:
            installed = store.install_archive(archive, expected_digest=entry.sha256, repair=args.repair)
        finally:
            Path(archive).unlink(missing_ok=True)
    else:
        raise ToolingError("InvalidProject", "provide --archive <path> or --version <release>")
    _emit(args, {"installed": {"flavor": installed.identity.flavor,
                               "digest": installed.digest, "prefix": str(installed.prefix)}})
    if not getattr(args, "json", False):
        print(f"Installed {installed.identity.flavor} SDK at {installed.prefix}")
    return EXIT_OK


def cmd_sdk_remove(args) -> int:
    store = _store(args)
    removed = store.remove(args.digest, force=getattr(args, "force", False))
    _emit(args, {"removed": removed})
    if not getattr(args, "json", False):
        print("Removed" if removed else "No matching SDK")
    return EXIT_OK if removed else EXIT_FAILED


def cmd_sdk_prune(args) -> int:
    store = _store(args)
    report = store.prune(apply=args.apply, force=args.force)

    def describe(entry) -> dict:
        return {"prefix": str(entry.sdk.prefix), "digest": entry.sdk.digest, "bytes": entry.size,
                "revision": entry.sdk.identity.source_revision, "reason": entry.reason}

    _emit(args, {"prune": {"applied": report.applied, "freed_bytes": report.freed_bytes,
                           "removed": [describe(entry) for entry in report.removed],
                           "kept": [describe(entry) for entry in report.kept]}})
    if not getattr(args, "json", False):
        action = "Removed" if report.applied else "Would remove"
        for entry in report.removed:
            print(f"{action} {_format_bytes(entry.size):>10}  {entry.sdk.prefix}")
        for entry in report.kept:
            print(f"Kept {entry.sdk.prefix}: {entry.reason}")
        if not report.removed:
            print(f"No unused SDKs under {store.sdk_root}")
        elif report.applied:
            print(f"Freed {_format_bytes(report.freed_bytes)}.")
        else:
            print(f"{_format_bytes(report.freed_bytes)} would be freed. Run 'ludus sdk prune --apply' to remove them.")
    return EXIT_OK


def _format_bytes(count: int) -> str:
    size = float(count)
    for unit in ("B", "KiB", "MiB", "GiB"):
        if size < 1024 or unit == "GiB":
            return f"{size:.0f} {unit}" if unit == "B" else f"{size:.1f} {unit}"
        size /= 1024
    return f"{count} B"


# --- project commands --------------------------------------------------------


def _make_engine_preparation(root: Path, profile: Optional[str]):
    """Return the step that builds and installs the engine of the tooling checkout ``root``."""
    from .creation_engine import prepare_creation_sdk
    from .project_setup import run_preparation
    return lambda prefix: prepare_creation_sdk(root, prefix, runner=run_preparation, profile=profile)


def cmd_project_setup(args) -> int:
    from .project_setup import check_project, describe_automatic_repair, repair_project, select_repair_sdk, supported_project
    project = Path(args.project)
    tools = Path(args.tools).resolve()
    options = dict(tooling_root=tools, profile=args.profile, store=_store(args))
    # Tool output and progress are not part of the versioned JSON result.
    with contextlib.redirect_stdout(sys.stderr) if args.json else contextlib.nullcontext():
        if args.cmd == "check":
            try:
                message = check_project(project, **options)
            except ToolingError as exc:
                repair = describe_automatic_repair(project, exc, **options)
                if repair:
                    exc.message = f"{exc.message}\n{repair}"
                raise
        else:
            if args.sdk:
                sdk = Path(args.sdk)
            else:
                _, descriptor, _ = supported_project(project, args.profile)
                sdk = select_repair_sdk(project, prepare=_make_engine_preparation(tools, descriptor.preset), **options)
                if sdk is not None:
                    print(f"Selected engine: {sdk}")
            message = repair_project(project, sdk=sdk, web_sdk=Path(args.web_sdk) if args.web_sdk else None,
                                     disable_web=args.no_web, **options)
    _emit(args, {"setup": message})
    if not getattr(args, "json", False):
        print(message)
    return 0


def cmd_project_create(args) -> int:
    components = [c for c in (args.components or "FoundationBase").split(",") if c]
    store = _store(args)
    local_prefix: Optional[Path] = Path(args.sdk) if args.sdk else None
    if Path(args.destination).exists():
        raise ToolingError("DestinationExists", "New Project destination already exists")
    from .ci_setup import validate_creation_ci
    validate_creation_ci(Path(args.destination), args.ci, args.tools_ref, args.platform)
    if args.tools and not args.engine:
        from .creation_engine import select_creation_sdk
        from .identity import load_prefix_manifest
        from .native import profile_for_identity

        root = Path(args.tools).resolve()
        profile = args.profile or (profile_for_identity(load_prefix_manifest(local_prefix)) if local_prefix else None)
        local_prefix = select_creation_sdk(root, explicit=local_prefix,
            profile=profile, store=store,
            prepare=_make_engine_preparation(root, profile))
    if not args.engine and not local_prefix:
        raise ToolingError("InvalidProject", "create requires --engine <release> or --sdk <prefix>")
    verifier = None
    if args.tools:
        from .project_setup import repair_project
        verifier = lambda staged: repair_project(staged, tooling_root=Path(args.tools).resolve(), sdk=local_prefix,
                                                 store=store)
    result = create.create_project(
        Path(args.destination),
        name=args.name,
        template_id=args.template,
        engine_version=args.engine or "",
        components=components,
        preset=args.profile,
        local_sdk_prefix=local_prefix,
        verify_staged=verifier,
        release=args.release,
        itch_target=args.itch_target,
        ci=args.ci,
        tools_ref=args.tools_ref,
        platforms=args.platform,
        store=store,
    )
    from .target_platforms import read_recorded_platforms
    platforms = read_recorded_platforms(result.destination)
    payload = {"created": str(result.destination), "resolved": result.lock.resolved, "platforms": platforms}
    if result.engine_warning:
        payload["warning"] = result.engine_warning
        print(result.engine_warning, file=sys.stderr)
    _emit(args, payload)
    if not getattr(args, "json", False):
        print(f"Created project at {result.destination}")
        if platforms:
            print("Target platforms: " + ", ".join(platforms))
        if args.ci:
            from .ci_setup import WORKFLOW_RELPATH
            print(f"Added {WORKFLOW_RELPATH}. Initialize Git and push to GitHub to build and test in CI.")
        if not result.lock.resolved:
            if local_prefix:
                print("Using the selected local engine; the release lock remains unresolved until a release is published.")
            else:
                print("Lock is unresolved (no published release yet); select a local engine before building.")
    return EXIT_OK


def _resolve(args):
    from . import operations

    store = _store(args)
    return operations.resolve_project(
        Path(args.project),
        store=store,
        cli_sdk_prefix=Path(args.sdk) if getattr(args, "sdk", None) else None,
        profile=getattr(args, "profile", None),
    )


def cmd_project_configure(args) -> int:
    from . import operations

    resolved = _resolve(args)
    return EXIT_OK if operations.op_configure(resolved) == 0 else EXIT_FAILED


def cmd_project_build(args) -> int:
    from . import operations

    resolved = _resolve(args)
    return EXIT_OK if operations.op_build(resolved) == 0 else EXIT_FAILED


def cmd_project_run(args) -> int:
    from . import operations

    resolved = _resolve(args)
    code = operations.op_run(resolved)
    return EXIT_OK if code == 0 else EXIT_FAILED


def cmd_project_engine(args) -> int:
    # Explicit local override set/clear. Never rewrites the committed lock.
    from . import operations

    store = _store(args)
    paths = operations.locate_project(Path(args.project))
    settings = parse_local_settings_file(paths.local_settings_path)
    from .descriptor import parse_descriptor_file
    from .native import target_for_profile, validate_target
    from .project_setup import write_object
    profile = args.profile or parse_descriptor_file(paths.descriptor_path).preset
    flavor = operations.PRESET_FLAVOR.get(profile)
    if flavor is None:
        raise ToolingError("InvalidProject", f"unknown profile {profile!r}")
    # target triple derived from the lock or defaulted.
    from .lockfile import parse_lock_file

    lock = parse_lock_file(paths.lock_path)
    target = operations._target_triple_for_lock(lock, flavor, target_for_profile(profile)) or target_for_profile(profile)
    if args.clear_override:
        changed = settings.clear_override(target, flavor)
        write_object(paths.local_settings_path, settings.to_json())
        if not getattr(args, "json", False):
            print("Cleared override" if changed else "No override to clear")
        _emit(args, {"cleared": changed})
        return EXIT_OK
    if args.status or args.list:
        return _report_engine_pin(args, paths, profile, target, flavor)
    if args.to_store:
        if args.sdk:
            raise ToolingError("InvalidProject", "--to-store copies the selected engine; do not combine it with --sdk")
        current = settings.find(target, flavor)
        if current is None:
            raise ToolingError("InvalidProject", "the project selects no local engine install to copy; "
                                                 "use Project > Repair Project Setup or --sdk <install>")
        from .engine_pin import validate_install_prefix
        validate_install_prefix(Path(current.prefix))
        published = store.publish_prefix(Path(current.prefix))
        args.sdk = str(published.prefix)
        if not getattr(args, "json", False):
            print(f"Copied {current.prefix} to the shared SDK store: {published.prefix}")
    if not args.sdk:
        raise ToolingError("InvalidProject",
                           "engine requires --sdk <prefix>, --to-store, --clear-override, --status or --list")
    from .engine_pin import validate_install_prefix
    from .identity import require_compatible

    # Rejects build folders and folders without an installed manifest by name.
    identity = validate_install_prefix(Path(args.sdk).resolve())
    require_compatible(identity, required_flavor=flavor)
    validate_target(identity, profile)
    descriptor = parse_descriptor_file(paths.descriptor_path)
    if identity.engine_version != descriptor.engine.version:
        raise ToolingError("SdkIncompatible", "SDK engine version does not match the project requirement")
    selected = Path(args.sdk).resolve()
    settings.set_override(target, flavor, str(selected))
    with store.select_engine(selected, paths.project_dir):
        # Replaced atomically: a concurrent prune reads the old or the new selection, never a partial file.
        write_object(paths.local_settings_path, settings.to_json())
    warning = store.unrecorded_warning(selected, paths.project_dir)
    if warning:
        print(warning, file=sys.stderr)
    if not getattr(args, "json", False):
        print(f"Set local override for {flavor}: {selected}")
        print("The committed lock is unchanged.")
    _emit(args, {"override": str(selected), "flavor": flavor, **({"warning": warning} if warning else {})})
    return EXIT_OK


def _report_engine_pin(args, paths, profile: str, target: str, flavor: str) -> int:
    """Show the selected install versus the tooling checkout, or list the installs the project can select.

    ``--list`` reports this checkout's ``out/install`` folders and the shared SDK
    store entries with the project's target, flavor and engine version; each
    store entry names its origin (``tooling-checkout``, ``selected-install`` or
    ``release`` for an archive install) and source revision.
    """
    from .engine_pin import (are_revisions_equal, checkout_revision, diagnose_engine_pin, editor_install_root,
                             is_known_revision)
    from .identity import load_prefix_manifest
    if not args.tools:
        raise ToolingError("InvalidProject", "--status and --list require --tools <Ludus checkout>")
    tools = Path(args.tools).resolve()
    revision = checkout_revision(tools)
    if args.status:
        pin = diagnose_engine_pin(paths.descriptor_path, tooling_root=tools, profile=profile, editor_revision=revision,
                                  store=_store(args))
        payload = pin.to_json() if pin is not None else {"state": "none", "editor_revision": revision,
                                                         "message": "No local engine install is selected."}
        _emit(args, {"engine_pin": payload})
        if not getattr(args, "json", False):
            print(payload["message"])
            if pin is not None:
                print(f"Installation: {pin.installation}")
        return EXIT_OK
    installs = []
    root = editor_install_root(tools)
    for candidate in sorted(p for p in root.iterdir() if p.is_dir()) if root.is_dir() else []:
        try:
            identity = load_prefix_manifest(candidate)
        except ToolingError:
            continue
        if identity.target_triple != target or identity.flavor != flavor:
            continue
        installs.append({"prefix": str(candidate), "revision": identity.source_revision,
                         "version": identity.engine_version, "source": "checkout", "origin": "",
                         "current": is_known_revision(revision) and are_revisions_equal(identity.source_revision, revision)})
    # Shared store entries the project can use: same target and flavor, and the
    # engine version the project requires.
    from .descriptor import parse_descriptor_file
    from .sdkstore import origin_of
    required_version = parse_descriptor_file(paths.descriptor_path).engine.version
    store = _store(args)
    for sdk in store.list_installed():
        identity = sdk.identity
        if (identity.target_triple != target or identity.flavor != flavor
                or identity.engine_version != required_version):
            continue
        installs.append({"prefix": str(sdk.prefix), "revision": identity.source_revision,
                         "version": identity.engine_version, "source": "store",
                         "origin": str(origin_of(sdk.prefix).get("kind", "release")),
                         "current": is_known_revision(revision) and are_revisions_equal(identity.source_revision, revision)})
    _emit(args, {"installs": installs, "editor_revision": revision})
    if not getattr(args, "json", False):
        if not installs:
            print(f"No {flavor} engine installs for {target} under {root} or {store.sdk_root}")
        for item in installs:
            marker = "current" if item["current"] else "older"
            where = f"store:{item['origin']}" if item["source"] == "store" else "checkout"
            print(f"{item['revision'][:7] or 'unknown':8} {marker:8} {where:24} {item['prefix']}")
    return EXIT_OK


def cmd_project_migrate(args) -> int:
    components = [c for c in (args.components or "FoundationBase").split(",") if c]
    result = create.migrate_v1_to_v2(Path(args.project), engine_version=args.engine, components=components)
    _emit(args, {"migrated": str(result.destination)})
    if not getattr(args, "json", False):
        print(f"Migrated {result.destination} to version 2 (lock unresolved; select an SDK to build).")
    return EXIT_OK


def cmd_package_dispatch(args) -> int:
    if args.project == "verify":
        if not args.package or args.profile or args.version or args.sdk or args.editor:
            raise ToolingError("InvalidRelease", "use project package verify <package-directory>")
        return cmd_package_verify(args)
    if args.package or not args.profile or not args.version:
        raise ToolingError("InvalidRelease", "packaging requires --profile and --version")
    return cmd_project_package(args)


def cmd_project_package(args) -> int:
    from .release import package_project

    package = package_project(Path(args.project), profile=args.profile, version=args.version,
                              store=_store(args), sdk=Path(args.sdk) if args.sdk else None,
                              editor=Path(args.editor) if args.editor else None)
    _emit(args, {"package": str(package), "archiveSha256": package.name})
    if not getattr(args, "json", False):
        print(f"Package: {package}\nSHA256: {package.name}")
    return EXIT_OK


def cmd_package_verify(args) -> int:
    from .package_verify import verify_package

    result = verify_package(Path(args.package))
    _emit(args, {"verified": result})
    if not getattr(args, "json", False):
        print(f"Verified {result['profile']}: {result['archiveSha256']}")
    return EXIT_OK


def cmd_publish_plan(args) -> int:
    from .release import publish_plan

    result = publish_plan(Path(args.project), Path(args.package), destination=args.destination,
                          allow_local_inputs=args.allow_local_inputs)
    _emit(args, {"plan": result})
    if not getattr(args, "json", False):
        print(_json.dumps(result, indent=2))
    return EXIT_OK


# --- parser ------------------------------------------------------------------


def cmd_release_init(args) -> int:
    from .release_setup import setup_release
    files = setup_release(Path(args.project), platform=args.platform, itch_target=args.itch_target,
                          tools_ref=args.tools_ref, build_command=args.build_command_json)
    _emit(args, {"files": files})
    if not args.json:
        print("Release setup saved: " + ", ".join(files))
    return EXIT_OK


def cmd_ci_init(args) -> int:
    from .ci_setup import describe_repository, setup_ci
    files = setup_ci(Path(args.project), provider=args.provider, platform=args.platform, tools_ref=args.tools_ref,
                     refresh=args.refresh)
    note = describe_repository(Path(args.project))
    _emit(args, {"files": files, "repository": note})
    if not args.json:
        print("CI setup saved: " + ", ".join(files))
        print(note)
        print("With no SDK archive configured, CI installs the SDK Ludus published for the main commit in "
              "config/ludus-tools-revision.txt, or builds it from that commit when none is published.")
    return EXIT_OK


def cmd_ci_pin(args) -> int:
    from .ci_pin import pin_ci
    change = pin_ci(Path(args.project), args.tools_ref, refresh=args.refresh, check=args.offline is False)
    _emit(args, change.to_json())
    if not args.json:
        print(change.summary())
    return EXIT_OK


def cmd_project_platforms(args) -> int:
    from . import descriptor
    from .operations import locate_project
    from .project_platforms import change_platforms, recorded_platforms

    if args.add or args.remove:
        change = change_platforms(Path(args.project), add=args.add or (), remove=args.remove or ())
        _emit(args, {"platforms": change.to_json()})
        if not args.json:
            print(change.summary())
        return EXIT_OK
    from .target_platforms import read_recorded_platforms

    paths = locate_project(Path(args.project))
    model = descriptor.parse_descriptor_file(paths.descriptor_path)
    if model.version != 2 or model.provider != "cmake":
        raise ToolingError("InvalidProject", "target platforms require a saved version-2 CMake project")
    platforms = recorded_platforms(paths.project_dir, model)
    is_recorded = read_recorded_platforms(paths.project_dir) is not None
    _emit(args, {"platforms": platforms, "recorded": is_recorded})
    if not args.json:
        print("Target platforms: " + ", ".join(platforms)
              + ("" if is_recorded else " (inferred from the preset; not recorded yet)"))
    return EXIT_OK


def cmd_check_world_assets(args) -> int:
    from .world_assets import check_world_assets
    worlds = check_world_assets(Path(args.project))
    _emit(args, {"worlds": worlds})
    if not args.json:
        print(f"Checked cooked scene assets for {len(worlds)} saved World(s).")
    return EXIT_OK


def cmd_publish_upload(args) -> int:
    from .itch import upload
    result = upload(Path(args.project), Path(args.package), destination=args.destination,
                    allow_local_inputs=args.allow_local_inputs, expected_digest=args.expected_digest, target_override=args.itch_target or None)
    _emit(args, result)
    if not args.json:
        print("Upload submitted; receipt: " + result['receipt'])
    return EXIT_OK


def cmd_scripts_cook(args) -> int:
    from . import behavior_cook
    import subprocess
    try:
        result = behavior_cook.cook(*(Path(getattr(args, name)) for name in
            ("contract", "package", "output", "profile", "compiler", "analyzer")),
            catalog_path=None if args.catalog is None else Path(args.catalog))
    except (KeyError, TypeError, RecursionError, subprocess.SubprocessError) as error:
        detail = getattr(error, "stderr", b"") or b""
        raise ToolingError("BehaviorCookFailed", str(error) + "\n" + detail[-8192:].decode(errors="replace")) from error
    _emit(args, {"cooked": str(result)})
    if not getattr(args, "json", False):
        print(f"Cooked behavior package: {result}")
    return EXIT_OK


def cmd_install_butler(args) -> int:
    from .butler import BUTLER_VERSION, host_artifact, install_butler
    artifact = host_artifact()
    binary = install_butler(Path(args.destination))
    _emit(args, {"tool": "butler", "version": BUTLER_VERSION, "platform": artifact.channel, "executable": str(binary)})
    if not getattr(args, "json", False):
        print(f"Installed butler {BUTLER_VERSION}: {binary}")
    return EXIT_OK


def _render_callbacks(args) -> int:
    if args.graph_action == "compile-callbacks":
        from .render_callbacks import write
        kind = "world" if args.world is not None else "scene"
        plan = write(args.project, args.output, kind, getattr(args, kind), graph=args.graph,
                     configuration=args.configuration)
        result = {"digest": plan["digest"], "operations": [row["id"] for row in plan["operations"]]}
    else:
        from . import render_callback_edit as editing
        if args.graph_action == "describe-callbacks":
            result = editing.describe(args.project)
        else:
            result = editing.edit(args.project, sys.stdin.buffer.read(editing.MAX_REQUEST_BYTES + 1), apply=args.apply)
    print(_json.dumps({"schema": 1, "callbacks": result} if args.json else result, indent=None if args.json else 2))
    return EXIT_OK


def _parse_tolerance_overrides(abs_values, rel_values, min_denom_values) -> dict:
    overrides: dict = {}
    for flag, key, items in (("--abs-tol", "absoluteTolerance", abs_values or ()),
                             ("--rel-tol", "relativeTolerance", rel_values or ()),
                             ("--min-denom", "minimumDenominator", min_denom_values or ())):
        for entry in items:
            if "=" not in entry:
                raise ToolingError("InvalidBaseline", f"{flag} expects FIELD=VALUE, got {entry!r}.")
            field_id, raw_number = entry.split("=", 1)
            try:
                number = float(raw_number)
            except ValueError as error:
                raise ToolingError("InvalidBaseline", f"Invalid numeric value in {flag} {entry!r}.") from error
            overrides.setdefault(field_id, {})[key] = number
    return overrides


def _render_baselines(args) -> int:
    from pathlib import Path
    from . import render_baselines as baselines

    try:
        if args.graph_action == "save-baseline":
            if args.input is not None:
                with Path(args.input).open("rb") as stream:
                    payload = baselines.read_stdin_json(stream, args.input)
            else:
                payload = baselines.read_stdin_json(sys.stdin.buffer, "stdin")
            saved = baselines.save_baseline(args.project, payload, name=args.name, replace=args.replace,
                                            capture_manifest=args.capture_manifest)
            if args.json:
                print(_json.dumps({"schema": 1, "baseline": saved}))
            else:
                print(f"Saved baseline {saved['baseline']['name']} -> {saved['path']}")
            return EXIT_OK
        if args.graph_action == "list-baselines":
            items = baselines.list_baselines(args.project)
            if args.json:
                print(_json.dumps({"schema": 1, "baselines": items}))
            else:
                if not items:
                    print("No saved render result baselines.")
                for entry in items:
                    if entry["valid"]:
                        print(f"{entry['name']} ({entry['method']['id']} r{entry['method']['revision']}, "
                              f"{entry['fieldCount']} field(s)) -> {entry['path']}")
                    else:
                        print(f"{entry['name']} [INVALID: {entry['error']}] -> {entry['path']}")
            return EXIT_OK
        # compare-baseline
        _, base_record = baselines.load_baseline(args.project, args.baseline, require_integrity=True)
        if args.candidate == "-":
            cand_raw = baselines.read_stdin_json(sys.stdin.buffer, "stdin")
            cand_record = baselines.normalize_record(cand_raw, require_integrity=False, label="candidate")
        else:
            _, cand_record = baselines.load_baseline(args.project, args.candidate, require_integrity=False)
        overrides = _parse_tolerance_overrides(args.abs_tol, args.rel_tol, args.min_denom)
        report = baselines.compare_records(base_record, cand_record,
                                           allowed_methods=args.allow_method or (),
                                           tolerance_overrides=overrides)
        if args.report is not None:
            baselines.write_report(args.report, report)
        if args.json:
            print(_json.dumps({"schema": 1, "comparison": report}))
        else:
            print(baselines.format_comparison(report))
        return EXIT_OK if report["verdict"] in ("Pass", "Measured") else EXIT_FAILED
    except ToolingError as exc:
        if exc.code in ("CorruptBaseline", "DigestMismatch", "InvalidBaseline"):
            if getattr(args, "json", False):
                print(_json.dumps({"schema": 1, "error": {"code": exc.code, "message": exc.message}}))
            else:
                print(f"error [{exc.code}]: {exc.message}", file=sys.stderr)
            return EXIT_USAGE
        raise


def cmd_render_graph(args) -> int:
    from . import render_graph

    if args.graph_action == "save-scripts":
        from . import render_graph_scripts as scripts
        document = scripts.save(args.project, sys.stdin.buffer.read(scripts.MAX_BYTES + 1), apply=args.apply)
        print(_json.dumps({"schema": 1, "document": document} if args.json else document, indent=2))
        return EXIT_OK
    if args.graph_action == "describe-scripts":
        from . import render_graph_script_session as session
        result = session.describe(args.project, args.graph, sys.stdin.buffer.read(session.MAX_REQUEST_BYTES + 1),
                                  root=args.root, configuration=args.configuration)
        print(_json.dumps({"schema": 1, "scripts": result} if args.json else result, indent=None if args.json else 2))
        return EXIT_OK
    if args.graph_action in ("save-baseline", "list-baselines", "compare-baseline"):
        return _render_baselines(args)
    if args.graph_action in ("describe-callbacks", "edit-callbacks", "compile-callbacks"):
        return _render_callbacks(args)
    if args.graph_action in ("cook-bindings", "verify-bindings"):
        return _bound_graphs(args)
    if args.graph_action in ("resolve", "resolve-scripts", "compile-variables", "save-bindings", "describe-bindings"):
        from . import render_graph_bindings as bindings
        if args.graph_action == "save-bindings":
            result = bindings.save(args.project, sys.stdin.buffer.read(bindings.MAX_BYTES + 1))
        elif args.graph_action == "describe-bindings":
            result = bindings.describe(args.project)
        else:
            kind = "world" if args.world is not None else "scene"
            options = {}
            if args.graph_action in ("resolve-scripts", "compile-variables"):
                options["check_sources"] = args.graph_action == "compile-variables"
                from .render_graph_scripts import resolve
            else:
                resolve = bindings.resolve
            result = resolve(args.project, kind, getattr(args, kind),
                             graph=args.graph, configuration=args.configuration, **options)
        if args.graph_action == "compile-variables":
            from .render_variable_header import generate
            header = generate(result["scripts"])
            if args.json:
                print(_json.dumps({"schema": 1, "header": header, "bindings": result}))
            else:
                print(header, end="")
            return EXIT_OK
        # Escape Unicode paths in the response so a redirected legacy console
        # cannot report failure after the file has already been replaced.
        payload = {"schema": 1, "bindings": result} if args.json else result
        print(_json.dumps(payload, indent=None if args.json else 2))
        return EXIT_OK
    if args.graph_action == "update-template":
        from .render_graph_template_update import update_restir_sampling
        result = update_restir_sampling(args.manifest, apply=args.apply)
        _emit(args, {"template_update": result})
        if not args.json:
            print(_json.dumps(result, indent=2))
        return EXIT_OK
    if args.graph_action == "migrate-arguments":
        from .shader_migration import migrate_arguments
        helper, compiler = args.helper, args.compiler
        if args.project:
            from .render_graph_project import resolve_build_tools
            options, _ = resolve_build_tools(args.project, args.tooling_root, args.manifest, helper=helper,
                                             compiler=compiler, assistance_only=True, store=_store(args))
            helper, compiler = options['helper'], options['compiler']
        if not helper or not compiler:
            raise ToolingError("MissingTools", "Select project shader tools or supply --helper and --compiler.")
        result = migrate_arguments(args.manifest, helper=helper, root=args.root, compiler=compiler,
                                   should_rename=not args.keep_parameter_names, should_write=args.write)
        _emit(args, {"argument_migration": result})
        if not args.json:
            print(result['diff'], end="")
            for note in result['notes']:
                print(note, file=sys.stderr)
            if result['unchecked'] and not args.keep_parameter_names:
                print("Parameters declared in headers keep their names, because this command does not check: " +
                      ", ".join(result['unchecked']), file=sys.stderr)
            print(f"{len(result['files'])} files {'changed' if result['written'] else 'would change'}", file=sys.stderr)
        return EXIT_OK
    if args.graph_action == "migrate-pipelines":
        from . import render_graph_pipeline
        document = render_graph._parse(render_graph._read(Path(args.graph)), args.graph)
        from . import render_graph_build
        manifest = render_graph_build.document(render_graph_build.read(Path(args.manifest)), args.manifest)
        migrated = render_graph_pipeline.migrate_document(document, manifest)
        _emit(args, {"document": migrated})
        if not args.json:
            print(render_graph.canonical_asset(migrated).decode(), end="")
        return EXIT_OK
    if args.graph_action == "watch":
        from . import render_graph_reload
        if not args.runtime_package or not (args.worker_socket or os.environ.get('LUDUS_SHADER_WORKER_SOCKET')):
            raise ToolingError("RenderGraphReload", "watch requires --runtime-package and a native --worker-socket")
        def emit_event(payload):
            _emit(args, payload)
            sys.stdout.flush()
        try:
            render_graph_reload.watch(args.manifest, args.output, args.runtime_package, emit_event,
                configuration=args.configuration, helper=args.helper, compiler=args.compiler,
                validator=args.validator, spirv_cross=args.spirv_cross, root=args.root, worker_socket=args.worker_socket,
                dxc=args.dxc_path)
        except KeyboardInterrupt:
            pass
        return EXIT_OK
    if args.graph_action in ("schema-diff", "migrate"):
        from . import render_graph_authoring
        if args.graph_action == "schema-diff":
            payload = {"schema_diff": render_graph_authoring.compare_packages(Path(args.old), Path(args.new))}
        else:
            values = _read_json_argument(args.values, "--values")
            defaults = _read_json_argument(args.defaults, "--defaults") if args.defaults else None
            payload = {"migration": render_graph_authoring.migrate_values(Path(args.old), Path(args.new), values, defaults)}
        human = _json.dumps(payload, indent=2)
    elif args.graph_action == "buffer-layout":
        from .render_graph_build import inspect_buffer_layout
        options = {"helper": args.helper, "compiler": args.compiler}
        if args.project:
            from .render_graph_project import resolve_build_tools
            options, _ = resolve_build_tools(args.project, args.tooling_root, args.manifest,
                                            assistance_only=True, store=_store(args), **options)
        if not options["helper"] or not options["compiler"]:
            raise ToolingError("MissingTools", "Select project shader tools or supply --helper and --compiler.")
        layout = inspect_buffer_layout(args.manifest, args.source, args.type, root=args.root, **options)
        payload = {"buffer_layout": layout}
        human = f"{layout['stride']} bytes per element"
    elif args.graph_action == "providers":
        from contextlib import nullcontext
        from .render_graph_provider_library import describe, format_inventory
        from .shader_context import capture_draft
        if args.draft_stdin and not args.root:
            raise ToolingError("RenderGraphSource", "--draft-stdin requires a new temporary --root directory.")
        with (capture_draft(sys.stdin.buffer, args.root) if args.draft_stdin else nullcontext()):
            helper = args.helper
            if args.project:
                from .render_graph_project import resolve_build_tools
                options, _ = resolve_build_tools(args.project, args.tooling_root, args.manifest, helper=helper,
                                                 assistance_only=True, store=_store(args))
                helper = options["helper"]
            if not helper:
                raise ToolingError("MissingTools", "Select a project with --project, or supply --helper.")
            inventory = describe(args.manifest, helper=helper, root=args.root, output=args.build_directory)
        payload = {"provider_library": inventory}
        human = format_inventory(inventory)
    elif args.graph_action == "shader-context":
        from contextlib import nullcontext
        from .shader_context import capture_draft, export_context
        if args.draft_stdin and not args.root:
            raise ToolingError("RenderGraphSource", "--draft-stdin requires a new temporary --root directory.")
        capture = capture_draft(sys.stdin.buffer, args.root) if args.draft_stdin else nullcontext()
        with capture:
            helper, compiler = args.helper, args.compiler
            if args.project:
                from .render_graph_project import resolve_build_tools
                options, _ = resolve_build_tools(args.project, args.tooling_root, args.manifest,
                    helper=helper, compiler=compiler, assistance_only=True, store=_store(args))
                helper, compiler = options['helper'], options['compiler']
            if not helper or not compiler:
                raise ToolingError("MissingTools", "Select project shader tools or supply --helper and --compiler.")
            payload = export_context(args.manifest, args.output, args.source, helper=helper,
                                     context=args.context, root=args.root, compiler=compiler)
            if args.project:
                options['cancel']()  # Recheck the SDK selection after context generation too.
            if payload.get('language') == 'lusl':
                # LUSL sources are served by the LUSL language server, not slangd.
                from .render_graph_language import find_luslc
                luslc = find_luslc(helper)
                if luslc is None:
                    raise ToolingError("MissingTools", "LUSL assistance needs luslc: use an SDK that installs "
                                       "bin/luslc, or set LUDUS_LUSLC to its path.")
                payload['server'] = str(luslc)
            else:
                payload['server'] = str(Path(compiler).with_name('slangd.exe' if os.name == 'nt' else 'slangd'))
            human = _json.dumps(payload, indent=2)
    elif args.graph_action == "shader-target":
        from contextlib import nullcontext
        from .shader_context import capture_draft
        from .shader_target import export_target
        if args.draft_stdin and not args.root:
            raise ToolingError("RenderGraphSource", "--draft-stdin requires a new temporary --root directory.")
        capture = capture_draft(sys.stdin.buffer, args.root) if args.draft_stdin else nullcontext()
        with capture:
            options = dict(helper=args.helper, compiler=args.compiler, validator=args.validator,
                           spirv_cross=args.spirv_cross, dxc=args.dxc_path)
            if args.project:
                from .render_graph_project import resolve_build_tools
                options, _ = resolve_build_tools(args.project, args.tooling_root, args.manifest, **options,
                                                 assistance_only=True, store=_store(args), target=args.target)
            if not options['helper'] or not options['compiler']:
                raise ToolingError("MissingTools", "Select project shader tools or supply --helper and --compiler.")
            payload = export_target(args.manifest, args.output, args.source, context=args.context, root=args.root,
                                    target=args.target, **options)
            if args.project:
                options['cancel']()  # Recheck the SDK selection after compilation too.
            human = payload['text']
    elif args.graph_action == "run":
        from .render_graph_cpu_run import run_graph
        payload = {"run": run_graph(args.manifest, args.output, executor=args.executor, sdk=args.sdk,
                                    compiler=args.compiler, configuration=args.configuration, frames=args.frames,
                                    width=args.width, height=args.height, trust_source=args.trust_source,
                                    reset_at=args.reset_at)}
        human = _json.dumps(payload, indent=2)
    elif args.graph_action in ("build-cpu", "verify-cpu-package"):
        from . import render_graph_cpu
        if args.graph_action == "verify-cpu-package":
            payload = {"cpu_package": render_graph_cpu.verify_cpu_package(Path(args.package))}
        else:
            if not args.helper or not args.compiler:
                raise ToolingError("RenderGraphTools", "CPU build requires explicit --helper and --compiler paths.")
            options = dict(helper=args.helper, compiler=args.compiler, configuration=args.configuration,
                           root=args.root, bounds_checks=getattr(args, 'bounds_checks', False))
            payload = {"cpu_build": render_graph_cpu.build_cpu_package(args.manifest, args.output, **options)}
        human = _json.dumps(payload, indent=2)
    elif args.graph_action in ("new-build", "build", "verify-package", "emit-runtime", "cook-runtime", "ray-path-capture",
                               "capture-profile", "capture-library"):
        from . import render_graph_build
        if args.graph_action == "cook-runtime":
            from . import render_graph_execution
            payload = {"runtime": render_graph_execution.cook_runtime(Path(args.package), Path(args.output),
                        configuration=args.configuration)}
        elif args.graph_action == "emit-runtime":
            from . import render_graph_execution
            payload = {"execution": render_graph_execution.emit_runtime(Path(args.package), Path(args.output),
                        configuration=args.configuration, name=args.name)}
        elif args.graph_action == "new-build":
            created = render_graph_build.new_build_sources(Path(args.graph), profiles=args.profiles, root=args.root, renderer_static=args.renderer_static)
            payload = {"created": str(created), "stage": "RG1"}
        elif args.graph_action == "verify-package":
            payload = {"package": render_graph_build.verify_package(Path(args.package))}
        else:
            options = dict(helper=args.helper, compiler=args.compiler, validator=args.validator,
                           spirv_cross=args.spirv_cross, root=args.root, worker_socket=args.worker_socket)
            if getattr(args, 'bounds_checks', False):
                options['bounds_checks'] = True
            if getattr(args, 'trace_shader_stages', False):
                options['trace_shader_stages'] = True
            if getattr(args, 'shader_debug', False):
                options['shader_debug'] = True
            if getattr(args, 'dxc_path', None):
                options['dxc'] = args.dxc_path
            toolchain = None
            is_generation_rebuild = args.graph_action in ("ray-path-capture", "capture-profile", "capture-library")
            manifest = None if is_generation_rebuild else args.manifest
            if is_generation_rebuild:
                from . import render_graph_reload
                manifest = render_graph_reload.ray_path_capture_sources(args.generation)[2]
            if args.project:
                from .render_graph_project import resolve_build_tools
                detected, toolchain = resolve_build_tools(args.project, args.tooling_root, manifest,
                    helper=args.helper, compiler=args.compiler, validator=args.validator,
                    spirv_cross=args.spirv_cross, dxc=options.get("dxc"), store=_store(args))
                options.update(detected)
            elif not args.helper or not args.compiler:
                raise ToolingError("RenderGraphTools", "Build requires a project SDK selection (--project), "
                                   "or explicit --helper and --compiler overrides.")
            if args.graph_action == "ray-path-capture":
                from . import render_graph_reload
                payload = render_graph_reload.rebuild_ray_path_capture(args.generation, args.output, args.destination,
                            configuration=args.configuration, **options)
            elif args.graph_action == "capture-profile":
                from . import render_graph_reload
                payload = render_graph_reload.rebuild_capture_profile(args.generation, args.output, args.destination,
                            configuration=args.configuration, **options)
            elif args.graph_action == "capture-library":
                from . import render_graph_library_capture
                payload = render_graph_library_capture.rebuild_library_capture(
                    args.generation, args.output, args.destination, library=args.library,
                    library_configuration=args.library_configuration, library_output=args.library_output,
                    is_root_configuration=args.root_configuration, **options)
            elif args.runtime_package:
                from . import render_graph_reload
                payload = render_graph_reload.rebuild(args.manifest, args.output, args.runtime_package,
                            configuration=args.configuration, **options)
            else:
                payload = {"build": render_graph_build.build_package(args.manifest, args.output, **options)}
            if toolchain is not None:
                payload["toolchain"] = toolchain
        human = _json.dumps(payload, indent=2)
    elif args.graph_action == "new":
        path = render_graph.new_workspace(Path(args.destination), output=args.output,
                    renderer_static=args.renderer_static, profiles=args.profiles, template=args.template)
        payload = {"created": str(path), "stage": "RG1" if args.renderer_static else "RG0"}
        human = f"Saved graph sources at {path}; build and cook before GPU execution."
    elif getattr(args, "library", False):
        if args.configuration is not None:
            raise ToolingError("RenderGraphConfiguration", "--library inspects all configurations; omit --configuration")
        payload = {"library": render_graph.load_library(Path(args.graph), root=args.root)}
        human = _json.dumps(payload["library"], indent=2)
    else:
        plan = render_graph.compile_graph(Path(args.graph), configuration=args.configuration, root=args.root)
        payload = {"plan": plan}
        if args.json and getattr(args, "resource_uses", False):
            payload["resource_uses"] = render_graph.describe_resource_uses(plan)
        elif args.json and args.graph_action == "dump":
            _add_editor_resource_uses(payload, plan, render_graph)
        elif not args.json:
            human = render_graph.dump_plan(plan) if args.graph_action == "dump" else (
                f"Validated {plan['asset']}#{plan['configuration']}: {len(plan['passes'])} serial operations; "
                f"{len(plan['techniques'])} authored techniques. RG0 contract only.")
    _emit(args, payload)
    if not args.json:
        print(human)
    # A rejected migration is reported in full but is not a successful result.
    return EXIT_FAILED if payload.get("migration", {}).get("status") == "Rejected" else EXIT_OK


def _read_json_argument(path, flag):
    """Read a bounded UTF-8 JSON input file without following it into a project write."""
    try:
        with open(path, "rb") as stream:
            data = stream.read(256 * 1024 + 1)
    except OSError as error:
        raise ToolingError("RenderGraphMigration", f"{flag}: {error}") from error
    if len(data) > 256 * 1024:
        raise ToolingError("RenderGraphCapacity", f"{flag}: input exceeds 256 KiB")
    try:
        return _json.loads(data.decode("utf-8"), parse_constant=lambda value: (_ for _ in ()).throw(ValueError(value)))
    except (ValueError, UnicodeError, RecursionError) as error:
        raise ToolingError("RenderGraphMigration", f"{flag}: {error}") from error


def _bound_graphs(args) -> int:
    """WB4: cook each included target's admitted graph choices into a portable table, or verify one."""
    from . import render_graph_binding_cook as bound

    if args.graph_action == "verify-bindings":
        path = Path(args.package)
        manifest = bound.current_package(path) if (path / bound.POINTER).is_file() else bound.verify_package(path)
        payload = {"identity": manifest["identity"], "scope": manifest["scope"], "binding": manifest["binding"],
                   "targets": len(manifest["targets"]), "artifacts": len(manifest["artifacts"])}
        if args.world is not None or args.scene is not None:
            kind = "world" if args.world is not None else "scene"
            payload["selection"] = bound.select_choice(manifest, kind, getattr(args, kind), graph=args.graph,
                                                       configuration=args.configuration)
        _emit(args, {"bound_graphs": payload})
        if not args.json:
            print(f"Verified bound graph package {manifest['identity']}: {payload['targets']} targets, "
                  f"{payload['artifacts']} artifacts.")
            if "selection" in payload:
                selection = payload["selection"]
                print(f"{selection['path']} selects {selection['graph']}#{selection['configuration']}.")
        return EXIT_OK
    import signal

    cancelled = []
    def stop(signum, frame):
        cancelled.append(signum)

    def resolve_tools(manifest):
        tools = {name: value for name, value in (("helper", args.helper), ("compiler", args.compiler),
                                                 ("validator", args.validator), ("spirv_cross", args.spirv_cross),
                                                 ("worker_socket", args.worker_socket), ("dxc", args.dxc_path))
                 if value}
        if not args.helper or not args.compiler:
            from .render_graph_project import resolve_build_tools
            detected, _ = resolve_build_tools(args.project, args.tooling_root, manifest, helper=args.helper,
                                              compiler=args.compiler, validator=args.validator,
                                              spirv_cross=args.spirv_cross, dxc=args.dxc_path, store=_store(args))
            tools.update(detected)
        return tools
    if args.script_tools:
        from .render_script_compiler import make_provider
        script_compiler = make_provider(args.script_tools, is_shipping=args.shipping)
    else:
        from .render_graph_project import resolve_script_compiler
        script_compiler = resolve_script_compiler(args.project, is_shipping=args.shipping, store=_store(args))
    previous = signal.signal(signal.SIGTERM, stop)
    try:
        result = bound.cook(project=args.project, output=args.output, worlds=args.world or (),
                            scenes=args.scene or (), graph=args.graph, configuration=args.configuration,
                            profile=args.profile, presented_generation=args.presented_generation,
                            tool_resolver=resolve_tools, cancel=lambda: bool(cancelled),
                            is_shipping=args.shipping, script_compiler=script_compiler)
    finally:
        signal.signal(signal.SIGTERM, previous)
    _emit(args, {"bound_graphs": result})
    if not args.json:
        print(f"Cooked {result['choices']} choices for {result['targets']} targets into {result['package']} "
              f"({result['artifacts']} artifacts).")
    return EXIT_OK


def cmd_device(args) -> int:
    """Play on Device: prepare a demo package from a World view and a project graph, or verify one."""
    from . import device_package

    if args.device_action == "verify":
        path = Path(args.package)
        manifest = (device_package.current_package(path) if (path / device_package.POINTER).is_file()
                    else device_package.verify_package(path))
        payload = {"device_package": {"identity": manifest["identity"], "target": manifest["target"]["id"],
                                      "world": manifest["world"]["path"], "graph": manifest["graph"]["manifest"],
                                      "configuration": manifest["graph"]["configuration"],
                                      "payloads": len(manifest["payloads"])}}
        _emit(args, payload)
        if not args.json:
            print(f"Verified {manifest['target']['id']} demo {manifest['identity']}: {manifest['world']['path']} "
                  f"with {manifest['graph']['manifest']}#{manifest['graph']['configuration']}.")
        return EXIT_OK
    import signal

    cancelled = []
    def stop(signum, frame):
        cancelled.append(signum)
    previous = signal.signal(signal.SIGTERM, stop)
    try:
        tools = dict(helper=args.helper, compiler=args.compiler, validator=args.validator,
                     spirv_cross=args.spirv_cross, worker_socket=args.worker_socket)
        manifest = Path(args.project).resolve() / args.graph
        if not args.helper or not args.compiler:
            from .render_graph_project import resolve_build_tools
            detected, _ = resolve_build_tools(args.project, args.tooling_root, manifest, helper=args.helper,
                                              compiler=args.compiler, validator=args.validator,
                                              spirv_cross=args.spirv_cross, store=_store(args))
            selection_changed = detected.pop("cancel")
            tools.update(detected)
        else:
            selection_changed = lambda: False
        result = device_package.prepare(root=args.project, world=args.world, camera=args.camera, graph=args.graph,
                                        output=args.output, configuration=args.configuration, target=args.target,
                                        applied_world=args.applied_world,
                                        presented_generation=args.presented_generation,
                                        editor=Path(args.editor) if args.editor else None,
                                        graph_root=args.graph_root, tools=tools,
                                        cancel=lambda: bool(cancelled) or selection_changed())
    finally:
        signal.signal(signal.SIGTERM, previous)
    _emit(args, {"device_package": result})
    if not args.json:
        print(f"Prepared {result['target']} demo {result['identity']} at {result['package']}.")
    return EXIT_OK


def cmd_capture(args) -> int:
    from . import graphics_capture

    if args.capture_action == "run":
        manifest = graphics_capture.launch(Path(args.bundle), args.program, tool=args.tool)
        _emit(args, {"manifest": str(manifest)})
        if not args.json:
            print(f"Capture manifest: {manifest}")
        return EXIT_OK
    root = Path(args.bundle)
    if args.capture_action == "pack":
        summary = graphics_capture.pack(Path(args.manifest), root, receipt_path=args.evidence)
    else:
        summary = graphics_capture.verify(root)
    _emit(args, {"bundle": summary})
    if not args.json:
        print(f"Capture {summary['id']} ({summary['fileBytes']} attachment bytes)")
        print(f"Shader mapping: {summary['mapping']}")
        print(f"Native viewer artifact: {root / summary['viewerArtifact']}")
    return EXIT_OK


def cmd_capture_handoff(args) -> int:
    from . import capture_handoff as handoff

    if args.capture_action == "note":
        note = handoff.write_note(Path(args.bundle), Path(args.note), args.finding, event=args.event,
                                  pass_name=args.pass_name)
        _emit(args, {"note": note})
        if not args.json:
            print(f"Handoff note for capture {note['capture']['id']}: {args.note}")
        return EXIT_OK
    result = handoff.resolve(Path(args.note), Path(args.directory))
    _emit(args, {"handoff": result})
    if not args.json:
        evidence = result["evidence"]
        cited = f"event {evidence['event']}" if "event" in evidence else f"pass {evidence['pass']}"
        if result["status"] == "resolved":
            print(f"Finding: {result['finding']}")
            print(f"Capture {result['cited']['id']}: {Path(args.directory) / result['viewerArtifact']} ({cited})")
        elif result["status"] == "unverifiable":
            print(f"The cited capture {result['bundle']} changed after the note was written: {result['reason']}")
        else:
            print(f"The cited capture {result['cited']['id']} is not under {args.directory}.")
        for lookalike in result["lookalikes"]:
            print(f"  Not the cited capture: {lookalike['bundle']} ({_describe_differences(lookalike, result['cited'])})")
    return EXIT_OK if result["status"] == "resolved" else EXIT_FAILED


# Reader-facing names of the manifest fields that tell same-named captures apart.
_CAPTURE_FIELD_NAMES = {"producerIdentity": "process", "surfaceGeneration": "surface generation",
                        "hostedGeneration": "hosted generation", "hostedSequence": "Present sequence",
                        "session": "session", "request": "request", "capturedFrame": "captured frame"}


def _describe_differences(lookalike, cited) -> str:
    """The fields that differ from the cited capture, as `name value, cited value`."""
    if not lookalike["differs"]:
        return "no recorded field tells it apart; compare the bundle ids"
    return ", ".join(f"{_CAPTURE_FIELD_NAMES[field]} {lookalike[field]}, cited {cited[field]}"
                     for field in lookalike["differs"])


def cmd_capture_evidence(args) -> int:
    from . import capture_evidence as evidence

    if args.capture_action == 'still-export':
        result = evidence.export_still(args.root, args.bundle, args.output, args.still)
        if args.sidecar is not None:
            from .graphics_capture import encode
            with args.sidecar.open('xb') as stream:
                stream.write(encode(result))
    elif args.capture_action == 'still-inspect':
        result = evidence.inspect_still(args.root, args.still, args.sidecar)
    elif args.capture_action == 'lookup':
        result = evidence.lookup(args.index, args.camera, args.exposure)
    else:
        left, right = (evidence.Output(evidence.view_path(args.root, bundle, True), args.output)
                       for bundle in (args.before, args.after))
        checks = {}
        if args.reproduce:
            checks['reproduction'] = evidence.reproduce(left, right, args.sample)
        if args.note is not None:
            checks['investigation'] = evidence.check_note(left, right, args.note)
        result = {**evidence.compare(left, right, args.sample, args.linear_range, args.report), **checks}
    _emit(args, {'evidence': result})
    if not args.json:
        print(_json.dumps(result, indent=2, ensure_ascii=False))
    return EXIT_OK


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="ludus", description="Ludus host tooling CLI")
    p.add_argument("--version", action="version", version=f"ludus {__version__}")
    p.add_argument("--json", action="store_true", help="emit a versioned JSON result")
    p.add_argument("--store", help="SDK store root (default: $LUDUS_SDK_STORE or the native user data directory)")
    sub = p.add_subparsers(dest="group", required=True)
    captures = sub.add_parser("capture", help="export and verify detached native GPU captures")
    capture_actions = captures.add_subparsers(dest="capture_action", required=True)
    run_capture = capture_actions.add_parser("run", help="launch an SDK app for one frame capture")
    run_capture.add_argument("--tool", choices=("metal", "external"), default="external",
                             help="enable Metal at startup or use the producer's existing capture environment")
    run_capture.add_argument("bundle", metavar="destination")
    run_capture.add_argument("program", nargs=argparse.REMAINDER, help="executable and its arguments")
    run_capture.set_defaults(func=cmd_capture)
    pack_capture = capture_actions.add_parser("pack", help="copy a completed capture into a fresh directory")
    pack_capture.add_argument("manifest")
    pack_capture.add_argument("bundle")
    pack_capture.add_argument("--evidence", type=Path, help="producer receipt with the captured shader and input hashes")
    pack_capture.set_defaults(func=cmd_capture)
    verify_capture = capture_actions.add_parser("verify", help="check identities and locate the native viewer artifact")
    verify_capture.add_argument("bundle")
    verify_capture.set_defaults(func=cmd_capture)
    note_capture = capture_actions.add_parser("note", help="write a handoff note citing one verified capture bundle")
    note_capture.add_argument("bundle")
    note_capture.add_argument("note", help="new note path")
    note_capture.add_argument("--finding", required=True, help="what the capture shows")
    cited = note_capture.add_mutually_exclusive_group(required=True)
    cited.add_argument("--event", type=int, help="viewer event number the finding refers to")
    cited.add_argument("--pass", dest="pass_name", help="labeled pass the finding refers to")
    note_capture.set_defaults(func=cmd_capture_handoff)
    resolve_capture = capture_actions.add_parser("resolve", help="find the capture bundle a handoff note cites")
    resolve_capture.add_argument("note")
    resolve_capture.add_argument("directory", help="directory holding the moved bundles")
    resolve_capture.set_defaults(func=cmd_capture_handoff)
    still_export = capture_actions.add_parser('still-export', help='write a portable RGB still with capture provenance')
    still_export.add_argument('root', type=Path)
    still_export.add_argument('bundle', help='bundle directory relative to the evidence root')
    still_export.add_argument('output', help='verified output descriptor in the bundle')
    still_export.add_argument('still', type=Path)
    still_export.add_argument('--sidecar', type=Path)
    still_export.set_defaults(func=cmd_capture_evidence)
    still_inspect = capture_actions.add_parser('still-inspect', help='recover the exact detached bundle from a still')
    still_inspect.add_argument('root', type=Path)
    still_inspect.add_argument('still', type=Path)
    still_inspect.add_argument('--sidecar', type=Path)
    still_inspect.set_defaults(func=cmd_capture_evidence)
    lookup_capture = capture_actions.add_parser('lookup', help='find recorded outputs by camera and exposure')
    lookup_capture.add_argument('index', type=Path)
    lookup_capture.add_argument('--camera')
    lookup_capture.add_argument('--exposure', type=float)
    lookup_capture.set_defaults(func=cmd_capture_evidence)
    compare_capture = capture_actions.add_parser('compare', help='compare matched outputs in scene-linear units')
    compare_capture.add_argument('root', type=Path)
    compare_capture.add_argument('before', help='bundle directory relative to the evidence root')
    compare_capture.add_argument('after', help='bundle directory relative to the evidence root')
    compare_capture.add_argument('output', help='verified output descriptor shared by the pair')
    compare_capture.add_argument('--sample', type=int, nargs=2, metavar=('X', 'Y'), required=True)
    compare_capture.add_argument('--range', type=float, dest='linear_range', help='± scene-linear range (default: four times the review tolerance)')
    compare_capture.add_argument('--report', type=Path, help='write a standalone HTML report')
    compare_capture.add_argument('--reproduce', action='store_true', help='verify the numeric exposure claim')
    compare_capture.add_argument('--note', type=Path, help='check the producer investigation note')
    compare_capture.set_defaults(func=cmd_capture_evidence)
    graphs = sub.add_parser("render-graph", help="graph contracts and offline shader packages (no GPU execution)").add_subparsers(dest="graph_action", required=True)
    resolve = argparse.ArgumentParser(add_help=False)
    resolve.add_argument("--project", required=True, help="project root directory")
    target = resolve.add_mutually_exclusive_group(required=True)
    target.add_argument("--world", help="project-relative .world.json path")
    target.add_argument("--scene", help="project-relative .luscene.json path")
    resolve.add_argument("--graph", help="allowed graph key, or discovered root path in legacy projects")
    resolve.add_argument("--configuration", help="explicit root configuration ID")
    resolve.set_defaults(func=cmd_render_graph)
    graphs.add_parser("resolve", parents=[resolve], help="resolve project graph choices for a World or standalone scene")
    graphs.add_parser("resolve-scripts", parents=[resolve], help="check render script grants without running scripts")
    graphs.add_parser("compile-variables", parents=[resolve], help="emit a native header for the selected variable grants")
    scripts = graphs.add_parser("save-scripts", help="preview render declarations and extract literal C++ metadata from a stdin draft")
    scripts.add_argument("--project", required=True)
    scripts.add_argument("--apply", action="store_true", help="atomically replace ludus.render-scripts.json")
    scripts.set_defaults(func=cmd_render_graph)
    session = graphs.add_parser("describe-scripts",
                                help="check an Editor script draft from stdin and list bindable endpoints, without running it")
    session.add_argument("graph", help="root .lurender.json, saved or staged")
    session.add_argument("--root", help="package directory for imports (default: the graph's directory)")
    session.add_argument("--project", required=True, help="project root directory")
    session.add_argument("--configuration", help="explicit root configuration ID")
    session.set_defaults(func=cmd_render_graph)
    save_base = graphs.add_parser("save-baseline",
                                  help="save a frozen render result baseline under render_baselines/")
    save_base.add_argument("--project", required=True, help="project root directory")
    save_base.add_argument("--name", help="explicit baseline name (overrides payload name)")
    save_base.add_argument("--replace", action="store_true", help="allow replacing an existing baseline")
    save_base.add_argument("--capture-manifest", help="project-relative comparison.json to link")
    save_base.add_argument("--input", help="JSON payload file (defaults to stdin)")
    save_base.set_defaults(func=cmd_render_graph)
    list_base = graphs.add_parser("list-baselines", help="list saved render result baselines in a project")
    list_base.add_argument("--project", required=True, help="project root directory")
    list_base.set_defaults(func=cmd_render_graph)
    compare_base = graphs.add_parser("compare-baseline",
                                     help="replay a comparison against a saved baseline without rendering")
    compare_base.add_argument("--project", required=True, help="project root directory")
    compare_base.add_argument("--baseline", required=True, help="saved baseline name or file path")
    compare_base.add_argument("--candidate", required=True, help="candidate JSON file path or '-' for stdin")
    compare_base.add_argument("--allow-method", action="append", help="allow an explicit method ID change")
    compare_base.add_argument("--abs-tol", action="append", metavar="FIELD=VALUE",
                              help="display-only absolute tolerance override")
    compare_base.add_argument("--rel-tol", action="append", metavar="FIELD=VALUE",
                              help="display-only relative tolerance override")
    compare_base.add_argument("--min-denom", action="append", metavar="FIELD=VALUE",
                              help="display-only minimum denominator override")
    compare_base.add_argument("--report", help="write JSON comparison report without touching the baseline")
    compare_base.set_defaults(func=cmd_render_graph)
    callbacks = graphs.add_parser("compile-callbacks", parents=[resolve],
                                  help="write typed C++ views and the static registry of the selected render callbacks")
    callbacks.add_argument("--output", required=True, help="directory that receives only generated files")
    callbacks = graphs.add_parser("describe-callbacks", help="list render callbacks, variables and their owners")
    callbacks.add_argument("--project", required=True, help="project root directory")
    callbacks.set_defaults(func=cmd_render_graph)
    callbacks = graphs.add_parser("edit-callbacks", help="preview one render callback edit from JSON on stdin")
    callbacks.add_argument("--project", required=True, help="project root directory")
    callbacks.add_argument("--apply", action="store_true", help="save the edit and create its new source files")
    callbacks.set_defaults(func=cmd_render_graph)
    save = graphs.add_parser("save-bindings", help="validate and save ludus.rendering.json from UTF-8 stdin")
    save.add_argument("--project", required=True, help="project root directory")
    save.set_defaults(func=cmd_render_graph)
    describe = graphs.add_parser("describe-bindings",
                                 help="report saved bindings, root configurations, Worlds, scenes and a first-setup proposal")
    describe.add_argument("--project", required=True, help="project root directory")
    describe.set_defaults(func=cmd_render_graph)
    layout = graphs.add_parser("buffer-layout", help="reflect the storage stride of one Buffer struct")
    layout.add_argument("manifest")
    layout.add_argument("--root", required=True)
    layout.add_argument("--source", required=True)
    layout.add_argument("--type", required=True)
    layout.add_argument("--helper")
    layout.add_argument("--compiler")
    layout.add_argument("--project")
    layout.add_argument("--tooling-root")
    layout.add_argument("--store", default=argparse.SUPPRESS)
    layout.set_defaults(func=cmd_render_graph)
    context = graphs.add_parser("shader-context", help="stage a LUSL or Slang source context for shader assistance")
    context.add_argument("manifest")
    context.add_argument("output", help="separate owned temporary directory")
    context.add_argument("--source", required=True, help="package-relative editable source")
    context.add_argument("--draft-stdin", action="store_true", help="read an immutable captured package from stdin into a new temporary --root")
    context.add_argument("--context", help="explicit linked program identity")
    context.add_argument("--root")
    context.add_argument("--helper")
    context.add_argument("--compiler")
    context.add_argument("--project")
    context.add_argument("--tooling-root")
    context.add_argument("--store", default=argparse.SUPPRESS)
    context.set_defaults(func=cmd_render_graph)
    providers = graphs.add_parser("providers",
                                  help="list the query providers a package can bind, with rejections and evidence")
    providers.add_argument("manifest", help="the package's .lushader.json build manifest")
    providers.add_argument("--build-directory", help="build output whose current generation supplies compiled evidence")
    providers.add_argument("--draft-stdin", action="store_true",
                           help="read an immutable captured package from stdin into a new temporary --root")
    providers.add_argument("--root")
    providers.add_argument("--helper", help="shader helper directory of an SDK, instead of --project")
    providers.add_argument("--project")
    providers.add_argument("--tooling-root")
    providers.add_argument("--store", default=argparse.SUPPRESS)
    providers.set_defaults(func=cmd_render_graph)
    target = graphs.add_parser("shader-target",
                               help="compile one shader program context to target text with its source line map")
    target.add_argument("manifest")
    target.add_argument("output", help="separate owned temporary directory")
    target.add_argument("--source", required=True, help="package-relative Slang or LUSL source or header")
    target.add_argument("--draft-stdin", action="store_true", help="read an immutable captured package from stdin into a new temporary --root")
    target.add_argument("--context", help="explicit linked program identity")
    target.add_argument("--target", default="metal", choices=("metal", "wgsl", "spirv", "glsl", "dxil"),
                        help="target whose code and source line map to show; SPIR-V and DXIL are shown as assembly")
    target.add_argument("--validator", help="pinned spirv-val, required for spirv and glsl without --project")
    target.add_argument("--spirv-cross", help="verified SPIRV-Cross for glsl")
    target.add_argument("--dxc-path", help="directory of the pinned Windows DXC libraries for dxil")
    target.add_argument("--root")
    target.add_argument("--helper")
    target.add_argument("--compiler")
    target.add_argument("--project")
    target.add_argument("--tooling-root")
    target.add_argument("--store", default=argparse.SUPPRESS)
    target.set_defaults(func=cmd_render_graph)
    new_graph = graphs.add_parser("new", help="create an editable render graph package in a new directory")
    new_graph.add_argument("destination")
    new_graph.add_argument("--template", choices=("raster", "forward-lit", "restir-di", "visibility-buffer",
                                                   "opaque-material-resolve", "secondary-ray-starter", "visibility-secondary-rays", "hybrid-shadows", "hybrid-reflections",
                                                   "hybrid-indirect-diffuse", "tiled-vbuffer-nee", "compute-ray-tracing",
                                                   "mixed-geometry", "virtual-detector", "simple-compute-ray-tracing", "veach-guibas-mis", "line-sampling",
                                                   "ris-projected-solid-angle", "salesin-jarosz-lines",
                                                   "polygonal-light-sampling", "slice-sampling-luminaire", "rough-pair-slice",
                                                   "steinberg-plt", "steinberg-physical-optics", "wave-tracing",
                                                   "wave-ray-tracing",
                                                   "restir-gi", "rao-blackwell-mh", "guided-restir-fg-plus", "conditional-restir",
                                                   "one-more-vertex-nee", "light-transformer"),
                           default="raster",
                           help="built-in editable render graph template")
    new_graph.add_argument("--output", choices=("presentation", "offscreen", "depth"), default="presentation")
    new_graph.add_argument("--renderer-static", action="store_true", help="also create Renderer-compatible shader sources")
    new_graph.add_argument("--profiles", nargs="+", choices=("spirv", "wgsl", "metal", "glsl", "dxil"),
                           help="explicit shader targets for --renderer-static")
    new_graph.set_defaults(func=cmd_render_graph)
    update_template = graphs.add_parser("update-template", help="preview/apply a conservative copied ReSTIR shader upgrade; custom edits are retained")
    update_template.add_argument("manifest", help="existing .lushader.json; save and close its editor graph first")
    update_template.add_argument("--apply", action="store_true", help="back up unedited old sources and publish the upgrade")
    update_template.set_defaults(func=cmd_render_graph)
    migrate_arguments = graphs.add_parser(
        "migrate-arguments", help="preview the rewrite of LUSL calls from before directional arguments; --write publishes it")
    migrate_arguments.add_argument("manifest", help="existing .lushader.json; save and close its editor sources first")
    migrate_arguments.add_argument("--write", action="store_true", help="replace the previewed package sources")
    migrate_arguments.add_argument("--keep-parameter-names", action="store_true",
                                   help="rewrite calls only; the strict style then reports the out and inout "
                                        "prefixes that the package's own parameter names keep")
    migrate_arguments.add_argument("--root")
    migrate_arguments.add_argument("--helper")
    migrate_arguments.add_argument("--compiler")
    migrate_arguments.add_argument("--project")
    migrate_arguments.add_argument("--tooling-root")
    migrate_arguments.add_argument("--store", default=argparse.SUPPRESS)
    migrate_arguments.set_defaults(func=cmd_render_graph)
    migrate_pipelines = graphs.add_parser("migrate-pipelines", help="print a converted version-2 document; never rewrites sources or imports")
    migrate_pipelines.add_argument("graph")
    migrate_pipelines.add_argument("--manifest", required=True, help="explicit sibling build manifest")
    migrate_pipelines.set_defaults(func=cmd_render_graph)
    for action in ("validate", "dump"):
        graph = graphs.add_parser(action)
        graph.add_argument("graph", help="saved .lurender.json root graph")
        graph.add_argument("--root", help="graph package root; imports are relative to it (default: root file directory)")
        graph.add_argument("--configuration", help="select an explicitly declared root configuration")
        if action == "validate":
            graph.add_argument("--library", action="store_true", help="inspect all library interfaces; bindings require a containing graph")
        else:
            graph.add_argument("--resource-uses", action="store_true",
                               help="include the logical resource-use summary in JSON output (always shown in text)")
        graph.set_defaults(func=cmd_render_graph)
    cook_bindings = graphs.add_parser("cook-bindings", help="cook each World or direct scene's admitted graph "
                                      "choices into a portable versioned table (WB4); never changes project files")
    cook_bindings.add_argument("output", help="owned output tree: graph build trees, generations and current.json")
    cook_bindings.add_argument("--project", required=True, help="project root directory")
    cook_bindings.add_argument("--world", action="append", help="include this project-relative World (repeatable); "
                               "default: every saved World and bound scene")
    cook_bindings.add_argument("--scene", action="append", help="include this project-relative direct scene (repeatable)")
    cook_bindings.add_argument("--graph", help="cook only this allowed graph key for the one named target")
    cook_bindings.add_argument("--configuration", help="cook only this root configuration for the one named target")
    cook_bindings.add_argument("--presented-generation",
                               help="graph generation or build tree the viewport presented; cooks that single choice")
    cook_bindings.add_argument("--profile", choices=("spirv", "wgsl", "metal", "glsl", "dxil"),
                               help="require every cooked artifact to carry this shader profile")
    cook_bindings.add_argument("--shipping", action="store_true", help="remove Development render scripts and the "
                               "exports only they read; reject Required ones that depend on them")
    cook_bindings.add_argument("--script-tools", help="directory with the Luau profile.json and bin of the player's "
                               "SDK (default: share/Ludus/behavior of the project's SDK)")
    cook_bindings.add_argument("--helper", help="installed SDK shader helper override")
    cook_bindings.add_argument("--compiler", help="pinned Slang executable override")
    cook_bindings.add_argument("--validator", help="pinned spirv-val")
    cook_bindings.add_argument("--spirv-cross", help="verified SPIRV-Cross")
    cook_bindings.add_argument("--dxc-path", help="directory of the pinned dxcompiler.dll and dxil.dll")
    cook_bindings.add_argument("--worker-socket", help="existing headless native shader worker endpoint")
    cook_bindings.add_argument("--tooling-root", help="trusted checkout with prepared shader tools")
    cook_bindings.add_argument("--store", default=argparse.SUPPRESS, help="SDK store (default: LUDUS_SDK_STORE or user data directory)")
    cook_bindings.set_defaults(func=cmd_render_graph)
    verify_bindings = graphs.add_parser("verify-bindings", help="verify a bound graph generation or the current one "
                                        "of an output tree, and optionally admit one request")
    verify_bindings.add_argument("package")
    selected = verify_bindings.add_mutually_exclusive_group()
    selected.add_argument("--world", help="project-relative World to admit a choice for")
    selected.add_argument("--scene", help="project-relative direct scene to admit a choice for")
    verify_bindings.add_argument("--graph", help="requested graph key (default: the target's default)")
    verify_bindings.add_argument("--configuration", help="requested configuration")
    verify_bindings.set_defaults(func=cmd_render_graph)
    new_build = graphs.add_parser("new-build", help="save explicit RG1 build sources next to a root graph")
    new_build.add_argument("graph")
    new_build.add_argument("--profiles", nargs="+", choices=("spirv", "wgsl", "metal", "glsl", "dxil"), required=True)
    new_build.add_argument("--root", help="containing graph/source package root")
    new_build.add_argument("--renderer-static", action="store_true", help="author the six-location Renderer static/instance profile")
    new_build.set_defaults(func=cmd_render_graph)
    for action in ("build", "watch"):
        build_graph = graphs.add_parser(action, help="headless shader package build and optional runtime publication")
        build_graph.add_argument("manifest", help=".lushader.json manifest; sibling .lurender.json root")
        build_graph.add_argument("output", help="owned build tree, cache and immutable generations")
        build_graph.add_argument("--root", help="source package root (default: manifest directory)")
        build_graph.add_argument("--helper", required=action == "watch", help="installed SDK shader helper override")
        build_graph.add_argument("--compiler", required=action == "watch", help="pinned Slang executable override")
        if action == "build":
            build_graph.add_argument("--trace-shader-stages", action="store_true",
                                     help="include bounded shader stage timing in the command result")
            build_graph.add_argument("--shader-debug", action="store_true",
                                     help="request standard shader debug information at the default optimization level")
            build_graph.add_argument("--project", help="resolve the SDK and shader tools selected by this project")
            build_graph.add_argument("--tooling-root", help="trusted checkout with prepared shader tools")
            build_graph.add_argument("--store", default=argparse.SUPPRESS, help="SDK store (default: LUDUS_SDK_STORE or user data directory)")
        build_graph.add_argument("--validator", help="pinned spirv-val; required for spirv/glsl")
        build_graph.add_argument("--spirv-cross", help="verified SPIRV-Cross; required for glsl")
        build_graph.add_argument("--dxc-path", help="directory of the pinned dxcompiler.dll and dxil.dll; required for dxil")
        build_graph.add_argument("--bounds-checks", action="store_true",
                                 help="report development LUSL ray invocation bounds failures")
        build_graph.add_argument("--worker-socket", help="existing headless native shader worker endpoint")
        build_graph.set_defaults(func=cmd_render_graph)
        build_graph.add_argument("--runtime-package", help="atomically cook/publish a reloadable .lurgrt generation")
        build_graph.add_argument("--configuration", default="Default")
    capture_graph = graphs.add_parser("ray-path-capture",
        help="compile the editor-only ray path capture variant of a published generation from its saved sources")
    capture_graph.add_argument("generation", help="immutable generation or build tree with current.json")
    capture_graph.add_argument("output", help="owned build tree for the capture variant, outside the generation")
    capture_graph.add_argument("destination", help="diagnostic ray path capture package destination")
    capture_graph.add_argument("--configuration", default="Default")
    capture_graph.add_argument("--helper", help="installed SDK shader helper override")
    capture_graph.add_argument("--compiler", help="pinned Slang executable override")
    capture_graph.add_argument("--project", help="resolve the SDK and shader tools selected by this project")
    capture_graph.add_argument("--tooling-root", help="trusted checkout with prepared shader tools")
    capture_graph.add_argument("--store", default=argparse.SUPPRESS, help="SDK store (default: LUDUS_SDK_STORE or user data directory)")
    capture_graph.add_argument("--validator", help="pinned spirv-val; required for spirv/glsl")
    capture_graph.add_argument("--spirv-cross", help="verified SPIRV-Cross; required for glsl")
    capture_graph.add_argument("--dxc-path", help="directory of the pinned DXC libraries")
    capture_graph.add_argument("--worker-socket", help="existing headless native shader worker endpoint")
    capture_graph.set_defaults(func=cmd_render_graph, root=None)
    profile_graph = graphs.add_parser("capture-profile",
        help="compile the frame capture profile of a published generation from its saved sources; "
             "reports a null capture_profile when the graph declares no larger capture budget")
    profile_graph.add_argument("generation", help="immutable generation or build tree with current.json")
    profile_graph.add_argument("output", help="owned build tree for the capture profile, outside the generation")
    profile_graph.add_argument("destination", help="frame capture profile package (.lurgcp) destination")
    profile_graph.add_argument("--configuration", default="Default")
    profile_graph.add_argument("--helper", help="installed SDK shader helper override")
    profile_graph.add_argument("--compiler", help="pinned Slang executable override")
    profile_graph.add_argument("--project", help="resolve the SDK and shader tools selected by this project")
    profile_graph.add_argument("--tooling-root", help="trusted checkout with prepared shader tools")
    profile_graph.add_argument("--store", default=argparse.SUPPRESS, help="SDK store (default: LUDUS_SDK_STORE or user data directory)")
    profile_graph.add_argument("--validator", help="pinned spirv-val; required for spirv/glsl")
    profile_graph.add_argument("--spirv-cross", help="verified SPIRV-Cross; required for glsl")
    profile_graph.add_argument("--dxc-path", help="directory of the pinned DXC libraries")
    profile_graph.add_argument("--worker-socket", help="existing headless native shader worker endpoint")
    profile_graph.set_defaults(func=cmd_render_graph, root=None)
    library_graph = graphs.add_parser("capture-library",
        help="compile a frame capture package for one library configuration output of a published generation "
             "from its saved sources; the generation and its runtime package are left unchanged")
    library_graph.add_argument("generation", help="immutable generation or build tree with current.json")
    library_graph.add_argument("output", help="owned build tree for the library capture, outside the generation")
    library_graph.add_argument("destination", help="capture runtime package (.lurgrt); a capture profile is "
                               "written beside it as .lurgcp when the graph declares a larger capture budget")
    library_graph.add_argument("--library", required=True, help="package-relative library graph, such as "
                               "PointLineMis.lurender.json")
    library_graph.add_argument("--library-configuration", required=True, help="configuration of that library")
    library_graph.add_argument("--library-output", required=True, help="ColorTexture output of that configuration")
    library_graph.add_argument("--root-configuration", action="store_true",
                               help="cook the saved root configuration and use its existing Export")
    library_graph.add_argument("--helper", help="installed SDK shader helper override")
    library_graph.add_argument("--compiler", help="pinned Slang executable override")
    library_graph.add_argument("--project", help="resolve the SDK and shader tools selected by this project")
    library_graph.add_argument("--tooling-root", help="trusted checkout with prepared shader tools")
    library_graph.add_argument("--store", default=argparse.SUPPRESS, help="SDK store (default: LUDUS_SDK_STORE or user data directory)")
    library_graph.add_argument("--validator", help="pinned spirv-val; required for spirv/glsl")
    library_graph.add_argument("--spirv-cross", help="verified SPIRV-Cross; required for glsl")
    library_graph.add_argument("--dxc-path", help="directory of the pinned DXC libraries")
    library_graph.add_argument("--worker-socket", help="existing headless native shader worker endpoint")
    library_graph.set_defaults(func=cmd_render_graph, root=None)
    verify_graph = graphs.add_parser("verify-package", help="verify complete generation inventory without shader tools")
    verify_graph.add_argument("package")
    verify_graph.set_defaults(func=cmd_render_graph)
    run_graph = graphs.add_parser("run", help="run a trusted configuration headlessly and export raw frames")
    run_graph.add_argument("manifest", help="trusted .lushader.json with a sibling .lurender.json")
    run_graph.add_argument("output", help="new directory for the complete capture")
    run_graph.add_argument("--executor", choices=("cpu",), required=True, help="explicit single-device execution")
    run_graph.add_argument("--sdk", required=True, help="native installed SDK prefix")
    run_graph.add_argument("--compiler", required=True, help="pinned slangc executable")
    run_graph.add_argument("--configuration", default="Default")
    run_graph.add_argument("--frames", type=int, default=1)
    run_graph.add_argument("--width", type=int, default=640)
    run_graph.add_argument("--height", type=int, default=480)
    run_graph.add_argument("--reset-at", type=int, help="restart history on this one-based frame")
    run_graph.add_argument("--trust-source", action="store_true",
                           help="allow compiling and executing this source as native code with your privileges")
    run_graph.set_defaults(func=cmd_render_graph)
    build_cpu_graph = graphs.add_parser("build-cpu", help="build offline CPU shader artifacts for one selected configuration")
    build_cpu_graph.add_argument("manifest", help=".lushader.json manifest; sibling .lurender.json root")
    build_cpu_graph.add_argument("output", help="owned CPU build tree, cache and immutable generations")
    build_cpu_graph.add_argument("--configuration", default="Default")
    build_cpu_graph.add_argument("--root", help="source package root (default: manifest directory)")
    build_cpu_graph.add_argument("--helper", required=True, help="installed SDK shader helper directory")
    build_cpu_graph.add_argument("--compiler", required=True, help="pinned Slang executable")
    build_cpu_graph.add_argument("--bounds-checks", action="store_true",
                                 help="report development LUSL ray invocation bounds failures")
    build_cpu_graph.set_defaults(func=cmd_render_graph)
    verify_cpu_graph = graphs.add_parser("verify-cpu-package", help="verify CPU artifact package integrity without trusting or loading code")
    verify_cpu_graph.add_argument("package")
    verify_cpu_graph.set_defaults(func=cmd_render_graph)
    emit_graph = graphs.add_parser("emit-runtime", help="emit a numeric Renderer header from a verified static package")
    emit_graph.add_argument("package", help="immutable generation or build tree with current.json")
    emit_graph.add_argument("output", help="generated .h destination")
    emit_graph.add_argument("--configuration", default="Default")
    emit_graph.add_argument("--name", default="DefaultGraph")
    emit_graph.set_defaults(func=cmd_render_graph)
    cook_graph = graphs.add_parser("cook-runtime", help="write a runtime-loadable generation for atomic activation (RG3)")
    cook_graph.add_argument("package", help="immutable generation or build tree with current.json")
    cook_graph.add_argument("output", help="generated .lurgrt destination")
    cook_graph.add_argument("--configuration", default="Default")
    cook_graph.set_defaults(func=cmd_render_graph)
    diff_graph = graphs.add_parser("schema-diff", help="compare schemas/layouts of two cooked generations (RG3)")
    diff_graph.add_argument("old")
    diff_graph.add_argument("new")
    diff_graph.set_defaults(func=cmd_render_graph)
    migrate_graph = graphs.add_parser("migrate", help="report migrated Uniform values; never writes sources (RG3)")
    migrate_graph.add_argument("old")
    migrate_graph.add_argument("new")
    migrate_graph.add_argument("--values", required=True, help="JSON schema -> field -> numbers")
    migrate_graph.add_argument("--defaults", help="JSON explicit defaults for added/changed fields")
    migrate_graph.set_defaults(func=cmd_render_graph)
    device = sub.add_parser("device", help="Play on Device demo packages").add_subparsers(dest="device_action", required=True)
    prepare_device = device.add_parser("prepare", help="cook a World view and a project render graph for a device; "
                                                       "never changes project files or launch settings")
    prepare_device.add_argument("project", help="project directory")
    prepare_device.add_argument("output", help="demo output tree: immutable generations and current.json")
    prepare_device.add_argument("--world", required=True, help="project-relative World")
    prepare_device.add_argument("--camera", required=True,
                                help="camera JSON: eye, target and up in world units, fov in radians, drawable width and height")
    prepare_device.add_argument("--graph", required=True, help="project-relative .lushader.json build manifest")
    prepare_device.add_argument("--graph-root", help="project-relative graph package root (default: manifest directory)")
    prepare_device.add_argument("--configuration", default="Default")
    prepare_device.add_argument("--target", default="ipados-metal", choices=("ipados-metal",))
    prepare_device.add_argument("--applied-world", help="frozen World document with applied unsaved edits")
    prepare_device.add_argument("--presented-generation", help="graph generation or build tree the viewport presented")
    prepare_device.add_argument("--editor", help="absolute Ludus Editor executable that captures the World")
    prepare_device.add_argument("--helper", help="installed SDK shader helper override")
    prepare_device.add_argument("--compiler", help="pinned Slang executable override")
    prepare_device.add_argument("--validator", help="pinned spirv-val")
    prepare_device.add_argument("--spirv-cross", help="verified SPIRV-Cross")
    prepare_device.add_argument("--worker-socket", help="existing headless native shader worker endpoint")
    prepare_device.add_argument("--tooling-root", help="trusted checkout with prepared shader tools")
    prepare_device.set_defaults(func=cmd_device)
    verify_device = device.add_parser("verify", help="verify a demo generation or the current one of an output tree")
    verify_device.add_argument("package")
    verify_device.set_defaults(func=cmd_device)
    tools = sub.add_parser("tools", help="explicitly acquire optional host tools").add_subparsers(dest="cmd", required=True)
    butler = tools.add_parser("install-butler", help="download the pinned host butler executable; never logs in or uploads")
    butler.add_argument("destination", help="directory for butler; an existing executable is never replaced")
    butler.set_defaults(func=cmd_install_butler)
    scripts = sub.add_parser("scripts", help="cook project-owned behavior assets").add_subparsers(dest="cmd", required=True)
    cook = scripts.add_parser("cook", help="explicit paired-tool cook; never downloads tools")
    for flag in ("contract", "package", "output", "profile", "compiler", "analyzer"):
        cook.add_argument("--" + flag, required=True)
    cook.add_argument("--catalog", help="content catalog that asset references are checked against")
    cook.set_defaults(func=cmd_scripts_cook)

    sdk = sub.add_parser("sdk", help="manage installed SDKs").add_subparsers(dest="cmd", required=True)
    sdk.add_parser("list").set_defaults(func=cmd_sdk_list)
    inst = sdk.add_parser("install")
    inst.add_argument("--archive", help="install a local SDK archive")
    inst.add_argument("--version", help="install a release from --catalog")
    inst.add_argument("--catalog", help="release catalog JSON (required with --version)")
    inst.add_argument("--target", default="linux-x64")
    inst.add_argument("--flavor", default="development")
    inst.add_argument("--digest", help="expected sha256 of the archive")
    inst.add_argument("--repair", action="store_true")
    inst.set_defaults(func=cmd_sdk_install)
    rm = sdk.add_parser("remove")
    rm.add_argument("--digest", required=True)
    rm.add_argument("--force", action="store_true", help="remove even when a project still selects this SDK")
    rm.set_defaults(func=cmd_sdk_remove)
    prune = sdk.add_parser("prune", help="list (or with --apply remove) store SDKs no project selects")
    prune.add_argument("--apply", action="store_true", help="remove the listed SDKs; without it nothing changes")
    prune.add_argument("--force", action="store_true",
                       help="also remove SDKs a project still selects and release SDKs a lock may select")
    prune.set_defaults(func=cmd_sdk_prune)

    proj = sub.add_parser("project", help="create and operate projects").add_subparsers(dest="cmd", required=True)
    cr = proj.add_parser("create")
    cr.add_argument("destination")
    cr.add_argument("--name", required=True)
    cr.add_argument("--template", default="minimal", choices=[name for name, _ in available_templates()],
                    help="minimal: a C++ application; first-person: the same project with a playable room")
    cr.add_argument("--engine", help="exact engine release")
    cr.add_argument("--sdk", help="local SDK prefix (recorded only in ignored local settings)")
    cr.add_argument("--components", help="comma-separated public modules to link")
    cr.add_argument("--profile", help="default preset")
    cr.add_argument("--tools", help="verify setup/build/tests using this prepared tooling checkout before publishing")
    cr.add_argument("--release", action="store_true", help="include native release configuration/install rules")
    cr.add_argument("--itch-target", help="optional username/game for offline release planning")
    cr.add_argument("--ci", choices=("github",), help="also add a GitHub Actions build/test workflow")
    cr.add_argument("--tools-ref", help="Ludus commit the generated workflow installs host tools from (with --ci)")
    cr.add_argument("--platform", choices=PLATFORMS, action="append",
                    help="native target platform; repeat for several. With --ci, each gets a build job. "
                         "Defaults to this host's platform")
    cr.set_defaults(func=cmd_project_create)

    for name, func in (("configure", cmd_project_configure), ("build", cmd_project_build), ("run", cmd_project_run)):
        sp = proj.add_parser(name)
        sp.add_argument("project")
        sp.add_argument("--profile")
        sp.add_argument("--sdk", help="per-operation local SDK override")
        sp.set_defaults(func=func)

    for action in ("check", "repair", "update"):
        setup = proj.add_parser(action, help="check or verify local CMake setup")
        setup.add_argument("project")
        setup.add_argument("--tools", required=True, help="trusted prepared Ludus tooling checkout")
        setup.add_argument("--sdk")
        setup.add_argument("--profile", help="native profile to check/repair (defaults to the project descriptor)")
        setup.add_argument("--web-sdk")
        if action != "check":
            setup.add_argument("--no-web", action="store_true", help="repair desktop builds only; clear saved browser setup")
        setup.set_defaults(func=cmd_project_setup)

    eng = proj.add_parser("engine")
    eng.add_argument("project")
    eng.add_argument("--sdk")
    eng.add_argument("--clear-override", action="store_true")
    eng.add_argument("--to-store", action="store_true",
                     help="copy the selected local engine install into the shared SDK store and select the copy")
    eng.add_argument("--status", action="store_true", help="compare the selected install with --tools' revision")
    eng.add_argument("--list", action="store_true", help="list the --tools checkout's engine installs and compatible shared SDK store entries")
    eng.add_argument("--tools", help="trusted Ludus tooling checkout (for --status and --list)")
    eng.add_argument("--profile")
    eng.set_defaults(func=cmd_project_engine)

    mig = proj.add_parser("migrate")
    mig.add_argument("project")
    mig.add_argument("--engine", required=True)
    mig.add_argument("--components")
    mig.set_defaults(func=cmd_project_migrate)

    pkg = proj.add_parser("package", help="build a native Release package, or verify an existing package")
    pkg.add_argument("project", help="project path, or the literal 'verify'")
    pkg.add_argument("package", nargs="?")
    pkg.add_argument("--profile")
    pkg.add_argument("--version")
    pkg.add_argument("--sdk", help="explicit Release SDK override")
    pkg.add_argument("--editor", help="absolute Editor executable for macos-world-release")
    pkg.set_defaults(func=cmd_package_dispatch)

    setup = proj.add_parser("release", help="set up release files for an existing project").add_subparsers(dest="release_action", required=True)
    init = setup.add_parser("init")
    init.add_argument("project")
    init.add_argument("--platform", choices=("linux-x64", "macos", "web"), default="macos" if sys.platform == "darwin" else "linux-x64")
    init.add_argument("--itch-target")
    init.add_argument("--tools-ref")
    init.add_argument("--build-command-json", type=_json.loads, help="project bootstrap argv as a JSON array, without a shell")
    init.set_defaults(func=cmd_release_init)

    ci = proj.add_parser("ci", help="set up continuous integration for an existing project").add_subparsers(dest="ci_action", required=True)
    ci_init = ci.add_parser("init", help="add a GitHub Actions build/test workflow; never overwrites edited files")
    ci_init.add_argument("project")
    ci_init.add_argument("--provider", choices=("github",), default="github")
    ci_init.add_argument("--platform", choices=PLATFORMS, action="append",
                         help="runner platform; repeat for one build job per platform (defaults to the project's "
                              "recorded target platforms, else its preset family and this host's macOS "
                              "architecture)")
    ci_init.add_argument("--tools-ref", required=True, help="Ludus commit the workflow installs host tools from")
    ci_init.add_argument("--refresh", action="store_true",
                         help="replace .github/workflows/ci.yml with the current generator's workflow if nobody "
                              "has edited it since it was generated")
    ci_init.set_defaults(func=cmd_ci_init)
    ci_pin = ci.add_parser("pin", help="move the project's CI to another Ludus commit, for example after an "
                                       "engine update; never overwrites an edited workflow")
    ci_pin.add_argument("project")
    ci_pin.add_argument("--tools-ref", required=True,
                        help="40-character Ludus commit CI builds against; a promoted main commit installs "
                             "published SDKs, any other commit builds the SDK from source")
    ci_pin.add_argument("--refresh", action="store_true",
                        help="also replace .github/workflows/ci.yml with the current generator's workflow while "
                             "nobody has edited it; an edited workflow is a Conflict that changes nothing")
    ci_pin.add_argument("--offline", action="store_true",
                        help="skip reading the published-SDK release for the commit")
    ci_pin.set_defaults(func=cmd_ci_pin)

    targets = proj.add_parser("platforms", help="show or change the project's target platforms and its "
                                                "generated CI jobs")
    targets.add_argument("project")
    targets.add_argument("--add", choices=PLATFORMS, action="append", help="target this platform; repeatable")
    targets.add_argument("--remove", choices=PLATFORMS, action="append",
                         help="stop targeting this platform; repeatable")
    targets.set_defaults(func=cmd_project_platforms)

    ci_worlds = ci.add_parser("check-world-assets", help="verify cooked scene assets for all saved Worlds")
    ci_worlds.add_argument("project")
    ci_worlds.set_defaults(func=cmd_check_world_assets)

    publish = proj.add_parser("publish", help="inspect an offline upload plan").add_subparsers(dest="action", required=True)
    plan = publish.add_parser("plan")
    plan.add_argument("project")
    plan.add_argument("--package", required=True)
    plan.add_argument("--destination", required=True)
    plan.add_argument("--allow-local-inputs", action="store_true")
    plan.set_defaults(func=cmd_publish_plan)

    upload = publish.add_parser("upload", help="explicitly upload a verified package to itch.io")
    upload.add_argument("project")
    upload.add_argument("--package", required=True)
    upload.add_argument("--destination", required=True)
    upload.add_argument("--allow-local-inputs", action="store_true")
    upload.add_argument("--expected-digest")
    upload.add_argument("--itch-target", help="destination for projects configured through a CI variable")
    upload.set_defaults(func=cmd_publish_upload)
    return p


def main(argv: Optional[list[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except ToolingError as exc:
        if getattr(args, "json", False):
            error = {"code": exc.code, "message": exc.message}
            if exc.location is not None:
                error["location"] = exc.location
            if exc.diagnostics is not None:
                error["diagnostics"] = exc.diagnostics
            print(_json.dumps({"schema": 1, "error": error}))
        else:
            if exc.diagnostics:
                for diagnostic in exc.diagnostics:
                    print(f"{diagnostic.get('severity', 'error')} [{diagnostic.get('code', exc.code)}]: {diagnostic['message']}", file=sys.stderr)
                    for label in ('expected', 'actual', 'repair'):
                        if label in diagnostic:
                            print(f"  {label.capitalize()}: {diagnostic[label]}", file=sys.stderr)
            else:
                print(f"error [{exc.code}]: {exc.message}", file=sys.stderr)
        return _exit_for_code(exc.code)
    except (OSError, ValueError) as exc:
        if getattr(args, "json", False):
            print(_json.dumps({"schema": 1, "error": {"code": "OperationFailed", "message": str(exc)}}))
        else:
            print(f"error [OperationFailed]: {exc}", file=sys.stderr)
        return EXIT_FAILED
    except KeyboardInterrupt:
        return EXIT_CANCELLED


if __name__ == "__main__":
    raise SystemExit(main())
