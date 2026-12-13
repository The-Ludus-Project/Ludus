"""Write the prepared-World fixtures of the hosted World presentation tests.

Reuses the first-person player's cooked floor-and-wall builder, so GameHost and the player read the
same `.luplay` bytes. Writes the Raster World, a copy with a blue wall for the A/B reload trace, one
prepared for another renderer, and the built-in provider's authored document for each World.
"""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "apps" / "first_person_player" / "tests"))
import native_fixture  # noqa: E402

WORLDS = {
    "world.luplay": dict(color=(180, 130, 70, 255)),
    "world-b.luplay": dict(color=(40, 90, 200, 255)),
    "world-path.luplay": dict(renderer="path"),
}


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: make_world_fixture.py <output directory>")
    output = Path(sys.argv[1])
    output.mkdir(parents=True, exist_ok=True)
    for name, options in WORLDS.items():
        world = output / name
        native_fixture.make_fixture(world, **options)
        document = dict(preparedWorld=str(world.resolve()), spawn="start")
        (output / (world.stem + ".provider.json")).write_text(json.dumps(document) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
