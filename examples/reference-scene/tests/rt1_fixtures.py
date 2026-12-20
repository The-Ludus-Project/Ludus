"""Frozen settings and synthetic scene inputs for the installed RT1 report."""
import struct

import acceptance
import check_capture
import check_medium
import compare_pbrt

VERSION = 1
# RGB distance <= absolute + relative * max(length(a), length(b)).
ROUTINE = (
    dict(name="emitter", bundle_sha256="43817f05ad4c0787d9ca8dde081ab25a9bbcadc14f139d78bc071e349bc93f0e",
         extent=8, samples=2, depth=1, seed=871, absolute=0, relative=0),
    dict(name="clear", bundle_sha256="eb45f59be9e81da3ff5917c250b659bb08d03d12ed3f01a2f136f4efce68c417",
         extent=4, samples=8, depth=1, seed=871, absolute=1e-5, relative=1e-5),
    dict(name="blocked", bundle_sha256="c6fdb8774123fe647e777724fe4c22bf09947e27f87c9e6eaedbf137bbd15d13",
         extent=4, samples=8, depth=1, seed=871, absolute=0, relative=0),
    dict(name="room", bundle_sha256="d8468487d87efc39c9e1ed76877b738ec188abaf1e34502a92411a3c2198d760",
         extent=12, samples=8, depth=4, seed=871, absolute=.002, relative=.0001),
)
STAIRCASE = dict(name="staircase2", extent=64, samples=32, depth=4, seed=871,
                 absolute=acceptance.NATIVE_ABSOLUTE, relative=acceptance.NATIVE_RELATIVE,
                 bundle_sha256="19ff7633bb1514f766b869047d9b3023488603f22c872284fe0869ee6cbc45de")
ROOM = compare_pbrt.HERE / "room.pbrt"


def receiver(blocked):
    # Camera rays hit |x|, |y| < .151 at z=0. All receiver-to-lamp segments cross
    # z=-.5 at .299 < x < .701, |y| < .201. The black blocker misses the camera.
    def plane(x, z, radius):
        return ((x - radius, -radius, z), (x - radius, radius, z),
                (x + radius, radius, z), (x + radius, -radius, z))

    surfaces = [("Receiver", plane(0, 0, 1), .6, 0), ("Lamp", plane(1, -1, .25), 0, 8)]
    if blocked:
        surfaces.append(("Blocker", plane(.5, -.5, .25), 0, 0))
    count = len(surfaces)
    data = bytearray(b"LUSCN01\0")
    data += struct.pack("<5I10f", check_medium.VERSION, count, count, 0, count, 0, 0, -3, 0, 0, 0, 0, 1, 0, .1)
    for name, _, albedo, emission in surfaces:
        data += check_medium.material(name, (emission,) * 3, check_medium.EMISSION_TWO_SIDED if emission else 0,
                                      int(bool(emission)), check_medium.DIFFUSE, (albedo,) * 3, (0,) * 3)
    for _, corners, _, _ in surfaces:
        data += check_medium.mesh([corners])
    for index in range(count):
        data += struct.pack("<2I12fQ", index, index, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, index + 1)
    data += struct.pack("<4I3f", 1, 0, 0, 0, 0, 0, 0)
    return data


def prepare(case, directory, binary, staircase):
    name = case["name"]
    if name == "staircase2":
        data, counts, manifest = acceptance.read_bundle(staircase)
        if not manifest or acceptance.digest(data) != case["bundle_sha256"]:
            raise ValueError("Expected the frozen Staircase2 bundle and manifest. Re-run ludus-cook cook.")
        return staircase, counts
    if name == "room":
        cook = binary.with_name("reference_scene_cook" + binary.suffix)
        return compare_pbrt.cook_room(cook, ROOM.read_text(), directory), None
    bundle = directory / "cooked"
    bundle.mkdir()
    data = check_capture.fixture() if name == "emitter" else receiver(name == "blocked")
    (bundle / "scene.luscn").write_bytes(data)
    return bundle, None
