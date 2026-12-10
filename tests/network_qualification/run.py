"""Run the loopback installed-SDK/Chromium gate and export only inspector metadata."""

import argparse
import asyncio
from collections import deque
from datetime import datetime, timedelta, timezone
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
from getpass import getpass
from pathlib import Path
import secrets
import shutil
import struct
import tempfile
import threading
import time

from aioquic.asyncio import QuicConnectionProtocol, serve
from aioquic.h3.connection import H3_ALPN, H3Connection
from aioquic.h3.events import DatagramReceived, HeadersReceived, WebTransportStreamDataReceived
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.events import ConnectionTerminated, ProtocolNegotiated, StreamReset
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID
from playwright.async_api import async_playwright


CONTROL, INPUT, SNAPSHOT, BULK = range(4)
ACTIVE, CLOSED, RECEIVED, SENT = range(4)
INCOMPATIBLE = 5
CONTENT_FINGERPRINT = 3
HEADER_BYTES = 24
MAILBOX_FULL = 2
SPAWN, KEYFRAME, REQUIRED, ACKNOWLEDGE, SPAWN_READY, PLAYER_INPUT = (16, 18, 19, 21, 32, 33)
KIND_NAMES = {
    SPAWN: "Spawn", KEYFRAME: "Keyframe", REQUIRED: "Required",
    ACKNOWLEDGE: "Acknowledge", SPAWN_READY: "SpawnReady", PLAYER_INPUT: "Input",
}
MAX_FRAMES = 64
DEADLINE_SECONDS = 10
MANUAL_SECONDS = 120


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


class Gateway(QuicConnectionProtocol):
    # Thanks to the aioquic authors for documenting the H3 event/stream boundary.
    # https://aioquic.readthedocs.io/en/latest/h3.html
    def __init__(self, *args, origin, frame_limit, **kwargs):
        super().__init__(*args, **kwargs)
        self.origin = origin
        self.frame_limit = frame_limit
        self.http = None
        self.session_id = None
        self.streams = {}
        self.ingress = deque()
        self.failure = None
        self.reliable_bytes = 0
        self.datagram_bytes = 0

    def quic_event_received(self, event):
        try:
            if isinstance(event, ProtocolNegotiated):
                self.http = H3Connection(self._quic, enable_webtransport=True)
            if isinstance(event, ConnectionTerminated):
                return
            if isinstance(event, StreamReset) and event.stream_id in self.streams:
                raise RuntimeError("Reliable WebTransport lane reset")
            if self.http is None:
                return
            for message in self.http.handle_event(event):
                if isinstance(message, HeadersReceived):
                    self.accept(message)
                elif isinstance(message, WebTransportStreamDataReceived):
                    self.receive_stream(message)
                elif isinstance(message, DatagramReceived) and message.stream_id == self.session_id:
                    self.receive_datagram(message.data)
        except (RuntimeError, ValueError) as exc:
            self.failure = str(exc)
            self.close()

    def accept(self, event):
        headers = dict(event.headers)
        allowed = (self.session_id is None and headers.get(b":method") == b"CONNECT"
                   and headers.get(b":protocol") == b"webtransport" and headers.get(b":path") == b"/ludus"
                   and headers.get(b"origin") == self.origin)
        if not allowed:
            self.http.send_headers(event.stream_id, [(b":status", b"403")], end_stream=True)
            return
        self.session_id = event.stream_id
        self.http.send_headers(event.stream_id, [(b":status", b"200"), (b"sec-webtransport-http3-draft", b"draft02")])

    def receive_stream(self, event):
        require(event.session_id == self.session_id, "Unknown WebTransport session")
        data = event.data
        if event.stream_id not in self.streams:
            if not data and not event.stream_ended:
                return
            require(data and len(self.streams) < 2 and event.stream_id % 4 == 0,
                    "Expected two client-initiated bidirectional reliable streams")
            lane = data[0]
            require(lane in (CONTROL, BULK) and all(registered != lane for registered, _ in self.streams.values()),
                    "Unexpected reliable lane")
            self.streams[event.stream_id] = lane, bytearray()
            self.reliable_bytes += 1
            data = data[1:]
        lane, pending = self.streams[event.stream_id]
        pending.extend(data)
        while len(pending) >= 2:
            size = int.from_bytes(pending[:2], "big")
            require(HEADER_BYTES <= size <= self.frame_limit, "Invalid reliable frame length")
            if len(pending) < size + 2:
                break
            self.enqueue(lane, bytes(pending[2:2 + size]))
            del pending[:2 + size]
            self.reliable_bytes += 2
        require(not event.stream_ended or not pending, "Truncated reliable frame")

    def receive_datagram(self, data):
        if HEADER_BYTES + 1 <= len(data) <= self.frame_limit + 1 and data[0] in (INPUT, SNAPSHOT):
            self.enqueue(data[0], data[1:])
            self.datagram_bytes += 1

    def enqueue(self, lane, frame):
        if len(self.ingress) == MAX_FRAMES and lane in (INPUT, SNAPSHOT):
            return
        require(len(self.ingress) < MAX_FRAMES, "Reliable gateway ingress is full")
        self.ingress.append((lane, frame))

    def send(self, lane, frame):
        if lane in (CONTROL, BULK):
            stream, = (key for key, (registered, _) in self.streams.items() if registered == lane)
            self._quic.send_stream_data(stream, struct.pack(">H", len(frame)) + frame)
            self.reliable_bytes += 2
        else:
            self.http.send_datagram(self.session_id, bytes((lane,)) + frame)
            self.datagram_bytes += 1
        self.transmit()

    @property
    def ready(self):
        return len(self.streams) == 2


