"""Controlled brushed-metal glTF surfaces and their analytic direct response (issue 3139).

Each fixture has closed-form geometry, normals and brush directions, so its image under a directional light has an
independent answer: this module writes the GLB and evaluates that answer without calling Ludus. Every material is a
white pure metal, which removes Fresnel, and only authored tangents, never texture coordinates, define the brush.
docs/architecture/renderer-systems.md, "Controlled anisotropic surfaces", describes what each fixture isolates.
"""
import json
import math
import struct
import zlib

ROUGHNESS = 0.5
STRENGTH = 0.5
CYLINDER_RADIUS = 2.0
CYLINDER_HALF_HEIGHT = 2.2
CYLINDER_SEGMENTS = 128
# The patch is a 3 x 2 grid of cells: brushes at 0 and 90 degrees and an isotropic control, normal mapped above.
CELL_WIDTH = 3.0
CELL_HEIGHT = 2.2
CELL_BRUSH_DEGREES = (0.0, 90.0, None)
# Each mapped cell magnifies one whole map, so filtering stays on the finest level. The slopes change linearly.
MAP_EXTENT = 16
MAP_TILT_X = (0.05, 0.4)
MAP_TILT_Y = (0.1, 0.45)
TURNED_CHART_DEGREES = 37.0
TURNED_CHART_SCALE = (3.0, -0.4)
FIXTURES = ("cylinder", "cylinder-turned-chart", "patch")

GLB_MAGIC, GLB_JSON, GLB_BIN = 0x46546C67, 0x4E4F534A, 0x004E4942
FLOAT, UNSIGNED_INT = 5126, 5125
ARRAY_BUFFER, ELEMENT_ARRAY_BUFFER = 34962, 34963
LINEAR, CLAMP_TO_EDGE = 9729, 33071


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def combine(*terms):
    """Weighted sum of vectors, given as (weight, vector) pairs."""
    return tuple(sum(weight * vector[axis] for weight, vector in terms) for axis in range(3))


def normalize(a):
    return combine((1 / math.sqrt(dot(a, a)), a))


def resolve_widths(is_brushed):
    """GGX widths along and across the brush, by the KHR_materials_anisotropy definition."""
    across = ROUGHNESS * ROUGHNESS
    return (across + (1 - across) * STRENGTH * STRENGTH, across) if is_brushed else (across, across)


def encode_component(value):
    return round(0.5 * (value + 1) * 255)


def map_tilt(column, row):
    """Tangent-space X and Y of the normal in one texel, as stored in eight bits."""
    span = MAP_EXTENT - 1
    x = MAP_TILT_X[0] + (MAP_TILT_X[1] - MAP_TILT_X[0]) * column / span
    y = MAP_TILT_Y[0] + (MAP_TILT_Y[1] - MAP_TILT_Y[0]) * row / span
    return 2 * encode_component(x) / 255 - 1, 2 * encode_component(y) / 255 - 1


def sample_tilt(u, v):
    """Bilinear, clamped lookup of the stored tilts; v runs down from the first row."""
    x = min(max(u * MAP_EXTENT - 0.5, 0), MAP_EXTENT - 1)
    y = min(max(v * MAP_EXTENT - 0.5, 0), MAP_EXTENT - 1)
    column, row = min(int(x), MAP_EXTENT - 2), min(int(y), MAP_EXTENT - 2)
    fx, fy = x - column, y - row
    corners = [((1 - fx) * (1 - fy), map_tilt(column, row)), (fx * (1 - fy), map_tilt(column + 1, row)),
               ((1 - fx) * fy, map_tilt(column, row + 1)), (fx * fy, map_tilt(column + 1, row + 1))]
    return tuple(sum(weight * tilt[axis] for weight, tilt in corners) for axis in range(2))


def encode_map_png():
    rows = bytearray()
    for row in range(MAP_EXTENT):
        rows.append(0)
        for column in range(MAP_EXTENT):
            x, y = map_tilt(column, row)
            rows += bytes((encode_component(x), encode_component(y), encode_component(math.sqrt(1 - x * x - y * y))))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    header = struct.pack(">IIBBBBB", MAP_EXTENT, MAP_EXTENT, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(bytes(rows), 9))
            + chunk(b"IEND", b""))


def cylinder_frame(azimuth, is_circumferential):
    """Outward normal and brush directions at an azimuth about +Y, measured from +Z toward +X."""
    normal = (math.sin(azimuth), 0.0, math.cos(azimuth))
    axial = (0.0, 1.0, 0.0)
    around = cross(normal, axial)
    return (around, combine((-1, axial)), normal) if is_circumferential else (axial, around, normal)


