#!/usr/bin/env python3
"""Apply the LUSL0561 surface visibility receiver quick fix through the real luslc language server.

Stages the input source beside the SDK scene/math headers (and any extra include files or a
generated graph_resources.luslh stub), opens it in `luslc lsp`, requires exactly one LUSL0561
diagnostic, requests the `quickfix` code action with change-annotation confirmation support,
applies the returned LSP edits (UTF-16 offsets), confirms that re-checking produces zero
diagnostics and zero quick fixes, and writes the repaired source to `--output`.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

EXPECTED_DIAGNOSTIC_CODE = "LUSL0561"
EXPECTED_ACTION_TITLE = "Use surface hit as visibility receiver"
SDK_HEADERS = ("scene_shader.luslh", "foundation_math.luslh", "math.slang", "complex.slang", "double_float.slang")


def utf16_offset_to_index(line_text: str, character: int) -> int:
    """Convert an LSP UTF-16 character offset inside one line to a Python string index."""
    units = 0
    for index, symbol in enumerate(line_text):
        if units == character:
            return index
        units += 2 if ord(symbol) > 0xFFFF else 1
        if units > character:
            raise ValueError(f"UTF-16 offset {character} splits a surrogate pair in {line_text!r}")
    if units == character:
        return len(line_text)
    raise ValueError(f"UTF-16 offset {character} exceeds line width {units}")


def position_to_offset(text: str, position: dict[str, int]) -> int:
    lines = text.splitlines(keepends=True)
    line_index = position["line"]
    if line_index == len(lines):
        if position["character"] != 0:
            raise ValueError(f"Position past end of document: {position}")
        return len(text)
    if line_index < 0 or line_index > len(lines):
        raise ValueError(f"Line index out of range: {position}")
    line_start = sum(len(part) for part in lines[:line_index])
    line_body = lines[line_index].rstrip("\r\n")
    return line_start + utf16_offset_to_index(line_body, position["character"])


def apply_text_edits(text: str, edits: list[dict[str, object]]) -> str:
    """Apply non-overlapping LSP TextEdits to `text`."""
    spans = []
    for edit in edits:
        edit_range = edit["range"]
        start = position_to_offset(text, edit_range["start"])
        end = position_to_offset(text, edit_range["end"])
        spans.append((start, end, str(edit["newText"])))
    spans.sort(key=lambda item: (item[0], item[1]), reverse=True)
    previous_start = len(text) + 1
    result = text
    for start, end, replacement in spans:
        if end > previous_start:
            raise ValueError(f"Overlapping LSP edits: ({start}, {end}) vs previous start {previous_start}")
        result = result[:start] + replacement + result[end:]
        previous_start = start
    return result


class LanguageServerClient:
    """Minimal JSON-RPC framing client for `luslc lsp`."""

    def __init__(self, luslc: pathlib.Path, root: pathlib.Path) -> None:
        self._process = subprocess.Popen(
            [str(luslc), "lsp", "--root", str(root)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self._next_identifier = 1

    def _send(self, message: dict[str, object]) -> None:
        payload = json.dumps(message).encode("utf-8")
        assert self._process.stdin is not None
        self._process.stdin.write(f"Content-Length: {len(payload)}\r\n\r\n".encode("ascii") + payload)
        self._process.stdin.flush()

    def _receive(self) -> dict[str, object]:
        assert self._process.stdout is not None
        headers: dict[str, str] = {}
        while True:
            line = self._process.stdout.readline()
            if not line:
                stderr = self._process.stderr.read().decode("utf-8", "replace") if self._process.stderr else ""
                raise RuntimeError(f"luslc lsp closed unexpectedly: {stderr}")
            if line in (b"\r\n", b"\n"):
                break
            key, _, value = line.decode("ascii").partition(":")
            headers[key.strip().lower()] = value.strip()
        length = int(headers["content-length"])
        body = self._process.stdout.read(length)
        if len(body) != length:
            raise RuntimeError("Truncated message from luslc lsp")
        return json.loads(body.decode("utf-8"))

    def notify(self, method: str, params: dict[str, object] | None) -> None:
        message: dict[str, object] = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            message["params"] = params
        self._send(message)

    def request(self, method: str, params: dict[str, object] | None) -> dict[str, object]:
        identifier = self._next_identifier
        self._next_identifier += 1
        message: dict[str, object] = {"jsonrpc": "2.0", "id": identifier, "method": method}
        if params is not None:
            message["params"] = params
        self._send(message)
        while True:
            response = self._receive()
            if response.get("id") == identifier:
                if "error" in response:
                    raise RuntimeError(f"LSP error for {method}: {response['error']}")
                return response

    def wait_for_diagnostics(self, uri: str) -> dict[str, object]:
        while True:
            message = self._receive()
            if message.get("method") == "textDocument/publishDiagnostics":
                params = message["params"]
                if params.get("uri") == uri:
                    return params

    def close(self) -> int:
        try:
            self.request("shutdown", None)
            self.notify("exit", None)
            return self._process.wait(timeout=15)
        finally:
            if self._process.poll() is None:
                self._process.kill()
                self._process.wait(timeout=5)


def stage_headers(
    root: pathlib.Path,
    sdk_shaders: pathlib.Path,
    math_shaders: pathlib.Path | None,
    includes: list[pathlib.Path],
    resources_header: pathlib.Path | None,
) -> None:
    for header in SDK_HEADERS:
        candidates = [sdk_shaders / header]
        if math_shaders is not None:
            candidates.append(math_shaders / header)
        found = next((candidate for candidate in candidates if candidate.is_file()), None)
        if found is None:
            raise FileNotFoundError(f"Could not find required SDK header '{header}' under {sdk_shaders}")
        shutil.copyfile(found, root / header)
    for include_path in includes:
        if include_path.is_dir():
            for child in include_path.iterdir():
                if child.is_file():
                    shutil.copyfile(child, root / child.name)
        elif include_path.is_file():
            shutil.copyfile(include_path, root / include_path.name)
        else:
            raise FileNotFoundError(f"Include path does not exist: {include_path}")
    if resources_header is not None:
        shutil.copyfile(resources_header, root / "graph_resources.luslh")


def run_fix(arguments: argparse.Namespace) -> dict[str, object]:
    input_path = pathlib.Path(arguments.input).resolve()
    output_path = pathlib.Path(arguments.output).resolve()
    luslc_path = pathlib.Path(arguments.luslc).resolve()
    sdk_shaders = pathlib.Path(arguments.sdk_shaders).resolve()
    math_shaders = pathlib.Path(arguments.math_shaders).resolve() if arguments.math_shaders else None
    resources_header = pathlib.Path(arguments.resources_header).resolve() if arguments.resources_header else None
    includes = [pathlib.Path(item).resolve() for item in (arguments.include or [])]

    source_bytes = input_path.read_bytes()
    source_text = source_bytes.decode("utf-8")

    with tempfile.TemporaryDirectory(prefix="ludus-visibility-fix-") as temporary:
        root = pathlib.Path(temporary)
        stage_headers(root, sdk_shaders, math_shaders, includes, resources_header)
        staged_source = root / input_path.name
        staged_source.write_bytes(source_bytes)
        uri = staged_source.as_uri()

        client = LanguageServerClient(luslc_path, root)
        try:
            client.request(
                "initialize",
                {
                    "processId": None,
                    "rootUri": root.as_uri(),
                    "capabilities": {
                        "workspace": {
                            "workspaceEdit": {
                                "documentChanges": True,
                                "changeAnnotationSupport": {},
                            }
                        }
                    },
                },
            )
            client.notify("initialized", {})
            client.notify(
                "textDocument/didOpen",
                {
                    "textDocument": {
                        "uri": uri,
                        "languageId": "lusl",
                        "version": 1,
                        "text": source_text,
                    }
                },
            )
            initial_diagnostics = client.wait_for_diagnostics(uri)["diagnostics"]
            codes = [item["code"] for item in initial_diagnostics]
            if codes != [EXPECTED_DIAGNOSTIC_CODE]:
                raise RuntimeError(
                    f"Expected exactly [{EXPECTED_DIAGNOSTIC_CODE}] on {input_path}, got {codes}: "
                    f"{json.dumps(initial_diagnostics, indent=2)}"
                )
            warning = initial_diagnostics[0]
            if warning.get("severity") != 2:
                raise RuntimeError(f"Expected warning severity 2, got {warning.get('severity')}")

            actions_reply = client.request(
                "textDocument/codeAction",
                {
                    "textDocument": {"uri": uri},
                    "range": warning["range"],
                    "context": {"diagnostics": [warning], "only": ["quickfix"]},
                },
            )
            actions = actions_reply["result"]
            if len(actions) != 1:
                raise RuntimeError(f"Expected exactly 1 quick fix action, got {len(actions)}: {actions}")
            action = actions[0]
            if action.get("title") != EXPECTED_ACTION_TITLE:
                raise RuntimeError(f"Unexpected quick fix title: {action.get('title')!r}")
            edit = action["edit"]
            document_changes = edit["documentChanges"]
            if len(document_changes) != 1:
                raise RuntimeError(f"Expected single-file document change, got {len(document_changes)}")
            change = document_changes[0]
            if change["textDocument"] != {"uri": uri, "version": 1}:
                raise RuntimeError(f"Unexpected document version in quick fix: {change['textDocument']}")
            annotations = edit.get("changeAnnotations", {})
            if len(annotations) != 1:
                raise RuntimeError(f"Expected one change annotation requiring confirmation, got {annotations}")
            annotation = next(iter(annotations.values()))
            if annotation.get("needsConfirmation") is not True:
                raise RuntimeError(f"Quick fix change annotation must set needsConfirmation=true: {annotation}")

            fixed_text = apply_text_edits(source_text, change["edits"])
            client.notify(
                "textDocument/didChange",
                {
                    "textDocument": {"uri": uri, "version": 2},
                    "contentChanges": [{"text": fixed_text}],
                },
            )
            after_diagnostics = client.wait_for_diagnostics(uri)["diagnostics"]
            if after_diagnostics:
                raise RuntimeError(f"Expected zero diagnostics after applying quick fix, got {after_diagnostics}")
            after_actions = client.request(
                "textDocument/codeAction",
                {
                    "textDocument": {"uri": uri},
                    "range": {"start": {"line": 0, "character": 0}, "end": {"line": 10000, "character": 0}},
                    "context": {"diagnostics": [], "only": ["quickfix"]},
                },
            )["result"]
            if after_actions:
                raise RuntimeError(f"Expected zero quick fixes after applying quick fix, got {after_actions}")
        finally:
            exit_code = client.close()
        if exit_code != 0:
            raise RuntimeError(f"luslc lsp exited with code {exit_code}")

    matches_handwritten: bool | None = None
    if arguments.compare_handwritten:
        handwritten_path = pathlib.Path(arguments.compare_handwritten).resolve()
        handwritten_text = handwritten_path.read_text(encoding="utf-8")
        matches_handwritten = fixed_text == handwritten_text
        if not matches_handwritten:
            raise RuntimeError(
                f"Applied quick fix output from {input_path} does not match handwritten {handwritten_path}"
            )

    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_text(fixed_text, encoding="utf-8", newline="")

    return {
        "input": str(input_path),
        "output": str(output_path),
        "diagnosticCode": warning["code"],
        "diagnosticRange": warning["range"],
        "actionTitle": action["title"],
        "needsConfirmation": annotation["needsConfirmation"],
        "diagnosticsAfterFix": len(after_diagnostics),
        "quickFixesAfterFix": len(after_actions),
        "matchesHandwritten": matches_handwritten,
    }


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--luslc", required=True, help="Path to the luslc executable.")
    parser.add_argument("--sdk-shaders", required=True, help="Directory holding scene_shader.luslh (and SDK headers).")
    parser.add_argument(
        "--math-shaders",
        help="Optional directory holding foundation_math.luslh and math Slang headers when run from source.",
    )
    parser.add_argument("--include", action="append", help="Extra header file or directory to stage beside the input.")
    parser.add_argument("--resources-header", help="Optional graph_resources.luslh stub to stage for LSP checking.")
    parser.add_argument("--input", required=True, help="Input LUSL shader containing the raw originWorld call.")
    parser.add_argument("--output", required=True, help="Destination path for the fixed LUSL shader.")
    parser.add_argument(
        "--compare-handwritten",
        help="Optional handwritten receiver LUSL shader that must match the applied quick fix byte for byte.",
    )
    parser.add_argument("--json-report", help="Optional path to write a JSON summary report.")
    arguments = parser.parse_args(argv)
    report = run_fix(arguments)
    if arguments.json_report:
        report_path = pathlib.Path(arguments.json_report).resolve()
        report_path.parent.mkdir(parents=True, exist_ok=True)
        report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
