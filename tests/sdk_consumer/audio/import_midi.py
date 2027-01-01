"""Publish original cues through the installed command, then package and play them.

Usage: import_midi.py LUDUS_MIDI MIDI_PUBLISH [CONTENT_VALIDATOR [AUDIO_SAMPLE]]

Starts from an empty directory. The validator enables the packaging stage, and the
sample also plays the package. Digests and keys are recomputed here, independently of
the engine.
"""

import argparse
import array
import hashlib
import json
from pathlib import Path
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import wave


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
RATE = 48000
START_RAMP = 240  # The mixer fades every voice in over 5 ms.
ARC_FRAMES, ARC_LOOP = 60000, (24000, 42000)
SUCCESS, FAILED, RETRY = 0, 1, 3


def check(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def read_fixture(name: str) -> bytes:
    source = (HERE / "midi_fixture.h").read_text(encoding="utf-8")
    body = source.split(name + "{{", 1)[1].split("}}", 1)[0]
    return bytes(ord(token[1]) if token[0] == "'" else int(token, 0)
                 for token in re.findall(r"'.'|0x[0-9a-f]+|\d+", body))


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def compute_key(recipe: dict) -> str:
    """Hash the documented encoding: u64 integers, and length-prefixed text and digests."""
    digest = hashlib.sha256()

    def add(value: int | str | bytes) -> None:
        if isinstance(value, int):
            digest.update(struct.pack("<Q", value))
            return
        data = value.encode() if isinstance(value, str) else value
        digest.update(struct.pack("<Q", len(data)) + data)

    bank, output = recipe["bank"], recipe["output"]
    samples = [field for row in bank["samples"] for field in (row["path"], bytes.fromhex(row["sha256"]))]
    for field in ["ludus-midi-recipe", recipe["version"], bytes.fromhex(recipe["score"]), bank["name"],
                  bytes.fromhex(bank["sha256"]), len(bank["samples"]), *samples, len(recipe["overrides"]),
                  recipe["channels"], recipe["gain"], recipe["renderer"], output["rate"], output["channels"],
                  output["bits"], recipe["frames"], bytes.fromhex(recipe["wav"])]:
        add(field)
    return digest.hexdigest()


class Project:
    def __init__(self, root: Path, tool: Path) -> None:
        self.root, self.tool = root, tool
        (root / "content").mkdir(parents=True)
        for name in ("ARC", "PULSE"):
            (root / f"{name.lower()}.mid").write_bytes(read_fixture(name))
        (root / "samples").mkdir()
        with wave.open(str(root / "samples/tone.wav"), "wb") as sample:
            sample.setparams((1, 2, RATE, 0, "NONE", ""))
            sample.writeframes(struct.pack("<256h", *(200 * (i % 64 - 32) for i in range(256))))
        patch = dict(sample="samples/tone.wav", bank=0, channel=0, drum=False, root=60, gain=400,
                     attack=8, release=64, begin=0, end=256)
        (root / "bank.json").write_text(json.dumps(dict(
            version=1, rate=RATE, origin="Ludus test tone", terms="MIT",
            patches=[dict(patch, number=number) for number in (0, 41)])), encoding="utf-8")

    def run(self, *arguments: str, expected: int = SUCCESS) -> str:
        result = subprocess.run([self.tool, "import", *arguments], cwd=self.root, capture_output=True,
                                text=True, timeout=30)
        check(result.returncode == expected, f"{arguments}: {result.returncode}\n{result.stdout}{result.stderr}")
        return result.stdout + result.stderr

    def catalog(self) -> bytes | None:
        path = self.root / "content/catalog.json"
        return path.read_bytes() if path.exists() else None

    def revision(self, source: str) -> Path:
        rows = {row["id"]: row["path"] for row in json.loads(self.catalog() or b"")["resources"]}
        return (self.root / "content" / rows[source]).parent

    def verify(self, source: str) -> dict:
        """Check a published revision without the engine."""
        directory = self.revision(source)
        recipe = json.loads((directory / "recipe.json").read_text(encoding="utf-8"))
        audio = (directory / "mix.wav").read_bytes()
        check(compute_key(recipe) == directory.name, "Recipe key differs from its directory")
        check(sha(audio) == recipe["wav"] and sha((directory / "score.mid").read_bytes()) == recipe["score"],
              "Saved score or audio differs from its recipe")
        for row in recipe["bank"]["samples"]:
            check(sha((directory / "bank" / row["path"]).read_bytes()) == row["sha256"], "Sample snapshot differs")
        if recipe["bank"]["samples"]:
            check(sha((directory / "bank/bank.json").read_bytes()) == recipe["bank"]["sha256"], "Bank differs")
        with wave.open(str(directory / "mix.wav"), "rb") as cue:
            check((cue.getnchannels(), cue.getsampwidth(), cue.getframerate(), cue.getnframes())
                  == (2, 2, RATE, recipe["frames"]), "WAV format or frame count differs")
        text = json.dumps(recipe)
        check(str(self.root) not in text and "time" not in text, "Recipe records host state")
        return recipe


def write_music(project: Project, source: str, loop: tuple[int, int]) -> None:
    content = project.root / "content"
    music = dict(version=1, id="music/theme", source=source, bus="music", priority=6, gain=1,
                 loop=dict(enabled=True, begin_frame=loop[0], end_frame=loop[1]))
    (content / "theme.json").write_text(json.dumps(music), encoding="utf-8")
    catalog = json.loads(project.catalog() or b"")
    catalog["resources"] = [row for row in catalog["resources"] if row["id"] != "music/theme"]
    catalog["resources"].append(dict(id="music/theme", kind="music", path="theme.json"))
    (content / "catalog.json").write_text(json.dumps(catalog), encoding="utf-8")


def exercise_publication(tool: Path, publish: Path, root: Path) -> Project:
    project = Project(root / "first", tool)
    planned = project.run("arc.mid", "--id", "source/arc", "--bank", "bank.json", "--dry-run")
    check(project.catalog() is None and not any((project.root / "content").iterdir()), "Dry run wrote a file")
    project.run("arc.mid", "--id", "source/arc", "--bank", "bank.json")
    recipe = project.verify("source/arc")
    first = project.revision("source/arc")
    check(first.name in planned and recipe["frames"] >= ARC_FRAMES, "Dry run named another revision")

    # Every captured input can go stale. Each case leaves the catalog and directory alone.
    before = project.catalog()
    for edited in ("arc.mid", "bank.json", "samples/tone.wav"):
        original = (project.root / edited).read_bytes()
        subprocess.run([publish, "stale", "arc.mid", "bank.json", edited], cwd=project.root, check=True, timeout=30)
        check(project.catalog() == before, f"Stale {edited} changed the catalog")
        (project.root / edited).write_bytes(original)

    # Delete the authoring inputs, move the project and rebuild from its content alone.
    for name in ("bank.json", "samples", "arc.mid"):
        path = project.root / name
        shutil.rmtree(path) if path.is_dir() else path.unlink()
    moved = root / "moved project"
    project.root.rename(moved)
    project.root = moved
    first = project.revision("source/arc")
    check("identical audio" in project.run("--id", "source/arc"), "Rebuild changed the audio")
    check(project.catalog() == before, "Rebuild changed the catalog")

    # A short cue cannot replace the source below a saved loop end.
    write_music(project, "source/arc", ARC_LOOP)
    before = project.catalog()
    message = project.run("pulse.mid", "--id", "source/arc", expected=FAILED)
    check("42000" in message and "music/theme" in message and "validating" in message, message)
    check(project.catalog() == before, "Rejected replacement changed the catalog")
    write_music(project, "source/arc", (0, 24000))
    document = (moved / "content/theme.json").read_bytes()
    project.run("pulse.mid", "--id", "source/arc")
    check(project.revision("source/arc") != first and (first / "mix.wav").exists(), "Old revision was removed")
    check((moved / "content/theme.json").read_bytes() == document, "Import edited the Music document")
    project.verify("source/arc")

    # Ordinary audio keeps its own importer, and a damaged recipe is never rendered.
    catalog = json.loads(project.catalog() or b"")
    catalog["resources"].append(dict(id="source/file", kind="audio-source", path="file.wav"))
    (moved / "content/catalog.json").write_text(json.dumps(catalog), encoding="utf-8")
    project.run("pulse.mid", "--id", "source/file", expected=RETRY)
    for arguments in (["--id", "source/new"], ["pulse.mid"], ["pulse.mid", "--id", "Bad Id"],
                      ["pulse.mid", "--id", "source/new", "--gain", "1001"],
                      ["pulse.mid", "--id", "source/new", "--content", "missing"]):
        project.run(*arguments, expected=FAILED)
    (project.revision("source/arc") / "recipe.json").write_text("{}", encoding="utf-8")
    check("recipe.json" in project.run("--id", "source/arc", expected=FAILED), "Damaged recipe was not named")
    return project


def exercise_interruption(tool: Path, root: Path) -> int:
    """Kill imports at spread-out moments and through every partial revision, then retry."""
    complete = Project(root / "complete", tool)
    started = time.monotonic()
    complete.run("arc.mid", "--id", "source/arc", "--bank", "bank.json")
    duration = time.monotonic() - started
    revision = complete.revision("source/arc")
    files = sorted(path for path in revision.rglob("*") if path.is_file())
    relative = [path.relative_to(complete.root) for path in files]
    for count in range(len(files)):
        partial = Project(root / f"partial-{count}", tool)
        for path in relative[:count]:
            (partial.root / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(complete.root / path, partial.root / path)
        partial.run("arc.mid", "--id", "source/arc", "--bank", "bank.json")
        check(partial.catalog() == complete.catalog(), "Retry published another revision")
        partial.verify("source/arc")

    killed = 0
    attempts = 24
    project = Project(root / "killed", tool)
    for attempt in range(attempts):
        gain = str(1000 - attempt)
        before = project.catalog()
        process = subprocess.Popen([tool, "import", "arc.mid", "--id", "source/arc", "--bank", "bank.json",
                                    "--gain", gain], cwd=project.root, stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL)
        time.sleep(duration * attempt / attempts)
        process.send_signal(signal.SIGKILL)
        killed += process.wait(timeout=30) == -signal.SIGKILL
        if project.catalog() != before:
            project.verify("source/arc")
        leftover = project.root / "content/catalog.json.ludus-save"
        if leftover.exists():
            message = project.run("arc.mid", "--id", "source/arc", "--bank", "bank.json", "--gain", gain,
                                  expected=FAILED)
            check("catalog.json.ludus-save" in message, "Interrupted save was not explained")
            leftover.unlink()
        project.run("arc.mid", "--id", "source/arc", "--bank", "bank.json", "--gain", gain)
        check(project.verify("source/arc")["gain"] == int(gain), "Retry kept an older revision")
    check(killed > 0, "No import was interrupted")
    return killed


def read_playback(publish: Path, content: Path, frames: int, output: Path) -> array.array:
    subprocess.run([publish, "play", content, "music/theme", output.name, str(frames)], cwd=output.parent,
                   check=True, timeout=60)
    samples = array.array("f")
    samples.frombytes(output.read_bytes())
    return samples


def compare_playback(audio: Path, samples: array.array, loop: tuple[int, int]) -> float:
    """Require Music v1 to play the published PCM and repeat its loop without a gap."""
    with wave.open(str(audio), "rb") as cue:
        pcm = array.array("h", cue.readframes(cue.getnframes()))
    frames = len(samples) // 2
    length = loop[1] - loop[0]
    worst = 0.0
    for frame in range(frames):
        source = frame if frame < loop[1] else loop[0] + (frame - loop[1]) % length
        gain = min(1, (frame + 1) / (START_RAMP + 1))
        for channel in range(2):
            worst = max(worst, abs(samples[2 * frame + channel] - gain * pcm[2 * source + channel] / 32768))
    check(max(map(abs, samples)) > 0.05, "Playback is silent")
    check(worst < 1e-6, f"Playback differs from the published PCM by {worst}")
    return worst


def exercise_package(tool: Path, publish: Path, validator: Path, sample: Path | None, root: Path) -> None:
    project = Project(root / "release source", tool)
    content = project.root / "content"
    generator = ROOT / "examples/audio-content/generate_fixtures.py"
    subprocess.run([sys.executable, generator, content], check=True, timeout=30)
    project.run("arc.mid", "--id", "source/arc")
    project.verify("source/arc")
    write_music(project, "source/arc", ARC_LOOP)
    source = project.revision("source/arc") / "mix.wav"
    audio = source.read_bytes()
    frames = ARC_LOOP[1] + 2 * (ARC_LOOP[1] - ARC_LOOP[0])
    staged = read_playback(publish, content, frames, root / "staged.f32")
    compare_playback(source, staged, ARC_LOOP)
    result = subprocess.run([sys.executable, ROOT / "scripts/package-audio-content", "--validator", validator,
                             "--content", content, "--output", root / "release", "sound/impact", "music/theme"],
                            check=True, capture_output=True, text=True, timeout=60)
    package = Path(result.stdout.strip().splitlines()[-1])
    relative = source.relative_to(content)
    names = {path.relative_to(package).as_posix() for path in package.rglob("*") if path.is_file()}
    check(names == {"catalog.json", "manifest.json", "impact.json", "impact.wav", "theme.json", relative.as_posix()},
          f"Package holds other files: {sorted(names)}")
    check((package / relative).read_bytes() == audio, "Packaged audio differs from the staged audio")
    # Nothing from authoring remains when the package plays.
    shutil.rmtree(project.root)
    packaged = read_playback(publish, package, frames, root / "packaged.f32")
    check(packaged == staged, "Staged and packaged playback differ")
    compare_playback(package / relative, packaged, ARC_LOOP)
    if sample is not None:
        subprocess.run([sample, "--offline", package], check=True, timeout=60, stdout=subprocess.DEVNULL)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool", type=lambda text: Path(text).resolve(strict=True))
    parser.add_argument("publish", type=lambda text: Path(text).resolve(strict=True))
    parser.add_argument("validator", nargs="?", type=lambda text: Path(text).resolve(strict=True))
    parser.add_argument("sample", nargs="?", type=lambda text: Path(text).resolve(strict=True))
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory).resolve()
        exercise_publication(options.tool, options.publish, root)
        killed = exercise_interruption(options.tool, root)
        print(f"Interrupted {killed} imports")
        if options.validator is not None:
            exercise_package(options.tool, options.publish, options.validator, options.sample, root)
            print("Staged and packaged playback match the published PCM")


if __name__ == "__main__":
    main()