def make_cylinder(is_chart_turned):
    """Two bands of one cylinder: an axial brush below y = 0 and a circumferential brush above it."""
    parts = []
    turn = math.radians(TURNED_CHART_DEGREES)
    for name, is_circumferential, low, high in (("Brush axial", False, -CYLINDER_HALF_HEIGHT, 0.0),
                                                ("Brush circumferential", True, 0.0, CYLINDER_HALF_HEIGHT)):
        vertices = []
        for column in range(CYLINDER_SEGMENTS + 1):
            turns = column / CYLINDER_SEGMENTS
            tangent, _, normal = cylinder_frame(turns * math.tau, is_circumferential)
            for y in (low, high):
                uv = (turns, y)
                if is_chart_turned:
                    uv = (TURNED_CHART_SCALE[0] * (turns * math.cos(turn) - y * math.sin(turn)),
                          TURNED_CHART_SCALE[1] * (turns * math.sin(turn) + y * math.cos(turn)))
                position = (CYLINDER_RADIUS * normal[0], y, CYLINDER_RADIUS * normal[2])
                vertices.append((position, normal, (*tangent, 1.0), uv))
        indices = []
        for column in range(CYLINDER_SEGMENTS):
            lower = 2 * column
            indices += [lower, lower + 2, lower + 3, lower, lower + 3, lower + 1]
        parts.append((name, 0.0, False, vertices, indices))
    return parts


def cell_origin(column, row):
    return (column - 1.5) * CELL_WIDTH, (row - 1) * CELL_HEIGHT


def make_patch():
    parts = []
    for row, is_mapped in enumerate((False, True)):
        for column, brush in enumerate(CELL_BRUSH_DEGREES):
            x, y = cell_origin(column, row)
            kind = "Isotropic" if brush is None else f"Brush {brush:.0f}"
            corners = ((0, 0), (1, 0), (1, 1), (0, 1))
            vertices = [((x + u * CELL_WIDTH, y + v * CELL_HEIGHT, 0.0), (0.0, 0.0, 1.0), (1.0, 0.0, 0.0, 1.0),
                         (float(u), 1.0 - v)) for u, v in corners]
            parts.append((f"{kind} {'mapped' if is_mapped else 'flat'}", brush, is_mapped, vertices, [0, 1, 2, 0, 2, 3]))
    return parts