def tls(directory, idle_timeout):
    now = datetime.now(timezone.utc)
    key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Ludus loopback qualification")])
    # Chromium QUICHE’s X.509 parser requires a v3 extension sequence.
    # https://github.com/google/quiche/blob/main/quiche/quic/core/crypto/certificate_view.cc
    certificate = (x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
                   .serial_number(x509.random_serial_number()).not_valid_before(now - timedelta(minutes=1))
                   .not_valid_after(now + timedelta(days=1))
                   .add_extension(x509.SubjectAlternativeName([x509.IPAddress(ipaddress.ip_address("127.0.0.1"))]),
                                  critical=False)
                   .sign(key, hashes.SHA256()))
    cert_path, key_path = directory / "cert.pem", directory / "key.pem"
    cert_path.write_bytes(certificate.public_bytes(serialization.Encoding.PEM))
    key_path.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                          serialization.NoEncryption()))
    configuration = QuicConfiguration(is_client=False, alpn_protocols=H3_ALPN, max_datagram_frame_size=65536,
                                      max_stream_data=8192, max_data=65536, idle_timeout=idle_timeout)
    configuration.load_cert_chain(cert_path, key_path)
    return configuration, list(certificate.fingerprint(hashes.SHA256()))


class FixtureProcess:
    def __init__(self, process):
        self.process = process

    async def command(self, command):
        self.process.stdin.write(command.encode("ascii") + b"\n")
        await self.process.stdin.drain()
        lines = []
        while True:
            line = await self.process.stdout.readline()
            if not line:
                raise RuntimeError(f"Native fixture exited with status {await self.process.wait()}")
            if line == b".\n":
                return lines
            lines.append(line.decode("ascii").split())


def read_inspector(rows):
    records = {0: [], 1: []}
    for name, peer, *values in rows:
        if name == "overwritten":
            require(values == ["0"], "Fixture lost inspector records")
            continue
        require(name == "record", "Malformed inspector output")
        names = ("event", "end", "field", "lane", "kind", "sequence", "bytes", "server_ns", "epoch", "generation")
        records[int(peer)].append(dict(zip(names, map(int, values), strict=True)))
    return records


def compare_application(records, actor):
    events = records[actor]
    checks = {RECEIVED: [ACKNOWLEDGE, SPAWN_READY, PLAYER_INPUT], SENT: [SPAWN, KEYFRAME, REQUIRED]}
    result = {}
    for direction, expected in checks.items():
        observed = [event["kind"] for event in events if event["event"] == direction]
        require(observed == expected, f"Application records differ: got {observed}, expected {expected}")
        result["received" if direction == RECEIVED else "sent"] = [KIND_NAMES[kind] for kind in observed]
    inbound = [item for item in events if item["event"] == RECEIVED]
    result["spawn_ready_to_input_ms"] = (inbound[-1]["server_ns"] - inbound[-2]["server_ns"]) / 1e6
    return result


