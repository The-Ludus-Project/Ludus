"""Reconcile Complete artifacts with the scripted allocator workload and its independent clock bounds."""

import copy
import json
from pathlib import Path
import subprocess
import sys

from verify import REPORT, analyze, check_rejected, require


BLOCK_BYTES = 64
GALLERY = "Acceptance.Gallery"
EXPECTED_SITE = {
    "path": "tests/sdk_consumer/memory_activity/checkpoints.cpp",
    "function": "AllocateForOwner",
    "module": "installed-sdk-memory-checkpoints",
    "line": 93,
}


def check_complete(artifact, ledger_path):
    report = analyze(artifact)
    require(report["baseline"] == "proven" and report["loss"] == "none", "expected proven complete capture")
    require(len(report["ledger"]["domains"]) == 2 and report["lifetimeHistoryComplete"], "wrong ledger coverage")
    # The workload supplies one independently enumerated sequence. Auxiliary
    # operations 3 and 7 belong to the ledger but are outside the capture filter.
    encoded = json.loads(artifact.read_text(encoding="utf-8"))
    operations = {int(event["sequence"]): event for event in encoded["events"]}
    require(list(operations) == [2, 4, 5, 6, 8, 9, 10], "unexpected operation sequence or filter")
    require(
        operations[2]["address"] == operations[6]["address"]
        and operations[2]["lifetime"] == operations[5]["lifetime"] == "2"
        and operations[6]["lifetime"] == "6",
        "address reuse did not create a new lifetime",
    )
    require(
        [point["sequence"] for point in report["checkpoints"]] == [1, 7, 8, 10],
        "wrong operation boundaries, or the sealed artifact changed after end",
    )
    require(
        [point["domains"][0]["liveBytes"] for point in report["checkpoints"]]
        == [BLOCK_BYTES, 3 * BLOCK_BYTES, 2 * BLOCK_BYTES, 2 * BLOCK_BYTES],
        "checkpoint bytes disagree with the fixture ledger",
    )
    difference = report["checkpointDifferences"][1]
    require(
        (difference["fromCheckpoint"], difference["toCheckpoint"]) == (2, 3)
        and difference["historyComplete"] and difference["exactDomains"] == [GALLERY]
        and not difference["newlyLive"] and not difference["unavailableDomains"],
        "expected exact Gallery load-to-unload interval",
    )
    (released,) = difference["released"]
    require(released["lifetime"] == 4 and released["bytes"] == BLOCK_BYTES, "wrong released allocation")
    process, retained = difference["survivors"]
    require(
        [(row["lifetime"], row["bytes"], row["owner"], row["ownerGeneration"], row["finding"])
         for row in (process, retained)]
        == [(1, BLOCK_BYTES, 1, 0, "process-lifetime"), (6, BLOCK_BYTES, 7, 1, "owner-survivor")],
        "process storage and retained owner allocation were not distinguished",
    )
    values = tuple(map(int, ledger_path.read_text(encoding="utf-8").split()))
    process_record, retained_record = values[:3], values[3:6]
    unload_lo, unload_hi = values[6:]
    unload_ticks = report["checkpoints"][2]["ticks"]
    require(unload_lo <= unload_ticks <= unload_hi, "unload checkpoint lies outside the fixture clock bounds")
    for row, (address, allocated_lo, allocated_hi) in ((process, process_record), (retained, retained_record)):
        require(
            row["address"] == address and row["site"] == EXPECTED_SITE
            and allocated_lo <= row["allocatedNs"] <= allocated_hi
            and unload_lo - allocated_hi <= row["ageNs"] <= unload_hi - allocated_lo
            and row["ageNs"] == unload_ticks - row["allocatedNs"],
            "survivor address, site, or age disagrees with independent allocation evidence",
        )
    (summary,) = report["siteLifetimes"]
    require(
        summary["site"] == EXPECTED_SITE
        and (summary["completedCount"], summary["completedBytes"]) == (3, 3 * BLOCK_BYTES)
        and (summary["unfinishedCount"], summary["unfinishedBytes"]) == (2, 2 * BLOCK_BYTES),
        "site lifetime summary disagrees with fixture ledger",
    )
    misclassified = sum(row["bytes"] for row in difference["survivors"])
    require(misclassified == 128, "classifying every allocation at this site as short-lived misses 128 bytes")
    print(f"Treating the whole site as short-lived misses {misclassified} bytes at Gallery unload.")
    return report, encoded


