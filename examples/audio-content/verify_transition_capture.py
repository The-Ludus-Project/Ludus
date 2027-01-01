"""Run the installed consumer and independently locate its marker in exported PCM."""
import argparse
import array
from pathlib import Path
import subprocess
import sys
import tempfile
import wave

from generate_transition_fixture import BAR, MARKER_OFFSET, RATE


def verify(executable, content, output, accepted=None):
    with tempfile.TemporaryDirectory(dir=output.parent) as directory:
        if accepted is None:
            subprocess.run([executable, content, "--accepted"], check=True)
            raw = Path(directory) / "replacement.f32"
            subprocess.run([executable, content, raw], check=True)
            boundary = RATE
        else:
            raw = Path(directory) / "accepted.f32"
            subprocess.run([executable, content, "--accepted", directory], check=True)
            boundary = {"beat": RATE // 2, "bar": BAR}[accepted]
        samples = array.array("f")
        samples.frombytes(raw.read_bytes())
        staged = Path(directory) / "transition.wav"
        if accepted is not None and len(samples) != 2 * BAR * 2:
            raise ValueError("Expected two complete stereo bars for the listening trial")
        pcm = array.array("h", (round(max(-1.0, min(1.0, value)) * 32767) for value in samples))
        if sys.byteorder != "little":
            pcm.byteswap()
        with wave.open(str(staged), "wb") as rendered:
            rendered.setparams((2, 2, RATE, len(samples) // 2, "NONE", "not compressed"))
            rendered.writeframes(pcm.tobytes())

        with wave.open(str(staged), "rb") as rendered:
            pcm = array.array("h", rendered.readframes(rendered.getnframes()))
        if sys.byteorder != "little":
            pcm.byteswap()
        markers = [frame for frame, value in enumerate(pcm[1::2]) if value > 3276]
        if (markers != [boundary + MARKER_OFFSET] or max(pcm[:boundary * 2:2]) < 3276
                or max(pcm[boundary * 2::2]) < 3276):
            raise ValueError(f"Expected audio around the cut and one marker at {boundary + MARKER_OFFSET}, got {markers}")
        staged.replace(output)
    print(f"Rendered WAV marker frame {markers[0]} in {output}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    parser.add_argument("content")
    parser.add_argument("output", type=Path)
    parser.add_argument("--accepted", choices=("beat", "bar"),
                        help="Render only the saved cue and verify its expected timing")
    args = parser.parse_args()
    verify(args.executable, args.content, args.output, args.accepted)
