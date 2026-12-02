"""Validate retained live sets and compare exact checkpoint endpoints."""

from collections import defaultdict
from dataclasses import dataclass

from capture_format import TRAFFIC_FIELDS, counter_delta, number, read_counters, read_operation, read_owner, require, text


MAX_CHECKPOINTS = 8
MAX_DOMAIN_COUNT = 32
MAX_NAME_BYTES = 191
TABLE_LOSSES = ("none", "table-full", "invalid-ownership", "reentry", "sequence-exhausted")


@dataclass
class Checkpoint:
    identity: int
    name: str
    owner: tuple[int, int]
    expectation: str
    ticks: int
    sequence: int
    table_loss: str
    domains: dict
    live: dict


def read_ledger(encoded, selected, capture_begin):
    epoch, begin = (number(encoded[key]) for key in ("epoch", "beginTicks"))
    domains = [number(identity) for identity in encoded["domains"]]
    require(
        epoch and begin <= capture_begin and encoded["proof"] == "quiescent-empty",
        "invalid ledger proof",
    )
    require(
        domains == sorted(set(domains)) and all(0 < identity <= MAX_DOMAIN_COUNT for identity in domains)
        and selected.keys() <= set(domains),
        "invalid ledger coverage",
    )
    return {"epoch": epoch, "beginNs": begin, "proof": encoded["proof"], "domains": domains}


