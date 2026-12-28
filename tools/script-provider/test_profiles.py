"""Exercise the shared producer/consumer gate; these are policy tests, not device evidence."""
from itertools import combinations, product
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CMAKE = ROOT / ('out/host-tools/venv/Scripts/cmake.exe' if sys.platform == 'win32' else 'out/host-tools/venv/bin/cmake')


# Windows admission model (docs/architecture/behavior-s6.md#admission-and-evidence).
# Values are what the gate reads: CMAKE_SYSTEM_PROCESSOR, the compiler ID/version and
# CMAKE_SIZEOF_VOID_P. These are policy rows, not execution or device evidence.
WINDOWS_MODEL = {
    'architecture': ('x86_64', 'arm64'),
    'toolset': ('msvc-19.44', 'msvc-other', 'clang-23'),
    'pointer_bits': (64, 32),
}
# Pairs with no meaningful CMake representation, and why.
WINDOWS_INFEASIBLE = {
    # No Windows ABI pairs the arm64 ISA with 32-bit pointers: an ARM32 build is
    # processor ARM, and arm64_32 is watchOS only.
    (('architecture', 'arm64'), ('pointer_bits', 32)),
}
# Recovered from the previous Windows tests: x86_64 MSVC 19.44 (admitted), x86_64
# Clang 23, x86_64 MSVC 19.43 and arm64 Clang 23, all 64-bit. The rest close the
# feasible pairs: arm64 with each MSVC toolset is the interacting negative case,
# and Win32 generators on an AMD64 host report AMD64 with 4-byte pointers.
WINDOWS_ROWS = (
    ('x86_64', 'msvc-19.44', 64),
    ('x86_64', 'clang-23', 64),
    ('x86_64', 'msvc-other', 64),
    ('arm64', 'clang-23', 64),
    ('arm64', 'msvc-19.44', 64),
    ('arm64', 'msvc-other', 64),
    ('x86_64', 'msvc-19.44', 32),
    ('x86_64', 'msvc-other', 32),
    ('x86_64', 'clang-23', 32),
)
# Several CMake spellings of one modeled value.
WINDOWS_SPELLINGS = {
    'x86_64': ('AMD64', 'x86_64'),
    'arm64': ('ARM64', 'aarch64'),
}
WINDOWS_TOOLSETS = {
    'msvc-19.44': ('MSVC', ('19.44.35217.0', '19.44.0')),
    # 19.440.0 checks that the version prefix ends at a component boundary.
    'msvc-other': ('MSVC', ('19.43.34808.0', '19.440.0')),
    'clang-23': ('Clang', ('23.1.3',)),
}


def windows_expectation(architecture, toolset, pointer_bits):
    """Expected admission and diagnostic from the documented contract, in gate order."""
    if pointer_bits != 64:
        return False, 'Behavior native profiles require 64-bit pointers'
    if architecture != 'x86_64':
        return False, 'Behavior profile Windows requires an engine backend and device qualification'
    if toolset != 'msvc-19.44':
        return False, 'Behavior requires the declared MSVC 19.44 interpreter profile'
    return True, ''


def uncovered_windows_pairs(rows):
    names = tuple(WINDOWS_MODEL)
    missing = []
    for first, second in combinations(range(len(names)), 2):
        for left, right in product(WINDOWS_MODEL[names[first]], WINDOWS_MODEL[names[second]]):
            pair = ((names[first], left), (names[second], right))
            if pair in WINDOWS_INFEASIBLE:
                continue
            if not any(row[first] == left and row[second] == right for row in rows):
                missing.append(pair)
    return missing


