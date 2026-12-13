"""Offline controls for Crossing Sheets. No CPU duration is a GPU timing."""
import math
import random
import struct
from statistics import fmean, pvariance


def batch_comparison(over, error):
    # Huang, Usher and Pascucci, Approximate Puzzlepiece Compositing,
    # https://arxiv.org/abs/2501.12581. Isolate just the whole-image ordering assumption.
    colors = ((.5, 0., 0., .5), (0., .5, 0., .5), (0., 0., .5, .5))
    exact, transmission = over(colors)
    result = {}
    for groups in ('AAB', 'ABB', 'ABA', 'BAB'):
        for order in ('AB', 'BA'):
            layers = []
            for name in order:
                rgb, remaining = over(c for c, group in zip(colors, groups) if group == name)
                layers.append((*rgb, 1 - remaining))
            rgb, remaining = over(layers)
            result[groups + '-' + order] = dict(rgb=rgb, error=error(rgb, exact),
                                                transmission_error=abs(remaining - transmission),
                                                rgba32f_bytes=32)
    return result


def stored_color(color):
    return struct.unpack('<4e', struct.pack('<4e', *color))


def merge_layers(hits, cap, over):
    # Salvi and Vaidyanathan, Multi-Layer Alpha Blending, I3D '14,
    # https://doi.org/10.1145/2556700.2556705. Merge the closest adjacent pair
    # after each insertion. Preserve its front key, and break equal gaps by rank.
    layers = []
    for hit in hits:
        layers.append((hit[0], hit[1], stored_color(hit[2])))
        layers.sort()
        if len(layers) > cap:
            i = min(range(cap), key=lambda j: layers[j+1][0] - layers[j][0])
            rgb, remaining = over([layers[i][2], layers[i+1][2]])
            layers[i:i+2] = [(layers[i][0], layers[i][1], stored_color((*rgb, 1 - remaining)))]
    return over(row[2] for row in layers)


def stored_visibility(value):
    return struct.unpack('<f', struct.pack('<f', value))[0]


def compress_visibility(hits, cap):
    # Salvi et al., Adaptive Transparency, HPG '11, slides 17–21,
    # https://www.highperformancegraphics.org/previous/www_2011/media/Papers/HPG2011_Papers_Salvi.pdf
    # Retain depth/visibility knots. Move the cheapest step right, preserving total
    # opacity. Replay the same submitted fragments for the independent color pass.
    knots = []
    for depth, identity, color in hits:
        key = (depth, identity)
        before = 1.
        for i, (other, remaining) in enumerate(knots):
            if other < key:
                before = remaining
            else:
                knots[i] = (other, stored_visibility(remaining * (1 - color[3])))
        knots.append((key, stored_visibility(before * (1 - color[3]))))
        knots.sort()
        if len(knots) > cap:
            def area(index):
                prior = knots[index-1][1] if index else 1.
                return (prior - knots[index][1]) * (knots[index+1][0][0] - knots[index][0][0])
            knots.pop(min(range(cap), key=area))
    result = [0., 0., 0.]
    leakage = 0.
    for depth, identity, color in hits:
        key = (depth, identity)
        estimate = next((remaining for other, remaining in reversed(knots) if other < key), 1.)
        exact = math.prod(1 - c[3] for z, i, c in hits if (z, i) < key)
        leakage = max(leakage, abs(estimate - exact))
        for channel in range(3):
            result[channel] += color[channel] * estimate
    return result, leakage


def bounded_controls(scenes, fragments, over, error):
    result = {}
    for frame, scene in enumerate(scenes):
        for name, x, y in [('saturated', 18, 10), ('low', (71, 72, 29)[frame], 25)]:
            hits, _ = fragments(scene, x, y)
            exact, _ = over(row[2] for row in hits)
            # K8 uses 44 B including controls. A 32-bit key packs the exact
            # 1/1024 m grid and ID. Charge three 12 B merge records (including
            # insertion) + 8 B controls, or five 8 B knots + 4 B count.
            variants = []
            for order in (hits, hits[::-1], hits[::2] + hits[1::2]):
                merged, _ = merge_layers(order, 2, over)
                curve, leak = compress_visibility(order, 4)
                variants.append(dict(merge_error=error(merged, exact), curve_error=error(curve, exact),
                                     leakage=leak))
            result[f'{name}-{frame}'] = variants
    return result


