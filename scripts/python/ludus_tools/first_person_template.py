"""The First Person project template: the minimal project plus one playable room.

The room uses only the built-in first-person player: walking, jumping and one
native On Interact switch. It needs no script package, imported asset or
optional provider, so a project plays as created and packages in Release.

Positions are World metres with +Y up. A spawn with no rotation looks along -Z.
"""

from __future__ import annotations

import json

WORLD_RELPATH = "worlds/first-room.world.json"
PLAY_START_RELPATH = "ludus.start.json"
GUIDE_RELPATH = "FIRST_PERSON.md"
SPAWN = "player.spawn"
DESTINATION = "exit.marker"
PRACTICE_OBSTACLE = "practice.block"
JUMP_BARRIER = "jump.barrier"
SWITCH = "exit.switch"
LAMP = "exit.lamp"

EYE_HEIGHT = 1.6
WALK_SPEED = 4
ROOM_WIDTH = 8
ROOM_BACK_Z = 2
ROOM_FRONT_Z = -14
WALL_HEIGHT = 3
WALL_THICKNESS = 0.3
SWITCH_REACH = 2
# The Sky's height is its ground, and a surface below that ground gets no Sun. A floor at the same height would
# flicker between the two, so the ground lies under the room.
SKY_GROUND_Y = -1
# The switch sits on the front face of the destination marker.
SWITCH_POSITION = (0, 1.2, -11.84)

WALL_COLOR = (0.55, 0.57, 0.6)
FLOOR_COLOR = (0.35, 0.36, 0.38)
OBSTACLE_COLOR = (0.85, 0.55, 0.15)
DESTINATION_COLOR = (0.1, 0.75, 0.35)
SWITCH_COLOR = (0.95, 0.85, 0.2)


def make_transform(position: tuple, scale: tuple = (1, 1, 1), rotation: tuple = (0, 0, 0)) -> dict:
    """Return a Transform component from metres and degrees."""
    return dict(zip(("x", "y", "z", "rx", "ry", "rz", "sx", "sy", "sz"), (*position, *rotation, *scale)))


def make_block(key: str, name: str, position: tuple, scale: tuple, color: tuple, *, mesh: str = "mesh.cube",
               is_solid: bool = True) -> dict:
    """Return a built-in mesh entity that blocks the player when ``is_solid``."""
    red, green, blue = color
    components = {
        "transform": make_transform(position, scale),
        "renderable": {"mesh": mesh, "texture": "", "visible": True, "r": red, "g": green, "b": blue},
    }
    if is_solid:
        components["staticCollider"] = {}
    return {"id": key, "name": name, "components": components}


def make_light(key: str, name: str, kind: str, position: tuple, intensity: float, *, rotation: tuple = (0, 0, 0),
               color: tuple = (1, 1, 1), starts_off: bool = False) -> dict:
    """Return an enabled Light entity."""
    red, green, blue = color
    light = {"kind": kind, "enabled": True, "r": red, "g": green, "b": blue, "intensity": intensity, "range": 10,
             "innerAngle": 25, "outerAngle": 30}
    if starts_off:
        light["startsOffInPlay"] = True
    return {"id": key, "name": name,
            "components": {"transform": make_transform(position, rotation=rotation), "light": light}}


def make_sky(sun: str, key: str = "room.sky", name: str = "Sky") -> dict:
    """Return a clear Atmosphere lit by ``sun``. Its light fills the surfaces the Sun does not reach."""
    return {"id": key, "name": name, "components": {
        "transform": make_transform((0, SKY_GROUND_Y, 0)),
        "atmosphere": {"preset": "Earth clear sky", "sun": sun, "solarRadius": 0.26786, "stars": False, "moon": ""},
    }}


