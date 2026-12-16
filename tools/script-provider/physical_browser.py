"""Run the hashed S6 Wasm fixture in a physical browser and record its evidence.

The page reports its exit status and log lines back to this server. The same
inspection as the native, Node and Chromium runs applies, and the observed
outcomes must match the Node evidence recorded for the same artifact.
"""
import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import os
import re
import shlex
import shutil
import socket
import subprocess
import sys
import threading
import time

from verify_safety import CASES, inspect_output

ARTIFACTS = ('ludus_behavior_safety.js', 'ludus_behavior_safety.wasm')
SERVED = re.compile(r'[\w.-]+')
CONTENT_TYPES = {'.wasm': 'application/wasm', '.js': 'application/javascript', '.html': 'text/html'}
MAX_REPORT_BYTES = 4 * 1024 * 1024
# The scenario a new browser profile must execute and observe (behavior-s6.md).
SELECTED_SCENARIO = 'scenario=invoke-allocation-denial'


def check_artifacts(root, evidence):
    """The page must run exactly the artifact that Node and Chromium qualified."""
    if (evidence.get('execution'), evidence.get('system'), evidence.get('architecture')) != (
            'node-wasm', 'Emscripten', 'wasm32'):
        raise ValueError('artifact evidence is not the Node Wasm qualification record')
    if list(evidence.get('cases', [])) != list(CASES):
        raise ValueError('artifact evidence names a different safety case list')
    for name in ARTIFACTS:
        actual = hashlib.sha256((root / name).read_bytes()).hexdigest()
        if actual != evidence['artifacts'].get(name):
            raise ValueError(f'changed qualified artifact: {name}')


def compare_report(report, evidence):
    """Inspect a browser report and compare its outcomes with the Node record."""
    if report.get('exitCode') != '0' or report.get('abort') is not None:
        raise ValueError(f"browser run did not exit cleanly: exit={report.get('exitCode')} abort={report.get('abort')}")
    if report.get('errors'):
        raise ValueError('page errors: ' + '; '.join(report['errors']))
    record = inspect_output('\n'.join(report.get('logs', [])) + '\n')
    if (record['system'], record['architecture'], record['pointer_bits']) != ('Emscripten', 'wasm32', 32):
        raise ValueError('browser executed an unexpected target identity')
    if record['allocation_points'] != evidence['allocation_points']:
        raise ValueError('allocation sweeps differ from the Node run of the same artifact')
    if 'observations' in evidence and record['observations'] != evidence['observations']:
        raise ValueError('observed provider outcomes differ from the Node run of the same artifact')
    selected = [line for line in record['observations']['injection'] if line.startswith(SELECTED_SCENARIO)]
    if len(selected) != 1 or 'status=AllocationFailure' not in selected[0] or \
            'published=unchanged:yes' not in selected[0] or 'recovery=Completed' not in selected[0]:
        raise ValueError('the selected allocation denial did not execute and recover')
    return record, selected[0]


class Server(ThreadingHTTPServer):
    # Dual-stack: a device can reach this host over the LAN or over its USB tunnel
    # (the CoreDevice link of an iOS device is IPv6 only).
    address_family = socket.AF_INET6
    daemon_threads = True

    def server_bind(self):
        self.socket.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        super().server_bind()

    def __init__(self, address, root):
        super().__init__(address, Handler)
        self.root = root
        self.report = None
        self.received = threading.Event()


class Handler(BaseHTTPRequestHandler):
    def log_message(self, message_format, *arguments):
        return

    def do_GET(self):
        name = self.path.split('?', 1)[0].lstrip('/') or 'index.html'
        path = self.server.root / name
        if SERVED.fullmatch(name) is None or path.is_file() is False:
            self.send_error(404)
            return
        data = path.read_bytes()
        self.send_response(200)
        self.send_header('Content-Type', CONTENT_TYPES.get(path.suffix, 'application/octet-stream'))
        self.send_header('Content-Length', str(len(data)))
        self.send_header('Cache-Control', 'no-store')
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        length = int(self.headers.get('Content-Length', '0'))
        if self.path != '/report' or length <= 0 or length > MAX_REPORT_BYTES or self.server.received.is_set():
            self.send_error(400)
            return
        try:
            self.server.report = json.loads(self.rfile.read(length))
        except ValueError:
            self.send_error(400)
            return
        self.send_response(204)
        self.end_headers()
        self.server.received.set()


def find_adb():
    sdk = os.environ.get('ANDROID_HOME') or os.environ.get('ANDROID_SDK_ROOT')
    if sdk and (Path(sdk) / 'platform-tools' / 'adb').is_file():
        return str(Path(sdk) / 'platform-tools' / 'adb')
    adb = shutil.which('adb')
    if adb is None:
        raise ValueError('adb is not installed; run ./init.sh --cli --android-only or set ANDROID_HOME')
    return adb


