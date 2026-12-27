#!/usr/bin/env python3
"""Measure what an explicit Slang format costs and whether a persistent formatter would be worth packaging.

    python3 scripts/python/measure_slang_format.py --clang-format clang-format-23 --luslc <luslc> \\
        --llvm-prefix /usr/lib/llvm-23 --json out/slang-format-measurements.json

Each case runs the same documents. "process" cases start a program for every request, as the editor
does. "warm" cases reuse one process. The library worker links clang-format's own library and exists
only for this comparison; nothing ships it. Without --llvm-prefix its cases are left out.
Run it on an otherwise idle machine.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import struct
import subprocess
import sys
import tempfile
import time

from ludus_tools import slang_format

ROOT = Path(__file__).resolve().parents[2]
ADAPTER = ROOT / "scripts/python/ludus_tools/slang_format.py"
WARMUP_REQUESTS = 5
MAX_CANCELLATIONS = 20
# Small, typical and among the largest authored Slang in the repository.
DOCUMENTS = ("modules/graphics/renderer/shaders/probe_ray_query.slang",
             "modules/graphics/renderer/shaders/renderer_atmosphere.slang",
             "modules/graphics/renderer/shaders/renderer_lit.slang")

# clang-format's documented library entry points: clang::format::getStyle and reformat.
# https://clang.llvm.org/docs/LibFormat.html
WORKER_SOURCE = r"""
#include <clang/Format/Format.h>
#include <clang/Tooling/Core/Replacement.h>
#include <cstdint>
#include <cstdio>
#include <string>
static bool ReadText(std::string& outText)
{
    std::uint32_t size = 0;
    if (std::fread(&size, sizeof(size), 1, stdin) != 1) { return false; }
    outText.resize(size);
    return std::fread(outText.data(), 1, size, stdin) == size;
}
static void WriteText(const std::string& text)
{
    const std::uint32_t size = static_cast<std::uint32_t>(text.size());
    std::fwrite(&size, sizeof(size), 1, stdout);
    std::fwrite(text.data(), 1, size, stdout);
    std::fflush(stdout);
}
int main()
{
    std::string styleText;
    std::string source;
    while (ReadText(styleText) && ReadText(source))
    {
        llvm::Expected<clang::format::FormatStyle> style = clang::format::getStyle(styleText, "a.cpp", "LLVM", source);
        if (!style) { return 1; }
        const clang::tooling::Range whole(0, static_cast<unsigned>(source.size()));
        const clang::tooling::Replacements edits = clang::format::reformat(*style, source, {whole}, "a.cpp");
        llvm::Expected<std::string> result = clang::tooling::applyAllReplacements(source, edits);
        if (!result) { return 1; }
        WriteText(*result);
    }
    return 0;
}
"""


class MeasurementError(RuntimeError):
    """A case failed or two routes disagreed, so its times mean nothing."""


class LibraryWorker:
    """One process that formats many requests with the clang-format library."""

    def __init__(self, program: Path):
        self.process = subprocess.Popen([str(program)], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def format(self, style: str, data: bytes) -> bytes:
        encoded = style.encode("utf-8")
        for text in (encoded, data):
            self.process.stdin.write(struct.pack("=I", len(text)) + text)
        self.process.stdin.flush()
        header = self.process.stdout.read(4)
        if len(header) != 4:
            raise MeasurementError("The library worker stopped.")
        return self.process.stdout.read(struct.unpack("=I", header)[0])

    def peak_memory_kib(self) -> int | None:
        status = Path(f"/proc/{self.process.pid}/status")
        if not status.is_file():
            return None
        return next(int(line.split()[1]) for line in status.read_text().splitlines() if line.startswith("VmHWM"))

    def close(self) -> None:
        self.process.stdin.close()
        self.process.wait(timeout=10)


def build_worker(prefix: Path, directory: Path) -> Path:
    source = directory / "worker.cpp"
    source.write_text(WORKER_SOURCE, encoding="utf-8")
    program = directory / "worker"
    # Static libraries, as a packaged worker would link them, so its size is comparable too.
    llvm = run_program([str(prefix / "bin/llvm-config"), "--link-static", "--libs", "--system-libs", "support", "targetparser",
                        "frontendopenmp"]).decode("utf-8").split()
    libraries = ("clangFormat", "clangToolingInclusions", "clangToolingCore", "clangRewrite", "clangLex", "clangBasic")
    subprocess.run([str(prefix / "bin/clang++"), "-std=c++17", "-O2", "-fno-rtti", f"-I{prefix}/include", str(source),
                    "-o", str(program), f"-L{prefix}/lib", "-Wl,--gc-sections", "-s",
                    *(f"-l{library}" for library in libraries), *llvm], check=True)
    return program


def summarize(samples: list[float]) -> dict:
    ordered = sorted(samples)
    pick = lambda share: round(ordered[min(len(ordered) - 1, int(share * len(ordered)))] * 1000, 2)
    return {"samples": len(ordered), "p50_ms": pick(0.50), "p95_ms": pick(0.95), "p99_ms": pick(0.99),
            "max_ms": round(ordered[-1] * 1000, 2)}


def sample(action, count: int, expected=None) -> dict:
    """Time an action after a warm-up. Every request must return the expected result."""
    times = []
    for index in range(count + WARMUP_REQUESTS):
        started = time.perf_counter()
        result = action()
        elapsed = time.perf_counter() - started
        if expected is not None and result != expected:
            raise MeasurementError("A request returned a different result.")
        if index >= WARMUP_REQUESTS:
            times.append(elapsed)
    return summarize(times)


def run_program(command: list[str], data: bytes = b"") -> bytes:
    completed = subprocess.run(command, input=data, capture_output=True, check=False)
    if completed.returncode != 0:
        raise MeasurementError(completed.stderr.decode("utf-8", errors="replace"))
    return completed.stdout


def child_peak_memory_kib(command: list[str], data: bytes) -> int:
    """The largest process of one request, measured in a fresh parent so earlier cases do not count."""
    program = ("import resource,subprocess,sys;"
               "subprocess.run(sys.argv[1:],stdin=sys.stdin.buffer,stdout=subprocess.DEVNULL,check=True);"
               "print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)")
    return int(run_program([sys.executable, "-c", program, *command], data))


def style_text(options) -> str:
    """The resolved rows of a project without a configuration: the Ludus preset."""
    return run_program([options.luslc, "format", "--root", str(options.project), "--show-style", "a.slang"]).decode("utf-8")


def editor_command(clang_format, path: Path, style_bytes: int) -> list[str]:
    """The command that apps/editor/src/slang_formatting.cpp starts. Its input is the style rows and the draft."""
    return [sys.executable, "-I", "-S", "-B", str(ADAPTER), "--clang-format", str(clang_format),
            "--root", str(ROOT), "--assume-filename", str(path), "--style-bytes", str(style_bytes)]


def measure_document(options, name: str, worker: LibraryWorker | None) -> dict:
    path = ROOT / name
    source = path.read_text(encoding="utf-8")
    captured = []
    run_tool = slang_format._run

    def capture(clang_format, arguments, data, timeout):
        captured.append((arguments, data))
        return run_tool(clang_format, arguments, data, timeout)

    # The text and options that the adapter really sends, so every case formats the same input.
    # An explicit preset keeps the library case independent of configuration discovery.
    rows = style_text(options)
    style = slang_format.translate_style(slang_format.parse_style_rows(rows))
    slang_format._run = capture
    formatted = slang_format.format_text(source, path, options.clang_format, style)
    slang_format._run = run_tool
    (arguments, data), = captured
    expected = run_tool(options.clang_format, arguments, data, 30)

    cases = {}
    command = [options.clang_format, *arguments]
    cases["clang-format process"] = sample(lambda: run_program(command, data), options.requests, expected)
    cases["clang-format process"]["peak_kib"] = child_peak_memory_kib(command, data)
    document = source.encode("utf-8")
    adapter = editor_command(options.clang_format, path, len(rows.encode("utf-8")))
    request = rows.encode("utf-8") + document
    cases["editor request (adapter process)"] = sample(lambda: run_program(adapter, request), options.requests)
    cases["editor request (adapter process)"]["peak_kib"] = child_peak_memory_kib(adapter, request)
    cases["warm adapter, clang-format process"] = sample(
        lambda: slang_format.format_text(source, path, options.clang_format, style), options.requests, formatted)
    if worker is not None:
        cases["warm library worker"] = sample(lambda: worker.format(style.text, data), options.requests, expected)
        slang_format._run = lambda clang_format, arguments, data, timeout: worker.format(style.text, data)
        cases["warm adapter, warm library worker"] = sample(
            lambda: slang_format.format_text(source, path, options.clang_format, style), options.requests, formatted)
        slang_format._run = run_tool
    return {"document": name, "lines": source.count("\n"), "bytes": len(document),
            "sha256": hashlib.sha256(document).hexdigest(), "cases": cases}


def is_running(status: Path) -> bool:
    try:
        return ") Z " not in status.read_text()
    except (FileNotFoundError, ProcessLookupError):
        return False


def measure_recovery(options, directory: Path) -> dict:
    """How long a stuck formatter takes to stop, by cancellation and by the adapter's own deadline."""
    marker = directory / "started"
    stuck = directory / "clang-format"
    stuck.write_text(f"#!/bin/sh\necho $$ > '{marker}.new' && mv '{marker}.new' '{marker}'\nexec sleep 30\n", encoding="utf-8")
    stuck.chmod(0o755)
    path = ROOT / DOCUMENTS[0]
    rows = style_text(options).encode("utf-8")
    command = editor_command(stuck, path, len(rows))
    request = rows + path.read_bytes()
    cancelled = []
    for _ in range(MAX_CANCELLATIONS):
        marker.unlink(missing_ok=True)
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        process.stdin.write(request)
        process.stdin.close()
        while not marker.is_file():
            if process.poll() is not None:
                raise MeasurementError("The adapter stopped before its formatter started.")
            time.sleep(0.001)
        started = time.perf_counter()
        # The adapter leads its own group. A zombie has stopped; it only waits for the system to collect it.
        formatter = Path(f"/proc/{marker.read_text().strip()}/stat")
        os.killpg(process.pid, 9)
        process.wait(timeout=10)
        while is_running(formatter):
            time.sleep(0.0001)
        cancelled.append(time.perf_counter() - started)
    started = time.perf_counter()
    result = subprocess.run([*command, "--timeout", "0.25"], input=request, capture_output=True, check=False)
    if result.returncode != 1 or b"did not finish" not in result.stderr:
        raise MeasurementError("The deadline did not stop the formatter.")
    return {"cancellation": summarize(cancelled), "deadline_ms": 250,
            "deadline_total_ms": round((time.perf_counter() - started) * 1000, 2)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--clang-format", required=True)
    parser.add_argument("--luslc", required=True)
    parser.add_argument("--llvm-prefix", type=Path, help="LLVM with libclang-cpp and its headers, for the library worker")
    parser.add_argument("--requests", type=int, default=100)
    parser.add_argument("--json", type=Path)
    options = parser.parse_args()
    version = slang_format.read_version(options.clang_format)
    report = {
        "revision": run_program(["git", "-C", str(ROOT), "rev-parse", "HEAD"]).decode().strip(),
        "adapter_sha256": hashlib.sha256(ADAPTER.read_bytes()).hexdigest(),
        "clang_format": version, "python": platform.python_version(), "platform": platform.platform(),
        "processors": os.cpu_count(), "load_average": round(os.getloadavg()[0], 2),
    }
    with tempfile.TemporaryDirectory() as name:
        directory = Path(name)
        options.project = directory / "project"
        options.project.mkdir()
        (options.project / "a.slang").write_text("int x;\n", encoding="utf-8")
        worker = LibraryWorker(build_worker(options.llvm_prefix, directory)) if options.llvm_prefix else None
        report["process startup"] = {
            "clang-format --version": sample(lambda: run_program([options.clang_format, "--version"]), options.requests),
            "adapter --version": sample(lambda: run_program([sys.executable, "-I", "-S", "-B", str(ADAPTER), "--version",
                                                             "--clang-format", options.clang_format]), options.requests),
            "luslc --show-style": sample(lambda: style_text(options), options.requests),
        }
        report["documents"] = [measure_document(options, document, worker) for document in DOCUMENTS]
        if worker is not None:
            report["library_worker"] = {"peak_kib": worker.peak_memory_kib(), "bytes": (directory / "worker").stat().st_size}
            worker.close()
        report["recovery"] = measure_recovery(options, directory)
    text = json.dumps(report, indent=2) + "\n"
    if options.json:
        options.json.write_text(text, encoding="utf-8")
    print(text, end="")
    return 0


if __name__ == "__main__":
    sys.exit(main())
