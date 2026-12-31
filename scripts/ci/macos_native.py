"""DIAGNOSTIC PROBE ONLY: the render-script journey."""
from ci_checks import Check

CHECKS = [
    Check('build', 'Build the Editor tests', env={'CONAN_HOME': '$GITHUB_WORKSPACE/out/conan/home', 'CONAN_NON_INTERACTIVE': '1'},
          run=r"""export PATH="$PWD/out/host-tools/bin:$PWD/out/host-tools/venv/bin:$PATH"
out/host-tools/venv/bin/cmake -S . -B out/build/macos-clang-development \
  -DLUDUS_BUILD_BEHAVIOR=ON -DLUDUS_BUILD_BEHAVIOR_ACCEPTANCE=ON -DLUDUS_WARNINGS_AS_ERRORS=OFF \
  -DLUDUS_BUILD_WORLD_DEMO=ON -DLUDUS_BUILD_SHADER_WORKER=ON -DLUDUS_EDITOR_CRASH_CAPTURE_TESTS=ON
out/host-tools/venv/bin/cmake --build --preset macos-clang-development --target ludus_editor_tests luslc
"""),
    Check('journey', 'Probe the render-script journey', needs=('build',), timeout_minutes=90,
          env={'QT_QPA_PLATFORM': 'cocoa', 'CONAN_HOME': '$GITHUB_WORKSPACE/out/conan/home', 'CONAN_NON_INTERACTIVE': '1',
               'LUDUS_LUSLC': '$GITHUB_WORKSPACE/out/build/macos-clang-development/tools/luslc/luslc'},
          run=r"""export PATH="$PWD/out/host-tools/bin:$PWD/out/host-tools/venv/bin:$PATH"
tests=out/build/macos-clang-development/apps/editor/ludus_editor_tests
run() { mkdir -p "$PWD/out/rg4-evidence/$1"; LUDUS_RENDER_SCRIPT_EVIDENCE="$PWD/out/rg4-evidence/$1" "$tests" '[.render-script-journey]' 2>&1 | tee "out/rg4-evidence/$1/log.txt" || true; }
run plain
if ! grep -q '^3f-' out/rg4-evidence/plain/log.txt; then
  out/host-tools/venv/bin/cmake --build --preset macos-clang-development
  run plain
fi
run plain-second
PROBE_BEFORE=1 run before
"""),
]
