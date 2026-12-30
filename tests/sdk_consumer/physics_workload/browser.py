"""Run the installed Wasm workload with an isolated Chrome profile and a high-resolution browser clock."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import errno
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

PAGE = b"""<!doctype html><meta charset="utf-8"><title>Physics workload</title>
<script>
const lines = [navigator.userAgent];
function finish(code) {
  fetch('/result', {method:'POST', body:JSON.stringify({code,lines})});
}
window.onerror = message => { lines.push(String(message)); finish(1); };
var Module = {
  print: line => lines.push(line),
  printErr: line => lines.push(line),
  onAbort: reason => { lines.push(String(reason)); finish(1); },
  onExit: finish
};
if (!crossOriginIsolated) throw new Error('Use an isolated loopback origin');
</script><script src="/physics_workload.js"></script>"""


@contextmanager
def temporary_profile(build: Path):
    profile = Path(tempfile.mkdtemp(dir=build)).resolve()
    try:
        yield profile
    finally:
        # A Chrome child can still write preferences just after the parent exits.
        deadline = time.monotonic() + 5
        while True:
            try:
                shutil.rmtree(profile)
                break
            except OSError as error:
                if error.errno != errno.ENOTEMPTY or time.monotonic() >= deadline:
                    raise
                time.sleep(0.1)


def run(browser: str, build: Path) -> None:
    assets = {"/": ("text/html", PAGE)}
    for suffix, mime in (("js", "text/javascript"), ("wasm", "application/wasm")):
        name = f"physics_workload.{suffix}"
        assets[f"/{name}"] = (mime, (build / name).read_bytes())
    result = None

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path not in assets:
                self.send_error(404)
                return
            mime, body = assets[self.path]
            self.send_response(200)
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            nonlocal result
            if self.path != "/result" or self.headers.get("Origin") != origin:
                self.send_error(403)
                return
            result = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            self.send_response(204)
            self.end_headers()

    with HTTPServer(("127.0.0.1", 0), Handler) as server, temporary_profile(build) as profile:
        origin = f"http://127.0.0.1:{server.server_port}"
        server.timeout = 1
        deadline = time.monotonic() + 180
        with subprocess.Popen([browser, "--headless", "--no-first-run", "--disable-background-networking",
                               f"--user-data-dir={profile}", origin]) as process:
            try:
                while result is None:
                    if process.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("No workload result. Check the browser log and the Wasm build.")
                    server.handle_request()
            finally:
                process.terminate()
    print(*result["lines"], sep="\n")
    if result["code"] != 0 or "P5 mesh=1 motion=1 dynamics=1 controls=1" not in result["lines"]:
        raise RuntimeError("Browser qualification failed, inspect the workload output above")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--browser", default="google-chrome")
    arguments = parser.parse_args()
    run(arguments.browser, arguments.build)
