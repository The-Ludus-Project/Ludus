#!/usr/bin/env python3
"""Run the physical GPU suites of a promoted ``main`` commit on a self-hosted device runner.

``.github/workflows/gpu-device.yml`` runs this script from its trusted ``main``
checkout. The commit under test is a second checkout of a promoted commit whose
prebuilt SDK Ludus published (ADR 0029). Its ``config/gpu_device_lane.json``
selects the tests, so the selection travels with the commit, not the workflow.

Commands, in workflow order:

``lane``     validate the lane declaration and select the Vulkan driver it names.
``select``   choose the newest promoted commit with a published SDK, or check a requested one.
``install``  install the published SDK and the exact LLVM that built it (cached between runs).
``tools``    create the commit's pinned CMake/Ninja environment without Conan or init.sh.
``identity`` record adapter, PCI ID, Mesa, kernel, compositor and ICD; refuse another adapter.
``build``    configure and build the renderer SDK consumer, or the engine GPU tests, and time it.
``run``      run one stage's CTest selection serially and classify every result.
``report``   merge the records into report.json and summary.md; fail on any failure.

Capability skips (for example no inline ray queries on Intel UHD 620) are listed
apart from failures. A skip whose output names no declared capability is a failure.
Skips name their capability with the uniform ``[capability-unavailable:<capability>]``
form (docs/development/gpu-coverage-ledger.md); the selection's ``capability_skips``
patterns cover commits from before that form. ``report`` also writes the run's
GPU coverage ledger rows (``ledger.md``) through gpu_coverage.py.
See docs/development/runtime-profiling.md#physical-gpu-suites.
"""
from __future__ import annotations

import argparse
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.error
import urllib.request
import xml.etree.ElementTree as ElementTree
from pathlib import Path
from typing import Callable, Optional, Sequence

import gpu_coverage
import sdk_release
from ludus_tools import published_sdk

ROOT = Path(__file__).resolve().parents[2]
CONFIG_PATH = "config/gpu_device_lane.json"
CONFIG_SCHEMA = "ludus.gpu-device-selection/1"
REPORT_SCHEMA = "ludus.gpu-device-report/1"
PLATFORM = "linux-x64"
FLAVOR = "Development"
CONSUMER_PRESET = published_sdk.preset_for(PLATFORM, FLAVOR)
ENGINE_PRESET = "linux-clang-development"
# Published SDK releases are newest first; a promoted commit older than this many
# releases is not worth a nightly run.
MAX_RELEASE_CANDIDATES = 10
MAX_API_BYTES = 8 * 1024 * 1024
API_ROOT = "https://api.github.com"
# CTest's JUnit message for a test that skipped through SKIP_RETURN_CODE or SKIP_REGULAR_EXPRESSION.
CTEST_SKIP_MESSAGES = ("SKIP_RETURN_CODE", "SKIP_REGULAR_EXPRESSION_MATCHED")
COMPOSITOR_PROCESSES = ("gnome-shell", "mutter", "kwin_wayland", "kwin_x11", "sway", "weston", "Xwayland", "Xorg")
MAX_MESSAGE_CHARACTERS = 4000

Fetch = Callable[[str], bytes]
Runner = Callable[..., subprocess.CompletedProcess]


class LaneError(Exception):
    """A lane precondition failed; the message names it and its repair."""


def write_github(variable: str, line: str) -> None:
    """Append ``line`` to the GitHub Actions command file named by ``variable``, when there is one."""
    path = os.environ.get(variable)
    if path:
        with open(path, "a", encoding="utf-8") as output:
            output.write(line + "\n")


