#!/usr/bin/env python3
"""Compare develop's effective required check providers with the reviewed rollout phase."""
from __future__ import annotations

import argparse
import os
import sys

from develop_health import GATE_JOB, GitHub, HealthError


ACTIONS_APP_ID = 15368
BASE_CHECKS = ("Ubuntu Clang", "Host tooling (ludus_tools) unit tests", "Public API documentation")
MAX_RULES = 100


def read_checks(entries: list, provider: str) -> set[tuple[str, int | None]]:
    if not isinstance(entries, list):
        raise HealthError("Missing required check list.")
    checks = set()
    for entry in entries:
        context = entry["context"]
        identifier = entry.get(provider)
        if not isinstance(context, str) or not context or (identifier is not None and type(identifier) is not int):
            raise HealthError("Invalid check or provider.")
        checks.add((context, identifier))
    return checks


def read_rulesets(client) -> set[tuple[str, int | None]]:
    # GitHub's effective branch rules include active inherited rulesets.
    rules = client.get(f"rules/branches/develop?per_page={MAX_RULES}")
    if not isinstance(rules, list) or len(rules) >= MAX_RULES:
        raise HealthError("Missing or potentially truncated develop rules.")
    checks = set()
    for rule in rules:
        if rule["type"] == "required_status_checks":
            checks.update(read_checks(rule["parameters"]["required_status_checks"], "integration_id"))
    return checks


def read_classic(client) -> set[tuple[str, int | None]]:
    # The branch summary exposes classic checks separately, including an explicit
    # off state. A forbidden protection request alone cannot establish absence.
    protection = client.get("branches/develop")["protection"]
    required = protection["required_status_checks"]
    checks = read_checks(required["checks"], "app_id")
    if {name for name, _ in checks} != set(required["contexts"]):
        raise HealthError("Classic contexts lack provider metadata.")
    if protection["enabled"] is False and not checks and required.get("enforcement_level") == "off":
        return set()
    if protection["enabled"] is not True:
        raise HealthError("Classic protection state is ambiguous.")
    return checks


def audit(client, phase: str) -> int:
    names = BASE_CHECKS + ((GATE_JOB,) if phase == "required" else ())
    expected = {(name, ACTIONS_APP_ID) for name in names}
    observed = set()
    has_unknown = False
    print(f"develop / {GATE_JOB} {phase}")
    for source, read in (("rulesets", read_rulesets), ("classic", read_classic)):
        try:
            checks = read(client)
        except (HealthError, KeyError, TypeError, ValueError, AttributeError) as error:
            print(f"UNKNOWN {source}: {error} Verify read permissions and retry.")
            has_unknown = True
            continue
        print(f"{source}: {len(checks)} required checks")
        for name, identifier in sorted(checks, key=str):
            print(f"  {name} (provider {identifier})")
        observed.update(checks)
    extra = observed - expected
    missing = expected - observed if not has_unknown else set()
    for name, identifier in sorted(extra, key=str):
        print(f"DRIFT unexpected: {name} (provider {identifier})")
    for name, identifier in sorted(missing):
        print(f"DRIFT missing: {name} (provider {identifier})")
    if extra or missing:
        print("Review with the branch administrator before staging.")
    if has_unknown:
        return 2
    if extra or missing:
        return 1
    print("MATCH")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--phase", required=True, choices=("advisory", "required"))
    arguments = parser.parse_args()
    try:
        client = GitHub(os.environ["GITHUB_REPOSITORY"], os.environ["GITHUB_TOKEN"])
    except (KeyError, HealthError) as error:
        print(f"UNKNOWN: {error} Set GITHUB_REPOSITORY and GITHUB_TOKEN.", file=sys.stderr)
        return 2
    return audit(client, arguments.phase)


if __name__ == "__main__":
    raise SystemExit(main())
