"""Exercise a proposed LWDS layout against both frozen versions before publication."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    history = Path(__file__).resolve().parents[2] / "checkpoints"
    frozen = [history / "v1.json", history / "v2.json"]
    proposed = json.loads(frozen[-1].read_text())
    proposed["version"] = 3
    proposed["fields"].append([5, "Season", "uint8"])
    with tempfile.TemporaryDirectory() as directory:
        header = Path(directory) / "layout.h"
        definition = Path(directory) / "candidate.json"
        command = [sys.executable, history / "layout.py", header, *frozen, definition]
        definition.write_text(json.dumps(proposed))
        subprocess.run(command, check=True)
        accepted = header.read_bytes()
        proposed["fields"][-1][0] = 3
        definition.write_text(json.dumps(proposed))
        result = subprocess.run(command, capture_output=True, text=True)
        if (result.returncode == 0 or "LWDS.tombstone version 3: retired field ID 3" not in result.stderr
                or header.read_bytes() != accepted):
            sys.exit(f"retired-ID check failed: {result.stderr}")


if __name__ == "__main__":
    main()
