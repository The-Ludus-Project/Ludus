#!/usr/bin/env python3
"""Build and publish the prebuilt SDKs of a promoted ``main`` commit.

``.github/workflows/sdk-publish.yml`` runs this script from its trusted ``main``
checkout. The commit being packaged is a second checkout (``--engine``), so an
older promoted commit that predates this script can be published too. The
platform and flavor lists come from ``ludus_tools.published_sdk``; the workflow
names none of them.

Commands, in workflow order:

``plan``       refuse a commit outside ``main``'s history; skip one already published.
``toolchain``  install the pinned official LLVM archive and put it first on PATH.
``build``      build, install and archive one SDK flavor; record its identity.
``manifest``   check every archive and write ``ludus-sdk-release.json``.
``publish``    create release ``sdk-<commit>``: a draft, then archives, manifest, publication.
``changes``    print what changed between two commits; the release notes use the same report.

A published release is never replaced. See
docs/development/project-sdk-workflow.md#prebuilt-sdks-for-promoted-main-commits.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request
from pathlib import Path
from typing import Callable, Optional, Sequence

from ludus_tools import published_sdk
from ludus_tools.world_release import SDK_FEATURE as WORLD_PLAYER_FEATURE

Runner = Callable[..., subprocess.CompletedProcess]

TOOLCHAIN_CONFIG = "config/sdk_toolchain.json"
# Executables init.sh looks up as versioned names first (clang-23, ...).
VERSIONED_TOOLS = ("clang", "clang++", "ld.lld", "clang-format", "clang-tidy", "clangd")
# Ubuntu packages the SDK build needs besides the compiler, which the toolchain archive supplies.
LINUX_PACKAGES = ("python3-venv", "libwayland-dev", "wayland-protocols", "libwayland-bin", "zstd")
_BLOCK = 1024 * 1024


class ReleaseError(Exception):
    """A publication precondition failed; the message says which and how to repair it."""


def run(command: Sequence[str], *, cwd: Optional[Path] = None, env: Optional[dict] = None,
        capture: bool = False) -> subprocess.CompletedProcess:
    print("+ " + " ".join(str(part) for part in command), flush=True)
    return subprocess.run([str(part) for part in command], cwd=cwd, env=env, check=True, text=True,
                          stdout=subprocess.PIPE if capture else None)


def write_github(variable: str, line: str) -> None:
    """Append ``line`` to the GitHub Actions command file named by ``variable``, when there is one."""
    path = os.environ.get(variable)
    if path:
        with open(path, "a", encoding="utf-8") as output:
            output.write(line + "\n")


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as source:
        while block := source.read(_BLOCK):
            digest.update(block)
    return digest.hexdigest()


# --- plan --------------------------------------------------------------------

def require_commit(commit: str) -> str:
    try:
        published_sdk.tag_for(commit)
    except ValueError:
        raise ReleaseError(f"pass a full 40-character commit, not {commit!r}") from None
    return commit


def release_state(repository: str, tag: str, runner: Runner = subprocess.run) -> str:
    """Return ``missing``, ``draft`` or ``published`` for release ``tag``."""
    result = runner(["gh", "release", "view", tag, "--repo", repository, "--json", "isDraft"],
                    text=True, capture_output=True, check=False)
    if result.returncode != 0:
        if "release not found" in (result.stderr or "").lower():
            return "missing"
        raise ReleaseError(f"cannot read release {tag}: {(result.stderr or '').strip()}")
    return "draft" if json.loads(result.stdout).get("isDraft") is True else "published"


def is_main_commit(checkout: Path, commit: str, main_ref: str, runner: Runner = subprocess.run) -> bool:
    result = runner(["git", "-C", str(checkout), "merge-base", "--is-ancestor", commit, main_ref],
                    capture_output=True, text=True, check=False)
    if result.returncode not in (0, 1):
        raise ReleaseError(f"cannot compare {commit} with {main_ref}: {result.stderr.strip()}")
    return result.returncode == 0


def build_matrix() -> dict:
    """Return one build job per platform; each job builds every published flavor in turn."""
    return {"include": [{"platform": name, "runner": runner}
                        for name, (runner, _triple, _family) in published_sdk.PLATFORMS.items()]}


def command_plan(arguments, runner: Runner = subprocess.run) -> int:
    commit = require_commit(arguments.commit)
    tag = published_sdk.tag_for(commit)
    if is_main_commit(Path(arguments.checkout), commit, arguments.main_ref, runner) is False:
        raise ReleaseError(f"{commit} is not in {arguments.main_ref}'s history; only promoted main commits "
                           f"get published SDKs")
    state = release_state(arguments.repository, tag, runner)
    should_build = state != "published"
    message = (f"Release {tag} is already published; it is never replaced." if should_build is False
               else f"Building the published SDKs of {commit} ({state} release {tag}).")
    print(message)
    write_github("GITHUB_STEP_SUMMARY", message)
    write_github("GITHUB_OUTPUT", f"should_build={'true' if should_build else 'false'}")
    write_github("GITHUB_OUTPUT", "matrix=" + json.dumps(build_matrix(), separators=(",", ":")))
    return 0


# --- toolchain ---------------------------------------------------------------

def load_toolchain(config_paths: Sequence[Path], platform: str) -> dict:
    """Return the toolchain archive for ``platform`` from the first config file that exists."""
    for path in config_paths:
        if path.is_file():
            entry = json.loads(path.read_text(encoding="utf-8")).get(platform)
            break
    else:
        raise ReleaseError(f"no {TOOLCHAIN_CONFIG} among {', '.join(str(path) for path in config_paths)}")
    if not isinstance(entry, dict):
        raise ReleaseError(f"{path} names no toolchain for {platform}")
    url, digest, size, version = entry.get("url"), entry.get("sha256"), entry.get("size"), entry.get("llvm")
    root = published_sdk.toolchain_root(url) if isinstance(url, str) else None
    if (root is None or not isinstance(digest, str) or re.fullmatch(r"[0-9a-f]{64}", digest) is None
            or not isinstance(size, int) or not 0 < size <= published_sdk.MAX_TOOLCHAIN_BYTES
            or not isinstance(version, str) or f"LLVM-{version}-" not in root):
        raise ReleaseError(f"{path}: the {platform} toolchain needs an official llvm-project release URL, "
                           f"its llvm version, size and lowercase SHA-256")
    return {"llvm": version, "url": url, "sha256": digest, "size": size, "root": root}


def download(url: str, destination: Path, *, size: int, digest: str) -> None:
    """Download exactly ``size`` bytes from ``url`` and check their SHA-256 before keeping them."""
    partial = destination.with_name(destination.name + ".partial")
    hasher, total = hashlib.sha256(), 0
    with urllib.request.urlopen(url, timeout=60) as source, open(partial, "wb") as output:
        if not source.geturl().startswith("https://"):
            raise ReleaseError(f"{url} redirected outside HTTPS")
        while block := source.read(_BLOCK):
            total += len(block)
            if total > size:
                raise ReleaseError(f"{url} is larger than the pinned {size} bytes")
            hasher.update(block)
            output.write(block)
    if total != size or hasher.hexdigest() != digest:
        partial.unlink(missing_ok=True)
        raise ReleaseError(f"{url} does not match its pinned size and SHA-256")
    os.replace(partial, destination)


def link_versioned_tools(root: Path, llvm_major: str) -> Path:
    """Return a directory of ``<tool>-<major>`` links into the archive's ``bin``.

    init.sh prefers versioned names, so these keep a distribution's clang-<major>
    from shadowing the pinned compiler.
    """
    links = root.parent / "ludus-bin"
    links.mkdir(exist_ok=True)
    for tool in VERSIONED_TOOLS:
        target = root / "bin" / tool
        if not target.is_file():
            raise ReleaseError(f"{target} is missing from the toolchain archive")
        link = links / f"{tool}-{llvm_major}"
        link.unlink(missing_ok=True)
        link.symlink_to(target)
    return links


def command_toolchain(arguments, runner: Runner = run) -> int:
    toolchain = load_toolchain([Path(path) for path in arguments.config], arguments.platform)
    destination = Path(arguments.destination).resolve()
    destination.mkdir(parents=True, exist_ok=True)
    if arguments.platform.startswith("linux-"):
        runner(["sudo", "apt-get", "update", "-qq"])
        runner(["sudo", "apt-get", "install", "-y", "-qq", *LINUX_PACKAGES])
    if shutil.which("zstd") is None:
        raise ReleaseError("zstd is required to unpack the LLVM archive")
    archive = destination / (toolchain["root"] + ".tar.zst")
    download(toolchain["url"], archive, size=toolchain["size"], digest=toolchain["sha256"])
    # LLVM compresses its archives with a 1 GiB window.
    runner(["bash", "-o", "pipefail", "-c", 'zstd -dc --long=31 "$1" | tar -x -C "$2"', "unpack",
            str(archive), str(destination)])
    archive.unlink()
    root = destination / toolchain["root"]
    version = runner([str(root / "bin/clang++"), "--version"], capture=True).stdout
    if f"clang version {toolchain['llvm']}" not in version:
        raise ReleaseError(f"{root}/bin/clang++ is not LLVM {toolchain['llvm']}:\n{version}")
    links = link_versioned_tools(root, toolchain["llvm"].split(".", 1)[0])
    write_github("GITHUB_PATH", str(root / "bin"))
    write_github("GITHUB_PATH", str(links))  # Later lines come first on PATH.
    if arguments.platform.startswith("macos-"):
        # Upstream Clang has no default sysroot; init.sh selects the SDK SDKROOT names.
        sdk = runner(["xcrun", "--show-sdk-path"], capture=True).stdout.strip()
        write_github("GITHUB_ENV", f"SDKROOT={sdk}")
    (destination / "toolchain.json").write_text(json.dumps(toolchain, indent=2) + "\n", encoding="utf-8")
    print(f"Installed LLVM {toolchain['llvm']} from {toolchain['url']}")
    return 0


# --- build -------------------------------------------------------------------

def includes_world_player(platform: str, flavor: str) -> bool:
    """Whether this variant ships the player that ``macos-world-release`` packages copy."""
    return platform.startswith("macos-") and flavor == "Release"


def check_identity(manifest: dict, *, commit: str, platform: str, flavor: str, llvm: str) -> None:
    """Reject an installed SDK whose manifest is not the requested commit, target, flavor and compiler."""
    expected = {"source_revision": commit, "target_triple": published_sdk.PLATFORMS[platform][1],
                "build_flavor": flavor, "compiler_id": "Clang", "compiler_version": llvm}
    for field, value in expected.items():
        if manifest.get(field) != value:
            raise ReleaseError(f"installed SDK {field} is {manifest.get(field)!r}; expected {value!r}")
    if not manifest.get("sdk_variant"):
        raise ReleaseError("installed SDK has no sdk_variant")
    if includes_world_player(platform, flavor) and WORLD_PLAYER_FEATURE not in manifest.get("features", ()):
        raise ReleaseError(f"the {platform} {flavor} SDK has no {WORLD_PLAYER_FEATURE} feature, so projects could not "
                           f"package a World with it; build it with LUDUS_BUILD_SHADER_WORKER=ON")


def archive_prefix(prefix: Path, archive: Path) -> None:
    """Archive the installed ``prefix`` directory under its own name, with reproducible ownership."""
    def normalize(member: tarfile.TarInfo) -> tarfile.TarInfo:
        member.uid = member.gid = 0
        member.uname = member.gname = ""
        return member

    with tarfile.open(archive, "w:gz") as output:
        output.add(prefix, arcname=prefix.name, filter=normalize)


def command_build(arguments, runner: Runner = run) -> int:
    commit = require_commit(arguments.commit)
    toolchain = json.loads(Path(arguments.toolchain).read_text(encoding="utf-8"))
    for flavor in arguments.flavor or published_sdk.FLAVORS:
        build_flavor(Path(arguments.engine).resolve(), commit, arguments.platform, flavor, toolchain,
                     Path(arguments.output).resolve(), runner)
    return 0


def build_flavor(engine: Path, commit: str, platform: str, flavor: str, toolchain: dict, output: Path,
                 runner: Runner = run) -> None:
    """Build, install, check and archive one SDK flavor of ``engine`` into ``output``."""
    preset = published_sdk.preset_for(platform, flavor)
    environment = dict(os.environ, CI="true", LUDUS_DIAGNOSTIC_INTERACTIVE="0")
    cmake = engine / "out/host-tools/venv/bin/cmake"
    runner(["./init.sh", "--cli", "--no-system-install", "--locked", "--preset-only", preset],
           cwd=engine, env=environment)
    # The renderer embeds passes such as clear glass when the SDK itself is built.
    # Compiling a consumer's graph later cannot add those passes to a minimal SDK.
    runner(["./scripts/shader-probe", "bootstrap"], cwd=engine, env=environment)
    runner(["./scripts/bootstrap-spirv-cross"], cwd=engine, env=environment)
    tools = engine / "out/shader-tools"
    configure = [cmake, "--preset", preset, f"-DLUDUS_SLANG_COMPILER={tools}/slang/bin/slangc"]
    if platform.startswith("linux-"):
        # Shared game modules link the SDK's static libraries, and Ludus builds the
        # foundation libraries position-independent only with LUDUS_BUILD_BEHAVIOR=ON.
        configure.extend(["-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
                          f"-DLUDUS_SPIRV_VALIDATOR={tools}/spirv-tools/usr/bin/spirv-val",
                          f"-DLUDUS_SPIRV_CROSS={tools}/spirv-cross/bin/spirv-cross"])
    if includes_world_player(platform, flavor):
        # The player is built with the shader worker, which is off by default.
        configure.append("-DLUDUS_BUILD_SHADER_WORKER=ON")
    runner(configure, cwd=engine, env=environment)
    runner(["./scripts/install-sdk", preset], cwd=engine, env=environment)
    prefix = engine / "out/install" / preset
    manifest = json.loads((prefix / "share/Ludus/LudusSdkManifest.json").read_text(encoding="utf-8"))
    check_identity(manifest, commit=commit, platform=platform, flavor=flavor, llvm=toolchain["llvm"])
    output.mkdir(parents=True, exist_ok=True)
    name = published_sdk.archive_name(platform, flavor)
    archive_prefix(prefix, output / name)
    entry = {"platform": platform, "flavor": flavor, "preset": preset, "name": name,
             "size": (output / name).stat().st_size, "sha256": sha256_file(output / name),
             "source_revision": commit, "target_triple": manifest["target_triple"],
             "compiler_id": manifest["compiler_id"], "compiler_version": manifest["compiler_version"],
             "sdk_variant": manifest["sdk_variant"],
             "toolchain": {key: toolchain[key] for key in ("llvm", "url", "sha256", "size")}}
    (output / (name + ".json")).write_text(json.dumps(entry, indent=2) + "\n", encoding="utf-8")
    print(f"Archived {name}: {entry['size']} bytes, SHA-256 {entry['sha256']}")


# --- manifest ----------------------------------------------------------------

def build_manifest(directory: Path, commit: str, run_url: str) -> dict:
    """Check every expected archive in ``directory`` against its entry and return the release manifest."""
    archives, toolchains = [], {}
    for platform in published_sdk.PLATFORMS:
        for flavor in published_sdk.FLAVORS:
            name = published_sdk.archive_name(platform, flavor)
            path, record = directory / name, directory / (name + ".json")
            if not path.is_file() or not record.is_file():
                raise ReleaseError(f"{name} was not built; the release must hold every published variant")
            entry = json.loads(record.read_text(encoding="utf-8"))
            if (entry.get("name") != name or entry.get("platform") != platform or entry.get("flavor") != flavor
                    or entry.get("source_revision") != commit):
                raise ReleaseError(f"{record.name} does not describe {platform} {flavor} at {commit}")
            size = path.stat().st_size
            if size != entry.get("size") or sha256_file(path) != entry.get("sha256"):
                raise ReleaseError(f"{name} does not match the size and SHA-256 its build recorded")
            if size > published_sdk.MAX_ARCHIVE_BYTES:
                raise ReleaseError(f"{name} exceeds the {published_sdk.MAX_ARCHIVE_BYTES}-byte archive limit")
            toolchain = entry.pop("toolchain")
            if toolchains.setdefault(platform, toolchain) != toolchain:
                raise ReleaseError(f"the {platform} SDKs were built with different toolchains")
            if entry.get("compiler_version") != toolchain["llvm"]:
                raise ReleaseError(f"{name} was built with Clang {entry.get('compiler_version')}, "
                                   f"not the pinned LLVM {toolchain['llvm']}")
            archives.append(entry)
    return {"schema": published_sdk.SCHEMA, "repository": published_sdk.PUBLISHING_REPOSITORY,
            "commit": commit, "tag": published_sdk.tag_for(commit), "workflow_run": run_url,
            "toolchains": toolchains, "archives": archives}


def command_manifest(arguments) -> int:
    commit = require_commit(arguments.commit)
    directory = Path(arguments.directory)
    manifest = build_manifest(directory, commit, arguments.run_url)
    (directory / published_sdk.MANIFEST_NAME).write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    lines = ["| Archive | Bytes | SHA-256 | Compiler |", "| --- | --- | --- | --- |"]
    lines += [f"| {entry['name']} | {entry['size']} | `{entry['sha256']}` | Clang {entry['compiler_version']} |"
              for entry in manifest["archives"]]
    write_github("GITHUB_STEP_SUMMARY", "\n".join(lines))
    print("\n".join(lines))
    return 0


# --- changes -----------------------------------------------------------------

# Thanks to Linear, "Linear Method: Principles & Practices", section "Write a
# changelog" (https://linear.app/method/introduction). Ludus writes one entry per
# SDK publication instead of per week, and puts required project edits first.
PROJECT_CHANGE = re.compile(r"^Project-Change:[ \t]*(\S.*?)[ \t]*$", re.MULTILINE)
MERGE_SUBJECT = re.compile(r"Merge pull request #(\d+) from \S+")
SQUASH_SUBJECT = re.compile(r"(.+) \(#(\d+)\)")
# GitHub refuses a release body over 125,000 characters; the rest holds the fixed text.
MAX_CHANGES_CHARACTERS = 100_000


def git_output(checkout: Path, *arguments: str, runner: Runner = subprocess.run) -> str:
    result = runner(["git", "-C", str(checkout), *arguments], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise ReleaseError(f"git {arguments[0]} failed: {(result.stderr or '').strip()}")
    return result.stdout


def find_previous_release(checkout: Path, commit: str, runner: Runner = subprocess.run) -> Optional[str]:
    """Return the closest earlier commit in ``commit``'s history that has a published SDK, or ``None``.

    GitHub creates a release's tag when it publishes the draft, so a tag names a published release.
    """
    listed = git_output(checkout, "tag", "--list", published_sdk.TAG_PREFIX + "*", "--merged", commit, runner=runner)
    earlier = {tag.removeprefix(published_sdk.TAG_PREFIX) for tag in listed.split()} - {commit}
    if not earlier:
        return None
    # Children come before parents, so the first published commit is the closest one.
    history = git_output(checkout, "rev-list", "--topo-order", commit, runner=runner).split()
    return next((candidate for candidate in history if candidate in earlier), None)


def describe_merge(message: str) -> Optional[str]:
    """Return ``title (#number)`` for a merged or squashed pull request's commit message, else ``None``."""
    lines = [line.strip() for line in message.strip().splitlines() if line.strip()]
    if not lines:
        return None
    if (merge := MERGE_SUBJECT.match(lines[0])) is not None:
        title = lines[1] if len(lines) > 1 else lines[0]
        return f"{title} (#{merge[1]})"
    return lines[0] if SQUASH_SUBJECT.fullmatch(lines[0]) is not None else None


def describe_changes(checkout: Path, since: str, commit: str, repository: str,
                     runner: Runner = subprocess.run) -> str:
    """Return Markdown for ``since..commit``: recorded project edits, then merged pull requests."""
    revisions = f"{since}..{commit}"
    messages = git_output(checkout, "log", "--format=%B", revisions, runner=runner)
    # A squash commit can repeat a line from the commits it replaced.
    edits = list(dict.fromkeys(PROJECT_CHANGE.findall(messages)))
    merged = [entry for message in git_output(checkout, "log", "--first-parent", "--format=%B%x00", revisions,
                                              runner=runner).split("\0")
              if (entry := describe_merge(message)) is not None]
    compare = f"https://github.com/{repository}/compare/{since}...{commit}"
    head = [f"## Changes since {since[:12]}", "", "### Edits existing projects need", ""]
    head += [f"- {edit}" for edit in edits] or [
        "No commit in this range records a required project edit. Build the project to check."]
    head += ["", "### Merged pull requests", "", f"{len(merged)} merged. [Compare the commits]({compare}).", ""]
    text = "\n".join(head)
    for index, entry in enumerate(merged):
        line = f"- {entry}\n"
        if len(text) + len(line) > MAX_CHANGES_CHARACTERS:
            return text + f"- {len(merged) - index} earlier pull requests are not listed.\n"
        text += line
    return text


def describe_release_changes(checkout: Path, commit: str, repository: str, runner: Runner = subprocess.run) -> str:
    """Return the change notes for a release. A failure is reported in them and never stops publication."""
    try:
        previous = find_previous_release(checkout, commit, runner)
        if previous is None:
            return "No earlier published SDK is in this commit's history, so no changes are listed."
        return describe_changes(checkout, previous, commit, repository, runner)
    except (ReleaseError, OSError) as error:
        print(f"::warning title=SDK release notes::{error}", file=sys.stderr)
        return "The changes since the previous published SDK could not be collected."


def command_changes(arguments, runner: Runner = subprocess.run) -> int:
    checkout = Path(arguments.checkout)
    since, commit = (git_output(checkout, "rev-parse", "--verify", f"{name}^{{commit}}", runner=runner).strip()
                     for name in (arguments.since, arguments.commit))
    if is_main_commit(checkout, since, commit, runner) is False:
        raise ReleaseError(f"{arguments.since} is not in {arguments.commit}'s history; pass the older commit "
                           f"to --since")
    print(describe_changes(checkout, since, commit, arguments.repository, runner))
    return 0


# --- publish -----------------------------------------------------------------

def command_publish(arguments, runner: Runner = run, query: Runner = subprocess.run) -> int:
    commit = require_commit(arguments.commit)
    tag = published_sdk.tag_for(commit)
    directory = Path(arguments.directory)
    manifest = directory / published_sdk.MANIFEST_NAME
    if json.loads(manifest.read_text(encoding="utf-8")).get("commit") != commit:
        raise ReleaseError(f"{manifest} does not describe {commit}")
    repository = arguments.repository
    state = release_state(repository, tag, query)
    if state == "published":
        print(f"Release {tag} was published meanwhile; it is never replaced.")
        return 0
    if state == "draft":
        # A draft is invisible to consumers: an earlier attempt failed before publication.
        runner(["gh", "release", "delete", tag, "--repo", repository, "--yes"])
    archives = [directory / published_sdk.archive_name(platform, flavor)
                for platform in published_sdk.PLATFORMS for flavor in published_sdk.FLAVORS]
    notes = (f"Prebuilt Ludus SDKs for promoted main commit {commit}, built by {arguments.run_url}.\n\n"
             f"Generated project CI that pins this commit in config/ludus-tools-revision.txt installs these "
             f"archives after checking the SHA-256 that {published_sdk.MANIFEST_NAME} records. "
             f"Not a versioned engine release.\n\n"
             f"{describe_release_changes(Path(arguments.checkout), commit, repository, query)}")
    runner(["gh", "release", "create", tag, "--repo", repository, "--target", commit, "--draft",
            "--prerelease", "--latest=false", "--title", f"Ludus SDKs for main@{commit[:12]}",
            "--notes", notes, *archives])
    # The manifest goes last: a release that lists it holds every archive it names.
    runner(["gh", "release", "upload", tag, "--repo", repository, str(manifest)])
    runner(["gh", "release", "edit", tag, "--repo", repository, "--draft=false"])
    message = f"Published {published_sdk.download_url(commit, published_sdk.MANIFEST_NAME)}"
    print(message)
    write_github("GITHUB_STEP_SUMMARY", message)
    return 0


def parse_arguments(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    commands = parser.add_subparsers(dest="command", required=True)
    plan = commands.add_parser("plan")
    plan.add_argument("--commit", required=True)
    plan.add_argument("--checkout", default=".")
    plan.add_argument("--main-ref", default="origin/main")
    plan.add_argument("--repository", default=published_sdk.PUBLISHING_REPOSITORY)
    toolchain = commands.add_parser("toolchain")
    toolchain.add_argument("--platform", required=True, choices=tuple(published_sdk.PLATFORMS))
    toolchain.add_argument("--config", action="append", required=True,
                           help=f"{TOOLCHAIN_CONFIG} candidates, first existing wins")
    toolchain.add_argument("--destination", required=True)
    build = commands.add_parser("build")
    build.add_argument("--engine", required=True)
    build.add_argument("--commit", required=True)
    build.add_argument("--platform", required=True, choices=tuple(published_sdk.PLATFORMS))
    build.add_argument("--flavor", action="append", choices=published_sdk.FLAVORS,
                       help="build only this flavor (repeatable); default: every published flavor")
    build.add_argument("--toolchain", required=True, help="toolchain.json written by the toolchain command")
    build.add_argument("--output", required=True)
    manifest = commands.add_parser("manifest")
    manifest.add_argument("--commit", required=True)
    manifest.add_argument("--directory", required=True)
    manifest.add_argument("--run-url", required=True)
    publish = commands.add_parser("publish")
    publish.add_argument("--commit", required=True)
    publish.add_argument("--directory", required=True)
    publish.add_argument("--run-url", required=True)
    publish.add_argument("--checkout", default=".", help="full-history checkout the change notes are read from")
    publish.add_argument("--repository", default=published_sdk.PUBLISHING_REPOSITORY)
    changes = commands.add_parser("changes")
    changes.add_argument("--since", required=True, help="the older commit, such as the project's current pin")
    changes.add_argument("--commit", default="HEAD")
    changes.add_argument("--checkout", default=".")
    changes.add_argument("--repository", default=published_sdk.PUBLISHING_REPOSITORY)
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    arguments = parse_arguments(argv)
    commands = {"plan": command_plan, "toolchain": command_toolchain, "build": command_build,
                "manifest": command_manifest, "publish": command_publish, "changes": command_changes}
    try:
        return commands[arguments.command](arguments)
    except (ReleaseError, subprocess.CalledProcessError) as error:
        print(f"::error title=SDK publication::{error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
