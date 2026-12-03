"""Authored source surfaces, geometry gates, and matched probes for the UV trial."""

from collections import defaultdict
from dataclasses import dataclass
from itertools import combinations
import json
from pathlib import Path
from shutil import copyfile

import numpy as np

from volume_grid import blend, closest_weights, dot, plane_weights


HEAD = Path("tests/scenes/characters/infinite-head/infinite-head.gltf")
GEOMETRY_TOLERANCE_METRES = 0.0001
CREASE_COSINE = np.cos(np.deg2rad(35))
# Independent surface probes include edges, centroids and subtriangle interiors.
GEOMETRY_PROBES = np.array([(a, b, 8 - a - b) for a in range(9) for b in range(9 - a)]) / 8
TEXTURE_PROBES = np.array([[1/3, 1/3, 1/3], [0.6, 0.2, 0.2], [0.2, 0.6, 0.2], [0.2, 0.2, 0.6]])


@dataclass(frozen=True)
class Mesh:
    positions: np.ndarray
    uv: np.ndarray
    faces: np.ndarray
    charts: np.ndarray

    @property
    def triangles(self):
        return self.positions[self.faces]


def read_head(root):
    path = root / HEAD
    document = json.loads(path.read_text())
    buffer = (path.parent / document["buffers"][0]["uri"]).read_bytes()
    primitive = document["meshes"][0]["primitives"][0]

    def read(index, component_type, dtype, width):
        accessor = document["accessors"][index]
        view = document["bufferViews"][accessor["bufferView"]]
        if (accessor["componentType"] != component_type or view["buffer"] != 0
                or "byteStride" in view or "sparse" in accessor):
            raise ValueError("the Infinite head fixture no longer has tightly packed accessors")
        offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
        return np.frombuffer(buffer, dtype=dtype, count=accessor["count"] * width,
                             offset=offset).reshape(-1, width)

    scale = np.array(document["nodes"][0]["scale"])
    positions = read(primitive["attributes"]["POSITION"], 5126, "<f4", 3) * scale
    uv = read(primitive["attributes"]["TEXCOORD_0"], 5126, "<f4", 2).astype(np.float64)
    faces = read(primitive["indices"], 5123, "<u2", 1).astype(np.int64).reshape(-1, 3)
    _, pairs = shared_edges(faces)
    neighbors = [[] for _ in faces]
    for first, second in pairs:
        neighbors[first[0]].append(second[0])
        neighbors[second[0]].append(first[0])
    charts = np.full(len(faces), -1)
    chart_count = 0
    for face in range(len(faces)):
        if charts[face] >= 0:
            continue
        charts[face] = chart_count
        stack = [face]
        while stack:
            for neighbor in neighbors[stack.pop()]:
                if charts[neighbor] < 0:
                    charts[neighbor] = chart_count
                    stack.append(neighbor)
        chart_count += 1
    material = document["materials"][primitive["material"]]
    texture = document["textures"][material["pbrMetallicRoughness"]["baseColorTexture"]["index"]]
    return Mesh(positions, uv, faces, charts), path.parent / document["images"][texture["source"]]["uri"]


def make_control():
    # Thank you Daniele Panozzo, Demystifying Quadrilateral Remeshing
    # (IEEE Computer Graphics and Applications 35(2), pp. 88–95), for the
    # distinction between the authored quad cage and its evaluated surface.
    # https://cims.nyu.edu/gcl/papers/Demystifying-2015.pdf
    # Two adjoining charts on a folded panel and a third 0.4 mm behind the
    # right chart. The fold is y=0 and the discontinuous UV seam is x=0.
    positions, uv, triangles, charts = [], [], [], []
    for chart, start_x, end_x, depth, atlas_offset in (
        (0, -0.024, 0, 0, 0.03), (1, 0, 0.024, 0, 0.37),
        (2, 0, 0.024, -0.0004, 0.69),
    ):
        first = len(positions)
        columns = np.linspace(start_x, end_x, 5)
        rows = np.linspace(-0.018, 0.018, 5)
        for y in rows:
            for x in columns:
                z = depth + 0.75 * max(y, 0)
                if chart != 0:
                    z += 1.7 * x * max(y, 0)  # mildly nonplanar quads above the fold
                positions.append((x, y, z))
                u = (x - start_x) / (end_x - start_x)
                v = (y - rows[0]) / (rows[-1] - rows[0])
                uv.append((atlas_offset + 0.24 * u + 0.06 * u * v, 0.12 + 0.75 * v))
        for row in range(4):
            for column in range(4):
                a = first + 5 * row + column
                b, c, d = a + 1, a + 5, a + 6
                triangles.extend(((a, b, c), (b, d, c)))
                charts.extend((chart, chart))
    return Mesh(np.array(positions), np.array(uv), np.array(triangles), np.array(charts))


