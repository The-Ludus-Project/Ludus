"""Float64 oracle for the fixed-endpoint connection experiment.

Thanks to Popov, Ramamoorthi, Durand and Drettakis, Probabilistic Connections
for Bidirectional Path Tracing, EGSR 2015, sections 4–5,
https://doi.org/10.1111/cgf.12680. We enumerate a two-draw tournament and
balance on the path and its unused candidates, without a PMF cache.
"""
import numpy as np

from layout import CONNECTION_POOL_SIZE
import rough_pair


def enumerate_choices(scores, guided):
    """One column per ordered pair of uniform draws, breaking ties to the left."""
    left, right = np.indices((CONNECTION_POOL_SIZE, CONNECTION_POOL_SIZE)).reshape(2, -1)
    return np.where(guided & (scores[:, right] < scores[:, left]), right, left)


def check_discrete():
    """Exact connection sum on counting measure, including a badly ranked bright path."""
    scores = np.array([[0, 1, 2, 3]])
    flux = np.array([1, 2, 3, 10])
    camera = np.array([4, 3, 2, 1]) / 10
    light = camera[::-1]
    report = {}
    for method, guided in [('pool-uniform', False), ('pool-guided', True)]:
        choices = enumerate_choices(scores, guided)[0]
        mass = np.bincount(choices, minlength=len(flux)) / len(choices)
        expected = np.array([7, 5, 3, 1] if guided else [4, 4, 4, 4]) / 16
        np.testing.assert_array_equal(mass, expected)
        density = (mass + camera + light) / 3
        np.testing.assert_allclose(density, (expected + 0.5) / 3)
        # Enumerate all realized middle draws and integrate the other splits exactly.
        estimate = flux / density
        total = (estimate[choices].mean() + camera @ estimate + light @ estimate) / 3
        np.testing.assert_allclose(total, 16, rtol=0, atol=1e-12)
        report[method] = dict(mass=mass.tolist(), density=density.tolist(), sum=float(total))
    return report


def sample(draws, pool_draws, receiver, light, width, curvature, half_extent, guided):
    """Replay one split per row, using the supplied frozen pool for each draw."""
    first, second, _, _ = rough_pair.sample('bdpt-mis', draws, receiver, light, width, curvature, half_extent)
    pool = light + rough_pair.cosine_slopes(pool_draws)
    middle = draws[:, 4] < 1/3
    # Other splits generate the path first. Its vertex plus N-1 independent
    # auxiliaries must enter the competing middle density on those paths too.
    pool[~middle, 0] = second[~middle]
    scores = np.sum((2 * pool - light - first[:, None])**2, axis=-1)
    choices = enumerate_choices(scores, guided)
    rows = np.arange(len(draws))
    selection = (draws[:, 5] * choices.shape[1]).astype(int)
    slot = np.where(middle, choices[rows, selection], 0)
    mass = (choices == slot[:, None]).mean(axis=1)
    second = pool[rows, slot]
    physical = rough_pair.evaluate(first, second, receiver, light, width, curvature)[0]
    camera_pdf = rough_pair.projected_density(first - receiver)
    light_pdf = rough_pair.projected_density(second - light)
    first_seed, second_seed = rough_pair.replay(first, second, receiver, light, curvature)
    jacobian = np.prod(rough_pair.derivative(first - second, curvature), axis=-1)
    density = (CONNECTION_POOL_SIZE * mass * camera_pdf * light_pdf + jacobian *
               (camera_pdf * rough_pair.gaussian(first_seed, width) +
                light_pdf * rough_pair.gaussian(second_seed, width))) / 3
    admitted = (np.maximum(abs(first), abs(second)) <= half_extent).all(axis=1)
    return np.column_stack((first, second, np.where(admitted, density, 0),
                            np.where(admitted, physical / density, 0), mass, slot))


def summarize(raw, samples, batch, pooled):
    """Reduce independent observations per receiver. Null counts always count draws."""
    observations = samples // batch if pooled else samples
    mean = raw[:, 0] / observations
    variance = np.maximum(0, raw[:, 1] - observations * mean**2) / (observations - 1)
    return mean, variance, np.sqrt(variance / observations)
