"""Bounded far-map compression experiment on static doorway floor samples."""

from time import perf_counter_ns

import numpy as np

from shadow_maps import DEPTH_MAX, END, STEP, Doorway, blend, stabilized, whole

SIZE = 512
PITCH = STEP / 4


def compress(stored, receiver):
    # Thanks to Scandolo, Bauszat and Eisemann, Compressed Multiresolution
    # Hierarchies for High-Quality Precomputed Shadows, EG 2016,
    # https://doi.org/10.1111/cgf.12835. Only the floor is admitted here.
    # Each lit sample accepts [receiver, max], each blocked one [0, receiver).
    lit = receiver <= stored
    lower = np.where(lit, receiver, 0)
    upper = np.where(lit, DEPTH_MAX, receiver - 1)
    levels = [(lower, upper)]
    while len(lower) > 1:
        half = len(lower) // 2
        lower = lower.reshape(half, 2, half, 2).max(axis=(1, 3))
        upper = upper.reshape(half, 2, half, 2).min(axis=(1, 3))
        levels.append((lower, upper))

    # A nonnegative word is a depth. A negative word points at four children.
    nodes = [0]

    def emit(index, level, x, y):
        low, high = levels[level]
        if low[y, x] <= high[y, x]:
            nodes[index] = int(low[y, x])
            return
        first = len(nodes)
        nodes[index] = -first
        nodes.extend([0] * 4)
        for child in range(4):
            emit(first + child, level - 1, x * 2 + child % 2, y * 2 + child // 2)

    emit(0, len(levels) - 1, 0, 0)
    return np.array(nodes, dtype=np.int32), sum(a.nbytes + b.nbytes for a, b in levels)


def lookup(nodes, x, y):
    word = np.full_like(x, nodes[0], dtype=np.int32)
    for bit in range(SIZE.bit_length() - 2, -1, -1):
        branch = word < 0
        if not branch.any():
            break
        child = ((x[branch] >> bit) & 1) + 2 * ((y[branch] >> bit) & 1)
        word[branch] = nodes[-word[branch] + child]
    if (word < 0).any():
        raise ValueError("Incomplete shadow hierarchy")
    return word


def evaluate_static():
    scene = Doorway(opening=0.06)
    coordinate = (np.arange(SIZE) + 0.5 - SIZE / 2) * PITCH
    u, v = np.meshgrid(coordinate, coordinate)

    # Range [-16,16] contains the whole projected patch.
    def encode(depth):
        return np.rint((depth + 16) * DEPTH_MAX / 32).astype(np.uint16)

    start = perf_counter_ns()
    flat = encode(scene.raster(u, v)[0])
    flat_ns = perf_counter_ns() - start
    receiver = encode(-u)
    start = perf_counter_ns()
    nodes, temporary = compress(flat, receiver)
    cook_ns = perf_counter_ns() - start
    row, column = np.indices(flat.shape)
    decoded = lookup(nodes, column, row)
    if not np.array_equal(receiver <= flat, receiver <= decoded):
        raise ValueError("Merged intervals changed floor visibility")
    # Move through the thin opening and over multiple nodes while receding
    # through the shipped split. Stored visibility is defined at cell centres.
    y = coordinate[SIZE // 2 - 64 : SIZE // 2 + 64]
    x = np.zeros_like(y) + PITCH * scene.length / 2
    i = np.full(len(y), SIZE // 2)
    j = np.arange(SIZE // 2 - 64, SIZE // 2 + 64)
    start = perf_counter_ns()
    uncompressed = receiver[j, i] <= flat[j, i]
    read_ns = perf_counter_ns() - start
    start = perf_counter_ns()
    compressed = receiver[j, i] <= lookup(nodes, i, j)
    query_ns = perf_counter_ns() - start
    depth = np.linspace(9, 16, len(y))
    weight = blend(depth, END)
    near = stabilized(scene, (0, 9, 2)).sample(scene, x, y)
    visible = near * (1 - weight) + resolve(scene, scene, compressed, None) * weight
    # Also move between texel centres to expose error the interval invariant
    # cannot bound. Reuse the same cells until the receiver crosses a boundary.
    moving_y = y + 0.49 * PITCH
    moving_error = np.abs(compressed - scene.visible(x, moving_y)).mean()
    for changed in (
        Doorway(opening=0.06, wall=3),
        Doorway(opening=0.06, rise=0.05),
        Doorway(opening=0.06, opaque=False),
    ):
        live = whole(changed).sample(changed, x, y)
        if not np.array_equal(resolve(scene, changed, compressed, live), live):
            raise ValueError("Stale static visibility replaced the live map")
    return dict(
        flat_bytes=flat.nbytes,
        tree_bytes=nodes.nbytes,
        interval_bytes=temporary,
        flat_ns=flat_ns,
        compress_ns=cook_ns,
        flat_query_ns=read_ns,
        query_ns=query_ns,
        moving_mae=float(moving_error),
        flat_mae=float(np.abs(uncompressed - scene.visible(x, y)).mean()),
        split_mae=float(np.abs(visible - scene.visible(x, y)).mean()),
        grid_mae=float(np.abs((receiver <= decoded) - scene.visible(u * scene.length, v)).mean()),
    )


def resolve(cooked, current, compressed, live):
    return compressed if cooked == current else live