def visibility_sample(hits, masks, background, exact_layers, over):
    front = hits[:exact_layers]
    behind = background
    for _, identity, color in hits[exact_layers:]:
        if masks[identity] < color[3]:
            behind = tuple(v / color[3] for v in color[:3])
            break
    return over((row[2] for row in front), behind)[0]


def stochastic(over, error, seeds=64):
    # Enderton et al., Stochastic Transparency (I3D '10); Laine and Karras,
    # Stratified Sampling for Stochastic Transparency, EGSR '11 §§3–4;
    # Brüll, Kern and Grosch, Spatio-Temporal Dithering for Order-Independent
    # Transparency on Ray Tracing Hardware, EGSR '25. This offline schedule uses
    # randomized cyclic strata, with no ray history or claim of hardware MSAA.
    result = {}
    for schedule, near in [('independent', 0), ('shared', 0), ('stratified', 0), ('dither', 0),
                           ('independent', 1), ('independent', 2)]:
        for rays in (1, 2, 4):
            for region in ('crossing', 'edge', 'tie', 'blocker'):
                frames = []
                for frame in range(8):
                    # Move a slanted edge by 1/8 pixel per frame and cut at frame 6.
                    phase = frame if frame < 6 else frame - 8
                    distance = 0 if region == 'tie' else (phase - 2.5) / 8
                    hits = [(4 + distance, 0, (.25, 0., 0., .25)), (4 - distance, 1, (0., 0., .5, .5))]
                    if region == 'edge':
                        hits.append((2., 2, (0., .75, 0., .75)))
                    background = (.125, .25, .125) if region == 'blocker' else (0., 0., 0.)
                    if region == 'blocker':
                        hits = [row for row in hits if row[0] < 3]
                    hits.sort()
                    paths = []
                    for ray in range(rays):
                        x = (ray + .5) / rays
                        y = ((ray * 3) % rays + .5) / rays
                        path = [row for row in hits if row[1] != 2 or abs(x - .25*y - phase/8) < .25]
                        paths.append(path)
                    exact = [over((row[2] for row in path), background)[0] for path in paths]
                    samples = []
                    for seed in range(seeds):
                        rng = random.Random(seed * 1024 + (0 if schedule == 'dither' else frame))
                        offsets = [rng.random() for _ in range(3)]
                        values = []
                        for ray, path in enumerate(paths):
                            if schedule == 'shared':
                                masks = [rng.random()] * 3
                            elif schedule == 'independent':
                                masks = [rng.random() for _ in range(3)]
                            else:
                                shift = frame / 8 if schedule == 'dither' else 0.
                                masks = [(offset + ray/rays + shift) % 1 for offset in offsets]
                            values.append(visibility_sample(path, masks, background, near, over))
                        samples.append(tuple(fmean(v[c] - e[c] for v, e in zip(values, exact)) for c in range(3)))
                    frames.append(samples)
                channels = [column for samples in frames for column in zip(*samples)]
                result[f'{schedule}-{near}-{rays}-{region}'] = dict(
                    bias=max(abs(fmean(column)) for column in channels),
                    variance=max(pvariance(column) for column in channels),
                    flicker=fmean(error(a, b) for earlier, later in zip(frames, frames[1:])
                                  for a, b in zip(earlier, later)),
                    convergence=[max(abs(fmean(column[:n])) for column in channels) for n in (1, 8, seeds)])
    return result


def power_moments(hits):
    return [math.fsum(-math.log1p(-color[3]) * (z / 8 - 1)**power
                      for z, _, color in hits) for power in (1, 2, 3, 4, 0)]


