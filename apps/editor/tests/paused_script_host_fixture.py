"""Play supervisor stand-in that applies GameHost's Editor Pause rules to one scripted program.

Editor tests install this file as scripts/python/play_tool.py. The replies follow handleStep, handleScriptDebug and
the partial-tick gate in modules/runtime/game_host/src/host_commands.cpp:

- ScriptDebug is accepted while Running, or while Paused only for a suspended script.
- A Step that reaches a breakpoint replies Busy, and only Status reports script_paused.
- Step, Pause and Resume are Busy until the debugger resumes the script. The session then stays Paused.

The start request describes the program: `asset`, `package`, `lines` as [line, node] pairs, and `scripts_per_tick`.
Each forwarded command is echoed to the Play log so that tests can check what the Editor sent.
"""

import json
import sys

SESSION = "f123456789abcdef"
GENERATION = "0000000000000001"
NUMBER_KIND = 2


def identifier(value):
    return f"{value:016x}"


class ScriptedHost:
    def __init__(self, start):
        self.epoch = start["epoch"]
        self.asset = start["asset"]
        self.package = start["package"]
        self.lines = start["lines"]
        self.scripts_per_tick = start["scripts_per_tick"]
        self.state = "Running"
        self.position = None
        self.pending_scripts = 0
        self.is_tick_owed = False
        self.breakpoints = set()
        self.execution = 1
        self.stop = 0
        self.ticks = 0
        self.reason = "breakpoint"

    def emit(self, kind, **fields):
        print(json.dumps({"protocol": 1, "type": kind, "epoch": self.epoch, **fields}), flush=True)

    def reply(self, request, status, message="", **fields):
        host = {"state": self.state, "generation": GENERATION, "message": message, **fields}
        self.emit("result", request=request, status=status, message=message[:256], host=host)

    def run_until_stop(self, first):
        """Suspends at the next breakpoint, or finishes the invocation."""
        for index in range(first, len(self.lines)):
            if self.lines[index][0] in self.breakpoints:
                self.suspend(index, "breakpoint")
                return
        self.finish()

    def suspend(self, index, reason):
        self.position = index
        self.reason = reason
        self.stop += 1

    def finish(self):
        self.position = None
        self.pending_scripts -= 1

    def continue_tick(self):
        """Runs the scripts that the tick still owes; the tick counts once, when none is left."""
        while self.position is None and self.pending_scripts > 0:
            self.run_until_stop(0)
        if self.position is None and self.is_tick_owed:
            self.is_tick_owed = False
            self.ticks += 1

    def snapshot(self, **fields):
        is_suspended = self.position is not None
        frames = []
        if is_suspended:
            line, node = self.lines[self.position]
            frames = [{"function": "encounter", "source": f"package/{self.asset}", "line": line, "node": node}]
        return json.dumps({
            "version": 1, "partial": is_suspended, "session": SESSION, "execution": identifier(self.execution),
            "stop": identifier(self.stop), "package": self.package, "reason": self.reason,
            "tick": identifier(self.ticks), "invocation_tick": identifier(self.ticks + 1), "frames": frames,
            "locals": [{"name": "amount", "kind": NUMBER_KIND, "number": 1}] if is_suspended else [], **fields})

    def trace(self):
        return json.dumps({
            "version": 1, "action": "trace", "provider": "luau", "package": self.package, "session": SESSION,
            "execution": identifier(self.execution), "restored": False, "pending": self.position is not None,
            "initial": {"interactions": [0, 0]}, "dropped": 0, "last_frame": self.ticks, "events": []})

    def debug(self, request, payload):
        action = payload["action"]
        if self.state != "Running" and self.position is None:
            self.reply(request, "InvalidRequest", "script-debug requires a running or suspended script")
            return
        if action not in ("inspect", "trace") and payload["stop"] != identifier(self.stop):
            self.reply(request, "InvalidRequest", "script-debug request rejected")
            return
        fields = {}
        if action == "trace":
            self.reply(request, "Ok", self.trace())
            return
        if action == "breakpoint":
            (self.breakpoints.add if payload["enabled"] else self.breakpoints.discard)(payload["line"])
            fields["resolved_line"] = payload["line"]
        elif action in ("into", "over", "out"):
            if self.position + 1 < len(self.lines):
                self.suspend(self.position + 1, "step")
            else:
                self.finish()
        elif action == "continue":
            self.run_until_stop(self.position + 1)
        elif action == "restart":
            self.execution += 1
            if self.position is not None:
                self.finish()
        self.reply(request, "Ok", self.snapshot(**fields))
        # The host finishes the interrupted tick after its reply, so another script can stop unannounced.
        self.continue_tick()

    def command(self, request, command):
        name = command["command"]
        payload = json.loads(command["payload"]) if name == "ScriptDebug" else {}
        self.emit("output", stream="stdout", text=f"host {name} {payload.get('action', '')}\n")
        if name == "Status":
            self.reply(request, "Ok", presented_frames=0, script_paused=self.position is not None)
        elif name == "ScriptDebug":
            self.debug(request, payload)
        elif self.position is not None:
            self.reply(request, "Busy", "partial script tick; use script-debug resume or Stop")
        elif name == "Step":
            self.pending_scripts = self.scripts_per_tick
            self.is_tick_owed = True
            self.continue_tick()
            if self.position is not None:
                self.reply(request, "Busy",
                           "step stopped at a script breakpoint; script-debug resume finishes its tick, or Stop")
            else:
                self.reply(request, "Ok", "stepped")
        elif name in ("Pause", "Resume"):
            self.state = "Paused" if name == "Pause" else "Running"
            self.reply(request, "Ok")
        else:
            self.reply(request, "Ok")


def main():
    print(json.dumps({"protocol": 1, "type": "ready"}), flush=True)
    start = json.loads(sys.stdin.readline())
    host = ScriptedHost(start)
    host.reply(identifier(1), "Ok", "game host ready")
    for line in sys.stdin:
        message = json.loads(line)
        is_stop = message["type"] == "command" and message["command"]["command"] == "Stop"
        if message["type"] == "close" or is_stop:
            break
        if message["type"] == "command":
            host.command(message["request"], message["command"])
    host.emit("ended", cleanup_confirmed=True, reason="Stopped")
    # The Editor may still acknowledge replies or close; leave when it closes the pipe or asks to.
    for line in sys.stdin:
        if json.loads(line)["type"] == "close":
            break


if __name__ == "__main__":
    main()
