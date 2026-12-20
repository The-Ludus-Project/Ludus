"""Qualify native Vorbis import with an original, redistributable stereo bed."""

import array
import json
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import wave

RATE = 48000
FRAMES = 96000
BEGIN = 12013
END = 81017
LOOP = {"enabled": True, "begin_frame": BEGIN, "end_frame": END}
PACKAGER = Path(__file__).resolve().parents[3] / "scripts/package-audio-content"


def make_bed(path, frequency, frames=FRAMES, rate=RATE):
    # Two slowly moving pitches distinguish channels and adjacent loop positions.
    pcm = bytearray()
    for frame in range(frames):
        time = frame / rate
        phase = math.tau * time
        pcm.extend(struct.pack("<hh", int(7800 * math.sin(phase * (frequency + time))),
                               int(6100 * math.sin(phase * (233 - 2 * time)))))
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "s16le", "-ar", str(rate), "-ac", "2",
                    "-i", "pipe:0", "-metadata", "LOOPSTART=42", "-metadata", "LOOPEND=75",
                    "-c:a", "libvorbis", "-f", "ogg", path], input=pcm, check=True)


def read_wave(path):
    with wave.open(str(path)) as source:
        shape = (source.getnchannels(), source.getframerate(), source.getnframes(), source.getsampwidth())
        if shape != (2, RATE, FRAMES, 2):
            raise ValueError(f"Unexpected stereo format or decoded length for {path}: {shape}")
        return array.array("h", source.readframes(FRAMES))


def check_conversion(root, source):
    resources = json.loads((root / "catalog.json").read_text())["resources"]
    entry, = [item for item in resources if item["id"] == "source/bed"]
    artifact = root / entry["path"]
    if entry["kind"] != "audio-source" or artifact.suffix != ".wav":
        raise ValueError("Expected a registered WAV under source/bed")
    # The editor explicitly selects FFmpeg's native decoder. Use Xiph's
    # independent libvorbis implementation for the reference.
    reference = source.with_suffix(".wav")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-c:a", "libvorbis", "-i", source,
                    "-c:a", "pcm_s16le", reference], check=True)
    expected = read_wave(reference)
    actual = read_wave(artifact)
    error = max(abs(a - b) for a, b in zip(actual, expected, strict=True))
    if error > 2:
        raise ValueError(f"Decoded PCM differs from libvorbis by {error} counts")
    print(f"{artifact.name}: stereo {RATE} Hz, {FRAMES} frames, maximum PCM16 error {error}")
    return artifact, expected


def audition(fixture, root, expected):
    capture = root.parent / "mix.f32"
    result = subprocess.run([fixture, "audition", root, capture], cwd=root.parent, check=True,
                            stderr=subprocess.PIPE, text=True, env={**os.environ, "PATH": ""})
    print(result.stderr.strip())
    if f"loop {BEGIN} {END}" not in result.stderr:
        raise ValueError("The music lease lost its authored loop")
    samples = array.array("f", capture.read_bytes())
    if len(samples) <= 2 * FRAMES:
        raise ValueError("Capture did not pass the original end")
    # Exclude the stream's start fade. Compare both channels, including the
    # samples immediately before and after every wrap, to the independent decode.
    for frame in range(512, len(samples) // 2):
        index = frame if frame < END else BEGIN + (frame - END) % (END - BEGIN)
        for channel in range(2):
            sample = samples[2 * frame + channel]
            if not math.isfinite(sample) or abs(sample * 32768 - expected[2 * index + channel]) > 2:
                raise ValueError(f"Stream mismatch at frame {frame}, channel {channel}, source frame {index}")


def qualify(fixture, validator, workspace):
    root = workspace / "content"
    root.mkdir()
    source = workspace / "ambience.OGG"
    command = [fixture, "import", root, source]
    make_bed(source, 163)
    subprocess.run(command, check=True)
    original, _ = check_conversion(root, source)
    original_bytes = original.read_bytes()
    music = {"version": 1, "id": "music/bed", "source": "source/bed", "bus": "master",
             "priority": 6, "gain": 1, "loop": LOOP}
    definition = root / "music.json"
    definition.write_text(json.dumps(music))
    catalog = root / "catalog.json"
    document = json.loads(catalog.read_text())
    document["resources"].append({"id": "music/bed", "kind": "music", "path": "music.json"})
    catalog.write_text(json.dumps(document))

    make_bed(source, 191)
    subprocess.run(command, check=True)
    edited, expected = check_conversion(root, source)
    if original == edited or original.read_bytes() != original_bytes or json.loads(definition.read_text()) != music:
        raise ValueError("Reimport failed to preserve the old artifact and authored definition")
    accepted = {path: path.read_bytes() for path in root.rglob("*") if path.is_file()}

    def reject(message, **options):
        result = subprocess.run(command, stderr=subprocess.PIPE, text=True, **options)
        if result.returncode != 1 or message not in result.stderr:
            raise ValueError(f"Expected {message!r}, got {result.returncode}: {result.stderr}")
        if accepted != {path: path.read_bytes() for path in root.rglob("*") if path.is_file()}:
            raise ValueError("Failed reimport changed the accepted project")

    reject("Install ffmpeg", env={**os.environ, "PATH": ""})
    encoded = source.read_bytes()
    source.write_bytes(encoded[:-1])
    reject("incomplete Ogg")
    source.write_bytes(encoded + encoded)
    reject("single 48 kHz")
    source.write_bytes(encoded[:-1] + bytes([encoded[-1] ^ 1]))
    reject("could not decode")
    make_bed(source, 191, rate=44100)
    reject("single 48 kHz")
    make_bed(source, 191, frames=64000)
    reject(f"at least {END} frames")
    audition(fixture, root, expected)

    release = workspace / "release"
    subprocess.run([sys.executable, PACKAGER, "--validator", validator, "--content", root,
                    "--output", release, "music/bed"], check=True)
    revision = release / json.loads((release / "current.json").read_text())["path"]
    archive = shutil.make_archive(str(workspace / "bed"), "zip", revision)
    shutil.rmtree(root)
    shutil.rmtree(release)
    source.unlink()
    source.with_suffix(".wav").unlink()
    extraction = workspace / "extracted"
    shutil.unpack_archive(archive, extraction)
    files = {path.relative_to(extraction) for path in extraction.rglob("*") if path.is_file()}
    if files != {Path("catalog.json"), Path("manifest.json"), Path("music.json"), edited.relative_to(root)}:
        raise ValueError(f"Unexpected package closure: {files}")
    audition(fixture, extraction, expected)


def main():
    fixture, validator = (Path(argument).resolve(strict=True) for argument in sys.argv[1:])
    if not shutil.which("ffmpeg") or any("libvorbis" not in subprocess.check_output(
            ["ffmpeg", "-v", "error", option], text=True) for option in ("-decoders", "-encoders")):
        print("Vorbis qualification needs FFmpeg with libvorbis encoding and decoding")
        return 77
    with tempfile.TemporaryDirectory(prefix="ludus-vorbis-") as temporary:
        qualify(fixture, validator, Path(temporary))
    return 0


if __name__ == "__main__":
    sys.exit(main())
