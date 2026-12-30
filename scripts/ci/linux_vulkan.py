"""Commands of the Linux Vulkan pixel batch jobs (ci.yml, vulkan-pixels and vulkan-renderer).

These commands were one step of the Development and SDK job. The step took 138 of that
job's minutes in batch 51098235001 and stopped at its first failing program, so one
failure hid the programs after it. This job builds the same Development configuration and
SDK, restores the Development job's compiler cache without saving it, and runs every
program on Mesa's software Vulkan device with the Khronos validation layer.

The complete renderer suite takes about two hours, so vulkan-renderer runs half of its
cases with this plan's shader-tools, renderer-build and renderer-pixels checks. Both jobs
set RENDERER_SHARD and RENDERER_SHARDS; without them renderer-pixels runs every case.
scripts/python/ci_checks.py runs these checks; see
docs/development/continuous-integration.md#batch-job-check-plans.
"""
from ci_checks import Check

BUILD = 'out/build/linux-clang-development'
RHI = f'{BUILD}/modules/graphics/rhi'
RENDERER = f'{BUILD}/modules/graphics/renderer'
PUBLICATION = f'{BUILD}/modules/runtime/world_data_publication'
RASTER_SDK = 'out/r11-raster-sdk'
RENDERER_SDK = 'out/renderer-sdk'
CTEST = 'out/host-tools/venv/bin/ctest'
VALIDATION = {'VK_INSTANCE_LAYERS': 'VK_LAYER_KHRONOS_validation'}
SHADER_TOOLS = r"""-DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
"""
CONFIGURE_TESTS = r"""out/host-tools/venv/bin/cmake --preset linux-clang-development \
  -DLUDUS_WARNINGS_AS_ERRORS=ON -DLUDUS_COMPILED_LOG_LEVEL=2 -DLUDUS_BUILD_SHADER_WORKER=ON \
  """ + SHADER_TOOLS
# Every case of a suite with these rules must run: a skipped GPU case fails the check.
ALL_CASES = {'expected': ('All tests passed',), 'rejected': ('skipped',)}


def run_validated(command, log, expected=(), rejected=()):
    """Return commands that run a program, keep its log, and check the log's text.

    A Vulkan validation message always fails; the program's own exit status does too.
    """
    lines = [f'{command} 2>&1 | tee {log}']
    for text in ('Validation Error', 'VUID-', *rejected):
        lines.append(f"if grep -Fq '{text}' {log}; then echo '::error::{log} contains: {text}'; exit 1; fi")
    for text in expected:
        lines.append(f"if ! grep -Fq '{text}' {log}; then echo '::error::{log} lacks: {text}'; exit 1; fi")
    return '\n'.join(lines) + '\n'


def check_validated(identifier, title, command, log, needs, expected=(), rejected=()):
    return Check(identifier, title, needs=(needs,), env=dict(VALIDATION),
                 run=run_validated(command, log, expected, rejected))


def configure_consumer(source, build):
    """Return the command that configures a standalone consumer of the installed SDK."""
    return rf"""out/host-tools/venv/bin/cmake -S {source} -B {build} -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/linux-clang-development;$PWD/out/conan/linux-clang-development" \
  """ + SHADER_TOOLS