def read_checkpoint(encoded, domains, sites, ledger, slots):
    name = text(encoded["name"])
    owner = read_owner(encoded)
    expectation = encoded["expectation"]
    require(
        len(name.encode("utf-8")) <= MAX_NAME_BYTES and owner != (1, 0)
        and (expectation == "observe" or (expectation == "owner-released" and owner[0] > 1)),
        "invalid checkpoint name or expectation",
    )
    identity, ticks, sequence = (number(encoded[key]) for key in ("id", "ticks", "sequence"))
    table_loss = encoded["tableLoss"]
    require(table_loss in TABLE_LOSSES, "invalid checkpoint table health")
    samples = {}
    for sample in encoded["domains"]:
        domain = number(sample["id"])
        require(domain in domains and domain not in samples, "invalid checkpoint domain")
        validity, counters = sample["validity"], read_counters(sample["counters"])
        if table_loss != "none":
            require(validity == "table-lost", "invalid lost-table checkpoint")
        elif counters["validity"] != 0:
            require(validity == "invalid-counters", "invalid checkpoint counter validity")
        else:
            require(validity in ("exact", "counter-mismatch"), "invalid checkpoint validity")
        samples[domain] = validity, counters
    require(samples.keys() == domains.keys(), "incomplete checkpoint domain set")

    live = {}
    totals = defaultdict(lambda: [0, 0])
    lifetimes = set()
    require(len(encoded["live"]) <= slots // 2, "checkpoint exceeds table limit")
    for entry in encoded["live"]:
        origin = read_operation(entry, domains, sites, True)
        require(
            origin.kind == "alloc" and 0 < origin.lifetime == origin.sequence <= sequence
            and ledger["beginNs"] <= origin.ticks <= ticks and origin.address
            and origin.address not in live and origin.lifetime not in lifetimes
            and samples[origin.domain][0] == "exact",
            "invalid checkpoint allocation",
        )
        live[origin.address] = origin
        lifetimes.add(origin.lifetime)
        totals[origin.domain][0] += origin.size
        totals[origin.domain][1] += 1
    for domain, (validity, counters) in samples.items():
        if validity == "exact":
            require(
                totals[domain] == [counters["liveBytes"], counters["liveBlocks"]],
                "checkpoint does not reconcile with live counters",
            )
    return Checkpoint(identity, name, owner, expectation, ticks, sequence, table_loss, samples, live)


def read_checkpoints(encoded, domains, sites, ledger, begin, end, slots):
    require(isinstance(encoded, list) and 2 <= len(encoded) <= MAX_CHECKPOINTS, "invalid checkpoint count")
    checkpoints = []
    origins = {}
    last_exact = {}
    invalid_domains = set()
    for index, data in enumerate(encoded, 1):
        point = read_checkpoint(data, domains, sites, ledger, slots)
        require(point.identity == index and begin <= point.ticks <= end, "invalid checkpoint ID or time")
        for origin in point.live.values():
            require(origins.setdefault(origin.lifetime, origin) == origin, "checkpoint changed allocation origin")
            prior = last_exact.get(origin.domain)
            if prior is not None:
                require(
                    prior.live.get(origin.address) == origin
                    or (origin.sequence > prior.sequence and origin.ticks >= prior.ticks),
                    "an old lifetime reappeared in a checkpoint",
                )
        if checkpoints:
            prior = checkpoints[-1]
            require(prior.sequence <= point.sequence and prior.ticks <= point.ticks, "checkpoint went backwards")
            require(
                prior.table_loss == "none" or point.table_loss in (prior.table_loss, "reentry"),
                "checkpoint restored a lost table within one epoch",
            )
            for domain, (_, counters) in point.domains.items():
                counter_delta(prior.domains[domain][1], counters)
        for domain, (validity, _) in point.domains.items():
            if validity == "exact":
                require(domain not in invalid_domains, "checkpoint restored an invalid domain within one epoch")
                last_exact[domain] = point
            else:
                invalid_domains.add(domain)
        checkpoints.append(point)

    first, last = checkpoints[0], checkpoints[-1]
    for endpoint, expected_name, key, ticks in (
        (first, "Capture begin", "begin", begin), (last, "Capture end", "end", end)
    ):
        require(
            (endpoint.name, endpoint.owner, endpoint.expectation, endpoint.ticks)
            == (expected_name, (0, 0), "observe", ticks),
            "invalid checkpoint endpoint",
        )
        for domain, (_, counters) in endpoint.domains.items():
            require(counters == domains[domain][key], "checkpoint disagrees with endpoint counters")
    require(
        first.table_loss == "none" and all(validity == "exact" for validity, _ in first.domains.values()),
        "Complete capture began without an exact checkpoint",
    )
    return checkpoints


def has_complete_history(sequence, first_lost, loss):
    return loss == "none" or (first_lost != 0 and sequence < first_lost)


def verify_checkpoint_replay(checkpoints, operations, live, traffic, apply_event, first_lost, loss):
    first = checkpoints[0]
    previous_ticks = first.ticks
    index = 0
    for point in checkpoints[1:]:
        while index < len(operations) and operations[index].sequence <= point.sequence:
            operation = operations[index]
            require(previous_ticks <= operation.ticks <= point.ticks, "operation outside its checkpoint interval")
            apply_event(operation)
            index += 1
        previous_ticks = point.ticks
        if has_complete_history(point.sequence, first_lost, loss):
            exact = {domain for domain, (validity, _) in point.domains.items() if validity == "exact"}
            require(
                {address: origin for address, origin in live.items() if origin.domain in exact} == point.live,
                "checkpoint disagrees with journal live set",
            )
            for domain, (_, counters) in point.domains.items():
                totals = counter_delta(first.domains[domain][1], counters)
                if totals is not None:
                    require(
                        all(traffic[domain][key] == totals[key] for key in TRAFFIC_FIELDS),
                        "checkpoint counter deltas disagree with journal",
                    )
        elif first_lost != 0:
            for address, origin in point.live.items():
                require(
                    origin.sequence >= first_lost or live.get(address) == origin,
                    "checkpoint changed a lifetime from the recorded prefix",
                )


# Thanks to RudjiGames and MTuner contributors for connecting investigation
# findings to their timeline and allocation sites. Ludus uses explicit owner
# expectations and verified checkpoint endpoints. See github.com/RudjiGames/MTuner.
def compare_checkpoints(first, last, domains, sites, epoch, loss, first_lost):
    exact_domains = {
        domain for domain in domains if first.domains[domain][0] == last.domains[domain][0] == "exact"
    }
    before = {origin.lifetime: origin for origin in first.live.values() if origin.domain in exact_domains}
    after = {origin.lifetime: origin for origin in last.live.values() if origin.domain in exact_domains}

    def describe(origin, ticks, finding):
        return {
            "epoch": epoch,
            "lifetime": origin.lifetime,
            "domain": domains[origin.domain]["name"],
            "site": sites[origin.site],
            "address": origin.address,
            "bytes": origin.size,
            "allocatedNs": origin.ticks,
            "ageNs": ticks - origin.ticks,
            "owner": origin.owner[0],
            "ownerGeneration": origin.owner[1],
            "finding": finding,
        }

    def classify(origin, is_survivor):
        if origin.owner == (1, 0):
            return "process-lifetime"
        if last.expectation == "owner-released" and origin.owner == last.owner:
            return "owner-survivor" if is_survivor else "owner-still-live"
        return "scoped-owner" if origin.owner[0] else "unknown-owner"

    return {
        "fromCheckpoint": first.identity,
        "toCheckpoint": last.identity,
        "historyComplete": has_complete_history(last.sequence, first_lost, loss),
        "exactDomains": [domains[domain]["name"] for domain in domains if domain in exact_domains],
        "unavailableDomains": [domains[domain]["name"] for domain in domains if domain not in exact_domains],
        "newlyLive": [describe(after[key], last.ticks, classify(after[key], False))
                      for key in sorted(after.keys() - before.keys())],
        "released": [describe(before[key], first.ticks, "released-between-checkpoints")
                     for key in sorted(before.keys() - after.keys())],
        "survivors": [describe(after[key], last.ticks, classify(after[key], True))
                      for key in sorted(before.keys() & after.keys())],
    }


def report_checkpoints(checkpoints, domains, sites, ledger, loss, first_lost):
    return {
        "ledger": ledger,
        "lifetimeHistoryComplete": loss == "none" and all(
            validity == "exact" for point in checkpoints for validity, _ in point.domains.values()
        ),
        "checkpoints": [
            {
                "id": point.identity,
                "name": point.name,
                "owner": point.owner[0],
                "ownerGeneration": point.owner[1],
                "expectation": point.expectation,
                "ticks": point.ticks,
                "sequence": point.sequence,
                "tableLoss": point.table_loss,
                "domains": [
                    {
                        "name": domains[domain]["name"],
                        "validity": validity,
                        "liveBytes": counters["liveBytes"] if counters["validity"] == 0 else None,
                        "liveBlocks": counters["liveBlocks"] if counters["validity"] == 0 else None,
                    }
                    for domain, (validity, counters) in point.domains.items()
                ],
            }
            for point in checkpoints
        ],
        "checkpointDifferences": [
            compare_checkpoints(first, last, domains, sites, ledger["epoch"], loss, first_lost)
            for first, last in zip(checkpoints, checkpoints[1:])
        ],
    }
