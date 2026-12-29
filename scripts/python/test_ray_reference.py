"""Independent regressions for fixed ray bindings and raw reference export boundaries."""
import importlib.util
from importlib.machinery import SourceFileLoader
import json
from pathlib import Path
import re
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'cmake/shaders'))
import compile_ray  # noqa: E402

loader = SourceFileLoader('reference_hdr', str(ROOT / 'scripts/reference-hdr'))
spec = importlib.util.spec_from_loader(loader.name, loader)
hdr = importlib.util.module_from_spec(spec)
loader.exec_module(hdr)
import capture_hdr  # noqa: E402  (reference-hdr adds scripts/python to the path)
import check_reference_hdr  # noqa: E402

FORMAT_OWNER = ROOT / 'modules/graphics/renderer/src/internal/reference_hdr_format.h'


class RayCookTests(unittest.TestCase):
    def test_bindings_must_preserve_resource_identity(self):
        source = 'intersection_query q; kernel void main0(' + ','.join(
            f'float4 {name} [[buffer({index})]]' for index, name in enumerate(('scene','rays','hits','opacity','parameters'))) + ') {}'
        self.assertEqual(compile_ray.verify_metal(source), 'main0')
        with self.assertRaises(RuntimeError):
            compile_ray.verify_metal(source.replace('scene [[buffer(0)]]', 'scene [[buffer(4)]]').replace('parameters [[buffer(4)]]','parameters [[buffer(0)]]'))
        with self.assertRaises(RuntimeError):
            compile_ray.verify_metal(source + 'kernel void other() {}')

    def test_malformed_instruction_rejects_before_shader_publication(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / 'bad.spv'
            path.write_bytes(struct.pack('<6I',0x07230203,0x10500,0,1,0,17))
            with self.assertRaises(RuntimeError):
                compile_ray.verify_spirv(path)


def read_native_flags():
    """Parse the writer's flag constants and REFERENCE_HDR_FLAG_RULES from their owner header."""
    text = re.sub(r'//[^\n]*', '', FORMAT_OWNER.read_text(encoding='utf-8'))
    flags = {name.lower(): int(value)
             for name, value in re.findall(r'\bHDR_(\w+)_FLAG = (\d+);', text)}

    def read_names(expression):
        names = [] if expression.strip() == '0' else [term.strip() for term in expression.split('|')]
        return {re.fullmatch(r'HDR_(\w+)_FLAG', name).group(1).lower() for name in names}

    rules = {}
    for flag, required, excluded in re.findall(r'ReferenceHdrFlagRule\{HDR_(\w+)_FLAG,([^,}]*),([^,}]*)\}', text):
        rules[flag.lower()] = (read_names(required), read_names(excluded))
    return flags, rules


class ReferenceFlagTests(unittest.TestCase):
    """The reader's flag table against the native owner, and each rejected combination beside an accepted one."""

    CPU = 1 | 32
    GPU = 64 | 32
    WAVELENGTH = 550e-9

    def make(self, flags, *, wavelength=None, medium=None, sampler=1):
        data = bytearray(256)
        data[:8] = b'LUHDR01\0'
        struct.pack_into('<10I', data, 8, 1, 1, sampler, 256, 2, 1, 4, 3, 2, flags)
        struct.pack_into('<f', data, 92, (self.WAVELENGTH if flags & 256 else 0) if wavelength is None else wavelength)
        if flags & 512 if medium is None else medium:
            struct.pack_into('<3fI', data, 184, 0.5, 1, 2, 12)
        return data + struct.pack('<fffIfffI', 1, 2, 3, 4, 0, 0, 0, 0)

    def reject(self, cause, flags, **fields):
        with self.assertRaisesRegex(ValueError, cause):
            hdr.decode(self.make(flags, **fields))

    def test_flag_table_matches_the_native_writer(self):
        flags, rules = read_native_flags()
        self.assertEqual(capture_hdr.REFERENCE_FLAGS, flags)
        self.assertEqual(sorted(flags.values()), [1 << bit for bit in range(len(flags))])
        self.assertEqual(set(rules), set(flags))
        reader = {name: tuple(set(names) for names in capture_hdr.REFERENCE_FLAG_RULES.get(name, ((), ())))
                  for name in flags}
        self.assertEqual(reader, rules)

    def test_every_optical_flag_has_one_reported_value(self):
        mapped = [name for _, values in capture_hdr.OPTICAL_SETTINGS.values() for name in values]
        dependent = {name for name, (required, _) in capture_hdr.REFERENCE_FLAG_RULES.items()
                     if 'optical' in required or name == 'conducting_edge'}
        self.assertEqual(sorted(mapped), sorted(dependent))

    def test_optical_flags_report_their_setting(self):
        for extra, expected in (
                (0, {}),
                (2048, dict(optical_connection='utd_edge_diffraction')),
                (4096, dict(optical_connection='fraunhofer_edge_diffraction')),
                (32768, dict(optical_connection='utd_multiple_edge_diffraction')),
                (8192, dict(optical_spectrum='visible')),
                (16384, dict(optical_path_sampling='bidirectional')),
                (262144, dict(optical_path_sampling='bidirectional_light_subpaths')),
                (65536, dict(optical_light_sampling='wave_terms')),
                (131072, dict(optical_polarization='polarimetric')),
                (32768 | 524288, dict(optical_connection='utd_multiple_edge_diffraction',
                                      optical_edge_boundary='conducting'))):
            for traversal in (self.CPU, self.GPU):
                with self.subTest(extra=extra, traversal=traversal):
                    metadata, pixels = hdr.decode(self.make(traversal | 256 | extra))
                    self.assertEqual({name: metadata[name] for name in capture_hdr.OPTICAL_SETTINGS},
                                     dict(dict(optical_connection='angular_spectrum', optical_spectrum='monochromatic',
                                               optical_path_sampling='camera_subpaths',
                                               optical_light_sampling='classical', optical_polarization='scalar',
                                               optical_edge_boundary='absorbing'), **expected))
                    self.assertEqual(pixels, [(1, 2, 3, 4), (0, 0, 0, 0)])

    def test_geometric_captures_report_no_optical_setting(self):
        for flags in (32, self.CPU, self.GPU):
            metadata, _ = hdr.decode(self.make(flags))
            self.assertEqual({metadata[name] for name in capture_hdr.OPTICAL_SETTINGS}, {None})
            self.assertEqual(metadata['unrecorded_settings'], [])

    def test_polarimetric_captures_name_the_settings_the_file_omits(self):
        metadata, _ = hdr.decode(self.make(self.GPU | 256 | 131072))
        self.assertEqual(metadata['unrecorded_settings'],
                         ['optical_analyzer', 'optical_light_polarizer', 'optical_plate'])

    def test_medium_admits_polarimetric_angular_spectrum_only(self):
        metadata, _ = hdr.decode(self.make(self.GPU | 256 | 512 | 131072))
        self.assertEqual((metadata['optical_polarization'], metadata['medium']['boundary_triangles']),
                         ('polarimetric', 12))
        # The same operator, spectrum or sampling bit decodes in vacuum.
        for name in ('utd_connection', 'fraunhofer_connection', 'utd_multiple_edge_connection', 'visible_spectrum',
                     'bidirectional', 'light_subpaths', 'wave_light_sampling'):
            with self.subTest(name=name):
                flags = self.GPU | 256 | capture_hdr.REFERENCE_FLAGS[name]
                hdr.decode(self.make(flags))
                self.reject(f'medium cannot be combined with {name}$', flags | 512)

    def test_optical_flags_need_an_optical_capture(self):
        for name in ('utd_connection', 'fraunhofer_connection', 'utd_multiple_edge_connection', 'visible_spectrum',
                     'bidirectional', 'light_subpaths', 'wave_light_sampling', 'polarimetric'):
            with self.subTest(name=name):
                bit = capture_hdr.REFERENCE_FLAGS[name]
                hdr.decode(self.make(self.CPU | 256 | bit))
                self.reject(f'{name} requires optical$', self.CPU | bit)

    def test_incompatible_optical_flags_are_named(self):
        for accepted, added, cause in (
                (256 | 32768, 2048, 'utd_connection cannot be combined with utd_multiple_edge_connection'),
                (256 | 32768, 4096, 'fraunhofer_connection cannot be combined with utd_multiple_edge_connection'),
                (256 | 2048, 4096, 'utd_connection cannot be combined with fraunhofer_connection'),
                (256 | 262144, 16384, 'bidirectional cannot be combined with light_subpaths'),
                (256 | 262144, 131072, 'polarimetric cannot be combined with light_subpaths'),
                (256 | 2048 | 524288, 262144, 'light_subpaths cannot be combined with conducting_edge')):
            with self.subTest(accepted=accepted, added=added):
                hdr.decode(self.make(self.GPU | accepted))
                self.reject(cause, self.GPU | accepted | added)
        for operator in (2048, 32768):
            hdr.decode(self.make(self.CPU | 256 | operator | 524288))
        for operator in (0, 4096):
            self.reject('conducting_edge requires utd_connection or utd_multiple_edge_connection',
                        self.CPU | 256 | operator | 524288)

    def test_unknown_bits_are_named(self):
        accepted = self.CPU | 256 | 32768 | capture_hdr.REFERENCE_FLAGS['conducting_edge']
        hdr.decode(self.make(accepted))
        self.reject('Unknown capture flags 0x400000', accepted | max(capture_hdr.REFERENCE_FLAGS.values()) << 1)
        self.reject('Unknown capture flags 0x80000000', self.CPU | 1 << 31)

    def test_malformed_length_and_counts_keep_their_cause(self):
        flags = self.CPU | 256 | 32768
        data = self.make(flags)
        hdr.decode(data)
        for malformed in (data[:-1], data + b'\0'):
            with self.assertRaisesRegex(ValueError, f'Capture is {len(malformed)} bytes, but 2x1 pixels need 288'):
                hdr.decode(malformed)
        with self.assertRaisesRegex(ValueError, 'Complete capture has uncommitted pixels'):
            hdr.decode(self.make(flags & ~32))
        struct.pack_into('<I', data, 256 + 12, 1 << 24)
        with self.assertRaisesRegex(ValueError, 'Pixel sample count 16777216 exceeds'):
            hdr.decode(data)

    def test_camera_and_sampler_flags(self):
        metadata, _ = hdr.decode(self.make(self.CPU | 8 | 16))
        self.assertEqual((metadata['orthographic'], metadata['reverse_depth'], metadata['infinite_far']),
                         (False, True, True))
        self.reject('infinite_far requires reverse_depth', self.CPU | 16)
        self.reject('infinite_far cannot be combined with orthographic', self.CPU | 4 | 8 | 16)
        self.reject('resampled_light cannot be combined with optical', self.CPU | 128 | 256, sampler=2)


class ReferenceRoundTripCheckTests(unittest.TestCase):
    """check_reference_hdr.py must fail on a lost setting and on a coverage gap, not only on a decoder error."""

    def write_request(self, directory, **settings):
        path = Path(directory) / 'request.json'
        path.write_text(json.dumps(dict(settings, float32_bits=dict(optical_wavelength_world=[
            struct.unpack('<I', struct.pack('<f', 550e-9))[0]]))), encoding='utf-8')
        return path

    def test_requested_settings_are_compared_exactly(self):
        data = ReferenceFlagTests().make(64 | 32 | 256 | 32768)
        metadata, _ = hdr.decode(data)
        with tempfile.TemporaryDirectory() as directory:
            accepted = dict(optical_polarization='scalar', seed=0, optical_connection='utd_multiple_edge_diffraction')
            check_reference_hdr.check_settings(
                'accepted', metadata, check_reference_hdr.read_request(self.write_request(directory, **accepted)))
            for changed in (dict(seed=1), dict(optical_connection='angular_spectrum')):
                expected = check_reference_hdr.read_request(self.write_request(directory, **dict(accepted, **changed)))
                with self.assertRaisesRegex(RuntimeError, next(iter(changed))):
                    check_reference_hdr.check_settings('changed', metadata, expected)
        # The neighbouring float32 is another wavelength.
        struct.pack_into('<I', data, 92, struct.unpack_from('<I', data, 92)[0] + 1)
        with tempfile.TemporaryDirectory() as directory:
            expected = check_reference_hdr.read_request(self.write_request(directory, **accepted))
        with self.assertRaisesRegex(RuntimeError, 'optical_wavelength_world'):
            check_reference_hdr.check_settings('nudged', hdr.decode(data)[0], expected)

    def test_pairs_join_complete_files_of_one_request(self):
        names = ('a.1.cpu_oracle', 'a.1.gpu_compute', 'a.1.partial.cpu_oracle', 'a.1.partial.gpu_compute',
                 'a.2.cpu_oracle', 'b.1.cpu_oracle', 'b.1.gpu_compute')
        captures = [Path(f'{name}.luhdr') for name in names]
        pairs = check_reference_hdr.pair_traversals(captures, ['a*'])
        self.assertEqual(pairs, [(captures[0], captures[1])])
        self.assertEqual(len(check_reference_hdr.pair_traversals(captures, ['a*', 'b*'])), 2)

    def test_missing_gpu_settings_are_named(self):
        optical = 64 | 32 | 256
        flags = [64 | 32, optical | 512, optical | 2048 | 524288, optical | 4096, optical | 32768 | 65536,
                 optical | 8192 | 16384, optical | 262144, optical | 131072]
        compared = [hdr.decode(ReferenceFlagTests().make(value))[0] for value in flags]
        self.assertEqual(check_reference_hdr.find_missing_settings(compared), [])
        self.assertEqual(check_reference_hdr.find_missing_settings(compared[1:]), ['optical_connection=None'])
        self.assertEqual(check_reference_hdr.find_missing_settings(compared[:1] + compared[2:]),
                         ['optical_medium=True'])
        self.assertEqual(check_reference_hdr.find_missing_settings(compared[:-1]),
                         ['optical_polarization=polarimetric'])


class ReferenceExportTests(unittest.TestCase):
    def capture(self):
        data = bytearray(256)
        data[:8] = b'LUHDR01\0'
        struct.pack_into('<10I',data,8,1,1,1,256,2,1,4,3,2,32)
        return data + struct.pack('<fffIfffI',1,2,3,4,0,0,0,0)

    def test_partial_counts_and_radiance_are_preserved(self):
        metadata, pixels = hdr.decode(self.capture())
        self.assertTrue(metadata['partial'])
        self.assertEqual(metadata['minimum_samples'],0)
        self.assertEqual(pixels[0],(1,2,3,4))

    def test_surface_profile_version_is_preserved(self):
        for profile in range(1, hdr.REFERENCE_PROFILE_VERSION + 1):
            with self.subTest(profile=profile):
                data = self.capture()
                struct.pack_into('<I', data, 12, profile)
                metadata, pixels = hdr.decode(data)
                self.assertEqual(metadata['profile'], profile)
                self.assertEqual(pixels[0], (1, 2, 3, 4))

    def test_reader_accepts_the_version_the_renderer_writes(self):
        layout = ROOT / 'modules/graphics/renderer/include/ludus/graphics/renderer/lighting_layout.h'
        version = re.search(r'LIGHTING_PROFILE_VERSION = (\d+)', layout.read_text(encoding='utf-8'))
        self.assertEqual(hdr.REFERENCE_PROFILE_VERSION, int(version.group(1)))
        data = self.capture()
        struct.pack_into('<I', data, 12, hdr.REFERENCE_PROFILE_VERSION + 1)
        with self.assertRaises(ValueError): hdr.decode(data)

    def test_traversal_flags_name_each_implementation(self):
        for flags, traversal in ((32, 'native_queries'), (33, 'cpu_oracle'), (96, 'gpu_compute')):
            with self.subTest(flags=flags):
                data = self.capture()
                struct.pack_into('<I', data, 44, flags)
                metadata, _ = hdr.decode(data)
                self.assertEqual(metadata['traversal'], traversal)
        data = self.capture()
        struct.pack_into('<I', data, 44, 97)
        with self.assertRaises(ValueError): hdr.decode(data)
        struct.pack_into('<I', data, 44, 288)
        with self.assertRaises(ValueError): hdr.decode(data)

    def test_center_ray_flag_is_named(self):
        for flags, center_rays in ((33, False), (35, True)):
            with self.subTest(flags=flags):
                data = self.capture()
                struct.pack_into('<I', data, 44, flags)
                metadata, _ = hdr.decode(data)
                self.assertEqual(metadata['center_rays'], center_rays)

    def test_thin_lens_capture_reports_its_aperture_and_focus(self):
        thin_lens = 32 | 64 | 1048576
        data = self.capture()
        struct.pack_into('<I', data, 44, thin_lens)
        struct.pack_into('<2fIf', data, 216, 0.25, 4.0, 5, 0.5)
        metadata, _ = hdr.decode(data)
        self.assertEqual(metadata['thin_lens'], dict(aperture_diameter_world=0.25, focus_distance_world=4.0,
                                                     blade_count=5, blade_rotation_radians=0.5))
        struct.pack_into('<f', data, 220, 0)
        metadata, _ = hdr.decode(data)
        self.assertIsNone(metadata['thin_lens']['focus_distance_world'])
        for lens in ((0, 4, 0, 0), (-1, 4, 0, 0), (float('inf'), 4, 0, 0), (0.25, -1, 0, 0), (0.25, 4, 2, 0),
                     (0.25, 4, 33, 0), (0.25, 4, 5, float('nan'))):
            with self.subTest(lens=lens):
                struct.pack_into('<2fIf', data, 216, *lens)
                with self.assertRaises(ValueError): hdr.decode(data)
        # The fields need the flag, and an orthographic camera has no aperture.
        struct.pack_into('<2fIf', data, 216, 0.25, 4.0, 5, 0.5)
        for flags in (32 | 64, thin_lens | 4):
            with self.subTest(flags=flags):
                struct.pack_into('<I', data, 44, flags)
                with self.assertRaises(ValueError): hdr.decode(data)
        self.assertIsNone(hdr.decode(self.capture())[0]['thin_lens'])

    def test_material_profile_flag_is_named(self):
        for flags, profile in ((96, 'single_scattering'), (1120, 'multiple_scattering_ggx'),
                               (1057, 'multiple_scattering_ggx')):
            with self.subTest(flags=flags):
                data = self.capture()
                struct.pack_into('<I', data, 44, flags)
                metadata, _ = hdr.decode(data)
                self.assertEqual(metadata['material_profile'], profile)
        data = self.capture()
        for flags in (2048 | 96, 4096 | 96):
            with self.subTest(flags=flags):
                struct.pack_into('<I', data, 44, flags)
                with self.assertRaises(ValueError): hdr.decode(data)

    def test_visible_normal_proposal_flag_is_named(self):
        for flags, proposal in ((96, 'disk_warp'), (2097152 | 96, 'spherical_cap'),
                                (2097152 | 33, 'spherical_cap'), (2097152 | 1120, 'spherical_cap')):
            with self.subTest(flags=flags):
                data = self.capture()
                struct.pack_into('<I', data, 44, flags)
                metadata, pixels = hdr.decode(data)
                self.assertEqual(metadata['visible_normal_proposal'], proposal)
                self.assertEqual(pixels[0], (1, 2, 3, 4))

    def test_optical_capture_retains_its_declared_wavelength(self):
        data = self.capture()
        struct.pack_into('<I', data, 44, 32 | 64 | 256)
        struct.pack_into('<f', data, 92, 550e-9)
        metadata, _ = hdr.decode(data)
        self.assertAlmostEqual(metadata['optical_wavelength_world'], 550e-9, delta=1e-13)
        self.assertEqual(metadata['optical_connection'], 'angular_spectrum')
        struct.pack_into('<I', data, 44, 32 | 64 | 256 | 2048)
        metadata, _ = hdr.decode(data)
        self.assertEqual(metadata['optical_connection'], 'utd_edge_diffraction')
        struct.pack_into('<I', data, 44, 32 | 64 | 256 | 4096)
        metadata, _ = hdr.decode(data)
        self.assertEqual(metadata['optical_connection'], 'fraunhofer_edge_diffraction')
        struct.pack_into('<I', data, 44, 32 | 64 | 256 | 2048 | 4096)
        with self.assertRaises(ValueError): hdr.decode(data)
        self.assertIsNone(hdr.decode(self.capture())[0]['optical_connection'])
        self.assertIsNone(hdr.decode(self.capture())[0]['optical_spectrum'])

    def test_spectral_optical_capture_is_identified(self):
        data = self.capture()
        struct.pack_into('<f', data, 92, 550e-9)
        struct.pack_into('<I', data, 44, 32 | 64 | 256)
        self.assertEqual(hdr.decode(data)[0]['optical_spectrum'], 'monochromatic')
        struct.pack_into('<I', data, 44, 32 | 64 | 256 | 2048 | 8192)
        metadata, _ = hdr.decode(data)
        self.assertEqual(metadata['optical_spectrum'], 'visible')
        self.assertEqual(metadata['optical_connection'], 'utd_edge_diffraction')
        # Only an optical capture samples the spectrum.
        struct.pack_into('<f', data, 92, 0)
        struct.pack_into('<I', data, 44, 32 | 64 | 8192)
        with self.assertRaises(ValueError): hdr.decode(data)
        for flags, wavelength in ((96, 550e-9), (352, 0), (288, 550e-9), (352, float('nan'))):
            with self.subTest(flags=flags, wavelength=wavelength):
                struct.pack_into('<I', data, 44, flags)
                struct.pack_into('<f', data, 92, wavelength)
                with self.assertRaises(ValueError): hdr.decode(data)

    def test_bidirectional_optical_capture_is_identified(self):
        data = self.capture()
        struct.pack_into('<f', data, 92, 550e-9)
        struct.pack_into('<I', data, 44, 32 | 64 | 256)
        self.assertEqual(hdr.decode(data)[0]['optical_path_sampling'], 'camera_subpaths')
        struct.pack_into('<I', data, 44, 32 | 64 | 256 | 16384)
        self.assertEqual(hdr.decode(data)[0]['optical_path_sampling'], 'bidirectional')
        self.assertIsNone(hdr.decode(self.capture())[0]['optical_path_sampling'])
        # Only an optical capture traces light subpaths.
        struct.pack_into('<f', data, 92, 0)
        struct.pack_into('<I', data, 44, 32 | 64 | 16384)
        with self.assertRaises(ValueError): hdr.decode(data)

    def test_medium_capture_reports_its_absorption_and_boundary(self):
        data = self.capture()
        struct.pack_into('<I', data, 44, 32 | 64 | 512)
        struct.pack_into('<3f', data, 184, 0.5, 1, 2)
        struct.pack_into('<I', data, 196, 12)
        metadata, _ = hdr.decode(data)
        self.assertEqual(metadata['medium'],
                         dict(absorption_per_world=[0.5, 1, 2], scattering_per_world=[0, 0, 0], phase='isotropic',
                              boundary_triangles=12))
        # A single-scattering medium records its RGB scattering coefficient after the boundary.
        struct.pack_into('<3f', data, 200, 0.25, 0.5, 4)
        metadata, _ = hdr.decode(data)
        self.assertEqual(metadata['medium']['scattering_per_world'], [0.25, 0.5, 4])
        for scattering in ((-1, 0, 0), (0, float('inf'), 0), (0, 0, 20000)):
            with self.subTest(scattering=scattering):
                struct.pack_into('<3f', data, 200, *scattering)
                with self.assertRaises(ValueError): hdr.decode(data)
        # The phase model follows the scattering coefficient; values past Rayleigh are rejected.
        struct.pack_into('<3f', data, 200, 0.25, 0, 0)
        struct.pack_into('<I', data, 212, 1)
        self.assertEqual(hdr.decode(data)[0]['medium']['phase'], 'rayleigh')
        struct.pack_into('<I', data, 212, 2)
        with self.assertRaises(ValueError): hdr.decode(data)
        struct.pack_into('<I', data, 212, 0)
        # An optical medium capture is admitted with the angular-spectrum operator, one wavelength, camera subpaths and
        # classical light sampling, and rejected with any other optical flag.
        struct.pack_into('<f', data, 92, 5e-7)
        struct.pack_into('<I', data, 44, 32 | 64 | 256 | 512)
        self.assertEqual(hdr.decode(data)[0]['medium']['phase'], 'isotropic')
        for optical in (2048, 4096, 8192, 16384, 32768, 65536, 262144):
            with self.subTest(optical=optical):
                struct.pack_into('<I', data, 44, 32 | 64 | 256 | 512 | optical)
                with self.assertRaises(ValueError): hdr.decode(data)
        struct.pack_into('<f', data, 92, 0)
        struct.pack_into('<I', data, 44, 32 | 64)
        struct.pack_into('<3f', data, 184, 0, 0, 0)
        struct.pack_into('<I', data, 196, 0)
        with self.assertRaises(ValueError): hdr.decode(data)
        struct.pack_into('<3f', data, 200, 0, 0, 0)
        vacuum, _ = hdr.decode(self.capture())
        self.assertIsNone(vacuum['medium'])
        # The flag needs a boundary, finite nonnegative absorption and a medium-capable traversal; fields need the flag.
        for flags, absorption, triangles in ((32 | 64 | 512, (0.5, 1, 2), 0), (32 | 64 | 512, (-1, 0, 0), 12),
                                             (32 | 64 | 512, (float('nan'), 0, 0), 12), (32 | 512, (0.5, 1, 2), 12),
                                             (32 | 64, (0.5, 1, 2), 12), (32 | 64, (0, 0, 0), 12)):
            with self.subTest(flags=flags, absorption=absorption, triangles=triangles):
                struct.pack_into('<I', data, 44, flags)
                struct.pack_into('<3f', data, 184, *absorption)
                struct.pack_into('<I', data, 196, triangles)
                with self.assertRaises(ValueError): hdr.decode(data)

    def test_light_sampling_pairs_the_sampler_version_with_its_flag(self):
        for sampler, flags, light_sampling in ((1, 96, 'uniform_area'), (2, 224, 'resampled_projected_solid_angle'),
                                               (2, 161, 'resampled_projected_solid_angle'),
                                               (3, 224, 'resampled_form_factor'),
                                               (4, 96, 'separate_directional'),
                                               (4, 33, 'separate_directional')):
            with self.subTest(sampler=sampler, flags=flags):
                data = self.capture()
                struct.pack_into('<I', data, 16, sampler)
                struct.pack_into('<I', data, 44, flags)
                metadata, _ = hdr.decode(data)
                self.assertEqual(metadata['sampler'], sampler)
                self.assertEqual(metadata['light_sampling'], light_sampling)
        # A flag without its sampler version, the version without its flag, or an unknown version is refused.
        for sampler, flags in ((1, 160), (2, 32), (3, 32), (4, 160), (4, 32), (5, 32)):
            with self.subTest(sampler=sampler, flags=flags):
                data = self.capture()
                struct.pack_into('<I', data, 16, sampler)
                struct.pack_into('<I', data, 44, flags)
                with self.assertRaises(ValueError): hdr.decode(data)

    def test_complete_short_nonfinite_and_unknown_profile_reject(self):
        data = self.capture()
        struct.pack_into('<I',data,44,0)
        with self.assertRaises(ValueError): hdr.decode(data)
        data = self.capture()
        struct.pack_into('<f',data,256,float('nan'))
        with self.assertRaises(ValueError): hdr.decode(data)
        data = self.capture()
        struct.pack_into('<I', data, 12, hdr.REFERENCE_PROFILE_VERSION + 1)
        with self.assertRaises(ValueError): hdr.decode(data)
        with self.assertRaises(ValueError): hdr.decode(self.capture()[:-1])



class GraphCaptureExportTests(unittest.TestCase):
    """LURGCAP files from RenderGraphCapture::Encode (render_graph_format/capture.h)."""

    def capture(self, flags=0, counts=(4, 4), failed=0, submitted=4):
        data = bytearray(256)
        data[:8] = b'LURGCAP\0'
        # version, header, pixel bytes, flags, width, height, target, submitted, failed, output, pass, authored limit
        struct.pack_into('<12I', data, 8, 1, 256, 16, flags, 2, 1, 4, submitted, failed, 3, 1, 4096)
        struct.pack_into('<Q', data, 56, 7)
        data[64:96] = bytes(range(32))
        struct.pack_into('<16f', data, 128, *range(16))
        struct.pack_into('<3f', data, 192, 1, 2, 3)
        return data + struct.pack('<fffIfffI', 1, 2, 3, counts[0], .5, 0, 0, counts[1])

    def test_identity_route_and_camera_are_reported(self):
        metadata, pixels = hdr.decode(self.capture(flags=4))
        self.assertEqual(metadata['kind'], 'render_graph')
        self.assertEqual((metadata['output_resource'], metadata['accumulation_pass'], metadata['authored_limit']), (3, 1, 4096))
        self.assertTrue(metadata['limit_override'])
        self.assertFalse(metadata['partial'])
        self.assertEqual(metadata['scene_revision'], 7)
        self.assertEqual(metadata['package_identity'], bytes(range(32)).hex())
        self.assertEqual(metadata['camera_position'], [1, 2, 3])
        self.assertEqual(pixels[1], (.5, 0, 0, 4))

    def test_partial_and_failed_captures_keep_exact_counts(self):
        metadata, _ = hdr.decode(self.capture(flags=1, counts=(2, 2), submitted=2))
        self.assertTrue(metadata['partial'])
        self.assertEqual(metadata['minimum_samples'], 2)
        metadata, _ = hdr.decode(self.capture(flags=2, counts=(4, 1), failed=1))
        self.assertTrue(metadata['failed'])
        self.assertEqual(metadata['failed_pixels'], 1)

    def test_inconsistent_graph_captures_reject(self):
        with self.assertRaises(ValueError):
            hdr.decode(self.capture(counts=(4, 3)))
        with self.assertRaises(ValueError):
            hdr.decode(self.capture(failed=1))
        with self.assertRaises(ValueError):
            hdr.decode(self.capture(counts=(5, 4)))
        with self.assertRaises(ValueError):
            hdr.decode(self.capture(flags=64))
        with self.assertRaises(ValueError):
            hdr.decode(self.capture()[:-1])


if __name__ == '__main__':
    unittest.main()