CHECKS = [
    # Installed before the shader tools exist, as in the Development and SDK job: a tree that
    # already knows the tools would build every GPU test as part of the SDK's default targets.
    # The log level and warning options are those the Development job's tree has at this point.
    Check('sdk-install', 'Install the Development SDK',
          run=r"""out/host-tools/venv/bin/cmake --preset linux-clang-development \
  -DLUDUS_WARNINGS_AS_ERRORS=ON -DLUDUS_COMPILED_LOG_LEVEL=2
./scripts/install-sdk linux-clang-development
"""),
    Check('shader-tools', 'Install the validation layer and pinned shader tools',
          run=r"""bash .github/actions/apt-install/apt-install.sh libvulkan1 mesa-vulkan-drivers vulkan-validationlayers
./scripts/shader-probe bootstrap
./scripts/bootstrap-spirv-cross
"""),
    Check('build', 'Build the Vulkan test programs and shader worker', needs=('shader-tools',),
          run=CONFIGURE_TESTS + r"""out/host-tools/venv/bin/cmake --build out/build/linux-clang-development --target \
  ludus_rhi_render_tests ludus_renderer_render_tests ludus_native_float64_tests ludus_light_transformer_render_tests \
  ludus_point_neighbors_render_tests ludus_render_graph_ray_tests ludus_rhi_ray_tests \
  ludus_render_graph_cpu_parity_tests \
  ludus_rhi_native_interop_consumer ludus_rhi_r11_consumer ludus_rhi_r9_consumer ludus_rhi_r18c_consumer \
  ludus_world_data_publication_consumer ludus-shader-worker ludus_shader_compiler_tests --parallel "$CMAKE_BUILD_PARALLEL_LEVEL"
"""),
    Check('shader-worker', 'Test the shader compiler, worker protocol and GPU reload', needs=('build',),
          env=dict(VALIDATION),
          run=rf"""{CTEST} --test-dir {BUILD} --tests-regex '^ludus_shader_(compiler_tests|worker_protocol|reload_gpu)$' --output-on-failure --no-tests=error
"""),
    check_validated('native-float64', 'Compare native binary64 shader math with CPU vectors',
                    f'{RENDERER}/ludus_native_float64_tests', 'out/native-float64-validation.log', 'build', **ALL_CASES),
    check_validated('rhi-raster', 'Validate portable RHI raster pixels',
                    f'{RHI}/ludus_rhi_render_tests', 'out/raster-vulkan-validation.log', 'build'),
    # R13a: whole-buffer control and buffer-range trial under synchronization validation.
    # The layer reads validate_sync from the settings file or, on newer layers, the variable.
    Check('rhi-synchronization', 'Compare whole-buffer and buffer-range barriers under synchronization validation',
          needs=('build',), env={**VALIDATION, 'VK_KHRONOS_VALIDATION_VALIDATE_SYNC': 'true'},
          run="printf 'khronos_validation.validate_sync = true\\n' > out/r13a-vk_layer_settings.txt\n"
              'export VK_LAYER_SETTINGS_PATH="$PWD/out/r13a-vk_layer_settings.txt"\n'
              + run_validated(f"{RHI}/ludus_rhi_render_tests '[synchronization-trial]'",
                              'out/r13a-vulkan-sync-validation.log',
                              expected=('All tests passed', 'R13A control', 'R13A trial'),
                              rejected=('skipped', 'SYNC-HAZARD'))),
    check_validated('native-interop', 'Validate native Vulkan interoperation',
                    f'{RHI}/ludus_rhi_native_interop_consumer', 'out/native-interop-vulkan-validation.log', 'build'),
    check_validated('r11', 'Validate the R11 raster consumer',
                    f'{RHI}/ludus_rhi_r11_consumer', 'out/r11-vulkan-validation.log', 'build'),
    check_validated('r18c', 'Validate the R18c consumer',
                    f'{RHI}/ludus_rhi_r18c_consumer', 'out/r18c-vulkan-validation.log', 'build',
                    expected=('R18c passed true', 'GPU result 20')),
    check_validated('world-data-publication', 'Validate World Data published across frames in flight',
                    f'{PUBLICATION}/ludus_world_data_publication_consumer',
                    'out/world-data-publication-vulkan-validation.log', 'build',
                    expected=('World Data publication passed true', '360 digests compared')),
    check_validated('r9', 'Validate the R9 consumer and BC5 sampling',
                    f'{RHI}/ludus_rhi_r9_consumer', 'out/r18-vulkan-validation.log', 'build',
                    expected=('R18 BC5 enabled true; sampled width 8240', 'R18 BC5 unaligned edges enabled true')),
    Check('raster-consumers', 'Build the installed raster consumers', needs=('sdk-install', 'shader-tools'),
          run=configure_consumer('tests/sdk_consumer/raster', RASTER_SDK)
          + rf"""out/host-tools/venv/bin/cmake --build {RASTER_SDK} --target ludus_sdk_r11_consumer ludus_sdk_r9_consumer ludus_sdk_r18c_consumer ludus_sdk_world_data_publication_consumer --parallel "$CMAKE_BUILD_PARALLEL_LEVEL"
"""),
    check_validated('r11-sdk', 'Validate the installed R11 raster consumer',
                    f'{RASTER_SDK}/ludus_sdk_r11_consumer', 'out/r11-sdk-vulkan-validation.log', 'raster-consumers'),
    check_validated('r18c-sdk', 'Validate the installed R18c consumer',
                    f'{RASTER_SDK}/ludus_sdk_r18c_consumer', 'out/r18c-sdk-vulkan-validation.log', 'raster-consumers',
                    expected=('R18c passed true', 'GPU result 20')),
    check_validated('world-data-publication-sdk', 'Validate installed World Data publication',
                    f'{RASTER_SDK}/ludus_sdk_world_data_publication_consumer',
                    'out/world-data-publication-sdk-vulkan-validation.log', 'raster-consumers',
                    expected=('World Data publication passed true', '360 digests compared')),
    check_validated('r9-sdk', 'Validate the installed R9 consumer and BC5 sampling',
                    f'{RASTER_SDK}/ludus_sdk_r9_consumer', 'out/r18-sdk-vulkan-validation.log', 'raster-consumers',
                    expected=('R18 BC5 enabled true; sampled width 8240', 'R18 BC5 unaligned edges enabled true')),
    check_validated('rhi-ray', 'Validate RHI ray programs',
                    f'{RHI}/ludus_rhi_ray_tests', 'out/ray-vulkan-validation.log', 'build'),
    check_validated('light-transformer', 'Validate the light transformer programs',
                    f'{RENDERER}/ludus_light_transformer_render_tests', 'out/light-transformer-vulkan-validation.log',
                    'build', **ALL_CASES),
    check_validated('point-neighbors', 'Validate the point-neighbor programs',
                    f'{RENDERER}/ludus_point_neighbors_render_tests', 'out/point-neighbors-vulkan-validation.log',
                    'build', **ALL_CASES),
    # RG2/RG3 evidence: SPIR-V runtime generations decode and activate on Vulkan; a skipped GPU case fails here.
    check_validated('render-graph', 'Validate render-graph programs and reject skips',
                    f"{RENDERER}/ludus_renderer_render_tests '[render-graph]'",
                    'out/render-graph-vulkan-validation.log', 'build', **ALL_CASES),
    # The CPU executor and the device run the same packages. The CPU programs are a CTest fixture of these tests.
    Check('render-graph-cpu-parity', 'Compare unchanged render graphs between the CPU executor and Vulkan',
          needs=('build',), env=dict(VALIDATION),
          run=run_validated(rf"{CTEST} --test-dir {BUILD} -V --no-tests=error -R '^ludus_render_graph_cpu_parity_'",
                            'out/render-graph-cpu-parity-vulkan-validation.log', rejected=('SKIPPED',))),
    # Compute ray-tracing C2 evidence: Mesa llvmpipe is a CPU device, which the Vulkan ray profile rejects,
    # so scene compute packages must select raster here, both with and without the ray preference.
    # The hardware ray cases skip on this runner and need a Vulkan GPU; they are not run here.
    check_validated('compute-ray-fallback', 'Select raster for scene compute packages without native rays',
                    f"{RENDERER}/ludus_render_graph_ray_tests '[compute-ray-tracing][selection]' --success",
                    'out/compute-ray-fallback-vulkan-validation.log', 'build',
                    expected=('All tests passed', 'hasNativeRays := false', 'shouldRequestRay := true'),
                    rejected=('skipped', 'hasNativeRays := true')),
    Check('renderer-consumers', 'Build the installed renderer consumers', needs=('sdk-install', 'shader-tools'),
          run=configure_consumer('tests/sdk_consumer/renderer', RENDERER_SDK)
          + rf"""out/host-tools/venv/bin/cmake --build {RENDERER_SDK} --parallel "$CMAKE_BUILD_PARALLEL_LEVEL"
"""),
    *(Check(f'{name.replace("_", "-")}-sdk', f'Run the installed {name.replace("_", " ")} consumer',
            needs=('renderer-consumers',), run=f'{RENDERER_SDK}/ludus_sdk_{name}_consumer\n')
      for name in ('renderer', 'renderer_views', 'renderer_overlays', 'ui_render', 'ui_text',
                   'renderer_materials', 'renderer_lighting', 'renderer_scaling')),
    Check('cooked-foliage-sdk', 'Mount a cooked World with painted foliage in the installed renderer consumer',
          needs=('renderer-consumers',),
          run=rf"""{CTEST} --test-dir {RENDERER_SDK} --output-on-failure --no-tests=error -R '^ludus_sdk_cooked_foliage_consumer$'
"""),
    Check('encoder-sdk', 'Test the installed encoder', needs=('renderer-consumers',),
          run=rf"""{CTEST} --test-dir {RENDERER_SDK} -R '^installed_encoder$' --no-tests=error --output-on-failure
"""),
    Check('environment-sdk', 'Test the installed environment consumer', needs=('renderer-consumers',),
          run=rf"""{CTEST} --test-dir {RENDERER_SDK}/environment --output-on-failure --no-tests=error -R '^ludus_sdk_environment$'
"""),
    Check('hybrid-indirect-diffuse-sdk', 'Test the installed hybrid indirect diffuse consumer', needs=('renderer-consumers',),
          run=rf"""{CTEST} --test-dir {RENDERER_SDK} --output-on-failure --no-tests=error -R '^ludus_sdk_hybrid_indirect_diffuse_consumer$'
"""),
    Check('diffraction-worlds-sdk', 'Test the installed detector graph on the diffraction Worlds',
          needs=('renderer-consumers',), env=dict(VALIDATION),
          run=run_validated(rf"{CTEST} --test-dir {RENDERER_SDK} -V --no-tests=error -R '^ludus_sdk_diffraction_'",
                            'out/diffraction-worlds-sdk-vulkan-validation.log',
                            expected=('Graph against CPU',), rejected=('Skipped',))),
    Check('ray-storage-sdk', 'Test installed ray storage under validation', needs=('renderer-consumers',),
          env=dict(VALIDATION),
          run=rf"""{CTEST} --test-dir {RENDERER_SDK} -V --no-tests=error -R '^ludus_sdk_(ray_storage_|planar_mask$)'
"""),
    Check('patch-seam-sdk', 'Test cooked patch seams from the installed SDK', needs=('renderer-consumers',),
          run=rf"""{CTEST} --test-dir {RENDERER_SDK} --output-on-failure --no-tests=error -R '^ludus_sdk_patch_seam_(geometry|raster)$'
"""),
    check_validated('render-graph-runtime-sdk', 'Validate the installed render-graph runtime consumer',
                    f'{RENDERER_SDK}/ludus_sdk_render_graph_runtime_consumer', 'out/rg3-sdk-vulkan-validation.log',
                    'renderer-consumers'),
    check_validated('render-graph-bilinear-sdk', 'Validate the installed bilinear render-graph consumer',
                    f'{RENDERER_SDK}/ludus_sdk_render_graph_bilinear_consumer',
                    'out/bilinear-sdk-vulkan-validation.log', 'renderer-consumers', expected=('bilinear passed',)),
    # RG4 evidence: pooled and serial-control exports, allocation counts, bytes and CPU p50/p95.
    Check('render-graph-pooling-sdk', 'Validate installed render-graph pooling', needs=('renderer-consumers',),
          env=dict(VALIDATION),
          run='mkdir -p out/rg4-evidence\n'
              + run_validated(f'{RENDERER_SDK}/ludus_sdk_render_graph_pooling_consumer',
                              'out/rg4-evidence/vulkan-validation.log', expected=('pooling passed',))),
    Check('reference-capture-sdk', 'Capture and convert the installed reference image', needs=('renderer-consumers',),
          run=rf"""{RENDERER_SDK}/ludus_sdk_reference_capture out/reference.luhdr
python3 scripts/reference-hdr out/reference.luhdr --pfm out/reference.pfm --manifest out/reference.json
"""),
    Check('reference-scene-sdk', 'Test the installed reference scene', needs=('renderer-consumers',),
          run=rf"""{CTEST} --test-dir {RENDERER_SDK}/reference-scene --output-on-failure
"""),
    Check('character-demo-sdk', 'Capture the installed character demo under validation', needs=('renderer-consumers',),
          env=dict(VALIDATION),
          run=rf"""{CTEST} --test-dir {RENDERER_SDK}/character-demo --output-on-failure --no-tests=error
"""),
    Check('reference-scene-analysis', 'Analyze the reference scene source', needs=('renderer-consumers',),
          run=rf"""out/host-tools/bin/clang-tidy -p {RENDERER_SDK} --warnings-as-errors='*' examples/reference-scene/src/main.cpp
"""),
    Check('reference-scene-format', 'Check the reference scene formatting',
          run=r"""out/host-tools/venv/bin/python - <<'PYFORMAT'
import sys
from pathlib import Path
sys.path.insert(0, 'scripts/python')
from formatting import format_source
path = Path('examples/reference-scene/src/main.cpp')
if format_source(path.read_text(), path, 'out/host-tools/bin/clang-format') != path.read_text():
    sys.exit(f'Format {path}')
PYFORMAT
"""),
    # vulkan-renderer builds only this program; after `build` there is nothing left to do.
    Check('renderer-build', 'Build the renderer test program', needs=('shader-tools',),
          run=CONFIGURE_TESTS + rf"""out/host-tools/venv/bin/cmake --build {BUILD} --target ludus_renderer_render_tests --parallel "$CMAKE_BUILD_PARALLEL_LEVEL"
"""),
    # The complete renderer suite takes 105 to 130 minutes on llvmpipe. It runs last so every
    # shorter check has reported before a stopped batch cancels it.
    # Thanks to the Catch2 authors, "Command line", Test Sharding: equal counts and different
    # indices partition the cases, which run in declaration order by default.
    # https://github.com/catchorg/Catch2/blob/devel/docs/command-line.md#test-sharding
    check_validated('renderer-pixels', 'Validate the renderer programs',
                    f'{RENDERER}/ludus_renderer_render_tests '
                    '--shard-count "${RENDERER_SHARDS:-1}" --shard-index "${RENDERER_SHARD:-0}"',
                    'out/renderer-vulkan-validation.log', 'renderer-build'),
]
