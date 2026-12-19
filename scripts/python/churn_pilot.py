#!/usr/bin/env python3
"""Extract and rank Git history churn for the advisory churn-review pilot (issue #1470).

The pilot is documented in docs/development/churn-review-pilot.md. This script is
deliberately small and offline-reproducible: ``extract`` is the only step that reads
Git, writing per-commit path and hunk records; ``report`` and ``trace`` read only
those records.

Line tracking follows the idea of Diomidis Spinellis's git-hot
(https://github.com/dspinellis/git-hot/, "Tracking Code Churn With Git", IEEE
Software 43(5), pp. 17-21): replay zero-context hunks over in-memory line records
so that every line at the pinned revision carries the number of times it changed.
Departures: the replay follows the first-parent integration history (one diff per
integration commit against its first parent) instead of the longest DAG path, an
added line in a hunk that also removes lines inherits its positional partner's
record even when the hunk sizes differ, and each record keeps the commits that
changed it so that a ranked hotspot can be traced back. Hotspot regions follow the
line-level reading of Saleha Muzammil, Mughees Ur Rehman, Zoe Kotti and Diomidis
Spinellis, "Source Code Hotspots", MSR 2026, sections 3.2-3.5.
"""

import argparse
import json
import re
import subprocess
import sys
import time
from pathlib import Path

RECORDS_VERSION = 1
COMMITS_FILE = "commits.jsonl"
MANIFEST_FILE = "manifest.json"
CLASSIFICATIONS_FILE = "classifications.json"
FIELD_SEPARATOR = "\x1f"
RECORD_SEPARATOR = "\x1e"
HEADER_END = "\x1d"
HUNK_HEADER = re.compile(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@ ?(.*)$")
PULL_REQUEST = re.compile(r"(?:Merge pull request #(\d+)|\(#(\d+)\)\s*$)")
BOT_AUTHOR = re.compile(r"\[bot\]|github-actions|dependabot|renovate", re.IGNORECASE)
WHITESPACE = re.compile(r"\s+")

# Hotspot regions: a line is hot when at least HOT_COMMIT_COUNT distinct integration
# commits changed it; hot lines separated by at most MERGE_GAP_LINES cold lines join
# one region. Regions rank by the distinct commits that changed any of their lines.
HOT_COMMIT_COUNT = 3
MERGE_GAP_LINES = 3
DEFAULT_TOP = 5

# Change kinds the filtered analysis excludes: detected formatting-only, rename-only and
# content-free changes, automation accounts, and kinds a reviewer records in
# classifications.json for a whole commit and path. Every other kind stays counted.
EXCLUDED_KINDS = ("formatting", "rename-only", "no-content", "generated", "bot")


class PilotError(Exception):
    """A record set or Git invocation that cannot support the pilot's reports."""


def run_git(repository, arguments):
    command = ["git", "-C", str(repository), *arguments]
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8",
                            errors="surrogateescape")
    if result.returncode != 0:
        raise PilotError("git %s failed: %s" % (" ".join(arguments), result.stderr.strip()))
    return result.stdout


def split_lines(text):
    return text.splitlines()


def is_whitespace_only(removed, added):
    """True when a hunk changes only spacing or line breaks, as a formatter reflow does."""
    if len(removed) == 0 and len(added) == 0:
        return True
    return WHITESPACE.sub("", "".join(removed)) == WHITESPACE.sub("", "".join(added))


def parse_hunks(patch):
    """Return the hunks of a zero-context patch for one file pair."""
    hunks = []
    current = None
    for line in patch.split("\n"):
        match = HUNK_HEADER.match(line)
        if match is not None:
            current = {
                "old_start": int(match.group(1)),
                "old_count": 1 if match.group(2) is None else int(match.group(2)),
                "new_start": int(match.group(3)),
                "new_count": 1 if match.group(4) is None else int(match.group(4)),
                "context": match.group(5).strip(),
                "removed": [],
                "added": [],
            }
            hunks.append(current)
        elif current is not None and line.startswith("-"):
            current["removed"].append(line[1:])
        elif current is not None and line.startswith("+"):
            current["added"].append(line[1:])
    records = []
    for hunk in hunks:
        if len(hunk["removed"]) != hunk["old_count"] or len(hunk["added"]) != hunk["new_count"]:
            raise PilotError("hunk line counts disagree with its header: %r" % hunk["context"])
        records.append([hunk["old_start"], hunk["old_count"], hunk["new_start"], hunk["new_count"],
                        is_whitespace_only(hunk["removed"], hunk["added"]), hunk["context"]])
    return records