def launch(kind, url, device, application, port):
    if kind == 'android':
        if device is None:
            raise ValueError('--device-id is required to open a browser on an Android device')
        adb = find_adb()
        # The device reaches this host's port through USB, even when the Wi-Fi isolates clients.
        subprocess.run([adb, '-s', device, 'reverse', f'tcp:{port}', f'tcp:{port}'], check=True, capture_output=True)
        package = application or 'com.android.chrome'
        subprocess.run([adb, '-s', device, 'shell',
                        f'am start -a android.intent.action.VIEW -d {shlex.quote(url)} {shlex.quote(package)}'],
                       check=True, capture_output=True)
    elif kind == 'macos':
        subprocess.run(['open', '-a', application or 'Safari', url], check=True)
    elif kind == 'ios-safari':
        if device is None:
            raise ValueError('--device-id is required to open Safari on an iOS device')
        subprocess.run(['xcrun', 'devicectl', 'device', 'process', 'launch', '--device', device,
                        '--payload-url', url, 'com.apple.mobilesafari'], check=True, capture_output=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('artifact', type=Path, help='directory holding the behavior-s6-wasm CI artifact')
    parser.add_argument('--address', required=True,
                        help="address the browser uses to reach this host: a LAN address, or this host's "
                             'tunnel address to an iOS device (devicectl tunnelIPAddress, with ::2 for this host), '
                             'or 127.0.0.1 with --launch android')
    parser.add_argument('--port', type=int, default=8642)
    parser.add_argument('--browser', required=True, help='browser name and version, as the device reports it')
    parser.add_argument('--os', required=True, help='operating system name, version and build')
    parser.add_argument('--device', required=True, help='physical device model')
    parser.add_argument('--sdk-artifact', required=True, help='CI run or artifact URL of the hashed fixture')
    parser.add_argument('--chromium-result', type=Path, help='behavior-s6.json from the same CI run, to compare')
    parser.add_argument('--launch', choices=('none', 'macos', 'ios-safari', 'android'), default='none')
    parser.add_argument('--application',
                        help='macOS browser application for --launch macos (Safari by default), or Android package '
                             'for --launch android (com.android.chrome by default)')
    parser.add_argument('--device-id', help='devicectl identifier for --launch ios-safari, or adb serial for --launch android')
    parser.add_argument('--timeout', type=float, default=300)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    root = args.artifact.resolve()
    evidence = json.loads((root / 'safety-evidence.json').read_text())
    check_artifacts(root, evidence)
    chromium = json.loads(args.chromium_result.read_text()) if args.chromium_result else None
    if chromium is not None and (chromium.get('passed') is not True or chromium.get('artifacts') != evidence['artifacts']):
        raise ValueError('the Chromium result is not a passing run of the same artifact')
    server = Server(('::', args.port), root)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = f'[{args.address}]' if ':' in args.address else args.address
    url = f'http://{host}:{args.port}/index.html?report={int(time.time())}'
    print(f'S6 physical browser: open {url}', flush=True)
    try:
        launch(args.launch, url, args.device_id, args.application, args.port)
        if server.received.wait(args.timeout) is False:
            raise ValueError(f'no report within {args.timeout:.0f} s; the page must reach {url}')
    finally:
        server.shutdown()
        if args.launch == 'android':
            subprocess.run([find_adb(), '-s', args.device_id, 'reverse', '--remove', f'tcp:{args.port}'],
                           check=False, capture_output=True)
    report = server.report
    args.output.parent.mkdir(parents=True, exist_ok=True)
    # Keep the raw report beside the record so a rejected run can be diagnosed.
    args.output.with_suffix('.report.json').write_text(json.dumps(report, indent=2) + '\n')
    record, selected = compare_report(report, evidence)
    result = {
        'version': 1,
        'qualification': 'physical browser execution of the hashed S6 Wasm fixture',
        'browser': args.browser, 'os': args.os, 'device': args.device,
        'user_agent': report.get('userAgent'),
        'sdk_artifact': args.sdk_artifact,
        'artifacts': evidence['artifacts'],
        'cases': list(CASES),
        'allocation_points': record['allocation_points'],
        'observations': record['observations'],
        'selected_scenario': selected,
        'comparison': {
            'node': 'allocation points and observed outcomes match',
            'chromium': None if chromium is None else {'browser': chromium.get('browser'), 'passed': True,
                                                         'artifacts': 'identical'},
        },
        'logs': report.get('logs', []),
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n')
    print(f'S6 physical browser passed: {args.browser} on {args.device} ({args.os}); {selected}')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print('S6 physical browser qualification failed: ' + str(error), file=sys.stderr)
        raise SystemExit(1)
