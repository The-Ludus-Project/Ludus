"""Ludus editor owned tooling adapter (build/run, external debugging, project setup).

This is a one-operation process, not a persistent daemon. The GUI (or a CLI test
harness) launches it with --stdio, sends exactly one request on stdin, keeps that
pipe open for cancellation / output credit / parent-lifetime detection, and reads
newline-delimited UTF-8 JSON events on stdout. stderr carries bounded adapter
diagnostics only. See .kiro/specs/editor-workspace/design.md sections 7-10.

Design guarantees implemented here:
  * Asynchronous selectors supervisor; no worker threads, no communicate() full
    buffers, no GUI-thread-equivalent blocking waits.
  * Each long command (configure/build/game) is spawned with Popen, shell=False,
    close_fds=True, stdin=DEVNULL, start_new_session=True, so the adapter owns a
    process group containing ordinary descendants.
  * Cancellation (explicit cancel message, stdin EOF, SIGTERM/SIGINT) latches and
    cleans up: TERM the group, drain, escalate to KILL after a deadline, observe
    termination, and only then emit the terminal result.
  * Non-reaping exit observation on Linux and macOS (waitid WNOWAIT) keeps the leader's
    PID valid until descendant cleanup is complete.
  * Bounded output credit window and bounded control output; no unbounded buffers.
  * Missing result / abnormal exit is never reported as success.

Bridge exit codes: 0 success, 1 failed, 2 protocol failure, 130 cancelled.
"""
from __future__ import annotations

import argparse
from collections import deque
import errno
import json
import os
import platform
import re
import selectors
from editor_pipe_io import pipe_selector, read_pipe, set_nonblocking, write_pipe
from process_cleanup import CleanupReport, KILL_OBSERVE_DEADLINE
import shutil
import signal
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Optional

from ludus_tools.build_inputs import BuildInputs

import editor_project
from ludus_tools.descriptor import parse_descriptor_bytes
from ludus_tools.target_platforms import PLATFORMS
from ludus_tools.errors import RELEASE_ENGINE_MISSING, ToolingError
from ludus_tools.project_configuration import launch_arguments, prepare_editor_launch


PROTOCOL_VERSION = 1
# Play in the editor viewport: the game's hosted-window channel address
# (modules/platform/include/ludus/platform/hosted_window.h). Only the launched
# game receives it; configure and build children never do.
HOSTED_WINDOW_VARIABLE = "LUDUS_HOSTED_WINDOW"
# "1:" + 64 hex token digits + ":" + an absolute socket path of at most 103 bytes.
MAX_HOSTED_WINDOW_BYTES = 256
HOSTED_WINDOW_ADDRESS = re.compile(r"1:[0-9a-f]{64}:/[^\x00-\x1f]+")
# A game in the editor viewport captures its own frames into the project's out/captures
# (modules/platform/include/ludus/platform/hosted_capture.h). The editor creates each request's
# directory there; the game only writes into it.
HOSTED_CAPTURE_VARIABLE = "LUDUS_HOSTED_CAPTURE_DIRECTORY"
# Apple's capture layer must be enabled before Metal starts; the editor asks for it per Play.
METAL_CAPTURE_VARIABLE = "MTL_CAPTURE_ENABLED"
# Standalone capture fallback: the player captures one frame into this existing directory and
# exits (apps/first_person_player/player_capture.h), as capture-aware SDK applications do.
CAPTURE_NEXT_FRAME_OPTION = "--capture-next-frame"
MAX_CAPTURE_DIRECTORY_BYTES = 1024
# The built-in first-person player logs this on stdout once its first frame is presented and it takes input
# (apps/first_person_player/main.cpp; apps/first_person_player/tests/native_fixture.py checks the real player).
# Play reports it to the editor as runtime_ready, the first controllable frame.
BUILTIN_PLAYER_READY_MARKER = "World ready."
GAME_WINDOW_STARTUP_SECONDS = 30.0
GAME_WINDOW_POLL_SECONDS = 0.25

# Bounded resource limits (design section 10), conservative initial values.
OUTPUT_CREDIT_WINDOW = 256 * 1024       # encoded output bytes in flight
CONTROL_RESERVE_BYTES = 4 * 1024        # reserved for the terminal result frame
MAX_SETUP_DETAILS_BYTES = 16 * 1024     # one setup_details event (ToolProcess admits the same bound)
CONTROL_AGGREGATE_CAP = 1 * 1024 * 1024 # aggregate control output per job
ENGINE_PIN_MAX_BYTES = 8 * 1024        # one engine_pin control frame
CI_PIN_OFFER_MAX_BYTES = 8 * 1024      # one ci_pin_offer control frame (ToolProcess admits the same bound)
CHILD_READ_CHUNK = 4 * 1024             # raw bytes per child read
MAX_PROTOCOL_LINE = 256 * 1024          # inbound control line cap (framing)
MAX_PLAYABLE_MANIFEST_BYTES = 8 * 1024 * 1024  # content::scene_format::MAX_PLAYABLE_MANIFEST_BYTES
STDERR_CAP = 64 * 1024                  # adapter stderr per operation
# Seconds to receive the one request. The editor sends it from its GUI thread, which can stall for seconds while it
# opens a large World; a closed stdin still ends the wait at once when the editor exits.
READY_REQUEST_TIMEOUT = 60.0
TERM_DEADLINE = 2.0                     # seconds before escalating TERM -> KILL

# Keep uncertain leaders waitable. Reaping before descendant absence is proved
# would allow PID/process-group reuse while a caller still believes it owns it.
_UNKNOWN_PROCESS_OWNERS: list["OwnedProcess"] = []

# File API named client for the editor.
FILE_API_CLIENT = "ludus-editor"


def engine_setup_environment(root: Path, engine) -> dict[str, str]:
    """Prepare the editor's own engine using its managed Apple toolchain.

    GUI launch environments can contain an unrelated SDKROOT. This operation
    explicitly chooses the editor's engine, so reuse its prepared SDK instead.
    Without a prepared SDK, let init probe installed candidates normally.
    Shell init keeps honoring explicit SDKROOT overrides independently.
    """
    env = engine.tool_env(root)
    if platform.system() == "Darwin":
        sdk = root / "out/host-tools/macos-sdk"
        env.pop("LUDUS_INIT_SHELL_SDKROOT", None)
        if sdk.is_dir():
            env["SDKROOT"] = str(sdk.resolve())
        else:
            env.pop("SDKROOT", None)
    env["CI"] = "true"
    return env


class ProtocolError(Exception):
    """Fatal protocol framing/version/type failure; cleans up then exits 2."""


class BuildTreeBusy(Exception):
    """Raised when another editor instance already owns this build tree."""


class BuildTreeLock:
    """Cooperative, nonblocking per-build-tree exclusion held for one operation.

    A single editor instance owns a build tree for the whole configure/build/run
    operation, including runtime ownership (design section 7). A second instance
    attempting the same tree gets Busy rather than racing configure/build/run.
    The lock is a flock on a file inside the tree's `.cmake` directory, so it is
    scoped to exactly one binary tree and released when the fd is closed.

    This is cooperative: existing external CLI invocations do not honor it, which
    is a documented limitation (concurrently modifying the same build tree with a
    separate CLI build is unsupported).
    """

    def __init__(self, build_dir: Path) -> None:
        self._build_dir = build_dir
        self._handle = None

    def acquire(self) -> None:
        lock_dir = self._build_dir / ".cmake"
        lock_dir.mkdir(parents=True, exist_ok=True)
        handle = (lock_dir / ".ludus-editor.lock").open("a")
        try:
            if os.name == "nt":
                from editor_process_windows import lock_file
                lock_file(handle, blocking=False)
            else:
                import fcntl
                fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            handle.close()
            raise BuildTreeBusy(
                "another editor instance is using this build tree; "
                "concurrent operations on the same tree are not supported"
            ) from exc
        self._handle = handle

    def release(self) -> None:
        if self._handle is None:
            return
        try:
            self._handle.close()
        except OSError:
            pass
        self._handle = None

    def __enter__(self) -> "BuildTreeLock":
        self.acquire()
        return self

    def __exit__(self, *_exc) -> None:
        self.release()


# --------------------------------------------------------------------------- #
# Encoding helpers
# --------------------------------------------------------------------------- #
def hex16(value: int) -> str:
    """Encode a nonnegative integer as a 16-char lowercase hex string."""
    if value < 0 or value >= (1 << 64):
        raise ValueError("value out of range for 16-hex encoding")
    return f"{value:016x}"


def parse_hex16(text: Any) -> int:
    if not isinstance(text, str) or len(text) != 16:
        raise ProtocolError("expected a 16-character hex string")
    try:
        return int(text, 16)
    except ValueError as exc:
        raise ProtocolError("invalid hex string") from exc


class IncrementalDecoder:
    """UTF-8 decoder that replaces invalid sequences and never buffers unboundedly.

    Streaming child output may split multibyte characters across read chunks and
    may contain invalid UTF-8; this uses Python's incremental decoder with the
    'replace' error handler so a long line or invalid bytes cannot cause
    unbounded buffering (design section 10).
    """

    def __init__(self) -> None:
        import codecs

        self._decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")

    def decode(self, data: bytes, final: bool = False) -> str:
        return self._decoder.decode(data, final)


