#!/usr/bin/env python3
"""Validate a sealed Ludus memory artifact and report traffic and checkpoint differences."""

# Thanks to RudjiGames and MTuner contributors for the churn and transient-peak
# reporting examples. Ludus reconciles its bounded journal against quiescent
# domain counters. See docs/architecture/memory-profiling.md#artifacts-and-analysis.

import argparse
from collections import defaultdict
import json
from pathlib import Path
import sys

from capture_format import (
    TRAFFIC_FIELDS, apply_operation, counter_delta, number, read_counters, read_operation, require, text,
)
from checkpoints import read_checkpoints, read_ledger, report_checkpoints, verify_checkpoint_replay


# Offline input guard, independent of the runtime's recorder storage budget.
MAX_ARTIFACT_BYTES = 32 * 1024 * 1024


def unique_object(pairs):
    result = {}
    for name, value in pairs:
        require(name not in result, f"duplicate field {name}")
        result[name] = value
    return result


def read_domains(definitions):
    domains = {}
    names = set()
    for definition in definitions:
        identity = number(definition["id"])
        name = text(definition["name"])
        require(identity != 0 and identity not in domains and name not in names, "duplicate or invalid domain")
        first, last = (read_counters(definition[key]) for key in ("begin", "end"))
        totals = counter_delta(first, last)
        domains[identity] = {
            "name": name,
            "begin": first,
            "end": last,
            "traffic": totals,
        }
        names.add(name)
    require(domains, "empty domain selection")
    return domains


def read_sites(definitions):
    sites = {0: None}
    locations = set()
    for identity, definition in enumerate(definitions, 1):
        require(number(definition["id"]) == identity, "invalid site ID order")
        line = number(definition["line"])
        location = (text(definition["path"]), text(definition["function"]), text(definition["module"]), line)
        require(0 < line <= (1 << 32) - 1 and location not in locations, "duplicate or invalid site definition")
        locations.add(location)
        sites[identity] = dict(zip(("path", "function", "module", "line"), location))
    return sites


def validate_events(operations, domains, sites, slots, loss, checkpoints, first_lost, summarize_lifetimes):
    has_ownership = bool(checkpoints)
    live = {} if not checkpoints else dict(checkpoints[0].live)
    activity = {}
    lifetimes = {}
    domain_traffic = defaultdict(lambda: dict.fromkeys(TRAFFIC_FIELDS, 0))
    live_bytes = {identity: data["begin"]["liveBytes"] for identity, data in domains.items()}
    observed_peaks = dict(live_bytes)

    # Thanks to David A. Barrett and Benjamin G. Zorn, "Using Lifetime
    # Predictors to Improve Memory Allocation Performance," PLDI 1993, pp. 187–196
    # (doi:10.1145/155090.155108). Measure mixed lifetimes at each site without
    # adopting a prediction or allocation policy.
    def record_lifetime(origin, stop_ticks, is_completed):
        row = lifetimes.setdefault((origin.domain, origin.site), {
            "completedCount": 0, "completedBytes": 0, "minimumCompletedNs": None, "maximumCompletedNs": None,
            "unfinishedCount": 0, "unfinishedBytes": 0, "minimumUnfinishedAgeNs": None, "maximumUnfinishedAgeNs": None,
        })
        require(stop_ticks >= origin.ticks, "lifetime ends before allocation")
        age = stop_ticks - origin.ticks
        if is_completed:
            prefix, minimum, maximum = "completed", "minimumCompletedNs", "maximumCompletedNs"
        else:
            prefix, minimum, maximum = "unfinished", "minimumUnfinishedAgeNs", "maximumUnfinishedAgeNs"
        row[prefix + "Count"] += 1
        row[prefix + "Bytes"] += origin.size
        row[minimum] = age if row[minimum] is None else min(row[minimum], age)
        row[maximum] = age if row[maximum] is None else max(row[maximum], age)

    def apply_event(operation):
        sequence, ticks = operation.sequence, operation.ticks
        domain, site, size = operation.domain, operation.site, operation.size
        origin, byte_field, count_field = apply_operation(operation, live, slots, has_ownership)
        if operation.kind == "alloc":
            live_bytes[domain] += size
            observed_peaks[domain] = max(observed_peaks[domain], live_bytes[domain])
        elif operation.kind == "free":
            live_bytes[domain] -= size
            if origin is not None and summarize_lifetimes:
                record_lifetime(origin, ticks, True)

        row = activity.setdefault(
            (domain, site),
            {
                **dict.fromkeys(TRAFFIC_FIELDS, 0),
                "firstOperation": sequence,
                "lastOperation": sequence,
                "firstNs": ticks,
                "lastNs": ticks,
            },
        )
        row["lastOperation"] = sequence
        row["firstNs"] = min(row["firstNs"], ticks)
        row["lastNs"] = max(row["lastNs"], ticks)
        row[count_field] += 1
        domain_traffic[domain][count_field] += 1
        if byte_field is not None:
            row[byte_field] += size
            domain_traffic[domain][byte_field] += size

    if checkpoints:
        verify_checkpoint_replay(checkpoints, operations, live, domain_traffic, apply_event, first_lost, loss)
        if summarize_lifetimes:
            for origin in live.values():
                record_lifetime(origin, checkpoints[-1].ticks, False)
    else:
        for operation in operations:
            apply_event(operation)

    for identity, domain in domains.items():
        totals = domain["traffic"]
        if totals is not None:
            for key, observed in domain_traffic[identity].items():
                require(observed <= totals[key], f"{domain['name']}: journal exceeds {key} counter delta")
                if loss == "none":
                    require(observed == totals[key], f"{domain['name']}: journal disagrees with {key} counter delta")
        domain["counterHighWaterBytes"] = domain["end"]["peakBytes"] if domain["end"]["validity"] == 0 else None
        domain["endpoints"] = {
            "beginLiveBytes": domain["begin"]["liveBytes"] if domain["begin"]["validity"] == 0 else None,
            "endLiveBytes": domain["end"]["liveBytes"] if domain["end"]["validity"] == 0 else None,
        }
        # Hook sequence is authoritative for lifetimes. During concurrency it need
        # not match the order of the independent domain counter updates.
        domain["journalOrderPeakBytes"] = observed_peaks[identity] if loss == "none" and totals is not None else None
        del domain["begin"], domain["end"]
    traffic_rows = [
        {"domain": domains[domain]["name"], "site": sites[site], **row}
        for (domain, site), row in sorted(
            activity.items(), key=lambda item: (-item[1]["allocatedBytes"], item[0])
        )
    ]

    lifetime_rows = [
        {"domain": domains[domain]["name"], "site": sites[site], **row}
        for (domain, site), row in sorted(lifetimes.items())
    ]
    return traffic_rows, lifetime_rows


