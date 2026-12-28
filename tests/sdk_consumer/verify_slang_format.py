#!/usr/bin/env python3
"""Compare the installed Slang adapter with the source adapter on the shared formatting cases.

    python3 tests/sdk_consumer/verify_slang_format.py --prefix <sdk> --clang-format <clang-format-23>

The installed copy runs from the prefix with the prefix's own luslc, from a directory outside this
checkout. Failures raise explicitly, so `python -O` cannot disable them.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
CASES = ROOT / "tests/slang_format/cases.json"
SOURCE_ADAPTER = ROOT / "scripts/python/ludus_tools/slang_format.py"
INSTALLED_ADAPTER = Path("lib/cmake/Ludus/render_graph/ludus_tools/slang_format.py")


class VerificationError(RuntimeError):
    """The installed formatter is missing or disagrees with the source formatter."""


def text_of(lines) -> str:
    return "".join(line + "\n" for line in lines)


def run(adapter: Path, clang_format: str, project: Path, luslc: Path | None = None):
    environment = {name: value for name, value in os.environ.items() if name not in ("LUDUS_LUSLC", "PYTHONPATH")}
    command = [sys.executable, "-I", "-S", "-B", str(adapter), "--clang-format", clang_format, "--root", str(project)]
    if luslc is not None:
        command += ["--luslc", str(luslc)]
    result = subprocess.run([*command, "graphs/case.slang"], capture_output=True, text=True, encoding="utf-8",
                            cwd=project, env=environment, check=False)
    return result.returncode, result.stdout, result.stderr


def verify(prefix: Path, clang_format: str) -> int:
    """Check every case and return how many ran."""
    installed = prefix / INSTALLED_ADAPTER
    luslc = prefix / "bin" / ("luslc.exe" if os.name == "nt" else "luslc")
    for path in (installed, luslc):
        if not path.is_file():
            raise VerificationError(f"The SDK is missing {path}. Install it again from a complete build.")
    cases = json.loads(CASES.read_text(encoding="utf-8"))
    for case in cases:
        with tempfile.TemporaryDirectory() as directory:
            project = Path(directory)
            (project / "graphs").mkdir()
            for name, lines in case["files"].items():
                (project / name).write_text(text_of(lines), encoding="utf-8", newline="\n")
            (project / "graphs/case.slang").write_text(text_of(case["source"]), encoding="utf-8", newline="\n")
            # The installed adapter finds its own luslc; only the source adapter is told where one is.
            actual = run(installed, clang_format, project)
            expected = run(SOURCE_ADAPTER, clang_format, project, luslc)
        if actual != expected:
            raise VerificationError(f"{case['name']}: installed output differs\n{actual}\n{expected}")
        if "error" in case:
            if case["error"] not in actual[2] or actual[1] != "":
                raise VerificationError(f"{case['name']}: expected the diagnostic '{case['error']}'\n{actual}")
        elif actual[:2] != (0, text_of(case["expected"])) or case.get("warning", "") not in actual[2]:
            raise VerificationError(f"{case['name']}: output differs from the shared case\n{actual}")
    return len(cases)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--prefix", type=Path, required=True)
    parser.add_argument("--clang-format", required=True)
    options = parser.parse_args()
    count = verify(options.prefix.resolve(), options.clang_format)
    print(f"Installed Slang formatting matches the source tools in {count} cases.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
