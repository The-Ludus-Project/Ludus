"""Bounded DAP stdio fixture for the Editor transport tests."""
import json
import sys


def receive():
    line = sys.stdin.buffer.readline()
    if not line:
        return None
    name, value = line.decode("ascii").strip().split(": ", 1)
    if name != "Content-Length" or sys.stdin.buffer.readline() != b"\r\n":
        raise ValueError("Unexpected DAP header")
    size = int(value)
    if not 0 < size <= 4096:
        raise ValueError("Unexpected DAP frame size")
    return json.loads(sys.stdin.buffer.read(size))


def send(message):
    body = json.dumps(message, separators=(",", ":")).encode()
    sys.stdout.buffer.write(f"Content-Length: {len(body)}\r\n\r\n".encode())
    sys.stdout.buffer.write(body)
    sys.stdout.buffer.flush()


def main():
    mode = sys.argv[1]
    while request := receive():
        sequence = request["seq"]
        command = request["command"]
        if mode == "oversize":
            sys.stdout.buffer.write(b"Content-Length: 99999999\r\n\r\n")
            sys.stdout.buffer.flush()
            return
        response = {
            "seq": sequence * 2,
            "type": "response",
            "request_seq": sequence,
            "command": command,
            "success": True,
            "body": {"adapter": "fixture"},
        }
        if command == "setBreakpoints" and mode == "hold-breakpoints":
            continue
        if command == "setBreakpoints" and mode == "replay-breakpoints":
            send({**response, "request_seq": int(sys.argv[2]),
                  "body": {"breakpoints": [{"verified": False, "line": 2}]}})
            send({**response, "body": {"breakpoints": [{"verified": True, "line": 3}]}})
        else:
            send({**response, "command": "differentCommand"})
            send(response)
        if command == "disconnect":
            return
        send({"seq": sequence * 2 + 1, "type": "event", "event": "stopped", "body": {"reason": "breakpoint"}})


if __name__ == "__main__":
    main()