def write_json(path: Path, value: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


# --- lane ----------------------------------------------------------------------

def validate_lane(lane: str, gpu_class: str, pci_id: str, device: str, icd: str) -> dict:
    """Return the lane declaration, or raise naming the first invalid field of its LUDUS_GPU_DEVICE_LANES entry."""
    def fail(message: str) -> None:
        raise LaneError(f"LUDUS_GPU_DEVICE_LANES entry '{lane}': {message}")

    if re.fullmatch(r"[a-z0-9][a-z0-9-]{0,31}", lane) is None:
        fail("lane must be a short lowercase id")
    if re.fullmatch(r"gpu-[a-z0-9][a-z0-9-]{0,31}", gpu_class) is None:
        fail("gpu_class must look like gpu-intel-uhd620")
    if re.fullmatch(r"[0-9a-f]{4}:[0-9a-f]{4}", pci_id) is None:
        fail("pci_id must be the lowercase vendor:device PCI ID, such as 8086:3ea0")
    if device.strip() == "":
        fail("device must name the adapter, OS and driver")
    if icd != "" and (icd.startswith("/") is False or icd.endswith(".json") is False):
        fail("icd must be empty or the absolute path of a Vulkan ICD manifest")
    return {"lane": lane, "gpu_class": gpu_class, "pci_id": pci_id, "device": device, "icd": icd}


def command_lane(arguments) -> int:
    declaration = validate_lane(arguments.lane, arguments.gpu_class, arguments.pci_id, arguments.device,
                                arguments.icd)
    if declaration["icd"] != "":
        if Path(declaration["icd"]).is_file() is False:
            raise LaneError(f"the declared ICD {declaration['icd']} does not exist on this runner")
        # VK_DRIVER_FILES replaces VK_ICD_FILENAMES in loaders since 1.3.207; set both so a
        # software driver such as llvmpipe can never be selected instead.
        write_github("GITHUB_ENV", f"VK_DRIVER_FILES={declaration['icd']}")
        write_github("GITHUB_ENV", f"VK_ICD_FILENAMES={declaration['icd']}")
    write_json(Path(arguments.output) / "lane.json", declaration)
    print(f"Lane {declaration['lane']}: {declaration['device']} ({declaration['pci_id']})")
    return 0


# --- select --------------------------------------------------------------------

def fetch_url(url: str, limit: int = MAX_API_BYTES) -> bytes:
    """Read at most ``limit`` bytes from ``url``; send the job token only to the GitHub API."""
    headers = {"Accept": "application/vnd.github+json", "X-GitHub-Api-Version": "2022-11-28"}
    token = os.environ.get("GH_TOKEN", "")
    if url.startswith(API_ROOT + "/") and token != "":
        headers["Authorization"] = f"Bearer {token}"
    request = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(request, timeout=60) as response:
        data = response.read(limit + 1)
    if len(data) > limit:
        raise LaneError(f"{url} exceeds {limit} bytes")
    return data


def published_commits(releases: list) -> list[str]:
    """Return the commits of published (not draft) ``sdk-<commit>`` releases, in the API's newest-first order."""
    pattern = re.compile(re.escape(published_sdk.TAG_PREFIX) + r"([0-9a-f]{40})")
    commits = []
    for release in releases:
        if isinstance(release, dict) is False or release.get("draft") is True:
            continue
        match = pattern.fullmatch(str(release.get("tag_name", "")))
        if match is not None:
            commits.append(match.group(1))
    return commits


def is_in_history(repository: str, commit: str, main_commit: str, fetch: Fetch) -> bool:
    """Return whether ``commit`` is ``main_commit`` or one of its ancestors, from GitHub's compare API."""
    comparison = json.loads(fetch(f"{API_ROOT}/repos/{repository}/compare/{commit}...{main_commit}"))
    return comparison.get("status") in ("ahead", "identical")


def select_commit(repository: str, main_commit: str, requested: str, fetch: Fetch) -> str:
    """Return the promoted commit to test: ``requested`` after checking it, else the newest published one."""
    releases = json.loads(fetch(f"{API_ROOT}/repos/{repository}/releases?per_page=100"))
    commits = published_commits(releases if isinstance(releases, list) else [])
    if requested != "":
        if re.fullmatch(r"[0-9a-f]{40}", requested) is None:
            raise LaneError(f"pass a full 40-character commit, not {requested!r}")
        if requested not in commits:
            raise LaneError(f"{requested} has no published SDK release {published_sdk.tag_for(requested)}; "
                            f"dispatch sdk-publish.yml for it or choose another promoted commit")
        if is_in_history(repository, requested, main_commit, fetch) is False:
            raise LaneError(f"{requested} is not in main's history; the device runs only promoted main commits")
        return requested
    for commit in commits[:MAX_RELEASE_CANDIDATES]:
        if is_in_history(repository, commit, main_commit, fetch) is True:
            return commit
    raise LaneError(f"none of the newest {MAX_RELEASE_CANDIDATES} sdk-* releases is in the history of "
                    f"main {main_commit}; check .github/workflows/sdk-publish.yml runs")


def command_select(arguments, fetch: Fetch = fetch_url) -> int:
    commit = select_commit(arguments.repository, arguments.main, arguments.commit, fetch)
    reason = "requested" if arguments.commit != "" else "newest promoted commit with a published SDK"
    message = f"Testing {commit} ({reason}); main is {arguments.main}."
    print(message)
    write_github("GITHUB_STEP_SUMMARY", message)
    write_github("GITHUB_OUTPUT", f"commit={commit}")
    return 0


# --- install -------------------------------------------------------------------

def choose_archive(manifest: dict, commit: str, platform_name: str, flavor: str) -> tuple[dict, dict]:
    """Return the archive entry and toolchain a published manifest names for ``platform_name`` and ``flavor``."""
    if (isinstance(manifest, dict) is False or manifest.get("schema") != published_sdk.SCHEMA
            or manifest.get("commit") != commit):
        raise LaneError(f"the published manifest is not a {published_sdk.SCHEMA} manifest for {commit}")
    name = published_sdk.archive_name(platform_name, flavor)
    matches = [entry for entry in manifest.get("archives", []) if isinstance(entry, dict)
               and entry.get("platform") == platform_name and entry.get("flavor") == flavor]
    toolchain = manifest.get("toolchains", {}).get(platform_name, {})
    if len(matches) != 1 or isinstance(toolchain, dict) is False:
        raise LaneError(f"the published manifest for {commit} names no single {platform_name} {flavor} archive")
    archive = matches[0]
    version = archive.get("compiler_version")
    url = toolchain.get("url")
    root = published_sdk.toolchain_root(url) if isinstance(url, str) else None
    size = archive.get("size")
    toolchain_size = toolchain.get("size")
    if (archive.get("name") != name or re.fullmatch(r"[0-9a-f]{64}", str(archive.get("sha256"))) is None
            or isinstance(size, int) is False or not 0 < size <= published_sdk.MAX_ARCHIVE_BYTES
            or archive.get("compiler_id") != "Clang" or root is None or toolchain.get("llvm") != version
            or f"LLVM-{version}-" not in root
            or re.fullmatch(r"[0-9a-f]{64}", str(toolchain.get("sha256"))) is None
            or isinstance(toolchain_size, int) is False
            or not 0 < toolchain_size <= published_sdk.MAX_TOOLCHAIN_BYTES):
        raise LaneError(f"the published manifest for {commit} describes an invalid {platform_name} {flavor} "
                        f"archive or toolchain")
    return archive, {"llvm": version, "url": url, "sha256": toolchain["sha256"], "size": toolchain_size,
                     "root": root}


def install_toolchain(toolchain: dict, cache: Path, runner: Runner = sdk_release.run) -> Path:
    """Install the official LLVM archive into ``cache`` once per digest and return its root directory."""
    directory = cache / f"llvm-{toolchain['sha256'][:16]}"
    root = directory / toolchain["root"]
    marker = directory / "complete"
    if marker.is_file() is False or marker.read_text(encoding="utf-8").strip() != toolchain["sha256"]:
        if directory.exists():
            shutil.rmtree(directory)
        directory.mkdir(parents=True)
        if shutil.which("zstd") is None:
            raise LaneError("zstd is required to unpack the LLVM archive; the device owner installs it once")
        archive = directory / (toolchain["root"] + ".tar.zst")
        sdk_release.download(toolchain["url"], archive, size=toolchain["size"], digest=toolchain["sha256"])
        # LLVM compresses its archives with a 1 GiB window.
        runner(["bash", "-o", "pipefail", "-c", 'zstd -dc --long=31 "$1" | tar -x -C "$2"', "unpack",
                str(archive), str(directory)])
        archive.unlink()
        marker.write_text(toolchain["sha256"] + "\n", encoding="utf-8")
    version = runner([str(root / "bin/clang++"), "--version"], capture=True).stdout
    if f"clang version {toolchain['llvm']}" not in version:
        raise LaneError(f"{root}/bin/clang++ is not LLVM {toolchain['llvm']}:\n{version}")
    sdk_release.link_versioned_tools(root, toolchain["llvm"].split(".", 1)[0])
    return root


def extract_sdk(archive: Path, destination: Path) -> Path:
    """Extract a published SDK archive with the tarfile data filter and return its single prefix directory."""
    if hasattr(tarfile, "data_filter") is False:
        raise LaneError("extracting the SDK needs a Python with tarfile extraction filters (3.10.12 or newer)")
    if destination.exists():
        shutil.rmtree(destination)
    destination.mkdir(parents=True)
    with tarfile.open(archive, "r:gz") as contents:
        contents.extractall(destination, filter="data")
    entries = [path for path in destination.iterdir()]
    if len(entries) != 1 or entries[0].is_dir() is False:
        raise LaneError(f"{archive.name} must hold exactly one SDK prefix directory")
    return entries[0]


def fetch_url_bounded(fetch: Fetch, url: str, limit: int) -> bytes:
    data = fetch(url)
    if len(data) > limit:
        raise LaneError(f"{url} exceeds {limit} bytes")
    return data


def command_install(arguments, fetch: Fetch = fetch_url, runner: Runner = sdk_release.run) -> int:
    commit = sdk_release.require_commit(arguments.commit)
    output = Path(arguments.output).resolve()
    cache = Path(arguments.cache).expanduser().resolve()
    manifest_url = published_sdk.download_url(commit, published_sdk.MANIFEST_NAME)
    manifest = json.loads(fetch_url_bounded(fetch, manifest_url, published_sdk.MAX_MANIFEST_BYTES))
    archive, toolchain = choose_archive(manifest, commit, PLATFORM, FLAVOR)
    root = install_toolchain(toolchain, cache, runner)
    downloads = Path(arguments.sdk_directory).resolve().parent / "download"
    downloads.mkdir(parents=True, exist_ok=True)
    archive_path = downloads / archive["name"]
    sdk_release.download(published_sdk.download_url(commit, archive["name"]), archive_path,
                         size=archive["size"], digest=archive["sha256"])
    prefix = extract_sdk(archive_path, Path(arguments.sdk_directory).resolve())
    archive_path.unlink()
    installed = json.loads((prefix / "share/Ludus/LudusSdkManifest.json").read_text(encoding="utf-8"))
    sdk_release.check_identity(installed, commit=commit, platform=PLATFORM, flavor=FLAVOR, llvm=toolchain["llvm"])
    write_json(output / "sdk.json", {
        "commit": commit, "archive": archive["name"], "sha256": archive["sha256"],
        "sdk_variant": installed.get("sdk_variant"), "compiler_version": installed.get("compiler_version"),
        "toolchain": {key: toolchain[key] for key in ("llvm", "url", "sha256")}})
    write_github("GITHUB_PATH", str(root / "bin"))
    write_github("GITHUB_PATH", str(root.parent / "ludus-bin"))  # Later lines come first on PATH.
    write_github("GITHUB_OUTPUT", f"prefix={prefix}")
    write_github("GITHUB_OUTPUT", f"compiler={root / 'bin/clang++'}")
    print(f"Installed {archive['name']} for {commit} at {prefix}, built with LLVM {toolchain['llvm']}")
    return 0


# --- tools ---------------------------------------------------------------------

def command_tools(arguments, runner: Runner = sdk_release.run) -> int:
    """Install the engine commit's pinned CMake and Ninja where its scripts expect them."""
    engine = Path(arguments.engine).resolve()
    managed = json.loads((engine / "config/tool_versions.json").read_text(encoding="utf-8"))["managed"]
    environment = engine / "out/host-tools/venv"
    python = environment / "bin/python"
    if python.is_file() is False:
        runner([sys.executable, "-m", "venv", str(environment)])
    runner([str(python), "-m", "pip", "install", "--disable-pip-version-check", "--quiet",
            f"cmake=={managed['cmake']}", f"ninja=={managed['ninja']}"])
    print(f"Pinned CMake {managed['cmake']} and Ninja {managed['ninja']} are in {environment / 'bin'}")
    return 0


# --- identity ------------------------------------------------------------------

def parse_vulkan_summary(text: str) -> list[dict]:
    """Return one dictionary per ``GPUn:`` block of ``vulkaninfo --summary``."""
    devices = []
    current: Optional[dict] = None
    for line in text.splitlines():
        if re.fullmatch(r"GPU\d+:", line.strip()) is not None:
            current = {}
            devices.append(current)
            continue
        match = re.fullmatch(r"\s+(\w+)\s+=\s+(.*?)\s*", line)
        if current is not None and match is not None:
            current[match.group(1)] = match.group(2)
        elif current is not None and line.strip() != "" and line.startswith((" ", "\t")) is False:
            current = None
    return devices


def pci_id(device: dict) -> str:
    """Return a device's ``vendor:device`` PCI ID in lowercase hexadecimal, or an empty string."""
    try:
        return f"{int(device.get('vendorID', ''), 16):04x}:{int(device.get('deviceID', ''), 16):04x}"
    except ValueError:
        return ""


def describe_compositor(processes: Sequence[str], environment: dict) -> str:
    """Name the desktop compositor running on the machine and whether this job has a display."""
    running = [name for name in COMPOSITOR_PROCESSES if name in processes]
    display = environment.get("WAYLAND_DISPLAY") or environment.get("DISPLAY") or ""
    host = ", ".join(running) if running else "none detected"
    job = f"job display {display}" if display != "" else "no display in the runner session"
    return f"{host} ({job})"


def selected_icd(environment: dict) -> str:
    for variable in ("VK_DRIVER_FILES", "VK_ICD_FILENAMES"):
        if environment.get(variable, "") != "":
            return f"{variable}={environment[variable]}"
    manifests = sorted(str(path) for path in Path("/usr/share/vulkan/icd.d").glob("*.json"))
    return "loader default: " + (", ".join(manifests) if manifests else "no ICD manifests found")


def build_identity(declaration: dict, devices: list[dict], kernel: str, operating_system: str,
                   compositor: str, icd: str) -> dict:
    """Return the run's device identity; ``matched`` is false unless the declared PCI ID is visible.

    ``drivers`` lists every Vulkan driver that exposes the declared PCI ID. More than one
    (for example RADV and AMDVLK on one Radeon) means the record cannot name the driver
    the tests used, so ``identity`` refuses it until the lane declares that driver's ICD.
    """
    # Thanks to Nicolai Hähnle (AMD), "The AMD Linux Graphics Stack – 2018 Edition",
    # FOSDEM 2018, slides 2 and 17: one GPU can be served by several Vulkan drivers
    # installed side by side, so a PCI ID does not identify the driver under test.
    # https://archive.fosdem.org/2018/schedule/event/amd_graphics/
    matching = [device for device in devices if pci_id(device) == declaration["pci_id"]]
    adapter = matching[0] if len(matching) == 1 else {}
    return {
        "lane": declaration["lane"], "declared": declaration["device"], "pci_id": declaration["pci_id"],
        "matched": len(matching) > 0, "adapter": adapter.get("deviceName", ""),
        "device_type": adapter.get("deviceType", ""), "driver": adapter.get("driverName", ""),
        "driver_info": adapter.get("driverInfo", ""), "api_version": adapter.get("apiVersion", ""),
        "drivers": [describe_driver(device) for device in matching],
        "kernel": kernel, "os": operating_system, "compositor": compositor, "icd": icd,
        "visible_devices": [{"name": device.get("deviceName", ""), "pci_id": pci_id(device),
                             "type": device.get("deviceType", ""), "driver": device.get("driverName", ""),
                             "driver_info": device.get("driverInfo", "")}
                            for device in devices],
    }


def describe_driver(device: dict) -> str:
    """Name a device's driver for a person choosing an ICD: driverName, then driverInfo, then deviceName."""
    parts = [device.get(field, "") for field in ("driverName", "driverInfo")]
    named = " ".join(part for part in parts if part != "")
    return named if named != "" else device.get("deviceName", "unnamed driver")


def describe_shared_pci_id(identity: dict) -> str:
    """Return the repair for a PCI ID that several drivers expose, or an empty string."""
    drivers = identity.get("drivers", [])
    if len(drivers) < 2:
        return ""
    return (f"{len(drivers)} Vulkan drivers expose the declared PCI ID {identity.get('pci_id')} "
            f"({'; '.join(drivers)}); set the lane's icd to the manifest of the driver to test, "
            f"such as one listed under /usr/share/vulkan/icd.d, so VK_DRIVER_FILES loads only that driver")


def read_os_release() -> str:
    try:
        text = Path("/etc/os-release").read_text(encoding="utf-8")
    except OSError:
        return platform.platform()
    match = re.search(r'^PRETTY_NAME="?([^"\n]*)"?$', text, re.MULTILINE)
    return match.group(1) if match else platform.platform()


def command_identity(arguments) -> int:
    output = Path(arguments.output)
    declaration = json.loads((output / "lane.json").read_text(encoding="utf-8"))
    if shutil.which("vulkaninfo") is None:
        raise LaneError("vulkaninfo is missing; the device owner installs vulkan-tools once")
    summary = subprocess.run(["vulkaninfo", "--summary"], text=True, capture_output=True, check=False)
    (output / "vulkaninfo.txt").write_text(summary.stdout + summary.stderr, encoding="utf-8")
    processes = subprocess.run(["ps", "-eo", "comm="], text=True, capture_output=True, check=False).stdout.split()
    identity = build_identity(declaration, parse_vulkan_summary(summary.stdout), platform.release(),
                              read_os_release(), describe_compositor(processes, dict(os.environ)),
                              selected_icd(dict(os.environ)))
    write_json(output / "device.json", identity)
    print(json.dumps(identity, indent=2))
    if identity["matched"] is False:
        raise LaneError(f"no visible Vulkan device has the declared PCI ID {declaration['pci_id']}; "
                        f"see vulkaninfo.txt, the runner account's render group and the declared icd")
    shared = describe_shared_pci_id(identity)
    if shared != "":
        raise LaneError(shared)
    return 0


# --- selection -----------------------------------------------------------------

def load_config(path: Path) -> dict:
    config = json.loads(path.read_text(encoding="utf-8"))
    if config.get("schema") != CONFIG_SCHEMA:
        raise LaneError(f"{path} is not a {CONFIG_SCHEMA} selection")
    for stage in config.get("stages", []):
        for exclusion in stage.get("exclude", []):
            if isinstance(exclusion.get("issue"), int) is False or exclusion.get("reason", "") == "":
                raise LaneError(f"{path}: every exclusion of stage {stage.get('id')} names its issue and reason")
    return config


def resolve_config(engine: Path) -> Path:
    """Prefer the tested commit's selection; commits before the lane existed use the trusted checkout's."""
    candidate = engine / CONFIG_PATH
    return candidate if candidate.is_file() else ROOT / CONFIG_PATH


def find_stage(config: dict, stage_id: str) -> dict:
    for stage in config.get("stages", []):
        if stage.get("id") == stage_id:
            return stage
    raise LaneError(f"the selection has no stage {stage_id!r}")


def test_property(test: dict, name: str):
    for entry in test.get("properties", []):
        if entry.get("name") == name:
            return entry.get("value")
    return None


def select_tests(listing: dict, stage: dict) -> tuple[list[dict], list[dict]]:
    """Return the stage's selected tests and its excluded tests, each excluded one with its issue."""
    selected, excluded = [], []
    include = re.compile(stage["include"]) if stage.get("include") else None
    executables = set(stage.get("executables", []))
    for test in listing.get("tests", []):
        name = test.get("name", "")
        command = test.get("command") or [""]
        if include is not None and include.search(name) is None:
            continue
        if stage.get("label") and stage["label"] not in (test_property(test, "LABELS") or []):
            continue
        if executables and Path(command[0]).name not in executables:
            continue
        exclusion = next((entry for entry in stage.get("exclude", []) if re.search(entry["pattern"], name)), None)
        if exclusion is None:
            selected.append(test)
        else:
            excluded.append({"name": name, "issue": exclusion["issue"], "reason": exclusion["reason"]})
    return selected, excluded


def check_deadlines(selected: list[dict], config: dict) -> None:
    """Refuse a selected test whose own CTest deadline exceeds the lane's maximum."""
    maximum = config["max_timeout_seconds"]
    for test in selected:
        timeout = test_property(test, "TIMEOUT")
        if timeout is not None and float(timeout) > maximum:
            raise LaneError(f"{test['name']} sets TIMEOUT {timeout} s, above the lane maximum of {maximum} s; "
                            f"bound it or exclude it with its issue")


# --- results -------------------------------------------------------------------

def classify(testcase: ElementTree.Element, config: dict) -> dict:
    """Return one result: passed, failed, capability-skip or unexplained-skip, with the evidence."""
    output = testcase.findtext("system-out") or ""
    result = {"name": testcase.get("name", ""), "seconds": float(testcase.get("time") or 0)}
    if re.search(config.get("device_lost_pattern", "VK_ERROR_DEVICE_LOST"), output) is not None:
        result["device_lost"] = True
    failure = testcase.find("failure")
    skipped = testcase.find("skipped")
    if failure is not None:
        result.update(status="failed", message=failure.get("message", ""))
    elif skipped is not None and any(text in skipped.get("message", "") for text in CTEST_SKIP_MESSAGES):
        tagged = sorted(set(gpu_coverage.CAPABILITY_TAG.findall(output)))
        capability = ", ".join(tagged) if len(tagged) > 0 else next(
            (entry["capability"] for entry in config.get("capability_skips", [])
             if re.search(entry["pattern"], output) is not None), None)
        if capability is None:
            result.update(status="unexplained-skip",
                          message="skipped without naming a declared capability; a device runner must run it")
        else:
            result.update(status="capability-skip", capability=capability)
    elif skipped is not None:
        result.update(status="failed", message=skipped.get("message", "not run"))
    elif testcase.get("status") == "run":
        result["status"] = "passed"
    else:
        result.update(status="failed", message=f"CTest status {testcase.get('status')}")
    if result["status"] != "passed" and result["status"] != "capability-skip":
        result["output_tail"] = output[-MAX_MESSAGE_CHARACTERS:]
    return result


def read_junit(path: Path, config: dict) -> list[dict]:
    return [classify(testcase, config) for testcase in ElementTree.parse(path).getroot().iter("testcase")]


def is_failure(result: dict) -> bool:
    return result["status"] in ("failed", "unexplained-skip")


# --- build ---------------------------------------------------------------------

def consumer_configure_command(engine: Path, prefix: Path, compiler: str, build: Path) -> list[str]:
    tools = engine / "out/shader-tools"
    return [str(engine / "out/host-tools/venv/bin/cmake"), "-S", str(engine / "tests/sdk_consumer/renderer"),
            "-B", str(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
            f"-DCMAKE_CXX_COMPILER={compiler}", f"-DCMAKE_MAKE_PROGRAM={engine / 'out/host-tools/venv/bin/ninja'}",
            f"-DCMAKE_PREFIX_PATH={prefix}", f"-DLUDUS_SLANG_COMPILER={tools / 'slang/bin/slangc'}",
            f"-DLUDUS_SPIRV_VALIDATOR={tools / 'spirv-tools/usr/bin/spirv-val'}",
            f"-DLUDUS_SPIRV_CROSS={tools / 'spirv-cross/bin/spirv-cross'}"]


def engine_configure_command(engine: Path, build: Path) -> list[str]:
    """Configure the engine preset with tests and the pinned shader tools, as init.sh selected them."""
    tools = engine / "out/shader-tools"
    return [str(engine / "out/host-tools/venv/bin/cmake"), "--preset", ENGINE_PRESET, "-B", str(build),
            "-DLUDUS_USE_INIT_OPTIONS=ON", "-DLUDUS_BUILD_TESTS=ON",
            f"-DLUDUS_SLANG_COMPILER={tools / 'slang/bin/slangc'}",
            f"-DLUDUS_SPIRV_VALIDATOR={tools / 'spirv-tools/usr/bin/spirv-val'}",
            f"-DLUDUS_SPIRV_CROSS={tools / 'spirv-cross/bin/spirv-cross'}"]


def timed(runner: Runner, command: Sequence[str], **options) -> float:
    start = time.monotonic()
    runner(list(command), **options)
    return round(time.monotonic() - start, 1)


def command_build(arguments, runner: Runner = sdk_release.run) -> int:
    engine = Path(arguments.engine).resolve()
    output = Path(arguments.output)
    build = Path(arguments.build).resolve()
    cmake = str(engine / "out/host-tools/venv/bin/cmake")
    record = {"stage": arguments.stage}
    if arguments.stage == "sdk-consumer":
        record["configure_seconds"] = timed(runner, consumer_configure_command(
            engine, Path(arguments.prefix), arguments.compiler, build))
        record["build_seconds"] = timed(runner, [cmake, "--build", str(build)])
    else:
        stage = find_stage(load_config(resolve_config(engine)), arguments.stage)
        environment = dict(os.environ, CI="true", LUDUS_DIAGNOSTIC_INTERACTIVE="0")
        ccache = shutil.which("ccache")
        if ccache is not None:
            for language in ("C", "CXX"):
                environment[f"CMAKE_{language}_COMPILER_LAUNCHER"] = ccache
            runner([ccache, "--zero-stats"], env=environment)
        record["initialize_seconds"] = timed(runner, [
            "./init.sh", "--cli", "--preset", ENGINE_PRESET, "--preset-only", "--locked", "--with-tests",
            "--no-smoke-app", "--no-system-install"], cwd=engine, env=environment)
        # init.sh prepares dependencies but neither configures nor builds without --ci.
        record["configure_seconds"] = timed(runner, engine_configure_command(engine, build), cwd=engine,
                                            env=environment)
        record["build_seconds"] = timed(runner, [cmake, "--build", str(build), "--target",
                                                 *stage["executables"]], cwd=engine, env=environment)
        if ccache is not None:
            record["ccache"] = runner([ccache, "--show-stats"], env=environment, capture=True).stdout
    write_json(output / f"build-{arguments.stage}.json", record)
    print(json.dumps(record, indent=2))
    return 0


# --- run -----------------------------------------------------------------------

def command_run(arguments) -> int:
    engine = Path(arguments.engine).resolve()
    output = Path(arguments.output).resolve()
    build = Path(arguments.build).resolve()
    ctest = str(engine / "out/host-tools/venv/bin/ctest")
    config_path = resolve_config(engine)
    config = load_config(config_path)
    stage = find_stage(config, arguments.stage)
    listing_command = [ctest, "--test-dir", str(build), "--show-only=json-v1"]
    listing = json.loads(subprocess.run(listing_command, text=True, capture_output=True, check=True).stdout)
    selected, excluded = select_tests(listing, stage)
    if len(selected) == 0:
        raise LaneError(f"stage {arguments.stage} selected no tests in {build}")
    check_deadlines(selected, config)
    selection = output / f"selection-{arguments.stage}.txt"
    selection.write_text("".join(test["name"] + "\n" for test in selected), encoding="utf-8")
    junit = output / f"junit-{arguments.stage}.xml"
    log = output / f"ctest-{arguments.stage}.log"
    # One test at a time: a GPU hang resets the whole engine, and a serial run keeps the fault attributable.
    command = [ctest, "--test-dir", str(build), "--tests-from-file", str(selection), "--parallel", "1",
               "--timeout", str(config["default_timeout_seconds"]), "--output-junit", str(junit), "-V",
               "--no-tests=error"]
    start = time.monotonic()
    with open(log, "w", encoding="utf-8") as output_log:
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        for line in process.stdout:
            output_log.write(line)
            sys.stdout.write(line)
        process.wait()
    wall = round(time.monotonic() - start, 1)
    results = read_junit(junit, config) if junit.is_file() else []
    if len(results) == 0:
        results = [{"name": arguments.stage, "status": "failed", "seconds": wall,
                    "message": f"CTest exited {process.returncode} without a JUnit report"}]
    write_json(output / f"stage-{arguments.stage}.json", {
        "stage": arguments.stage, "title": stage.get("title", arguments.stage),
        "selection": str(config_path.relative_to(engine) if config_path.is_relative_to(engine) else config_path),
        "wall_seconds": wall, "ctest_exit": process.returncode, "excluded": excluded, "results": results})
    counts = {status: sum(1 for result in results if result["status"] == status)
              for status in ("passed", "capability-skip", "failed", "unexplained-skip")}
    print(f"Stage {arguments.stage}: {counts} in {wall} s; {len(excluded)} excluded")
    return 0


# --- report --------------------------------------------------------------------

def read_record(path: Path) -> Optional[dict]:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def build_report(output: Path, stages: Sequence[str], run_url: str) -> dict:
    """Merge the records of one run; a missing record is itself a failure of that step."""
    device = read_record(output / "device.json")
    report = {"schema": REPORT_SCHEMA, "run": run_url, "lane": read_record(output / "lane.json"),
              "sdk": read_record(output / "sdk.json"), "device": device, "stages": [], "problems": []}
    if device is None:
        report["problems"].append("the device identity was not recorded")
    elif device.get("matched") is False:
        report["problems"].append(f"the declared adapter {device.get('pci_id')} was not visible")
    elif describe_shared_pci_id(device) != "":
        report["problems"].append(describe_shared_pci_id(device))
    if report["sdk"] is None:
        report["problems"].append("the published SDK was not installed")
    for stage_id in stages:
        stage = read_record(output / f"stage-{stage_id}.json")
        if stage is None:
            report["problems"].append(f"stage {stage_id} did not complete; see its step log")
            continue
        stage["build"] = read_record(output / f"build-{stage_id}.json")
        report["stages"].append(stage)
    failures = [result for stage in report["stages"] for result in stage["results"] if is_failure(result)]
    report["passed"] = len(report["problems"]) == 0 and len(failures) == 0
    return report


def describe_adapter_cell(device: dict) -> str:
    """Name the recorded adapter, the drivers that share its PCI ID, or say it was not found."""
    if device.get("adapter"):
        return device["adapter"]
    drivers = device.get("drivers", [])
    return f"{len(drivers)} drivers share this PCI ID" if len(drivers) > 1 else "not found"


def ledger_identity(report: dict, date: str) -> dict[str, str]:
    """Return the run's device record in gpu_coverage.py's form (one Vulkan device-lane run)."""
    device = report.get("device") or {}
    sdk = report.get("sdk") or {}
    device_type = str(device.get("device_type", ""))
    adapter = "software" if "CPU" in device_type else "physical"
    if "VIRTUAL_GPU" in device_type:
        adapter = "paravirtual"
    return {
        "backend": "Vulkan",
        "adapter": adapter,
        "device": f"{device['adapter']} ({device.get('pci_id', '')})" if device.get("adapter") else "",
        "driver": str(device.get("driver_info") or device.get("driver") or ""),
        "os": f"{device.get('os', '')}, kernel {device.get('kernel', '')}, {device.get('compositor', '')}",
        "source": "device-lane",
        "commit": str(sdk.get("commit") or ""),
        "date": date,
        "evidence": str(report.get("run") or ""),
    }


def build_ledger_rows(output: Path, report: dict, date: str) -> tuple[list[gpu_coverage.LedgerRow], list[str]]:
    """Return the GPU coverage ledger rows that the stages' ctest logs prove, and any problem."""
    identity = ledger_identity(report, date)
    missing = [name for name in gpu_coverage.IDENTITY_FIELDS if identity[name].strip() == ""]
    if len(missing) != 0:
        return [], [f"no ledger rows: the run did not record {missing}"]
    text = "\n".join((output / f"ctest-{stage['stage']}.log").read_text(encoding="utf-8", errors="replace")
                   for stage in report["stages"] if (output / f"ctest-{stage['stage']}.log").is_file())
    try:
        capability_map = gpu_coverage.load_capabilities(gpu_coverage.DEFAULT_CAPABILITIES)
        coverage = gpu_coverage.build_coverage(gpu_coverage.read_log(text), capability_map, identity)
    except gpu_coverage.InputError as error:
        return [], [f"no ledger rows: {error}"]
    return coverage.rows, coverage.problems()


def render_summary(report: dict) -> str:
    lane = report.get("lane") or {}
    device = report.get("device") or {}
    sdk = report.get("sdk") or {}
    lines = [f"## GPU device lane `{lane.get('lane', 'unknown')}`", ""]
    if sdk:
        lines.append(f"Commit `{sdk.get('commit')}`, published SDK `{sdk.get('archive')}` "
                     f"(Clang {sdk.get('compiler_version')}).")
    if device:
        lines += ["", "| Adapter | PCI ID | Driver | Kernel | OS | Compositor | ICD |",
                  "| --- | --- | --- | --- | --- | --- | --- |",
                  f"| {describe_adapter_cell(device)} | `{device.get('pci_id')}` | "
                  f"{device.get('driver_info')} | {device.get('kernel')} | {device.get('os')} | "
                  f"{device.get('compositor')} | `{device.get('icd')}` |"]
    lines += ["", "| Stage | Passed | Capability skips | Failed | Excluded | Build | Tests |",
              "| --- | --- | --- | --- | --- | --- | --- |"]
    for stage in report["stages"]:
        results = stage["results"]
        build = stage.get("build") or {}
        build_seconds = sum(build.get(key, 0) for key in ("initialize_seconds", "configure_seconds",
                                                          "build_seconds"))
        lines.append(f"| {stage['title']} | {sum(r['status'] == 'passed' for r in results)} | "
                     f"{sum(r['status'] == 'capability-skip' for r in results)} | "
                     f"{sum(is_failure(r) for r in results)} | {len(stage['excluded'])} | "
                     f"{build_seconds:.0f} s | {stage['wall_seconds']:.0f} s |")
    failures = [(stage, result) for stage in report["stages"] for result in stage["results"] if is_failure(result)]
    if report["problems"] or failures:
        lines += ["", "### Failures", ""]
        lines += [f"- {problem}" for problem in report["problems"]]
        for stage, result in failures:
            lost = " — **VK_ERROR_DEVICE_LOST**" if result.get("device_lost") else ""
            lines.append(f"- `{result['name']}` ({stage['stage']}): {result['status']}, "
                         f"{result.get('message', '')}{lost}")
    skips = [(stage, result) for stage in report["stages"] for result in stage["results"]
             if result["status"] == "capability-skip"]
    if skips:
        lines += ["", "### Capability skips", ""]
        lines += [f"- `{result['name']}` ({stage['stage']}): {result['capability']}" for stage, result in skips]
    excluded = [(stage, entry) for stage in report["stages"] for entry in stage["excluded"]]
    if excluded:
        lines += ["", "### Excluded from the default selection", ""]
        lines += [f"- `{entry['name']}` ({stage['stage']}): "
                  f"[#{entry['issue']}](https://github.com/{published_sdk.PUBLISHING_REPOSITORY}/issues/"
                  f"{entry['issue']}) {entry['reason']}" for stage, entry in excluded]
    lines += ["", "Passed." if report["passed"] else "Failed.", ""]
    return "\n".join(lines)


def command_report(arguments) -> int:
    output = Path(arguments.output)
    report = build_report(output, arguments.stage, arguments.run_url)
    rows, problems = build_ledger_rows(output, report, time.strftime("%Y-%m-%d", time.gmtime()))
    report["ledger_rows"] = [row.to_json() for row in rows]
    report["problems"] += problems
    report["passed"] = report["passed"] and len(problems) == 0
    write_json(output / "report.json", report)
    (output / "ledger.md").write_text(gpu_coverage.format_markdown(rows) + "\n", encoding="utf-8")
    summary = render_summary(report)
    if len(rows) != 0:
        summary += "\n".join(["", "### GPU coverage ledger rows", "",
                              "| Backend | Capability | Status | Adapter | Device | Driver | OS | Source | Commit | "
                              "Date | Evidence | Follow-up |",
                              "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |",
                              gpu_coverage.format_markdown(rows), ""])
    (output / "summary.md").write_text(summary, encoding="utf-8")
    write_github("GITHUB_STEP_SUMMARY", summary)
    print(summary)
    return 0 if report["passed"] else 1


# --- entry point ---------------------------------------------------------------

def parse_arguments(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    commands = parser.add_subparsers(dest="command", required=True)
    lane = commands.add_parser("lane")
    lane.add_argument("--lane", required=True)
    lane.add_argument("--gpu-class", required=True)
    lane.add_argument("--pci-id", required=True)
    lane.add_argument("--device", required=True)
    lane.add_argument("--icd", default="")
    lane.add_argument("--output", required=True)
    select = commands.add_parser("select")
    select.add_argument("--main", required=True, help="the main commit this run started from")
    select.add_argument("--commit", default="", help="a promoted commit to test instead of the newest")
    select.add_argument("--repository", default=published_sdk.PUBLISHING_REPOSITORY)
    install = commands.add_parser("install")
    install.add_argument("--commit", required=True)
    install.add_argument("--cache", required=True, help="runner-owned directory kept between runs")
    install.add_argument("--output", required=True, help="the run's record directory")
    install.add_argument("--sdk-directory", required=True, help="where to extract the SDK, outside the records")
    tools = commands.add_parser("tools")
    tools.add_argument("--engine", required=True)
    identity = commands.add_parser("identity")
    identity.add_argument("--output", required=True)
    build = commands.add_parser("build")
    build.add_argument("--stage", required=True)
    build.add_argument("--engine", required=True)
    build.add_argument("--build", required=True)
    build.add_argument("--output", required=True)
    build.add_argument("--prefix", default="", help="the installed SDK, for the sdk-consumer stage")
    build.add_argument("--compiler", default="", help="the SDK's clang++, for the sdk-consumer stage")
    run = commands.add_parser("run")
    run.add_argument("--stage", required=True)
    run.add_argument("--engine", required=True)
    run.add_argument("--build", required=True)
    run.add_argument("--output", required=True)
    report = commands.add_parser("report")
    report.add_argument("--output", required=True)
    report.add_argument("--stage", action="append", default=[], help="a stage this run was to complete")
    report.add_argument("--run-url", default="")
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    arguments = parse_arguments(argv)
    handlers = {"lane": command_lane, "select": command_select, "install": command_install,
                "tools": command_tools, "identity": command_identity, "build": command_build,
                "run": command_run, "report": command_report}
    try:
        return handlers[arguments.command](arguments)
    except (LaneError, sdk_release.ReleaseError, urllib.error.URLError, subprocess.CalledProcessError) as error:
        print(f"::error title=GPU device lane::{error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
