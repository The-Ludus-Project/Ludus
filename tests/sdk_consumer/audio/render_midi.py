"""Exercise the host command in an empty directory with only original, local inputs."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave


# Four original PCM16 samples, also encoded as a single FLAC frame with FFmpeg.
PCM = struct.pack("<hhhh", 12000, -12000, 16000, -16000)
FLAC = bytes.fromhex(
    "664c614380000022120012000000110000110bb800f000000004bd7e12d3ba066264"
    "2daecb355f7650c7fff86a0800032e030977d127d30600dd73"
)


def exercise(tool: Path, root: Path) -> None:
    def render(name: str, *options: str, success: bool = True) -> bytes:
        output = root / name
        previous = output.read_bytes() if output.exists() else None
        result = subprocess.run(
            [tool, "render", "cue.mid", name, *options], cwd=root, capture_output=True, timeout=15
        )
        if result.returncode != (0 if success else 1):
            raise RuntimeError(f"{name}: {result.returncode}, {result.stdout!r}, {result.stderr!r}")
        if not success:
            if (output.read_bytes() if output.exists() else None) != previous:
                raise RuntimeError(f"Rejected render modified {name}")
            return b""
        return output.read_bytes()

    # Format 0, one middle C at full velocity, released after four frames.
    (root / "cue.mid").write_bytes(
        bytes.fromhex("4d54686400000006000000015dc0 4d54726b0000000c 00903c7f 04803c00 00ff2f00")
    )
    starter = render("first.wav")
    if starter != render("second.wav", "starter-v1", "1000") or len(starter) != 44 + 4804 * 4:
        raise RuntimeError("Starter render changed or lost its release")
    render("first.wav", "starter-v1", "0", success=False)
    render("bad.wav", "starter-v1", "1001", success=False)
    (root / "tone.flac").write_bytes(FLAC)
    for name, channels, rate in [("tone.wav", 1, 48000), ("stereo.wav", 2, 48000), ("rate.wav", 1, 44100)]:
        with wave.open(str(root / name), "wb") as sample:
            sample.setparams((channels, 2, rate, 0, "NONE", ""))
            sample.writeframes(PCM)
    patch = dict(sample="tone.wav", bank=0, channel=0, drum=False, number=0, root=60,
                 gain=1000, attack=0, release=0, begin=0, end=0)
    bank = dict(version=1, rate=48000, origin="Ludus test vector", terms="MIT", patches=[patch])

    def save(**updates: object) -> None:
        (root / "bank.json").write_text(json.dumps({**bank, **updates}), encoding="utf-8")

    save()
    wav = render("project.wav", "bank.json")
    if wav[44:] != b"".join(PCM[i:i + 2] * 2 for i in range(0, len(PCM), 2)):
        raise RuntimeError("Project sample did not render at its root pitch")
    save(patches=[dict(patch, sample="tone.flac")])
    if render("lossless.wav", "bank.json") != wav:
        raise RuntimeError("WAV and FLAC differ")
    # Cover all program numbers in two banks, then the first inadmissible row.
    rows = [dict(patch, number=i % 128, bank=i // 128) for i in range(257)]
    save(patches=rows[:256])
    render("full.wav", "bank.json")
    save(patches=rows)
    render("oversize.wav", "bank.json", success=False)
    (root / "broken.wav").write_bytes(b"RIFF")
    for path in ["../tone.wav", "missing.wav", "broken.wav", "stereo.wav", "rate.wav"]:
        save(patches=[dict(patch, sample=path)])
        render("rejected.wav", "bank.json", success=False)
    for change in [{"version": 2}, {"terms": ""}, {"patches": [patch, patch]},
                   {"patches": [dict(patch, end=5)]}, {"patches": [dict(patch, root=128)]},
                   {"patches": [dict(patch, number=1)]}, {"patches": [dict(patch, extra=True)]},
                   {"patches": [dict(patch, channel=10)]}]:
        save(**change)
        render("rejected.wav", "bank.json", success=False)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        exercise(Path(sys.argv[1]).resolve(strict=True), Path(directory))