LOG_FORMAT = ("--format=" + RECORD_SEPARATOR + FIELD_SEPARATOR.join(("%H", "%P", "%cI", "%an", "%ae", "%s", "%b"))
              + HEADER_END)


def parse_header(line):
    fields = line.split(FIELD_SEPARATOR)
    parents = fields[1].split()
    pull_request = PULL_REQUEST.search(fields[5])
    number = None
    if pull_request is not None:
        number = int(pull_request.group(1) or pull_request.group(2))
    # A GitHub merge commit's subject names the branch and its body starts with the pull
    # request title; a squashed pull request's subject is already its title.
    title = fields[5]
    if fields[5].startswith("Merge pull request #") == True:
        for line in fields[6].split("\n"):
            if line.strip() != "":
                title = line.strip()
                break
    return {
        "commit": fields[0],
        "parent": parents[0] if len(parents) > 0 else None,
        "committed": fields[2],
        "author": fields[3],
        "is_bot": BOT_AUTHOR.search(fields[3] + " " + fields[4]) is not None,
        "subject": fields[5],
        "title": title,
        "pull_request": number,
    }


def strip_prefix(path, prefix):
    if path == "/dev/null":
        return None
    if path.startswith(prefix) == False:
        raise PilotError("unexpected patch path %r" % path)
    return path[len(prefix):]


def parse_file_patch(section):
    """Return (status, old path, new path, hunks) for one ``diff --git`` section."""
    lines = section.split("\n")
    old_path = None
    new_path = None
    status = "M"
    body = []
    for index, line in enumerate(lines):
        if line.startswith("@@"):
            body = lines[index:]
            break
        if line.startswith("rename from "):
            old_path = line[len("rename from "):]
            status = "R"
        elif line.startswith("rename to "):
            new_path = line[len("rename to "):]
        elif line.startswith("new file mode"):
            status = "A"
        elif line.startswith("deleted file mode"):
            status = "D"
        elif line.startswith("--- "):
            old_path = strip_prefix(line[4:], "a/")
        elif line.startswith("+++ "):
            new_path = strip_prefix(line[4:], "b/")
    if old_path is None and new_path is None:
        header = lines[0].split(" b/")
        old_path = strip_prefix(header[0], "a/")
        new_path = header[-1]
    return status, old_path, new_path, parse_hunks("\n".join(body))


def read_patch_log(repository, revision, since, until, names):
    """First-parent commits in the window that touch any of names, newest first.

    Each integration commit is diffed against its first parent with zero context,
    so a merged pull request counts once with its net change.
    """
    output = run_git(repository, [
        "-c", "core.quotePath=false", "-c", "diff.renameLimit=30000",
        "log", "--first-parent", "--diff-merges=first-parent", "-M", "-p", "-U0", "--no-color",
        "--no-ext-diff", "--since=" + since, "--until=" + until, LOG_FORMAT, revision, "--", *names,
    ])
    commits = []
    for block in output.split(RECORD_SEPARATOR)[1:]:
        header, _, patch = block.partition(HEADER_END)
        commit = parse_header(header)
        commit["files"] = [parse_file_patch("diff --git " + section)
                           for section in ("\n" + patch).split("\ndiff --git ")[1:]]
        commits.append(commit)
    return commits


def find_rename_sources(repository, commits, names):
    """Rename sources of added tracked paths, which a pathspec-limited log reports as added."""
    sources = []
    for commit in commits:
        for status, _, new_path, _ in commit["files"]:
            if status != "A" or new_path not in names or commit["parent"] is None:
                continue
            for line in run_git(repository, ["diff", "-M", "--name-status", commit["parent"],
                                             commit["commit"]]).split("\n"):
                parts = line.split("\t")
                if len(parts) == 3 and parts[0].startswith("R") and parts[2] == new_path:
                    if parts[1] not in names and parts[1] not in sources:
                        sources.append(parts[1])
    return sources


