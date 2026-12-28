"""Commands of the nightly Linux ASan/UBSan job (ci.yml, nightly-sanitizers).

Two software-GPU suites, the CPU/GPU reference transport cases and the wave-graph template
cases, took about 195 of the 330 test minutes that every batch spent under the sanitizers
in runs 51655871011, 52022263836 and 52087983308. Batches still run both suites without the
sanitizers; config/nightly_sanitizer_suites.txt names them. This job builds only their
executables and the sanitizer controls, so a suite added to that file needs its executable here.
scripts/python/ci_checks.py runs these checks; see
docs/development/continuous-integration.md#nightly-sanitizer-suites.
"""
from ci_checks import Check

BUILD = 'out/build/linux-clang-asan-ubsan'
CTEST = 'out/host-tools/venv/bin/ctest'
NAMES = '"$RUNNER_TEMP/nightly-sanitizer-tests.txt"'
JUNIT = '"$RUNNER_TEMP/nightly-sanitizer-tests.xml"'

CHECKS = [
    Check('build', 'Build the nightly suites and sanitizer controls',
          run="""out/host-tools/venv/bin/cmake --build --preset linux-clang-asan-ubsan --target \\
  ludus_renderer_render_tests ludus_wave_graph_tests ludus_asan_control_child ludus_ubsan_control_child
"""),
    Check('controls', 'Prove ASan detection and fatal UBSan before acceptance', needs=('build',),
          run=f"""{CTEST} --preset linux-clang-asan-ubsan --label-regex sanitizer-control --output-on-failure --no-tests=error
"""),
    Check('select', "Select this shard's nightly tests", needs=('build',),
          run=f"""python3 scripts/python/ctest_shard.py {BUILD} --ctest {CTEST} \\
  --shard "$SANITIZER_SHARD" --shards "$SANITIZER_SHARDS" \\
  --suites-file config/nightly_sanitizer_suites.txt --suites only --output {NAMES}
"""),
    Check('tests', 'Test the nightly suites with sanitizers', needs=('controls', 'select'),
          run=f"""{CTEST} --preset linux-clang-asan-ubsan --no-tests=error --tests-from-file {NAMES} --output-junit {JUNIT}
"""),
    Check('timeout-headroom', 'Report CTest timeout headroom', needs=('select',),
          run=f"""python3 scripts/python/ctest_headroom.py {BUILD} --ctest {CTEST} --junit {JUNIT} --title "Nightly ASan and UBSan ($SANITIZER_SHARD/$SANITIZER_SHARDS): CTest timeout headroom"
"""),
]
