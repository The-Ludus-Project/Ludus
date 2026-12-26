"""Generate and serve the isolated browser audio acceptance package."""

import argparse
from functools import partial
import hashlib
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import math
from pathlib import Path
import shutil
import struct
import wave


PAGE_ASSETS = ("index.html", "demo.js", "capture.js")
DOCUMENTS = ("catalog.json", "theme.json", "impact.json")
SOUNDS = ("music.wav", "effect.flac")
MUSIC_RATE = 48000
TONE_DIVISOR = 10
EFFECT_RATE = 44100
RUNTIME_ASSETS = ("browser-audio.js", "browser-audio.wasm")
LICENSE_PATHS = ("licenses/Ludus.txt", "licenses/miniaudio.txt", "licenses/Emscripten.txt", "licenses/yyjson.txt")
PACKAGE_ASSETS = (*PAGE_ASSETS, *DOCUMENTS, *SOUNDS, *RUNTIME_ASSETS, *LICENSE_PATHS)
ROOT = Path(__file__).resolve().parents[2]
DEFAULT_PACKAGE = ROOT / "out/build/web-emscripten-audio-development/apps/browser_audio/package"
HEADERS = {
    "Cross-Origin-Opener-Policy": "same-origin",
    "Cross-Origin-Embedder-Policy": "require-corp",
    "Cross-Origin-Resource-Policy": "same-origin",
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def tone(rate, frequency, amplitude):
    return [round(amplitude * 32768 * math.sin(math.tau * frequency * frame / rate))
            for frame in range(rate // TONE_DIVISOR)]


def crc(data, width, polynomial):
    mask = (1 << width) - 1
    value = 0
    for byte in data:
        value ^= byte << (width - 8)
        for _ in range(8):
            high_bit = value >> (width - 1)
            value = ((value << 1) ^ (polynomial if high_bit else 0)) & mask
    return value


def write_effect(path):
    # Thanks to van Beurden and Weaver, RFC 9639 §§8.2 and 9, for the format
    # of this fixture's STREAMINFO and single 16-bit verbatim mono frame.
    # https://www.rfc-editor.org/rfc/rfc9639.html
    samples = tone(EFFECT_RATE, 880, 0.125)
    block_size = len(samples)
    header = bytes.fromhex("fff8700800") + struct.pack(">H", block_size - 1)
    frame = header + bytes([crc(header, 8, 0x07), 0x02]) + struct.pack(f">{block_size}h", *samples)
    frame += struct.pack(">H", crc(frame, 16, 0x8005))
    frame_size = len(frame).to_bytes(3, "big")
    rate_channels_depth_and_samples = (EFFECT_RATE << 44) | (15 << 36) | block_size
    pcm_checksum = hashlib.md5(struct.pack(f"<{block_size}h", *samples), usedforsecurity=False).digest()
    stream_info = (struct.pack(">HH", block_size, block_size) + frame_size * 2
                   + struct.pack(">Q", rate_channels_depth_and_samples) + pcm_checksum)
    path.write_bytes(b"fLaC" + bytes.fromhex("80000022") + stream_info + frame)


def package(destination, source, toolchain, sdk_license):
    for name in PAGE_ASSETS:
        shutil.copyfile(source / name, destination / name)
    samples = tone(MUSIC_RATE, 440, 0.25)
    with wave.open(str(destination / "music.wav"), "wb") as audio:
        audio.setparams((1, 2, MUSIC_RATE, len(samples), "NONE", "not compressed"))
        audio.writeframes(struct.pack(f"<{len(samples)}h", *samples))
    write_effect(destination / "effect.flac")
    catalog = {"version": 1, "resources": [
        {"id": "music/theme", "kind": "music", "path": "theme.json"},
        {"id": "sound/impact", "kind": "sound", "path": "impact.json"},
        {"id": "source/theme", "kind": "audio-source", "path": "music.wav"},
        {"id": "source/impact", "kind": "audio-source", "path": "effect.flac"},
    ]}
    music = {"version": 1, "id": "music/theme", "source": "source/theme", "bus": "music",
             "priority": 6, "gain": 1, "loop": {"enabled": True, "begin_frame": 0, "end_frame": len(samples)}}
    effect = {"version": 1, "id": "sound/impact", "variations": ["source/impact"], "bus": "sfx",
              "priority": 4, "group": "default", "gain": 0.5, "rate": 1,
              "loop": {"enabled": True, "begin_frame": 0, "end_frame": EFFECT_RATE // TONE_DIVISOR},
              "spatial": {"mode": "none", "min_distance": 1, "max_distance": 100},
              "policy": {"cooldown_ms": 0, "suppress_while_active": False}}
    for name, document in zip(DOCUMENTS, (catalog, music, effect), strict=True):
        (destination / name).write_text(json.dumps(document, indent=2) + "\n")
    (destination / "licenses").mkdir(exist_ok=True)
    license_sources = (ROOT / "LICENSE", ROOT / "third_party/miniaudio/LICENSE-MIT-0.txt", sdk_license,
                       ROOT / "third_party/yyjson/LICENSE")
    for path, origin in zip(LICENSE_PATHS, license_sources, strict=True):
        shutil.copyfile(origin, destination / path)
    lock = json.loads(toolchain.read_text())
    report = {
        "schema": 1,
        "emscripten": lock["emscripten"],
        "sdkRevision": lock["sdk_revision"],
        "entry": "index.html",
        "roles": {
            "catalog": "catalog.json",
            "page": "index.html",
            "main": "browser-audio.js",
            "worker": "browser-audio.js",
            "worklet": "browser-audio.js",
            "wasm": "browser-audio.wasm",
            "testPcmTap": "capture.js",
        },
        "requiredHeaders": HEADERS,
        "files": [
            {"path": name, "bytes": (destination / name).stat().st_size, "sha256": digest(destination / name)}
            for name in PACKAGE_ASSETS
        ],
    }
    (destination / "manifest.json").write_text(json.dumps(report, indent=2) + "\n")


def verify(directory):
    manifest = json.loads((directory / "manifest.json").read_text())
    if tuple(entry["path"] for entry in manifest["files"]) != PACKAGE_ASSETS:
        raise ValueError("browser audio manifest does not enumerate the expected package")
    for entry in manifest["files"]:
        path = directory / entry["path"]
        if path.stat().st_size != entry["bytes"] or digest(path) != entry["sha256"]:
            raise ValueError(f"browser audio package does not match its manifest: {path.name}")


class PackageHandler(SimpleHTTPRequestHandler):
    extensions_map = {**SimpleHTTPRequestHandler.extensions_map,
                      ".wasm": "application/wasm", ".js": "text/javascript",
                      ".wav": "audio/wav", ".flac": "audio/flac"}

    def __init__(self, *args, isolated, **kwargs):
        self.isolated = isolated
        super().__init__(*args, **kwargs)

    def end_headers(self):
        if self.isolated:
            for name, value in HEADERS.items():
                self.send_header(name, value)
        self.send_header("Cache-Control", "no-store")
        super().end_headers()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    make = commands.add_parser("package")
    make.add_argument("directory", type=Path)
    make.add_argument("source", type=Path)
    make.add_argument("toolchain", type=Path)
    make.add_argument("sdk_license", type=Path)
    serve = commands.add_parser("serve")
    serve.add_argument("--directory", type=Path, default=DEFAULT_PACKAGE)
    serve.add_argument("--port", type=int, default=8080)
    serve.add_argument("--without-isolation", action="store_true")
    args = parser.parse_args()
    if args.command == "package":
        package(args.directory, args.source, args.toolchain, args.sdk_license)
    else:
        verify(args.directory)
        handler = partial(PackageHandler, directory=args.directory, isolated=not args.without_isolation)
        with ThreadingHTTPServer(("127.0.0.1", args.port), handler) as server:
            print(f"http://127.0.0.1:{server.server_port}", flush=True)
            server.serve_forever()


if __name__ == "__main__":
    main()
