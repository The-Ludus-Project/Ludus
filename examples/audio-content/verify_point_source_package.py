#!/usr/bin/env python3
"""Run the offline point-source schedule from an isolated audio-only package."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from generate_fixtures import generate


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sample", type=Path)
    parser.add_argument("validator", type=Path)
    args = parser.parse_args()
    sample = args.sample.resolve(strict=True)
    validator = args.validator.resolve(strict=True)
    packager = Path(__file__).resolve().parents[2] / "scripts/package-audio-content"
    with tempfile.TemporaryDirectory(prefix="ludus-point-source-") as temporary:
        workspace = Path(temporary)
        source = workspace / "source"
        release = workspace / "release"
        generate(source)
        subprocess.run([sys.executable, packager, "--validator", validator, "--content", source,
                        "--output", release, "sound/point-tone"], check=True)
        revision = json.loads((release / "current.json").read_text())["path"]
        package = release / revision
        shutil.rmtree(source)
        catalog = json.loads((package / "catalog.json").read_text())
        if {item["id"] for item in catalog["resources"]} != {"sound/point-tone", "source/point-tone"}:
            raise ValueError("expected only the point sound and its mono source in the package")
        subprocess.run([sample, "--offline", package, "--point-source"], cwd=workspace, check=True)


if __name__ == "__main__":
    main()