def validate(artifact):
    has_ownership = artifact["schema"] == "ludus-memory-complete"
    require(
        (has_ownership or artifact["schema"] == "ludus-memory-activity")
        and artifact["version"] == "1"
        and artifact["baseline"] == ("proven" if has_ownership else "unproven")
        and artifact["clockUnit"] == "ns",
        "unsupported memory schema or baseline",
    )
    build_flavor = number(artifact["buildFlavorId"])
    require(build_flavor in (1, 2, 3, 4), "unknown build flavor")
    capture = number(artifact["capture"])
    begin, end = (number(artifact[key]) for key in ("beginTicks", "endTicks"))
    slots = number(artifact["liveSlots"])
    limit = number(artifact["eventLimit"])
    tooling = number(artifact["toolingBytes"])
    require(capture and begin <= end and slots >= 2 and limit and tooling, "invalid capture boundary or budget")
    seal = artifact["seal"]
    events = artifact["events"]
    count = number(seal["eventCount"])
    loss = seal["loss"]
    first_lost = number(seal["firstLostOperation"])
    require(isinstance(events, list) and len(events) == count <= limit, "invalid sealed record count")
    for exclusion in artifact["exclusions"]:
        text(exclusion["name"])
        text(exclusion["reason"])
    domains = read_domains(artifact["domains"])
    sites = read_sites(artifact["sites"])
    checkpoints = []
    ledger = None
    lower, upper = 0, count
    if has_ownership:
        ledger = read_ledger(artifact["ledger"], domains, begin)
        checkpoints = read_checkpoints(artifact["checkpoints"], domains, sites, ledger, begin, end, slots)
        lower, upper = checkpoints[0].sequence, checkpoints[-1].sequence
        is_filtered = set(ledger["domains"]) != domains.keys()
    else:
        is_filtered = False
    operations = []
    previous = lower
    for event in events:
        operation = read_operation(event, domains, sites, has_ownership)
        require(
            previous < operation.sequence and (is_filtered or operation.sequence == previous + 1),
            "invalid operation order",
        )
        require(begin <= operation.ticks <= end, "event outside capture interval")
        operations.append(operation)
        previous = operation.sequence

    require(not has_ownership or previous <= upper, "journal extends past terminal checkpoint")
    if loss in ("journal-full", "table-full", "invalid-ownership"):
        require(
            previous < first_lost and (is_filtered or first_lost == previous + 1)
            and (not has_ownership or first_lost <= upper),
            "invalid first lost operation",
        )
        require(loss != "journal-full" or count == limit, "invalid journal-full seal")
        require(
            has_ownership or loss == "journal-full" or count < limit,
            "invalid table loss seal",
        )
    else:
        require(
            (loss in ("none", "reentry") or (has_ownership and loss == "sequence-exhausted")) and first_lost == 0,
            "invalid loss seal",
        )
        require(
            loss != "none" or is_filtered or previous == upper,
            "complete journal does not reach terminal boundary",
        )
    if checkpoints:
        terminal_loss = checkpoints[-1].table_loss
        require(
            terminal_loss != "reentry" if loss == "journal-full" else terminal_loss == loss,
            "checkpoint table loss disagrees with seal",
        )
        if terminal_loss in ("table-full", "invalid-ownership") and loss == terminal_loss:
            require(
                all((checkpoint.table_loss == "none") == (checkpoint.sequence < first_lost)
                    for checkpoint in checkpoints),
                "checkpoint validity disagrees with loss boundary",
            )
        if loss == "journal-full":
            require(
                all(checkpoint.table_loss == "none" for checkpoint in checkpoints if checkpoint.sequence < first_lost),
                "table was lost before the journal's first loss",
            )

    traffic_coverage = "full-activity" if loss == "none" else "reduced-activity"
    report = {
        "capture": capture,
        "buildFlavorId": build_flavor,
        "baseline": artifact["baseline"],
        "coverage": traffic_coverage,
        "loss": loss,
        "firstLostOperation": first_lost or None,
        "interval": {"beginNs": begin, "endNs": end, "recordedOperations": count},
        "toolingBytes": tooling,
    }
    if checkpoints:
        report.update(report_checkpoints(checkpoints, domains, sites, ledger, loss, first_lost))
    summarize_lifetimes = report.get("lifetimeHistoryComplete", False)
    rows, lifetimes = validate_events(
        operations, domains, sites, slots, loss, checkpoints, first_lost, summarize_lifetimes
    )
    report["domains"] = list(domains.values())
    report["sites"] = rows
    if checkpoints:
        report["siteLifetimes"] = lifetimes if summarize_lifetimes else None
    return report