def extract(repository, revision, since, until, paths, output):
    """Write manifest.json and commits.jsonl for the tracked paths."""
    started = time.monotonic()
    full_revision = run_git(repository, ["rev-parse", revision + "^{commit}"]).strip()
    window = run_git(repository, [
        "rev-list", "--first-parent", "--since=" + since, "--until=" + until, full_revision,
    ]).split()
    if len(window) == 0:
        raise PilotError("no first-parent commits in the window")
    base = run_git(repository, ["rev-parse", window[-1] + "^1"]).strip()
    # A rename source joins the pathspec and the log is read again until no new name
    # appears, so the replay sees the rename as R with both names.
    names = list(paths)
    while True:
        commits = read_patch_log(repository, full_revision, since, until, names)
        sources = find_rename_sources(repository, commits, names)
        if len(sources) == 0:
            break
        names.extend(sources)
    # Walk newest to oldest so that each tracked path's name is known at every commit.
    current_names = {path: path for path in paths}
    records = []
    for commit in commits:
        changes = []
        for tracked, name in list(current_names.items()):
            if name is None:
                continue
            for status, old_path, new_path, hunks in commit["files"]:
                if new_path != name:
                    continue
                changes.append({
                    "path": tracked,
                    "old_path": old_path,
                    "new_path": new_path,
                    "status": status,
                    "added": sum(hunk[3] for hunk in hunks),
                    "deleted": sum(hunk[1] for hunk in hunks),
                    "hunks": hunks,
                })
                current_names[tracked] = None if status == "A" else old_path
        if len(changes) > 0:
            record = {key: commit[key] for key in
                      ("commit", "parent", "committed", "author", "is_bot", "subject", "title", "pull_request")}
            record["changes"] = changes
            records.append(record)
    records.reverse()
    base_lines = {}
    final_lines = {}
    for tracked in paths:
        base_name = current_names[tracked]
        base_lines[tracked] = {"name": base_name, "lines": 0 if base_name is None else len(
            split_lines(run_git(repository, ["show", base + ":" + base_name])))}
        final_lines[tracked] = len(split_lines(run_git(repository, ["show", full_revision + ":" + tracked])))
    output.mkdir(parents=True, exist_ok=True)
    manifest = {
        "version": RECORDS_VERSION,
        "revision": full_revision,
        "since": since,
        "until": until,
        "base": base,
        "paths": list(paths),
        "first_parent_commits": len(window),
        "base_lines": base_lines,
        "final_lines": final_lines,
        "git": run_git(repository, ["--version"]).strip(),
        "extract_seconds": round(time.monotonic() - started, 1),
    }
    (output / MANIFEST_FILE).write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    with (output / COMMITS_FILE).open("w", encoding="utf-8") as stream:
        for record in records:
            stream.write(json.dumps(record, separators=(",", ":")) + "\n")
    return manifest


def load_records(directory):
    manifest = json.loads((directory / MANIFEST_FILE).read_text(encoding="utf-8"))
    if manifest.get("version") != RECORDS_VERSION:
        raise PilotError("unsupported record version %r" % manifest.get("version"))
    commits = [json.loads(line) for line in
               (directory / COMMITS_FILE).read_text(encoding="utf-8").splitlines() if line.strip() != ""]
    classifications = {}
    classification_path = directory / CLASSIFICATIONS_FILE
    if classification_path.exists():
        for entry in json.loads(classification_path.read_text(encoding="utf-8"))["changes"]:
            classifications[(entry["commit"], entry["path"])] = entry
    return manifest, commits, classifications


def change_kind(commit, change, classifications):
    """The recorded kind of one commit's change to one path; detected kinds first."""
    entry = classifications.get((commit["commit"], change["path"]))
    if entry is not None:
        return entry["kind"]
    if commit["is_bot"] == True:
        return "bot"
    if len(change["hunks"]) > 0 and all(hunk[4] == True for hunk in change["hunks"]):
        return "formatting"
    if len(change["hunks"]) == 0:
        return "rename-only" if change["status"] == "R" else "no-content"
    return "unclassified"