class Profiles(unittest.TestCase):
    def gate(self, system, architecture, compiler='Clang', version='23.1.3', pointer=8,
             emscripten=False, osx=''):
        with tempfile.TemporaryDirectory() as directory:
            script = Path(directory) / 'profile.cmake'
            script.write_text(f'''
set(CMAKE_SYSTEM_NAME "{system}")
set(CMAKE_SYSTEM_PROCESSOR "{architecture}")
set(CMAKE_CXX_COMPILER_ID "{compiler}")
set(CMAKE_CXX_COMPILER_VERSION "{version}")
set(CMAKE_SIZEOF_VOID_P {pointer})
set(EMSCRIPTEN {'ON' if emscripten else 'OFF'})
set(CMAKE_OSX_ARCHITECTURES "{osx}")
include("{ROOT / 'cmake/LudusBehaviorProfile.cmake'}")
ludus_behavior_admit_profile("{ROOT / 'config/behavior_profiles.json'}" profile)
message(STATUS "PROFILE=${{profile}}")
''')
            return subprocess.run([str(CMAKE), '-P', str(script)], capture_output=True, text=True)

    def test_native_qualification_profiles(self):
        for system in ('Linux', 'Darwin'):
            for architecture, normalized in (('x86_64', 'x86_64'), ('AMD64', 'x86_64'),
                                             ('aarch64', 'arm64'), ('arm64', 'arm64')):
                with self.subTest(system=system, architecture=architecture):
                    result = self.gate(system, architecture)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn(f'PROFILE={system}-{normalized}', result.stdout)

    def test_pinned_wasm32_qualification_profile(self):
        # The pinned SDK's compiler, and the one its previous lock values restore (ADR 0009).
        for version in ('24.0.0', '22.0.0'):
            with self.subTest(version=version):
                result = self.gate('Emscripten', 'x86', version=version, pointer=4, emscripten=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('PROFILE=Emscripten-wasm32', result.stdout)
        for version in ('23.1.3', '25.0.0', '220.0.0', '2.4.0'):
            with self.subTest(version=version):
                result = self.gate('Emscripten', 'x86', version=version, pointer=4, emscripten=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('declared Clang 22 or 24 interpreter profile', ' '.join(result.stderr.split()))

    def test_windows_admission_rows_match_the_documented_contract(self):
        for row in WINDOWS_ROWS:
            architecture, toolset, pointer_bits = row
            compiler, versions = WINDOWS_TOOLSETS[toolset]
            for spelling, version in product(WINDOWS_SPELLINGS[architecture], versions):
                with self.subTest(row=row, spelling=spelling, version=version):
                    result = self.gate('Windows', spelling, compiler=compiler, version=version,
                                       pointer=pointer_bits // 8)
                    is_admitted, diagnostic = windows_expectation(architecture, toolset, pointer_bits)
                    if is_admitted:
                        self.assertEqual(result.returncode, 0, result.stderr)
                        self.assertIn('PROFILE=Windows-x86_64', result.stdout)
                    else:
                        self.assertNotEqual(result.returncode, 0, result.stdout)
                        # The diagnostic names the rule that rejects the row, so an earlier
                        # rejection for another reason cannot satisfy the case.
                        self.assertIn(diagnostic, ' '.join(result.stderr.split()))

    def test_windows_rows_cover_every_feasible_pair(self):
        """Kacker, Kuhn, Lei and Simos, IEEE Software 39(5), 62-67 (2022): measure the
        suite against its modeled input space. Kuhn, Wallace and Gallo, IEEE TSE 30(6)
        (2004): most failures they studied needed only small interactions."""
        self.assertEqual(uncovered_windows_pairs(WINDOWS_ROWS), [])
        # The audit itself must notice a gap.
        partial = [row for row in WINDOWS_ROWS if row[2] == 64]
        self.assertIn((('toolset', 'msvc-19.44'), ('pointer_bits', 32)), uncovered_windows_pairs(partial))

    def test_windows_model_tracks_the_admitted_policy(self):
        """Admitting another Windows profile must revise this expected matrix."""
        policy = json.loads((ROOT / 'config/behavior_profiles.json').read_text())
        declared = set()
        for profile in policy['profiles']:
            if profile['system'] != 'Windows' or profile['admission'] != 'qualification':
                continue
            for architecture in profile['architectures']:
                declared.add((architecture, profile.get('compiler', 'Clang'), profile.get('compiler_version')))
        self.assertEqual(declared, {('x86_64', 'MSVC', '19.44')})
        modeled = {(a, t, p) for a, t, p in product(*WINDOWS_MODEL.values())
                   if windows_expectation(a, t, p)[0]}
        self.assertEqual(modeled, {('x86_64', 'msvc-19.44', 64)})

    def test_mobile_device_qualification_profiles(self):
        for system in ('iOS', 'Android'):
            for architecture in ('arm64', 'aarch64'):
                with self.subTest(system=system, architecture=architecture):
                    result = self.gate(system, architecture)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn(f'PROFILE={system}-arm64', result.stdout)
            for compiler, version, pointer in (('AppleClang', '23.1.3', 8), ('Clang', '22.1.0', 8),
                                               ('Clang', '23.1.3', 4)):
                with self.subTest(system=system, compiler=compiler, version=version, pointer=pointer):
                    result = self.gate(system, 'arm64', compiler=compiler, version=version, pointer=pointer)
                    self.assertNotEqual(result.returncode, 0)
            result = self.gate(system, 'x86_64')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('no admitted interpreter profile', ' '.join(result.stderr.split()))

    def test_unknown_profiles_and_compilers_fail_closed(self):
        cases = [('Linux', 'riscv64', 'Clang', '23.1.3', 8, False),
                 ('FreeBSD', 'x86_64', 'Clang', '23.1.3', 8, False),
                 ('Linux', 'x86_64', 'GNU', '23.1.3', 8, False),
                 ('Darwin', 'arm64', 'AppleClang', '23.1.3', 8, False),
                 ('Linux', 'x86_64', 'Clang', '18.1.3', 8, False),
                 ('Linux', 'x86_64', 'Clang', '24.0.0', 8, False),
                 ('Linux', 'x86_64', 'Clang', '23.1.3', 4, False),
                 ('Emscripten', 'x86', 'Clang', '24.0.0', 8, True),
                 ('Emscripten', 'wasm32', 'Clang', '24.0.0', 4, False),
                 ('Emscripten', 'x86', 'Clang', '18.1.3', 4, True)]
        for case in cases:
            with self.subTest(case=case):
                self.assertNotEqual(self.gate(*case).returncode, 0)

    def test_explicit_macos_architecture_overrides_host(self):
        result = self.gate('Darwin', 'arm64', osx='x86_64')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('PROFILE=Darwin-x86_64', result.stdout)
        result = self.gate('Darwin', 'arm64', osx='x86_64;arm64')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('one declared target architecture', result.stderr)


if __name__ == '__main__':
    unittest.main()
