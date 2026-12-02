"""Offline acceptance report for two accepted CLI resource-use exports."""
import argparse
from dataclasses import dataclass
import json
from pathlib import Path


@dataclass(frozen=True)
class Use:
    operation: str
    resource: str
    version: int
    access: str
    defined: bool | None = None


class Snapshot:
    def __init__(self, export):
        plan = export["plan"]
        self.revision = plan["semantic_digest"]
        self.operations = {operation["id"]: operation for operation in plan["passes"]}
        self.orders = {name: index for index, name in enumerate(self.operations, 1)}
        self.uses = {}
        self.owners = {entry["instance"]: (entry["source"], entry["configuration"]) for entry in plan["activity"]}
        self.writers = {}
        for row in export["resource_uses"]:
            resource = row["resource"]
            for record in row["uses"]:
                operation = plan["passes"][record["operation"]]["id"]
                if "read" in record:
                    self.add(Use(operation, resource, record["read"], "Read"))
                if "write" in record:
                    self.add(Use(operation, resource, record["write"], "Write", record["defined"]))
                    self.writers[resource, record["write"]] = operation
            for root in row["roots"]:
                self.operations.setdefault(root["id"], {
                    "kind": root["kind"], "source": plan["source"], "asset_configuration": plan["configuration"],
                })
                self.add(Use(root["id"], resource, root["version"], root["kind"]))

    def add(self, use):
        self.uses.setdefault(use.operation, []).append(use)

    def operation_key(self, name):
        operation = self.operations[name]
        return (name, operation["source"], operation["asset_configuration"],
                operation.get("source_kind", operation.get("pipeline", {}).get("kind", operation["kind"])))

    def producer(self, use):
        return self.writers.get((use.resource, use.version))

    def describe(self, use):
        order = f"#{self.orders[use.operation]} " if use.operation in self.orders else ""
        writer = self.producer(use)
        producer = f" (writer {writer})" if writer and use.access != "Write" else ""
        defined = " (undefined)" if use.defined is False else ""
        return f"{order}{use.operation} {use.access} {use.resource}@{use.version}{defined}{producer}"

    def explain(self, name):
        source, configuration = self.operation_key(name)[1:3]
        neighbors = ", ".join(self.operations[name].get("dependencies", ())) or "none"
        endpoints = "; ".join(self.describe(use) for use in self.uses.get(name, ())) or "none"
        return f"{name} [{source}#{configuration}] · dependencies: {neighbors} · endpoints: {endpoints}"


def plausible(before, old, after, new):
    old_identity, old_file, _, old_kind = before.operation_key(old)
    new_identity, new_file, _, new_kind = after.operation_key(new)
    return old_kind == new_kind and (old_file == new_file or
                                     old_identity.rpartition("/")[0] == new_identity.rpartition("/")[0])


def compare(old_export, new_export, confirmation=None):
    before, after = Snapshot(old_export), Snapshot(new_export)
    matched = {name: name for name in before.operations.keys() & after.operations.keys()
               if before.operation_key(name) == after.operation_key(name)}
    old_unmatched = before.operations.keys() - matched.values()
    new_unmatched = after.operations.keys() - matched.keys()
    lines = [f"Before {before.revision}", f"After  {after.revision}"]
    if confirmation:
        old, new = confirmation.get("before_operation"), confirmation.get("after_operation")
        if (confirmation.get("before") == before.revision and confirmation.get("after") == after.revision and
                old in old_unmatched and new in new_unmatched and plausible(before, old, after, new)):
            matched[new] = old
            old_unmatched.remove(old)
            new_unmatched.remove(new)
            lines.extend((f"Confirmed {old} -> {new}", "  Before " + before.explain(old),
                          "  After  " + after.explain(new)))
        else:
            lines.append("Confirmation ignored. Supply both qualified operations for this exact pair of exports.")

    unresolved_before, unresolved_after = set(), set()
    for old in sorted(old_unmatched):
        candidates = sorted(new for new in new_unmatched if plausible(before, old, after, new))
        if not candidates:
            continue
        unresolved_before.add(old)
        unresolved_after.update(candidates)
        lines.append("Unresolved " + before.explain(old))
        lines.extend("  Candidate " + after.explain(new) for new in candidates)
        lines.extend("  Already matched " + after.explain(new) for new in sorted(matched)
                     if plausible(before, old, after, new))

    def relationships(snapshot, names, unresolved, phase):
        result = {}
        for name, uses in snapshot.uses.items():
            for use in uses:
                producer = snapshot.producer(use)
                if name in unresolved or producer in unresolved:
                    continue
                owner = snapshot.owners.get(use.resource.rpartition("/")[0])
                # Keep resource versions and their writers scoped to their own
                # snapshots. Compare authored endpoints independently of ordinals.
                key = (names.get(name, (phase, name)), owner, use.resource, use.version,
                       use.access, use.defined, names.get(producer, (phase, producer)) if producer else None)
                result.setdefault(key, []).append(use)
        return result

    old_names = {name: name for name in matched.values()}
    old_uses = relationships(before, old_names, unresolved_before, "before")
    new_uses = relationships(after, matched, unresolved_after, "after")
    changes = []
    for verb, snapshot, original, other in (("Removed", before, old_uses, new_uses),
                                             ("Added", after, new_uses, old_uses)):
        rows = (snapshot.describe(use) for key, uses in original.items()
                for use in uses[len(other.get(key, ())):])
        changes.extend(f"{verb} {row}" for row in sorted(rows))
    return "\n".join(lines + (changes or ["No added or removed resolved relationships."]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--confirmation", type=Path)
    args = parser.parse_args()
    try:
        confirmation = json.loads(args.confirmation.read_text()) if args.confirmation else None
        print(compare(json.loads(args.before.read_text()), json.loads(args.after.read_text()), confirmation))
    except (OSError, ValueError, TypeError, AttributeError, KeyError, IndexError) as error:
        parser.error(f"expected accepted CLI dumps with --resource-uses and an optional confirmation: {error}")


if __name__ == "__main__":
    main()
