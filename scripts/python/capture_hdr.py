"""Validate and read Ludus linear HDR capture files."""
import hashlib
import math
import struct


# Render graph capture flags (modules/content/render_graph_format/include/ludus/content/render_graph_format/capture.h).
GRAPH_FLAGS = {'partial': 1, 'failed': 2, 'limit_override': 4, 'orthographic': 8, 'reverse_depth': 16, 'infinite_far': 32}
GRAPH_MAXIMUM_SAMPLES = 65536
HEADER_BYTES = 256
PIXEL = struct.Struct('<fffI')
GRAPH_MAGIC = b'LURGCAP\0'
REFERENCE_MAGIC = b'LUHDR01\0'
# LIGHTING_PROFILE_VERSION (modules/graphics/renderer/include/ludus/graphics/renderer/lighting_layout.h).
REFERENCE_PROFILE_VERSION = 9

# LUHDR01 flags and the combinations each one admits. The owner is REFERENCE_HDR_FLAG_RULES in
# modules/graphics/renderer/src/internal/reference_hdr_format.h; test_ray_reference.py compares the two.
REFERENCE_FLAGS = {
    'cpu_oracle': 1, 'center_rays': 2, 'orthographic': 4, 'reverse_depth': 8, 'infinite_far': 16, 'partial': 32,
    'gpu_compute': 64, 'resampled_light': 128, 'optical': 256, 'medium': 512, 'multiple_scattering': 1024,
    'utd_connection': 2048, 'fraunhofer_connection': 4096, 'visible_spectrum': 8192, 'bidirectional': 16384,
    'utd_multiple_edge_connection': 32768, 'wave_light_sampling': 65536, 'polarimetric': 131072,
    'light_subpaths': 262144, 'conducting_edge': 524288, 'thin_lens': 1048576, 'spherical_cap_vndf': 2097152,
}
# Flag: (at least one of these is required, none of these is allowed). Each excluded pair is listed once.
REFERENCE_FLAG_RULES = {
    'cpu_oracle': ((), ('gpu_compute',)),
    'infinite_far': (('reverse_depth',), ('orthographic',)),
    'resampled_light': ((), ('optical',)),
    'optical': (('cpu_oracle', 'gpu_compute'), ()),
    'medium': (('cpu_oracle', 'gpu_compute'),
               ('utd_connection', 'fraunhofer_connection', 'visible_spectrum', 'bidirectional',
                'utd_multiple_edge_connection', 'wave_light_sampling', 'light_subpaths')),
    'utd_connection': (('optical',), ('fraunhofer_connection', 'utd_multiple_edge_connection')),
    'fraunhofer_connection': (('optical',), ('utd_multiple_edge_connection',)),
    'visible_spectrum': (('optical',), ()),
    'bidirectional': (('optical',), ('light_subpaths',)),
    'utd_multiple_edge_connection': (('optical',), ()),
    'wave_light_sampling': (('optical',), ()),
    'polarimetric': (('optical',), ('light_subpaths',)),
    'light_subpaths': (('optical',), ('conducting_edge',)),
    'conducting_edge': (('utd_connection', 'utd_multiple_edge_connection'), ()),
    'thin_lens': ((), ('orthographic',)),
}
# Reported optical setting: (value when every flag is clear, {flag: value}).
OPTICAL_SETTINGS = {
    'optical_connection': ('angular_spectrum', {'utd_connection': 'utd_edge_diffraction',
                                                'fraunhofer_connection': 'fraunhofer_edge_diffraction',
                                                'utd_multiple_edge_connection': 'utd_multiple_edge_diffraction'}),
    'optical_spectrum': ('monochromatic', {'visible_spectrum': 'visible'}),
    'optical_path_sampling': ('camera_subpaths', {'bidirectional': 'bidirectional',
                                                  'light_subpaths': 'bidirectional_light_subpaths'}),
    'optical_light_sampling': ('classical', {'wave_light_sampling': 'wave_terms'}),
    'optical_polarization': ('scalar', {'polarimetric': 'polarimetric'}),
    'optical_edge_boundary': ('absorbing', {'conducting_edge': 'conducting'}),
}
# Settings that change the integral a capture estimates. Traversal, light sampling, path sampling, seed and roulette
# depth only select an estimator of it; the scene fingerprint and camera are compared separately.
INTEGRAL_SETTINGS = ('optical_wavelength_world', 'optical_connection', 'optical_spectrum', 'optical_polarization',
                     'optical_edge_boundary', 'medium', 'material_profile', 'max_depth', 'secondary_distance',
                     'center_rays', 'texture_mip', 'thin_lens')
# Polarimetric capture settings that change the image and have no header field.
UNRECORDED_POLARIMETRIC_SETTINGS = ('optical_analyzer', 'optical_light_polarizer', 'optical_plate')