def read_report(path):
    with path.open("rb") as source:
        data = source.read(MAX_ARTIFACT_BYTES + 1)
    require(len(data) <= MAX_ARTIFACT_BYTES, "artifact exceeds the offline reader limit")
    return validate(json.loads(data.decode("utf-8"), object_pairs_hook=unique_object))


def format_location(site):
    return "unknown" if site is None else f"{site['path']}:{site['line']} {site['function']} [{site['module']}]"


def print_checkpoint_report(report):
    if not report["lifetimeHistoryComplete"]:
        print("Lifetime history is incomplete. Exact endpoint differences are shown for verified domains.")
    points = {point["id"]: point for point in report["checkpoints"]}
    for diff in report["checkpointDifferences"]:
        first, last = (points[diff[key]] for key in ("fromCheckpoint", "toCheckpoint"))
        history = "complete journal" if diff["historyComplete"] else "incomplete journal"
        print(f"{first['name']} to {last['name']} | operations {first['sequence']}–{last['sequence']} | {history}")
        if diff["unavailableDomains"]:
            print(f"Checkpoint difference unavailable for {', '.join(diff['unavailableDomains'])}")
        print("Change | Lifetime | Domain | Site | Bytes | Age at checkpoint (ns) | Finding")
        for label, category in (("new", "newlyLive"), ("released", "released"), ("survivor", "survivors")):
            for row in diff[category]:
                print(
                    f"{label} | {row['epoch']}:{row['lifetime']} | {row['domain']} | {format_location(row['site'])} "
                    f"| {row['bytes']} | {row['ageNs']} | {row['finding']}"
                )
    if report["siteLifetimes"]:
        print("Domain | Site | Completed bytes/count | Unfinished bytes/count")
        for row in report["siteLifetimes"]:
            print(
                f"{row['domain']} | {format_location(row['site'])} "
                f"| {row['completedBytes']}/{row['completedCount']} | {row['unfinishedBytes']}/{row['unfinishedCount']}"
            )


def print_report(report):
    interval = report["interval"]
    mode = "Complete" if "ledger" in report else "Activity"
    print(
        f"{mode} {report['capture']} | baseline {report['baseline']} | {report['coverage']} "
        f"| {interval['beginNs']}–{interval['endNs']} ns"
    )
    if report["loss"] != "none":
        first = report["firstLostOperation"] or "unknown"
        print(f"Loss: {report['loss']}, first lost operation: {first}. Site totals are observed events only.")
    for domain in report["domains"]:
        traffic = domain["traffic"]
        print(f"{domain['name']}: {traffic if traffic is not None else 'counter deltas unavailable'}")
    print("Domain | Site | Operations | Alloc bytes/count | Free bytes/count | Failures")
    for row in report["sites"]:
        location = format_location(row["site"])
        print(
            f"{row['domain']} | {location} | {row['firstOperation']}–{row['lastOperation']} "
            f"| {row['allocatedBytes']}/{row['allocationCount']} "
            f"| {row['freedBytes']}/{row['freeCount']} | {row['failureCount']}"
        )

    if "ledger" in report:
        print_checkpoint_report(report)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("artifact", type=Path)
    parser.add_argument("--json", action="store_true", help="write a machine-readable report")
    arguments = parser.parse_args()
    try:
        report = read_report(arguments.artifact)
    except (OSError, ValueError, TypeError, KeyError, AttributeError, RecursionError) as error:
        print(f"Invalid memory artifact: {error}", file=sys.stderr)
        return 1
    if arguments.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    else:
        print_report(report)
    return 0


if __name__ == "__main__":
    sys.exit(main())