# --------------------------------------------------------------------------- #
# Protocol writer with bounded output-credit and control accounting
# --------------------------------------------------------------------------- #
class ProtocolWriter:
    """Writes JSON-line events to stdout honoring the output-credit window.

    Output frames consume credit (their complete encoded byte count including the
    newline). Control events (phase/command/targets/runtime_started/result) do
    not consume credit but their aggregate encoded size is capped, reserving
    space for the terminal result. When output credit is exhausted, ordinary
    output is dropped and counted rather than buffered.
    """

    def __init__(self, job: str, write: Callable[[bytes], None],
                 flush: Callable[[], None] = lambda: None) -> None:
        self._job = job
        self._write = write
        self.flush = flush
        self._credit = OUTPUT_CREDIT_WINDOW
        self._output_total = 0        # cumulative encoded output bytes emitted
        self._acknowledged = 0        # last acknowledged boundary
        self._control_total = 0       # aggregate control bytes emitted
        self.dropped_blocks = 0
        self.dropped_bytes = 0

    @property
    def output_total(self) -> int:
        return self._output_total

    def grant_credit(self, through: int) -> None:
        """Apply an acknowledgement up to `through` cumulative output bytes."""
        if through > self._output_total:
            raise ProtocolError("credit acknowledges a future/non-boundary offset")
        if through < self._acknowledged:
            return  # stale/duplicate acknowledgements are idempotent
        self._acknowledged = through
        # Credit equals the fixed window minus outstanding (unacknowledged) bytes.
        outstanding = self._output_total - self._acknowledged
        self._credit = OUTPUT_CREDIT_WINDOW - outstanding

    def _emit(self, obj: dict) -> bytes:
        obj["protocol"] = PROTOCOL_VERSION
        line = (json.dumps(obj, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
        return line

    def control(self, obj: dict, *, reserved: bool = False) -> None:
        obj.setdefault("job", self._job)
        line = self._emit(obj)
        budget = CONTROL_AGGREGATE_CAP if reserved else (CONTROL_AGGREGATE_CAP - CONTROL_RESERVE_BYTES)
        if self._control_total + len(line) > budget:
            raise ProtocolError("aggregate control output exceeded its bound")
        self._control_total += len(line)
        self._write(line)

    def output(self, stage: str, stream: str, text: str) -> None:
        if not text:
            return
        obj = {"job": self._job, "type": "output", "stage": stage, "stream": stream, "text": text}
        obj["end_offset"] = hex16(0)
        line = self._emit(obj)
        # Determine the encoded size up front so end_offset reflects it.
        size = len(line)
        if size > self._credit:
            # No credit: drop and count rather than buffer (keep draining child).
            self.dropped_blocks += 1
            self.dropped_bytes += len(text.encode("utf-8"))
            return
        self._output_total += size
        obj["end_offset"] = hex16(self._output_total)
        self._credit -= size
        self._write(self._emit(obj))

    def ready(self) -> None:
        # ready has protocol/type only; it does not echo the job.
        self._write(self._emit({"type": "ready"}))

    def phase(self, stage: str) -> None:
        self.control({"type": "phase", "stage": stage})

    def command(self, stage: str, argv: list[str], cwd: str) -> None:
        self.control({"type": "command", "stage": stage, "argv": list(argv), "cwd": cwd})

    def targets(self, names: list[str], preset: str) -> None:
        self.control({"type": "targets", "targets": list(names), "preset": preset})

    def runtime_started(self, pid: int, executable: str, cwd: str, args: list[str]) -> None:
        self.control({"type": "runtime_started", "pid": pid, "executable": executable,
                      "cwd": cwd, "args": list(args)})

    def runtime_ready(self) -> None:
        self.control({"type": "runtime_ready"})

    def debugger_started(self, pid: int, debugger: str, executable: str) -> None:
        self.control({"type": "debugger_started", "pid": pid, "debugger": debugger,
                      "executable": executable})

    def setup_details(self, text: str) -> None:
        # Separate from the reserved terminal summary and lossy output credit.
        if not text or len(text.encode("utf-8")) > MAX_SETUP_DETAILS_BYTES:
            raise ProtocolError("setup details exceeded 16 KiB or were empty")
        self.control({"type": "setup_details", "text": text})

    def engine_pin(self, pin: dict) -> None:
        # The project's selected engine install versus this editor's checkout
        # (ludus_tools.engine_pin). Bounded like setup details; sent before the
        # check runs so a failing check still offers the matching repair.
        from ludus_tools.engine_pin import PIN_STATES
        if pin.get("state") not in PIN_STATES:
            raise ProtocolError("engine pin state is invalid")
        frame = {"type": "engine_pin", **{key: pin[key] for key in
                 ("state", "installation", "pinned_revision", "editor_revision", "editor_owned", "message")}}
        if len(json.dumps(frame, ensure_ascii=False).encode("utf-8")) > ENGINE_PIN_MAX_BYTES:
            raise ProtocolError("engine pin exceeded its bound")
        self.control(frame)

    def ci_pin_offer(self, plan: dict, message: str, is_after_failed_verification: bool = False) -> None:
        # After a repair moves the project to this editor's engine, or after its configure failed
        # because the project checks the CI pin: the CI pin move the Editor may offer
        # (ludus_tools.ci_pin.offer_ci_pin). The Editor echoes tools_ref, refresh and files in
        # a project_ci_pin request when the user confirms, then repairs again after a failure.
        frame = {"type": "ci_pin_offer", "message": message, "verification_failed": is_after_failed_verification,
                 **{key: plan[key] for key in ("tools_ref", "previous", "refresh", "files")}}
        if len(json.dumps(frame, ensure_ascii=False).encode("utf-8")) > CI_PIN_OFFER_MAX_BYTES:
            raise ProtocolError("CI pin offer exceeded its bound")
        self.control(frame)

    def result(self, outcome: str, stage: str, code: str, message: str,
               cleanup_confirmed: bool, exit_code: Optional[int], sig: Optional[int]) -> None:
        message = message.encode("utf-8")[:256].decode("utf-8", "ignore")
        self.control({"type": "result", "outcome": outcome, "stage": stage, "code": code,
                      "message": message, "cleanup_confirmed": cleanup_confirmed,
                      "exit_code": exit_code, "signal": sig}, reserved=True)


# --------------------------------------------------------------------------- #
# Owned child process group and non-reaping cleanup (POSIX)
# --------------------------------------------------------------------------- #
class OwnedProcess:
    """One Popen child in its own session/process group, with group cleanup.

    The child is started with start_new_session=True so it leads a new process
    group that includes its ordinary descendants. Cleanup signals the whole group
    and uses non-reaping exit observation so the leader's PID stays valid (not
    reusable as a new group) until descendant cleanup completes.
    """

    def __init__(self, argv: list[str], cwd: str, env: dict[str, str], *, pass_fds: tuple[int, ...] = ()) -> None:
        self.argv = list(argv)
        self.cwd = cwd
        env = {key: value for key, value in env.items() if key != "BUTLER_API_KEY"}
        self._proc = subprocess.Popen(
            self.argv,
            cwd=cwd,
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            close_fds=True,
            start_new_session=True,
            pass_fds=pass_fds,
        )
        self.pid = self._proc.pid

    @property
    def stdout_fd(self) -> int:
        return self._proc.stdout.fileno()

    @property
    def stderr_fd(self) -> int:
        return self._proc.stderr.fileno()

    def read_stdout(self, size: int) -> bytes:
        return read_pipe(self.stdout_fd, size)

    def read_stderr(self, size: int) -> bytes:
        return read_pipe(self.stderr_fd, size)

    def _observe_exit_nowait(self) -> Optional[tuple[Optional[int], Optional[int]]]:
        """Observe the leader's exit WITHOUT reaping it (WNOWAIT).

        Returns (exit_code, signal) if the leader has exited, else None. Using
        waitid(WNOWAIT) keeps the zombie leader present so its PID cannot be
        reused as a new, unrelated process group during cleanup.
        """
        if sys.platform == "darwin":
            from editor_process_macos import observe_exit
            return observe_exit(self.pid)
        try:
            info = os.waitid(os.P_PID, self.pid, os.WEXITED | os.WNOHANG | os.WNOWAIT)
        except ChildProcessError:
            return (None, None)
        except OSError as exc:
            if exc.errno == errno.ECHILD:
                return (None, None)
            raise
        if info is None:
            return None
        if info.si_code == os.CLD_EXITED:
            return (info.si_status, None)
        # Killed/dumped by a signal.
        return (None, info.si_status)

    def _group_members(self) -> Optional[list[int]]:
        """Live members of the owned group (excluding the zombie leader).

        Reads /proc to find processes whose process-group id equals the leader's
        pid. Inability to inspect is NOT treated as proof of absence; the caller
        distinguishes that from confirmed emptiness.
        """
        if sys.platform == "darwin":
            from editor_process_macos import group_members
            return group_members(self.pid)
        members: list[int] = []
        proc_root = Path("/proc")
        try:
            entries = [p for p in proc_root.iterdir() if p.name.isdigit()]
        except OSError:
            return None
        for entry in entries:
            pid = int(entry.name)
            if pid == self.pid:
                continue  # exclude the zombie leader itself
            try:
                stat = (entry / "stat").read_text()
            except FileNotFoundError:
                continue
            except OSError:
                return None
            # pgid is the 5th field after the (comm) which may contain spaces;
            # split on the last ')' to skip the comm field safely.
            try:
                after = stat.rsplit(")", 1)[1].split()
                pgid = int(after[2])  # fields: state ppid pgrp ...
            except (IndexError, ValueError):
                return None
            if pgid == self.pid and after[0] != "Z":
                members.append(pid)
        return members

    def _signal_group(self, sig: int) -> None:
        try:
            os.killpg(self.pid, sig)
        except ProcessLookupError:
            pass
        except PermissionError:
            pass

    def request_terminate(self) -> None:
        """Signal the still-owned, unreaped group without waiting for cleanup."""
        if self._proc.returncode is None:
            self._signal_group(signal.SIGTERM)

    def _close_pipes(self) -> None:
        for stream in (self._proc.stdout, self._proc.stderr):
            try:
                if stream is not None and not stream.closed:
                    stream.close()
            except OSError:
                pass

    def _reap_leader(self) -> tuple[Optional[int], Optional[int]]:
        self._close_pipes()
        try:
            _, status = os.waitpid(self.pid, 0)
        except ChildProcessError:
            if self._proc.returncode is None:
                self._proc.returncode = 0
            return (self._proc.returncode, None)
        # Record the outcome on the Popen so its finalizer does not warn or try to
        # reap an already-reaped pid.
        if os.WIFEXITED(status):
            self._proc.returncode = os.WEXITSTATUS(status)
            return (os.WEXITSTATUS(status), None)
        if os.WIFSIGNALED(status):
            self._proc.returncode = -os.WTERMSIG(status)
            return (None, os.WTERMSIG(status))
        self._proc.returncode = 0
        return (None, None)

    def cleanup(self, *, cancelled: bool, now: Callable[[], float] = time.monotonic,
                sleep: Callable[[float], None] = lambda s: time.sleep(min(s, 0.02))) -> CleanupReport:
        """Terminate the owned group and confirm cleanup within deadlines.

        Returns a CleanupReport. confirmed=False (CleanupUnknown) when a member
        could not be observed to terminate within the deadlines; this is never
        reported as success.
        """
        forced = False
        # Signal the whole group with TERM, then wait for the leader to exit.
        self._signal_group(signal.SIGTERM)
        deadline = now() + TERM_DEADLINE
        leader_exit: Optional[tuple[Optional[int], Optional[int]]] = None
        while now() < deadline:
            observed = self._observe_exit_nowait()
            if observed is not None and (observed[0] is not None or observed[1] is not None):
                leader_exit = observed
                break
            sleep(0.01)
        if leader_exit is None or (leader_exit[0] is None and leader_exit[1] is None):
            # Escalate to KILL and observe for a further bounded window.
            forced = True
            self._signal_group(signal.SIGKILL)
            kill_deadline = now() + KILL_OBSERVE_DEADLINE
            while now() < kill_deadline:
                observed = self._observe_exit_nowait()
                if observed is not None and (observed[0] is not None or observed[1] is not None):
                    leader_exit = observed
                    break
                sleep(0.01)

        # Clean up any surviving descendants with the same escalation, keeping
        # the leader waitable (not reaped) so its pid is not reused as a group.
        members = self._group_members()
        if members != []:
            self._signal_group(signal.SIGKILL)
            member_deadline = now() + KILL_OBSERVE_DEADLINE
            while now() < member_deadline and self._group_members() != []:
                sleep(0.01)
            members = self._group_members()

        # Now reap the leader (the zombie) to release its pid.
        exit_code, sig = (None, None)
        if leader_exit is not None:
            exit_code, sig = leader_exit
        confirmed = leader_exit is not None and members == []
        if confirmed:
            reaped = self._reap_leader()
            if exit_code is None and sig is None:
                exit_code, sig = reaped
        else:
            self._close_pipes()
            if self not in _UNKNOWN_PROCESS_OWNERS:
                _UNKNOWN_PROCESS_OWNERS.append(self)
        return CleanupReport(confirmed=confirmed, forced=forced, exit_code=exit_code, signal=sig)

    def wait_exit_nowait(self) -> Optional[tuple[Optional[int], Optional[int]]]:
        """Public non-reaping exit check for the normal (non-cancel) path."""
        return self._observe_exit_nowait()

    def finalize_normal(self) -> CleanupReport:
        """Normal direct-child exit still requires descendant cleanup.

        The leader has exited; observe it without reaping, verify no descendants
        remain in the owned group, then reap the leader.
        """
        observed = self._observe_exit_nowait()
        if observed is None or observed == (None, None):
            return self.cleanup(cancelled=False)
        members = self._group_members()
        if members != []:
            # Ordinary descendants outlived the leader (e.g. a surviving writer):
            # terminate them with deadlines before reaping the leader.
            self._signal_group(signal.SIGTERM)
            deadline = time.monotonic() + TERM_DEADLINE
            while time.monotonic() < deadline and self._group_members() != []:
                time.sleep(0.01)
            if self._group_members() != []:
                self._signal_group(signal.SIGKILL)
                kdeadline = time.monotonic() + KILL_OBSERVE_DEADLINE
                while time.monotonic() < kdeadline and self._group_members() != []:
                    time.sleep(0.01)
            members = self._group_members()
        exit_code, sig = observed
        if members == []:
            reaped = self._reap_leader()
            if exit_code is None and sig is None:
                exit_code, sig = reaped
        else:
            self._close_pipes()
            if self not in _UNKNOWN_PROCESS_OWNERS:
                _UNKNOWN_PROCESS_OWNERS.append(self)
        return CleanupReport(confirmed=members == [], forced=False, exit_code=exit_code, signal=sig)


if os.name == "nt":
    from editor_process_windows import OwnedWindowsProcess as OwnedProcess


# --------------------------------------------------------------------------- #
# Command planning for the two providers
# --------------------------------------------------------------------------- #
@dataclass
class ToolContext:
    tooling_root: Path
    engine: Any
    cmake_targets: Any
    editor_executable: Optional[Path] = None
    builtin_player: Optional[Path] = None


@dataclass
class Plan:
    """Resolved, immutable plan for one operation built from a saved descriptor."""
    descriptor: editor_project.Descriptor
    source_dir: Path
    build_dir: Path
    cmake: list[str]            # absolute managed cmake argv prefix
    env: dict[str, str]
    run_cwd: Path
    resolution: Any = None     # canonical installed SDK resolution for v2 projects
    compiler: Optional[Path] = None
    runtime_identity: Optional[str] = None
    inputs: Optional[BuildInputs] = None


def _resolve_managed_cmake(context: ToolContext) -> str:
    cmake_path = context.engine.cmake(context.tooling_root)
    if not Path(cmake_path).exists():
        raise editor_project.ProjectError(
            "MissingTools",
            "the managed CMake is not available; run ./init.sh in the tooling checkout first",
        )
    return str(cmake_path)


def build_plan(context: ToolContext, descriptor: editor_project.Descriptor, project_dir: Path,
               *, descriptor_path: Optional[Path] = None) -> Plan:
    """Resolve directories, tools and environment for the descriptor's provider.

    Paths are resolved relative to the descriptor directory (source_dir) and the
    resolved source (run.cwd), never relative to the adapter's launch directory.
    """
    engine = context.engine
    source_dir = (project_dir / descriptor.source_dir).resolve()
    if not source_dir.is_dir():
        raise editor_project.ProjectError("InvalidProject", f"source directory does not exist: {source_dir}")
    if len(str(source_dir).encode("utf-8")) > 4096:
        raise editor_project.ProjectError("InvalidProject", "resolved source path exceeds 4096 bytes")
    if not (source_dir / "CMakeLists.txt").is_file() or not (source_dir / "CMakePresets.json").is_file():
        raise editor_project.ProjectError(
            "InvalidProject", "source must contain CMakeLists.txt and CMakePresets.json")

    run_cwd = (source_dir / descriptor.run_cwd).resolve()

    cmake = [_resolve_managed_cmake(context)]

    if descriptor.provider == "ludus":
        # Verify the opened source is a Ludus checkout and reuse its bootstrap,
        # managed tools and prepared environment. Missing/stale preparation is an
        # actionable error that directs the user to run init explicitly.
        if not (source_dir / "config" / "tool_versions.json").is_file():
            raise editor_project.ProjectError(
                "InvalidProject", "provider 'ludus' requires a Ludus engine checkout as source")
        try:
            engine.ensure_bootstrap_for_preset(source_dir, descriptor.preset)
        except engine.EngineError as exc:
            raise editor_project.ProjectError("BootstrapStale", str(exc)) from exc
        build_dir = engine.build_dir_for_preset(source_dir, descriptor.preset)
        env = engine.tool_env(source_dir)
    else:
        # External project: use the trusted tooling checkout's managed tools with
        # the external source's own CMakePresets.json. The two supported native
        # presets must produce single-config Ninja trees under out/build/<preset>.
        build_dir = source_dir / "out" / "build" / descriptor.preset
        env = engine.tool_env(context.tooling_root)
        # The external sample supplies CMAKE_PREFIX_PATH via $env{LUDUS_SDK_PREFIX}
        # in its preset; the adapter does not choose/build/install an SDK.

    resolution = None
    compiler = None
    if getattr(descriptor, "version", 1) == 2 and descriptor.provider == "cmake":
        from ludus_tools.identity import detect_host_toolchain, require_compatible
        from ludus_tools.operations import resolve_project
        from ludus_tools.sdkstore import SdkStore, default_store_root

        # Resolve metadata from the same backend as the installed CLI. The
        # adapter owns streaming process supervision, not another SDK resolver.
        resolved = resolve_project(descriptor_path or project_dir / "ludus.project.json",
                                   store=SdkStore(default_store_root()), enforce_host_toolchain=False)
        resolution = resolved.resolution
        compiler = context.tooling_root / "out" / "host-tools" / "bin" / "clang++"
        if not compiler.is_file():
            raise editor_project.ProjectError("MissingTools", "prepare the pinned Clang toolchain before building")
        host = detect_host_toolchain(resolution.identity, cxx=str(compiler), strict=True)
        require_compatible(resolution.identity, required_flavor=resolved.flavor,
                           required_features=descriptor.engine.features or None, reference=host)
        source_dir = resolved.paths.source_dir
        build_dir = resolved.paths.build_dir
        from ludus_tools.project_setup import cmake_for
        cmake = [cmake_for(source_dir, descriptor.preset, cmake[0])]
        run_cwd = (project_dir / descriptor.run_cwd).resolve()
        env["LUDUS_SDK_PREFIX"] = str(resolution.prefix)

    env.pop("BUTLER_API_KEY", None)
    # A channel address belongs to one launch; never inherit one into tool children.
    env.pop(HOSTED_WINDOW_VARIABLE, None)
    env.pop(HOSTED_CAPTURE_VARIABLE, None)

    sdk_identity = resolution.identity if resolution is not None else None
    if sdk_identity is None and env.get("LUDUS_SDK_PREFIX"):
        from ludus_tools.identity import load_prefix_manifest
        sdk_identity = load_prefix_manifest(Path(env["LUDUS_SDK_PREFIX"]))
    runtime_identity = None
    if sdk_identity is not None:
        runtime_identity = (f"{sdk_identity.source_revision}|{sdk_identity.sdk_variant}|{sdk_identity.cxx_runtime_abi}|"
                            f"{sdk_identity.compiler_id} {sdk_identity.compiler_version}|{sdk_identity.target_triple}|"
                            f"abi-{sdk_identity.gameplay_abi}")

    return Plan(
        descriptor=descriptor,
        source_dir=source_dir,
        build_dir=build_dir,
        cmake=cmake,
        env=env,
        run_cwd=run_cwd,
        resolution=resolution,
        compiler=compiler,
        runtime_identity=runtime_identity,
        inputs=BuildInputs.select(source_dir, build_dir, descriptor.preset, resolution, compiler)
        if resolution is not None else None,
    )


def configure_argv(plan: Plan) -> list[str]:
    from ludus_tools.project_setup import preset_for
    argv = [*plan.cmake, "--preset", preset_for(plan.source_dir, plan.descriptor.preset), "-B", str(plan.build_dir)]
    if plan.inputs is not None:
        from ludus_tools.operations import configure_argv as sdk_configure_argv
        argv = sdk_configure_argv(plan.cmake[0], plan.descriptor.preset, plan.source_dir, plan.build_dir)
        argv.extend(plan.inputs.configure_options())
    return argv


def build_argv(plan: Plan) -> list[str]:
    options = plan.inputs.build_options() if plan.inputs else []
    return [*plan.cmake, "--build", str(plan.build_dir), "--target", plan.descriptor.target, *options]


# --------------------------------------------------------------------------- #
# Supervisor: runs one owned command to completion while servicing control I/O
# --------------------------------------------------------------------------- #
class Cancelled(Exception):
    """Raised internally when cancellation is latched; drives orderly cleanup.

    When raised after a child group has been cleaned up, `report` carries that
    CleanupReport so the caller can report cleanup confirmation accurately.
    """

    def __init__(self, report: Optional["CleanupReport"] = None) -> None:
        super().__init__("cancelled")
        self.report = report


class GameWindowStartup:
    """Bound window discovery while the supervisor keeps servicing Stop and output."""

    def __init__(self, probe: Callable[[int], bool]) -> None:
        self._probe = probe
        self._next_probe = time.monotonic()
        self._deadline = self._next_probe + GAME_WINDOW_STARTUP_SECONDS
        self.ready = False
        self.timed_out = False

    def poll(self, pid: int) -> bool:
        now = time.monotonic()
        if now >= self._next_probe:
            self._next_probe = now + GAME_WINDOW_POLL_SECONDS
            self.ready = self._probe(pid)
        self.timed_out = not self.ready and now >= self._deadline
        return self.ready


def _make_game_window_probe() -> Callable[[int], bool]:
    from editor_game_window_macos import GameWindowProbe

    return GameWindowProbe()


class Supervisor:
    """Event loop around one OwnedProcess plus the control (stdin) pipe.

    Control messages (cancel/credit) and parent EOF are serviced while the child
    runs. No worker threads; a single selectors loop multiplexes the control fd
    and both child pipes with monotonic deadlines.
    """

    def __init__(self, job: str, writer: ProtocolWriter, control_fd: int,
                 on_control: Callable[[dict], None]) -> None:
        self._job = job
        self._writer = writer
        self._control_fd = control_fd
        self._on_control = on_control
        self._control_buf = b""
        self.cancel_latched = False
        self.captured_stdout = ""
        self.capture_stdout = False
        self._stderr_decoders: dict[int, IncrementalDecoder] = {}
        # A stdout marker reported once as runtime_ready, and the tail kept so a marker split across reads matches.
        self._ready_marker: Optional[str] = None
        self._ready_tail = ""

    def watch_ready(self, marker: str) -> None:
        """Report runtime_ready once when the running child's stdout contains marker."""
        self._ready_marker = marker
        self._ready_tail = ""

    def _output(self, stage, stream, text):
        if self.capture_stdout and stream == "stdout":
            if len((self.captured_stdout + text).encode()) > MAX_PROTOCOL_LINE:
                raise ProtocolError("captured command output exceeded its bound")
            self.captured_stdout += text
        if self._ready_marker is not None and stream == "stdout":
            # Output dropped for lack of credit still counts: readiness is a control event.
            seen = self._ready_tail + text
            if self._ready_marker in seen:
                self._ready_marker = None
                self._ready_tail = ""
                self._writer.runtime_ready()
            else:
                self._ready_tail = seen[-(len(self._ready_marker) - 1):] if len(self._ready_marker) > 1 else ""
        # Establish the active Play observation before forwarding the chunk. The pipe may combine the
        # first presented frame and a fresh input record in a single read.
        self._writer.output(stage, stream, text)

    def latch_cancel(self) -> None:
        self.cancel_latched = True

    def _read_control(self) -> None:
        self._dispatch_control_lines()
        try:
            chunk = read_pipe(self._control_fd, CHILD_READ_CHUNK)
        except (BlockingIOError, InterruptedError):
            return
        except OSError:
            chunk = b""
        if not chunk:
            # stdin EOF is parent loss and cancels the operation.
            self.latch_cancel()
            raise Cancelled()
        self._control_buf += chunk
        if len(self._control_buf) > MAX_PROTOCOL_LINE:
            raise ProtocolError("inbound control line exceeded its bound")
        self._dispatch_control_lines()

    def _dispatch_control_lines(self) -> None:
        while b"\n" in self._control_buf:
            line, self._control_buf = self._control_buf.split(b"\n", 1)
            if not line.strip():
                continue
            try:
                message = json.loads(line.decode("utf-8"))
            except (ValueError, UnicodeDecodeError) as exc:
                raise ProtocolError("malformed control frame") from exc
            if not isinstance(message, dict) or message.get("protocol") != PROTOCOL_VERSION:
                raise ProtocolError("bad control protocol/version")
            mtype = message.get("type")
            if mtype == "cancel":
                if message.get("job") != self._job:
                    raise ProtocolError("control job mismatch")
                self.latch_cancel()
                raise Cancelled()
            if mtype == "credit":
                if message.get("job") != self._job:
                    raise ProtocolError("control job mismatch")
                self._writer.grant_credit(parse_hex16(message.get("through")))
                continue
            raise ProtocolError(f"unknown control type {mtype!r}")

    def run_command(self, stage: str, child: OwnedProcess, *, timeout: Optional[float] = None,
                    window_startup: GameWindowStartup | None = None) -> CleanupReport:
        """Drain the child's streams while servicing control, until it exits.

        Returns the finalized CleanupReport. On cancellation or a protocol error
        the owned child group is cleaned up with deadlines before the exception
        propagates, so a long-running configure/build child is never leaked.
        """
        try:
            return self._run_command_loop(stage, child, timeout=timeout, window_startup=window_startup)
        except Cancelled:
            # Clean up the owned group with deadlines, then re-raise carrying the
            # cleanup report so the caller can report confirmation accurately.
            report = child.cleanup(cancelled=True)
            raise Cancelled(report)
        except ProtocolError as exc:
            report = child.cleanup(cancelled=True)
            if not report.confirmed:
                raise _CleanupUnknown(stage, report) from exc
            raise
        except OSError as exc:
            report = child.cleanup(cancelled=True)
            if not report.confirmed:
                raise _CleanupUnknown(stage, report) from exc
            raise ProtocolError(f"child I/O failed: {exc}") from exc

    def _run_command_loop(self, stage: str, child: OwnedProcess, *, timeout: Optional[float] = None,
                          window_startup: GameWindowStartup | None = None) -> CleanupReport:
        deadline = time.monotonic() + timeout if timeout is not None else None
        sel = pipe_selector()
        set_nonblocking(self._control_fd)
        set_nonblocking(child.stdout_fd)
        set_nonblocking(child.stderr_fd)
        sel.register(self._control_fd, selectors.EVENT_READ, "control")
        sel.register(child.stdout_fd, selectors.EVENT_READ, "stdout")
        sel.register(child.stderr_fd, selectors.EVENT_READ, "stderr")
        out_decoder = IncrementalDecoder()
        err_decoder = IncrementalDecoder()
        stderr_bytes = 0
        open_streams = {"stdout", "stderr"}
        # Once the leader has exited we stop waiting for stream EOF: a surviving
        # descendant may still hold the inherited pipe open (that is exactly the
        # "exiting leader with a surviving writer" case). We drain whatever is
        # immediately available, then let finalize_normal clean up descendants
        # with deadlines. This also avoids a pipe deadlock on a slow descendant.
        leader_exited = False
        try:
            while True:
                self._writer.flush()
                if deadline is not None and time.monotonic() >= deadline:
                    raise ProtocolError(f"{stage} exceeded its {timeout:g}-second deadline")
                for key, _ in sel.select(timeout=0.1):
                    tag = key.data
                    if tag == "control":
                        self._read_control()
                    elif tag == "stdout":
                        data = child.read_stdout(CHILD_READ_CHUNK)
                        if not data:
                            open_streams.discard("stdout")
                            try:
                                sel.unregister(child.stdout_fd)
                            except KeyError:
                                pass
                        else:
                            self._output(stage, "stdout", out_decoder.decode(data))
                    elif tag == "stderr":
                        data = child.read_stderr(CHILD_READ_CHUNK)
                        if not data:
                            open_streams.discard("stderr")
                            try:
                                sel.unregister(child.stderr_fd)
                            except KeyError:
                                pass
                        else:
                            stderr_bytes += len(data)
                            self._output(stage, "stderr", err_decoder.decode(data))

                # Completion is driven by the LEADER's exit, not by stream EOF.
                if not leader_exited:
                    observed = child.wait_exit_nowait()
                    if observed is not None and (observed[0] is not None or observed[1] is not None):
                        leader_exited = True
                if not leader_exited and window_startup is not None and not window_startup.ready:
                    if window_startup.poll(child.pid):
                        self._writer.runtime_ready()
                    elif window_startup.timed_out:
                        return child.cleanup(cancelled=False)
                if leader_exited:
                    # Both pipes already at EOF: nothing more will arrive. Done.
                    if not open_streams:
                        break
                    # Otherwise a descendant still holds a pipe. Give one more
                    # non-blocking drain pass, then stop waiting and let
                    # finalize_normal terminate the surviving descendants.
                    drained_any = False
                    for fd, tag in ((child.stdout_fd, "stdout"), (child.stderr_fd, "stderr")):
                        if tag not in open_streams:
                            continue
                        try:
                            data = read_pipe(fd, CHILD_READ_CHUNK)
                        except (BlockingIOError, InterruptedError):
                            continue
                        except OSError:
                            data = b""
                        if not data:
                            open_streams.discard(tag)
                            continue
                        drained_any = True
                        decoder = out_decoder if tag == "stdout" else err_decoder
                        self._output(stage, tag, decoder.decode(data))
                    if not drained_any:
                        break
        finally:
            sel.close()
        return child.finalize_normal()


# --------------------------------------------------------------------------- #
# Operation driver
# --------------------------------------------------------------------------- #
@dataclass
class OperationResult:
    outcome: str          # success/failed/cancelled
    stage: str
    code: str
    message: str
    cleanup_confirmed: bool = True
    exit_code: Optional[int] = None
    signal: Optional[int] = None


class Operation:
    """Runs one configure/build/build_run operation under a Supervisor."""

    def __init__(self, context: ToolContext, writer: ProtocolWriter, job: str,
                 operation: str, project_path: Path, expected_sha256: str,
                 control_fd: int, options: dict | None = None) -> None:
        self._options = options or {}
        self._context = context
        self._writer = writer
        self._job = job
        self._operation = operation
        self._project_path = project_path
        self._expected = expected_sha256
        self._supervisor = Supervisor(job, writer, control_fd, lambda _m: None)
        self._stage = "configuring"

    def latch_cancel(self) -> None:
        self._supervisor.latch_cancel()

    def _check_cancel(self) -> None:
        self._writer.flush()
        self._supervisor._read_control()
        if self._supervisor.cancel_latched:
            raise Cancelled()

    def _load_clean_descriptor(self) -> editor_project.Descriptor:
        import hashlib

        try:
            data = self._project_path.read_bytes()
        except OSError as exc:
            raise editor_project.ProjectError("InvalidProject", f"cannot read descriptor: {exc}") from exc
        digest = hashlib.sha256(data).hexdigest()
        if self._expected and digest != self._expected:
            raise editor_project.ProjectError(
                "Conflict", "descriptor digest does not match the expected clean snapshot")
        # Revalidate all fields before executing any tool.
        return parse_descriptor_bytes(data)

    def _run_stage(self, stage: str, argv: list[str], cwd: Path, env: dict[str, str],
                   code_on_fail: str, *, timeout: Optional[float] = None) -> None:
        self._stage = stage
        self._writer.phase(stage)
        self._writer.command(stage, argv, str(cwd))
        self._check_cancel()
        child = OwnedProcess(argv, str(cwd), env)
        report = self._supervisor.run_command(stage, child, timeout=timeout)
        if not report.confirmed:
            raise _CleanupUnknown(stage, report)
        if report.exit_code not in (0, None) or report.signal is not None:
            raise _StageFailed(stage, code_on_fail, report)

    def execute(self) -> OperationResult:
        try:
            if self._operation == "project_create":
                return self._execute_setup(None)
            descriptor = self._load_clean_descriptor()
            if self._operation == "project_migrate":
                return self._execute_migration(descriptor)
            if self._operation == "play_world":
                return self._play_world(descriptor)
            if self._operation in ("project_check", "project_setup"):
                return self._execute_setup(descriptor)
            if self._operation in ("release_init", "package"):
                return self._execute_release(descriptor)
            if self._operation == "project_platforms":
                return self._execute_platforms()
            if self._operation == "project_ci_pin":
                return self._execute_ci_pin()
            if self._operation == "build_debug":
                if platform.system() == "Darwin" or descriptor.preset.startswith("macos-"):
                    raise editor_project.ProjectError("MissingDebugger", "RAD debugging is available for Linux x64 only")
                return self._execute_debug(descriptor)
            plan = build_plan(self._context, descriptor, self._project_path.parent,
                              descriptor_path=self._project_path)
            from ludus_tools.cmake_setup import validate_project_presets

            try:
                validate_project_presets(plan.cmake[0], plan.source_dir, plan.env, descriptor.preset)
            except ValueError as exc:
                raise editor_project.ProjectError("InvalidProject", str(exc)) from exc

            if self._operation == "inspect_setup":
                from ludus_tools.cmake_setup import inspect_project_setup

                compiler = plan.compiler
                if compiler is None:
                    pinned = self._context.engine.pinned_llvm_tool(self._context.tooling_root, "clang++")
                    compiler = shutil.which(pinned, path=plan.env.get("PATH"))
                sdk_prefix = str(plan.resolution.prefix) if plan.resolution is not None else None
                try:
                    inspect_project_setup(
                        plan.cmake[0], str(self._context.engine.ninja(self._context.tooling_root)),
                        plan.source_dir, plan.build_dir, plan.env, descriptor.preset,
                        compiler=str(compiler) if compiler is not None else None,
                        sdk_prefix=sdk_prefix,
                    )
                except ValueError as exc:
                    raise editor_project.ProjectError("InvalidProject", str(exc)) from exc
                return OperationResult("success", "configuring", "Ok", "CMake project setup is ready")

            # Acquire the cooperative per-build-tree lock for the WHOLE operation,
            # including runtime ownership. A second editor instance on the same
            # tree gets Busy here rather than racing configure/build/run.
            with BuildTreeLock(plan.build_dir):
                return self._execute_locked(descriptor, plan)
        except BuildTreeBusy as exc:
            return OperationResult("failed", self._stage, "Busy", str(exc))
        except Cancelled as exc:
            confirmed = exc.report.confirmed if exc.report is not None else True
            code = "Cancelled" if confirmed else "CleanupUnknown"
            outcome = "cancelled" if confirmed else "failed"
            exit_code = exc.report.exit_code if exc.report else None
            sig = exc.report.signal if exc.report else None
            return OperationResult(outcome, self._stage, code, "operation cancelled",
                                   cleanup_confirmed=confirmed, exit_code=exit_code, signal=sig)
        except _CleanupUnknown as exc:
            return OperationResult("failed", exc.stage, "CleanupUnknown", "cleanup could not be confirmed",
                                   cleanup_confirmed=False,
                                   exit_code=exc.report.exit_code, signal=exc.report.signal)
        except _StageFailed as exc:
            return OperationResult("failed", exc.stage, exc.code, exc.message,
                                   exit_code=exc.exit_code, signal=exc.signal)
        except (OSError, subprocess.CalledProcessError) as exc:
            return OperationResult("failed", self._stage, "ReleaseFailed" if self._operation in ("release_init", "package") else "SpawnFailed", str(exc))
        except ToolingError as exc:
            if exc.code == RELEASE_ENGINE_MISSING:
                # The Editor offers to prepare the engine and package again with prepare_engine.
                return OperationResult("failed", self._stage, exc.code, exc.message)
            code = "ReleaseFailed" if self._operation in ("release_init", "package") else exc.code if exc.code in ("MissingTools", "BootstrapStale", "MissingDebugger", "ArtifactInvalid", "ConfigureFailed", "BuildFailed", "Busy", "Conflict") else "InvalidProject"
            return OperationResult("failed", self._stage, code, f"{exc.code}: {exc.message}")
        except editor_project.ProjectError as exc:
            return OperationResult("failed", self._stage, exc.code, exc.message)
        except self._context.engine.EngineError as exc:
            return OperationResult("failed", self._stage, "ReplyInvalid", str(exc))

    def _execute_debug(self, descriptor) -> OperationResult:
        import rad_debugger as rad
        import editor_debugger
        root = self._context.tooling_root
        engine = self._context.engine
        self._writer.phase("configuring")
        self._check_release_cancel()
        try:
            rad.require_host(engine)
            if descriptor.preset not in rad.DEBUG_PRESETS:
                raise engine.EngineError("Debugging requires a native Debug or Development preset")
            rad.validate_arguments(launch_arguments(self._project_path.parent, descriptor.run_args), engine)
        except (engine.EngineError, ValueError) as exc:
            raise _StageFailed(self._stage, "InvalidProject", None, str(exc)) from exc
        if not os.environ.get("DISPLAY"):
            raise _StageFailed(self._stage, "MissingTools", None, "RAD needs an X11/XWayland display")
        preference = self._project_path.parent / ".ludus/debugger.json"
        if self._options.get("setup_debugger"):
            self._run_stage("configuring", [str(root / "scripts/setup-rad-debugger"), "--no-system-install"],
                            root, engine.tool_env(root), "DebuggerFailed")
        binary = editor_debugger.resolve_debugger(root, preference, engine,
                   override=self._options.get("debugger") or None,
                   managed=self._options.get("setup_debugger", False))
        self._check_release_cancel()
        plan = build_plan(self._context, descriptor, self._project_path.parent,
                          descriptor_path=self._project_path)
        from ludus_tools.cmake_setup import validate_project_presets
        try:
            validate_project_presets(plan.cmake[0], plan.source_dir, plan.env, descriptor.preset)
        except ValueError as exc:
            raise editor_project.ProjectError("InvalidProject", str(exc)) from exc
        if not plan.run_cwd.is_dir():
            raise _StageFailed(self._stage, "InvalidProject", None, "Game working directory does not exist")
        # The same build-tree and RAD session locks cover configure, build and
        # the complete session. CLI and Editor launches cannot race each other.
        target_session = plan.source_dir / "out/debug/rad" / descriptor.preset / descriptor.target
        try:
            with BuildTreeLock(plan.build_dir), rad.debug_session(root, binary, descriptor.preset,
                    descriptor.target, engine, target_session=target_session) as session:
                if self._options.get("debugger") or self._options.get("setup_debugger"):
                    editor_debugger.save_preference(preference, binary,
                        managed=bool(self._options.get("setup_debugger")))
                self._debug_session = session
                return self._execute_locked(descriptor, plan)
        except rad.SessionBusy as exc:
            raise _StageFailed(self._stage, "Busy", None, str(exc)) from exc

    def _launch_debugger(self, plan: Plan, artifact: Path) -> OperationResult:
        import editor_debugger
        editor_debugger.validate_symbols(artifact)
        self._stage = "launching"
        self._writer.phase(self._stage)
        session = self._debug_session
        try:
            arguments = launch_arguments(self._project_path.parent, plan.descriptor.run_args)
        except ValueError as error:
            raise _StageFailed(self._stage, "InvalidProject", None, str(error)) from error
        argv = session.prepare_launch(artifact, plan.run_cwd, arguments)
        provider = "managed " + session.managed_pin["version"] if session.managed_pin else "external (unverified)"
        self._writer.output(self._stage, "stdout",
            f"RAD: {session.binary} ({provider})\nSession: {session.directory}\n"
            "Set breakpoints and Run/Step in RAD. The Editor does not observe game pause/run state.\n"
            "Use Stop to end this session and its game. Do not Save To Project for the temporary target.\n")
        self._writer.command(self._stage, argv, str(plan.run_cwd))
        self._check_release_cancel()
        child = OwnedProcess(argv, str(plan.run_cwd), plan.env)
        self._stage = "debugging"
        self._writer.debugger_started(child.pid, str(session.binary), str(artifact))
        report = self._supervisor.run_command(self._stage, child)
        if not report.confirmed:
            raise _CleanupUnknown(self._stage, report)
        if report.exit_code not in (0, None) or report.signal is not None:
            raise _StageFailed(self._stage, "DebuggerFailed", report, "RAD session exited abnormally")
        return OperationResult("success", self._stage, "Ok", "RAD session closed; game outcome is not observed",
                               exit_code=report.exit_code)

    def _check_release_cancel(self) -> None:
        self._supervisor._read_control()
        self._check_cancel()

    def _run_setup_command(self, argv, *, cwd, env):
        """Run one engine or project setup command and return its captured output."""
        capture = "--version" in argv or any(arg.startswith("--list-presets=") for arg in argv)
        self._supervisor.capture_stdout = capture
        self._supervisor.captured_stdout = ""
        try:
            self._check_release_cancel()
            preparing = len(argv) > 1 and Path(argv[1]).name in ("shader-probe", "bootstrap-spirv-cross")
            if preparing:
                self._writer.output("building", "stdout", "Preparing rendering tools…\n")
            building = (preparing or "--build" in argv or "--install" in argv or
                        Path(argv[0]).name == "build" or "ctest" in Path(argv[0]).name)
            self._run_stage("building" if building else "configuring", list(argv), cwd, env,
                            "BuildFailed" if building else "ConfigureFailed")
            return self._supervisor.captured_stdout
        finally:
            self._supervisor.capture_stdout = False

    def _execute_migration(self, descriptor) -> OperationResult:
        from ludus_tools.create import DESCRIPTOR_NAME, migrate_v1_to_v2
        from ludus_tools.creation_engine import checkout_engine_version
        from ludus_tools.native import default_profile

        self._writer.phase(self._stage)
        if self._project_path.name != DESCRIPTOR_NAME or self._project_path.is_symlink():
            raise ToolingError("InvalidProject", f"Open the original {DESCRIPTOR_NAME} to update this project.")
        version = checkout_engine_version(self._context.tooling_root)
        # Version 1 only knew Linux preset names. Keep the build flavor on the current host.
        preset = default_profile().rsplit("-", 1)[0] + "-" + descriptor.preset.rsplit("-", 1)[1]
        self._check_cancel()
        migrate_v1_to_v2(self._project_path.parent, engine_version=version, preset=preset,
                         expected_sha256=self._expected)
        return OperationResult("success", self._stage, "Ok",
                               "Updated to version 2. Choose Project > Repair Project Setup to build and test.")

    def _execute_setup(self, descriptor) -> OperationResult:
        from ludus_tools.project_setup import check_project, repair_project, supported_project, select_repair_sdk
        from ludus_tools.create import create_project
        from ludus_tools.sdkstore import SdkStore
        store = SdkStore()
        self._stage = "configuring"
        self._writer.phase(self._stage)
        self._check_release_cancel()
        if descriptor is not None:
            supported_project(self._project_path)
        elif self._project_path.exists():
            raise ToolingError("DestinationExists", "New Project destination already exists")
        ci, tools_ref = None, None
        is_engine_moved = False
        platforms = self._options.get("platforms") or None
        if self._operation == "project_create" and self._options.get("github_ci", False) is True:
            # Refuse a nested destination or a platform without a hosted toolchain before any
            # engine preparation. The workflow installs host tools from this trusted checkout's commit.
            from ludus_tools.ci_setup import tooling_checkout_ref, validate_creation_ci
            ci, tools_ref = "github", tooling_checkout_ref(self._context.tooling_root)
            validate_creation_ci(self._project_path, ci, tools_ref, platforms)
        runner = self._run_setup_command
        options = dict(tooling_root=self._context.tooling_root, runner=runner, cancel_check=self._check_release_cancel,
                       store=store)
        if descriptor is not None and self._operation == "project_check":
            from ludus_tools.engine_pin import diagnose_engine_pin
            pin = diagnose_engine_pin(self._project_path, tooling_root=self._context.tooling_root, store=store)
            if pin is not None:
                self._writer.engine_pin(pin.to_json())
        if self._operation == "project_check":
            message = check_project(self._project_path, **options)
        else:
            sdk = Path(self._options["sdk"]) if self._options["sdk"] else None
            web = Path(self._options["web_sdk"]) if self._options["web_sdk"] else None
            options["disable_web"] = self._options.get("disable_web", False)
            if self._options.get("prepare_engine"):
                root = self._context.tooling_root
                from ludus_tools.native import default_profile
                profile = descriptor.preset if descriptor else default_profile()
                env = engine_setup_environment(root, self._context.engine)
                self._run_stage("configuring", [str(root / "scripts/init"), profile, "--preset-only", "--cli", "--no-system-install"], root, env, "ConfigureFailed")
                from ludus_tools.shader_tools import preparation_steps
                required = {"compiler", "spirv_cross"} if profile.startswith("macos-") else (
                    {"compiler", "validator"} if descriptor and "GraphicsRhi" in descriptor.engine.components else set())
                for _, command in preparation_steps(root, required):
                    self._check_release_cancel()
                    self._run_stage("building", command, root, env, "BuildFailed")
                self._run_stage("building", [str(root / "scripts/build"), profile], root, env, "BuildFailed")
                install = sdk or root / "out/install" / profile
                self._run_stage("building", [str(self._context.engine.cmake(root)), "--install", str(root / "out/build" / profile), "--prefix", str(install)], root, env, "BuildFailed")
                self._run_stage("building", [str(self._context.engine.venv_python(root)), str(root / "scripts/python/engine.py"),
                                            "bundle-sdk-dependencies", profile, "--prefix", str(install)], root, env, "BuildFailed")
                if sdk is None:
                    # The project records a shared store entry, never this checkout's out/install,
                    # so deleting or cleaning the checkout cannot remove the project's engine.
                    from ludus_tools.creation_engine import publish_tooling_sdk
                    self._check_release_cancel()
                    sdk = publish_tooling_sdk(root, install, store)
                    self._writer.output(self._stage, "stdout", f"Published this editor's engine to the shared SDK store: {sdk}\n")
                else:
                    sdk = install
            if self._operation == "project_create":
                from ludus_tools.creation_engine import select_creation_sdk, prepare_creation_sdk
                root = self._context.tooling_root
                sdk = select_creation_sdk(root, explicit=sdk, store=store,
                    prepare=lambda prefix: prepare_creation_sdk(root, prefix, runner=runner,
                                                               environ=engine_setup_environment(root, self._context.engine),
                                                               cancel_check=self._check_release_cancel))
                self._writer.output(self._stage, "stdout", f"Selected Development engine: {sdk}\n")
                created = create_project(
                    self._project_path, name=self._options["name"], template_id=self._options.get("template", "minimal"),
                    engine_version="", local_sdk_prefix=sdk, cancel_check=self._check_release_cancel,
                    verify_staged=lambda staged: repair_project(staged, sdk=sdk, web_sdk=web, **options),
                    ci=ci, tools_ref=tools_ref, platforms=platforms, store=store)
                message = "Project created and verified; ready to open"
                if created.engine_warning:
                    message += "\n" + created.engine_warning
                if ci is not None:
                    message += "\nAdded .github/workflows/ci.yml; push the project to its own GitHub repository to run it"
            else:
                from ludus_tools.engine_pin import are_revisions_equal, diagnose_engine_pin
                before = diagnose_engine_pin(self._project_path, tooling_root=self._context.tooling_root,
                                             store=store)
                previous_engine = before.pinned_revision if before is not None else ""
                if sdk is None:
                    from ludus_tools.creation_engine import prepare_creation_sdk
                    root = self._context.tooling_root
                    sdk = select_repair_sdk(self._project_path, tooling_root=root, store=store,
                        report=lambda text: self._writer.output(self._stage, "stdout", text + "\n"),
                        prepare=lambda prefix: prepare_creation_sdk(root, prefix, runner=runner,
                            environ=engine_setup_environment(root, self._context.engine),
                            cancel_check=self._check_release_cancel, profile=descriptor.preset))
                    if sdk is not None:
                        self._writer.output(self._stage, "stdout", f"Selected engine: {sdk}\n")
                try:
                    message = repair_project(self._project_path, sdk=sdk, web_sdk=web, **options)
                except _StageFailed as failure:
                    # A project that checks its engine against the CI pin cannot configure with the
                    # engine repair selected until the pin moves too: name the cause and offer the move.
                    if failure.code == "ConfigureFailed" and sdk is not None:
                        plan = self._offer_ci_pin(sdk, is_after_failed_verification=True)
                        if plan is not None:
                            failure.message = (f"configuring failed: the project checks its engine against the CI "
                                               f"pin {plan.previous[:8]}, and repair selected this editor's engine "
                                               f"{plan.tools_ref[:8]}. Move CI to this engine to continue")
                    raise
                is_engine_moved = sdk is not None and (
                    self._options.get("prepare_engine") or not are_revisions_equal(previous_engine, self._engine_revision(sdk)))
        self._writer.output(self._stage, "stdout", message + "\n")
        if self._operation in ("project_check", "project_setup"):
            self._writer.setup_details(message)
        if self._operation == "project_setup" and is_engine_moved:
            self._offer_ci_pin(sdk)
        return OperationResult("success", self._stage, "Ok", message.split("\n", 1)[0])

    @staticmethod
    def _engine_revision(sdk: Optional[Path]) -> str:
        """Return the source revision an engine install was built from, or "" when unknown."""
        from ludus_tools.identity import load_prefix_manifest
        if sdk is None:
            return ""
        try:
            return load_prefix_manifest(Path(sdk)).source_revision
        except (ToolingError, OSError):
            return ""

    def _offer_ci_pin(self, sdk: Optional[Path] = None, *, is_after_failed_verification: bool = False):
        """Offer to move the project's CI to the engine just selected; the Editor asks the user first.

        Offered only when the selected engine is this editor's (``sdk`` None means the caller built it
        from this checkout). After a failed project configure, offered only when the project checks
        its engine against the pin (``ci_pin.checks_engine_pin``): that check is the failure's cause.
        Returns the offered plan, or None.
        """
        from ludus_tools.ci_pin import checks_engine_pin, offer_ci_pin
        from ludus_tools.ci_setup import tooling_checkout_ref
        from ludus_tools.engine_pin import are_revisions_equal
        try:
            tools_ref = tooling_checkout_ref(self._context.tooling_root)
        except ToolingError:
            return None  # No commit to pin; the engine itself is selected and verified.
        if sdk is not None and not are_revisions_equal(self._engine_revision(sdk), tools_ref):
            return None  # Another engine was kept; CI follows only this editor's engine.
        project_dir = self._project_path.parent
        plan = offer_ci_pin(project_dir, tools_ref)
        if plan is None:
            return None
        if is_after_failed_verification and (not plan.previous or not checks_engine_pin(project_dir, plan.previous)):
            return None
        self._writer.ci_pin_offer(plan.to_json(), plan.describe(), is_after_failed_verification)
        return plan

    def _execute_ci_pin(self) -> OperationResult:
        """Move the CI pin to this editor's engine revision, as the user confirmed in the Editor."""
        from ludus_tools.ci_pin import pin_ci
        from ludus_tools.ci_setup import tooling_checkout_ref
        self._writer.phase(self._stage)
        self._check_cancel()
        tools_ref = self._options["tools_ref"]
        current = tooling_checkout_ref(self._context.tooling_root)
        if current != tools_ref:
            raise ToolingError("Conflict", f"this editor's checkout moved from {tools_ref[:8]} to {current[:8]} "
                                           f"after the offer; nothing was changed. Use this editor's engine again "
                                           f"to move the engine and CI together")
        change = pin_ci(self._project_path.parent, tools_ref, refresh=self._options["refresh"],
                        expected_files=list(self._options["files"]))
        summary = change.summary()
        self._writer.output(self._stage, "stdout", summary + "\n")
        self._writer.setup_details(summary)
        return OperationResult("success", self._stage, "Ok", summary.split("\n", 1)[0])

    def _execute_platforms(self) -> OperationResult:
        """Record the requested target platforms and regenerate a still-generated CI workflow."""
        from ludus_tools.project_platforms import set_platforms
        self._writer.phase(self._stage)
        self._check_cancel()
        # execute() has already checked the descriptor against the Editor's saved digest.
        change = set_platforms(self._project_path, self._options["platforms"])
        summary = change.summary()
        self._writer.output(self._stage, "stdout", summary + "\n")
        # The whole summary, including any hand edits for an edited workflow, for the Editor to show.
        details = summary
        if len(details.encode("utf-8")) > MAX_SETUP_DETAILS_BYTES:
            details = (summary.split("\n- Add this job", 1)[0]
                       + "\nThe jobs to add are too long to show here; copy them from the Output panel.")
        self._writer.setup_details(details)
        return OperationResult("success", self._stage, "Ok", summary.split("\n", 1)[0])

    def _execute_release(self, descriptor) -> OperationResult:
        from ludus_tools.release_setup import setup_release
        from ludus_tools.release import package_project
        from ludus_tools.sdkstore import SdkStore
        if descriptor.version != 2 or descriptor.provider != "cmake":
            raise editor_project.ProjectError("InvalidProject", "release actions require a saved version-2 CMake project")
        self._stage = "configuring"
        self._writer.phase(self._stage)
        self._check_release_cancel()
        if self._operation == "release_init":
            env = {k: v for k, v in os.environ.items() if k != "BUTLER_API_KEY"}
            ref = subprocess.run(["git", "-C", str(self._context.tooling_root), "rev-parse", "HEAD"],
                                 env=env, capture_output=True, text=True, check=True).stdout.strip()
            files = setup_release(self._project_path, platform=self._options["platform"],
                                  itch_target=self._options["itch_target"] or None, tools_ref=ref,
                                  expected_descriptor_digest=self._expected, cancel_check=self._check_release_cancel)
            self._writer.output(self._stage, "stdout", "Saved release files: " + ", ".join(files) + "\n")
            return OperationResult("success", self._stage, "Ok", "release setup saved; review and commit generated files")
        count = 0
        def runner(argv, *, cwd, env):
            nonlocal count
            # Configure/build/install share the existing supervised process-group
            # ownership, bounded output and parent-loss cancellation mechanism.
            stage = "configuring" if count == 0 else "building"
            count += 1
            self._check_release_cancel()
            self._run_stage(stage, list(argv), cwd, env, "BuildFailed")
            return 0
        # Use trusted managed tools for the shared backend's CMake/compiler lookup.
        original_env = os.environ.copy()
        try:
            os.environ.update(self._context.engine.tool_env(self._context.tooling_root))
            os.environ.pop("BUTLER_API_KEY", None)
            package = package_project(self._project_path, profile=self._options["profile"],
                                      version=self._options["version"], store=SdkStore(),
                                      sdk=Path(self._options["sdk"]) if self._options["sdk"] else None,
                                      editor=self._context.editor_executable,
                                      select_engine=self._select_release_engine,
                                      run_command=runner, cancel_check=self._check_release_cancel)
        finally:
            os.environ.clear()
            os.environ.update(original_env)
        self._writer.output(self._stage, "stdout", f"Package: {package}\nSHA256: {package.name}\n")
        return OperationResult("success", self._stage, "Ok", "release package verified; directory shown in Output")

    def _select_release_engine(self, profile: str, needs_world_player: bool) -> None:
        """Give a project without a Release engine this editor's, building it only after the user agreed."""
        from ludus_tools.creation_engine import prepare_creation_sdk
        from ludus_tools.project_setup import record_engine_selection, select_release_sdk
        from ludus_tools.sdkstore import SdkStore
        root, store = self._context.tooling_root, SdkStore()
        prepare = None
        if self._options.get("prepare_engine", False) is True:
            prepare = lambda prefix: prepare_creation_sdk(
                root, prefix, runner=self._run_setup_command, profile=profile,
                environ=engine_setup_environment(root, self._context.engine),
                cancel_check=self._check_release_cancel)
        prefix = select_release_sdk(self._project_path, profile=profile, needs_world_player=needs_world_player,
                                    tooling_root=root, store=store, prepare=prepare)
        if prefix is not None:
            self._check_release_cancel()
            record_engine_selection(self._project_path, prefix, profile=profile, store=store)
            self._writer.output(self._stage, "stdout", f"Selected Release engine: {prefix}\n")

    def _configure_project(self, plan: Plan) -> None:
        argv = configure_argv(plan)
        self._run_stage("configuring", argv, plan.source_dir, plan.env, "ConfigureFailed")
        if plan.inputs:
            plan.inputs.configured(fresh="--fresh" in argv)

    def _execute_locked(self, descriptor: editor_project.Descriptor, plan: Plan) -> OperationResult:
        """Run the operation while holding the per-build-tree lock."""
        if self._operation == "cook_scripts":
            from ludus_tools.behavior_workspace import arguments
            try:
                sdk = plan.resolution.prefix if plan.resolution is not None else self._context.tooling_root/"out/install"/descriptor.preset
                argv = arguments(self._project_path.parent, plan.build_dir, sdk)
            except (ValueError, OSError) as error:
                raise _StageFailed("building", "InvalidProject", None, str(error)) from error
            self._run_stage("building", [sys.executable, str(sdk/"share/Ludus/behavior/behavior_cook.py"), *argv],
                            plan.source_dir, plan.env, "BuildFailed", timeout=60)
            if plan.resolution is not None:
                from ludus_tools.resolve import assert_stamp_unchanged
                assert_stamp_unchanged(plan.build_dir, plan.resolution)
            return OperationResult("success", "building", "Ok", "Scripts cooked; build/reload to activate this candidate")
        # Named codemodel query before configure; the reply is read after a
        # successful configure.
        self._context.cmake_targets.query_codemodel(plan.build_dir, FILE_API_CLIENT)
        self._check_cancel()
        self._configure_project(plan)
        # Discover executable targets; verify source/build identity.
        self._context.cmake_targets.verify_identity(plan.build_dir, plan.source_dir,
                                                    self._context.engine, client=FILE_API_CLIENT)
        names = self._context.cmake_targets.list_executable_targets(
            plan.build_dir, self._context.engine, client=FILE_API_CLIENT)
        self._writer.targets(names, descriptor.preset)

        if self._operation == "configure":
            return OperationResult("success", "configuring", "Ok", "configure complete")

        # Resolve the selected executable target before building it.
        self._resolve_executable(plan)
        self._check_cancel()
        if plan.inputs:
            plan.inputs.verify()
        self._run_stage("building", build_argv(plan), plan.source_dir, plan.env, "BuildFailed")
        if plan.inputs:
            plan.inputs.built()

        # CMake may regenerate during build: reread the current codemodel and
        # re-resolve the artifact before Run.
        self._context.cmake_targets.verify_identity(plan.build_dir, plan.source_dir,
                                                    self._context.engine, client=FILE_API_CLIENT)
        artifact = self._resolve_executable(plan)
        if not (artifact.is_file() and os.access(artifact, os.X_OK)):
            raise _StageFailed("building", "ArtifactInvalid", None,
                               message=f"built artifact is missing or not executable: {artifact}")

        if self._operation == "build":
            return OperationResult("success", "building", "Ok", "build complete")

        if plan.inputs:
            plan.inputs.verify()
        # Cancellation wins if accepted before runtime spawn.
        self._check_cancel()
        if self._operation == "build_debug":
            return self._launch_debugger(plan, artifact)
        return self._launch_runtime(plan, artifact)

    def _resolve_executable(self, plan: Plan) -> Path:
        try:
            return self._context.cmake_targets.target_executable(
                plan.build_dir, plan.descriptor.target, self._context.engine, client=FILE_API_CLIENT)
        except self._context.engine.EngineError as exc:
            raise _StageFailed(self._stage, "TargetInvalid", None, message=str(exc)) from exc

    def _play_world(self, descriptor: editor_project.Descriptor) -> OperationResult:
        import tempfile

        editor = self._context.editor_executable
        player = self._context.builtin_player
        if (platform.system() != "Darwin" or editor is None or player is None
                or not all(path.is_absolute() and path.is_file() and os.access(path, os.X_OK)
                           for path in (editor, player))):
            raise _StageFailed("launching", "SpawnFailed", None,
                               message="Install an Editor build with the macOS Metal first-person player.")
        root = (self._project_path.parent / descriptor.source_dir).resolve()
        env = os.environ.copy()
        env.pop(HOSTED_WINDOW_VARIABLE, None)
        env.pop(HOSTED_CAPTURE_VARIABLE, None)
        world = self._options["world"]
        spawn = self._options["spawn"]
        world_draft = self._options.get("world_draft")
        snapshot_output = self._options.get("snapshot_output")
        reuse_snapshot = self._options.get("reuse_snapshot", False)
        prepare_only = self._options.get("prepare_only", False)
        with tempfile.TemporaryDirectory(prefix="ludus-play-") as directory:
            snapshot = snapshot_output if snapshot_output else str(Path(directory) / "world.luplay")
            launch_sidecar = Path(snapshot_output + ".launch.json") if snapshot_output else None
            player_arguments = [snapshot, spawn]
            if reuse_snapshot:
                snapshot_path = Path(snapshot)
                if snapshot_path.is_symlink() or not snapshot_path.is_file():
                    raise _StageFailed("configuring", "RuntimeFailed", None,
                                       message="The accepted Play snapshot is no longer available. Stop Play and try again.")
                extra_arguments: list[str] = []
                if launch_sidecar is not None and launch_sidecar.is_file() and not launch_sidecar.is_symlink():
                    try:
                        saved = json.loads(launch_sidecar.read_text(encoding="utf-8"))
                    except (OSError, ValueError) as error:
                        raise _StageFailed("configuring", "RuntimeFailed", None,
                                           message="The accepted Play launch settings could not be read.") from error
                    raw_args = saved.get("extra_args")
                    if (isinstance(raw_args, list) and all(isinstance(item, str)
                            and not any(ord(c) < 32 for c in item) for item in raw_args)):
                        extra_arguments = raw_args
                else:
                    try:
                        with snapshot_path.open("rb") as handle:
                            header = json.loads(handle.readline(MAX_PLAYABLE_MANIFEST_BYTES + 1))
                        if header.get("behaviorPackage") is not None:
                            extra_arguments.append("--project-behavior")
                    except (OSError, ValueError):
                        pass
                player_arguments += extra_arguments
            else:
                self._stage = "configuring"
                self._writer.phase(self._stage)
                prepare = [str(editor), "--prepare-world", str(root), world, "raster", snapshot]
                extra_arguments = []
                draft_path = None
                if world_draft:
                    draft_path = Path(world_draft)
                    if draft_path.is_symlink() or not draft_path.is_file():
                        raise _StageFailed("configuring", "RuntimeFailed", None,
                                           message="The applied World draft could not be read. Try Play again.")
                from ludus_tools.behavior_workspace import arguments, cooked_package, has_world_bindings, load
                if ((self._project_path.parent / "ludus.scripts.json").is_file()
                        and has_world_bindings(root, world, world_file=draft_path)):
                    project = self._project_path.parent
                    try:
                        if descriptor.version == 2 and descriptor.provider == "cmake":
                            from ludus_tools.operations import resolve_project
                            from ludus_tools.sdkstore import SdkStore, default_store_root

                            resolved = resolve_project(self._project_path, store=SdkStore(default_store_root()),
                                                       enforce_host_toolchain=False)
                            sdk = resolved.resolution.prefix
                        else:
                            sdk = self._context.tooling_root / "out" / "install" / descriptor.preset
                        cook_root = Path(directory)
                        cook_name = load(project)["name"]
                        argv = arguments(project, cook_root, sdk)
                        self._run_stage("configuring", [sys.executable, str(sdk / "share/Ludus/behavior/behavior_cook.py"), *argv],
                                        root, env, "BuildFailed", timeout=60)
                        prepare.append(str(cooked_package(cook_root / cook_name)))
                        extra_arguments.append("--project-behavior")
                    except (ValueError, OSError) as error:
                        raise _StageFailed("configuring", "InvalidProject", None, str(error)) from error
                if draft_path is not None:
                    prepare += ["--draft", str(draft_path)]
                self._writer.command(self._stage, prepare, str(root))
                self._check_cancel()
                report = self._supervisor.run_command(self._stage, OwnedProcess(prepare, str(root), env))
                if not report.confirmed:
                    raise _CleanupUnknown(self._stage, report)
                if report.exit_code != 0 or report.signal is not None:
                    raise _StageFailed(self._stage, "RuntimeFailed", report, message=(
                        f"Could not prepare {world}. See the preparation error in Output, repair the World and try Play again."))
                graph_arguments = self._bound_graph_arguments(root, world, env, player)
                if graph_arguments:
                    # Explain an unavailable choice before launch: the player admits it without a window or device.
                    self._run_graph_check(player, Path(directory), [snapshot, spawn, *graph_arguments], env, world)
                    extra_arguments += graph_arguments
                if launch_sidecar is not None:
                    try:
                        launch_sidecar.write_text(json.dumps({"extra_args": extra_arguments}), encoding="utf-8")
                    except OSError as error:
                        raise _StageFailed("configuring", "RuntimeFailed", None,
                                           message=f"Could not save the Play launch settings: {error.strerror or error}.") from error
                if prepare_only:
                    return OperationResult("success", "configuring", "Ok", "World snapshot prepared.",
                                           cleanup_confirmed=True)
                player_arguments += extra_arguments
            sky_control = self._options.get("sky_control")
            if sky_control:
                player_arguments += ["--sky-control", sky_control]
            capture = self._options.get("capture_next_frame")
            if capture:
                # The request follows the player's own arguments; Metal's capture layer must be on at launch.
                player_arguments += [CAPTURE_NEXT_FRAME_OPTION, capture]
                env[METAL_CAPTURE_VARIABLE] = "1"
            return self._run_runtime(player, Path(directory), player_arguments, env, is_builtin=True)

    @staticmethod
    def _paired_script_tools(player: Path) -> Path | None:
        """RS6: the Luau tools built with this player, in its SDK install or its build tree.

        The player admits render script bytecode only from its own compiler. Without a pair the cook
        uses the project's SDK, and the player reports a mismatch before it opens a window.
        """
        for directory in (player.parent.parent / "behavior", player.parent.parent.parent / "modules/runtime/behavior"):
            if (directory / "profile.json").is_file() and (directory / "bin").is_dir():
                return directory
        return None

    def _bound_graph_arguments(self, root: Path, world: str, env: dict[str, str], player: Path) -> list[str]:
        """WB5: the player arguments that draw the World with its bound render graph.

        A project without ludus.rendering.json keeps Engine Raster, as before bindings existed. Otherwise the
        World's effective default (or the request's explicit graph and configuration) is admitted by the
        project resolver; ludus.start.json's renderer field never overrides it. Engine Raster needs no cook.
        Another choice is cooked alone, for Metal, into the project's out/play cache, which reuses each root's
        graph build. The player then admits the cooked choice again against the table before drawing.
        RS6: the cook keeps Development render scripts; their reports appear over the viewport.
        """
        from ludus_tools import render_graph_bindings as bindings
        from ludus_tools.errors import ToolingError

        graph = self._options.get("graph")
        configuration = self._options.get("configuration")
        if not (root / bindings.FILE_NAME).is_file():
            if graph not in (None, bindings.RASTER):
                raise _StageFailed("configuring", "GraphUnavailable", None, message=(
                    f"This project has no {bindings.FILE_NAME}, so {world} plays with Engine Raster. Bind {graph} "
                    "to the World in World > Render Graphs, save Project Settings and Play again."))
            return []
        try:
            resolved = bindings.resolve(root, "world", world, graph=graph, configuration=configuration)
        except ToolingError as error:
            raise _StageFailed("configuring", "GraphUnavailable", None, message=(
                f"{world} cannot start with its bound render graph: {error.message} Open World > Render Graphs to "
                "repair the binding, or choose an allowed graph.")) from error
        self._writer.output("configuring", "stdout", (
            f"{world} plays with {resolved['graph']}#{resolved['configuration']} "
            f"({resolved['source']} binding).\n"))
        if resolved["graph"] == bindings.RASTER:
            return []
        output = self._project_path.parent / "out" / "play" / "bound-graphs"
        try:
            output.mkdir(parents=True, exist_ok=True)
        except OSError as error:
            raise _StageFailed("configuring", "InvalidProject", None, message=(
                f"Cannot create {output}: {error.strerror or error}. Free space or permissions, then Play again.")) from error
        python_root = self._context.tooling_root / "scripts" / "python"
        cook = [sys.executable, "-m", "ludus_tools", "--json", "render-graph", "cook-bindings", str(output),
                f"--project={root}", f"--world={world}", f"--graph={resolved['graph']}",
                f"--configuration={resolved['configuration']}", "--profile=metal",
                f"--tooling-root={self._context.tooling_root}"]
        script_tools = self._paired_script_tools(player)
        if script_tools is not None:
            cook.append(f"--script-tools={script_tools}")
        cook_env = {**env, "PYTHONPATH": os.pathsep.join(
            item for item in (str(python_root), env.get("PYTHONPATH", "")) if item)}
        self._supervisor.capture_stdout = True
        self._supervisor.captured_stdout = ""
        try:
            try:
                self._run_stage("configuring", cook, python_root, cook_env, "GraphUnavailable")
            except _StageFailed as error:
                raise _StageFailed("configuring", "GraphUnavailable", error.report, message=(
                    f"Could not cook {resolved['graph']}#{resolved['configuration']} for {world}. See the cook "
                    "error in Output, repair the graph or its binding, and Play again.")) from error
            result = _find_json_key(self._supervisor.captured_stdout, "bound_graphs")
        finally:
            self._supervisor.capture_stdout = False
        if not isinstance(result, dict) or not isinstance(result.get("package"), str):
            raise _StageFailed("configuring", "GraphUnavailable", None, message=(
                f"The graph cook for {world} returned no package. Play again; if it repeats, cook it with "
                "ludus render-graph cook-bindings to see the error."))
        binding = result.get("binding") or {}
        revision = binding.get("sha256") if binding.get("source") == "file" else "legacy"
        return ["--bound-graphs", result["package"], "--graph", resolved["graph"],
                "--configuration", resolved["configuration"], "--binding-revision", str(revision)]

    def _run_graph_check(self, player: Path, cwd: Path, arguments: list[str], env: dict[str, str],
                         world: str) -> None:
        argv = [str(player), *arguments, "--check-bound-graph"]
        try:
            self._run_stage("configuring", argv, cwd, env, "GraphUnavailable", timeout=60)
        except _StageFailed as error:
            raise _StageFailed("configuring", "GraphUnavailable", error.report, message=(
                f"The first-person player cannot draw {world} with its bound render graph. Output names the "
                "missing support. Choose another graph for this World in World > Render Graphs, repair the render "
                "script it names, or play once with Engine Raster if the World allows it.")) from error

    def _launch_runtime(self, plan: Plan, artifact: Path) -> OperationResult:
        try:
            arguments, recooked = prepare_editor_launch(
                self._project_path.parent, plan.descriptor.run_args, self._options.get("configuration_validator", ""))
            if recooked:
                self._writer.control({"type": "startup_recooked"})
        except ValueError as error:
            raise _StageFailed("launching", "InvalidProject", None, str(error)) from error
        return self._run_runtime(artifact, plan.run_cwd, arguments, plan.env)

    def _run_runtime(self, artifact: Path, cwd: Path, arguments: list[str], env: dict[str, str],
                     *, is_builtin: bool = False) -> OperationResult:
        self._stage = "launching"
        self._writer.phase("launching")
        run_argv = [str(artifact), *arguments]
        self._writer.command("launching", run_argv, str(cwd))
        if not cwd.is_dir():
            raise _StageFailed("launching", "SpawnFailed", None,
                               message=f"run working directory does not exist: {cwd}")
        self._check_cancel()
        runtime_env = env
        window_probe = None
        if self._options.get("wait_for_game_window"):
            try:
                window_probe = _make_game_window_probe()
            except (OSError, AttributeError, ValueError) as exc:
                raise _StageFailed("launching", "SpawnFailed", None,
                                   "Game window detection is unavailable. Reopen the Editor in a macOS desktop "
                                   "session and try Launch again.") from exc
        hosted_window = self._options.get("hosted_window")
        if hosted_window:
            # Play in the editor viewport: the game's window is the editor's viewport, and it
            # captures its own frames into the project's out/captures when the editor asks.
            runtime_env = {**env, HOSTED_WINDOW_VARIABLE: hosted_window}
            captures = self._project_path.parent / "out" / "captures"
            try:
                captures.mkdir(parents=True, exist_ok=True)
                runtime_env[HOSTED_CAPTURE_VARIABLE] = str(captures.resolve())
            except OSError:
                # The game still plays; its capture answers name the missing directory.
                pass
            if self._options.get("hosted_capture_layer") is True:
                runtime_env[METAL_CAPTURE_VARIABLE] = "1"
        try:
            child = OwnedProcess(run_argv, str(cwd), runtime_env)
        except OSError as exc:
            raise _StageFailed("launching", "SpawnFailed", None, message=str(exc)) from exc
        self._stage = "running"
        self._writer.phase("running")
        self._writer.runtime_started(child.pid, str(artifact), str(cwd), arguments)
        if is_builtin:
            self._supervisor.watch_ready(BUILTIN_PLAYER_READY_MARKER)
        window_startup = GameWindowStartup(window_probe) if window_probe is not None else None
        try:
            report = self._supervisor.run_command("running", child, window_startup=window_startup)
        except Cancelled as exc:
            # run_command already cleaned up the owned group with deadlines.
            report = exc.report if exc.report is not None else child.cleanup(cancelled=True)
            self._stage = "stopping"
            self._writer.phase("stopping")
            if not report.confirmed:
                return OperationResult("failed", "stopping", "CleanupUnknown",
                                       "cleanup could not be confirmed", cleanup_confirmed=False,
                                       exit_code=report.exit_code, signal=report.signal)
            return OperationResult("cancelled", "stopping", "Cancelled", "runtime stopped",
                                   cleanup_confirmed=True, exit_code=report.exit_code, signal=report.signal)
        if not report.confirmed:
            return OperationResult("failed", "running", "CleanupUnknown",
                                   "cleanup could not be confirmed", cleanup_confirmed=False,
                                   exit_code=report.exit_code, signal=report.signal)
        if window_startup is not None and (window_startup.timed_out or
                (not window_startup.ready and report.exit_code == 0 and report.signal is None)):
            detail = (f"was stopped after {GAME_WINDOW_STARTUP_SECONDS:g} seconds without opening a window"
                      if window_startup.timed_out else "exited before opening a window")
            return OperationResult("failed", "running", "GameWindowMissing",
                                   f"{artifact.name} {detail}. Choose the playable executable in Project Settings. "
                                   "For a windowless target, choose Build → Build and Run Without a Window.",
                                   exit_code=report.exit_code, signal=report.signal)
        if report.signal is not None:
            return OperationResult("failed", "running", "RuntimeSignaled",
                                   (f"The player stopped unexpectedly (signal {report.signal}). See Output and try Play again."
                                    if is_builtin else f"runtime terminated by signal {report.signal}"),
                                   exit_code=None, signal=report.signal)
        if report.exit_code not in (0, None):
            return OperationResult("failed", "running", "RuntimeFailed",
                                   ("The first-person player could not continue. Check its diagnostic in Output, "
                                    "repair the spawn or runtime content and try Play again."
                                    if is_builtin else f"runtime exited with code {report.exit_code}"),
                                   exit_code=report.exit_code)
        return OperationResult("success", "running", "Ok", "runtime exited cleanly",
                               exit_code=report.exit_code)


class _StageFailed(Exception):
    def __init__(self, stage: str, code: str, report: Optional[CleanupReport], message: str = "") -> None:
        super().__init__(message or code)
        self.stage = stage
        self.code = code
        self.message = message or f"{stage} failed"
        self.report = report
        self.exit_code = report.exit_code if report else None
        self.signal = report.signal if report else None


class _CleanupUnknown(Exception):
    def __init__(self, stage: str, report: CleanupReport) -> None:
        super().__init__("cleanup unknown")
        self.stage = stage
        self.report = report


# --------------------------------------------------------------------------- #
# stdio handshake and main
# --------------------------------------------------------------------------- #
def _read_one_request(control_fd: int, deadline: float) -> tuple[dict, bytes]:
    """Read exactly one request line within the deadline. Raises on timeout/EOF."""
    buf = b""
    set_nonblocking(control_fd)
    sel = pipe_selector()
    sel.register(control_fd, selectors.EVENT_READ)
    try:
        while time.monotonic() < deadline:
            for _ in sel.select(timeout=0.1):
                try:
                    chunk = read_pipe(control_fd, CHILD_READ_CHUNK)
                except (BlockingIOError, InterruptedError):
                    continue
                if not chunk:
                    raise ProtocolError("stdin closed before a request was received")
                buf += chunk
                if len(buf) > MAX_PROTOCOL_LINE:
                    raise ProtocolError("request line exceeded its bound")
                if b"\n" in buf:
                    line, remaining = buf.split(b"\n", 1)
                    try:
                        message = json.loads(line.decode("utf-8"))
                    except (ValueError, UnicodeDecodeError) as exc:
                        raise ProtocolError("malformed request frame") from exc
                    return message, remaining
        raise ProtocolError(f"no request received within {READY_REQUEST_TIMEOUT:g} seconds")
    finally:
        sel.close()


def _find_json_key(text: str, key: str):
    """The value of key in the last JSON line of text that holds it, searching nested objects; None otherwise."""
    def search(value):
        if isinstance(value, dict):
            if key in value:
                return value[key]
            for item in value.values():
                found = search(item)
                if found is not None:
                    return found
        return None
    for line in reversed(text.splitlines()):
        try:
            found = search(json.loads(line))
        except ValueError:
            continue
        if found is not None:
            return found
    return None


def _validate_request(message: dict) -> tuple[str, str, Path, str]:
    if not isinstance(message, dict) or message.get("protocol") != PROTOCOL_VERSION:
        raise ProtocolError("bad request protocol/version")
    job = message.get("job")
    if not isinstance(job, str) or len(job) != 16:
        raise ProtocolError("request job must be a 16-character hex string")
    try:
        int(job, 16)
    except ValueError as exc:
        raise ProtocolError("request job is not hex") from exc
    operation = message.get("operation")
    if operation not in ("configure", "build", "build_run", "play_world", "build_debug", "build_generation", "build_render_callbacks", "cook_scripts", "inspect_setup", "release_init", "package", "project_check", "project_setup", "project_create", "project_platforms", "project_ci_pin", "project_migrate"):
        raise ProtocolError("unknown operation")
    project = message.get("project")
    if not isinstance(project, str) or not os.path.isabs(project):
        raise ProtocolError("request project must be an absolute path")
    expected = message.get("expected_sha256", "")
    if operation == "project_migrate" and not expected:
        raise ProtocolError("project_migrate requires a saved descriptor digest")
    if not isinstance(expected, str) or (expected and len(expected) != 64):
        raise ProtocolError("expected_sha256 must be 64 hex characters")
    fields = {"platform": 16, "itch_target": 128} if operation == "release_init" else {"profile": 64, "version": 128, "sdk": 4096} if operation == "package" else {}
    if operation == "package" and not isinstance(message.get("prepare_engine", False), bool):
        raise ProtocolError("prepare_engine must be boolean")
    if operation in ("project_setup", "project_create"):
        fields = {"sdk": 4096, "web_sdk": 4096}
        if operation == "project_create":
            fields["name"] = 256
        if not isinstance(message.get("prepare_engine"), bool):
            raise ProtocolError("prepare_engine must be boolean")
        if not isinstance(message.get("disable_web", False), bool):
            raise ProtocolError("disable_web must be boolean")
        if not isinstance(message.get("github_ci", False), bool) or (operation != "project_create" and "github_ci" in message):
            raise ProtocolError("github_ci must be a project_create boolean")
        if "template" in message:
            from ludus_tools.templates import available_templates
            if operation != "project_create" or message["template"] not in [name for name, _ in available_templates()]:
                raise ProtocolError("template must name a bundled project template for project_create")
        if message.get("disable_web") and message.get("web_sdk"):
            raise ProtocolError("Choose browser setup or desktop-only repair, not both")
    if "platforms" in message or operation == "project_platforms":
        platforms = message.get("platforms")
        if (operation not in ("project_create", "project_platforms") or not isinstance(platforms, list)
                or len(platforms) == 0 or any(item not in PLATFORMS for item in platforms)
                or len(set(platforms)) != len(platforms)):
            raise ProtocolError("platforms must list distinct target platforms for project_create or "
                                "project_platforms")
    if operation == "project_ci_pin":
        # Imported here: ci_setup costs a noticeable share of the start-up the Editor waits on for ready.
        from ludus_tools.ci_setup import WORKFLOW_RELPATH
        from ludus_tools.workflow_steps import TOOLS_REVISION_RELPATH
        ci_pin_files = (TOOLS_REVISION_RELPATH, WORKFLOW_RELPATH)  # the files project_ci_pin may write
        tools_ref = message.get("tools_ref")
        files = message.get("files")
        if (not isinstance(tools_ref, str) or re.fullmatch(r"[0-9a-f]{40}", tools_ref) is None
                or not isinstance(message.get("refresh"), bool) or not isinstance(files, list)
                or len(files) == 0 or len(files) > len(ci_pin_files)
                or any(not isinstance(item, str) or item not in ci_pin_files for item in files)
                or len(set(files)) != len(files)):
            raise ProtocolError("project_ci_pin needs a 40-character tools_ref, a refresh boolean and the "
                                "confirmed CI files")
    elif any(key in message for key in ("tools_ref", "refresh", "files")):
        raise ProtocolError("tools_ref, refresh and files belong to project_ci_pin")
    if operation == "build_debug":
        fields = {"debugger": 4096}
        if not isinstance(message.get("setup_debugger"), bool):
            raise ProtocolError("setup_debugger must be boolean")
        if message.get("setup_debugger") and message.get("debugger"):
            raise ProtocolError("Choose setup or an existing debugger, not both")
    for key, maximum in fields.items():
        value = message.get(key)
        if not isinstance(value, str) or len(value.encode()) > maximum or any(ord(c) < 32 for c in value):
            raise ProtocolError("invalid release request field: " + key)
    if operation == "play_world":
        world = message.get("world")
        spawn = message.get("spawn")
        if (not isinstance(world, str) or not world or Path(world).is_absolute()
                or ".." in Path(world).parts or len(world.encode()) > 4096
                or not isinstance(spawn, str) or not spawn or len(spawn.encode()) > 256
                or any(ord(c) < 32 for c in world + spawn)):
            raise ProtocolError("play_world needs a project-relative World and a spawn entity")
    for key in ("world_draft", "snapshot_output"):
        if key in message:
            value = message.get(key)
            if (operation != "play_world" or not isinstance(value, str) or not value
                    or not Path(value).is_absolute() or len(value.encode()) > MAX_CAPTURE_DIRECTORY_BYTES
                    or any(ord(c) < 32 for c in value)):
                raise ProtocolError(key + " must be an absolute path for play_world")
            if key == "snapshot_output" and not value.endswith(".luplay"):
                raise ProtocolError("snapshot_output must end in .luplay")
    if "reuse_snapshot" in message:
        if (operation != "play_world" or not isinstance(message.get("reuse_snapshot"), bool)
                or (message.get("reuse_snapshot") is True and "snapshot_output" not in message)):
            raise ProtocolError("reuse_snapshot must be a boolean beside snapshot_output for play_world")
    if "prepare_only" in message:
        if (operation != "play_world" or not isinstance(message.get("prepare_only"), bool)
                or (message.get("prepare_only") is True and (
                    "snapshot_output" not in message
                    or message.get("reuse_snapshot") is True
                    or "hosted_window" in message
                    or "capture_next_frame" in message))):
            raise ProtocolError("prepare_only must be a boolean beside snapshot_output for play_world")
    if operation == "build_render_callbacks":
        target = message.get("target")
        if (message.get("kind") not in ("world", "scene") or not isinstance(target, str) or not target
                or len(target.encode()) > 1024 or any(ord(c) < 32 for c in target)
                or not {"graph", "configuration"} <= message.keys()):
            raise ProtocolError("build_render_callbacks needs a kind, a target, a graph and a configuration")
    for key in ("graph", "configuration"):
        if key in message:
            value = message.get(key)
            if (operation not in ("play_world", "build_render_callbacks") or not isinstance(value, str) or not value or len(value.encode()) > 128
                    or any(ord(c) < 32 for c in value)):
                raise ProtocolError(key + " must name a bound graph choice for play_world or "
                                    "build_render_callbacks")
    if "sky_control" in message:
        sky_control = message.get("sky_control")
        if (operation != "play_world" or not isinstance(sky_control, str)
                or not Path(sky_control).is_absolute() or len(sky_control.encode()) > MAX_CAPTURE_DIRECTORY_BYTES
                or any(ord(c) < 32 for c in sky_control)):
            raise ProtocolError("sky_control must be an absolute session directory for play_world")
    if "hosted_window" in message:
        hosted = message.get("hosted_window")
        if (operation not in ("build_run", "play_world") or not isinstance(hosted, str) or len(hosted.encode()) > MAX_HOSTED_WINDOW_BYTES
                or HOSTED_WINDOW_ADDRESS.fullmatch(hosted) is None):
            raise ProtocolError("hosted_window must be a game launch channel address")
    if "capture_next_frame" in message:
        capture = message.get("capture_next_frame")
        if (operation != "play_world" or "hosted_window" in message or not isinstance(capture, str)
                or not Path(capture).is_absolute() or len(capture.encode()) > MAX_CAPTURE_DIRECTORY_BYTES
                or any(ord(c) < 32 for c in capture)):
            raise ProtocolError("capture_next_frame must be an absolute capture directory for play_world in its own "
                                "window")
    if "hosted_capture_layer" in message:
        if "hosted_window" not in message or not isinstance(message.get("hosted_capture_layer"), bool):
            raise ProtocolError("hosted_capture_layer must be a boolean beside hosted_window")
    if "configuration_validator" in message:
        if operation != "build_run" or not isinstance(message["configuration_validator"], str):
            raise ProtocolError("configuration_validator must be a path for build_run")
    if "wait_for_game_window" in message:
        if (operation != "build_run" or "hosted_window" in message
                or not isinstance(message["wait_for_game_window"], bool)):
            raise ProtocolError("wait_for_game_window must be a boolean for standalone build_run")
    return job, operation, Path(project), expected


def run_stdio(context: ToolContext, in_fd: int, out_fd: int) -> int:
    """Run the single-operation stdio protocol. Returns the bridge exit code."""
    frames: deque[bytes] = deque()
    queued_bytes = 0
    set_nonblocking(out_fd, write=True)
    def flush() -> None:
        nonlocal queued_bytes
        for _ in range(64):
            if not frames:
                break
            try:
                count = write_pipe(out_fd, frames[0])
            except (BlockingIOError, InterruptedError):
                break
            if count <= 0:
                raise ProtocolError("frontend output pipe closed")
            queued_bytes -= count
            if count == len(frames[0]):
                frames.popleft()
            else:
                frames[0] = frames[0][count:]
                break
    def write(data: bytes) -> None:
        nonlocal queued_bytes
        # Aggregate control + the fixed output-credit window + terminal reserve.
        if queued_bytes+len(data) > CONTROL_AGGREGATE_CAP+OUTPUT_CREDIT_WINDOW+CONTROL_RESERVE_BYTES:
            raise ProtocolError("frontend output queue exceeded its bound")
        frames.append(data)
        queued_bytes += len(data)
        flush()

    def finish(code: int) -> int:
        deadline = time.monotonic()+2
        with pipe_selector() as selector:
            selector.register(out_fd, selectors.EVENT_WRITE)
            while frames and time.monotonic() < deadline:
                flush()
                if frames:
                    selector.select(0.02)
        return code if not frames else 1

    # Minimal pre-handshake writer (no job yet) just for the `ready` frame.
    def write_ready() -> None:
        write((json.dumps({"protocol": PROTOCOL_VERSION, "type": "ready"}) + "\n").encode("utf-8"))

    try:
        write_ready()
        message, remaining = _read_one_request(in_fd, time.monotonic() + READY_REQUEST_TIMEOUT)
        job, operation, project, expected = _validate_request(message)
    except ProtocolError as exc:
        try:
            write((json.dumps({"protocol": PROTOCOL_VERSION, "type": "result", "outcome": "failed",
                               "stage": "configuring", "code": "ProtocolError", "message": str(exc)[:256],
                               "cleanup_confirmed": True, "exit_code": None, "signal": None}) + "\n")
                  .encode("utf-8"))
        except OSError:
            pass
        return finish(2)

    writer = ProtocolWriter(job, write, flush)
    if operation == "build_generation":
        from play_build import GenerationOperation
        operation_obj = GenerationOperation(context, writer, job, operation, project, expected, in_fd, message)
    elif operation == "build_render_callbacks":
        from render_callback_build import RenderCallbackOperation
        operation_obj = RenderCallbackOperation(context, writer, job, operation, project, expected, in_fd, message)
    else:
        operation_obj = Operation(context, writer, job, operation, project, expected, in_fd, message)
    operation_obj._supervisor._control_buf = remaining

    # SIGTERM/SIGINT only latch cancellation; cleanup runs before exit.
    def _handle_signal(_signum, _frame):
        operation_obj.latch_cancel()

    try:
        signal.signal(signal.SIGTERM, _handle_signal)
        signal.signal(signal.SIGINT, _handle_signal)
    except (ValueError, OSError):
        pass  # not on the main thread (e.g. under test); the loop still checks EOF

    try:
        result = operation_obj.execute()
    except ProtocolError as exc:
        writer.result("failed", operation_obj._stage, "ProtocolError", str(exc), True, None, None)
        return finish(2)

    writer.result(result.outcome, result.stage, result.code, result.message,
                  result.cleanup_confirmed, result.exit_code, result.signal)

    if not result.cleanup_confirmed:
        return finish(1)
    if result.outcome == "cancelled":
        return finish(130)
    if result.outcome == "success":
        return finish(0)
    return finish(1)


def _make_context(tooling_root: Path) -> ToolContext:
    import engine as engine_module
    import cmake_targets as cmake_targets_module

    return ToolContext(tooling_root=tooling_root, engine=engine_module, cmake_targets=cmake_targets_module)


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Ludus editor tooling adapter")
    parser.add_argument("--stdio", action="store_true", required=True,
                        help="run the one-operation stdio protocol")
    parser.add_argument("--tooling-root", required=True, help="absolute trusted Ludus tooling checkout")
    parser.add_argument("--editor-executable", type=Path)
    parser.add_argument("--builtin-player", type=Path)
    args = parser.parse_args(argv)

    tooling_root = Path(args.tooling_root).resolve()
    context = _make_context(tooling_root)
    context.editor_executable = args.editor_executable
    context.builtin_player = args.builtin_player
    return run_stdio(context, sys.stdin.fileno(), sys.stdout.fileno())


if __name__ == "__main__":
    sys.exit(main())