def shared_edges(faces):
    edges = defaultdict(list)
    for face, (a, b, c) in enumerate(faces):
        for start, end, other in ((a, b, c), (b, c, a), (c, a, b)):
            edges[tuple(sorted((start, end)))].append((face, start, end, other))
    pairs = [uses for uses in edges.values() if len(uses) == 2 and uses[0][1] == uses[1][2]]
    return edges, np.array(pairs, dtype=np.int64).reshape(-1, 2, 4)


def face_normals(triangles):
    normals = np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])
    return normals / np.linalg.norm(normals, axis=1, keepdims=True)


def retessellate(mesh, has_declared_quads=False):
    # Thank you Mario Botsch and Leif Kobbelt, A Remeshing Approach to
    # Multiresolution Modeling (SGP 2004), §4, for geometry reprojection as a
    # separate concern. This fixed-vertex trial only flips interior diagonals.
    # https://www.graphics.rwth-aachen.de/publication/03101/
    edges, pairs = shared_edges(mesh.faces)
    first, a, b, c = pairs[:, 0].T
    second, _, _, d = pairs[:, 1].T
    base = mesh.positions[b] - mesh.positions[a]
    left = mesh.positions[c] - mesh.positions[a]
    right = mesh.positions[d] - mesh.positions[a]
    base_length = np.linalg.norm(base, axis=1)
    direction = base / base_length[:, None]
    normal = np.cross(base, left - right)
    normal_length = np.linalg.norm(normal, axis=1)
    normal /= np.where(normal_length > 0, normal_length, 1)[:, None]
    side = np.cross(normal, direction)
    left_height, right_height = dot(left, side), dot(right, side)
    crossing_denominator = left_height - right_height
    fraction = left_height / np.where(crossing_denominator != 0, crossing_denominator, 1)
    crossing = left * (1 - fraction[:, None]) + right * fraction[:, None]
    along = dot(crossing, direction) / base_length
    # Orthographic correspondence inside the projected convex quad is
    # piecewise affine. Its maximum vertical separation is at the crossing.
    gap = np.abs(dot(crossing, normal))
    normals = face_normals(mesh.triangles)
    is_crease = dot(normals[first], normals[second]) < CREASE_COSINE
    is_eligible = ((along >= 0.1) & (along <= 0.9) & (fraction >= 0.1) & (fraction <= 0.9)
                   & (left_height > 0) & (right_height < 0)
                   & (mesh.charts[first] == mesh.charts[second]) & ~is_crease
                   & (gap <= GEOMETRY_TOLERANCE_METRES))
    if has_declared_quads:
        is_eligible &= first // 2 == second // 2
    alternative = mesh.faces.copy()
    replaced = set()
    diagonals = set()
    selected = []
    for index in np.flatnonzero(is_eligible):
        face, neighbor = int(first[index]), int(second[index])
        key = tuple(sorted((c[index], d[index])))
        if face in replaced or neighbor in replaced or key in edges or key in diagonals:
            continue
        alternative[face] = (c[index], a[index], d[index])
        alternative[neighbor] = (c[index], d[index], b[index])
        replaced.update((face, neighbor))
        diagonals.add(key)
        selected.append(index)
    if not selected:
        raise ValueError("geometry gate: no eligible interior diagonal changed")

    reference = mesh.triangles
    alternate = mesh.positions[alternative]
    first, second = first[selected], second[selected]
    forward = directed_distances(reference, alternate, first, second)
    reverse = directed_distances(alternate, reference, first, second)
    if max(forward, reverse) > GEOMETRY_TOLERANCE_METRES:
        raise ValueError("geometry gate: bidirectional distance exceeds tolerance")
    alternate_edges, _ = shared_edges(alternative)
    features = [key for key, uses in edges.items() if len(uses) != 2]
    features.extend(tuple(sorted((start, end))) for start, end in zip(a[is_crease], b[is_crease]))
    if any(key not in alternate_edges for key in features):
        raise ValueError("geometry gate: displaced crease or boundary edge")
    partners = np.arange(len(reference))
    partners[first], partners[second] = second, first
    report = {"triangles_each": len(reference), "flipped_diagonals": len(selected),
              "surface_tolerance_mm": 1000 * GEOMETRY_TOLERANCE_METRES,
              "surface_bound_mm": 1000 * float(gap[selected].max()),
              "source_to_alternate_max_mm": 1000 * forward,
              "alternate_to_source_max_mm": 1000 * reverse,
              "preserved_feature_edges": len(features), "crease_and_boundary_displacement_mm": 0}
    return Mesh(mesh.positions, mesh.uv, alternative, mesh.charts), partners, report


