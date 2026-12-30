"""Cross-check D8 guest records against public archives on the signing workstation."""
from __future__ import annotations

import re
from pathlib import Path

from .package_verify import file_digest
from .release_model import DIGEST, fail, fields, read_json, string
from .windows_distribution import PENDING_QUALIFICATION, verify_distribution

BASE_FIELDS = {"snapshot", "clone", "startedUtc", "windowsBuild", "runtime",
               "cleanBaselineConfirmed", "archiveSha256", "launch"}
PHASES = ("before", "afterUpgrade", "afterRollback", "afterRemoval")
REQUIREMENT = "https://github.com/The-Ludus-Project/Ludus/issues/1274"


def _text(value, name):
    if string(value, name).strip() != value:
        fail(f"Remove surrounding spaces from {name} and repeat the review.")
    return value


def _run(path, *, upgrade=False):
    run = read_json(path)
    extra = {"previousSha256", *PHASES} if upgrade else set()
    fields(run, BASE_FIELDS | extra, set(), "upgrade run" if upgrade else "fresh run")
    if run["cleanBaselineConfirmed"] is not True:
        fail("Restore the clean Windows snapshot and repeat the run.")
    for key in BASE_FIELDS - {"cleanBaselineConfirmed"}:
        _text(run[key], key)
    return run


def _verify(archive, expected, signtool):
    if file_digest(archive) != expected:
        fail(f"Archive SHA-256 differs for {archive.name}. Repeat the run with the exact archive.")
    manifest = verify_distribution(archive, signtool=signtool)
    if manifest["qualification"] != PENDING_QUALIFICATION:
        fail("Use an unmodified distribution manifest with qualification pending.")
    if manifest["channel"] != "public":
        fail("Use a signed public distribution for D8 evidence.")
    if file_digest(archive) != expected:
        fail("Archive changed during verification. Reacquire it and repeat the review.")
    return manifest


def _identity(manifest, digest):
    inventory = {item["path"]: item["sha256"] for item in manifest["files"]}
    symbols = [{**item, "imageSha256": inventory["payload/" + item["image"]],
                "pdbSha256": inventory[item["pdb"]]} for item in manifest["symbols"]]
    return {"archiveSha256": digest, "revision": manifest["revision"], "kind": manifest["kind"],
            "version": manifest["version"], "entryPoint": manifest["entryPoint"], "symbols": symbols}


def _match_file(manifest, relative, expected):
    for item in manifest["files"]:
        if item["path"] == "payload/" + relative and item["size"] and item["sha256"] == expected:
            return
    fail(f"Staging identity differs for {relative}. Check the reviewed input and rebuild the package.")


def _editor_trace(manifest, trace):
    fields(trace, {"version", "stagingInput", "pluginSha256", "notice", "noticeSha256"}, set(), "Qt trace")
    plugin = (Path(manifest["entryPoint"]).parent / "platforms/qwindows.dll").as_posix()
    _match_file(manifest, plugin, trace["pluginSha256"])
    if plugin not in manifest["images"] or not manifest["images"][plugin]["isDll"]:
        fail("Stage the deployed Qt platform plugin qwindows.dll.")
    owner = next((dep for dep in manifest["dependencies"] if plugin in dep["files"]), None)
    if not owner or owner["version"] != trace["version"] or owner["license"] != trace["notice"]:
        fail("Qt platform plugin version or notice differs. Restore the version-matched staging record.")
    _match_file(manifest, trace["notice"], trace["noticeSha256"])
    return {**trace, "plugin": plugin, "dependency": owner["name"]}


def _game_trace(manifest, trace):
    fields(trace, {"pass", "stagingInput", "dxil", "dxilSha256", "reflection", "reflectionSha256",
                   "expectedOutput"}, set(), "cooked raster trace")
    # The cook may embed both artifacts in the same executable or content pack.
    for key in ("dxil", "reflection"):
        _match_file(manifest, trace[key], trace[key + "Sha256"])
    return trace


def _upgrade(previous, signtool, candidate, fresh, run):
    for key in ("snapshot", "windowsBuild", "runtime"):
        if run[key] != fresh[key]:
            fail(f"Guest {key} differs. Restore two clones of the same baseline.")
    if run["clone"].casefold() == fresh["clone"].casefold():
        fail("Use a separate clone for the side-by-side upgrade.")
    if run["archiveSha256"] != fresh["archiveSha256"] or run["previousSha256"] == run["archiveSha256"]:
        fail("Upgrade archive pair differs. Repeat the upgrade for this exact candidate.")
    old = _verify(previous, run["previousSha256"], signtool)
    if old["kind"] != candidate["kind"]:
        fail("Use the previous release of the same payload kind.")
    for phase in PHASES:
        fields(run[phase], {"saves", "settings", "projects"}, set(), phase)
        for name, value in run[phase].items():
            if not DIGEST.fullmatch(string(value, name)) or value != run["before"][name]:
                fail(f"{phase} differs for {name}. Inspect the external fixture and repeat the upgrade.")
    return {"previous": _identity(old, run["previousSha256"]), "run": run,
            "dataResult": "fixture bytes unchanged after upgrade, rollback and removal"}


def review(args):
    fresh = _run(args.fresh)
    candidate = _verify(args.archive, fresh["archiveSha256"], args.signtool)
    if (not re.fullmatch("[0-9a-f]{40}", args.d7_revision)
            or candidate["sdk"]["source_revision"] != args.d7_revision):
        fail("Use the SDK from the exact D7 revision and record its full commit.")
    result = {"requirement": REQUIREMENT, "d7Revision": args.d7_revision,
              "candidate": _identity(candidate, fresh["archiveSha256"]), "fresh": fresh,
              "qualification": candidate["qualification"]}
    kind = candidate["kind"]
    if kind != "sdk":
        if not args.trace:
            fail(f"Provide the {kind} staging record with --trace.")
        trace = read_json(args.trace)
        for key, value in trace.items():
            _text(value, key)
        result["trace"] = _game_trace(candidate, trace) if kind == "game" else _editor_trace(candidate, trace)
    elif args.trace:
        fail("Use --trace only for an Editor or game archive.")
    if args.previous or args.upgrade or kind == "game":
        if not args.previous or not args.upgrade:
            fail("Supply --previous and --upgrade together for the side-by-side check.")
        result["upgrade"] = _upgrade(args.previous, args.signtool, candidate, fresh, _run(args.upgrade, upgrade=True))
    return result
