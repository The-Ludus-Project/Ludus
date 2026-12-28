"""Commands of the Development and SDK batch job (ci.yml, development).

These commands were separate workflow steps, so a batch reported only the first failure. In batch
52199290698 a one-second test stopped the job, and the 12 checks after it did not run, although
one of them was broken too. scripts/python/ci_checks.py runs these checks and reports every
failure; see docs/development/continuous-integration.md#batch-job-check-plans.
"""
from ci_checks import Check

CHECKS = [
    Check('build', 'Build Development without PCH',
          run=r"""./scripts/build linux-clang-development
"""),
    # S0 through S4 share these tools. Bootstrapping them once here lets the stages fail separately.
    Check('script-tools', 'Build the pinned Luau host tools',
          run=r"""./scripts/luau-probe bootstrap
./scripts/script-interaction bootstrap
"""),
    Check('luau-probe', 'Validate private S0 Luau interpreter and debugger profile', needs=('build', 'script-tools'),
          run=r"""./scripts/luau-probe cook
./scripts/luau-probe run --preset linux-clang-development
./scripts/luau-probe check --preset linux-clang-development
"""),
    Check('script-interaction', 'Validate S1 generated contract and native/Luau interaction', needs=('build', 'script-tools'),
          run=r"""./scripts/script-interaction cook
./scripts/script-interaction run --preset linux-clang-development
./scripts/script-interaction check --preset linux-clang-development
"""),
    # S2 reads the cooked S1 contract, and S3 the cooked S2 session.
    Check('script-session', 'Validate S2 debug, dependency cook and native VM replacement', needs=('script-interaction',),
          run=r"""./scripts/script-session cook
./scripts/script-session run --preset linux-clang-development
./scripts/script-session check --preset linux-clang-development
"""),
    Check('script-provider', 'Validate S4 installed provider and project cooker', needs=('build', 'script-tools'),
          run=r"""./scripts/script-provider run --preset linux-clang-development
./scripts/script-provider check --preset linux-clang-development
"""),
    Check('visual-sequence', 'Validate S3 visual sequence and authoring ownership', needs=('script-session',),
          run=r"""./scripts/visual-sequence cook
./scripts/visual-sequence run --preset linux-clang-development
./scripts/visual-sequence check --preset linux-clang-development
"""),
    Check('test-browser', 'Install the pinned test browser',
          run=r"""cd tools/web-browser-tests
npm ci
npx playwright install --with-deps chromium
"""),
    Check('visual-authoring', 'Exercise S3 designer author, review, debug and replacement journey', needs=('visual-sequence', 'test-browser'),
          run=r"""node tools/visual-sequence/browser.mjs
"""),
    # Also selects the tests of the scripting stages that configured, so a broken stage can fail here too.
    Check('development-tests', 'Test Development', needs=('build',),
          run=r"""out/host-tools/venv/bin/ctest --preset linux-clang-development --no-tests=error --output-junit "$RUNNER_TEMP/development-tests.xml"
"""),
    Check('timeout-headroom', 'Report CTest timeout headroom', needs=('build',),
          run=r"""python3 scripts/python/ctest_headroom.py out/build/linux-clang-development --ctest out/host-tools/venv/bin/ctest --junit "$RUNNER_TEMP/development-tests.xml" --title "Development: CTest timeout headroom"
"""),
    Check('filesystem-benchmark', 'Measure bounded filesystem reads and native syscall overhead', needs=('build',),
          run=r"""out/host-tools/venv/bin/cmake --preset linux-clang-development -DLUDUS_BUILD_FILESYSTEM_BENCHMARK=ON
out/host-tools/venv/bin/cmake --build --preset linux-clang-development --target ludus_filesystem_benchmark --parallel "$CMAKE_BUILD_PARALLEL_LEVEL"
python3 tests/filesystem/generate_benchmark.py out/filesystem-benchmark
{
  uname -a
  lscpu
  for layout in loose raw.pack lz4.pack; do
    corpus=out/filesystem-benchmark
    if [ "$layout" = loose ]; then corpus="$corpus/loose"; fi
    for workers in 0 1 4; do
      sync
      sudo sh -c 'echo 3 > /proc/sys/vm/drop_caches'
      echo "cache_reset=drop_caches layout=$layout workers=$workers"
      out/build/linux-clang-development/modules/foundation/filesystem/ludus_filesystem_benchmark "$corpus" "$layout" "$workers"
    done
  done
} | tee out/filesystem-benchmark/measurements.txt
bash .github/actions/apt-install/apt-install.sh strace
for layout in loose raw.pack lz4.pack; do
  corpus=out/filesystem-benchmark
  if [ "$layout" = loose ]; then corpus="$corpus/loose"; fi
  strace -f -c -e trace=pread64,fstat,newfstatat,openat,close \
    -o "out/filesystem-benchmark/syscalls-$layout.txt" \
    out/build/linux-clang-development/modules/foundation/filesystem/ludus_filesystem_benchmark "$corpus" "$layout" 4
done
"""),
    Check('filesystem-streaming', 'Measure representative streaming traces with periodic collection', needs=('filesystem-benchmark',),
          run=r"""python3 tests/filesystem/streaming.py generate out/filesystem-streaming --count 128
python3 tests/filesystem/streaming.py measure out/filesystem-streaming \
  --benchmark out/build/linux-clang-development/modules/foundation/filesystem/ludus_filesystem_benchmark \
  --output out/filesystem-streaming/results --repetitions 3 --contention 0 \
  --open-modes shared --tracing 0 --cache warm \
  --compiler-description "CI $(out/host-tools/bin/clang++ --version | head -n 1) Development O2" \
  --storage-description 'disposable Ubuntu runner, see environment.json mount/df'
out/host-tools/venv/bin/ctest --preset linux-clang-development -R 'filesystem_streaming_' --no-tests=error
"""),
    # The scripting stages set these options when they configure; setting them here keeps the SDK the same
    # after one of them fails. The SDK installs before the shader tools exist: a tree that knows them builds
    # every GPU test (scripts/ci/linux_vulkan.py).
    Check('sdk-install', 'Validate installed SDK and consumer', needs=('build',),
          run=r"""out/host-tools/venv/bin/cmake --preset linux-clang-development \
  -DLUDUS_WARNINGS_AS_ERRORS=ON -DLUDUS_COMPILED_LOG_LEVEL=2
./scripts/install-sdk linux-clang-development
"""),
    # Only script-provider turns the Behavior component on, so without it the SDK has none.
    Check('behavior-sdk', 'Cook and execute an independent project with the relocated Behavior SDK', needs=('sdk-install', 'script-provider'),
          run=r"""python3 tools/script-provider/verify_consumer.py out/install/linux-clang-development
"""),
    Check('behavior-optional', 'Reinstall the SDK without its optional Behavior component', needs=('sdk-install', 'script-provider'),
          run=r"""python3 tools/script-provider/verify_optional.py linux-clang-development
"""),
    Check('relocated-sdk', 'Relocate the SDK and link a consumer without producer dependencies', needs=('sdk-install',),
          run=r"""set -euo pipefail
reloc="$RUNNER_TEMP/relocated-sdk"
cp -a out/install/linux-clang-development "$reloc"
consumer="$RUNNER_TEMP/relocated-consumer"
tools="$PWD/out/host-tools/venv/bin"
llvm_major="$(python3 -c 'import json; print(int(json.load(open("config/tool_versions.json"))["minimum"]["clang"].split(".")[0]))')"
env -i PATH="$tools:/usr/bin:/bin" "$tools/cmake" \
  -S tests/sdk_consumer -B "$consumer" -G Ninja \
  -DCMAKE_MAKE_PROGRAM="$tools/ninja" \
  -DCMAKE_CXX_COMPILER="/usr/bin/clang++-$llvm_major" \
  -DCMAKE_PREFIX_PATH="$reloc" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
env -i PATH="$tools:/usr/bin:/bin" "$tools/cmake" --build "$consumer" --parallel "$CMAKE_BUILD_PARALLEL_LEVEL"
"$consumer/ludus_sdk_consumer"
if grep -q '/modules/' "$consumer/compile_commands.json"; then
  echo 'Relocated consumer compiled engine sources'; exit 1
fi
"""),
    Check('shader-tools', 'Install the validation layer, compositor and pinned shader tools',
          run=r"""bash .github/actions/apt-install/apt-install.sh libvulkan1 mesa-vulkan-drivers vulkan-validationlayers weston
./scripts/shader-probe bootstrap
./scripts/bootstrap-spirv-cross
"""),
    Check('shader-contracts', 'Verify installed shader toolchain and generated backend contracts', needs=('sdk-install', 'shader-tools'),
          run=r"""python3 tests/sdk_consumer/verify_shader_build.py \
  --sdk "$PWD/out/install/linux-clang-development" \
  --cmake "$PWD/out/host-tools/venv/bin/cmake" \
  --ninja "$PWD/out/host-tools/venv/bin/ninja" \
  --cxx "$PWD/out/host-tools/bin/clang++" \
  --slang "$PWD/out/shader-tools/slang/bin/slangc" \
  --validator "$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val" \
  --spirv-cross "$PWD/out/shader-tools/spirv-cross/bin/spirv-cross" \
  --conan "$PWD/out/conan/linux-clang-development"
"""),
    Check('wayland-lifecycle', 'Validate Vulkan Wayland surface loss and smoke shutdown under Weston', needs=('build', 'shader-tools'),
          run=r"""set -euo pipefail
export XDG_RUNTIME_DIR="$(mktemp -d "$RUNNER_TEMP/ludus-wayland.XXXXXX")"
export WAYLAND_DISPLAY=ludus-wayland
weston --backend=headless --renderer=pixman --no-config --idle-time=0 \
  --width=1920 --height=1080 --socket="$WAYLAND_DISPLAY" > out/rhi-wayland-weston.log 2>&1 &
compositor=$!
trap 'kill "$compositor" 2>/dev/null || true; wait "$compositor" || true; cat out/rhi-wayland-weston.log' EXIT
for ((attempt=0; attempt<100; ++attempt)); do
  if [[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]]; then
    break
  fi
  kill -0 "$compositor"
  sleep 0.1
done
test -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"
export VK_DRIVER_FILES="$(dpkg-query -L mesa-vulkan-drivers | awk '/\/lvp_icd(\.[[:alnum:]_]+)?\.json$/ { print }')"
test -r "$VK_DRIVER_FILES"
LUDUS_TEST_WAYLAND=1 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation timeout 60s \
  out/build/linux-clang-development/modules/graphics/rhi/ludus_graphics_rhi_tests '[wayland][surface]' \
  2>&1 | tee out/rhi-wayland-validation.log
grep -Fq 'All tests passed' out/rhi-wayland-validation.log
(cd out && VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation timeout 60s \
  build/linux-clang-development/apps/smoke/ludus_smoke --qualify-lifecycle) \
  2>&1 | tee out/smoke-native-lifecycle.log
python3 apps/smoke/tests/check_lifecycle_trace.py out/smoke-native-lifecycle.log --backend vulkan
if grep -E 'Validation Error|VUID-' out/rhi-wayland-validation.log out/smoke-native-lifecycle.log; then
  echo '::error::Vulkan validation reported an error during Wayland surface retirement.'
  exit 1
fi
"""),
    Check('render-callbacks', 'Qualify installed C++ render callbacks', needs=('sdk-install', 'shader-tools'),
          run=r"""out/host-tools/venv/bin/python tests/sdk_consumer/verify_render_callbacks.py \
  --sdk "$PWD/out/install/linux-clang-development" --output out/render-callbacks-linux
"""),
    Check('project-tooling-cli', 'Install the ludus project-tooling CLI',
          run=r"""out/host-tools/venv/bin/python -m venv out/rg1-cli
out/rg1-cli/bin/python -m pip install --no-deps ./scripts/python
"""),
    Check('render-graph-packages', 'Qualify installed RG1 SPIR-V, WGSL and GLSL packages', needs=('sdk-install', 'shader-tools', 'project-tooling-cli'),
          run=r"""out/host-tools/venv/bin/python tests/sdk_consumer/verify_render_graph_build.py \
  --cli "$PWD/out/rg1-cli/bin/ludus" --sdk "$PWD/out/install/linux-clang-development" \
  --slang "$PWD/out/shader-tools/slang/bin/slangc" --cxx "$PWD/out/host-tools/bin/clang++" \
  --validator "$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val" \
  --spirv-cross "$PWD/out/shader-tools/spirv-cross/bin/spirv-cross" \
  --profiles spirv wgsl glsl --sanitize --output out/rg1-linux
"""),
    Check('render-graph-execution', 'Execute installed RG2 SPIR-V, WGSL and GLSL packages', needs=('sdk-install', 'shader-tools', 'project-tooling-cli'),
          run=r"""out/host-tools/venv/bin/python tests/sdk_consumer/verify_render_graph_execution.py \
  --cli "$PWD/out/rg1-cli/bin/ludus" --sdk "$PWD/out/install/linux-clang-development" \
  --slang "$PWD/out/shader-tools/slang/bin/slangc" --cxx "$PWD/out/host-tools/bin/clang++" \
  --cmake "$PWD/out/host-tools/venv/bin/cmake" \
  --validator "$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val" \
  --spirv-cross "$PWD/out/shader-tools/spirv-cross/bin/spirv-cross" \
  --profiles spirv wgsl glsl --output out/rg2-linux
"""),
    Check('render-graph-browser', 'Validate RG1 emitted browser shaders', needs=('render-graph-packages', 'test-browser'),
          run=r"""node tests/sdk_consumer/render-graph-browser-test.mjs out/rg1-linux
"""),
    # Thanks to Khronos, "Vulkan Loader Interface Architecture", loader environment variables: retain driver
    # modules for LeakSanitizer's process-exit reachability scan and symbolized allocation stacks.
    # https://github.com/KhronosGroup/Vulkan-Loader/blob/main/docs/LoaderInterfaceArchitecture.md#table-of-debug-environment-variables
    Check('reference-scene-sanitized', 'Check the reference scene consumer with ASan and UBSan', needs=('sdk-install', 'shader-tools'),
          env={'VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING': '1', 'ASAN_OPTIONS': 'detect_leaks=1:halt_on_error=1'},
          run=r"""out/host-tools/venv/bin/cmake -S examples/reference-scene -B out/reference-scene-sanitized -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLUDUS_SCENE_SANITIZERS=ON \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/linux-clang-development;$PWD/out/conan/linux-clang-development" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
out/host-tools/venv/bin/cmake --build out/reference-scene-sanitized --parallel "$CMAKE_BUILD_PARALLEL_LEVEL"
out/host-tools/venv/bin/ctest --test-dir out/reference-scene-sanitized --output-on-failure
"""),
    Check('cornell-box', 'Build and test the independent Cornell box tutorial (Vulkan)', needs=('sdk-install', 'shader-tools'),
          run=r"""export PATH="$PWD/out/host-tools/bin:$PWD/out/host-tools/venv/bin:$PATH"
export LUDUS_SDK_PREFIX="$PWD/out/install/linux-clang-development"
export LUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"
export LUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val"
cd examples/cornell-box
cmake --list-presets=configure
cmake --list-presets=build
cmake --list-presets=test
cmake --preset linux-clang-development
cmake --build --preset linux-clang-development
ctest --preset linux-clang-development
for source in src/main.cpp src/camera.cpp tests/camera_tests.cpp; do
  clang-tidy -p out/build/linux-clang-development --warnings-as-errors='*' "$source"
done
PYTHONPATH=../../scripts/python python3 - <<'PYFORMAT'
from pathlib import Path
from formatting import format_source
from engine import find_system_tool, load_tool_versions, repo_root
clang_format = find_system_tool(repo_root(), 'clang-format', load_tool_versions(repo_root()))
sources = [*Path('src').glob('*.cpp'), *Path('src').glob('*.hpp'), *Path('tests').glob('*.cpp')]
for source in sources:
    source = source.resolve()
    assert source.read_text() == format_source(source.read_text(), source, clang_format), f'Format {source}'
PYFORMAT
# Exercise the same setup backend as Project > Repair Project Setup.
# Start without local presets, then prove repeated repair stays usable.
rm -rf out/build/linux-clang-development
PYTHONPATH=../../scripts/python python -m ludus_tools project repair . --tools ../.. --sdk "$LUDUS_SDK_PREFIX" --no-web
PYTHONPATH=../../scripts/python python -m ludus_tools project check . --tools ../..
PYTHONPATH=../../scripts/python python -m ludus_tools project repair . --tools ../.. --sdk "$LUDUS_SDK_PREFIX" --no-web
git diff --exit-code -- .gitignore ludus.project.json CMakePresets.json
cmake --preset linux-clang-development -B out/sanitized -DCORNELL_ENABLE_SANITIZERS=ON
cmake --build out/sanitized
ctest --test-dir out/sanitized --output-on-failure --no-tests=error
"""),
]