async def run_case(arguments, page, directory, origin, actor, choice, mismatch=None):
    ticket = secrets.token_bytes(24)
    command = [str(arguments.native.resolve()), str(directory / "fixture.bin")]
    if mismatch == 0:
        command.append("mismatch")
    process = await asyncio.create_subprocess_exec(*command, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE)
    fixture = FixtureProcess(process)
    gateway = None
    server = None
    try:
        [metadata] = await fixture.command(ticket.hex())
        require(metadata[0] == "fixture", "Missing native fixture metadata")
        protocol, schema, content, frame_limit = map(int, metadata[1:])
        deadline = MANUAL_SECONDS if arguments.manual and mismatch is None else DEADLINE_SECONDS
        config, fingerprint = tls(arguments.tls_directory, deadline)

        def create(*args, **kwargs):
            nonlocal gateway
            current = Gateway(*args, **kwargs, origin=origin.encode(), frame_limit=frame_limit)
            if gateway is None:
                gateway = current
            return current

        server = await serve("127.0.0.1", 0, configuration=config, create_protocol=create)
        port = server._transport.get_extra_info("sockname")[1]
        await page.goto(origin)
        await page.evaluate("""async options => {
            const {connect} = await import('./browser.mjs');
            window.player = await connect(options);
        }""", {"url": f"https://127.0.0.1:{port}/ludus", "fingerprint": fingerprint, "ticket": list(ticket),
               "mismatch": mismatch == 1, "frameLimit": frame_limit})
        async def wait_for_gateway():
            while gateway is None or not gateway.ready:
                await asyncio.sleep(0.01)

        await asyncio.wait_for(wait_for_gateway(), DEADLINE_SECONDS)
        await fixture.command("o")
        started = time.monotonic()
        has_submitted = False
        while time.monotonic() - started < deadline:
            require(gateway.failure is None, gateway.failure)
            failure = await page.evaluate("player.failure()")
            require(failure is None, failure)
            while gateway.ingress:
                lane, frame = gateway.ingress[0]
                [push] = await fixture.command(f"b {lane} {frame.hex()}")
                if push == ["push", str(MAILBOX_FULL)]:
                    break
                require(push == ["push", "0"], "Closed or invalid browser ingress")
                gateway.ingress.popleft()
            for name, *values in await fixture.command("t"):
                if name == "frame":
                    gateway.send(int(values[0]), bytes.fromhex(values[1]))
                elif name == "state":
                    state = list(map(int, values))
                else:
                    raise RuntimeError("Unexpected native fixture output")
            native_ready, browser_ready, native_end, browser_end, *values = state
            authority, has_replica, native_replica = values[:3], values[3], values[4:7]
            if mismatch is not None and (native_end, browser_end)[mismatch] != 0:
                records = read_inspector(await fixture.command("i"))[mismatch]
                require(len(records) == 1 and records[0]["event"] == CLOSED and records[0]["end"] == INCOMPATIBLE
                        and records[0]["field"] == CONTENT_FINGERPRINT
                        and (native_ready, browser_ready)[mismatch] == 0,
                        f"Expected ContentFingerprint rejection before Active: {records}")
                return {"transport": ("GNS", "WebTransport")[mismatch], "outcome": "Incompatible",
                        "field": "ContentFingerprint", "records": records}
            require(native_end == browser_end == 0, f"Unexpected session end: {native_end}, {browser_end}")
            browser_replica = await page.evaluate("player.state()")
            if mismatch is None and native_ready and browser_ready and not has_submitted:
                require(has_replica and native_replica == browser_replica == [1, 0, 0], "Clients did not share spawn state")
                if arguments.manual:
                    observer, operator = (("browser", "native"), ("native", "browser"))[actor]
                    card = await asyncio.to_thread(getpass, f"Observer on {observer}, enter your card privately (1 or 2): ")
                    require(card in ("1", "2"), "The role card must name choice 1 or 2")
                    choice = int(card)
                    actual = await asyncio.to_thread(input, f"Operator on {operator}, enter the choice you were told: ")
                    require(actual == card, "Role exchange failed before transport submission")
                if actor == 0:
                    require(await fixture.command(f"n {choice}") == [["submitted", "1"]], "Native input refused")
                else:
                    require(await page.evaluate("choice => player.submit(choice)", choice) == 1, "Browser input refused")
                has_submitted = True
            elif has_submitted and authority == native_replica == browser_replica == [0 if choice == 1 else 2, 1, choice]:
                records = read_inspector(await fixture.command("i"))
                expected_input_count = sum(item["event"] == RECEIVED and item["kind"] == PLAYER_INPUT
                                           for peer in records.values() for item in peer)
                require(expected_input_count == 1, "Expected exactly one accepted input")
                if arguments.manual:
                    observed = (browser_replica, native_replica)[actor]
                    confirmation = await asyncio.to_thread(
                        input, f"Observer on {observer}, your replica shows {observed}. Confirm the requested result (yes/no): "
                    )
                    require(confirmation.lower() == "yes", "The observer did not confirm the replicated result")
                return {"transport": ("GNS", "WebTransport")[actor], "protocol": protocol, "schema_fingerprint": schema,
                        "content_fingerprint": content, "max_frame": frame_limit, "requested": choice,
                        "submitted": choice, "acknowledged": authority[1], "authority": authority,
                        "observed": {"native": native_replica, "browser": browser_replica},
                        "application": compare_application(records, actor), "records": records,
                        "observer_confirmed": arguments.manual,
                        "wall_ms": (time.monotonic() - started) * 1000,
                        "webtransport_application_framing_bytes": {
                            "stream_lengths_and_selectors": gateway.reliable_bytes,
                            "datagram_selectors": gateway.datagram_bytes}}
            await asyncio.sleep(1 / 60)
        raise RuntimeError(f"Timed out: actor={actor}, mismatch={mismatch}, state={state}")
    finally:
        if server is not None:
            server.close()
        if process.returncode is None:
            process.terminate()
        await process.wait()


