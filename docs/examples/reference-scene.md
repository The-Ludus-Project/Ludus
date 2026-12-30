# Cook and capture staircase2

Convert the locally supplied **Modern Hall / staircase2** scene and render it
through Ludus's L6 reference renderer. Get Modern Hall from the
[reference scene catalog](../development/best-effort-scene-import.md#reference-scene-downloads).
This native installed-SDK sample selects
**CPU-oracle traversal explicitly**. It produces a complete linear HDR capture;
its PNG preview is a separate, documented display conversion.

![Staircase2 captured by Ludus](images/staircase2-reference.png)

Ludus CPU-oracle capture: 512 × 512, 256 samples/pixel, depth four, seed 871.
Preview exposure one; no denoising. Modern Hall by NewSee2l035, CC BY 3.0;
conversion and display changes are described below.

This is a scene-specific offline vertical slice. The private sample bundle
does not itself implement the project workflow. Stage 5 now reuses its converter
inside the installed backend and integrates project-owned assets, saved levels and
the native Editor viewport; see the
[World scene import and saved-document workflow](../architecture/resource-management.md#project-scene-import-and-saved-level-workflow).
The standalone commands below are prototype evidence; they do not provide the
project → scene → import → viewport → save/reopen product workflow.

To explore staircase2 interactively, import it into a default World in the Editor.
Select the imported floor, stairs and any walls you want to collide with, then
choose **Static Collider** and click **Add Component** in **Properties**.
Add a First Person Player with **Add World Preset**, then select it and click
**Explore as Player**. The preset starts from the imported camera.
See [First Person Player controls](../development/editor-workspace.md#explore-from-a-first-person-player)
for controls and spawn placement.

## Material-preserving project imports

New native project imports of this PBRT subset use `pbrt-reference-materials-v2`.
They retain named material identities and assignments, linear reflectance factors,
original texture UVs and texture references, GGX alpha, conductor RGB `eta`/`k`,
coated-diffuse IOR/thickness defaults and smooth dielectric indices. Named material UUIDs derive from the import
namespace and source name; reordering named definitions does not rename those
material assets. Inline definitions retain their source command identity. Per-shape
emission variants reference that source material and keep distinct emission values.
The cooker still combines room geometry with the same source material; it does not
restore every PLY boundary as an editable object.

`ludus-cook cook-materials SOURCE OUTPUT` writes the same new LUSCN v7 profile
without a project. The `cook` command and `Cook` API below remain the frozen
`pbrt-reference-v1` compatibility path, including its historical atlas and captures.
Existing project assets are not silently recooked: explicitly reimport to opt into
changed material identities, grouping, source UVs and one-sided area emission.

Triangle/PLY area-light rectangle proxies preserve PBRT's emitting side: authored vertex normals
orient the geometric normal, including when they oppose the index winding.
Normals use the inverse-transpose of the source transform. Without authored
normals, the source face orientation is retained. A rectangle whose normals cross
hemispheres or are tangent to its plane is rejected without replacing previous
outputs. This preserves emitter count, position, area and radiance; it does not
make the sources two-sided. The current import action appends objects: import
into a fresh World to regenerate corrected transforms for existing imports,
including staircase2's corridor-end window. The frozen compatibility `cook` path
remains unchanged.

The CPU oracle, native-query reference transport and GPU-compute reference support
pure Lambertian diffuse and isotropic rough conductors with complex-IOR Fresnel.
Render-graph `GetMaterial` exposes the type and optical parameters;
`EvaluateStandardBsdf` and `SampleStandardBsdf` evaluate the selected model. Custom
shaders that implement their own metallic/roughness BRDF must explicitly consume
the new model fields to adopt these semantics. Ordinary raster material shaders
continue to use the metallic/roughness approximation in this milestone.

Reference profile 6 also evaluates the wood and tile coatings as a rough dielectric
layer over textured diffuse, with internal reflections and absorption but zero
medium scattering. It uses the retained IOR/thickness and PBRT's default bounded
internal depth, separately from scene bounce depth. See the
[layered reference contract](../architecture/renderer-systems.md#non-scattering-coated-diffuse-reference).
Spectral transport, scattering coating media, smooth/anisotropic typed interfaces,
remapped source roughness and texture footprint filtering remain outside this
profile. The source's
`remaproughness=false` values are stored directly as GGX alpha; the legacy raster
roughness approximation does not replace those parameters. Historical reports
below retain their original capture profile versions.
The [neutral room comparison](#compare-a-neutral-room-with-pbrt-v4) checks a
whole image against an independent renderer. Staircase2 fidelity and the dense
native-query parity gap remain unqualified. Synthetic tests also cover preserved
source parameters and moved-project reopen, independent complex Fresnel
evaluation and matched CPU/GPU raw radiance.

## Compare a neutral room with pbrt-v4

Run this manually from the repository root after [building the installed
example](#prepare-the-sdk-and-tools) and the engine's `ludus_cook` target.
Use the same Development preset for both. The commands below use macOS.
On Linux change `preset` to `linux-clang-development`. Build the pinned
[pbrt-v4](https://github.com/mmp/pbrt-v4/tree/b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f)
CPU renderer once, with its submodules. CMake also fetches missing dependencies
for OpenEXR. Keep the external build and captures out of CI.

```bash
preset=macos-clang-development
cmake --build --preset "$preset" --target ludus_cook
git init out/pbrt
git -C out/pbrt fetch --depth 1 https://github.com/mmp/pbrt-v4.git b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f
git -C out/pbrt checkout --detach FETCH_HEAD
git -C out/pbrt submodule update --init --recursive --depth 1
cmake -G Ninja -S out/pbrt -B out/pbrt-build -DCMAKE_BUILD_TYPE=Release
cmake --build out/pbrt-build --target pbrt
python3 examples/reference-scene/tests/compare_pbrt.py \
  --cook "out/build/$preset/modules/content/scene_cook/ludus-cook" \
  --binary "examples/reference-scene/out/build/$preset/reference_scene" \
  --pbrt out/pbrt-build/pbrt --output out/room-comparison.json
```

The driver uses `examples/reference-scene/tests/room.pbrt` for both renders.
It calls `ludus-cook cook-materials SOURCE COOKED` once. The staircase importer
requires a license and a wallpaper declaration, so the driver supplies the
repository license and an unused synthetic `Wallpaper.tga` from the scene pipeline
golden fixture. No surface samples it. For each depth (1 and 4) and each seed
(871 through 902 inclusive) it runs the equivalent of

```bash
reference_scene COOKED OUTPUT 24 512 cpu "$depth" "$seed"
pbrt --quiet --seed "$seed" --spp 512 --outfile OUTPUT/pbrt.pfm render.pbrt
```

Only the statistical report survives the temporary directory. It includes
the input and binary hashes, region means, standard errors, largest absolute
and standardized differences, and failure counts. A failed comparison exits
nonzero after writing the report.

### Match the conventions

- The 24 × 24 pinhole looks along +Z from (0, 0, −3). The first camera
  transform axis points along −X to match Ludus's right-handed view. A
  53.130102354° field of view frames the open front of the two-unit cube.
  Pixel (0, 0) is top left. Reverse PFM row order once, without a horizontal
  flip, resampling or image registration.
- The left wall is diffuse (0.35), the right wall a conductor (η = 0.5,
  k = 2, isotropic GGX α = 0.3, roughness remapping disabled). Other walls
  are diffuse (0.6). All channels are equal so pbrt's spectral products
  represent the same neutral reflectances as RGB transport. This check
  does not extend to saturated colors.
- A black, nonreflecting 0.9 × 0.9 panel at y = 0.98 emits RGB (8, 8, 8)
  toward −Y only. Winding and vertex normals agree. Use the default pbrt
  RGB film sensor, unit shutter interval and ISO 100. Its illuminant
  normalization and sensor integration leave neutral emission in the same
  linear units. There is no fitted exposure, environment or other light.
- Use pbrt's `path` integrator with `maxdepth` equal to RT1's scattering
  limit. Both count emission after the last permitted scatter. Depth 1
  includes visible emission and direct lighting. Depth 4 also includes
  indirect paths. The light proposals, roulette and random streams differ.
  Use `Sampler "independent"` and `PixelFilter "box"` (default half-pixel
  radii) to match RT1's uniformly jittered pixel footprint. Compare float
  LUHDR RGB with `Film "rgb" "bool savefp16" false` PFM before display
  conversion, without denoising, clamping negative RGB estimates or reuse.

### Interpret the errors

Each renderer produces 32 independent 512-sample estimates per pixel.
For each channel, compute the unbiased variance of these estimates separately
for each renderer. The variance of the difference of means is
`V = s²_RT1 / 32 + s²_pbrt / 32`. Compare the absolute difference with
`6 × sqrt(V)`. Zero variance requires exact agreement. Six standard errors
allow for thousands of simultaneous comparisons and finite variance estimates.
Rare paths may still be undersampled.

Test all pixels and the means of six disjoint regions (back, floor, ceiling,
diffuse side, conductor side and lamp). Assign mixed pixels by the surface
under their centre, with diagonal ties going to the floor or ceiling.
For N independently sampled pixels, use `sqrt(sum(V)) / N` as the standard
error of each region and whole-image channel. Also require each whole-image
channel mean to agree within 1% of pbrt's mean. This extra bound catches
noisy but materially different images.

### Neutral room results

Both depths passed on arm64 macOS 26.6 with RT1 profile 8 (Development SDK,
Clang 23.1.3, engine revision `9b0e16f54`) and the pinned pbrt-v4 Release
build (Apple Clang 21). Both depths used scene fingerprint
`9dc972e9b36fd20e2373b84cb32bb152`. Each renderer contributed 16,384
samples per pixel per depth. All 3,456 pixel-channel checks and 36
region-channel checks passed.

RT1's three channel means coincide on this neutral scene. The pbrt columns
give separate linear R, G and B means. The last column gives the largest
absolute difference in standard errors across channels.

| Depth | Region | RT1 | pbrt R | pbrt G | pbrt B | Max SE |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 1 | Whole | 0.377826 | 0.377540 | 0.377590 | 0.377733 | 1.02 |
| 1 | Back | 0.186290 | 0.186134 | 0.186144 | 0.186204 | 1.94 |
| 1 | Floor | 0.212339 | 0.212351 | 0.212355 | 0.212405 | 0.65 |
| 1 | Ceiling | 0.318321 | 0.317268 | 0.317377 | 0.318823 | 0.70 |
| 1 | Diffuse side | 0.107556 | 0.107554 | 0.107563 | 0.107537 | 0.26 |
| 1 | Conductor side | 0.133560 | 0.133483 | 0.133455 | 0.133532 | 0.75 |
| 1 | Lamp | 7.869245 | 7.867064 | 7.868380 | 7.862506 | 0.67 |
| 4 | Whole | 0.470777 | 0.470492 | 0.470531 | 0.470729 | 0.99 |
| 4 | Back | 0.286424 | 0.286108 | 0.286125 | 0.286229 | 1.97 |
| 4 | Floor | 0.309654 | 0.309671 | 0.309653 | 0.309804 | 0.63 |
| 4 | Ceiling | 0.406429 | 0.405425 | 0.405538 | 0.407050 | 0.67 |
| 4 | Diffuse side | 0.165377 | 0.165456 | 0.165475 | 0.165410 | 0.82 |
| 4 | Conductor side | 0.263890 | 0.263913 | 0.263818 | 0.264009 | 0.43 |
| 4 | Lamp | 7.870987 | 7.868816 | 7.870133 | 7.864256 | 0.67 |

The largest whole-image relative errors were 0.076% at depth 1 and
0.061% at depth 4, both in red. Three pixels explain the extremes.

- **(10, 5), blue** had the largest absolute difference at each depth,
  0.119923 (3.14 standard errors) and 0.117394 (3.12). The pixel centre
  sees the ceiling but the footprint crosses the lamp edge. Jitter mixes
  bright emission with a dark surface here and in the ceiling mean.
- **(9, 4), blue** had the largest standardized difference at depth 1.
  RT1 returned exactly 8 and pbrt averaged 8.095008 (3.65 standard errors).
  The pixel sees the lamp throughout. Sampled wavelengths introduce noise
  even for direct views of a neutral emitter. Reusing seeds across depths
  reproduces that same difference at depth 4.
- **(5, 3), red** had the largest standardized difference at depth 4,
  0.118595 versus 0.113664 (4.00 standard errors). This ceiling pixel
  receives only indirect light. Green differs by 3.98 standard errors at
  the same pixel, consistent with variation in the shared bounce paths.

No discrepancy exceeded the declared bounds. This qualifies the neutral
room at these depths only. It leaves the CPU/GPU parity checks independent.

## Try clear glass in the World viewport and SDK

Import Modern Hall into a new World from `scene-v4.pbrt` so the balustrade
retains its typed dielectric. The PBRT source also binds an absorbing green
medium to the glass. The best-effort import reports that medium as omitted.
Use the engine Default graph and **Final** output.
Turn on **Glass refraction (trial)** in the viewport display controls to try a
one-centimetre thickness. This trial setting is local to the viewport session.
If the view reports a profile mismatch, turn the trial off to restore the graph's
opaque material behavior. See the [trial's pass and resource contract](../architecture/renderer-systems.md#clear-glass-raster-trial).

The optional native Editor acceptance case imports, saves and renders one World
at a fixed 720p extent, then exports its cooked scene and a manifest with both
file digests. Run it with a native Development Editor test build and a local
copy of the source assets:

```bash
LUDUS_STAIRCASE2_SOURCE="$PWD/references/resources/scenes/staircase2/scene-v4.pbrt" \
LUDUS_STAIRCASE2_CLEAR_GLASS_EXPORT="$PWD/out/staircase2-clear-glass" \
  out/build/linux-clang-development/apps/editor/ludus_editor_tests '[.staircase2-clear-glass]'
```

Use an HDR-capable Vulkan or Metal adapter. The installed renderer must contain
the glass shaders. If the Default graph draws the baseline and then rejects
glass, check the SDK build first. Minimal builds and older Linux archives omit
the pass. Compiling the example's graph alone cannot add it.

For a local Linux SDK, after the [native setup](../development/building.md),
run these commands at the repository root. On macOS use
`macos-clang-development` and omit the validator argument.

```bash
./scripts/shader-probe bootstrap
./scripts/bootstrap-spirv-cross
preset=linux-clang-development
out/host-tools/venv/bin/cmake --preset "$preset" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross" \
  -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val"
./scripts/install-sdk "$preset"
```

Set the [consumer environment](#prepare-the-sdk-and-tools) for the installed
SDK. From `examples/reference-scene`, select the matching preset and build the
opt-in target. The test installs the package in a temporary directory, runs the
overlap fixture and checks the transmitted edge and attachment bytes.

```bash
cmake --fresh --preset "$preset" -DLUDUS_SCENE_CLEAR_GLASS_TRIAL=ON
cmake --build --preset "$preset" --target clear_glass_scene
ctest --preset "$preset" -R '^scene_clear_glass_overlap$' -V
cmake --install "out/build/$preset" --prefix "$PWD/out/glass-package"
```

Use a fresh package directory for each capture. Copy the Editor-exported `scene.luscn`
beside the executable and packaged `default.lurgrt`, then launch
`./clear_glass_scene` from that directory on Metal or Vulkan. The app renders the
saved World camera twice at 640 × 360, saves `baseline.rgba` and `glass.rgba`
(RGBA8 bytes after the authored graph's tone mapping) and logs median GPU frame
time when timestamps are available plus the pre-glass attachment bytes. The
paired pane test `[clear-glass]` disables tone mapping and compares the linear
pixels separately from those display captures. To measure the same overlapping panes
from the packaged executable, run `./clear_glass_scene --overlap-pane` in a
separate copy of the package. This uses the pane test's oblique view and needs
only the packaged graph. Both modes write `measurements.json` alongside the
images, including in Release builds with informational logging disabled.
Each configuration runs three warm frames. A median requires eleven timed
frames. A `null` median means the sample is incomplete. Subtract the baseline
from the trial for GPU nanoseconds and logical attachment bytes. The
`hasPassTimestamps` flag records whether the first warm frame admitted
per-pass queries. Frame timing uses a separate probe.

### Check the packaged overlap

The fixture views two 0.45 m panes at 60° against a green step. The back pane
covers only part of the front one. The opaque baseline hides the step. With
glass enabled the first bright column is 283, about 0.10 pixels from the
single-slab prediction of 283.10. Both draws sample the same pre-glass image,
so the rear pane contributes no further displacement. The
[linear reference comparison](../architecture/renderer-systems.md#clear-glass-raster-trial)
shows why that matters.

| Opaque baseline | Glass trial |
| --- | --- |
| ![Opaque red pane hides the backplate](images/clear-glass-baseline.png) | ![Green backplate edge shifted left of centre](images/clear-glass-trial.png) |

The Linux Development SDK built from `fadbb3364` with offline shaders ran on
Intel UHD Graphics 620 Vulkan at 640 × 360. The captures above come from the
standalone run. The machine was also compiling code during both runs.

| Run | Opaque median | Glass median | Difference | Added attachment bytes |
| --- | ---: | ---: | ---: | ---: |
| Temporary CTest install | 25.106 ms | 28.506 ms | +3.400 ms | 2,764,800 |
| Standalone install | 25.197 ms | 27.694 ms | +2.497 ms | 2,764,800 |

Keep the trial opt-in. The [physical Metal run](https://github.com/The-Ludus-Project/Ludus/issues/4668)
and an authored tolerance for overlap and offscreen fallback remain open.

## Prepare the SDK and tools

Use the [supported native toolchain and SDK workflow](../development/building.md)
and [shader tool bootstrap](../development/tools/shader-probe.md). Install a
Development SDK with the L6 renderer, then set these host inputs:

```bash
export LUDUS_SDK_PREFIX="$PWD/out/install/linux-clang-development"
export LUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"
export LUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val"
export LUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
```

The sample's selectable configure/build/test profiles are
`linux-clang-{debug,development,release}` and
`macos-clang-{debug,development,release}`. Select the profile matching your SDK.
On macOS, provide `LUDUS_OSX_SYSROOT` and `LUDUS_LIBCXX_INCLUDE` from the prepared
host tools and put its Clang 23, CMake and Ninja on `PATH`. For unbundled local
SDK installs, supply the matching Conan generator directory through an ignored
`CMakeUserPresets.json` extending the selected profile's `CMAKE_PREFIX_PATH`.
Machine paths belong in that local file, never in shared presets. Configuring
reports missing dependencies/tools and does not download or repair them.

From `examples/reference-scene`:

```bash
cmake --list-presets=configure
cmake --list-presets=build
cmake --list-presets=test
cmake --preset linux-clang-development
cmake --build --preset linux-clang-development
ctest --preset linux-clang-development
```

The tests use synthetic geometry; the third-party scene is not required for CI.
They check bounded source encodings, geometry/UV preservation, a complete
reference capture and malformed-bundle rejection. Complete-scene acceptance also
submits 128 independently encoded objects using every admitted mesh/material,
including 127 offscreen objects and a visible tail emitter. It compares optimized
raster pixels with source-order submission, checks all source identities and
triangle counts, checks an unlit object-ID pass, and finishes the capture after
public resource owners detach.
The acceptance driver's negative tests reject missing geometry, bad identities,
changed pixels, incomplete samples and stale/mismatched provenance. Enable
`LUDUS_SCENE_SANITIZERS=ON` to instrument the consumer with ASan/UBSan; its SDK
libraries must separately be built with sanitizers for full engine coverage.

## Convert and render

From the repository root, with the licensed local reference scene present:

```bash
out/build/linux-clang-development/modules/content/scene_cook/ludus-cook cook \
  references/resources/scenes/staircase2 out/staircase2
examples/reference-scene/out/build/linux-clang-development/reference_scene \
  out/staircase2 out/staircase2 256 64
python3 scripts/reference-hdr out/staircase2/capture.luhdr \
  --pfm out/staircase2/capture.pfm --manifest out/staircase2/capture.json
```

The PFM can be viewed with any HDR viewer; the retired `tools/scene_cooker/preview.py`
PNG tone-mapper has been removed with the Python scene tooling.

The last two required arguments are square pixel extent (1–1024) and samples per
pixel (1–4096). Append `cpu DEPTH SEED` or `gpu-compute DEPTH SEED` to set
the scattering limit (1–64) and unsigned 64-bit seed together. Omitting the
mode selects the CPU oracle. Defaults are four scatters, roulette from depth three,
seed 871, the authored 70-degree camera and the authored area emitters with a
black environment. A capture has a 30-minute deadline and requires zero invalid
contributions before publication. It can take minutes on the CPU. Use `64 8`
for a quick framing check before increasing quality.

GPU compute [splits large samples into row bands](../architecture/renderer-systems.md#gpu-compute-reference).
The extent argument allows 1024, but the sample's 128 MiB CPU budget also has
to hold the full image and its upload scratch. At 1024² those alone need at
least 76 MiB and 96 MiB respectively. If capture creation fails at step 9,
reduce the extent. For Staircase2, `512 2 gpu-compute 8 871` exercises two bands
per sample within the budget.

The output directory must already exist. The cooker creates it; a different
capture destination needs explicit creation. Failed captures preserve the
previous `capture.luhdr`. Exit steps distinguish usage (1), numeric arguments
(2), bundle acquisition (3), device creation (4), renderer setup (5), reference
setup (6), program readiness (7), bundle admission (8), capture creation (9),
completion/deadline (10), contribution validation (11), output allocation (12),
HDR encoding (13), and publication (14).
Acceptance raster setup, accounting, draw, completion or readback failure is step
15. An optional fifth argument, `acceptance`, adds raster/submission evidence to
the CPU capture; `native` requires native ray queries and never falls back;
`gpu-compute` runs the GPU-compute reference with the cooked `renderer_reference`
and `renderer_reference_reduce` kernels and requires compute storage. A bundle
with an [absorbing medium](#absorbing-medium-capture) in a mode that cannot carry
it is step 18. For the [regression report](#reproduce-an-rt1-regression),
step 19 means the neutral room could not be cooked. Check its sources and
output permissions. Step 20 means the sample could not collect complete
prefixes. Check the capture log, output space and 131,072-record limit.

`manifest.json` records every consulted source file's SHA-256, the bundle hash,
source and cooked geometry counts, camera, attribution and approximations.
`LICENSE.txt` accompanies the converted assets. `scene.luscn` is an explicit
little-endian versioned sample format with bounded counts and finite binary32
fields; it is not a stable shipping asset format. The capture consumer admits
six meshes, eight materials, three textures and up to 128 scene items within a
64 MiB bundle. It rejects unsupported versions, truncation, trailing data,
nonfinite fields and invalid geometry references.

The PFM and LUHDR retain linear radiance. The PNG uses exposure multiplied into
radiance, `x / (1 + x)` compression, then sRGB encoding. It applies no denoising;
finite-sample noise is expected. Never compare that preview against a different
renderer without matching transport, materials, exposure and display transform.

## Replay a saved World after cancellation

The [REF3 check](https://github.com/The-Ludus-Project/Ludus/issues/3840)
compares two ways of reaching the same committed image. The Editor imports
`tests/scenes/materials/adjoint-scattering.pbrt` once and saves the World.
A second import would assign new asset IDs and could reorder the materials.
Each run reopens that World, exports its cooked scene and captures the same
scene and camera. The installed `reference_scene` consumer reads that export. Its `cpu-trial` and
`gpu-compute-trial` modes preserve the World's source IDs, linear surface
maps, tangents and sampler through the authored material recipes. The fixture
uses emissive geometry and a black environment. These modes do not import
arbitrary World lighting or reproduce interactive viewport presentation.

Build the native Editor tests and [install the SDK](#prepare-the-sdk-and-tools).
Copy the Development SDK with its bundled dependencies to a new prefix and
set `LUDUS_SDK_PREFIX` to that copy. With the macOS host and shader variables
above, run these commands from the repository root. Start with an empty sample
build directory and use a fresh output directory for each attempt.

```bash
(
  cd examples/reference-scene
  cmake --preset macos-clang-development
  cmake --build --preset macos-clang-development
  ctest --preset macos-clang-development --output-on-failure
)
python3 -O -m unittest discover -s tests/sdk_consumer/capture_reliability
python3 tests/sdk_consumer/capture_reliability/verify.py \
  --editor-tests out/build/macos-clang-development/apps/editor/ludus_editor_tests \
  --sdk-capture examples/reference-scene/out/build/macos-clang-development/reference_scene \
  --output out/ref3
```

Each traversal runs in a separate process at 256² and 640² with the Quick
inspection target of 16 samples per pixel, jittered primary rays, seed 871,
depth four and roulette from depth three. The SDK releases a pending job,
rejects its old handle after reuse, resets a one-pixel white-environment
capture to the exported scene and extends one committed sample to 16.
A 2048² replacement must exceed the sample's 128 MiB CPU budget and leave
the completed capture readable. Before its CPU run the Editor requests GPU
compute with no device, checks the suggested CPU recovery and verifies that
no job started. This simulates unavailable compute on a capable host.
The Editor saves LUHDR and PNG, stops another capture in progress and
checks both files after a rejected export and a
replacement World. Native queries cannot transport the replacement's absorbing
medium. The test checks the suggested repair and runs the chosen CPU or GPU
compute traversal.

Trial failure exits at step 19. Use at least two samples. Reduce the extent
if the two revisions together exceed the budget. For missing compute
storage, select the CPU explicitly or use an adapter that admits compute.
A CPU run cannot establish GPU coverage.

Inspect `report.json` alongside the scene, process logs and LUHDR files.
Every pixel must have the target count. Within a traversal, raw RGB and
counts must match byte for byte across consumers. Revision 1 in the Editor
corresponds to revision 2 after the SDK reset. Between CPU and GPU the
maximum absolute channel difference is bounded by one draw of the heaviest
adjoint branch (2.25 / 16) plus 0.002 for rounding. This checks the whole
image and complements the [material tests](../architecture/renderer-systems.md#adjoint-scattering-conventions).
The driver uses macOS `/usr/bin/time -l` for peak process RSS. Wall time
includes startup, setup, cancellation, recovery, export and shutdown. Host
service and advance maxima include polling. Both processes measure the named
transport pass on the device clock. Cancellation times measure the release
call, leaving submitted work with the RHI until completion.

### Metal capture results

On 2026-12-20 UTC, revision `a795ab473` ran on an eight-core Apple M5 GPU
using Metal on macOS 26.6 (25G72), Clang 23.1.3 Development. The
[measurement report](../assets/renderer/reference-capture-metal.json)
records the executable and scene hashes, LUHDR headers, raw pixel record
hashes and timings. All four exports of the World had the same cooked bytes.
The captures used RT1 profile 8, single scattering and UniformArea sampling.
The Editor allowed 5 GiB of CPU and 3 GiB of compute storage. The sample
allowed 128 MiB each. RSS covers the whole process.

Each row measures one process after the shared World import. The Editor
yields after each GPU advance to collect timestamps. Its normal service loop
can advance again within the same time budget. The host column shows the
longest tracing service call in the Editor or advance call in the SDK.

| Side | Consumer | Traversal | Wall s | Peak RSS MiB | Host ms | Dispatches | Max GPU ms | Cancel ms |
| ---: | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 256 | Editor | CPU | 0.803 | 113.8 | 0.150 | 0 | — | 0.621 |
| 256 | SDK | CPU | 0.502 | 39.4 | 0.093 | 0 | — | 0.013 |
| 256 | Editor | Compute | 0.388 | 150.2 | 1.161 | 16 | 2.251 | 0.890 |
| 256 | SDK | Compute | 0.205 | 65.5 | 0.234 | 16 | 2.246 | 0.012 |
| 640 | Editor | CPU | 1.825 | 166.8 | 0.159 | 0 | — | 0.640 |
| 640 | SDK | CPU | 1.519 | 69.5 | 0.219 | 0 | — | 0.005 |
| 640 | Editor | Compute | 0.507 | 271.5 | 0.646 | 32 | 5.104 | 0.778 |
| 640 | SDK | Compute | 0.270 | 158.6 | 0.233 | 32 | 2.944 | 0.012 |

The Editor and SDK matched byte for byte on all raw means and counts within
each traversal. Every pixel had 16 samples and there were no invalid
contributions. CPU and compute matched exactly at 256². At 640² two of
409,600 pixels differed. At (157, 318) green was 0.3125 on CPU and 0.25 on
compute. At (142, 545) blue had the same difference. The maximum error
of 0.0625 was below the 0.142625 limit.

All 96 automatic transport dispatches met the
[250 ms target](../architecture/renderer-systems.md#gpu-compute-reference)
from [#3256](https://github.com/The-Ludus-Project/Ludus/issues/3256).
Each GPU cancellation had one frame outstanding. CPU cancellation followed
partial progress. No stale handle advanced or replaced an export. The SDK
also rejected a fresh 1024² compute request at step 9, recommended reducing
the extent and preserved the last LUHDR file. The absorbing-medium recovery
passed on CPU and compute after native traversal refused it.

These timings cover headless capture. The Editor's
[display refresh](../architecture/render-graph-frame-capture.md#rt1-display-refresh)
has a separate check. The skin slab measurements on
[Metal](../architecture/renderer-systems.md#metal-finite-slab-validation) and
[Vulkan](../architecture/renderer-systems.md#vulkan-finite-slab-validation)
cover a separate fixture. Physical Vulkan, D3D12 and WebGPU replay of this scene
and its timestamps remain untested.
The [GPU ledger](../development/gpu-coverage-ledger.md#ledger) tracks those
pairs under [#3855](https://github.com/The-Ludus-Project/Ludus/issues/3855).

## Conversion profile and limitations

The referenced PBRT scene has 19 room PLY meshes, four planar mesh lights, four
inline rectangle lights and five disk lights. Only referenced files are cooked.
The room surfaces are grouped into four meshes: diffuse, wood, floor tiles and
conductors. Shared quad and disk meshes make six renderer meshes and 17 scene
items. Three retained RGBA8 textures and four emitter colors fit eight materials.
Wallpaper triangles are clipped at repeated UV boundaries before atlas mapping,
so repetition survives interpolation. Wood and tile textures retain repeat UVs.

The local source contains 32,967 triangles after quad triangulation, including
2,432 zero-area room triangles. These contribute no surface area and are counted
and discarded. The resulting profile stores 28,561 triangles and renders 28,831
triangles after instancing the lights. Geometry is not decimated. Planar light
grids become equivalent rectangles; disks use 64 segments.

The converter rejects source directives, parameters and material/texture
profiles it cannot represent. It is deliberately restricted to this source's
PBRT subset, bounded binary little-endian PLY triangle/convex-quad meshes,
uncompressed opaque true-color TGA textures, rigid perspective camera and
identity room transforms. It is not a general PBRT importer.

Material approximations are explicit:

- PBRT coated diffuse becomes L6's RGB GGX/Lambert model, without coating layer
  multiple scattering. Direct GGX alpha is converted to perceptual roughness.
- Conductor eta/k becomes normal-incidence RGB F0 with Schlick angular behavior.
- Diffuse surfaces use the renderer's fixed dielectric F0 of 0.04.
- Textures use one retained mip with bilinear sampling, rather than PBRT's
  trilinear footprint filtering.
- The supplied PBRT material named `Glass` is a **conductor**, so this conversion
  does not introduce glass transmission. The included Tungsten preview can
  therefore differ substantially from the declared PBRT scene.
- L6 surface emission is two-sided; PBRT diffuse area lights default to one-sided.
- Source integrator, sampling and film choices are replaced by the explicit L6
  capture profile above.

## Reproduce an RT1 regression

Build the sample against the installed Development SDK above. From the repository
root, run the following command, substituting your preset for the Linux one.
The sample uses the installed SceneCook library to cook the checked-in neutral
room. The routine run needs Python 3.10 or later and the sample's usual
raster device. It needs no downloaded scene or external renderer.

```bash
python3 examples/reference-scene/tests/regression.py \
  --binary examples/reference-scene/out/build/linux-clang-development/reference_scene \
  --output out/rt1
```

The installed consumer's `scene_rt1_regression` CTest runs the same CPU controls.
[Fixture list v1](../../examples/reference-scene/tests/rt1_fixtures.py) pins the
bundle SHA-256 values. All use seed 871, uniform area sampling, profile 8
and roulette depth 3. The last column gives absolute and relative tolerances
for paired raw RGB vector lengths, using the larger of the two lengths as scale.

| Fixture | Square extent | Samples per pixel | Depth | Required observation | Absolute / relative |
| --- | ---: | ---: | ---: | --- | --- |
| Emitter | 8 | 2 | 1 | Every channel 0.5, entirely primary emission | 0 / 0 |
| Clear receiver | 4 | 8 | 1 | Positive direct light at every pixel, no other contribution | 0.00001 / 0.00001 |
| Blocked receiver | 4 | 8 | 1 | Same camera and lamp with an opaque blocker across every visibility segment, black throughout | 0 / 0 |
| Neutral room | 12 | 8 | 4 | Visible lamp, direct and indirect light | 0.002 / 0.0001 |
| Optional Staircase2 | 64 | 32 | 4 | Complete prepared scene and native traversal parity | 0.002 / 0.0001 |

Append any of the following to the same command. Each requested check must
succeed for publication. An unrequested path is marked `not_requested`.
Use a separate output directory per scope to keep separate accepted reports.

- `--gpu` pairs each routine CPU capture with GPU compute on the same device
  and sample addresses. Both implementations can share a model error.
- `--staircase2 out/staircase2` uses the [prepared scene](#full-prepared-scene-renderer-acceptance)
  and requires native ray queries. This compares two traversals with CPU
  shading. See the [recorded runs before and after the traversal repair](#recorded-acceptance-and-remaining-gap).
- `--pbrt out/pbrt-build/pbrt` runs the [independent room comparison](#compare-a-neutral-room-with-pbrt-v4)
  with the pinned external build, retaining LUHDR and PFM files by depth and
  seed. Its total RGB intervals are the signed RT1 minus pbrt difference
  plus or minus six estimated standard errors. The whole-image 1% limit
  still applies. Independent sampling gives no paired failing sample.

Start with `latest.json`. Its `attempt` names a directory containing
`report.json` and each fixture's raw evidence. A failed attempt exits nonzero
and leaves `accepted.json` and all earlier directories intact. For a pair,
inspect `parity.components` for emission, direct, indirect and total errors.
Each component must pass at every final pixel. On failure,
`first_failing_prefix` identifies the earliest out-of-tolerance running mean
in sample then top-left pixel order. Coordinates and sample indices start at
zero. This locates an observable difference, which can follow the first
differing ray or bounce. Repeat with the recorded binary and input hashes,
device, settings and flags. Compare the raw values before any display transform.

The driver uses `report-cpu`, `report-gpu-compute`, `report-acceptance` and
`report-native` to advance only the sample target on one frozen capture.
Ordinary modes keep their usual readback schedule. Each traversal directory
holds `capture.log`, `capture.luhdr`, device and revision text and
`prefixes.bin`. This sample-private file begins with `RT1AOV01` and four
little-endian uint32 values for backend, raw driver version, software status
known and software adapter. Each prefix contains one row-major record per
pixel, a uint32 count then four float32 RGB means in the order above.
The report uses the OS build for Metal and marks unknown driver versions
unavailable. See the [GPU ledger](../development/gpu-coverage-ledger.md#ledger)
for physical coverage.

### Recorded REF2 run

The installed Development SDK at `aef23976833a` with the v1 consumer on
physical Apple M5, Metal 25G72, macOS 26.6 (2026-12-19) took 7.13 seconds
for the four CPU controls and 19.15 seconds including paired GPU compute.
These are single wall-clock observations including startup, cooking and
reporting. All eight routine LUHDR files matched ordinary captures byte for
byte. The maximum RGB vector differences were as follows.

| Pair | Emission | Direct | Indirect | Total |
| --- | ---: | ---: | ---: | ---: |
| Emitter and blocked receiver | 0 | 0 | 0 | 0 |
| Clear receiver | 0 | 2.581e-8 | 0 | 2.581e-8 |
| Neutral room | 0 | 5.678e-7 | 8.775e-7 | 8.517e-7 |

Before the traversal repair, the dense native run **failed**. At sample index 1
and pixel (28, 8), direct RGB averaged (0.241897, 0.164139, 0.055561) on CPU and (0.347315, 0.347315,
0.347315) with native queries. At 32 samples, emission matched, five direct
and six indirect pixels exceeded tolerance, and eleven total pixels failed
(maximum 0.052118, RMS 0.001196). The original acceptance command produced
byte-identical CPU and native LUHDR files to their respective report runs.
The frozen scene fingerprint was `491d86d4a067c46ccaea37f6b6cee2ac`.

After the [traversal repair](#recorded-acceptance-and-remaining-gap), the same
command on SDK `6a3cba676dd4` and the same adapter passed all four dense
components at the original tolerances. The maximum RGB vector errors were
0 for emission, 0.000017202 for direct, 0.000270562 for indirect and
0.000270602 for total. Both dense LUHDR files again matched the original
acceptance driver byte for byte. The four CPU controls took 2.18 seconds.
A separate run with `--gpu` took 6.93 seconds and reproduced the table above.

## Full prepared-scene renderer acceptance

Use the same cooked bundle and installed sample; this check adds no importer or
new scene format. From the repository root:

```bash
python3 examples/reference-scene/tests/acceptance.py \
  --binary examples/reference-scene/out/build/linux-clang-development/reference_scene \
  --bundle out/staircase2 --output out/staircase2-acceptance \
  --extent 32 --samples 8
```

Add `--native` only on a device exposing the optional native query profile. It
requires a second full capture and compares its raw RGB radiance with the CPU
oracle under identical camera, seed, sample, depth and scene-fingerprint settings.
Unsupported native traversal fails visibly. Configure
`LUDUS_SCENE_NATIVE_ACCEPTANCE=ON` to require the synthetic native parity test in
CTest; the default CPU-oracle tests run on native CI without assuming ray-capable
hardware.

Acceptance verifies all decoded textures, materials, meshes, vertices, stored
triangles and instanced triangles against an independent serialized-bundle walk.
The source-order raster path disables visibility/LOD/batching and must report
every object identity in order. The optimized path must account for each object
as visible or culled, emit unique valid identities, and match its raster bytes
within one RGBA8 code value. Both paths use the same camera, depth and material
profile. These linear, clamped RGBA8 raster images are structural comparisons;
they are not compared against indirect path-traced radiance. An additional unlit
snapshot encodes a distinct RGB identity for every source object, using the same
geometry, transforms and depth. Its source-order and optimized images must also
agree, every nonbackground pixel must name a submitted visible object, and the
visible-object accounting must match the lit views. This checks dark surfaces
without relying on lighting to reveal a missing wall. Both raster and
reference captures must observe nonblack surface radiance, so an empty or wrongly
framed scene cannot pass solely through matching black images.

Every reference pixel must have exactly the requested sample count and zero
invalid contributions before publication. CPU/native parity permits RGB-vector
error at most `0.002 + 0.0001 * max(length(cpu), length(native))` per pixel; the
report preserves maximum and RMS errors. This is a declared correctness tolerance
for the admitted profile, not convergence to the source renderer or an FPS claim.

`acceptance.json` records the selected backend and exposed adapter name, host,
binary and bundle SHA-256, complete
resource/triangle/submission counts, sample settings, artifact hashes and native
parity disposition. If a cooker `manifest.json` exists, its bundle hash and cooked
counts must agree; its source-file hashes, attribution and approximations are
retained in the acceptance report. Each attempt runs in a fresh directory, and
validation failure preserves the previous accepted report and retains the
isolated `attempt-*/` artifacts with a `failure.txt` diagnostic. `acceptance.json` is
published last; consumers must verify its artifact hashes rather than assume the
output files form an atomic filesystem transaction. The retained files are
`cpu/` (and optional `native/`) `capture.luhdr`, `raster-reference.rgba`,
`raster-optimized.rgba`, `adapter-name.txt` and versioned `scene-acceptance.bin`.
The object-ID pass adds `identity-reference.rgba`, `identity-optimized.rgba` and
`identity-acceptance.bin`. `run.json` retains each path's verified observations;
a failed native comparison additionally retains `native-parity.json` with failing
pixel count, maximum/RMS error and the largest error locations.
An empty adapter name is recorded as unavailable, not inferred from the backend.

This stage accepts **all prepared geometry under the explicitly approximated RGB
reflection profile**. It does not establish source-PBRT material fidelity,
general scene-format support, browser traversal, animated geometry, real-time
transport or physical-GPU performance qualification. Unsupported source features
remain converter errors; unsupported prepared material/geometry remains renderer
admission failure. No fixture is simplified merely to turn an acceptance failure
into a pass.

### Recorded acceptance and remaining gap

To investigate an outlier, follow the [RT1 traversal comparison](../architecture/reference-renderer.md#diagnose-traversal-disagreement)
tracked in [#3838](https://github.com/The-Ludus-Project/Ludus/issues/3838).
For the two cases below, run the [acceptance command](#full-prepared-scene-renderer-acceptance)
with `--native --extent 32 --samples 8` and then `--native --extent 64 --samples 32`.
Use separate output directories to retain both reports.

The [Apple M5 prepared-scene evidence](../assets/renderer/scene-acceptance-metal.json)
records the exact bundle/binary/capture hashes, source attribution and declared
approximations. Staircase2 CPU-oracle acceptance at 64 × 64 and 32 samples/pixel
accounts for all 17 objects, 85,554 vertices, 28,561 stored triangles and 28,831
instanced triangles. Six meshes, eight materials and three textures are admitted.
Both lit and object-ID optimized raster images match their source-order images
with zero byte error. Sixteen objects are camera-visible and one is culled;
occluded objects need not appear in the object-ID image.

On Apple M5 Metal (macOS 26.6, driver 25G72) the repaired installed SDK
passes **both** CPU/native comparisons. The [replay record](../assets/renderer/staircase2-replay-metal.json)
retains the failed runs, binary and raw LUHDR hashes, all outlier coordinates,
sample contributions and same-ray comparisons. The two cookers produced identical
`scene.luscn` bytes. All captures committed exactly 8,192 or 131,072 samples per
traversal, with zero invalid contributions. The controls use the same sampler 1,
seed 871, depth 4, roulette depth 3 and mip 0. Compare traversals within a profile.

| Installed revision | Profile | Extent × samples per pixel | Pixels outside tolerance | Maximum RGB error | RMS RGB error |
| --- | --- | --- | ---: | ---: | ---: |
| Original `e6b9154a8` | 1 | 32 × 32 × 8 | 0 | 0.000239290 | 0.0000106928 |
| Original `e6b9154a8` | 1 | 64 × 64 × 32 | 4 | 0.184945 | 0.00348437 |
| Before `3eb46969a` | 8 | 32 × 32 × 8 | 0 | 0.000517078 | 0.0000170537 |
| Before `3eb46969a` | 8 | 64 × 64 × 32 | 11 | 0.0521178 | 0.00119618 |
| Repaired `27a00ceb5` | 8 | 32 × 32 × 8 | 0 | 0.0000881983 | 0.00000545215 |
| Repaired `27a00ceb5` | 8 | 64 × 64 × 32 | 0 | 0.000270602 | 0.00000550298 |

To reproduce, install each revision separately and build its matching sample
with `-DLUDUS_SCENE_NATIVE_ACCEPTANCE=ON`. Set `SCENE` to the licensed staircase2
source directory, `BINARY` to the installed SDK consumer, and `RUN` to a fresh
output directory. For the original revision substitute
`python3 tools/scene_cooker/cook.py "$SCENE" "$RUN/bundle"` for the cook step.
Run from that revision's repository root.

```bash
mkdir -p "$RUN"
ludus-cook cook "$SCENE" "$RUN/bundle"
python3 examples/reference-scene/tests/acceptance.py --binary "$BINARY" \
  --bundle "$RUN/bundle" --output "$RUN/control" --extent 32 --samples 8 --native
python3 examples/reference-scene/tests/acceptance.py --binary "$BINARY" \
  --bundle "$RUN/bundle" --output "$RUN/dense" --extent 64 --samples 32 --native
```

**What changed the image?** For each failing pixel a diagnostic build recorded
each native result before shading, replayed the exact input through the CPU
oracle and retained the independent CPU path. Both diagnostic images matched
their respective uninstrumented LUHDR files byte for byte. Pixel and sample
numbers below start at zero. Two causes account for all native outliers.

- **Overlapping faces.** Original pixels 231, 540 and 604 and ten profile 8
  pixels hit triangles on exactly the same coordinate plane. Their barycentrics
  refer to different texture coordinates or normals. Even the oracle could
  round interpolated distances differently. At profile 8 pixel 2075, sample 30,
  both traversals chose primitive 26929 on the native ray. Earlier rounding
  shifted the independent CPU ray, which chose 26380 at the same displayed
  distance. In contrast, the different choices at pixel 732 sample 1 both
  gave zero RGB. Sample 7 caused that pixel's failure.
- **Self-intersection.** At original pixel 902 sample 15 the continuation
  reported the source triangle 27167 again at 0.00000952 m. The CPU ray
  reached instance 10 instead. At profile 8 pixel 433 sample 25 a shadow ray
  left triangle 26540 towards increasing Z, already 0.00002098 m above its
  constant-Z plane. The native blocker was that same face at 0.00003643 m.
  The CPU shadow segment was clear.

The [traversal rules](../architecture/renderer-systems.md#reference-workflow-and-frozen-profile)
resolve exact plane ties and exclude the source triangle. The earlier
coordinate-zero offset correction remains in effect. The measured result covers
only this adapter and these two settings.

**Separate GPU compute check.** For each size, run the installed binary with
`"$BINARY" "$RUN/bundle" "$COMPUTE_DIR" 64 32 gpu-compute 4 871` (or `32 8`)
in a fresh existing output directory. Compare raw totals with the CPU capture
using the same bound. The control improved from one outlier to zero and the
dense run from twelve to one. At (49, 56), pixel 3633, the CPU and GPU values
each match their own pre-change bytes. Sample 8 hits the same five triangles
but shows amplified barycentric differences on primitive 20413 at bounce 2.
The dense compute comparison remains open in
[#3862](https://github.com/The-Ludus-Project/Ludus/issues/3862).
[Physical device coverage](../development/gpu-coverage-ledger.md#ledger)
is tracked separately.

## Attribution

Modern Hall is by **NewSee2l035**, distributed under
[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/), originally shared on
[BlendSwap](http://www.blendswap.com/blends/view/51997) and obtained from
[Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/).
Preserve the supplied license and attribution when sharing cooked assets or
renders; disclose conversion and display changes.

Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys for the
[pbrt-v4 input format documentation](https://pbrt.org/fileformat-v4), especially
camera transforms, graphics-state scopes, materials and shapes. The converter
is original code, with no PBRT implementation copied.

For interactive placement and gameplay fields use the single
[World authoring workflow](../development/editor-workspace.md#project-owned-3d-levels-and-reference-import).
The command-line level conversion/capture remains a runtime asset pipeline,
not a separate editor workspace. Existing `.lulevel` files open in World through
the documented conversion path.

## Interactive raster viewport acceptance

The installed consumer accepts `reference_scene INPUT OUTPUT SIZE 2 viewport`.
It loads the supplied cooked scene and its camera, renders two ordinary raster
frames through `RasterViewport`, and exports `viewport.rgba` for offline evidence.
It never enables reference capture or requires compute/ray queries. That file
contains top-left RGBA8Unorm **sRGB-encoded tone-mapped RGB**; the consumer must
preserve display values without encoding again. The independent emitter fixture checks authored .5 emission
maps to 156/255 after Reinhard/sRGB. This mode supplies no indirect transport, invented
lights or CPU image presentation fallback.

The native renderer viewport regression changes the extracted World snapshot's
material and camera while keeping an earlier image leased, checking changed
pixels, culling, retained-image immutability, backpressure and stale rejection.
A real editor must feed the selected project's current World extraction into
`Update`, respond to scene/camera/resize changes, and import the completed image
through the RHI/Qt native-sharing bridge. The offline consumer proves the
installed renderer API; it does not prove editor integration. See the
[interactive viewport contract](../architecture/renderer-systems.md#interactive-world-viewport).

## Sunlit window capture

The default CPU-oracle capture and `gpu-compute` use the bundle's enabled analytic
lights and constant environment. An environment map is captured as black, with a
warning. The acceptance, trial and preview modes keep their emissive-only inputs.

`tests/scenes/materials/sunlit-window.pbrt` is a closed room lit by the Sun through
one window, with a bar outside it. A thin pane lets the Sun reach the floor; the
bar keeps its full shadow. See
[delta lights through clear panes](../architecture/renderer-systems.md#delta-lights-through-clear-panes)
for the contract. The Editor test imports three versions of the World and exports
their cooked scenes: no pane, a `thindielectric` pane and a solid `dielectric` one.

![Sunlit floor without a pane, with a thin pane on CPU and GPU, and with solid glass](../assets/renderer/sunlit-window-reference.png)

Installed SDK captures: 192 × 192, 64 samples/pixel, depth five, seed 11, lavapipe.
Exposure is shared and nothing is denoised. The first three images show the same
sunlit floor and bar shadow. In the last, solid glass blocks the Sun, and the
sample logs how many samples lost light.

```bash
LUDUS_SUNLIT_WINDOW_OUTPUT="$PWD/out/sunlit-window" QT_QPA_PLATFORM=offscreen \
  out/build/linux-clang-development/apps/editor/ludus_editor_tests \
  "A World's thin window pane*"
```

[Build this example against an installed SDK](#prepare-the-sdk-and-tools), then
capture the exported World into an existing directory. Use `cpu` in place of
`gpu-compute` for the CPU oracle:

```bash
mkdir -p out/sunlit-window/capture
examples/reference-scene/out/build/linux-clang-development/reference_scene \
  out/sunlit-window/window-thin out/sunlit-window/capture 192 64 gpu-compute 5 11
```

The two recorded thin-pane images differ by at most 1.1e-6 in linear radiance.
The Editor test compares its paired captures of the same World, and requires the
Sun's direct light on the floor to be 0.9156 times the open window's, the slab
transmittance at that angle.

## Absorbing medium capture

A LUSCN v12 bundle can carry one bounded homogeneous absorbing medium as a
`MediumInterface` material, cooked from a
[`medium_interface` source material](../architecture/scene-source-format.md#medium-interface).
The sample leaves that material and its objects out of the snapshot. It
transforms their triangles to world space, keeping them outward under a mirroring
transform, and passes them with the material's absorption as the capture's
`ReferenceMediumDescription`. The renderer then validates that the boundary is
closed.

Only two traversals transport a medium, so select one of them for such a scene:

| Mode | Traversal | With a medium |
| --- | --- | --- |
| default | `CpuOracle` | Supported. |
| `gpu-compute` | `GpuCompute` | Supported; device creation (step 4) or reference setup (step 6) fails where compute storage is unavailable. |
| `native` | `NativeQueries` | Stops at step 18. |
| `acceptance`, `viewport`, `gpu` | Raster evidence or GPU preview | Stops at step 18. |

The renderer reports the same rule: a medium with native queries, the GPU preview
or optical connections returns `Unsupported`, and nothing falls back to another
traversal. The written `capture.luhdr` sets flag 512, and `scripts/reference-hdr`
records the absorption and boundary triangle count under `medium`.

`scene_absorbing_medium` (`tests/check_medium.py`) encodes such a v12 bundle
independently: an emitter behind a unit cube of absorber with
`σ_a = (0.5, 1, 2)` per metre, seen along the cube's axis. Both supported modes
must attenuate the centre pixel by `exp(-σ_a)` within 0.2 % and leave the image
corners unattenuated. Their images must agree within 1e-5, and `acceptance` must
stop at step 18. Where the device lacks compute storage, the test checks the CPU
oracle alone and says so. A cold GPU-compute capture compiles the reference
kernel, so each capture gets the renderer's reference cold-preparation budget:
180 seconds, or 300 with `LUDUS_SCENE_SANITIZERS`, passed as the script's second
argument. The matched analytic and CPU/GPU parity fixtures are
described in the
[homogeneous absorbing medium reference](../architecture/renderer-systems.md#homogeneous-absorbing-medium-reference).

The Editor authors the same cube with the same coefficients as a World's
[Absorbing Medium](../development/editor-workspace.md#absorbing-media) and captures
it through **Reference…**. Its regression
(`apps/editor/tests/viewport_reference_capture_tests.cpp`) uses this sample's
camera and centre-pixel and corner tolerances. It lights a plane behind the cube
instead of the sample's emitter, because a default World has no emissive surface
preset, and compares each pixel with a vacuum capture of the same World.

## GPU preview acceptance

This is the explicit optional progressive path-tracing reference mode, distinct
from the primary interactive raster viewport above.

The installed sample also accepts `gpu` as its optional mode. This selects the
`renderer_gpu_preview_software` recipe, requests raster and compute capabilities, and runs
on adapters without native ray-query support. It preserves authored emissive
lighting with a black environment. It performs GPU tracing, shading,
accumulation and display conversion and returns a leased RHI texture. CPU setup
builds, packs and uploads the static scene; it does not trace or shade pixels.
The explicit software recipe intersects triangles in the compute shader, with
linear work per ray; large scenes need separate performance qualification.

```bash
examples/reference-scene/out/build/linux-clang-development/reference_scene \
  out/staircase2 out/staircase2 64 32 gpu
```

Offline acceptance writes `gpu-preview.rgba` (top-left opaque RGBA8, exposure one,
Reinhard then sRGB) and `gpu-preview.bin`: little-endian width, height, completed
samples and reserved zero as four uint32 values, then two uint64 scene fingerprint
words. This sample deliberately reads back its final leased texture to export
acceptance evidence. A live viewport must share that texture through RHI/Qt with
producer and consumer completion, without running this export. GPU preview failure
is exit step 16. Failed execution never selects the CPU reference renderer.

The source profile and approximation limits above still apply. Numerical failure
is a magenta error pixel; the completed-dispatch count does not assert radiance
validity. `scene_gpu_preview` tests the installed shaders/API using an independently
encoded emitter fixture with no added lights and verifies the expected display
pixels. Dense-scene accuracy and additional GPU backends require separate
qualification. See the [GPU preview contract](../architecture/renderer-systems.md#gpu-resident-progressive-preview)
for budgets, capability rejection, ownership and external-consumer requirements.

## Surface fidelity profile

The [material and lighting fidelity contract](../architecture/renderer-systems.md#material-and-lighting-fidelity)
extends renderer-authored materials with a packed linear normal/roughness/metallic
map, and admits authored analytic lights in GPU reference rendering. The current
LUSCN scene fixture still supplies its declared constant metallic/roughness and
base-color textures; this renderer change does not reinterpret source PBRT materials
or add map fields to the interchange format. Captures produced now use reference
profile version 2. Historical evidence above retains its recorded version;
acceptance compares captures from the same profile and current binary.

## Full static Sponza and SunTemple acceptance

The authored/HDR renderer acceptance uses the supplied main Sponza glTF and
SunTemple FBX under `references/resources`. See the
[reference scene catalog](../development/best-effort-scene-import.md#reference-scene-downloads)
for both downloads. The optional fixture adapter is
**test tooling**, independent of the installed scene importer. It never downloads
assets or executes supplied `.pyscene` files. Fixtures, manifests and images stay
in ignored `out/`; the original supplied resources are read-only.

Prepare fixtures with NumPy, Pillow and Assimp 6 installed on the acceptance host:

```bash
python modules/graphics/renderer/tests/prepare_resource_scenes.py \
  --resources /absolute/path/to/references/resources \
  --output out/resource-acceptance \
  --assimp /absolute/path/to/assimp \
  --assimp-library /absolute/path/to/libassimp
```

Assimp exports SunTemple's geometry/material bindings to a private glTF fixture;
its C API supplies the authored FBX camera and 13 lights omitted by that export.
The adapter preserves their transforms and RGB intensities, interpreted under
Ludus's lux/candela and bounded attenuation profile. Point/spot range is explicitly
one million meters for this FBX acceptance profile. It applies the source
`SunTemple.pyscene`'s documented 1000× emissive factor adjustment without running
the script. DDS DirectX normal Y is converted; roughness and metallic come from
the source ORM G/B channels. The supplied FBX contains no tangent/bitangent layers,
so it uses the declared UV-derived fallback. Static base transforms are captured;
its animation is outside this acceptance.

Sponza retains its authored tangents, colors and UV sets. One degenerate tangent
vertex is recorded in the manifest and explicitly marked unavailable; no vertex
or triangle is dropped. Its 24 glTF punctual lights have authored zero intensity;
acceptance retains those zeros. Its supplied HDR environment supplies illumination.
The camera is an explicit interior acceptance rig because this glTF supplies no
camera. Both scenes retain every primitive, material and mesh instance, with
texture dimensions explicitly capped at 512 for this bounded acceptance profile.
Source AO is not applied to reference transport; this test does not establish
physical transmission, layered-material fidelity or shadow/GI agreement with the
original authoring renderer.

Build `ludus_renderer_render_tests` with the normal prepared native toolchain.
Run the hidden, private-resource test once per fixture:

```bash
LUDUS_RESOURCE_SCENE_FIXTURE=out/resource-acceptance/sponza.rscn \
LUDUS_RESOURCE_SCENE_OUTPUT=out/resource-acceptance/sponza.ppm \
  /absolute/path/to/ludus_renderer_render_tests '[.resources]'
LUDUS_RESOURCE_SCENE_FIXTURE=out/resource-acceptance/suntemple.rscn \
LUDUS_RESOURCE_SCENE_OUTPUT=out/resource-acceptance/suntemple.ppm \
  /absolute/path/to/ludus_renderer_render_tests '[.resources]'
```

The fixture is a private little-endian test format, not an engine interchange
format. At 256×256, acceptance compares ordinary culling/batching/clustered-light
execution with source-order, unculled, direct-light-list execution. It requires
all submitted items to be accounted for, no dropped admitted lights, nonblack
output, no magenta error pixels, and no pixel differences greater than one byte.
The output manifest reports actual geometry counts, source/fixture hashes,
attribute coverage, HDR dimensions/range and conversion limits. Image metrics
include renderer/RHI requested or known peak bytes and setup/frame-plus-readback
wall time; these timings are diagnostics, not steady-state frame-rate claims.

| Full static input | Primitives / instances | Materials | Stored vertices | Instanced triangles |
| --- | ---: | ---: | ---: | ---: |
| Main Sponza | 405 / 405 | 28 | 2,049,137 | 3,747,018 |
| SunTemple | 1,056 / 1,056 | 48 | 550,165 | 606,376 |

SunTemple's triangle count also agrees with independent Assimp FBX inspection.
Both supplied environments are 4096×2048; Sponza's maximum source radiance is
125,952 and SunTemple's is 2,880. The renderer's scaled binary16 storage preserves
these source ranges for lighting; reference transport retains the original HDR.
Regular CI exercises small authored-input/HDR fixtures and CPU/GPU reference
convergence without depending on these separately supplied assets. Full-scene
acceptance here is **raster acceptance**; it does not qualify large-scene native
ray-query parity or GPU path-tracer capacity.
