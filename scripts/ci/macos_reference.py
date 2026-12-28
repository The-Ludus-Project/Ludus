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
    # The reference cases also save their captures for the offline tool checks below.
    Check('reference-tests', 'Test CPU and GPU reference transport and wave graphs on Metal', needs=('build',),
          env={'LUDUS_REFERENCE_HDR_DIRECTORY': '$RUNNER_TEMP/reference-hdr'},
          run=r"""mkdir -p "$LUDUS_REFERENCE_HDR_DIRECTORY"
python3 scripts/python/ctest_rerun_compiler_failures.py --ctest out/host-tools/venv/bin/ctest \
  --junit "$RUNNER_TEMP/macos-reference-tests.xml" --rerun-junit "$RUNNER_TEMP/macos-reference-rerun-tests.xml" \
  --tests-regex '^(ludus_renderer_reference|ludus_wave_graph_pixels): ' -- --preset macos-clang-development
"""),
    # Both offline tools read the saved Metal and CPU files back, whether or not every reference case passed.
    Check('reference-hdr', 'Decode the saved reference captures with reference-hdr', needs=('build',),
          run=r"""out/host-tools/venv/bin/python scripts/python/check_reference_hdr.py reference-hdr \
  --directory "$RUNNER_TEMP/reference-hdr"
"""),
    # The cases enforce their own tighter pixel bounds; 0.001 also admits the one bounded outlier sample of a
    # Fraunhofer case. The medium cases bound each pixel by 1e-5.
    Check('compare-render', 'Compare the saved CPU and Metal captures with compare-render', needs=('build',),
          run=r"""out/host-tools/venv/bin/python -m pip install numpy Pillow
out/host-tools/venv/bin/python scripts/python/check_reference_hdr.py compare-render \
  --directory "$RUNNER_TEMP/reference-hdr" --max-rmse 0.001 --require-gpu-settings \
  --pairs 'GPU-compute_raw_AOVs*' '*medium*'
"""),
    Check('timeout-headroom', 'Report CTest timeout headroom', needs=('build',),
          run=r"""python3 scripts/python/ctest_headroom.py out/build/macos-clang-development --ctest out/host-tools/venv/bin/ctest --junit "$RUNNER_TEMP/macos-reference-tests.xml" --title "macOS GPU reference and wave-graph tests: CTest timeout headroom"
"""),
]