async def run(arguments, directory, origin):
    async with async_playwright() as playwright:
        chromium = await playwright.chromium.launch(executable_path=arguments.chromium)
        async with await chromium.new_context() as context:
            page = await context.new_page()
            case_timeout = MANUAL_SECONDS + 15 if arguments.manual else 45
            exchanges = [await asyncio.wait_for(run_case(arguments, page, directory, origin, actor, 1), case_timeout)
                         for actor in (0, 1)]
            require(all(exchanges[0]["application"][key] == exchanges[1]["application"][key]
                        for key in ("received", "sent")), "Transports delivered different application kinds")
            # Exercise the other choice with both role assignments as well.
            other_choice = [] if arguments.manual else [
                await asyncio.wait_for(run_case(arguments, page, directory, origin, actor, 2), 45) for actor in (0, 1)
            ]
            mismatches = [await asyncio.wait_for(run_case(arguments, page, directory, origin, 0, 1, mismatch=peer), 45)
                          for peer in (0, 1)]
            return {"chromium": chromium.version, "exchanges": exchanges + other_choice, "mismatches": mismatches,
                    "human_role_exchange": arguments.manual}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--web", type=Path, required=True, help="Directory containing the mjs and wasm targets")
    parser.add_argument("--chromium", help="Chromium executable. Defaults to Playwright's pinned Chromium.")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--manual", action="store_true", help="Use role cards and conversation for the choice")
    arguments = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="ludus-network-") as temporary:
        directory = Path(temporary)
        for name in ("ludus_network_browser.mjs", "ludus_network_browser.wasm"):
            shutil.copyfile(arguments.web / name, directory / name)
        shutil.copyfile(Path(__file__).with_name("browser.mjs"), directory / "browser.mjs")
        (directory / "index.html").write_text("<!doctype html><title>Ludus networking qualification</title>", encoding="utf-8")
        (directory / "fixture.bin").write_bytes(struct.pack("<II", 1, 1))
        handler = partial(SimpleHTTPRequestHandler, directory=directory)
        # Serve only the public fixture files. TLS material lives in a separate temporary directory.
        with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server, tempfile.TemporaryDirectory() as private:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                arguments.tls_directory = Path(private)
                report = asyncio.run(run(arguments, directory, f"http://127.0.0.1:{server.server_port}"))
            finally:
                server.shutdown()
                worker.join()
        arguments.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
