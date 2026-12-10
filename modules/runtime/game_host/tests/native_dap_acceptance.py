"""Attach lldb-dap to the real Linux GameHost without changing system ptrace policy."""

import argparse
import contextlib
import json
import os
from pathlib import Path
import select
import socket
import struct
import subprocess
import time


class DebugAdapter:
    """A synchronous DAP test driver with bounded framed reads and explicit deadlines."""

    def __init__(self, process):
        self.process = process
        self.buffer = bytearray()
        self.sequence = 0
        self.saved = []

    def send(self, command, **arguments):
        self.sequence += 1
        message = json.dumps(dict(seq=self.sequence, type="request", command=command, arguments=arguments)).encode()
        self.process.stdin.write(f"Content-Length: {len(message)}\r\n\r\n".encode() + message)
        self.process.stdin.flush()
        return self.sequence

    def read(self, deadline):
        while True:
            delimiter = self.buffer.find(b"\r\n\r\n")
            if delimiter >= 0:
                size = int(self.buffer[:delimiter].split(b":", 1)[1])
                end = delimiter + 4 + size
                if not 0 < size <= 4 * 1024 * 1024:
                    raise RuntimeError(f"Invalid native adapter frame length {size}")
                if len(self.buffer) >= end:
                    message = json.loads(self.buffer[delimiter + 4:end])
                    del self.buffer[:end]
                    return message
            if not select.select([self.process.stdout], [], [], max(0, deadline - time.monotonic()))[0]:
                raise RuntimeError("Timed out waiting for lldb-dap")
            data = os.read(self.process.stdout.fileno(), 65536)
            if not data:
                raise RuntimeError("lldb-dap closed its output")
            self.buffer.extend(data)

    def await_message(self, predicate):
        for index, message in enumerate(self.saved):
            if predicate(message):
                return self.saved.pop(index)
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            message = self.read(deadline)
            if predicate(message):
                return message
            if message.get("type") == "response" or message.get("event") in ("initialized", "stopped"):
                self.saved.append(message)
        raise RuntimeError(f"No matching DAP message: {self.saved}")

    def result(self, sequence):
        message = self.await_message(lambda item: item.get("request_seq") == sequence)
        if not message.get("success"):
            raise RuntimeError(f"lldb-dap request failed: {message}")
        return message.get("body", {})


class HostControl:
    def __init__(self, connection):
        self.connection = connection
        self.sequence = 0
        self.session = self.receive()["session"]

    def exact(self, size):
        data = bytearray()
        while len(data) < size:
            chunk = self.connection.recv(size - len(data))
            if not chunk:
                raise RuntimeError("GameHost closed its control channel")
            data.extend(chunk)
        return data

    def receive(self):
        size, = struct.unpack("<I", self.exact(4))
        if not 0 < size <= 1024 * 1024:
            raise RuntimeError(f"Invalid GameHost frame length {size}")
        return json.loads(self.exact(size))

    def command(self, name, **fields):
        self.sequence += 1
        request = f"{self.sequence:016x}"
        envelope = dict(protocol=1, command=name, request=request, session=self.session, epoch="0000000000000001")
        if name in ("Pause", "Resume", "AuthorizeDebugger"):
            envelope["expected_generation"] = "0000000000000001"
        payload = json.dumps({**envelope, **fields}).encode()
        self.connection.sendall(struct.pack("<I", len(payload)) + payload)
        while True:
            message = self.receive()
            if message.get("request") == request and message.get("event") == "CommandResult":
                if message["status"] != "Ok":
                    raise RuntimeError(f"GameHost rejected {name}: {message}")
                return message


@contextlib.contextmanager
def owned_process(arguments, **options):
    process = subprocess.Popen(arguments, **options)
    try:
        yield process
    finally:
        if process.poll() is None:
            process.kill()
        process.wait(timeout=10)
        for stream in (process.stdin, process.stdout, process.stderr):
            if stream is not None:
                stream.close()


def check(args):
    source = args.source.resolve()
    anchors = [index for index, line in enumerate(source.read_text().splitlines(), 1)
               if "state->PositionX += state->Velocity" in line]
    if len(anchors) != 1:
        raise RuntimeError(f"Expected one fixture source anchor, found {anchors}")
    editor_end, host_end = socket.socketpair()
    editor_end.settimeout(15)
    with editor_end, host_end, owned_process(
            [args.host, "--module", args.module, "--await-load", "--headless",
             "--control-fd", str(host_end.fileno())], pass_fds=(host_end.fileno(),),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as host:
        host_end.close()
        control = HostControl(editor_end)
        control.command("Hello")
        control.command("Load", generation="0000000000000001")
        control.command("Pause")
        with owned_process([args.adapter], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                           stderr=subprocess.DEVNULL) as process:
            adapter = DebugAdapter(process)
            adapter.result(adapter.send("initialize", adapterID="lldb", linesStartAt1=True))
            control.command("AuthorizeDebugger", debugger_pid=process.pid)
            attachment = adapter.send("attach", pid=host.pid, initCommands=["settings set symbols.enable-external-lookup false"])
            adapter.await_message(lambda item: item.get("event") == "initialized")
            binding = adapter.result(adapter.send("setBreakpoints", source={"path": str(source)},
                                                  breakpoints=[{"line": anchors[0]}]))
            point, = binding["breakpoints"]
            if not point["verified"]:
                raise RuntimeError(f"lldb-dap rejected the GameHost source anchor: {point}")
            adapter.result(adapter.send("configurationDone"))
            adapter.result(attachment)
            control.command("Resume")
            stop = adapter.await_message(lambda item: item.get("event") == "stopped")["body"]
            if stop["reason"] != "breakpoint":
                raise RuntimeError(f"Expected a source breakpoint: {stop}")
            stack = adapter.result(adapter.send("stackTrace", threadId=stop["threadId"], levels=8))
            frame = stack["stackFrames"][0]
            if Path(frame["source"]["path"]).resolve() != source or frame["line"] != point["line"]:
                raise RuntimeError(f"Breakpoint and stack source differ: {point} vs {frame}")
            scopes = adapter.result(adapter.send("scopes", frameId=frame["id"]))
            locals_scope = next(scope for scope in scopes["scopes"] if scope["presentationHint"] == "locals")
            locals_body = adapter.result(adapter.send("variables", variablesReference=locals_scope["variablesReference"]))
            if not any(value["name"] == "state" for value in locals_body["variables"]):
                raise RuntimeError(f"Expected the GameHost fixture state local: {locals_body}")
            adapter.result(adapter.send("disconnect", terminateDebuggee=False))
        control.command("AuthorizeDebugger", debugger_pid=0)
        control.command("Status")
        control.command("Stop")
        if host.wait(timeout=10) != 0:
            raise RuntimeError("GameHost failed to exit after detaching the debugger")
    print(f"lldb-dap attached, bound {source.name}:{point['line']}, read frame locals and detached cleanly.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--host", required=True)
    parser.add_argument("--module", required=True)
    parser.add_argument("--source", required=True, type=Path)
    check(parser.parse_args())
