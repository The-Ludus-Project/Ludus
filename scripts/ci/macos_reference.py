"""Commands of the macOS GPU reference oracle batch job (ci.yml, macos-reference).

The CPU/GPU reference transport cases (ludus_renderer_reference: ...) took 30 of the
macOS native job's 89 minutes in batch 44859003421, one at a time on one GPU. The
wave-graph template cases (ludus_wave_graph_pixels: ...) later took 30 of its 54 test
minutes in batch 47728468857, while this job took 64 minutes. This job runs both
beside the native job: it configures the same tree, restores the same compiler cache,
and builds only their two test executables.
scripts/python/ci_checks.py runs these checks; see
docs/development/continuous-integration.md#batch-job-check-plans.
"""
from ci_checks import Check

CHECKS = [
    Check('build', 'Build the renderer reference and wave-graph test executables',
          env={'CONAN_HOME': '$GITHUB_WORKSPACE/out/conan/home', 'CONAN_NON_INTERACTIVE': '1'},
          run=r"""export PATH="$PWD/out/host-tools/bin:$PWD/out/host-tools/venv/bin:$PATH"
out/host-tools/venv/bin/cmake -S . -B out/build/macos-clang-development \
  -DLUDUS_BUILD_BEHAVIOR=ON -DLUDUS_BUILD_BEHAVIOR_ACCEPTANCE=ON -DLUDUS_WARNINGS_AS_ERRORS=ON \
  -DLUDUS_BUILD_WORLD_DEMO=ON -DLUDUS_BUILD_SHADER_WORKER=ON -DLUDUS_EDITOR_CRASH_CAPTURE_TESTS=ON
out/host-tools/venv/bin/cmake --build --preset macos-clang-development --target ludus_renderer_render_tests ludus_wave_graph_tests
"""),
    # A case that failed only by losing a pipeline to the Metal compiler service ("CompilerError 2") runs once
    # more in a new process; every other failure is final (scripts/python/ctest_rerun_compiler_failures.py).
    Check('reference-tests', 'Test CPU and GPU reference transport and wave graphs on Metal', needs=('build',),
          run=r"""python3 scripts/python/ctest_rerun_compiler_failures.py --ctest out/host-tools/venv/bin/ctest \
  --junit "$RUNNER_TEMP/macos-reference-tests.xml" --rerun-junit "$RUNNER_TEMP/macos-reference-rerun-tests.xml" \
  --tests-regex '^(ludus_renderer_reference|ludus_wave_graph_pixels): ' -- --preset macos-clang-development
"""),
    Check('timeout-headroom', 'Report CTest timeout headroom', needs=('build',),
          run=r"""python3 scripts/python/ctest_headroom.py out/build/macos-clang-development --ctest out/host-tools/venv/bin/ctest --junit "$RUNNER_TEMP/macos-reference-tests.xml" --title "macOS GPU reference and wave-graph tests: CTest timeout headroom"
"""),
]