def check_journal_loss(report, complete):
    require(
        report["capture"] > complete["capture"] and report["ledger"]["epoch"] == complete["ledger"]["epoch"]
        and report["loss"] == "journal-full" and report["firstLostOperation"] == 15,
        "journal restart or loss boundary is wrong",
    )
    require(not report["lifetimeHistoryComplete"] and report["siteLifetimes"] is None, "invented lifetime history")
    difference = report["checkpointDifferences"][0]
    require(
        difference["exactDomains"] == [GALLERY] and not difference["historyComplete"],
        "journal loss should preserve exact checkpoint endpoints and qualify the history",
    )
    (process,) = difference["survivors"]
    (released,) = difference["released"]
    (replacement,) = difference["newlyLive"]
    require(
        (process["lifetime"], released["lifetime"], replacement["lifetime"]) == (1, 6, 15)
        and replacement["address"] == released["address"]
        and replacement["ownerGeneration"] == 2 and replacement["finding"] == "scoped-owner",
        "lost journal substituted identities or confused owner generations",
    )


def check_restart(report, reduced):
    require(
        report["capture"] > reduced["capture"] and report["ledger"]["epoch"] == reduced["ledger"]["epoch"]
        and report["lifetimeHistoryComplete"] and len(report["checkpoints"]) == 8
        and report["checkpoints"][-1]["name"] == "Capture end",
        "restart lost the continuous ledger, or exhaustion consumed the terminal slot",
    )
    require(
        {row["lifetime"] for row in report["checkpointDifferences"][-1]["released"]} == {1, 15},
        "restart lost origins created before or between journals",
    )


def check_lost_table(report, previous, reason, first_lost):
    require(
        report["ledger"]["epoch"] > previous["ledger"]["epoch"] and report["loss"] == reason
        and report["firstLostOperation"] == first_lost and not report["lifetimeHistoryComplete"],
        "table loss or independent epoch is incorrect",
    )
    require(report["checkpoints"][0]["domains"][0]["validity"] == "exact", "initial snapshot was lost")
    for point in report["checkpoints"][1:]:
        require(
            point["tableLoss"] == reason and point["domains"][0]["validity"] == "table-lost",
            "lost ownership did not invalidate later checkpoints",
        )
    for difference in report["checkpointDifferences"]:
        require(
            not difference["exactDomains"] and difference["unavailableDomains"] == [GALLERY]
            and not any(difference[key] for key in ("newlyLive", "released", "survivors")),
            "reported exact differences after table loss",
        )


def check_corruptions(artifact, encoded, corrupt):
    def remove_seal(data):
        del data["seal"]

    def remove_live_origin(data):
        data["checkpoints"][2]["live"].pop()

    def relabel_owner(data):
        data["checkpoints"][2]["live"][0].update(owner="900", ownerGeneration="1")

    def omit_filtered_event(data):
        data["events"].pop(0)
        data["seal"]["eventCount"] = str(len(data["events"]))

    def forge_terminal_boundary(data):
        data["checkpoints"][-1]["sequence"] = "9"

    for mutate in (remove_seal, remove_live_origin, relabel_owner, omit_filtered_event, forge_terminal_boundary):
        candidate = copy.deepcopy(encoded)
        mutate(candidate)
        corrupt.write_text(json.dumps(candidate), encoding="utf-8")
        check_rejected(corrupt)
    corrupt.write_bytes(artifact.read_bytes()[:-1].rsplit(b"}", 1)[0])
    check_rejected(corrupt)


def main():
    producer, directory = sys.argv[1:]
    output = Path(directory)
    output.mkdir(parents=True, exist_ok=True)
    full, journal, restart, table, reentry, ledger = (
        output / name for name in (
            "checkpoints.json", "checkpoints-journal-loss.json", "checkpoints-restart.json",
            "checkpoints-table-loss.json", "checkpoints-reentry.json", "checkpoints-fixture-ledger.txt",
        )
    )
    subprocess.run([producer, full, journal, restart, table, reentry, ledger], check=True)
    complete, encoded = check_complete(full, ledger)
    reduced, recovered = analyze(journal), analyze(restart)
    check_journal_loss(reduced, complete)
    check_restart(recovered, reduced)
    lost_table = analyze(table)
    check_lost_table(lost_table, recovered, "table-full", 2)
    check_lost_table(analyze(reentry), lost_table, "reentry", None)
    check_corruptions(full, encoded, output / "corrupt-checkpoint.json")

    readable = subprocess.run([sys.executable, REPORT, full], check=True, capture_output=True, text=True).stdout
    require(
        "Gallery loaded to Gallery unloaded" in readable and "owner-survivor" in readable
        and "process-lifetime" in readable and "checkpoints.cpp:93" in readable,
        "readable report did not connect the finding to the site and owner interval",
    )
    reduced_text = subprocess.run([sys.executable, REPORT, journal], check=True, capture_output=True, text=True).stdout
    require("Lifetime history is incomplete" in reduced_text, "readable report concealed journal loss")


if __name__ == "__main__":
    main()