def closest_on_pair(points, primary, secondary):
    primary_weights, primary_distance = closest_weights(points, primary, plane_weights(points, primary))
    secondary_weights, secondary_distance = closest_weights(points, secondary, plane_weights(points, secondary))
    is_secondary = secondary_distance < primary_distance
    return np.where(is_secondary[..., None], secondary_weights, primary_weights), is_secondary


def directed_distances(source, target, first, second):
    source_faces = np.concatenate((first, second))
    partners = np.concatenate((second, first))
    points = np.einsum("pi,fij->fpj", GEOMETRY_PROBES, source[source_faces])
    primary, secondary = target[source_faces, None], target[partners, None]
    weights, is_secondary = closest_on_pair(points, primary, secondary)
    closest = np.where(is_secondary[..., None], blend(weights, secondary), blend(weights, primary))
    return float(np.linalg.norm(points - closest, axis=2).max())


def seam_probes(mesh):
    # Weld in micrometres for edge identification only. Barycentrics below
    # remain attached to the original authored side and unrounded position.
    _, welded = np.unique(np.rint(mesh.positions / 1e-6).astype(np.int64), axis=0,
                          return_inverse=True)
    edges, _ = shared_edges(welded[mesh.faces])
    faces = []
    barycentrics = []
    shares_chart = []
    for key, uses in edges.items():
        for (first, a, b, _), (second, c, d, _) in combinations(uses, 2):
            if a == b or set((a, b)) != set(key):
                continue
            first_order = [np.flatnonzero(welded[mesh.faces[first]] == vertex)[0] for vertex in (a, b)]
            second_order = [np.flatnonzero(welded[mesh.faces[second]] == vertex)[0] for vertex in (a, b)]
            first_uv = mesh.uv[mesh.faces[first][first_order]]
            second_uv = mesh.uv[mesh.faces[second][second_order]]
            if np.max(np.abs(first_uv - second_uv)) < 0.02:
                continue
            for face, order in ((first, first_order), (second, second_order)):
                for inset in (0, 0.02, 0.10):
                    weight = np.full(3, inset, dtype=np.float64)
                    weight[order] = (1 - inset) / 2
                    faces.append(face)
                    barycentrics.append(weight)
                    shares_chart.append(mesh.charts[first] == mesh.charts[second])
    return (np.array(faces, dtype=np.int64), np.array(barycentrics).reshape(-1, 3),
            np.array(shares_chart, dtype=bool))


def write_head_pair(root, output, mesh):
    """Write the lit source and retessellation through the ordinary glTF path."""
    source = (root / HEAD).with_name("infinite-head-lit.gltf")
    document = json.loads(source.read_text())
    buffer_name = document["buffers"][0]["uri"]
    buffer = bytearray((source.parent / buffer_name).read_bytes())
    encoded = mesh.faces.astype("<u2").tobytes()
    view = document["bufferViews"][document["accessors"][0]["bufferView"]]
    offset = view.get("byteOffset", 0)
    if len(encoded) != view["byteLength"]:
        raise ValueError("retessellation changed index stream size")
    buffer[offset:offset + len(encoded)] = encoded
    (output / "infinite-head-retessellated.bin").write_bytes(buffer)
    document["buffers"][0]["uri"] = "infinite-head-retessellated.bin"
    document["asset"]["generator"] = "Ludus volume-encoded UV trial: fixed-vertex diagonal flips"
    for name in [image["uri"] for image in document["images"]] + ["LICENSE.txt", source.name, buffer_name]:
        copyfile(source.parent / name, output / name)
    (output / "infinite-head-retessellated.gltf").write_text(json.dumps(document, indent=2) + "\n")