def make_glb(fixture):
    """The complete GLB bytes of one fixture."""
    if fixture not in FIXTURES:
        raise ValueError(f"Unknown controlled surface {fixture!r}; choose one of {FIXTURES}")
    parts = make_patch() if fixture == "patch" else make_cylinder(fixture == "cylinder-turned-chart")
    binary = bytearray()
    views, accessors, primitives, materials = [], [], [], []

    def add_view(data, target=None):
        binary.extend(bytes(-len(binary) % 4))
        views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data)}
                     | ({} if target is None else {"target": target}))
        binary.extend(data)
        return len(views) - 1

    def add_accessor(rows, kind):
        data = b"".join(struct.pack(f"<{len(row)}f", *row) for row in rows)
        accessor = {"bufferView": add_view(data, ARRAY_BUFFER), "componentType": FLOAT, "count": len(rows), "type": kind}
        if kind == "VEC3":
            stored = [struct.unpack("<3f", struct.pack("<3f", *row)) for row in rows]
            accessor |= {"min": [min(axis) for axis in zip(*stored)], "max": [max(axis) for axis in zip(*stored)]}
        accessors.append(accessor)
        return len(accessors) - 1

    for name, brush, is_mapped, vertices, indices in parts:
        attributes = {attribute: add_accessor([vertex[slot] for vertex in vertices], kind) for slot, (attribute, kind)
                      in enumerate((("POSITION", "VEC3"), ("NORMAL", "VEC3"), ("TANGENT", "VEC4"), ("TEXCOORD_0", "VEC2")))}
        accessors.append({"bufferView": add_view(struct.pack(f"<{len(indices)}I", *indices), ELEMENT_ARRAY_BUFFER),
                          "componentType": UNSIGNED_INT, "count": len(indices), "type": "SCALAR"})
        primitives.append({"attributes": attributes, "indices": len(accessors) - 1, "material": len(materials)})
        material = {"name": name, "pbrMetallicRoughness": {"metallicFactor": 1.0, "roughnessFactor": ROUGHNESS}}
        if is_mapped:
            material["normalTexture"] = {"index": 0}
        if brush is not None:
            material["extensions"] = {"KHR_materials_anisotropy": {"anisotropyStrength": STRENGTH,
                                                                   "anisotropyRotation": math.radians(brush)}}
        materials.append(material)
    document = {
        "asset": {"version": "2.0", "generator": "Ludus controlled anisotropic surfaces"},
        "extensionsUsed": ["KHR_materials_anisotropy"],
        "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"name": fixture, "mesh": 0}],
        "meshes": [{"name": fixture, "primitives": primitives}], "materials": materials,
        "accessors": accessors, "bufferViews": views,
    }
    if fixture == "patch":
        document["images"] = [{"mimeType": "image/png", "bufferView": add_view(encode_map_png())}]
        document["samplers"] = [{"magFilter": LINEAR, "minFilter": LINEAR, "wrapS": CLAMP_TO_EDGE, "wrapT": CLAMP_TO_EDGE}]
        document["textures"] = [{"source": 0, "sampler": 0}]
    binary.extend(bytes(-len(binary) % 4))
    document["buffers"] = [{"byteLength": len(binary)}]
    text = json.dumps(document, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    return (struct.pack("<III", GLB_MAGIC, 2, 12 + 8 + len(text) + 8 + len(binary))
            + struct.pack("<II", len(text), GLB_JSON) + text + struct.pack("<II", len(binary), GLB_BIN) + bytes(binary))


def trace(fixture, origin, direction):
    """Return (region, GGX widths, tangent, bitangent, normal, geometric normal) of the first surface, or None."""
    if fixture == "patch":
        distance = -origin[2] / direction[2]
        if distance <= 0:
            return None
        x, y = origin[0] + distance * direction[0], origin[1] + distance * direction[1]
        column, row = math.floor(x / CELL_WIDTH + 1.5), math.floor(y / CELL_HEIGHT + 1)
        if not (0 <= column < len(CELL_BRUSH_DEGREES) and 0 <= row < 2):
            return None
        brush, is_mapped = CELL_BRUSH_DEGREES[column], row == 1
        geometric = (0.0, 0.0, 1.0)
        tangent, bitangent, normal = (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), geometric
        if is_mapped:
            low = cell_origin(column, row)
            tilt = sample_tilt((x - low[0]) / CELL_WIDTH, 1 - (y - low[1]) / CELL_HEIGHT)
            normal = (tilt[0], tilt[1], math.sqrt(1 - tilt[0] ** 2 - tilt[1] ** 2))
            tangent = normalize(combine((1, tangent), (-normal[0], normal)))
            bitangent = cross(normal, tangent)
        angle = math.radians(brush or 0)
        turned = combine((math.cos(angle), tangent), (math.sin(angle), bitangent))
        kind = "Isotropic" if brush is None else f"Brush {brush:.0f}"
        region = f"{kind} {'mapped' if is_mapped else 'flat'}"
        return region, resolve_widths(brush is not None), turned, cross(normal, turned), normal, geometric
    a = direction[0] ** 2 + direction[2] ** 2
    half_b = origin[0] * direction[0] + origin[2] * direction[2]
    c = origin[0] ** 2 + origin[2] ** 2 - CYLINDER_RADIUS ** 2
    discriminant = half_b * half_b - a * c
    if discriminant <= 0:
        return None
    distance = (-half_b - math.sqrt(discriminant)) / a
    y = origin[1] + distance * direction[1]
    if distance <= 0 or abs(y) > CYLINDER_HALF_HEIGHT:
        return None
    azimuth = math.atan2(origin[0] + distance * direction[0], origin[2] + distance * direction[2])
    is_circumferential = y >= 0
    tangent, bitangent, normal = cylinder_frame(azimuth, is_circumferential)
    region = "Brush circumferential" if is_circumferential else "Brush axial"
    return region, resolve_widths(True), tangent, bitangent, normal, normal


def evaluate_lobe(widths, tangent, bitangent, normal, view, light):
    """White single-scattering GGX reflectance times the light cosine, with height-correlated Smith masking.

    Thanks to Eric Heitz, "Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs", JCGT 3(2), 2014,
    sections 3.4 and 5.4, https://jcgt.org/published/0003/02/03/paper.pdf.
    """
    view_cosine, light_cosine = dot(normal, view), dot(normal, light)
    if view_cosine <= 0 or light_cosine <= 0:
        return 0.0
    half = normalize(combine((1, view), (1, light)))
    slope_u = dot(half, tangent) / widths[0]
    slope_v = dot(half, bitangent) / widths[1]
    distribution = 1 / (math.pi * widths[0] * widths[1] * (slope_u ** 2 + slope_v ** 2 + dot(half, normal) ** 2) ** 2)

    def mask(direction, cosine):
        stretched = (widths[0] * dot(direction, tangent)) ** 2 + (widths[1] * dot(direction, bitangent)) ** 2
        return 0.5 * (math.sqrt(1 + stretched / cosine ** 2) - 1)
    return distribution / (4 * view_cosine * (1 + mask(view, view_cosine) + mask(light, light_cosine)))


def trace_pixels(fixture, capture, subsamples=4):
    """Trace a decoded capture's view: for each pixel, its surface points with their views, and its region.

    The region is None off the surface and "edge" where a region ends within the pixel.
    """
    matrix = capture["world_to_clip"]
    rows = [tuple(matrix[row + 4 * column] for column in range(3)) for row in range(4)]
    origin = capture["camera_position"]

    def trace_at(across, down):
        """Trace the image point that many pixels from the top left corner. Return its direction and hit."""
        x = 2 * across / capture["width"] - 1
        y = 1 - 2 * down / capture["height"]
        # A direction keeps clip x and y fixed when it is orthogonal to both of these rows.
        direction = normalize(cross(combine((1, rows[0]), (-x, rows[3])), combine((1, rows[1]), (-y, rows[3]))))
        if dot(rows[3], direction) < 0:
            direction = combine((-1, direction))
        return direction, trace(fixture, origin, direction)

    # The subsamples stop short of a pixel's border, where a sliver of the next region would still reach the capture.
    corners = [[trace_at(column, row)[1] for column in range(capture["width"] + 1)]
               for row in range(capture["height"] + 1)]
    traced = []
    for row in range(capture["height"]):
        for column in range(capture["width"]):
            hits = []
            seen = {hit[0] if hit else None for line in corners[row:row + 2] for hit in line[column:column + 2]}
            for index in range(subsamples * subsamples):
                direction, hit = trace_at(column + (index % subsamples + 0.5) / subsamples,
                                          row + (index // subsamples + 0.5) / subsamples)
                seen.add(hit[0] if hit else None)
                if hit is not None:
                    hits.append((combine((-1, direction)), hit))
            traced.append((hits, seen.pop() if len(seen) == 1 else "edge"))
    return traced


def shade(traced, light, turn_degrees=0.0, subsamples=4):
    """Box-filtered analytic pixels of a traced view under {"towardWorld", "irradiance"}.

    `turn_degrees` turns every brush, for measuring how far a capture's brushes are from the authored ones.
    """
    toward = normalize(light["towardWorld"])
    cosine, sine = math.cos(math.radians(turn_degrees)), math.sin(math.radians(turn_degrees))
    pixels = []
    for hits, _ in traced:
        total = 0.0
        for view, (_, widths, tangent, bitangent, normal, geometric) in hits:
            if dot(geometric, toward) > 0:
                total += evaluate_lobe(widths, combine((cosine, tangent), (sine, bitangent)),
                                       combine((cosine, bitangent), (-sine, tangent)), normal, view, toward)
        pixels.append(tuple(total / (subsamples * subsamples) * channel for channel in light["irradiance"]))
    return pixels


def relative_error(actual, expected):
    """Sum of pixel colour distances over the sum of expected pixel magnitudes."""
    if len(actual) != len(expected):
        raise ValueError(f"Cannot compare {len(actual)} pixels with {len(expected)}")
    energy = math.fsum(math.hypot(*pixel[:3]) for pixel in expected)
    if energy <= 0:
        raise ValueError("The expected image has no positive radiance")
    return math.fsum(math.dist(a[:3], e[:3]) for a, e in zip(actual, expected)) / energy


def compare(traced, pixels, light):
    """Compare a capture with the analytic image: the whole image, then each region's pixels and brush axis.

    A region's axis error is the brush turn, in degrees, that best explains its pixels by least squares.
    """
    step_degrees = 0.5
    expected = shade(traced, light)
    forward = shade(traced, light, step_degrees)
    backward = shade(traced, light, -step_degrees)
    regions = [region for _, region in traced]
    result = {"pixelError": relative_error(pixels, expected), "regions": {}}
    for region in sorted({name for name in regions if name not in (None, "edge")}):
        inside = [index for index, name in enumerate(regions) if name == region]
        entry = {"pixels": len(inside),
                 "pixelError": relative_error([pixels[i] for i in inside], [expected[i] for i in inside])}
        if region.startswith("Brush"):
            projection = curvature = 0.0
            for index in inside:
                for channel in range(3):
                    slope = (forward[index][channel] - backward[index][channel]) / (2 * step_degrees)
                    projection += slope * (pixels[index][channel] - expected[index][channel])
                    curvature += slope * slope
            entry["axisErrorDegrees"] = projection / curvature
        result["regions"][region] = entry
    return result