def replay(manifest, commits, classifications, path, filtered):
    """Replay a path's hunks and return its final per-line records.

    Each record is [change count, list of commit indices]. With ``filtered`` set,
    excluded kinds and whitespace-only hunks keep their lines aligned but do not
    count as changes.
    """
    lines = [[0, []] for _ in range(manifest["base_lines"][path]["lines"])]
    for index, commit in enumerate(commits):
        for change in commit["changes"]:
            if change["path"] != path:
                continue
            is_excluded = filtered == True and change_kind(commit, change, classifications) in EXCLUDED_KINDS
            result = []
            position = 0
            for old_start, old_count, new_start, new_count, is_formatting, _ in change["hunks"]:
                begin = old_start if old_count == 0 else old_start - 1
                if begin < position or begin + old_count > len(lines):
                    raise PilotError("hunk outside the replayed %s at %s" % (path, commit["commit"]))
                result.extend(lines[position:begin])
                removed = lines[begin:begin + old_count]
                counts = is_excluded == False and (filtered == False or is_formatting == False)
                for offset in range(new_count):
                    if len(removed) > 0:
                        partner = removed[min(offset, len(removed) - 1)]
                        record = [partner[0], list(partner[1])]
                    else:
                        record = [0, []]
                    if counts == True:
                        record[0] += 1
                        record[1].append(index)
                    result.append(record)
                position = begin + old_count
                if len(result) != new_start - 1 + new_count and new_count > 0:
                    raise PilotError("replayed %s disagrees with hunk at %s" % (path, commit["commit"]))
            result.extend(lines[position:])
            lines = result
    if len(lines) != manifest["final_lines"][path]:
        raise PilotError("replayed %s has %d lines, pinned revision has %d"
                         % (path, len(lines), manifest["final_lines"][path]))
    return lines


def find_regions(lines):
    regions = []
    for number, record in enumerate(lines, start=1):
        if len(set(record[1])) < HOT_COMMIT_COUNT:
            continue
        if len(regions) > 0 and number - regions[-1]["last"] <= MERGE_GAP_LINES + 1:
            regions[-1]["last"] = number
        else:
            regions.append({"first": number, "last": number})
    for region in regions:
        commits = set()
        maximum = 0
        for record in lines[region["first"] - 1:region["last"]]:
            commits.update(record[1])
            maximum = max(maximum, record[0])
        region["commits"] = sorted(commits)
        region["max_changes"] = maximum
    return regions


def file_touches(manifest, commits, classifications, filtered):
    rows = []
    for path in manifest["paths"]:
        touches = 0
        added = 0
        deleted = 0
        for commit in commits:
            for change in commit["changes"]:
                if change["path"] != path:
                    continue
                if filtered == True and change_kind(commit, change, classifications) in EXCLUDED_KINDS:
                    continue
                touches += 1
                added += change["added"]
                deleted += change["deleted"]
        rows.append({"path": path, "touches": touches, "added": added, "deleted": deleted})
    return rows


def ranked_regions(manifest, commits, classifications, filtered):
    regions = []
    for path in manifest["paths"]:
        for region in find_regions(replay(manifest, commits, classifications, path, filtered)):
            region["path"] = path
            regions.append(region)
    regions.sort(key=lambda region: (-len(region["commits"]), -region["max_changes"], region["path"],
                                     region["first"]))
    return regions


def describe_commit(commit):
    number = "" if commit["pull_request"] is None else " #%d" % commit["pull_request"]
    return "%s%s %s" % (commit["commit"][:9], number, commit["title"])


