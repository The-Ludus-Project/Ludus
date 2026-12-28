"""Archive monthly hosted reports and review long-window drift without running a benchmark."""
from __future__ import annotations

from datetime import datetime, timedelta
import json
import os
from pathlib import Path
import shutil
import subprocess

import runtime_profile as profile

MINIMUM_AGE = timedelta(weeks=4)
ARCHIVE = "runtime-profile-history"
LANES = {"ubuntu": "linux-clang-profile", "macos": "macos-clang-profile"}


def timestamp(report: dict) -> datetime:
    try:
        return datetime.strptime(report["created_utc"], "%Y-%m-%dT%H:%M:%SZ")
    except (KeyError, TypeError, ValueError) as error:
        raise profile.ProfileError("missing or invalid created_utc, download the original hosted report.json") from error


def identity(report: dict) -> dict:
    return {"created_utc": timestamp(report).strftime("%Y-%m-%dT%H:%M:%SZ"), "commit": report.get("git", {}).get("commit"),
            "run_id": (report.get("ci") or {}).get("GITHUB_RUN_ID")}


def is_hosted_nightly(report: dict) -> bool:
    ci = report.get("ci") or {}
    return (ci.get("GITHUB_EVENT_NAME") == "schedule" and ci.get("GITHUB_REF") == "refs/heads/main"
            and ci.get("RUNNER_ENVIRONMENT") == "github-hosted" and bool(ci.get("GITHUB_RUN_ID"))
            and report.get("preset") in LANES.values() and bool(report.get("git", {}).get("commit")))


def report_gaps(current: dict, reference: dict) -> list[str]:
    gaps = []
    if timestamp(current) - timestamp(reference) < MINIMUM_AGE:
        gaps.append("reference is less than four weeks older")
    for report in (current, reference):
        if not is_hosted_nightly(report) or report["git"].get("dirty") is not False:
            gaps.append("expected a clean hosted nightly on main")
            break
    for key in ("preset", "compiler", "percentile_method", "device"):
        if not current.get(key) or current[key] == "unknown" or current[key] != reference.get(key):
            gaps.append(key)
    for key in ("ImageOS", "ImageVersion"):
        value = (current.get("ci") or {}).get(key)
        if not value or value != (reference.get("ci") or {}).get(key):
            gaps.append(key)
    if (not all(current.get("host", {}).get(key) for key in ("system", "machine", "processor", "logical_cpus"))
            or not profile.same_host(current, reference)):
        gaps.append("host or declared device")
    if not current.get("host", {}).get("release") or current["host"]["release"] != reference.get("host", {}).get("release"):
        gaps.append("OS release")
    gaps.extend(profile.condition_differences(current, reference))
    return gaps


def compare_fixtures(current: dict, reference: dict) -> tuple[dict, dict]:
    """A changed fixture invalidates only its own metrics."""
    previous = {entry["id"]: entry for entry in reference["scenarios"]}
    latest = {entry["id"]: entry for entry in current["scenarios"]}
    gaps = {}
    matched = []
    for name in sorted(previous.keys() | latest.keys()):
        before, after = previous.get(name, {}), latest.get(name, {})
        if before.get("status") != "passed" or after.get("status") != "passed":
            gaps[name] = "missing, failed or skipped"
            continue
        fields = ("fixture", "description", "command", "environment", "warmup", "repetitions", "observations", "adapter")
        changes = [key for key in fields if before.get(key) != after.get(key)]
        if changes or not after.get("command") or not after.get("fixture"):
            gaps[name] = "fixture changed or incomplete: " + (", ".join(changes) or "command or fixture")
            continue
        if not after.get("metrics") or after["metrics"].keys() != before.get("metrics", {}).keys():
            gaps[name] = "metric set changed or missing"
            continue
        matched.append(after)
    deltas = profile.compare({**current, "scenarios": matched}, reference)
    for entry in matched:
        name = entry["id"]
        if name not in deltas:
            gaps[name] = "no comparable medians"
        else:
            for metric, delta in deltas[name].items():
                delta["current_median"] = entry["metrics"][metric]["median"]
    return deltas, gaps


def review(paths: list[Path], baseline: Path) -> dict:
    """Prefer the newest eligible nightly. Keep the reason for every newer gap."""
    reference = profile.load_report(baseline)
    result = {"timing_policy": "report-only", "reference": identity(reference), "verdict": "gap",
              "gaps": [], "comparison": {}}
    for current in sorted(map(profile.load_report, paths), key=timestamp, reverse=True):
        reasons = report_gaps(current, reference)
        if reasons:
            result["gaps"].append({**identity(current), "reasons": reasons})
            continue
        deltas, gaps = compare_fixtures(current, reference)
        if not deltas:
            result["gaps"].append({**identity(current), "reasons": ["no comparable scenarios"], "scenarios": gaps})
            continue
        result.update(verdict="comparable", nightly=identity(current), comparison=deltas, scenario_gaps=gaps)
        break
    return result


def archive(directory: Path, commit: str, run_id: str) -> None:
    """Append the first successful report per lane and UTC month, without replacing assets."""
    assets = []
    for lane, preset in LANES.items():
        path = directory / f"runtime-profile-{lane}" / "report.json"
        if not path.is_file():
            print(f"Missing {lane} report, retry on the next schedule.")
            continue
        report = profile.load_report(path)
        if (not is_hosted_nightly(report) or report["preset"] != preset
                or report["git"]["commit"] != commit or report["ci"]["GITHUB_RUN_ID"] != run_id):
            raise profile.ProfileError(f"unexpected {lane} report provenance, check the scheduled run and commit")
        statuses = {entry["status"] for entry in report["scenarios"]}
        if report["git"].get("dirty") is not False or "passed" not in statuses or statuses - {"passed", "skipped"}:
            print(f"No clean successful {lane} report, retry on the next schedule.")
            continue
        asset = directory / f"{lane}-{timestamp(report):%Y-%m}.report.json"
        shutil.copyfile(path, asset)
        assets.append(asset)
    if not assets:
        return
    release = subprocess.run(["gh", "release", "view", ARCHIVE, "--json", "assets"],
                             capture_output=True, text=True, check=False)
    if release.returncode:
        if "release not found" not in release.stderr.lower():
            raise profile.ProfileError(f"cannot read {ARCHIVE}, check release access: {release.stderr.strip()}")
        subprocess.run(["gh", "release", "create", ARCHIVE, "--target", commit, "--prerelease", "--latest=false",
                        "--title", "Monthly hosted runtime profiles",
                        "--notes", "Append-only reports for the weekly performance review. Timings are report-only.",
                        *assets], check=True)
        return
    existing = {asset["name"] for asset in json.loads(release.stdout)["assets"]}
    for asset in assets:
        if asset.name not in existing:
            subprocess.run(["gh", "release", "upload", ARCHIVE, asset], check=True)


if __name__ == "__main__":
    archive(Path("out/monthly-profiles"), os.environ["GITHUB_SHA"], os.environ["GITHUB_RUN_ID"])
