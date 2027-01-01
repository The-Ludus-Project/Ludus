# Shared primary visibility in one Editor preview

This directory holds validation evidence for [#3687](https://github.com/The-Ludus-Project/Ludus/issues/3687) and [PR #4152](https://github.com/The-Ludus-Project/Ludus/pull/4152). The test is external to the shipping Editor. It adds one case to its Qt test executable. It exercises RenderGraphPreview, including scene extraction, named World coverage, the active generation and presentation. It drives the preview programmatically with Qt offscreen on physical Metal. The separate source suite covers other poses, shadow probes, reload, resize and timing.

## Reproduce

Use the Ludus macOS development prerequisites, compiler and Conan toolchain from the repository setup. The test used source revision `b2032132653c79a3c4c53953396096977b867176` and the Development SDK installed from `a9f7d6cc2`. The shared-primary package sources agree between these revisions. Set the paths below to your own SDK, Conan toolchain, slangc and spirv-cross. Use the configured development compiler and the same dependencies as the installed SDK.

Copy `make_oracle.py`, `primary.cpp` and `verify.cmake` from this evidence directory into `out/` in the source worktree. The Python script adapts that revision's mixed-query oracle to accept a center ray from the CPU reference camera, the shared-primary constants and the scene’s mask material. The independent triangle oracle evaluates alpha at the actual hit. Both mask texels have the same RGB. The harness reads the submitted World, the camera, and the shared scene revision. It checks the recorded seed word for every pixel.

```sh
python3 out/make_oracle.py
cmake -S tests/sdk_consumer/renderer -B out/installed -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
  -DLudus_DIR="$SDK/lib/cmake/Ludus" -DLUDUS_SLANG_COMPILER="$SLANGC" \
  -DLUDUS_SPIRV_CROSS="$SPIRV_CROSS" -DLUDUS_WARNINGS_AS_ERRORS=ON
cmake --build out/installed --target ludus_sdk_scene_shader_contract_consumer
ctest --test-dir out/installed -R '^ludus_sdk_scene_shader_contract$'
cmake -S . -B out/native -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" -DLUDUS_BUILD_EDITOR=ON -DLUDUS_BUILD_TESTS=ON \
  -DLUDUS_SLANG_COMPILER="$SLANGC" -DLUDUS_SPIRV_CROSS="$SPIRV_CROSS" \
  -DLUDUS_WARNINGS_AS_ERRORS=ON -DCMAKE_PROJECT_Ludus_INCLUDE="$PWD/out/verify.cmake"
cmake --build out/native --target ludus_editor_tests
LUDUS_PRIMARY_EVIDENCE="$PWD/out" LUDUS_LUSLC="$PWD/out/native/tools/luslc/luslc" \
  LUDUS_TEST_SLANG="$SLANGC" QT_QPA_PLATFORM=offscreen \
  out/native/apps/editor/ludus_editor_tests '[verify-shared-primary]' --durations yes
```

## Inspect the frames

| Ray-only | Hybrid | Ray-only after switch |
| --- | --- | --- |
| ![Original](route-1.png) | ![Hybrid](route-2.png) | ![Return](route-3.png) |

Compare the sphere behind the cutout and the foreground quad. These are single-sample 96 × 64 preview frames. The first and third PNGs are byte-identical. Use [the raw comparison log](primary-metal.log) for numerical acceptance. Each route uses the same four-vertex estimator and scene revision 1. Advancing scene revision changes the random stream even if the camera stays fixed.

The test requires zero mismatches. Hit distance tolerance in metres is 0.0005 times the larger of one and the reference distance. Channel error may be at most the larger of 0.005 and 1% of the reference magnitude with scale floored at one. For the mean, the relative term uses the actual channel magnitude. The CPU uses a float64 scan and analytic intersections, standard CPU BSDF routines, and the independent mixed-query oracle's offset convention. The off-camera mirror and incompatible thin lens use the hybrid package's dedicated records. No denoising, temporal reuse or default change.