def read_pixels(data, maximum_samples, keep_pixels):
    """Validate sample records and optionally retain the decoded tuples."""
    minimum = maximum_samples
    maximum = 0
    pixels = [] if keep_pixels else None
    for red, green, blue, samples in PIXEL.iter_unpack(memoryview(data)[HEADER_BYTES:]):
        if not (0 <= red < math.inf and 0 <= green < math.inf and 0 <= blue < math.inf):
            raise ValueError('Nonfinite or negative radiance')
        if samples > maximum_samples:
            raise ValueError(f'Pixel sample count {samples} exceeds the limit {maximum_samples}')
        minimum = min(minimum, samples)
        maximum = max(maximum, samples)
        if pixels is not None:
            pixels.append((red, green, blue, samples))
    return minimum, maximum, pixels


def decode_graph_capture(data, keep_pixels):
    """Decode a LURGCAP file: the RT1 pixel record behind a header that identifies the graph and its route."""
    version, header, pixel_bytes, flags, width, height, target, submitted, failed, output, accumulation_pass, authored = \
        struct.unpack_from('<12I', data, 8)
    if (version, header, pixel_bytes) != (1, HEADER_BYTES, PIXEL.size) or flags & ~63 or not width or not height:
        raise ValueError('Unsupported render graph capture version/header')
    if len(data) != HEADER_BYTES + width * height * PIXEL.size or not 1 <= target <= GRAPH_MAXIMUM_SAMPLES or submitted > target:
        raise ValueError('Invalid capture extent or sample counts')
    minimum, maximum, pixels = read_pixels(data, submitted, keep_pixels)
    if not flags & (GRAPH_FLAGS['partial'] | GRAPH_FLAGS['failed']) and minimum < target:
        raise ValueError('Complete capture has uncommitted pixels')
    if bool(flags & GRAPH_FLAGS['failed']) != bool(failed):
        raise ValueError('Failure flag disagrees with the failed pixel count')
    revision, = struct.unpack_from('<Q', data, 56)
    metadata = dict(kind='render_graph', schema=version, width=width, height=height, target_samples=target,
                    submitted_samples=submitted, failed_pixels=failed, output_resource=output,
                    accumulation_pass=accumulation_pass, authored_limit=authored, flags=flags,
                    **{name: bool(flags & bit) for name, bit in GRAPH_FLAGS.items()},
                    scene_revision=revision, package_identity=data[64:96].hex(), scene_identity=data[96:128].hex(),
                    minimum_samples=minimum, maximum_samples=maximum,
                    world_to_clip=list(struct.unpack_from('<16f', data, 128)),
                    camera_position=list(struct.unpack_from('<3f', data, 192)),
                    sha256=hashlib.sha256(data).hexdigest())
    return metadata, pixels


def read_reference_flags(flags):
    """Return the names of the set flags, or raise for an unknown bit or a combination the renderer never writes."""
    unknown = flags & ~sum(REFERENCE_FLAGS.values())
    if unknown:
        raise ValueError(f'Unknown capture flags {unknown:#x}. Read this file with the tools of the Ludus version '
                         'that wrote it')
    names = {name for name, bit in REFERENCE_FLAGS.items() if flags & bit}
    for name, (required, excluded) in REFERENCE_FLAG_RULES.items():
        if name not in names:
            continue
        if required and names.isdisjoint(required):
            raise ValueError(f'Capture flag {name} requires {" or ".join(required)}')
        conflicts = [other for other in excluded if other in names]
        if conflicts:
            raise ValueError(f'Capture flag {name} cannot be combined with {" or ".join(conflicts)}')
    return names