def make_room_shell(front_z: float = ROOM_FRONT_Z) -> list[dict]:
    """Return the floor and four walls of a room that starts behind the spawn and ends at ``front_z``."""
    depth = ROOM_BACK_Z - front_z
    middle_z = (ROOM_BACK_Z + front_z) / 2
    side_x = ROOM_WIDTH / 2
    wall_y = WALL_HEIGHT / 2
    return [
        make_block("room.floor", "Floor", (0, 0, middle_z), (ROOM_WIDTH, 1, depth), FLOOR_COLOR, mesh="mesh.plane"),
        make_block("room.wall.left", "Left Wall", (-side_x, wall_y, middle_z),
                   (WALL_THICKNESS, WALL_HEIGHT, depth), WALL_COLOR),
        make_block("room.wall.right", "Right Wall", (side_x, wall_y, middle_z),
                   (WALL_THICKNESS, WALL_HEIGHT, depth), WALL_COLOR),
        make_block("room.wall.back", "Back Wall", (0, wall_y, ROOM_BACK_Z),
                   (ROOM_WIDTH, WALL_HEIGHT, WALL_THICKNESS), WALL_COLOR),
        make_block("room.wall.front", "Front Wall", (0, wall_y, front_z),
                   (ROOM_WIDTH, WALL_HEIGHT, WALL_THICKNESS), WALL_COLOR),
    ]


def make_spawn(key: str = SPAWN, name: str = "Player Spawn", position: tuple = (0, EYE_HEIGHT, 0)) -> dict:
    """Return a First Person Player at an eye position."""
    return {"id": key, "name": name,
            "components": {"transform": make_transform(position), "firstPersonPlayer": {"speed": WALK_SPEED}}}


def make_switch() -> dict:
    """Return the native switch. It has no collider, so its own surface never hides it from the player."""
    entity = make_block(SWITCH, "Exit Switch", SWITCH_POSITION, (0.3, 0.3, 0.1), SWITCH_COLOR, is_solid=False)
    entity["components"]["onInteract"] = {"action": "Toggle Light", "light": LAMP, "reach": SWITCH_REACH}
    return entity


def make_world() -> dict:
    """Return the starter World.

    The practice block stands beside the route, on open floor: a missed jump
    lands on that floor, and the block can be ignored. The barrier crosses the
    whole room at a height the player cannot step over, so the same jump is
    needed there. The marker behind it is visible from the spawn.
    """
    return {
        "version": 1,
        "schema": "ludus.world.default.v1",
        "entities": [
            *make_room_shell(),
            make_block(PRACTICE_OBSTACLE, "Practice Block (optional jump)", (-2.2, 0.25, -3), (1.4, 0.5, 1),
                       OBSTACLE_COLOR),
            make_block(JUMP_BARRIER, "Jump Barrier", (0, 0.3, -7), (ROOM_WIDTH, 0.6, 0.3), OBSTACLE_COLOR),
            make_block(DESTINATION, "Exit Marker", (0, 1.25, -12.4), (1, 2.5, 1), DESTINATION_COLOR),
            make_switch(),
            make_light("room.sun", "Sun", "directional", (0, 5, 0), 3, rotation=(-50, 30, 0)),
            make_sky("room.sun"),
            make_light(LAMP, "Exit Lamp", "point", (0, 2.6, -10.6), 60, color=(1, 0.85, 0.6), starts_off=True),
            make_spawn(),
        ],
    }


def make_play_start(world: str = WORLD_RELPATH, spawn: str = SPAWN) -> dict:
    """Return the saved Play start, in the field order the Editor writes."""
    return {"version": 1, "world": world, "controller": "firstPerson", "spawn": spawn, "renderer": "raster"}


GUIDE = """# First Person starter

Choose **Play** in the Editor. Play starts `worlds/first-room.world.json` at **Player Spawn**.

| Input | Action |
| --- | --- |
| Click the view, or Enter | Capture the pointer |
| Mouse | Look |
| W, A, S, D | Walk |
| Space | Jump |
| E | Use the yellow switch when you are near it |
| Escape, or Shift+F1 | Release the pointer |

Walk to the green marker at the far end. Jump over the orange barrier on the way, then press E at the yellow
switch to turn the lamp on. The orange block on the left is a practice jump: you can skip it, and a missed jump
leaves you on the same floor.

Move **Player Spawn** in the World to change where Play and an exported game start. Built-in Play and
**macos-world-release** packages run on macOS.
"""


def template_files() -> list[tuple[str, str]]:
    """Return the project-relative path and text of every file this template adds to the minimal project."""
    return [
        (WORLD_RELPATH, json.dumps(make_world(), indent=2) + "\n"),
        (PLAY_START_RELPATH, json.dumps(make_play_start(), indent=2) + "\n"),
        (GUIDE_RELPATH, GUIDE),
    ]
