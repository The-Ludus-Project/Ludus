"""Common field and accounting validation for Ludus memory artifacts."""

from typing import NamedTuple
import re


UINT64_MAX = (1 << 64) - 1
TRAFFIC_FIELDS = ("allocatedBytes", "freedBytes", "allocationCount", "freeCount", "failureCount")
COUNTER_FIELDS = (*TRAFFIC_FIELDS, "rejectedCount", "liveBytes", "liveBlocks", "peakBytes", "validity")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def number(value):
    require(isinstance(value, str) and re.fullmatch(r"0|[1-9][0-9]{0,19}", value), "invalid unsigned field")
    result = int(value)
    require(result <= UINT64_MAX, "unsigned field out of range")
    return result


def text(value):
    require(isinstance(value, str) and value and "\0" not in value, "invalid definition text")
    value.encode("utf-8")  # Reject lone escaped surrogate code points.
    return value


def read_counters(encoded):
    counters = {name: number(encoded[name]) for name in COUNTER_FIELDS}
    require(counters["validity"] in (0, 1, 2), "unknown accounting validity")
    if counters["validity"] == 0:
        require(
            counters["allocatedBytes"] - counters["freedBytes"] == counters["liveBytes"]
            and counters["allocationCount"] - counters["freeCount"] == counters["liveBlocks"]
            and counters["peakBytes"] >= counters["liveBytes"],
            "invalid quiescent counters",
        )
    return counters


def counter_delta(first, last):
    require(first["validity"] == 0 or last["validity"] != 0, "invalid accounting validity transition")
    if first["validity"] != 0 or last["validity"] != 0:
        return None
    totals = {key: last[key] - first[key] for key in (*TRAFFIC_FIELDS, "rejectedCount")}
    require(min(totals.values()) >= 0 and last["peakBytes"] >= first["peakBytes"], "counters went backwards")
    return totals


def read_owner(record):
    owner = number(record["owner"]), number(record["ownerGeneration"])
    require((owner[0] <= 1) == (owner[1] == 0), "invalid allocation owner")
    return owner


class Operation(NamedTuple):
    sequence: int
    kind: str
    ticks: int
    thread: int
    domain: int
    site: int
    address: int
    size: int
    alignment: int
    lifetime: int
    owner: tuple[int, int]

    def identity(self):
        return self.lifetime, self.domain, self.site, self.address, self.size, self.alignment, self.owner


def read_operation(event, domains, sites, has_ownership):
    operation = Operation(
        number(event["sequence"]),
        event["kind"],
        *(number(event[key]) for key in ("ticks", "thread", "domain", "site", "address", "bytes", "alignment", "lifetime")),
        read_owner(event) if has_ownership else (0, 0),
    )
    require(operation.domain in domains and operation.site in sites, "undefined event domain or site")
    require(
        operation.size and operation.alignment and not (operation.alignment & (operation.alignment - 1)),
        "invalid event layout",
    )
    return operation


def apply_operation(operation, live, slots, has_ownership):
    address = operation.address
    if operation.kind == "alloc":
        require(
            operation.lifetime == operation.sequence and address and address not in live,
            "invalid allocation identity",
        )
        live[address] = operation
        require(len(live) <= slots // 2, "live table exceeded its load limit")
        return None, "allocatedBytes", "allocationCount"
    if operation.kind == "free":
        require(address, "null free event")
        origin = live.get(address)
        if operation.lifetime == 0:
            require(
                not has_ownership and origin is None and operation.site == 0,
                "invalid baseline-unknown free",
            )
        else:
            require(
                origin is not None and origin.identity() == operation.identity(),
                "free disagrees with origin",
            )
            del live[address]
        return origin, "freedBytes", "freeCount"
    if operation.kind == "failure":
        require(
            address == 0 and operation.lifetime == 0 and operation.owner == (0, 0),
            "failed request has a lifetime or owner",
        )
        return None, None, "failureCount"
    raise ValueError("unknown event kind")