def decode(data, *, keep_pixels=True):
    """Return capture metadata and, by default, row-major (R, G, B, count) tuples."""
    if len(data) >= HEADER_BYTES and data[:8] == GRAPH_MAGIC:
        return decode_graph_capture(data, keep_pixels)
    if len(data) < HEADER_BYTES or data[:8] != REFERENCE_MAGIC:
        raise ValueError('Not a LUHDR01 capture')
    schema, profile, sampler, header, width, height, target, depth, roulette, flags = struct.unpack_from('<10I', data, 8)
    # Sampler 1 is UniformArea light sampling; flag 128 marks the resampled samplers, 2 for
    # ResampledProjectedSolidAngle and 3 for ResampledFormFactor. Sampler 4 separates directional lights.
    if (schema, header) != (1, HEADER_BYTES) or not 1 <= profile <= REFERENCE_PROFILE_VERSION or not width or not height:
        raise ValueError('Unsupported capture profile/header')
    names = read_reference_flags(flags)
    if (sampler, 'resampled_light' in names) not in ((1, False), (2, True), (3, True), (4, False)):
        raise ValueError('Unsupported sampler version or light-sampling flag')
    is_explicit_traversal = not names.isdisjoint(('cpu_oracle', 'gpu_compute'))
    if sampler == 4 and not is_explicit_traversal:
        raise ValueError('Separate directional sampling requires CPU oracle or GPU compute')
    expected_bytes = HEADER_BYTES + width * height * PIXEL.size
    if len(data) != expected_bytes:
        raise ValueError(f'Capture is {len(data)} bytes, but {width}x{height} pixels need {expected_bytes}')
    if not 1 <= target <= 16777215 or not 1 <= depth <= 64 or not 1 <= roulette <= 64:
        raise ValueError('Invalid capture sampling limits')
    optical_wavelength = struct.unpack_from('<f', data, 92)[0]
    if not math.isfinite(optical_wavelength) or optical_wavelength < 0 or ('optical' in names) != (optical_wavelength > 0):
        raise ValueError('Invalid optical wavelength/flag')
    if 'optical' in names and sampler != 1:
        raise ValueError('Optical captures require UniformArea light sampling')
    # Flag 512 marks a bounded medium: RGB absorption per metre at byte 184, boundary triangles at 196, RGB single
    # scattering per metre at 200 and the phase function at 212 (0 isotropic, 1 Rayleigh), zero in absorbing-only and
    # earlier files.
    absorption = list(struct.unpack_from('<3f', data, 184))
    medium_triangles = struct.unpack_from('<I', data, 196)[0]
    scattering = list(struct.unpack_from('<3f', data, 200))
    phase = struct.unpack_from('<I', data, 212)[0]
    if 'medium' in names:
        if not 1 <= medium_triangles <= 4096 or not all(math.isfinite(value) and 0 <= value <= 10000
                                                        for value in absorption + scattering) or phase > 1:
            raise ValueError('Invalid medium absorption, scattering, phase or boundary')
    elif medium_triangles != 0 or any(absorption) or any(scattering) or phase != 0:
        raise ValueError('Medium fields without the medium flag')
    # Flag 1048576 marks ReferenceThinLens: FP32 aperture diameter and focus distance at 216 and 220 in world units (zero
    # focus is infinity), the uint32 blade count at 224 and the FP32 blade rotation in radians at 228.
    aperture, focus = struct.unpack_from('<2f', data, 216)
    blades, rotation = struct.unpack_from('<If', data, 224)
    if 'thin_lens' in names:
        if not (0 < aperture < math.inf and 0 <= focus < math.inf and math.isfinite(rotation)) \
                or (blades != 0 and not 3 <= blades <= 32):
            raise ValueError('Invalid thin-lens aperture, focus or blades')
    elif aperture != 0 or focus != 0 or blades != 0 or rotation != 0:
        raise ValueError('Lens fields without the thin-lens flag')
    minimum, maximum, pixels = read_pixels(data, 16777215, keep_pixels)
    if 'partial' not in names and minimum < target:
        raise ValueError('Complete capture has uncommitted pixels')
    seed, revision, low, high = struct.unpack_from('<4Q', data, 48)
    metadata = dict(schema=schema, profile=profile, sampler=sampler, width=width, height=height,
                    optical_wavelength_world=optical_wavelength,
                    **{setting: next((value for name, value in values.items() if name in names), default)
                       if 'optical' in names else None
                       for setting, (default, values) in OPTICAL_SETTINGS.items()},
                    unrecorded_settings=list(UNRECORDED_POLARIMETRIC_SETTINGS) if 'polarimetric' in names else [],
                    target_samples=target, max_depth=depth, roulette_depth=roulette, flags=flags,
                    seed=seed, revision=revision, scene_fingerprint=f'{high:016x}{low:016x}',
                    traversal='cpu_oracle' if 'cpu_oracle' in names else 'gpu_compute' if 'gpu_compute' in names else
                    'native_queries',
                    light_sampling={1: 'uniform_area', 2: 'resampled_projected_solid_angle',
                                    3: 'resampled_form_factor', 4: 'separate_directional'}[sampler],
                    material_profile='multiple_scattering_ggx' if 'multiple_scattering' in names else 'single_scattering',
                    visible_normal_proposal='spherical_cap' if 'spherical_cap_vndf' in names else 'disk_warp',
                    thin_lens=dict(aperture_diameter_world=aperture, focus_distance_world=focus or None,
                                   blade_count=blades, blade_rotation_radians=rotation) if 'thin_lens' in names else None,
                    **{name: name in names for name in ('center_rays', 'orthographic', 'reverse_depth', 'infinite_far',
                                                     'partial')},
                    minimum_samples=minimum, maximum_samples=maximum,
                    secondary_distance=struct.unpack_from('<f', data, 80)[0], texture_mip=struct.unpack_from('<I', data, 84)[0],
                    light_count=struct.unpack_from('<I', data, 88)[0], world_to_clip=list(struct.unpack_from('<16f', data, 96)),
                    camera_position=list(struct.unpack_from('<3f', data, 160)), environment=list(struct.unpack_from('<3f', data, 172)),
                    medium=dict(absorption_per_world=absorption, scattering_per_world=scattering,
                                phase=('isotropic', 'rayleigh')[phase],
                                boundary_triangles=medium_triangles) if 'medium' in names else None,
                    sha256=hashlib.sha256(data).hexdigest())
    return metadata, pixels
