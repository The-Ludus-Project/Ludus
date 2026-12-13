"""Independent forward integration for the localized and spherical-gradient experiments."""

from functools import cache
import math

from fixtures import HEIGHT, INNER, OUTER, SPOT_SPAN

# Thanks to Yufeng Zhu et al., “Estimating Diffusion Parameters from Polarized
# Spherical-Gradient Illumination”, IEEE CG&A 33(3), pp. 35–40, Fig. 2,
# https://www.cs.wm.edu/~ppeers/publications/Zhu2013EDP/Zhu_CGA2013.pdf
# Use the angular comparison, with black-albedo subtraction replacing polarization.
# Fit Ludus's d directly, without the paper's dipole calibration.
CUTOFF = 20
MIXTURE = ((.25, 1), (.75, 3))


def angular_moment():
    """First moment of the transmitted cosine lobe with the transported axial view."""
    first = zeroth = 0
    steps = 1024
    for i in range(steps):
        cosine = (i + .5) / steps
        half_cosine = math.sqrt((1 + cosine) / 2)
        transmission = .96 * (1 - (1 - half_cosine) ** 5)
        zeroth += cosine * transmission
        first += cosine ** 2 * transmission
    return first / zeroth


MOMENT = angular_moment()


def response(radius, distance):
    """Gradient / constant. Integrate in chord distance, for which dA = 2 pi r dr."""
    if radius == 0:
        return 1 + MOMENT
    limit = min(math.sqrt(2) * radius, CUTOFF * distance)
    mass = second = 0
    for weight, scale in MIXTURE:
        length = scale * distance
        t = limit / length
        mass += weight * (1 - math.exp(-t))
        second += weight * length ** 2 * (2 - math.exp(-t) * (t * t + 2 * t + 2))
    # The azimuth-averaged local gradient is proportional to the local normal's Y.
    return 1 + MOMENT * (1 - second / (2 * radius ** 2 * mass))


def fit(observations):
    """Least squares over the known radii only. A plane has no angular distance signal."""
    if not observations or any(radius <= 0 for radius in observations):
        raise ValueError("At least one curved patch is required")

    def loss(distance):
        return sum((response(r, distance) - value) ** 2 for r, value in observations.items())

    low, high = .00005, .01
    for _ in range(48):
        step = (high - low) / 3
        if loss(low + step) < loss(high - step):
            high -= step
        else:
            low += step
    return (low + high) / 2


@cache
def predict_spread(distance):
    """RMS projected radius inside the flat crop's inscribed disk, in metres.

    Integrate the spot irradiance rings against profile displacement rings. Resolve
    clipping analytically in azimuth. The view is near axial over this small crop.
    """
    aperture = SPOT_SPAN / 2
    support = HEIGHT * math.sqrt(1 / OUTER ** 2 - 1)
    incident_steps, profile_steps = 96, 512
    mass = second = 0
    for i in range(incident_steps):
        x = support * (i + .5) / incident_steps
        cosine = HEIGHT / math.hypot(HEIGHT, x)
        cone = min(1, (cosine - OUTER) / (INNER - OUTER))
        incident = x * cosine ** 3 * cone ** 2
        for j in range(profile_steps):
            t = CUTOFF * (j + .5) / profile_steps
            r = t * distance
            mean_square = x * x + r * r
            cross = 2 * x * r
            cut = (aperture ** 2 - mean_square) / cross
            if cut <= -1:
                break
            angle = math.acos(min(1, cut))
            weight = incident * sum(w / s * math.exp(-t / s) for w, s in MIXTURE)
            mass += weight * (math.pi - angle)
            second += weight * (mean_square * (math.pi - angle) - cross * math.sin(angle))
    return math.sqrt(second / mass)
