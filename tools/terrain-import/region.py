"""Build a welded regional control mesh and a bounded detail comparison."""
import json
import math
import struct

import numpy as np
from rasterio.io import MemoryFile
from rasterio.transform import from_origin

from cliffs import bake_cliffs, refine_cliffs


def grid_vertices(field, spacing):
    side = len(field)
    axis = (np.arange(side, dtype=np.float32) - side // 2) * spacing
    positions = np.empty((*field.shape, 3), dtype="<f4")
    positions[:, :, 0] = axis
    positions[:, :, 1] = field
    positions[:, :, 2] = axis[:, None]
    dz, dx = np.gradient(field, spacing)
    normals = np.stack((-dx, np.ones_like(field), -dz), axis=-1)
    normals /= np.linalg.norm(normals, axis=-1, keepdims=True)
    return positions.reshape(-1, 3), normals.reshape(-1, 3)


def grid_faces(grid, hole=None):
    # Same upward winding and diagonal as TryExportTerrainTileMesh.
    corners = grid[:-1, :-1]
    if hole:
        first, last = hole
        mask = np.ones(corners.shape, dtype=bool)
        mask[first:last, first:last] = False
        corners = corners[mask]
    stride = len(grid)
    offsets = np.array([0, stride, stride+1, 0, stride+1, 1], dtype="<u4")
    return (corners.reshape(-1, 1) + offsets).reshape(-1, 3)


def bridge(inner, outer):
    # Walk both rings clockwise in XZ, advancing the edge whose next vertex
    # comes first. Each endpoint is an existing lattice index, so the strip
    # shares both shading normals and positions with its neighbours.
    triangles = []
    for turn in range(4):
        a = np.rot90(inner, turn)[0]
        b = np.rot90(outer, turn)[0]
        i = j = 0
        while i + 1 < len(a) or j + 1 < len(b):
            if i+1 < len(a) and (j+1 == len(b) or (i+1)*(len(b)-1) <= (j+1)*(len(a)-1)):
                triangles.append((a[i], a[i+1], b[j]))
                i += 1
            else:
                triangles.append((a[i], b[j+1], b[j]))
                j += 1
    return np.asarray(triangles, dtype="<u4")


def write_mesh(path, fine, coarse, credits, max_rise=None, texture=None):
    radius = len(fine.heights) // 2 * fine.spacing
    half_hole = math.floor(radius / coarse.spacing) + 1
    centre = len(coarse.heights) // 2
    if half_hole >= centre:
        raise ValueError("Supply surroundings extending more than one full coarse cell beyond the fine crop")
    first, last = centre - half_hole, centre + half_hole
    inner = np.arange(fine.heights.size, dtype="<u4").reshape(fine.heights.shape)
    outer = (np.arange(coarse.heights.size, dtype="<u4") + inner.size).reshape(coarse.heights.shape)
    strip = bridge(inner, outer[first:last+1, first:last+1])
    positions, normals = (np.concatenate(items).astype("<f4", copy=False) for items in zip(
        grid_vertices(fine.heights, fine.spacing), grid_vertices(coarse.heights, coarse.spacing)))
    indices = np.concatenate((grid_faces(inner), grid_faces(outer, (first, last)), strip))
    # Compact away hidden coarse vertices so bounds exclude their heights.
    keep = np.ones(len(positions), dtype=bool)
    keep[outer[first+1:last, first+1:last]] = False
    remap = np.cumsum(keep, dtype="<u4") - 1
    info = dict(outerFirst=first, outerLast=last, stripTriangles=len(strip),
                radiusMetres=half_hole * coarse.spacing, triangles=len(indices))
    positions, normals, indices = positions[keep], normals[keep], remap[indices]
    if max_rise is not None:
        fine_count = 2 * (len(inner) - 1)**2
        vertices, directions, triangles = refine_cliffs(
            positions[:inner.size], normals[:inner.size], indices[:fine_count], max_rise, radius)
        # New vertices go after the original two grids so strip and outer indices stay valid.
        triangles = triangles.copy()
        triangles[triangles >= inner.size] += len(positions) - inner.size
        positions = np.concatenate((positions, vertices[inner.size:]))
        normals = np.concatenate((normals, directions[inner.size:]))
        indices = np.concatenate((triangles, indices[fine_count:]))
        info.update(cliffEdgeRiseMetres=max_rise, addedTriangles=len(triangles)-fine_count, triangles=len(indices))
    uv = atlas = None
    if texture is not None:
        tile, metadata = texture
        positions, normals, indices, uv, atlas = bake_cliffs(
            positions, normals, indices, tile, metadata["repeatMetres"], radius)
        info["cliffAtlasSide"] = len(atlas)
    write_glb(path, positions, normals, indices, credits, uv, atlas)
    return info


def write_glb(path, positions, normals, indices, credits, uv=None, atlas=None):
    # The same indexed surface is available for rendering and physical queries.
    views, accessors = [], []
    size = 0
    for data, kind, component in ((positions, "VEC3", 5126), (normals, "VEC3", 5126),
                                  (indices.reshape(-1), "SCALAR", 5125)):
        accessors.append(dict(bufferView=len(views), componentType=component, type=kind, count=len(data)))
        views.append(dict(buffer=0, byteOffset=size, byteLength=data.nbytes))
        size += data.nbytes
    accessors[0].update(min=positions.min(axis=0).tolist(), max=positions.max(axis=0).tolist())
    primitive = dict(attributes={"POSITION": 0, "NORMAL": 1}, indices=2, material=0)
    document = dict(asset=dict(version="2.0", copyright=credits), scene=0,
                    scenes=[dict(nodes=[0])], nodes=[dict(mesh=0, name="Surveyed terrain")],
                    meshes=[dict(primitives=[primitive])], buffers=[dict(byteLength=size)],
                    materials=[dict(pbrMetallicRoughness=dict(metallicFactor=0.0))],
                    bufferViews=views, accessors=accessors)
    payload = [positions, normals, indices]
    if atlas is not None:
        with MemoryFile() as memory:
            with memory.open(driver="PNG", width=len(atlas), height=len(atlas), count=3, dtype="uint8",
                             transform=from_origin(0, len(atlas), 1, 1)) as image:
                image.write(np.moveaxis(atlas, -1, 0))
            encoded = memory.read()
        primitive["attributes"]["TEXCOORD_0"] = len(accessors)
        accessors.append(dict(bufferView=len(views), componentType=5126, type="VEC2", count=len(uv)))
        views.append(dict(buffer=0, byteOffset=size, byteLength=uv.nbytes))
        size += uv.nbytes
        payload.append(uv)
        document["images"] = [dict(bufferView=len(views), mimeType="image/png")]
        document["samplers"] = [dict(magFilter=9729, minFilter=9729)]
        document["textures"] = [dict(sampler=0, source=0)]
        document["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = dict(index=0)
        views.append(dict(buffer=0, byteOffset=size, byteLength=len(encoded)))
        padded = encoded + bytes(-len(encoded) % 4)
        payload.append(np.frombuffer(padded, dtype=np.uint8))
        size += len(padded)
        document["buffers"][0]["byteLength"] = size
    header = json.dumps(document, separators=(",", ":")).encode()
    header += b" " * (-len(header) % 4)
    with path.open("xb") as stream:
        stream.write(struct.pack("<4sIIII", b"glTF", 2, 28+len(header)+size, len(header), 0x4E4F534A))
        stream.write(header)
        stream.write(struct.pack("<I4s", size, b"BIN\0"))
        for array in payload:
            array.tofile(stream)


def compare_detail(directory, field, spacing):
    # Hold out the surveyed samples between 10 m knots. Both reconstructions
    # use exactly those same knots. The candidate adds at most 25 cm of relief,
    # tapering to zero at knots and on flat terrain. Never bake it into pages.
    stride = round(10 / spacing)
    if (len(field)-1) % stride or not math.isclose(stride * spacing, 10):
        raise ValueError("For a matched 10 m baseline, supply a crop with 10 m grid-aligned endpoints")
    axis = np.arange(len(field))
    knots = axis[::stride]
    rows = np.array([np.interp(axis, knots, row[::stride]) for row in field[::stride]])
    baseline = np.array([np.interp(axis, knots, column) for column in rows.T]).T
    dz, dx = np.gradient(baseline, spacing)
    phase = (axis % stride) * math.pi / stride
    mask = np.sin(phase)[:, None] * np.sin(phase)
    x = axis * spacing
    ripple = np.sin(2*math.pi*x/3.7) * np.cos(2*math.pi*x[:, None]/4.3)
    candidate = baseline + 0.25 * mask * np.minimum(1, np.hypot(dx, dz)) * ripple
    results = {}
    for name, heights in (("survey", field), ("baseline", baseline), ("candidate", candidate)):
        dz, dx = np.gradient(heights, spacing)
        slopes = np.degrees(np.arctan(np.hypot(dx, dz)))
        error = heights - field
        results[name] = dict(rmseMetres=float(np.sqrt(np.mean(error**2))),
                             maximumErrorMetres=float(np.max(np.abs(error))),
                             slopeP10P50P90Degrees=np.percentile(slopes, (10, 50, 90)).tolist())
        # Matched nadir orthographic hillshade with one north-west light.
        light = (dx + dz + 1) / np.sqrt(3 * (1 + dx**2 + dz**2))
        pixels = np.rint(255 * np.clip(light, 0, 1)).astype("uint8")
        half = len(field) * spacing / 2
        transform = from_origin(-half, half, spacing, spacing)
        with MemoryFile() as memory:
            with memory.open(driver="PNG", width=len(field), height=len(field), count=1,
                             transform=transform, dtype="uint8") as image:
                image.write(pixels, 1)
            (directory / f"{name}.png").write_bytes(memory.read())
    return results
