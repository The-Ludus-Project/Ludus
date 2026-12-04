"""Targeted #1365 evidence on a hosted Metal runner."""

from ci_checks import Check


CHECKS = [
    Check('build-ggx-trials', 'Build the opt-in raster GGX trial executable',
          env={'CONAN_HOME': '$GITHUB_WORKSPACE/out/conan/home', 'CONAN_NON_INTERACTIVE': '1'},
          run=r"""export PATH="$PWD/out/host-tools/bin:$PWD/out/host-tools/venv/bin:$PATH"
system_profiler SPDisplaysDataType
out/host-tools/venv/bin/cmake --build --preset macos-clang-development --target ludus_reference_material_tests
"""),
    Check('ggx-gpu', 'Measure three interleaved raster GGX runs on hosted Metal', needs=('build-ggx-trials',),
          run=r"""trial=$(find out/build/macos-clang-development -type f -name ludus_reference_material_tests -print -quit)
test -n "$trial"
for repetition in 1 2 3; do
    printf 'Raster GGX GPU timing repeat %s\n' "$repetition"
    log="$RUNNER_TEMP/raster-ggx-trial-$repetition.log"
    "$trial" '[.raster-ggx-trial-gpu]' --reporter console --durations yes | tee "$log"
    grep -F "1920x1080 linear RGBA8 offscreen, p95 frame" "$log"
done
"""),
    Check('ggx-reference', 'Recheck the numerical raster GGX comparison', needs=('build-ggx-trials',),
          run=r"""trial=$(find out/build/macos-clang-development -type f -name ludus_reference_material_tests -print -quit)
test -n "$trial"
"$trial" '[.raster-ggx-trial]' --reporter console --durations yes
"""),
]