def report(directory, top, stream):
    started = time.monotonic()
    manifest, commits, classifications = load_records(directory)
    stream.write("Revision %s, window %s .. %s, %d first-parent commits, %d touching tracked paths\n"
                 % (manifest["revision"], manifest["since"], manifest["until"],
                    manifest["first_parent_commits"], len(commits)))
    kinds = {}
    for commit in commits:
        for change in commit["changes"]:
            kind = change_kind(commit, change, classifications)
            if kind != "unclassified":
                kinds.setdefault(kind, []).append("%s %s" % (commit["commit"][:9], change["path"]))
    stream.write("\nIdentified kinds (excluded from filtered: %s)\n" % ", ".join(EXCLUDED_KINDS))
    if len(kinds) == 0:
        stream.write("  none\n")
    for kind in sorted(kinds):
        stream.write("  %s: %d\n" % (kind, len(kinds[kind])))
        for item in kinds[kind]:
            stream.write("    %s\n" % item)
    for label, filtered in (("Baseline", False), ("Filtered", True)):
        stream.write("\n%s file touches\n" % label)
        for row in file_touches(manifest, commits, classifications, filtered):
            stream.write("  %4d touches  +%-6d -%-6d %s\n"
                         % (row["touches"], row["added"], row["deleted"], row["path"]))
        regions = ranked_regions(manifest, commits, classifications, filtered)
        stream.write("%s line-level hotspots (%d regions; top %d)\n" % (label, len(regions), top))
        for rank, region in enumerate(regions[:top], start=1):
            stream.write("  %d. %s:%d-%d  %d commits, max %d changes per line\n"
                         % (rank, region["path"], region["first"], region["last"], len(region["commits"]),
                            region["max_changes"]))
    stream.write("\nreport seconds: %.2f\n" % (time.monotonic() - started))


def trace(directory, path, line, filtered, stream):
    manifest, commits, classifications = load_records(directory)
    if path not in manifest["paths"]:
        raise PilotError("%s is not a tracked path" % path)
    lines = replay(manifest, commits, classifications, path, filtered)
    if line < 1 or line > len(lines):
        raise PilotError("line %d is outside %s (1..%d)" % (line, path, len(lines)))
    for region in find_regions(lines):
        if region["first"] <= line <= region["last"]:
            stream.write("%s:%d-%d (%d commits)\n" % (path, region["first"], region["last"],
                                                      len(region["commits"])))
            for index in region["commits"]:
                stream.write("  %s %s\n" % (commits[index]["committed"][:10], describe_commit(commits[index])))
            return
    record = lines[line - 1]
    stream.write("%s:%d is not in a hotspot region (%d changes)\n" % (path, line, record[0]))
    for index in sorted(set(record[1])):
        stream.write("  %s %s\n" % (commits[index]["committed"][:10], describe_commit(commits[index])))


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    extract_parser = commands.add_parser("extract", help="read Git and write the history records")
    extract_parser.add_argument("--repository", type=Path, default=Path("."))
    extract_parser.add_argument("--revision", required=True)
    extract_parser.add_argument("--since", required=True, help="window start (git log --since), ISO 8601")
    extract_parser.add_argument("--until", required=True, help="window end (git log --until), ISO 8601")
    extract_parser.add_argument("--path", action="append", required=True, dest="paths")
    extract_parser.add_argument("--output", type=Path, required=True)
    report_parser = commands.add_parser("report", help="rank file touches and line hotspots offline")
    report_parser.add_argument("--records", type=Path, required=True)
    report_parser.add_argument("--top", type=int, default=DEFAULT_TOP)
    trace_parser = commands.add_parser("trace", help="list the commits behind one line's hotspot")
    trace_parser.add_argument("--records", type=Path, required=True)
    trace_parser.add_argument("--path", required=True)
    trace_parser.add_argument("--line", type=int, required=True)
    trace_parser.add_argument("--filtered", action="store_true")
    options = parser.parse_args(arguments)
    try:
        if options.command == "extract":
            manifest = extract(options.repository, options.revision, options.since, options.until,
                               options.paths, options.output)
            print("extracted %d first-parent commits in %.1f s"
                  % (manifest["first_parent_commits"], manifest["extract_seconds"]))
        elif options.command == "report":
            report(options.records, options.top, sys.stdout)
        else:
            trace(options.records, options.path, options.line, options.filtered, sys.stdout)
    except PilotError as error:
        print("churn_pilot: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
