"""Update the World features table in the render-graph authoring guide."""

import argparse
from pathlib import Path
import subprocess


BEGIN = "<!-- BEGIN GENERATED WORLD FEATURES -->"
END = "<!-- END GENERATED WORLD FEATURES -->"
REGENERATE = "cmake --build <build> --target ludus_generate_world_feature_docs"
FIELD_COUNT = 5


def render_table(description_lines):
    if not description_lines or len(description_lines) % FIELD_COUNT:
        raise ValueError("expected five text fields for each World feature")
    rows = [
        "| Feature | Scene function | Where to call it | Without it | Ray approximation |",
        "| --- | --- | --- | --- | --- |",
    ]
    for offset in range(0, len(description_lines), FIELD_COUNT):
        name, function, callback, omission, approximation = description_lines[offset:offset + FIELD_COUNT]
        if not (name and callback and omission):
            raise ValueError(f"incomplete World feature description at row {offset // FIELD_COUNT + 1}")
        cells = (name, f"`{function}`" if function else "—", callback, omission, approximation or "—")
        rows.append("| " + " | ".join(cell.replace("|", r"\|") for cell in cells) + " |")
    return "\n".join(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tool", type=Path, required=True, help="built renderer description reader")
    parser.add_argument("--guide", type=Path, required=True)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()

    try:
        with args.guide.open(encoding="utf-8", newline="") as source:
            lines = source.readlines()
        starts = [index for index, line in enumerate(lines) if line.rstrip("\r\n") == BEGIN]
        ends = [index for index, line in enumerate(lines) if line.rstrip("\r\n") == END]
        if len(starts) != 1 or len(ends) != 1 or starts[0] >= ends[0]:
            raise ValueError("expected one ordered pair of World features table markers")
        start, end = starts[0] + 1, ends[0]
        newline = "\r\n" if lines[start - 1].endswith("\r\n") else "\n"
        descriptions = subprocess.check_output([str(args.tool.resolve())], encoding="utf-8").splitlines()
        table = ["", *render_table(descriptions).splitlines(), ""]
        rendered = [line + newline for line in table]
        if lines[start:end] == rendered:
            return 0
        if args.check:
            parser.exit(1, f"Stale World features table in {args.guide}.\nRun {REGENERATE} to regenerate it.\n")
        lines[start:end] = rendered
        with args.guide.open("w", encoding="utf-8", newline="") as destination:
            destination.writelines(lines)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"World features table in {args.guide}: {error}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
