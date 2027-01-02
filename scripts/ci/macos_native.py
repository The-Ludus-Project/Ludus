"""Commands of the macOS native backends and diagnostics batch job (ci.yml, macos-compile).

scripts/python/ci_checks.py runs these checks in order, skips a check whose needs did not
succeed, continues past failures and reports them all. Keep commands here rather than in
workflow YAML: batches run main's workflow definitions but the candidate's plan.
See docs/development/continuous-integration.md#batch-job-check-plans.
"""
from ci_checks import Check

CHECKS = [
    Check('build', 'Build all enabled engine and application targets', env={'CONAN_HOME': '$GITHUB_WORKSPACE/out/conan/home', 'CONAN_NON_INTERACTIVE': '1'},
          run=r"""export PATH="$PWD/out/host-tools/bin:$PWD/out/host-tools/venv/bin:$PATH"
out/host-tools/venv/bin/cmake -S . -B out/build/macos-clang-development \
  -DLUDUS_BUILD_BEHAVIOR=ON -DLUDUS_BUILD_BEHAVIOR_ACCEPTANCE=ON -DLUDUS_WARNINGS_AS_ERRORS=ON \
  -DLUDUS_BUILD_WORLD_DEMO=ON -DLUDUS_BUILD_SHADER_WORKER=ON -DLUDUS_EDITOR_CRASH_CAPTURE_TESTS=ON
out/host-tools/venv/bin/cmake --build --preset macos-clang-development
"""),
    # Static analysis needs only the compile database and generated headers. Run it before the
    # long test checks so an analyzer finding is reported in minutes.
    Check('cocoa-analysis', 'Analyze Cocoa Objective-C++ production and test sources', needs=('build',),
          run=r"""out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/platform/src/window_cocoa.mm
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/platform/tests/cocoa_tests.mm
"""),
    # Opens windows, so it is not a CTest: nobody running the suite should have to dismiss them.
    Check('packaged-failure', 'Open packaged Worlds that cannot start from Finder', needs=('build',), timeout_minutes=10,
          run=r"""out/host-tools/venv/bin/python apps/first_person_player/tests/packaged_failure_desktop.py \
  out/build/macos-clang-development/apps/editor/ludus_editor.app/Contents/MacOS/ludus_first_person_player \
  "$RUNNER_TEMP/packaged-failure"
"""),
    Check('packaged-failure-unattended', 'Temporary: run the unattended failure checks', needs=('build',), timeout_minutes=5,
          run=r"""out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' apps/first_person_player/player_failure.mm
out/host-tools/venv/bin/ctest --preset macos-clang-development --no-tests=error --output-on-failure -V \
  -R '^ludus_first_person_(packaged_failure|failure_tests)$'
"""),
    Check('metal-analysis', 'Analyze Metal production and rendering tests', needs=('build',),
          run=r"""out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/graphics/rhi/src/rhi_metal.mm
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/graphics/rhi/tests/metal_tests.mm
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/graphics/rhi/tests/render_tests.cpp
"""),
    Check('editor-analysis', 'Analyze native Editor production and regression sources', needs=('build',),
          run=r"""./scripts/check macos-clang-development --tidy-sources \
  apps/editor/src/controller_play.cpp apps/editor/src/workspace.cpp \
  apps/editor/src/main_window.cpp apps/editor/src/main_window_layout.cpp \
  apps/editor/src/recent_projects.cpp apps/editor/tests/controller_tests.cpp \
  apps/world_demo/editor/world_demo_adapter.cpp \
  apps/editor/src/world_document.cpp apps/editor/src/world_workspace.cpp \
  apps/editor/src/render_scene.cpp apps/editor/src/render_preview.cpp \
  apps/editor/src/editor_camera_controller.cpp apps/editor/src/viewport_navigation.cpp \
  apps/editor/tests/viewport_navigation_tests.cpp \
  apps/editor/src/preview_viewport.cpp apps/editor/src/qt_viewport_device_metal.mm \
  apps/editor/src/level_workspace.cpp apps/editor/tests/level_workspace_tests.cpp \
  apps/editor/src/render_load_job.cpp apps/editor/src/render_panel.cpp \
  apps/editor/tests/render_authoring_tests.cpp \
  apps/editor/tests/world_workspace_tests.cpp \
  apps/editor/tests/world_demo_workspace_tests.cpp apps/editor/tests/render_native_tests.mm \
  apps/editor/tests/macos_journey_tests.cpp apps/editor/tests/live_journey_tests.cpp
"""),
    Check('filesystem-analysis', 'Analyze native filesystem production and test sources', needs=('build',),
          run=r"""out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/src/posix.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/file_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/posix_fault_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/src/namespace.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/namespace_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/namespace_fault_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/src/async.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/src/async_posix.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/async_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/async_fault_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/src/persistence_posix.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/src/watch.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' --extra-arg=-DLUDUS_FILESYSTEM_PERSISTENCE_FAULT_TESTING=1 modules/foundation/filesystem/src/persistence_posix.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' --extra-arg=-DLUDUS_FILESYSTEM_WATCH_FAULT_TESTING=1 modules/foundation/filesystem/src/watch.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/persistence_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/watch_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/persistence_fault_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/watch_fault_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/src/pack.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/src/pack_codec.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/pack_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/filesystem/tests/pack_fault_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/content/tests/native_reads_tests.cpp
"""),
    Check('content-analysis', 'Analyze Content native persistence and tests', needs=('build',),
          run=r"""out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/content/src/files.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' --extra-arg=-DLUDUS_CONTENT_SAVE_FAULT_TESTING=1 modules/content/src/files.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/content/tests/content_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/content/tests/native_saves_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/content/tests/save_fault_tests.cpp
"""),
    Check('audio-analysis', 'Analyze native Audio workers, device adapter and regressions', needs=('build',),
          run=r"""out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/audio/src/device.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/audio/tests/device_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/audio/tests/stream_tests.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/audio/content/src/loader.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/audio/content/tests/content_tests.cpp
"""),
    Check('behavior-provider', 'Qualify production Behavior provider on macOS', needs=('build',),
          run=r"""out/host-tools/venv/bin/ctest --preset macos-clang-development --tests-regex '^ludus_behavior_' --output-on-failure --no-tests=error
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/runtime/scripting/src/runtime.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/runtime/behavior/src/behavior.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' tools/script-provider/safety.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' tools/script-provider/fault_allocator.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' tools/script-provider/allocator_contract.cpp
"""),
    # Load-independent: each source compiles in one target (docs/development/build-profiling.md).
    Check('build-graph', 'Check that each source compiles once', needs=('build',),
          run=r"""out/host-tools/venv/bin/python tools/check_build_graph.py out/build/macos-clang-development --summary "$GITHUB_STEP_SUMMARY"
"""),
    Check('source-inventory', 'Require complete macOS source inventory', needs=('build',),
          run=r"""./scripts/check macos-clang-development --inventory
"""),
    Check('setup-contracts', 'Test macOS setup contracts', needs=('build',),
          run=r"""PYTHONPATH=scripts/python python3 -m unittest test_macos_setup test_init_launcher test_init_ui test_rhi_measurements test_metal_shaders test_raster_shaders test_texture_cooker test_macos_editor test_editor_tool test_process_ownership test_play_probe test_play_session test_play_build test_play_documents test_play_assets -v
"""),
    # The next four checks use no build product, so a failed build does not hide their results. The threading, butler
    # and documentation checks were separate batch jobs that repeated this job's setup and each waited for a scarce
    # ARM runner (docs/development/continuous-integration.md#macos-runner-images).
    # threading-platforms.yml also runs this check alone, for pull requests that change the threading module.
    # Saved setup choices would add the Editor and its Qt dependencies to this build.
    Check('threading-races', 'Detect threading races with TSan', timeout_minutes=20,
          run=r"""sw_vers
out/host-tools/venv/bin/cmake --preset macos-clang-development -B out/build/threading-tsan \
  -DLUDUS_USE_INIT_OPTIONS=OFF -DLUDUS_ENABLE_TSAN=ON -DLUDUS_WARNINGS_AS_ERRORS=ON
out/host-tools/venv/bin/cmake --build out/build/threading-tsan --parallel "$CMAKE_BUILD_PARALLEL_LEVEL" \
  --target ludus_tsan_control_child ludus_foundation_threading_tests ludus_threading_startup_tests \
  ludus_threading_profiling_tests
# Prove TSan detection before race acceptance.
out/host-tools/venv/bin/ctest --test-dir out/build/threading-tsan --label-regex sanitizer-control --output-on-failure --no-tests=error --repeat until-fail:16
out/host-tools/venv/bin/ctest --test-dir out/build/threading-tsan --output-on-failure --no-tests=error \
  --tests-regex '^ludus_(foundation_threading|threading_startup|threading_profiling)_tests$'
out/host-tools/venv/bin/ctest --test-dir out/build/threading-tsan --output-on-failure --no-tests=error \
  --tests-regex '^ludus_(foundation_threading|threading_startup)_tests$' --repeat until-fail:10
for suite in ludus_foundation_threading_tests ludus_threading_startup_tests ludus_threading_profiling_tests; do
  out/build/threading-tsan/modules/foundation/threading/"$suite" | tail -n 2
done
"""),
    # The butler, game-project, RG1 and release checks run this CLI; installing it on its own keeps a failure in one of
    # them from reporting a missing CLI in the others.
    Check('project-tooling-cli', 'Install the ludus project-tooling CLI',
          run=r"""out/host-tools/venv/bin/python -m venv out/project-tooling-venv
out/project-tooling-venv/bin/python -m pip install --no-deps ./scripts/python
"""),
    Check('butler-install', 'Install the pinned butler from the installed CLI', needs=('project-tooling-cli',), timeout_minutes=10,
          run=r"""out/project-tooling-venv/bin/python -c 'import sys, unittest; sys.path.append("scripts/python"); unittest.main(module="test_ludus_butler", verbosity=2)'
out/project-tooling-venv/bin/python tests/sdk_consumer/verify_butler_install.py --cli "$PWD/out/project-tooling-venv/bin/ludus"
"""),
    # wiki.yml also runs this check alone, on Intel in batches. The pinned packages need Python 3.12, which hosted
    # images keep in the tool cache; elsewhere it comes from PATH. Intel builds the pinned Doxygen from source;
    # hosted Intel runners vary, and a slow one did not finish in 25 minutes. The wiki.yml job stops at 30.
    Check('documentation-tools', 'Build and check the documentation with the macOS tools', timeout_minutes=28,
          run=r"""python312="$(find "${RUNNER_TOOL_CACHE:-/nonexistent}/Python" -path '*/3.12.*/bin/python3.12' 2>/dev/null | sort | tail -n 1 || true)"
"${python312:-python3.12}" -m venv out/documentation-tools
export PATH="$PWD/out/documentation-tools/bin:$PATH"
python -m pip install -r docs/wiki-requirements.txt
python -m unittest discover -s scripts/python -p 'test_api*.py' -v
python scripts/check-docs
python -m mkdocs build --strict
python scripts/build-api --bootstrap
# Verify the cached bootstrap without network.
PYTHONPATH=scripts/python python - <<'PY'
import json
from pathlib import Path
from unittest.mock import patch
from api_reference import bootstrap
with patch("api_reference.urllib.request.urlopen", side_effect=AssertionError("unexpected download")):
    bootstrap(Path.cwd(), json.loads(Path("config/doxygen_toolchain.json").read_text()))
PY
python scripts/check-wiki --documentation-only
python scripts/package-docs
"""),
    # The CPU/GPU reference oracle and wave-graph template cases run in the macos-reference job
    # (scripts/ci/macos_reference.py).
    # As there, a case that failed only by losing a pipeline to the Metal compiler service ("CompilerError 2")
    # runs once more in a new process; every other failure is final (scripts/python/ctest_rerun_compiler_failures.py).
    Check('native-tests', 'Test native Cocoa, Metal, filesystem, threading, Content and Audio', needs=('build',), env={'LUDUS_TEST_COCOA': '1'},
          run=r"""python3 scripts/python/ctest_rerun_compiler_failures.py --ctest out/host-tools/venv/bin/ctest \
  --junit "$RUNNER_TEMP/macos-native-tests.xml" --rerun-junit "$RUNNER_TEMP/macos-native-rerun-tests.xml" \
  --label-regex 'platform|macos|filesystem|threading|content|audio|build-contract|diagnostic-startup|editor|loader|session|reload|protocol|acceptance|shader' \
  --exclude-regex '^(ludus_renderer_reference|ludus_wave_graph_pixels): ' -- --preset macos-clang-development
"""),
    Check('timeout-headroom', 'Report CTest timeout headroom', needs=('build',),
          run=r"""python3 scripts/python/ctest_headroom.py out/build/macos-clang-development --ctest out/host-tools/venv/bin/ctest --junit "$RUNNER_TEMP/macos-native-tests.xml" --title "macOS native tests: CTest timeout headroom"
"""),
    Check('debug-helper', 'Test native Debug helper and explicit assertion decisions', needs=('build',),
          run=r"""./init.sh --cli --preset macos-clang-debug --preset-only --locked --with-tests --no-system-install
# Only these controlled test children enable dialog capability. Their
# drivers clear CI and own a PTY; production builds remain noninteractive.
out/host-tools/venv/bin/cmake --preset macos-clang-debug -DLUDUS_CI_BUILD=OFF -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"
out/host-tools/venv/bin/cmake --build --preset macos-clang-debug --target ludus_diagnostic_startup_child ludus_assert_decision_child
out/host-tools/venv/bin/ctest --preset macos-clang-debug --label-regex diagnostic-startup --no-tests=error
"""),
    Check('diagnostic-analysis', 'Analyze native diagnostic transport and startup sources', needs=('build', 'debug-helper'),
          run=r"""out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/base/src/diagnostic_output.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' tools/diagnostics/src/session.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-debug --warnings-as-errors='*' tools/diagnostics/tests/diagnostic_startup_child.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-debug --warnings-as-errors='*' tools/diagnostics/tests/assert_decision_child.cpp
"""),
    # Installed-SDK checks need only this install, so a failing helper check does not skip them.
    Check('sdk-install', 'Install the macOS development SDK', needs=('build',),
          run=r"""out/host-tools/venv/bin/cmake --install out/build/macos-clang-development
out/host-tools/venv/bin/python scripts/python/engine.py bundle-sdk-dependencies macos-clang-development --prefix "$PWD/out/install/macos-clang-development"
"""),
    Check('traversal-sdk', 'Verify installed first-person traversal and the native fixture window', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/cmake -S tests/sdk_consumer/traversal -B out/sdk-traversal -G Ninja \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" -DCMAKE_OBJCXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem \"$PWD/out/host-tools/libcxx-include\" -Wall -Wextra -Werror" \
  -DCMAKE_OBJCXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem \"$PWD/out/host-tools/libcxx-include\"" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
out/host-tools/venv/bin/cmake --build out/sdk-traversal
out/host-tools/venv/bin/ctest --test-dir out/sdk-traversal --output-on-failure --no-tests=error
"""),
    Check('memory-capture-sdk', 'Validate installed memory captures and checkpoint reports', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/cmake -S tests/sdk_consumer/memory_activity -B out/sdk-memory-capture -G Ninja \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem \"$PWD/out/host-tools/libcxx-include\" -Wall -Wextra -Werror" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
out/host-tools/venv/bin/cmake --build out/sdk-memory-capture
out/host-tools/venv/bin/ctest --test-dir out/sdk-memory-capture --output-on-failure --no-tests=error
"""),
    Check('metal-shader-helper', 'Verify installed Metal shader helper', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/python tests/sdk_consumer/verify_metal_shader_build.py --sdk "$PWD/out/install/macos-clang-development" --cmake "$PWD/out/host-tools/venv/bin/cmake" --ninja "$PWD/out/host-tools/venv/bin/ninja" --cxx "$PWD/out/host-tools/bin/clang++" --slang "$PWD/out/shader-tools/slang/bin/slangc" --conan "$PWD/out/conan/macos-clang-development" --sysroot "$PWD/out/host-tools/macos-sdk" --libcxx "$PWD/out/host-tools/libcxx-include"
"""),
    Check('restir-proposal-sdk', 'Replay ReSTIR DI project proposals from the installed SDK', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/cmake -S tests/sdk_consumer/rg2/restir_di_proposal -B out/sdk-restir-proposals -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
out/host-tools/venv/bin/cmake --build out/sdk-restir-proposals
out/host-tools/venv/bin/ctest --test-dir out/sdk-restir-proposals --output-on-failure --no-tests=error
"""),
    Check('cloud-world-feature-sdk', 'Verify cloud reporting in the installed forward and default graphs', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/cmake -S tests/sdk_consumer/world_features -B out/sdk-world-features -G Ninja \
  -DCMAKE_OBJCXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_OBJCXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
out/host-tools/venv/bin/cmake --build out/sdk-world-features
out/host-tools/venv/bin/ctest --test-dir out/sdk-world-features --output-on-failure --no-tests=error
"""),
    Check('renderer-consumers', 'Verify installed L0/L1/L2/L3/L4/L5 renderer consumers', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/cmake -S tests/sdk_consumer/renderer -B out/renderer-sdk -G Ninja \
  -DCMAKE_OBJCXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_OBJCXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
out/host-tools/venv/bin/cmake --build out/renderer-sdk --parallel "$CMAKE_BUILD_PARALLEL_LEVEL"
out/renderer-sdk/ludus_sdk_renderer_consumer
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk -R "^installed_encoder$" --no-tests=error --output-on-failure
out/renderer-sdk/ludus_sdk_renderer_views_consumer
out/renderer-sdk/ludus_sdk_renderer_overlays_consumer
out/renderer-sdk/ludus_sdk_ui_render_consumer
out/renderer-sdk/ludus_sdk_ui_text_consumer
out/renderer-sdk/ludus_sdk_renderer_materials_consumer
out/renderer-sdk/ludus_sdk_renderer_lighting_consumer
out/renderer-sdk/ludus_sdk_renderer_scaling_consumer
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk --output-on-failure --no-tests=error -R "^ludus_sdk_cooked_foliage_consumer$"
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk/environment --output-on-failure --no-tests=error -R '^ludus_sdk_environment$'
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk --output-on-failure --no-tests=error -R "^ludus_sdk_hybrid_indirect_diffuse_consumer$"
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk -V --no-tests=error -R "^ludus_sdk_(ray_storage_|planar_mask$)"
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk -V --no-tests=error -R "^ludus_sdk_diffraction_"
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk --output-on-failure --no-tests=error -R "^ludus_sdk_dedicated_ray_acceptance$"
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk -V --no-tests=error -R "^ludus_ray_traversal_profiles$"
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk --output-on-failure --no-tests=error -R "^ludus_sdk_patch_seam_(geometry|raster)$"
out/renderer-sdk/ludus_sdk_render_graph_runtime_consumer
out/renderer-sdk/ludus_sdk_render_graph_bilinear_consumer 2>&1 | tee out/bilinear-sdk-metal.log
python3 -c 'from pathlib import Path; text=Path("out/bilinear-sdk-metal.log").read_text(); assert "bilinear passed" in text, text'
mkdir -p out/rg4-evidence
out/renderer-sdk/ludus_sdk_render_graph_pooling_consumer 2>&1 | tee out/rg4-evidence/metal.log
python3 -c 'from pathlib import Path; text=Path("out/rg4-evidence/metal.log").read_text(); assert "pooling passed" in text, text'
out/host-tools/venv/bin/cmake --install out/renderer-sdk --component AuthoredPooling --prefix "$PWD/out/packaged-consumer"
set -o pipefail
out/packaged-consumer/bin/ludus_sdk_authored_pooling 2>&1 | tee out/rg4-evidence/authored-metal.log
out/renderer-sdk/ludus_sdk_reference_capture out/reference.luhdr
python3 scripts/reference-hdr out/reference.luhdr --pfm out/reference.pfm --manifest out/reference.json
out/host-tools/venv/bin/ctest --test-dir out/renderer-sdk/reference-scene --output-on-failure
out/host-tools/bin/clang-tidy -p out/renderer-sdk --warnings-as-errors='*' examples/reference-scene/src/main.cpp
out/host-tools/venv/bin/python - <<'PYFORMAT'
import sys
from pathlib import Path
sys.path.insert(0, 'scripts/python')
from formatting import format_source
path = Path('examples/reference-scene/src/main.cpp')
assert format_source(path.read_text(), path, 'out/host-tools/bin/clang-format') == path.read_text()
PYFORMAT
"""),
    Check('rt1-sdk-capture-build', 'Build the RT1 reference-scene consumer against the relocated SDK',
          needs=('sdk-install',),
          run=r"""mkdir -p out/rt1-sdk/relocated-sdk
cp -R out/install/macos-clang-development/. out/rt1-sdk/relocated-sdk
out/host-tools/venv/bin/cmake -S examples/reference-scene -B out/rt1-sdk/consumer -G Ninja \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=OFF \
  -DCMAKE_PREFIX_PATH="$PWD/out/rt1-sdk/relocated-sdk" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
out/host-tools/venv/bin/cmake --build out/rt1-sdk/consumer
"""),
    Check('adjoint-scattering', 'Qualify RT1 adjoint fixtures in the Editor and relocated SDK on Metal',
          needs=('rt1-sdk-capture-build',),
          run=r"""out/host-tools/venv/bin/python tests/sdk_consumer/adjoint_scattering/verify.py \
  --editor-tests out/build/macos-clang-development/apps/editor/ludus_editor_tests \
  --sdk-capture out/rt1-sdk/consumer/reference_scene --output out/adjoint-scattering/captures
"""),
    Check('skin-retessellation', 'Compare RT1 skin retessellation in the Editor and relocated SDK on Metal',
          needs=('rt1-sdk-capture-build',), timeout_minutes=30,
          run=r"""out/host-tools/venv/bin/python tests/sdk_consumer/skin_retessellation/verify.py \
  --cook out/build/macos-clang-development/modules/content/scene_cook/ludus-cook \
  --editor-tests out/build/macos-clang-development/apps/editor/ludus_editor_tests \
  --sdk-capture out/rt1-sdk/consumer/reference_scene --output out/skin-retessellation
"""),
    Check('mesh-light-seams', 'Measure mesh-light cube seams on Metal', needs=('renderer-consumers',),
          run=r"""out/host-tools/venv/bin/python -m venv out/shadow-analysis
out/shadow-analysis/bin/python -m pip install numpy==2.5.5
build=out/build/macos-clang-development
graph="$build/modules/graphics/renderer/ludus-graphs/ludus_renderer_render_tests/rg2_clustered_Default/rg2_clustered_Default.lurgrt"
out/shadow-analysis/bin/python tests/sdk_consumer/mesh_shadow/qualify.py out/shadow-worlds "$graph" \
  --editor "$build/apps/editor/ludus_editor_tests" --sdk out/renderer-sdk/mesh-shadow/ludus_sdk_mesh_shadow
"""),
    Check('game-project-tooling', 'Verify installed macOS game-project tooling', needs=('sdk-install', 'project-tooling-cli'),
          run=r"""./scripts/install-sdk macos-clang-development
PATH="$PWD/out/host-tools/venv/bin:$PWD/out/host-tools/bin:$PATH" PYTHONPATH=scripts/python out/host-tools/venv/bin/python -m unittest test_project_setup test_engine_pin test_macos_project_tooling test_creation_engine test_ludus_tools test_ludus_project_ops test_ludus_cli test_render_graph test_render_graph_build test_render_graph_execution test_render_graph_authoring test_render_graph_buffers test_render_graph_device_package test_render_graph_binding_cook -v
out/host-tools/venv/bin/python tests/sdk_consumer/verify_macos_project_tooling.py --sdk "$PWD/out/install/macos-clang-development" --tools "$PWD" --cli "$PWD/out/project-tooling-venv/bin/ludus"
"""),
    Check('rg1-packages', 'Qualify installed RG1 Metal and WGSL packages', needs=('sdk-install', 'project-tooling-cli'),
          run=r"""out/host-tools/venv/bin/python tests/sdk_consumer/verify_render_graph_build.py \
  --cli "$PWD/out/project-tooling-venv/bin/ludus" --sdk "$PWD/out/install/macos-clang-development" \
  --slang "$PWD/out/shader-tools/slang/bin/slangc" --cxx "$PWD/out/host-tools/bin/clang++" \
  --spirv-cross "$PWD/out/shader-tools/spirv-cross/bin/spirv-cross" \
  --profiles metal wgsl --sanitize --output out/rg1-macos
out/host-tools/venv/bin/python tests/sdk_consumer/verify_render_graph_execution.py \
  --cli "$PWD/out/project-tooling-venv/bin/ludus" --sdk "$PWD/out/install/macos-clang-development" \
  --slang "$PWD/out/shader-tools/slang/bin/slangc" --cxx "$PWD/out/host-tools/bin/clang++" \
  --cmake "$PWD/out/host-tools/venv/bin/cmake" --profiles metal wgsl --output out/rg2-macos
"""),
    # Links the engine ray kernels (software and native) against the SDK's staged helper files,
    # so an engine include that the helper does not stage fails here, not in user projects.
    Check('render-graph-fixtures', 'Compile render-graph ray, compute, build, query provider and target code fixtures',
          needs=('sdk-install',),
          env={'LUDUS_RG1_SLANG': '$GITHUB_WORKSPACE/out/shader-tools/slang/bin/slangc',
               'LUDUS_RG1_CROSS': '$GITHUB_WORKSPACE/out/shader-tools/spirv-cross/bin/spirv-cross',
               'LUDUS_RG1_HELPER': '$GITHUB_WORKSPACE/out/install/macos-clang-development/lib/cmake/Ludus/shaders',
               'LUDUS_LUSLC': '$GITHUB_WORKSPACE/out/install/macos-clang-development/bin/luslc'},
          run=r"""PYTHONPATH=scripts/python out/host-tools/venv/bin/python -m unittest test_render_graph_ray test_render_graph_compute test_render_graph_build test_render_graph_query_slots test_render_graph_operations test_render_graph_provider_library test_shader_target test_render_graph_binding_cook test_render_graph_world_release_sdk -v
PYTHONPATH=out/install/macos-clang-development/lib/cmake/Ludus/render_graph:scripts/python out/host-tools/venv/bin/python -m unittest test_render_graph_operation_plan test_render_graph_collections -v
"""),
    # Play on Device (issue 3612): prepares the First-Play fixture World and reads and draws the packages with
    # the iPad player's own code. The iPadOS shader compiler is a separate Xcode component.
    Check('device-demo-package', 'Draw a prepared device demo with the iPad player code', needs=('sdk-install',),
          env={'QT_QPA_PLATFORM': 'offscreen',
               'LUDUS_RG1_SLANG': '$GITHUB_WORKSPACE/out/shader-tools/slang/bin/slangc',
               'LUDUS_RG1_CROSS': '$GITHUB_WORKSPACE/out/shader-tools/spirv-cross/bin/spirv-cross',
               'LUDUS_RG1_HELPER': '$GITHUB_WORKSPACE/out/install/macos-clang-development/lib/cmake/Ludus/shaders',
               'LUDUS_LUSLC': '$GITHUB_WORKSPACE/out/install/macos-clang-development/bin/luslc',
               'LUDUS_DEVICE_EDITOR': '$GITHUB_WORKSPACE/out/build/macos-clang-development/apps/editor/ludus_editor.app/Contents/MacOS/ludus_editor',
               'LUDUS_DEVICE_FRAME_CAPTURE': '$GITHUB_WORKSPACE/out/build/macos-clang-development/apps/device_player/ludus_device_frame_capture'},
          run=r"""if ! xcrun -sdk iphoneos metal --version; then
  echo "::notice::The runner has no iPadOS Metal compiler; the device demo package check did not run."
  exit 0
fi
PYTHONPATH=scripts/python out/host-tools/venv/bin/python -m unittest test_render_graph_device_package.DevicePackageToolTests -v
"""),
    Check('release-packages', 'Verify signed macOS game release packages', needs=('sdk-install', 'project-tooling-cli'), env={'QT_QPA_PLATFORM': 'cocoa'}, timeout_minutes=30,
          run=r"""./init.sh --cli --preset macos-clang-release --preset-only --locked --no-system-install
out/host-tools/venv/bin/cmake --preset macos-clang-release -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"
./scripts/install-sdk macos-clang-release
PATH="$PWD/out/host-tools/venv/bin:$PWD/out/host-tools/bin:$PATH" PYTHONPATH=scripts/python out/host-tools/venv/bin/python -m unittest test_macos_release test_ludus_release test_ludus_itch_release -v
out/host-tools/venv/bin/python tests/sdk_consumer/verify_macos_release.py --sdk "$PWD/out/install/macos-clang-release" --tools "$PWD" --cli "$PWD/out/project-tooling-venv/bin/ludus"
LUDUS_SETUP_TEST_SDK="$PWD/out/install/macos-clang-development" LUDUS_RELEASE_TEST_SDK="$PWD/out/install/macos-clang-release" out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.macos-release-journey]'
out/host-tools/venv/bin/python -O tests/sdk_consumer/cooked_gltf/verify.py standalone --sdk "$PWD/out/install/macos-clang-release" --tools "$PWD"
LUDUS_SETUP_TEST_SDK="$PWD/out/install/macos-clang-development" LUDUS_RELEASE_TEST_SDK="$PWD/out/install/macos-clang-release" out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.macos-gltf-delivery]'
"""),
    # Keep Info-level fixture output and the optional player/provider out of the default Release SDK.
    Check('flashlight-release', 'Replay the flashlight from two clean macOS World exports', needs=('build',),
          env={'QT_QPA_PLATFORM': 'cocoa'}, timeout_minutes=30,
          run=r"""./init.sh --cli --preset macos-clang-release --preset-only --locked --no-system-install
export PATH="$PWD/out/host-tools/bin:$PWD/out/host-tools/venv/bin:$PATH"
build="$PWD/out/build/flashlight-release"
sdk="$PWD/out/install/flashlight-release"
cmake --preset macos-clang-release -B "$build" -DCMAKE_INSTALL_PREFIX="$sdk" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" -DLUDUS_BUILD_SHADER_WORKER=ON \
  -DLUDUS_BUILD_BEHAVIOR=ON -DLUDUS_COMPILED_LOG_LEVEL=2 -DLUDUS_WARNINGS_AS_ERRORS=ON
cmake --build "$build" --target install
python3 apps/first_person_player/tests/flashlight_fixture.py \
  "$PWD/out/build/macos-clang-development/apps/editor/ludus_editor.app/Contents/MacOS/ludus_editor" --release-sdk "$sdk"
"""),
    Check('release-fixture', 'Temporary: replay release_fixture.py', needs=('flashlight-release',), env={'QT_QPA_PLATFORM': 'cocoa'}, timeout_minutes=30,
          run=r"""out/host-tools/venv/bin/python apps/first_person_player/tests/release_fixture.py \
  --editor out/build/macos-clang-development/apps/editor/ludus_editor.app/Contents/MacOS/ludus_editor \
  --sdk out/install/flashlight-release --workspace "$RUNNER_TEMP/release-fixture"
"""),
    Check('world-release-graph', 'Replay a bound World and its Raster control from the selected Release SDK',
          needs=('flashlight-release',), env={'QT_QPA_PLATFORM': 'cocoa'}, timeout_minutes=10,
          run=r"""out/host-tools/venv/bin/python apps/first_person_player/tests/world_release_sdk_fixture.py \
  --editor out/build/macos-clang-development/apps/editor/ludus_editor.app/Contents/MacOS/ludus_editor \
  --sdk out/install/flashlight-release --compiler out/shader-tools/slang/bin/slangc \
  --workspace "$RUNNER_TEMP/world-release-graph"
"""),
    Check('lighting-room', 'Qualify Lighting Room in hosted Play and relocated Release', needs=('sdk-install',), env={'QT_QPA_PLATFORM': 'cocoa'}, timeout_minutes=10,
          run=r"""export PATH="$PWD/out/host-tools/venv/bin:$PWD/out/host-tools/bin:$PATH"
sdk="$PWD/out/install/macos-clang-release"
sample=examples/lighting-room
./scripts/ludus project repair "$sample" --tools "$PWD" --sdk "$sdk" --profile macos-clang-release --no-web
# The JSON result names the failure; show it rather than only the exit status.
./scripts/ludus --json project package "$sample" --profile macos-release --version 0.1.0 --sdk "$sdk" > "$RUNNER_TEMP/lighting-room-package.log" ||
  { cat "$RUNNER_TEMP/lighting-room-package.log"; exit 1; }
package_dir=$(tail -n 1 "$RUNNER_TEMP/lighting-room-package.log" | jq -er '.package')
./scripts/ludus project package verify "$package_dir"
relocated=$(mktemp -d "$RUNNER_TEMP/Lighting Room.XXXXXX")
ditto -x -k "$package_dir/game.zip" "$relocated"
export LUDUS_LIGHTING_ROOM_PLAYER="$relocated/lighting_room.app/Contents/MacOS/lighting_room"
python "$sample/qualify.py" "$LUDUS_LIGHTING_ROOM_PLAYER"
python "$sample/qualify.py" "$LUDUS_LIGHTING_ROOM_PLAYER"
out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.lighting-room-hosted]'
"""),
    # LUSL L5d wave 2 (issue 1736): the renderer_composite recipe fixture, built against a relocated
    # copy of the installed SDK and bound by the recipe's generated slots. The renderer GPU suite
    # prints the same COMPOSITE_RECIPE_FIXTURE hash for its source-tree run.
    Check('composite-recipe-sdk', 'Draw the composite recipe fixture from a relocated SDK', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/python tests/sdk_consumer/composite_recipe/verify_shared_stages.py \
  --sdk "$PWD/out/install/macos-clang-development" --cmake "$PWD/out/host-tools/venv/bin/cmake" \
  --conan "$PWD/out/conan/macos-clang-development" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
"""),
    Check('behavior-sdk', 'Qualify relocated Behavior SDK and extracted macOS player', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/python tools/script-provider/verify_consumer.py out/install/macos-clang-development
"""),
    Check('editor-lifecycle', 'Verify native Cocoa Editor project lifecycle', needs=('sdk-install',), env={'QT_QPA_PLATFORM': 'cocoa'}, timeout_minutes=15,
          run=r"""LUDUS_SETUP_TEST_SDK="$PWD/out/install/macos-clang-development" out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.macos-journey]'
"""),
    Check('editor-live-play', 'Verify native Cocoa Editor live play and hot reload', needs=('sdk-install',), env={'QT_QPA_PLATFORM': 'cocoa'}, timeout_minutes=15,
          run=r"""LUDUS_SDK_PREFIX="$PWD/out/install/macos-clang-development" out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.live-journey]'
"""),
    Check('hdr-import', 'Verify HDR companion import and Lit World highlights against the installed SDK', needs=('renderer-consumers',),
          run=r"""out/host-tools/venv/bin/python tests/sdk_consumer/environment/qualify.py \
  out/renderer-sdk/environment/ludus_sdk_environment --case world \
  --editor out/build/macos-clang-development/apps/editor/ludus_editor_tests
"""),
    # Issue 1400: the Editor exports one saved character-bust World; the Qt-free standalone game
    # built against a relocated copy of the installed SDK must draw its hair cards (forward-lit)
    # and skin (clustered-deferred) like the Editor. The workflow uploads out/hair-skin-bust/.
    # See docs/development/hair-skin-standalone-qualification.md.
    Check('hair-skin-bust', 'Qualify hair cards and skin in the standalone SDK game against the Editor (Metal)', needs=('sdk-install',), timeout_minutes=20,
          run=r"""out/host-tools/venv/bin/python -m venv out/hair-skin-analysis
out/hair-skin-analysis/bin/python -m pip install numpy==2.5.5 Pillow==12.3.0
out/hair-skin-analysis/bin/python tests/sdk_consumer/hair_skin_bust/verify.py \
  --tools "$PWD" --sdk out/install/macos-clang-development \
  --editor out/build/macos-clang-development/apps/editor/ludus_editor_tests \
  --evidence out/hair-skin-bust
"""),
    Check('depth-separation-sdk', 'Measure float32 depth separation and replay the saved World on Metal',
          needs=('sdk-install',), env={'QT_QPA_PLATFORM': 'offscreen'}, timeout_minutes=15,
          run=r"""out/host-tools/venv/bin/ctest --preset macos-clang-development --no-tests=error -V -R '^ludus_renderer_depth_separation: '
out/host-tools/venv/bin/cmake -S tests/sdk_consumer/depth_separation -B out/depth-separation-sdk -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
out/host-tools/venv/bin/cmake --build out/depth-separation-sdk
out/host-tools/venv/bin/python tests/sdk_consumer/depth_separation/verify.py \
  --editor-tests out/build/macos-clang-development/apps/editor/ludus_editor_tests \
  --consumer out/depth-separation-sdk/ludus_sdk_depth_separation --output out/depth-separation-evidence
cat out/depth-separation-evidence/report.json
"""),
    # The journeys build LUSL graphs; CTest passes the build tree's luslc, a direct run must do so itself.
    Check('world-renderer', 'Verify native World renderer and camera authoring', needs=('build',),
          env={'QT_QPA_PLATFORM': 'cocoa',
               'LUDUS_LUSLC': '$GITHUB_WORKSPACE/out/build/macos-clang-development/tools/luslc/luslc'}, timeout_minutes=15,
          run=r"""out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.render-native],[.level-native]'
out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.authored-pooling-viewport]'
out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.render-script-journey]'
"""),
    Check('play-viewport', 'Verify Play in the World viewport', needs=('build',), env={'QT_QPA_PLATFORM': 'cocoa'}, timeout_minutes=15,
          run=r"""out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.play-native]'
"""),
    Check('diagnostic-helper', 'Verify installed macOS diagnostic helper', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/python tools/diagnostics/tests/startup_tests.py "$PWD/out/install/macos-clang-development/bin/ludus_diagnostic_helper" "$PWD/out/build/macos-clang-development/tools/diagnostics/ludus_diagnostic_startup_child" 0
"""),
    Check('content-persistence', 'Verify installed Content persistence', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/cmake -S tests/sdk_consumer/content -B out/build/content-consumer -G Ninja \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem \"$PWD/out/host-tools/libcxx-include\"" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
out/host-tools/venv/bin/cmake --build out/build/content-consumer --parallel "$CMAKE_BUILD_PARALLEL_LEVEL"
out/build/content-consumer/ludus_content_consumer
out/host-tools/bin/clang-tidy -p out/build/content-consumer --warnings-as-errors='*' tests/sdk_consumer/content.cpp
"""),
    Check('cornell-box', 'Build and test the independent Cornell box tutorial (Metal)', needs=('sdk-install',),
          run=r"""export PATH="$PWD/out/host-tools/bin:$PWD/out/host-tools/venv/bin:$PATH"
export LUDUS_SDK_PREFIX="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development"
export LUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"
export LUDUS_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk"
export LUDUS_LIBCXX_INCLUDE="$PWD/out/host-tools/libcxx-include"
cd examples/cornell-box
cmake --list-presets=configure
cmake --list-presets=build
cmake --list-presets=test
cmake --preset macos-clang-development
cmake --build --preset macos-clang-development
ctest --preset macos-clang-development
for source in src/main.cpp src/camera.cpp tests/camera_tests.cpp; do
  clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' "$source"
done
cmake --preset macos-clang-development -B out/sanitized -DCORNELL_ENABLE_SANITIZERS=ON
cmake --build out/sanitized
ctest --test-dir out/sanitized --output-on-failure --no-tests=error
out/build/macos-clang-development/cornell_box.app/Contents/MacOS/cornell_box --frames=3
"""),
    Check('world-demo', 'Build and run world demo with owned number parsing (Metal)', needs=('build',), timeout_minutes=8,
          run=r"""out/host-tools/venv/bin/cmake --preset macos-clang-development -DLUDUS_BUILD_WORLD_DEMO=ON -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"
out/host-tools/venv/bin/cmake --build --preset macos-clang-development --target ludus_world_demo ludus_world_demo_tests ludus_world_demo_allocation_tests ludus_world_render_items_tests ludus_world_frame_renderer_tests ludus_world_audio_frame_tests ludus_world_live_graph_tests ludus-shader-worker ludus_foundation_base_tests
out/host-tools/venv/bin/ctest --preset macos-clang-development --tests-regex '^(ludus_foundation_base_tests|ludus_world_demo_tests|ludus_world_demo_allocation_tests|ludus_world_render_items_tests|ludus_world_frame_renderer_pixels|ludus_world_audio_frame|ludus_world_live_graph|ludus_world_shader_layout)$' --no-tests=error
out/build/macos-clang-development/apps/world_demo/ludus_world_demo --headless
out/build/macos-clang-development/apps/world_demo/ludus_world_demo --frames 3
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/base/src/parse_number.cpp
out/host-tools/bin/clang-tidy -p out/build/macos-clang-development --warnings-as-errors='*' modules/foundation/base/tests/parse_number_tests.cpp
"""),
    Check('audio-sdk', 'Validate installed Audio SDK and native workers', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/cmake -S tests/sdk_consumer/audio -B out/sdk-audio-consumer -G Ninja \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem \"$PWD/out/host-tools/libcxx-include\"" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DLUDUS_AUDIO_CONTENT_VALIDATOR="$PWD/out/build/macos-clang-development/apps/content_pack/ludus_content_validate" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
out/host-tools/venv/bin/cmake --build out/sdk-audio-consumer
out/sdk-audio-consumer/ludus_audio_consumer
out/host-tools/venv/bin/ctest --test-dir out/sdk-audio-consumer -R "^audio_(transition_timing|point_source_package)$" --output-on-failure --no-tests=error
out/host-tools/bin/clang-tidy -p out/sdk-audio-consumer --warnings-as-errors='*' tests/sdk_consumer/audio.cpp
"""),
    Check('persistence-sdk', 'Validate installed persistence and watcher SDK', needs=('sdk-install',),
          run=r"""out/host-tools/venv/bin/cmake -S tests/sdk_consumer/persistence -B out/sdk-persistence-consumer -G Ninja \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem \"$PWD/out/host-tools/libcxx-include\"" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
out/host-tools/venv/bin/cmake --build out/sdk-persistence-consumer
out/sdk-persistence-consumer/ludus_persistence_consumer
out/host-tools/bin/clang-tidy -p out/sdk-persistence-consumer --warnings-as-errors='*' tests/sdk_consumer/persistence.cpp
"""),
    # Last, after every build: builds add stages without evicting any, and the job saves the store next
    # (docs/development/continuous-integration.md#shared-shader-stages).
    Check('shader-stage-limit', 'Bound the shader stages before they are saved', needs=('build',),
          run=r"""PYTHONPATH=scripts/python python3 -m ludus_tools.render_graph_stage_cache "$LUDUS_SHADER_STAGE_CACHE"
"""),
]