def analytical_front(values, depth):
    """Double-precision counterpart of the query-constrained quadrature in ResolveMain."""
    m = [1.] + [.9995 * v / values[-1] + .0005 * uniform
                for v, uniform in zip(values, (0, 1/3, 0, .2))]
    a, b, c, d = (right - depth * left for left, right in zip(m, m[1:]))
    determinant = b*b - a*c
    if abs(determinant) < 1e-7:
        return float(m[1] < depth)
    center = (b*c - a*d) / (2 * determinant)
    radius = math.sqrt(max(0., center**2 - (c*c - b*d) / determinant))
    if radius < 1e-7:
        return 0.
    nodes = (center - radius, center + radius)
    return min(1., max(0., sum((b - other*a) / ((node-depth) * (node-other))
                               for node, other in zip(nodes, reversed(nodes)) if node < depth)))


def transmittance_errors(hits, reference, stored):
    reconstruction = quantization = 0.
    exact = 1.
    for depth, _, color in hits:
        z = depth / 8 - 1
        full = math.exp(-reference[-1] * analytical_front(reference, z))
        limited = math.exp(-stored[-1] * analytical_front(stored, z))
        reconstruction = max(reconstruction, abs(exact - full))
        quantization = max(quantization, abs(full - limited))
        exact *= 1 - color[3]
    return reconstruction, quantization


def fitted_control(scenes, fragments, over, error):
    # Tsopouridis, Vasilakis and Fudos, Neural Moment Transparency,
    # https://doi.org/10.2312/egs.20241029. Test a much smaller linear predictor
    # of the fraction of optical depth before a query, trained by ridge regression.
    def features(values, z, depths):
        return [1., z, z*z, len(depths)/8, min(depths), max(depths), values[-1]/8,
                *(v / values[-1] for v in values[:4])]

    def examples(hits):
        values = power_moments(hits)
        depths = [z/8 - 1 for z, _, _ in hits]
        return [(features(values, z, depths), values, z) for z in depths]

    rng = random.Random(1914)
    rows = []
    for _ in range(256):
        hits = [(depth, i, (0, 0, 0, rng.choice((.125, .25, .5, .75))))
                for i, depth in enumerate(sorted(rng.sample(range(1, 16), rng.randrange(2, 7))))]
        prior = 0.
        for (inputs, values, _), (_, _, color) in zip(examples(hits), hits):
            rows.append(inputs + [prior / values[-1]])
            prior -= math.log1p(-color[3])
    columns = list(zip(*rows))
    matrix = [[math.fsum(x*y for x, y in zip(a, b)) + .001 * (i == j) for j, b in enumerate(columns)]
              for i, a in enumerate(columns[:-1])]
    for i in range(len(matrix)):
        pivot = matrix[i][i]
        matrix[i] = [v/pivot for v in matrix[i]]
        for j, row in enumerate(matrix):
            if i != j:
                matrix[j] = [v - row[i]*w for v, w in zip(row, matrix[i])]
    weights = [row[-1] for row in matrix]
    cases = {'empty': [], 'single': [(4, 0, (.5, 0, 0, .5))]}
    for i, scene in enumerate(scenes):
        cases[f'deep-{i}'] = fragments(scene, 18, 10)[0]
    cases['rear'] = cases['deep-0'] + [(15, 32, (0., 0., 4., 255/256))]
    cases['tie'] = fragments(scenes[0], 22, 46)[0]
    result = dict(coefficients=weights, extra_bytes_per_pixel=12, coefficient_bytes=4*len(weights))
    for label, hits in cases.items():
        exact = over(row[2] for row in hits)[0]
        for model in ('analytical', 'fitted'):
            estimates = []
            for inputs, values, z in examples(hits):
                fraction = (analytical_front(values, z) if model == 'analytical'
                            else min(1., max(0., math.fsum(x*y for x, y in zip(inputs, weights)))))
                estimates.append(1. if len(hits) == 1 else math.exp(-fraction * values[-1]))
            rgb = [math.fsum(t * row[2][c] for t, row in zip(estimates, hits)) for c in range(3)]
            result[model + '-' + label] = error(rgb, exact)
    return result
