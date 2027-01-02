# Use path tracing and light sampling templates

Start from a complete technique: path tracing, light and material sampling, forward lighting or a trained light model.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## When template names are already in use

Every configuration template is owned by the engine, and applying it never asks you
to rename your own sources, programs or settings. An import first uses the
template's own names: sources under its directory (`restir_di/`), programs with its
prefix (`Restir…`) and its Graph settings. Existing copies with identical contents
are shared, so applying the same template twice adds only the new configuration.

When one of those names already holds different content, for example sources from an
earlier editor version of the template or sources you edited, the import uses the
first free numbered copy instead: `restir_di_2/` with `Restir2…` programs, then
`restir_di_3/`, and so on. A Graph setting whose definition differs is kept, and the
import adds `NAME_2` (or the next free number) and uses it in its copied sources; a
visibility varying schema becomes `VisibilityRasterVarying2`. Existing files,
programs, settings, schemas and configurations are never changed, so configurations
built from an earlier copy keep rendering exactly as before. The status bar names
the numbered copy and any renamed settings. Up to 16 copies are tried; when all
differ, the error asks you to delete copies the package no longer uses (**Delete
Subgraph and Library** removes a library with the sources only it uses).

The numbered copy adds programs. When they exceed `budgets.programs`, the picker
offers **Increase and apply**, as it does for
[ReSTIR DI](render-graph-restir-templates.md#use-the-built-in-restir-di-template). The proposed configuration name in **Apply
Configuration Template** is also free: if `RestirDi` already names a library file,
root node or nonempty configuration, the dialog proposes `RestirDi2`.

Names that describe shared behaviour rather than a copy are not renamed: a shared
ray payload without the fields the template needs, or an unsupported ray scene
interface version, still reports its repair and preserves the draft.

## Use the simple triangle-loop template

Choose **New Render Graph → Template → Simple compute ray tracing — triangle loop**,
or create its editable sources with:

```bash
ludus render-graph new graphs/SimpleRays --template simple-compute-ray-tracing --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. **Apply Configuration Template** and canvas Quick Add
also offer the `SimpleComputeRayTracing` snippet, with `scene`, `view` and `color`
inputs and a `color` output. Its only node is a **ComputePipeline**. The standalone
graph connects **Scene + Camera + Target → SimpleComputeRayTracing → ToneMap → Export**;
RenderSize controls the Target resolution. No hit buffer or accumulation is needed.

Open `main_shaders/trace.lusl` to edit the algorithm (after snippet insertion it
lives under `simple_compute_ray_tracing/main_shaders/`, with program ID
`SimpleComputeRayTrace`). One invocation handles one pixel:

```text
make a camera ray through the pixel center
for every World triangle:
    test the ray against the triangle
    keep the closest intersection within the ray interval
if a surface was found:
    reconstruct its material and return base color + emission
otherwise:
    return the authored environment
```

The renderer already flattens primitive instances into world-space triangles for
`GetTriangle`, so this visits every instance without a second primitive loop.
`TryIntersectTriangle` implements the two-sided barycentric test from Tomas Möller
and Ben Trumbore, *Fast, Minimum Storage Ray-Triangle Intersection*, Journal of
Graphics Tools 2(1), 1997, pp. 21–28, section 2
([paper](https://doi.org/10.1080/10867651.1997.10487468)). It rejects degenerate and
nearly parallel triangles using a relative determinant tolerance. This simple test
does not promise watertight shared edges. Each accepted hit shortens the ray's
maximum distance, so triangle order cannot cause a farther hit to overwrite it;
equal-distance ties keep the first triangle.

This is an educational unlit material preview. It does not evaluate scene lights,
shadow rays, reflections, indirect bounces or antialiasing. Add light sampling and
a second triangle loop at the shading comment to extend it with shadows. Work is
linear in the triangle count for every pixel; start with a small scene/resolution.
The kernel makes no `TraceClosest` or visibility query, although the scene ABI
still reserves its minimum one-surface-query budget. The existing runtime still
prepares native ray resources and requires a supported Metal/Vulkan ray device;
the template does not enable browser execution or ray-incapable GPUs. The generated
wrapper retains the fixed native-scene binding in its ABI liveness branch
(`Dimensions.z == 0`); graph jobs always set that field to one, so valid pixel
launches execute only the authored triangle loop.

## Use the compute ray-tracing template

The **Compute ray tracing — primary hits + direct lighting** template
(`compute-ray-tracing`) splits a first-hit direct-lighting renderer into two
[scene compute passes](render-graph-ray-passes.md#author-scene-compute-passes): one finds each pixel's primary
hit and records it in a buffer, the next reads that record and shades it. Create a
whole package from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/ComputeLighting --template compute-ray-tracing --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. To add it to an open graph, choose **Apply
Configuration Template... → Compute ray tracing — primary hits + direct lighting**
(also in Quick Add). It inserts the `ComputeRayTracing` configuration with the same
`scene: Scene`, `view: View` and `color: ColorTexture` inputs and `color` output as
the [ReSTIR DI configuration](render-graph-restir-templates.md#use-the-built-in-restir-di-template), and the same
rules for libraries, the root canvas, undo and Save. The package requires a native
Metal or Vulkan profile.

Both pipeline nodes expose a `Traversal` [public option](render-graph-authoring.md#expose-finite-choices-on-reusable-nodes)
on `invocation.traversal`, with `NativeQuery`, `ComputeBvh` and `TriangleLoop`
allowed and `NativeQuery` the default. The library configuration forwards them as
`PrimaryTraversal` and `ShadeTraversal`. The main graph's `Default` configuration
uses native ray queries; its `ComputeBvh` configuration sets both overrides to
`ComputeBvh` and needs only ordinary compute, so it also runs on GPUs and Vulkan
adapters without ray hardware:

```json
{"id": "transport", "kind": "Subgraph", "asset": "library.lurender.json",
 "configuration": "ComputeRayTracing",
 "overrides": {"PrimaryTraversal": "ComputeBvh", "ShadeTraversal": "ComputeBvh"}}
```

Build it with `--configuration ComputeBvh` (`CONFIGURATION ComputeBvh` in
`ludus_compile_render_graph`), or ship it as the
[optional ray package](render-graph-ray-passes.md#support-developers-and-players-without-rt-hardware) that
Automatic selection stages without native ray capabilities.

The library holds one `hits` **Buffer** (`bytes_per_pixel: 32`, `extent: "RenderSize"`,
sized from the color input) and two ComputePipeline nodes. The buffer chains
`hits.buffer → primary.hits → shade.hits` and provides `resources.Hits` in both passes.
The main graph ends in **Accumulate → ToneMap → Export**; both fuse into the shade
pass.

| Pipeline node | Kernel source | Work | Queries |
| --- | --- | --- | --- |
| `primary` | `main_shaders/primary.slang` (`TracePrimaryHit`) | Call `TraceAndStorePrimaryHit`: draw a subpixel jitter, trace the camera ray and write the hit record. Returns `float3(0)`. | One surface query |
| `shade` | `main_shaders/shade.slang` (`ShadeRecordedHit`) | Rebuild the recorded surface with `LoadPrimaryHitSurface`, then return the surface emission plus one light sample: `SampleLight` chooses and samples it, `TestVisibility` traces the shadow ray from the surface, and `EvaluateStandardBsdf` weights it. A miss returns `EvaluateEnvironment`. | One visibility query |

The passes share the engine's [primary hit records](render-graph-scene-shaders.md#share-primary-hit-records-between-passes):
`primary` calls `TraceAndStorePrimaryHit` and `shade` calls `LoadPrimaryHitSurface`,
which restores the incoming ray, distance and front-face flag on the reconstructed hit.
The shade pass shows the magenta error color for a record from another sample, a
failed primary query, an out-of-range triangle, distance or jitter, an invalid
material, or nonfinite or negative radiance.

Each pass draws from its own explicit [random dimension range](render-graph-ray-passes.md#author-scene-compute-passes)
with the `RayLaunch` address overloads: `primary` uses `[0, 2)` for the jitter, and
`shade` uses `[2, 6)` for the light selection and the three light-shape coordinates.
Neither uses the automatic stream. The constants are in `main_shaders/hit_record.slang`;
keep the ranges disjoint when you add draws.

This is a demonstration of the compute split, not a new integrator: one uniformly
selected light sample per pixel and frame, no BSDF sampling or MIS, and no indirect
bounces. The [Veach and Guibas MIS template](#compare-light-and-bsdf-sampling-with-mis)
adds a BSDF sample and multiple importance sampling to the same split. Use
[ReSTIR DI](render-graph-restir-templates.md#use-the-built-in-restir-di-template) or
[tiled vbuffer NEE](#select-emitters-per-screen-tile-tiled-vbuffer-nee) for many-light scenes. Because
ray queues and compaction are not available, both passes run over every pixel.

New shader programs have `ComputeRay`-prefixed IDs (`ComputeRayPrimary`,
`ComputeRayShade`) and sources under `compute_ray_tracing/main_shaders/`, including
the included `hit_record.luslh`. The shared `RendererTriangles.RayTracing` technique
gains `scene_interface` version 1 when it has none, and its surface and visibility
query budgets rise to at least one each. Existing callbacks, payload and larger
budgets are kept. Sources or programs that already hold different content move the
import to a [numbered copy](#when-template-names-are-already-in-use); an unsupported
scene interface version or a capacity limit reports the repair and preserves the draft.

`ludus_render_graph_ray_tests` renders the template on a lit Cornell-box-style room
([importable as a test scene](../architecture/scene-source-format.md#engine-test-scenes)) and compares it with a single-pass RayTracingPipeline
[reference](../../tests/sdk_consumer/rg2/direct_lighting_reference/main.lurender.json)
that applies the same direct-lighting policy. The reference draws the same random
values from its automatic stream, so on Metal the two accumulated images are
byte-identical; the test allows a 2% difference in mean radiance for other backends.
It also resizes the graph and checks that the replacement hit buffer produces no
error pixels. A second test renders the `ComputeBvh` configuration on a device
created without requesting ray features, then compares it over 64 samples with the
native `Default` configuration: mean radiance within 2%, and at most one pixel in a
thousand differing by more than two bytes.

Thanks to Samuli Laine, Tero Karras and Timo Aila,
[*Megakernels Considered Harmful: Wavefront Path Tracing on GPUs*, HPG 2013](https://doi.org/10.1145/2492045.2492060),
whose stage split motivates separating hit generation from shading, and to
Christopher A. Burns and Warren A. Hunt,
[*The Visibility Buffer: A Cache-Friendly Approach to Deferred Shading*, JCGT 2(2), 2013](https://jcgt.org/published/0002/02/04/),
for storing hit identity rather than shaded attributes. See the canonical
[package](../../modules/graphics/renderer/render_graphs/compute_ray_tracing/main.lurender.json).

## Compare light and BSDF sampling with MIS

The **Veach & Guibas MIS — light vs BSDF sampling** template (`veach-guibas-mis`)
estimates first-hit direct lighting with the two strategies of Eric Veach and
Leonidas J. Guibas,
[*Optimally Combining Sampling Techniques for Monte Carlo Rendering*, SIGGRAPH 1995, pp. 419–428](https://doi.org/10.1145/218380.218498),
and exports their combination next to each strategy alone, so you can watch MIS
remove the noise that each strategy leaves where it is weak. Create it from
**New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Mis --template veach-guibas-mis --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. **Apply Configuration Template...** and Quick Add also
offer the `VeachGuibasMis` configuration. It has the `scene`, `view` and `color`
inputs of the [compute ray-tracing template](#use-the-compute-ray-tracing-template),
a required `color` output (MIS) and optional `lightSampling` and `bsdfSampling`
outputs. The package requires a native Metal or Vulkan ray profile.

It reuses that template's `primary` pass and 32-byte hit record, then runs three
shade passes over every pixel. They read the same record and reserve the same random
dimensions, `[2, 9)`: one for light selection, three for the incident proposal,
and three for the continuation proposal. Each MIS sample combines the same light
and continuation draws shown in the two comparison images.

| Pipeline node | Function in `main_shaders/shade.lusl` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeMultipleImportance` | Emission plus one light sample and one BSDF sample, MIS-weighted | `color` → `output` export |
| `shadeLight` | `ShadeLightSampling` | Emission plus the light sample alone | `lightSampling` → `lightSamplingOutput` |
| `shadeBsdf` | `ShadeBsdfSampling` | Emission plus the BSDF sample alone | `bsdfSampling` → `bsdfSamplingOutput` |

Each output has its own **Accumulate → ToneMap → Export** chain in the main graph.
The viewport shows the first export, MIS, by default. Choose
`lightSamplingOutput` or `bsdfSamplingOutput` in its output selector to compare.
Every pass makes at most one surface query and one visibility query.

The **light strategy** selects a light from the scene catalog, proposes a point
or direction with `SampleIncidentLight` and traces the shadow ray with
`TestVisibility`. It multiplies the source PMF by the incident sample's
conditional probability. The **continuation strategy** samples the bound proposal and
follows the direction with `TraceClosest`. It collects emission from the surface
it hits, or the environment on a miss. For MIS it resolves the hit or environment
light index and multiplies that source's PMF by the conditional solid-angle
density at the receiver. `ComputeMisWeight` in
`main_shaders/multiple_importance.luslh` binds the Graph settings to FoundationMath's
[`ComputeMultipleImportanceWeight`](../modules/foundation/math.md#multiple-importance-sampling-weights)
and weights each sample against the other strategy's density, and the MIS pass sums the two weighted estimates. A directional,
point or spot light is a delta light that BSDF sampling never reaches: its light
sample keeps weight one under MIS, and it is absent from the BSDF-sampling image. An
emitter or environment outside the light set has light density zero, so a BSDF
sample that reaches it keeps weight one.

To override the continuation proposal, add a Slang provider under
`main_shaders/` and change the include and `ContinuationProposal` alias in
`main_shaders/continuation_proposal.slang`. Keep the standard provider include
for the interface. Rebuild the graph after editing either file. The Editor's
shader diagnostic identifies the authored source and line for a bad binding.
The previous drawable graph remains available while you repair the candidate.

The draw returns a direction and the PDF describes how often that same
proposal produces directions around it, per steradian. The integrator uses
that PDF both to weight the continuation draw and to compete with the light
proposal. Use this slot for continuous directions. The output keeps the
`bsdfSampling` ID when you change its proposal. See the
[cosine hemisphere example](../architecture/renderer-sampling.md#substitute-cosine-weighted-continuation).

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `MIS_HEURISTIC` | `1` (power) | `0`–`3` | `0` balance, `1` power, `2` cutoff, `3` maximum |
| `MIS_POWER_EXPONENT` | `2` | `1`–`16` | Exponent β of the power heuristic |
| `MIS_CUTOFF_THRESHOLD` | `0.1` | `0`–`1` | A strategy whose density is below this fraction of the larger one gets no weight |
| `IS_MESH_POWER_SELECTION_ENABLED` | `false` | Boolean | Redistribute mesh-light selection probability by emitted power. |

Enable **Power-weighted mesh light selection** in the graph settings to favor
mesh lights with greater emissive area times emitted luminance. The scene
packs a cumulative table from the existing triangle power weights, with at
least one integer ticket for every mesh light. The total mesh probability
remains the same as under uniform selection, and each analytic light and the
sky retain their uniform probability. When the scene has fewer than two mesh
lights or no usable power table, selection is uniform.

Both strategies use the active selector's probability when computing MIS
weights. The light strategy uses the same random dimension for source selection
in both modes. The incident sampler and the incident and BSDF random addresses
stay fixed.

Change them in Properties or with the canvas's **Edit Graph Settings...** action, as
for the [ReSTIR DI template](render-graph-restir-templates.md#use-the-built-in-restir-di-template). The
balance heuristic is the paper's provably near-optimal choice; the power heuristic
with β = 2, the paper's recommendation, sharpens it where one strategy is already
much better. The weights of the two strategies sum to one for every direction under
each heuristic, so the MIS image converges to the same result as each strategy
alone; the heuristics differ only in noise. The template has no indirect bounce.

New shader programs have `VeachMis`-prefixed IDs (`VeachMisPrimary`,
`VeachMisShadeMultipleImportance`, `VeachMisShadeLightSampling`,
`VeachMisShadeBsdfSampling`) and sources under `veach_guibas_mis/main_shaders/`.
The MIS settings join the manifest's Graph settings; existing values are kept. The
shared ray technique is extended as for the compute ray-tracing template.

`ludus_render_graph_ray_tests` renders the template in a Cornell-box-style room
with glossy metal surfaces under a grey sky, where light sampling is noisy in the
highlights and BSDF sampling is noisy on the diffuse walls:

- Each output matches a single-pass RayTracingPipeline
  [reference](../../tests/sdk_consumer/rg2/veach_guibas_reference/main.lurender.json)
  for the same estimator, which draws the same random values; on Metal the
  accumulated images are byte-identical.
- The power, balance, cutoff and maximum variants, and BSDF sampling alone, converge
  to the light-sampling mean within 2% at 256 samples per pixel.
- After 16 samples, the MIS image has a lower mean squared error than either
  strategy alone, measured against an independently seeded 1024-sample image.
- **Partially occluded light, against an exact reference.** A Lambertian wall is
  lit by one rectangular ceiling emitter through a louvre of black slats, either
  just below the emitter or touching the wall. Seen from the receiver, each slat
  projects onto the emitter's plane as a convex polygon, and slats in one plane
  project to disjoint polygons. So the visible irradiance is exact: Lambert's
  formula for the emitter minus that of each projected slat clipped to it
  (`tests/shadow_occlusion_oracle.cpp`). Each pixel's expected value averages
  this over its jitter footprint. `ludus_renderer_tests`
  (`[shadow-occlusion-oracle]`) checks the oracle against FoundationMath's
  projected solid angle and a 256² area quadrature of the visible emitter.
  Both rooms are also [engine test scenes](../architecture/scene-source-format.md#engine-test-scenes)
  that World **Import scene…** loads into a project.
  The GPU test (`[shadow-occlusion]`) renders 16 independently seeded 64-sample
  images of each louvre, with the native template and its triangle-loop variant,
  and checks all three outputs:
  - **Umbra.** Pixels where one slat hides the whole emitter from the whole
    footprint stay black in every image. Only the louvre against the wall has
    such pixels, six of them.
  - **Tiles.** The summed error of every 4 × 4 pixel tile is within five
    standard errors beyond the footprint quadrature's error bound. For light
    sampling and MIS, byte rounding counts as uniform noise. One pixel's mean over
    16 images is too skewed to test alone where few BSDF samples reach the
    emitter.
  - **Regions.** The summed error over the fully lit pixels and over the
    penumbra pixels is within four standard errors. The three channels of a
    pixel scale the same sample, so their errors are perfectly correlated, and a
    region sums their standard errors before squaring.

  BSDF sampling is compared with the exact distribution of its *decoded bytes*,
  not with the exact radiance. Each frame reaches the visible emitter with
  probability p, the footprint's visible projected solid angle over π, and then
  returns the wall's reflectance times the emitted radiance; otherwise it
  returns zero. So after 64 frames a pixel holds hits / 64 of that radiance, with
  binomially distributed hits. At low hit counts these values are further apart
  than one tone-mapped byte, so rounding them does not average out as it does for
  the continuous light-sampling estimate. At p = 0.01 the decoded mean exceeds p
  times the radiance by 0.5% to 0.8%, depending on the channel. The test sums the
  binomial distribution over the 65 possible values for the exact mean and
  variance of each decoded byte.

  On Apple M5 each case takes about 32 seconds. Over three sets of seeds, light
  sampling's penumbra error stayed within ±0.27% (standard error 0.08%), and its
  tiles within 3.5 standard errors.

  **Resolved finding: BSDF sampling's penumbra excess.** Compared with the exact
  radiance, BSDF sampling exceeded the penumbra behind the louvre near the
  emitter by +0.46% to +0.84% over three sets of seeds, with either traversal.
  Two causes were found, both in the test; the renderer is unbiased:
  - **Byte rounding.** Over the penumbra, rounding the decoded bytes adds
    +0.29% behind the louvre near the emitter and +0.55% behind the louvre
    against the wall.
  - **Understated standard error.** The region check treated the three channels'
    errors as independent, which understated the standard error by about 1.6×.
    What remained after rounding was +0.54% (seeds 1 to 16), which reads as 2.4
    standard errors but is really 1.5.

  Every BSDF byte triple decodes to exactly one hit count. The hit counts give a
  rounding-free check. Over 128 images (8192 samples per pixel), the penumbra
  hits differ from the binomial expectation by −0.03% near the emitter and
  +0.007% against the wall: −0.24 and +0.03 standard errors. They show no trend
  with p, and native and triangle-loop traversal agree. Seeds 1 to 16 give +1.5
  and +0.9 standard errors.
  Vulkan has not run this test; it first runs in batch CI.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/veach_guibas_mis/main.lurender.json).

## Select emitters per screen tile (tiled vbuffer NEE)

The **Tiled vbuffer NEE — many-light direct lighting** template (`tiled-vbuffer-nee`)
amortizes emitter importance over screen tiles. Scoring every emitter triangle for
every pixel costs O(emissive triangles) per sample; this template scores each emitter
once per 16 × 16 tile and leaves the pixel an O(log emitters) CDF lookup. Create it from
**New Render Graph → Template**, the
[CLI command](render-graph-scene-shaders.md#raster-first-hits-and-secondary-rays), or **Apply Configuration
Template...** (also in Quick Add), which inserts the `TiledVbufferNee` configuration with
the [visibility template ports](render-graph-scene-shaders.md#raster-first-hits-and-secondary-rays).

The library holds the visibility raster producer, one `table` **Buffer**
(`bytes_per_pixel: 32`, `extent: "RenderSize"`) and three visibility-driven ray
passes. The table chains `table.buffer → tiles.table → prefix.table → shade.table`
and provides `resources.Table` in each pass:

| Pipeline node | Ray-generation source | Work |
| --- | --- | --- |
| `tiles` | `main_shaders/tiles.slang` | Reconstruct four representative surfaces of the tile with `LoadVisibilitySurface` (a `RayLaunch` whose `PositionPixel` is the representative pixel); each invocation scores whole `uint4` words of four emitters, so no atomics are needed |
| `prefix` | `main_shaders/prefix.slang` | The tile's first invocation turns the weights into an inclusive CDF in place and publishes the tile header |
| `shade` | `main_shaders/shade.slang` | Load the pixel's surface; pick an emitter from its tile's CDF and a triangle by area; one `TestVisibility` query plus one BSDF-sampled `TraceClosest` ray, combined with the power heuristic |

An emitter's weight is the sum over its triangles of area × clamped inverse-square
distance × receiver/emitter cosines, averaged over the representative surfaces. A
per-triangle orientation floor and a floor of 1% of the tile's mean bin keep every
emitter with positive area selectable from every pixel. A BSDF ray that hits an emitter
reads that emitter's probability from the **same** tile table in O(1), so sampling and
MIS evaluation always agree within a frame and the estimator stays unbiased. Tables
that cannot be built (no emitters, invalid weights, a stale header, or an image too
small to hold every tile record) fall back to uniform emitter selection in both places.

Each tile record is 256 `uint4` words: a header with the bin count, emitter count,
total weight, layout tag and scene generation, then 1,016 binary32 bins. With more
emitters than bins, the last bin is an overflow bucket at the mean scored weight whose
emitters are chosen uniformly. At 32 bytes per pixel the table is about 66 MB at
1920 × 1080 and fits the 256 MiB buffer limit at 3840 × 2160. The template uses one
surface query and one visibility query per invocation; the tiles and prefix passes
issue none. It covers registered mesh emitters only: no analytic lights,
environment importance sampling or indirect bounces, and pixels that
`LoadVisibilitySurface` cannot reconstruct are rejected. The final shade output
feeds an **Accumulate** node.

Thanks to Ola Olsson and Ulf Assarsson, *Tiled Shading*, Journal of Graphics, GPU,
and Game Tools 15(4), 2011, and to Jan Boksanský, Paula Jukarainen and Chris Wyman,
*Rendering Many Lights with Grid-Based Reservoirs*, Ray Tracing Gems II, 2021, whose
per-tile and per-cell light work this template adapts to one exact emitter CDF per tile.

### Profile tile preparation

`prefix` launches over the color target. Only the first invocation of each
16 × 16 tile builds its CDF, so 255 of 256 pixel invocations in a full tile
skip the scan. Thanks to Andrew Lauritzen for the distinction between sparse
work within a dispatch and gaps between dependent dispatches in
[*Future Directions for Compute-for-Graphics*](https://openproblems.realtimerendering.com/s2017/04-Future%20Compute%20SIGGRAPH%202017.pptx),
SIGGRAPH 2017, slides 24–31.

1. In an optimized native Editor build with profiling enabled, open a scene with
   many mesh emitters and a few-emitter control. Keep the camera, render extent
   and sample budget fixed for each comparison. Include an extent with partial
   edge tiles and record the adapter, driver, extent and emitter count.
2. [Record GPU profiling](editor-workspace.md#recording-cpu-and-gpu-profiling)
   after graph preparation. Match the physical `tiles`, `prefix` and `shade`
   operations by their scope and ordinal. Record their durations and total
   frame GPU time. Use calibrated execution slices or a native GPU trace to
   measure gaps. Duration counters alone cannot locate gaps, and incomplete
   pass coverage leaves their cost unknown.
3. If `prefix` is a material frame cost, compare the current graph with a direct
   launch of one invocation per tile. The scene pipeline currently ties launch
   extent to its color target. Tile count is known from image dimensions, so the
   experiment needs a separate launch extent and can use direct dispatch. Keep
   `tiles` and `shade` unchanged so the comparison isolates the launch change.

Require a repeatable frame-time improvement beyond baseline variation and check
that CDFs and output still match for full and partial tiles, including the
overflow bin and uniform fallback. Use the
[two-emitter quadrature regression](../../modules/graphics/renderer/tests/render_graph_ray_tests.cpp)
as an independent lighting check. Keep the current launch until the trace
identifies a cost worth changing the scene pipeline to address.

Build `ludus_render_graph_ray_tests` with the `macos-clang-profile` preset to
run the native baseline and lighting control.

```sh
out/build/macos-clang-profile/modules/graphics/renderer/ludus_render_graph_ray_tests '[.tiled-emitter-profile]'
out/build/macos-clang-profile/modules/graphics/renderer/ludus_render_graph_ray_tests '[tiled-nee]'
```

The profiling case loads the cooked template and renders a fixed orthographic
receiver with one triangle per mesh emitter. It sweeps emitter counts through
the 1,016-bin cap at 257 × 145, repeats two counts at 513 × 289, and exercises
uniform selection for tiles without a complete table record at 17 × 17. It
discards 12 warmup frames and records 32 one-sample frames per scene. The
`tiled-profile` row reports the admitted emitter count, unpadded image
invocations, scheduled lanes, tile counts, and scored bins and packed CDF words
per admitted tile. A separate readback after timing checks the first and last
admitted tile records. The two-emitter quadrature remains an independent
lighting check.

Each `tiled-sample` row gives nanoseconds for the whole acquired GPU frame,
`tiles`, `prefix` and `shade`, then the signed end-to-start separation and
uncovered time for each adjacent kernel pair. Uncovered time excludes intervening
recorded operations and can include work outside the recorded slices. The last
column gives the per-timestamp CPU-clock uncertainty bound. Two timestamps
contribute to the uncertainty of their difference. A missing calibrated interval
is reported as `unavailable`. Run the
profiling case in separate processes to check whether the result repeats. Keep
the emitter-count sweep separate from the extent sweep so the launch size and
effective bin work can be interpreted independently. This follows the input-size
distinction in Coppa, Demetrescu and Finocchi's
[*Input-Sensitive Profiling*](https://season-lab.github.io/papers/pldi055-coppa.pdf),
PLDI 2012, §2.

The native baseline at `9b3fefea6` used an Apple M5 (8 GPU cores), macOS 26.6
build 25G72, AGXG17G 353.14, Clang 23.1.3, and Slang 2026.1.2. The Metal
Profile build used `RelWithDebInfo` (`-O2`). Each row includes 96 measured
frames from three independent processes after warmup. GPU frame time covers
the cooked graph and its acquired offscreen frame, with a fixed 96 × 64
surface. The varying extent is the graph's view-relative color target.

| Render extent | Emitters | Padded lanes | Admitted tiles | Scored bins / packed words per admitted tile | Tiles ms | Prefix ms | Shade ms | Frame ms | Frame p10–p90 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 17 × 17 | 2 | 1,088 | 2 | 2 / 1 | 0.088 | 0.027 | 0.162 | 0.353 | 0.275–1.779 |
| 257 × 145 | 0 | 46,400 | 170 | 0 / 0 | 0.125 | 0.113 | 0.325 | 0.654 | 0.517–1.871 |
| 257 × 145 | 2 | 46,400 | 170 | 2 / 1 | 0.184 | 0.103 | 1.440 | 1.864 | 0.965–3.170 |
| 257 × 145 | 508 | 46,400 | 170 | 508 / 127 | 1.796 | 0.301 | 0.927 | 3.749 | 1.893–6.381 |
| 257 × 145 | 1,015 | 46,400 | 170 | 1,015 / 254 | 3.941 | 0.506 | 0.953 | 5.911 | 3.725–9.139 |
| 257 × 145 | 1,016 | 46,400 | 170 | 1,016 / 254 | 4.188 | 0.515 | 0.970 | 5.836 | 4.902–7.907 |
| 257 × 145 | 1,017 | 46,400 | 170 | 1,015 / 254 | 4.450 | 0.577 | 1.162 | 6.386 | 5.004–8.697 |
| 513 × 289 | 2 | 166,464 | 627 | 2 / 1 | 0.375 | 0.286 | 3.607 | 4.673 | 3.607–7.887 |
| 513 × 289 | 1,017 | 166,464 | 627 | 1,015 / 254 | 4.313 | 0.839 | 2.621 | 8.322 | 5.073–15.333 |

GPU durations are medians across frames. The 1,017-emitter rows use the overflow
bin. Two of four tiles at 17 × 17 have no record and select uniformly. The
zero-emitter row has no distribution. At fixed launch size, the median prefix
rose from 0.103 ms at two emitters to 0.515 ms at the cap. At two emitters,
increasing the extent from 170 to 627 tiles raised the median from 0.103 ms
to 0.286 ms. These comparisons show costs that grow both with the launch and
with the effective bin work.

Every measured frame had all three compute intervals at ordinals 1–3 of
`Main/lighting/tiles`. Calibrated adjacent intervals were available for 858
of 864 measured frames. The two typical uncovered gaps were each below
1 µs in every workload's median, near the clock uncertainty. In the
1,017-emitter runs, the larger of the two gap p90 values was 1.24 µs at
257 × 145 and 21.09 µs at 513 × 289. Occasional larger gaps occurred on
the shared host. The steady cost in the 1,017-emitter cases was the prefix
kernel, roughly 9–10% of the frame, which warranted a direct-launch comparison.
The independent two-emitter quadrature passed on the same adapter.

The direct-launch prototype derives a tile grid by rounding each render
dimension up to a multiple of 16, then launches one callback at each tile's
original pixel origin. Both variants use the same score and shade passes,
visibility input, table layout and sample addresses. The GPU encodes 640
padded lanes at 257 × 145 and 1,216 at 513 × 289 for the direct prefix, compared
with 46,400 and 166,464 for the current prefix.

Each of three processes warmed each graph for 16 frames, then measured 80
frame pairs, alternating which graph ran first. Only the frame timer was
enabled in the paired comparison. A second diagnostic batch of 16 pairs
measured the prefix with pass timestamps. The sparse/sparse control ran
the same work in both graphs.

| Render extent | Emitters | Direct paired frame gain | Sparse/sparse paired frame gain | Sparse prefix ms | Direct prefix ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 257 × 145 | 2 | 4.18% to 7.36% | 0.54% to 10.19% | 0.092–0.122 | 0.022–0.029 |
| 257 × 145 | 1,017 | 6.06% to 7.93% | 1.37% to 3.71% | 0.487–0.522 | 0.276–0.306 |
| 513 × 289 | 2 | 4.80% to 9.33% | −0.80% to 0.66% | 0.279–0.328 | 0.023–0.031 |
| 513 × 289 | 1,017 | 6.86% to 7.50% | −1.19% to 1.61% | 0.716–1.416 | 0.179–0.428 |

Ranges span the three process medians. Frame gains are the medians of
per-pair savings as a percentage of the sparse frame. On the many-emitter
fixture, the direct launch improved the whole GPU frame beyond the observed
sparse/sparse variation at both extents. The small two-emitter frame gains
overlapped that control's variation.

The complete GPU tile buffers and raw linear accumulation matched byte for
byte after 96 samples at every paired extent. The comparison included full
and partial tiles, the 1,016-bin limit, the overflow bin, a zero-emitter case,
and positive-emitter uniform fallback through the undersized table. The
prototype also passed the independent two-emitter quadrature.

The same cooked ray package presented in the native Editor World viewport
on Metal with a cooked World containing 1,017 mesh emitters. The viewport
reported the hardware-ray generation as its presented generation. It
published a new frame after camera movement and presented the resized
273 × 161 target.

A standalone app built against the installed Profile SDK and activated the
same cooked ray package through `RenderGraphActivation::StageSelected`. At
257 × 145 and 1,017 emitters, the app recorded 64 GPU frames after 16 warmup
frames. The separately run direct and sparse routes had medians of 5.477 ms
and 5.460 ms, with p10–p90 ranges of 4.517–8.340 ms and 4.695–8.275 ms.
The paired benchmark above is the basis for the gain estimate. The app also
selected and drew its separately authored visibility-buffer raster package
automatically when its test capability profile reported no native ray
queries. The raster app's GPU frame median was 0.034 ms. The capability
profile was controlled at the SDK's ray query admission boundary on the same
Metal device.

The complete direct prefix interval, including the wrapper and publication,
accounted for at most 4.9% of a many-emitter frame at 257 × 145 and 2.9% at
513 × 289, using matching process medians. These are ceilings on the
possible gain from changing the serial bin loop. The prototype established
a launch-size effect. Loop-specific cost remains unresolved within that
envelope. The profiling decision stops at the direct launch. A
workgroup scan would need loop-specific evidence to justify comparing its
scratch and synchronization costs, and fusion depends on a qualifying scan
and observed scored-weight traffic.

## Resample many area lights with projected solid angle sampling

The **RIS + projected solid angle — many area lights** template
(`ris-projected-solid-angle`) estimates first-hit direct lighting from many
emissive triangles. It implements Ishaan Shah, Aakash KT and P. J. Narayanan,
[*Combining Resampled Importance and Projected Solid Angle Samplings for Many Area Light Rendering*, SIGGRAPH Asia 2023 Technical Communications](https://doi.org/10.1145/3610543.3626165),
with both sampling techniques of Christoph Peters,
[*BRDF Importance Sampling for Polygonal Lights*, ACM TOG 40(4), article 140, 2021](https://doi.org/10.1145/3450626.3459672).
It adds BSDF-hit MIS through a surrogate light density. The estimator, its
decisions and its random layout are owned by the
[many-area-light sampling review](../architecture/many-area-light-sampling-reference-review.md#template-ris-projected-solid-angle).
Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Ris --template ris-projected-solid-angle --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `RisProjectedSolidAngle` configuration. Its inputs and
outputs match the [MIS template](#compare-light-and-bsdf-sampling-with-mis): `scene`,
`view` and `color` in, a required `color` output and optional `lightSampling` and
`bsdfSampling` outputs.

Every pass selects the `ComputeBvh` traversal, so the package needs Metal or Vulkan
compute but no hardware ray tracing. Its registry requirement is
`compute-ray-tracing`. Browser execution is outside the graph ray profile.

The package has the MIS template's shape: one `primary` pass, a 32-byte hit record,
and three shade passes with their own **Accumulate → ToneMap → Export** chains.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeMultipleImportance` | Emission plus the resampled light strategy and one BSDF sample, MIS-weighted | `color` → `output` export |
| `shadeLight` | `ShadeLightSampling` | Emission plus the light strategy alone: Shah et al.'s estimator | `lightSampling` → `lightSamplingOutput` |
| `shadeBsdf` | `ShadeBsdfSampling` | Emission plus the BSDF sample alone | `bsdfSampling` → `bsdfSamplingOutput` |

The **light strategy** keeps `SelectLight`'s uniform category draw. Analytic lights
and the environment use `SampleIncidentLight`, as in the MIS template. When the draw
lands on a mesh emitter, the strategy works on the whole emissive set, chosen with
probability `P_E` (emitters over lights):

1. `MakeReceiverLightingFrame` looks up the receiver's specular LTC once, and sets
   the diffuse technique's albedo, clamped to 0.01 per channel.
2. `RIS_CANDIDATE_COUNT` candidates are drawn with `SelectEmissiveTriangle`. Each is
   weighted by its target `p̂ / p_src` and streamed through the weighted reservoir.
   The target `p̂` is the triangle's unshadowed LTC shading (constant emission
   luminance times the albedo-weighted diffuse and LTC integrals), and zero for a
   one-sided emitter seen from behind. By default (`RIS_TARGET` 1) the integrals
   are Stephen Hill and Eric Heitz's approximate horizon-clipped form factors,
   [*Real-Time Area Lighting: a Journey from Research to Production*, SIGGRAPH 2016 course](https://advances.realtimerendering.com/s2016/),
   with a defensive term that keeps the target positive wherever the triangle is
   above the horizon. That costs about a quarter as much per sample as the exact
   clipped integrals, with the same image error at equal samples
   ([measurements](../architecture/many-area-light-sampling-reference-review.md#approximate-target-measurements)).
   Only the selected triangle and a BSDF hit's triangle prepare exact polygons.
3. The selected triangle receives one diffuse projected-solid-angle sample and,
   unless its LTC-space clip is empty, one LTC sample. Peters' clamped optimal MIS
   weights them, with visibility estimate `PROJECTED_SOLID_ANGLE_MIS_VISIBILITY`.
4. Each direction is mapped to a point on the triangle. Emission maps and sidedness
   are evaluated there, and `TestVisibility` traces the shadow ray. Emissive NEE
   therefore costs up to two shadow rays.

The **BSDF strategy** is the MIS template's. RIS has no tractable density, so a BSDF
ray that reaches an emissive triangle uses a surrogate density. It is built from
`RIS_NORMALIZATION_CANDIDATE_COUNT` further, independent power-CDF draws
(`TryEnsureTargetTotalEstimate`) and capped by the triangle's chance of being a
candidate at all. The light group and the BSDF sample are weighted against each
other with the power heuristic, so the combined image converges to the same
integral as each strategy alone. The scene interface declares `surface_queries: 1`,
`visibility_queries: 2` and `polygonal_light_sampling: true`.

Before either strategy, `TryLoadShadingPoint` clips a front face's shading normal
to the hemisphere of the view direction with FoundationMath's
`ClipShadingNormalToOutgoingHemisphere`, as Peters' renderer does "to avoid black
pixels due to normal mapping" (§6.1). The receiver frame, both light techniques,
BSDF sampling and the BSDF use the clipped normal in all three passes, so they
still estimate one integral. The
[polygonal-light template](#compare-brdf-importance-sampling-for-polygonal-lights)
shares the function and its margin. The MIS template and RT1's reference path do
not clip: where a shading normal faces away from the view, their BSDF is zero.
Their images therefore differ from this template's only at normal-mapped pixels
and within 0.01 of the shading horizon.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `RIS_CANDIDATE_COUNT` | `8` | `1`–`32` | Candidates `M` per receiver |
| `RIS_NORMALIZATION_CANDIDATE_COUNT` | `4` | `1`–`16` | Normalization candidates `K` for the BSDF-hit density |
| `RIS_TARGET` | `1` | `0`–`1` | How the target evaluates its integrals: `1` Hill and Heitz's approximate form factors, `0` the exact clipped polygon integrals |
| `PROJECTED_SOLID_ANGLE_MIS_VISIBILITY` | `0.5` | `0`–`1` | Peters' `v`: `1` is the weighted balance heuristic, `0` the balance heuristic |

Settings never change the random layout. Dimensions 2–8 keep the MIS template's
meanings, so analytic, environment and BSDF draws are paired across the two
templates. The table is in `main_shaders/hit_record.slang` and in the review.

New shader programs have `RisProjectedSolidAngle`-prefixed IDs and sources under
`ris_projected_solid_angle/main_shaders/`. The settings join the manifest's Graph
settings, and existing values are kept. The shared ray technique is extended as for
the compute ray-tracing template, and it gains `polygonal_light_sampling`.

Scope and limits:

- Light samples do not apply the emitter's own alpha cutoff, because the scene
  interface has no alpha-acceptance query. This is the same as the MIS template.
- Emission maps are integrated but not importance sampled.
- The diffuse technique's albedo uses Schlick's reflectance at normal incidence.
- The fixed two-iteration inversion of Peters' sampler has a small backward error;
  a direction that misses its triangle in float32 contributes zero.
- §6.1 gives no margin for the clipped shading normal. Ludus keeps its cosine with
  the view direction at least 0.01 (`SHADING_NORMAL_MINIMUM_OUTGOING_COSINE`; after
  renormalizing, at least 0.01/√1.0001), because the BSDF is zero on the shading
  horizon.
- §6.1 does not discuss back faces. Only front faces are clipped, so a one-sided
  surface seen from behind stays black, as in the other templates. A normal clipped
  towards the viewer would light such a surface through itself.
- There is no indirect bounce and no reservoir reuse.

`ludus_render_graph_ray_tests` renders the template on Metal, with its compute BVH.
These cases run as their own CTest entry,
`ludus_render_graph_ris_projected_solid_angle_pixels`. The fixtures are:

- the glossy Cornell-box-style room under a sky;
- a room with sixteen small emitters whose power spans a factor of 64
  ([importable as a test scene](../architecture/scene-source-format.md#engine-test-scenes));
- a ceiling light with a 4 × 4 emission map, which is black on a quarter of its
  area, over rough dielectric surfaces;
- a two-sided emitter over minimum-roughness metal.

They check two properties:

- At 256 samples per pixel, all three outputs converge to the MIS template's
  light-sampling output within 2%. The exception is the two-sided case, where they
  are compared with its MIS output instead. There the light lies 2 cm below the
  ceiling, so area-uniform light sampling has unbounded variance and its 256-sample
  mean reads about 4% low.
- After 16 samples in the many-emitter room, the combined image has a lower mean
  squared error than the MIS template's, measured against a 1024-sample image of the
  MIS template with an independent seed. The error is measured on the tone-mapped
  image, about 0.0011 against 0.0025 on Apple M5. The decoded linear error is
  reported beside it but is dominated by pixels that see an emitter directly.

The opt-in `[.ris-projected-solid-angle-benchmark]` case of the same executable
compares this template with the MIS template at equal samples and at equal kernel
time. CTest does not run it. Its room has 3200 emissive triangles, and it has a
diffuse and a specular variant (both [importable as test scenes](../architecture/scene-source-format.md#engine-test-scenes)):

```bash
out/build/macos-clang-debug/modules/graphics/renderer/ludus_render_graph_ray_tests "[.ris-projected-solid-angle-benchmark]"
```

It reports kernel times, shadow rays per pixel, MAPE, linear RMSE and tone-mapped
error for each template. By default it measures two cooks of this template: the
exact target with `M = 32`, `K = 8`, and the defaults. To measure other settings in
the same run, list `RIS_TARGET:RIS_CANDIDATE_COUNT:RIS_NORMALIZATION_CANDIDATE_COUNT`
triples in the CMake cache variable `LUDUS_RIS_PROJECTED_SOLID_ANGLE_BENCHMARK_VARIANTS`
and rebuild; each triple cooks one more package:

```bash
cmake -S . -B out/build/macos-clang-debug \
  "-DLUDUS_RIS_PROJECTED_SOLID_ANGLE_BENCHMARK_VARIANTS=0:32:8;1:32:8;1:16:4;1:8:4"
```

The method and the recorded results are in the
[review's evidence](../architecture/many-area-light-sampling-reference-review.md#equal-time-benchmark)
and its [approximate target measurements](../architecture/many-area-light-sampling-reference-review.md#approximate-target-measurements).

`ludus_renderer_render_tests` runs the weights on the GPU. It checks that Peters'
weights and the light/BSDF split sum to one wherever a technique can sample, that
`Ẑ = 0` applies the inclusion cap, that an empty LTC clip leaves the diffuse
technique all the weight, and that the approximate target is positive wherever the
exact diffuse integral is.

A second test kernel draws 4096 receivers whose view lies below
the horizon of their shading normal, a quarter of them at the minimum roughness.
It clips each normal as `TryLoadShadingPoint` does (§6.1), and the test compares
the result with RT1's C++ twin of `projected_solid_angle_light.slang`:

- the clipped normal agrees with FoundationMath's C++ clip within 10⁻⁵ per
  component;
- the albedo luminances, the LTC's existence and both integrals agree, with
  integrals compared within 10⁻³ relative unless the larger of the CPU and GPU
  integrals is a sliver below 10⁻⁵;
- the diffuse density at the sampled direction agrees within 10⁻³, and the
  sampled direction's weights sum to one.

Without the clip every one of these receivers would be black. On Apple M5, 3121
see the triangle and 3055 take a sample. A minimum-roughness LTC density reaches
10⁶ per steradian and changes by its own magnitude within a degree, so the LTC
densities are compared by percentile: over 1549 directions the 99th percentile
relative difference is 5.4·10⁻⁴ (largest 2.3·10⁻³), and the test allows 10⁻³.
With both receivers in one kernel, Metal results varied between runs; as separate
kernels, each repeats bit for bit. Vulkan has not been run for this
template.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/ris_projected_solid_angle/main.lurender.json).

## Compare BRDF importance sampling for polygonal lights

The **Peters — BRDF importance sampling for polygonal lights** template
(`polygonal-light-sampling`) reproduces the comparison in Christoph Peters,
[*BRDF Importance Sampling for Polygonal Lights*, ACM TOG 40(4), article 140, 2021](https://doi.org/10.1145/3450626.3459672).
Every emissive triangle of the scene is shaded with his two techniques, and each
estimator that combines them is exported as its own image. Unlike the
[RIS template](#resample-many-area-lights-with-projected-solid-angle-sampling), it
enumerates the scene light list and shades every source. Mesh lights use Peters'
techniques on their emissive triangles. Directional, point, spot and environment
lights each use the scene's default incident-light proposal, shared across all
four outputs. The graph traces one shadow ray per contributing sample and computes
direct lighting only. Create it from
**New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Polygonal --template polygonal-light-sampling --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `PolygonalLightSampling` configuration, with `scene`,
`view` and `color` inputs, a required `color` output and optional
`balanceHeuristic`, `projectedSolidAngle` and `ltc` outputs.

Every pass selects the `ComputeBvh` traversal, so the package needs Metal or Vulkan
compute but no hardware ray tracing. Its registry requirement is
`compute-ray-tracing`. Browser execution is outside the graph ray profile.

Four compute passes share a 32-byte hit record, each with its own
**Accumulate → ToneMap → Export** chain. The first pass traces the camera ray and
records the hit for the other three, so all four shade the same point with the
same random numbers.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate (paper section) | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeClampedOptimalMis` | One projected-solid-angle and one LTC sample per triangle, combined by clamped optimal MIS (§4.3) | `color` → `output` export |
| `shadeBalanceHeuristic` | `ShadeBalanceHeuristic` | The same two samples with Veach's balance heuristic (Fig. 10b) | `balanceHeuristic` → `balanceHeuristicOutput` |
| `shadeProjectedSolidAngle` | `ShadeProjectedSolidAngle` | The projected-solid-angle sample alone (§3, Fig. 12l) | `projectedSolidAngle` → `projectedSolidAngleOutput` |
| `shadeLtc` | `ShadeLtc` | The LTC sample alone (§4.1) | `ltc` → `ltcOutput` |

For each receiver and each emissive triangle, `main_shaders/polygonal_light.slang`
follows the paper section by section:

1. FoundationMath's `ClipShadingNormalToOutgoingHemisphere`
   ([shading normal clipping](../modules/foundation/math.md#shading-normal-clipping),
   shared with the RIS template) clips the shading normal to the
   hemisphere of the view direction, as Peters' renderer does "to avoid black pixels
   due to normal mapping" (§6.1). The shading frame, both techniques and the BSDF use
   the clipped normal. `shade.slang` clips front faces only.
2. `MakePolygonalLightReceiver` builds the shading frame and looks up the specular
   LTC `M₁` with the receiver's `F0` from the renderer's
   [LTC table](ltc-table.md), which the technique's
   `scene_interface.polygonal_light_sampling` binds. The diffuse technique uses
   `M₀ = I` (§4.2).
3. `TryPreparePolygonalLight` clips the triangle to the horizon for projected
   solid angle sampling (§3, supplement A.1) and transforms it by `M₁⁻¹` before
   clipping it there for LTC sampling (§4.1). An empty LTC clip disables that
   technique. It computes Peters' coefficients `c_j = L_e a_j E_j` **per color
   channel**, with the diffuse albedo `a₀` clamped to 0.01 per channel (§4.2).
4. `TrySamplePolygonalLight` draws a direction with FoundationMath's
   [projected solid angle](../modules/foundation/math.md) or LTC sampler, evaluates
   both densities at the normalized direction and maps it to a point on the
   triangle.
5. `ComputePolygonalLightWeight` returns the estimator's weight per channel:
   `v·c_j p_j / Σ c_k p_k + (1 − v)·p_j / Σ p_k` for clamped optimal MIS,
   `p_j / Σ p_k` for the balance heuristic, and one for a single technique.
6. `shade.slang` evaluates the emission at the sampled point, including emission
   maps and sidedness, and traces the shadow ray with `TestVisibility`.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `PROJECTED_SOLID_ANGLE_MIS_VISIBILITY` | `0.5` | `0`–`1` | Peters' visibility estimate `v` (§4.3). `1` gives the weighted balance heuristic of §4.2 (Fig. 10c); `0` makes the color output equal to the balance-heuristic output |

The setting is the RIS template's, with the same meaning, so a project that
imports both shares one value. The random layout is in
`main_shaders/hit_record.slang`: dimensions 0–1 jitter the camera ray, and emissive
triangle `k` draws its projected-solid-angle sample at `2 + 4k` and `3 + 4k` and its
LTC sample at `4 + 4k` and `5 + 4k`. The single-technique outputs therefore reuse
the MIS outputs' samples. Non-mesh lights get slots after all triangles and
reuse the same sample across the four outputs. The environment reads offsets 1
and 2 in its slot. Directional, point and spot lights use no random draws.

All outputs reserve two shadow rays per emissive triangle and one per other light,
so they admit the same scenes. The technique declares `surface_queries: 1`,
`visibility_queries: 16` and `capture_visibility_queries: 256`. The random layout
holds up to 128 slots, one per emissive triangle or other source. For an
emissive-only scene this allows eight triangles in the viewport or 128 in a
capture. A scene beyond either bound shows the failure color. Reduce the number
of active light sources or emissive triangles to fit the linked budget.

Cost is linear in the number of lights. Each emissive triangle adds about 15 ns
per pixel per MIS sample on an Apple M5, so a capture near the 128-triangle limit
is slow at high resolution. For many lights, use the RIS template. The capture's
tiled submission, which keeps a long capture under the GPU timeout, is not
implemented yet; see the
[frame capture design](../architecture/render-graph-frame-capture.md#phase-4a-implementation-notes).

New shader programs have `PolygonalLight`-prefixed IDs and sources under
`polygonal_light_sampling/main_shaders/`. The setting joins the manifest's Graph
settings, and existing values are kept. The shared ray technique is extended as for
the compute ray-tracing template, and it gains `polygonal_light_sampling`.

Departures from the paper, also listed in `polygonal_light.slang`:

- Polygons are the scene's emissive triangles. A quad light is two triangles, each
  with its own pair of samples, where Peters samples the whole convex polygon.
- The diffuse albedo `a₀` is `baseColor · (1 − metallic) · (1 − F0)`, Schlick's
  reflectance at normal incidence for Ludus's Fresnel-weighted Lambert lobe. Peters
  uses the Frostbite BRDF's diffuse albedo.
- §6.1 gives no margin for the clipped shading normal. Ludus keeps its cosine with
  the view direction at least 0.01 (`SHADING_NORMAL_MINIMUM_OUTGOING_COSINE`; after renormalizing,
  at least 0.01/√1.0001), because the BSDF is zero on the shading horizon.
- §6.1 does not discuss back faces. Only front faces are clipped, so a one-sided
  surface seen from behind stays black, as in the other templates. A normal clipped
  towards the viewer would light such a surface through itself.
- A sampled direction that misses its triangle in float32 contributes zero.
- The non-mesh contribution uses the ordinary incident-light sampler. A camera
  ray that misses the scene shows the environment directly.
- Light samples do not apply the emitter's own alpha cutoff, as in the other
  templates.

The LTC output estimates mesh lighting only within the LTC's support: the LTC
can be zero where the BRDF is not (§4.1). The MIS outputs need the diffuse
technique for exactly this reason (§4.2). All four outputs estimate the same
non-mesh contribution.

Evidence:

- **CPU oracle.** `tests/polygonal_light_sampling_oracle.cpp` implements the same
  four estimators with FoundationMath's C++ primitives, the CPU LTC lookup and the
  RT1 reference BSDF, for one unoccluded triangle with constant emission.
- **Unbiasedness.** `ludus_renderer_tests` (`[polygonal-light-sampling]`)
  compares each estimator's mean over 65,536 oracle samples with a midpoint
  quadrature of the same integral over 512² subtriangles. Every channel agrees
  within four standard errors plus 0.2% for a rough dielectric, glossy metal with
  the triangle in its highlight, a two-sided triangle straddling the horizon
  with `v = 1`, and a normal-mapped receiver whose shading normal faces away from
  the view (cosine −0.28), which only §6.1's clip lights. A separate case checks
  the clip itself: a facing normal is unchanged, a normal facing directly away
  becomes the view direction, and a grazing one ends 0.01 inside the hemisphere. The LTC estimator is compared with the integral over the LTC's
  support. On the glossy case the variance is 0.087 for clamped optimal MIS, 0.34
  for the balance heuristic and 3.6 for projected solid angle sampling alone, the
  ordering of Peters' Fig. 10.
- **CPU and GPU parity.** `ludus_renderer_render_tests` runs
  `polygonal_light.slang` in a test kernel on 4,096 drawn receivers, materials and
  triangles, a quarter of them at the minimum roughness, and compares the raw
  linear radiance of all four estimators with the oracle. A quarter of the
  receivers have their view mirrored below the shading horizon, so the kernel and
  the oracle each clip the normal (§6.1); 980 receivers are clipped and 268 of them
  are lit. On Apple M5 the integrals and coefficients agree to a p99 relative
  difference of 5·10⁻⁵, the per-case radiance to p90 3.2·10⁻⁵ and p99 1.7·10⁻³,
  and the summed radiance to 6.4·10⁻⁴; the test allows 5·10⁻⁴, 10⁻⁴, 5·10⁻³ and
  2·10⁻³. LTC clips with an integral below 10⁻⁴ are slivers whose samples are not
  reproducible across precisions (Peters §3.7), so the estimators that use the LTC
  sample skip them, as FoundationMath's LTC parity test does. A sliver on either
  side counts: at the minimum roughness and a grazing view, the GPU finds LTC
  integrals of 10⁻¹³ to 10⁻¹⁰ where the oracle's clip is empty.
- **Template.** `ludus_render_graph_ray_tests` runs as its own CTest entry,
  `ludus_render_graph_polygonal_light_sampling_pixels`. At 256 samples per pixel,
  the clamped optimal MIS, balance-heuristic and projected-solid-angle outputs agree
  with the [MIS template](#compare-light-and-bsdf-sampling-with-mis)'s MIS output
  within 2% in a diffuse and a glossy-metal Cornell room (within 0.05% on Apple
  M5; both [importable as test scenes](../architecture/scene-source-format.md#engine-test-scenes)). The LTC output is not above it. At 16 samples in the glossy room, against a
  1024-sample image with an independent seed, the tone-mapped mean squared error is
  1.24·10⁻⁴ for clamped optimal MIS, 1.25·10⁻⁴ for the balance heuristic and
  1.46·10⁻⁴ for projected solid angle sampling alone; the test requires the first
  to be below the last. A room with 32 emissive triangles shows the failure color.
- **Occluded penumbra.** Like Peters' Fig. 10, a blue diffuse plane and a white
  glossy plane are lit by a rectangular emitter, and a wall casts a large penumbra
  over their lower halves ([importable as a test scene](../architecture/scene-source-format.md#engine-test-scenes)).
  The test renders the template and a test-only copy with
  `PROJECTED_SOLID_ANGLE_MIS_VISIBILITY = 1`, whose color output is the weighted
  balance heuristic (§4.2), at 16 samples with the same random numbers, and
  compares both with a 1024-sample clamped optimal MIS image of another seed. The
  three outputs that do not depend on `v` must match byte for byte. On Apple M5,
  over six seeds against a 4096-sample reference, the tone-mapped error of clamped
  optimal MIS was 0.63–0.67 times the weighted balance heuristic's in the diffuse
  plane's penumbra, 0.82–0.86 times in the glossy plane's, equal in the fully lit
  strip and 0.93–0.96 times over the image. Peters reports the same ordering with
  clamped pixels (RMSE 0.188 against 0.202). The test requires ratios below 0.8,
  0.95 and 1, each at least four seed-to-seed standard deviations away.
- **Not covered.** Vulkan has not been run; it first runs in batch CI. There is no
  textured-emitter or equal-time fixture. No GPU test shows clamped optimal MIS
  beating Veach's balance heuristic (`v = 0`): in the glossy room and in the
  occluded penumbra their errors agree within 1%, where Peters' Fig. 10 measures
  0.188 against 0.198.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/polygonal_light_sampling/main.lurender.json).

## Sample a directional luminaire with slice sampling

The **Steinberg — slice sampling a directional luminaire** template
(`slice-sampling-luminaire`) implements the direct-lighting application of Shlomi
Steinberg, *Slice Sampling: Importance sampling with an auxiliary map* (draft,
University of Waterloo), section 6. Some luminaires send different directions from
different parts of their exit surface, for example a steered LED panel or an
automotive lamp. Uniform area sampling then rarely finds the small panel regions
whose beams reach a given receiver.

Slice sampling turns the panel's own emission sampler, which is conditioned on a
panel point, into a direct-light proposal at an arbitrary receiver. No second,
receiver-conditioned sampler is trained. Create the template from
**New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Luminaire --template slice-sampling-luminaire --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `SliceSamplingLuminaire` configuration, with `scene`,
`view` and `color` inputs, a required `color` output and optional `sliceSampling`
and `uniformArea` outputs. Every pass selects the `ComputeBvh` traversal, so the
package needs Metal or Vulkan compute but no hardware ray tracing. Its registry
requirement is `compute-ray-tracing`.

**The luminaire.** The template lights the World with its **luminaires**: the
analytic panel of the draft's section 6.2, authored as World data and read by the
shaders from the scene. `main_shaders/luminaire.slang` defines its emission:

- **Shape.** A square exit surface split into 3 × 3 tiles.
- **Emission.** On tile *j* the radiance that leaves panel point *a* with
  emitted-direction slope *z* is a Gaussian per unit slope area,
  `L_o = scale · c_j · tint_j · N(z; M a + b_j, L_j L_jᵀ)`, as in the controlled
  experiment of section 6.4.
- **Per-tile tables.** Each tile has its own steering direction, width factors
  (0.8 to 1.2 times the beam width), strength `c_j` and RGB tint. The tints make
  each tile's footprint, and so each inverse branch of the seed map, visible on the
  receivers. The tables are part of the project-owned `luminaire.slang`.
- **Not geometry.** Camera rays do not see the panel and it does not occlude, but
  scene geometry between a receiver and the panel does.

**Add a luminaire to the World.** In a default World, choose
**Add World Preset → Luminaire**. It creates an entity with a `transform` and a
`luminaire` component, a 0.7 m panel facing down 2 m above the origin. Select it
in the entity list to outline the panel and its emission direction in the
viewport, and move or rotate it with the transform tools. The panel emits along
its Transform's −Z axis, like a light, and its tile columns run along +X. Its
scale must be 1. The inspector edits the component's properties:

| Property | Default | Range | Meaning |
| --- | --- | --- | --- |
| `enabled` | on | — | A disabled luminaire keeps its values and lights nothing |
| `halfExtent` | `0.35` m | `0.001`–`1000` | Half the side of the square panel |
| `radianceScale` | `6` | `0`–`1000000` | Multiplies every tile's radiance. It does not change the sampling densities |
| `beamWidth` | `0.02` | `0.001`–`1` | Gaussian width scale in slope units; the tiles' widths span 0.016–0.024 by default, as in section 6.4 |
| `beamSteering` | `0.12` | `0`–`2` | Slope offset of each tile's beams along its steering direction, a pinwheel around the panel center |
| `beamSpread` | `0.08` | `0`–`2` | Diagonal of `M`: the slope change per panel half extent |
| `beamTwist` | `0.04` | `0`–`2` | Off-diagonal of `M`: a rotational slope change per panel half extent |

A project-owned schema can declare its own luminaire component: bind it with a
`luminaire` role in `authoring/render.preview.json`, as
[the editor workspace guide](editor-workspace.md) describes for the other roles.
A World holds at most 8 enabled luminaires. With several, each sample chooses one
uniformly and divides by that probability.

The renderer carries luminaires as `graphics::renderer::PanelLuminaire` records in
`SceneShaderInputs::Luminaires`, beside the analytic lights. Scene shaders read
them with `GetLuminaireCount` and `GetLuminaireInfo`. Only shaders that read them
are lit by them: the raster, clustered and reference renderers, and the other
templates, ignore luminaires, and this template ignores the World's lights,
emitters and environment.

**Luminaire check.** While the template is on the viewport's output route, the
editor compares the World's luminaires with the World it renders. It warns when
the World has no enabled luminaire, or when no luminaire can light it: no World
geometry lies in front of the panel, the panel's center lies outside the World's
bounds, or the panel's side is under 5% of the bounds diagonal. A 0.7 m panel in
a 20 m corridor is about 3%, so it lights only a small patch. The warning appears
in the viewport status and as a **Renderer preview** row in the Error List. It
names the placement, the World's size, and how many emissive objects and lights
the template ignores.

In a default World, open the warning from the Error List to repair it. A
confirmation box offers **Add luminaire** for a World without one, or
**Fit luminaire** to move and resize the first one; **Cancel** is the default.
The fitted panel faces down, so its footprint lands in view. The editor traces the
viewport camera's view ray to the surface it looks at and anchors the panel 70% of
the way there. The panel hangs just under the first surface above that anchor, or
under the top of the World's bounds when nothing is above it. Its side is 30% of the World's smaller horizontal extent (at least 10%
of the bounds diagonal). The repair is one undoable World edit; save the World to
keep it.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `SLICE_DEFENSIVE_FRACTION` | `0.1` | `0`–`1` | Probability ε of the uniform-area component in the color output's defensive mixture (Eq. 15). `0` gives slice sampling alone; `1` gives uniform area |

Nonnegative spread and twist keep `det(I + hM) ≥ 1` at every receiver height
`h`, so no tile's beams focus into a caustic; the renderer admits only
nonnegative values. An edit to a luminaire's beam profile is the draft's "edit" of
section 6.4: slice sampling adapts at once, without a shader rebuild, because it
reads the emission profile itself rather than a table fitted to it.

Three compute passes share a 32-byte hit record, each with its own
**Accumulate → ToneMap → Export** chain. The first pass traces the camera ray and
records the hit for the other two.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeDefensiveSliceSampling` | Slice sampling with probability 1 − ε, uniform panel area otherwise, divided by the mixture density (Eq. 15) | `color` → `output` export |
| `shadeSliceSampling` | `ShadeSliceSampling` | Uniform-seed slice sampling alone (Algorithm 1) | `sliceSampling` → `sliceSamplingOutput` |
| `shadeUniformArea` | `ShadeUniformArea` | Uniform panel-area sampling, the baseline of section 6.4 | `uniformArea` → `uniformAreaOutput` |

`main_shaders/slice_sampling.slang` follows the draft. At a receiver of height
`h` and tangential position `s`, measured in panel half extents:

1. A uniform seed `u` is moved into the open interval (0, 1) and mapped to
   `η = Φ⁻¹(u)` with FoundationMath's
   [standard normal quantile](../modules/foundation/math.md#standard-normal-quantile).
   This is the slice transport of section 2.1.
2. On every tile `TrySolveSeedEquation` solves the 2 × 2 seed equation of
   Eq. (20), `(I + hM) z = M s + b_j + L_j η`. The solution is a regular root only
   if its panel point `a = s − hz` lies on tile *j*. Enumerating the nine tiles
   therefore finds every root, with no iterative solve and no missed branch
   (section 6.2).
3. Each root has the branch weight `ω_j = c_j / |det(I + hM)|` (Eq. 9).
   `ComputeSeedWeight` sums the weights into `W(u)`. A seed with no root is a null
   outcome that contributes zero; it is kept, not retried (section 4.1).
4. One root is chosen with probability `ω_j / W`. Its density per unit slope area
   is `q = f / W` (Eq. 13), and solid angle at the receiver is
   `(1 + |z|²)^(−3/2)` per unit slope area. The guide `f` equals the radiance up to
   the tile's tint, so every root of a seed has the same weight and the estimate
   is `scale · tint_j · (1 + |z|²)^(−3/2) · W`.
5. `shade.slang` multiplies by the BSDF and the receiver cosine and traces one
   shadow ray to the exact panel point with `TestVisibility`.

Uniform-area sampling is evaluated in the area measure (`L_o cos A / d²`), not
through the slope Jacobian, so its agreement with slice sampling checks that
Jacobian. The defensive mixture evaluates the slice density of an area sample by
replaying its seed: `η = L_j⁻¹(z − M a − b_j)`, then `W` over the tiles
(section 5). Uniform seeds cannot reach receivers that only far Gaussian tails
light, the support failure of section 6.4. Those receivers stay unlit in the
`sliceSampling` output, and the mixture restores them.

The random layout is in `main_shaders/hit_record.slang`:

- dimensions 0 and 1 jitter the camera ray;
- 2 chooses the mixture component;
- 3 and 4 are the slice seed, and 5 chooses its root;
- 6 and 7 are the panel-area sample;
- 8 chooses one of several World luminaires.

The single-strategy outputs read only their own dimensions, so they share samples
with the mixture. The technique declares `surface_queries: 1` and
`visibility_queries: 1`.

New shader programs have `SliceSampling`-prefixed IDs and sources under
`slice_sampling_luminaire/main_shaders/`. The setting joins the manifest's Graph
settings, and existing values are kept.

Departures from the draft, also listed in `slice_sampling.slang`:

- The luminaire is the analytic panel of section 6.2, not a measured or learned
  fixture. It has no internal optics, and each tile's radiance is the guide
  itself, tinted.
- The tile tables are this template's own. The draft does not publish section
  6.4's parameters.
- Scene lights, mesh emitters and the environment do not light surfaces. A camera
  ray that misses the scene shows the environment.

Evidence:

- **Estimators.** `ludus_renderer_render_tests` (`[slice-sampling-luminaire]`)
  runs `slice_sampling.slang` in a test kernel at eight unoccluded receivers under
  two emission profiles of the Cornell room's luminaire. One is a new World
  luminaire's default; the other has no spread or twist,
  which gives a piecewise-constant auxiliary map with jumps, as in the draft's
  running example. Each case draws 262,144 samples of every proposal.
  The checks:
  - **Unbiasedness.** Slice sampling and the defensive mixture estimate the same
    unoccluded irradiance as uniform panel area within five combined standard
    errors (Proposition 1, Eq. 15). Uniform panel area is evaluated in the area
    measure, without the slope Jacobian.
  - **Normalizer.** The seed weight `W` and `f / b` under uniform area estimate
    the same normalizer `Z` (Eq. 14).
  - **Replay.** Replaying a slice sample's seed from its slope reproduces its
    `W` (section 5).
  - **Variance.** Uniform panel area's relative variance must be at least 10
    times the mixture's. It must be at least 50 times slice sampling's for
    receivers inside a footprint, and 10 times near an edge, where null seeds
    add variance.

  On Apple M5, all 16 cases agree and no replay differs. Lit receivers inside a
  footprint have a relative variance of 0.005–0.28 for slice sampling and
  0.11–0.41 for the mixture, against 23–96 for uniform area. Near a footprint's
  edge in the second profile, 57% and 82% of seeds have no root, and slice
  sampling's relative variance rises to 1.3 and 4.8, against 58 and 131. The
  test takes under a second.
- **Template.** `ludus_render_graph_ray_tests` runs as its own CTest entry,
  `ludus_render_graph_slice_sampling_luminaire_pixels`, in the Cornell room,
  whose scene authors a 0.7 m luminaire facing down at `y = 0.97`, just below the
  ceiling light. It checks that the template's three passes are compute-BVH ray
  passes with their own accumulation, and that no pixel shows the failure color.
  - **Means.** At 256 samples per pixel, the slice-sampling output must agree
    with the defensive mixture within 2%. Uniform area must agree within 15%,
    because tone mapping its still-noisy running means is biased. On Apple M5
    they agree within 0.05% and 0.4%.
  - **Error.** At 16 samples, against a 1024-sample image with an independent
    seed, the tone-mapped mean squared error is 3.8·10⁻⁴ for the mixture,
    3.4·10⁻⁴ for slice sampling and 6.2·10⁻³ for uniform area. The test
    requires both slice-sampling outputs to be at least four times lower.
  - **Scene data.** Without a luminaire only the ceiling light's own emission is
    seen. A luminaire moved onto the red left wall, facing the green wall, lights
    that wall instead of the floor, and two luminaires light the room more than
    either alone.
- **Editor.** `ludus_editor_tests` checks that the **Luminaire** preset reaches
  the scene with its Transform's frame and the schema's beam profile, survives
  imported-scene composition, outlines its panel, and moves with the viewport
  gizmo as one undoable edit. The luminaire check's tests cover a missing,
  misplaced and undersized panel and the fitted repairs.
- **Not covered.** Vulkan has not been run; it first runs in batch CI. There is no
  equal-time comparison and no comparison with tabulated or learned
  receiver-conditioned samplers, the draft's section 6.5. The exact mixture of
  tile-truncated Gaussians that section 6.4 prefers for this panel is not
  implemented. The path-space fixture from section 7 is a
  [separate template](#preview-two-rough-reflections-with-slice-sampling).

See the canonical
[package](../../modules/graphics/renderer/render_graphs/slice_sampling_luminaire/main.lurender.json).

## Preview two rough reflections with slice sampling

In **Renderer → New Render Graph → Template**, choose **Rough pair slice
sampling — analytic fixture**. The graph opens on **Default**, which reuses
cached paths across horizontal receiver pairs. Use the configuration picker
to select **FreshSlice** and compare with one fresh draw per receiver.
The CLI equivalent is:

```bash
ludus render-graph new graphs/RoughPair --template rough-pair-slice --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. The template requires Metal or Vulkan compute.
It runs on a built-in analytic fixture with a fixed light endpoint and two
rough patches. The image is a grid of receiver integrals. World geometry,
materials, lights and camera pose are outside this fixture. Each configuration
accumulates up to 4096 samples before tone mapping, at one quarter of the
drawable width and height by default.

To reuse the cached configuration in another graph, find the same entry
in **Quick Add** or **Apply Configuration Template**. Wire a **Scene**,
**View**, and **ColorTexture** into the imported subgraph. Send its `color`
output through **Accumulate → ToneMap** to an **Export**. The Scene and View
ports are required by the scene compute profile. The first pass fills a
target-sized path buffer, and the second uses its own path and one shifted
neighbor path with balance MIS. The last column of an odd-width target
uses fresh slicing. Edit the analytic fixture in
`main_shaders/rough_pair_transport.luslh` in the generated package.

Use **Capture** in the **Reference** window to read the linear estimate for either graph
configuration. The [CPU/GPU benchmark](benchmark-scenes.md#coupled-two-rough-reflection-sampler)
shares the transport code. Its equal-time measurements use a workgroup
cache. The authored graph uses two ordered passes and a graph Buffer, so
those timings do not measure this template's dispatch or buffer costs.

## Sample lights along lines

The **Line sampling — visible chords of area lights** template (`line-sampling`)
estimates first-hit direct lighting from emissive triangles with one line sample
instead of one point sample. It is the surface-area line estimator of Niels Billen
and Philip Dutré,
[*Line Sampling for Direct Illumination*, Computer Graphics Forum 35(4), EGSR 2016](https://doi.org/10/f84z2h),
in the joint-density form of Katherine Salesin and Wojciech Jarosz,
[*Combining Point and Line Samples for Direct Illumination*, Computer Graphics Forum 38(4), EGSR 2019, pp. 159–169](https://doi.org/10.1111/cgf.13779),
section 4. Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Lines --template line-sampling --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `LineSampling` configuration. It has the `scene`,
`view` and `color` inputs of the
[compute ray-tracing template](#use-the-compute-ray-tracing-template), a required
`color` output and an optional `visibleFraction` output.

Every pass selects the `TriangleLoop` traversal, so this is a compute ray-tracing
package: it needs Metal or Vulkan compute but no hardware ray tracing. Its registry
requirement is `compute-ray-tracing`, shown as "Metal or Vulkan compute".

It reuses the compute ray-tracing template's `primary` pass and 32-byte hit
record, then runs two shade passes over every pixel. Both read the random
dimensions `[2, 7)`: light selection, three light-shape coordinates, then the
position along the chord. `shadeVisibleFraction` reads the first four only, so it
builds the same chord as `shade` for every sample.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeLineSampling` | Emission plus one line sample in direction `U` | `color` → `output` export |
| `shadeVisibleFraction` | `ShadeVisibleFraction` | The same chord's visible fraction `L_visible / c`, as gray | `visibleFraction` → `visibleFractionOutput` |

Each output has its own **Accumulate → ToneMap → Export** chain in the main graph.
The viewport shows `color` by default; choose `visibleFractionOutput` in its output
selector to see where the query finds penumbra and umbra. Accumulated,
`visibleFraction` is the mean visible fraction of the chords, between 0 and 1. It is
**not radiance**: it is 1 where the selected emitters are unoccluded and 0 in umbra,
and it is 0 for non-mesh lights. ToneMap still applies to it, so decode the export
before reading values.

The **line strategy** in `main_shaders/line_sampling.slang`:

1. selects a light with `SelectLight` and draws an area-uniform point on it with
   `SampleIncidentLight`;
2. for a mesh light, forms the chord of that point's triangle along the triangle's
   first edge (`U`), with length `c`;
3. finds the chord's visible intervals with `FindVisibleLineIntervals`;
4. draws a point uniformly by length over them, or contributes zero when none
   remain;
5. weights it by the joint area density `P(light) * c / (A_light * L_visible)`,
   converted to solid angle, where `A_light` is the emitter's area and `L_visible`
   the visible length.

The area point already has chord-offset density `c / A_T`, so no extra inversion is
needed. With no occluder the density equals `EvaluateLightPdfSolidAngle` for the
same point. If the result reports masked occluders, the drawn point is confirmed
with `TestVisibility`. A directional, point, spot or environment light keeps the
ordinary point proposal and its shadow ray. A receiver in an emitter's own plane
receives nothing from it. A chord shorter than `SCENE_UNIT_TOLERANCE`, which the
line query rejects, is not queried and contributes nothing either. An example is
the zero-length chord through a vertex where the line leaves the triangle at once.
Emission is evaluated at the drawn point, so textured
emission is integrated but not importance sampled. There is no indirect bounce.

Steps 2 and 4 use the scene interface's emitter chords (`emitter_chord.slang`),
which the [point-and-line template](#combine-point-and-line-samples) shares.
`TryMakeSceneEmitterChord(triangle, barycentric, alongWorld, chord)` builds the
`SceneEmitterChord` through a point along a direction in the triangle's plane, as a
`LineSegment` for `FindVisibleLineIntervals` with its end barycentrics and length.
It fails for an invalid or degenerate triangle. `IsSceneEmitterChordQueryable`
rejects a chord shorter than `SCENE_UNIT_TOLERANCE`, and
`GetSceneEmitterChordBarycentric(chord, t)` maps a chord parameter back to the
triangle. `EmitterLineProposal` records one line strategy's draws.

The scene interface declares `surface_queries: 1` (the primary hit),
`visibility_queries: 1` (a masked confirmation or a non-mesh shadow ray) and
`line_queries: 1`. The template has no Graph settings.

New shader programs have `LineSampling`-prefixed IDs (`LineSamplingPrimary`,
`LineSamplingShadeLineSampling`, `LineSamplingShadeVisibleFraction`) and sources
under `line_sampling/main_shaders/`. The shared ray technique is extended as for
the compute ray-tracing template, and its `line_queries` rises to at least 1.

Scope and limits. Lines are chords of one emitter triangle in one direction;
chords across coplanar triangles and the paper's solid-angle strategy are not part
of this template. The paper's second line direction and MIS with BSDF samples are in
the [point-and-line template](#combine-point-and-line-samples). Line queries walk
the packed BVH ([Find the visible parts of a segment](render-graph-scene-shaders.md#find-the-visible-parts-of-a-segment)),
but the template's rays use `TriangleLoop`, which scans every triangle, so for large
scenes set each pass's `invocation.traversal` to `ComputeBvh`.

`ludus_render_graph_ray_tests` renders the template in the Cornell-box-style room on
Metal with the triangle loop:

- `color` converges to the light-sampling output of the
  [Veach and Guibas template](#compare-light-and-bsdf-sampling-with-mis), cooked with
  every pass on the triangle loop, within 2% at 256 samples per pixel;
- `visibleFraction` is 1 on a fully lit floor region and 0 in the umbra of the
  block;
- both outputs are byte-identical, after one sample and after 64, to the template
  cooked with `line_traversal` `"TriangleLoop"`.

The query itself is tested against analytic intervals by the
[line visibility fixture](../../tests/sdk_consumer/rg2/line_visibility/main.lurender.json),
under both ray strategies and both line traversals, whose readouts must agree byte
for byte. Vulkan has not been run for this template.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/line_sampling/main.lurender.json).

## Combine point and line samples

The **Salesin & Jarosz — point and line samples with MIS** template
(`salesin-jarosz-lines`) combines BSDF samples with line samples in two directions
by multiple importance sampling. It follows Katherine Salesin and Wojciech Jarosz,
[*Combining Point and Line Samples for Direct Illumination*, Computer Graphics Forum 38(4), EGSR 2019, pp. 159–169](https://doi.org/10.1111/cgf.13779),
section 4.2: a line sample is a point sample with the joint density
`p(u, v) = p(v) p(u | v)`, so it can be weighted against any other point
strategy. The weights are the balance and power heuristics of
[Veach and Guibas](#compare-light-and-bsdf-sampling-with-mis), and each line is the
surface-area line estimator of [the line-sampling template](#sample-lights-along-lines).
Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/PointLine --template salesin-jarosz-lines --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `PointLineMis` configuration. It has the `scene`, `view`
and `color` inputs of the
[compute ray-tracing template](#use-the-compute-ray-tracing-template), a required
`color` output and optional `lineSampling` and `pointSampling` outputs. Every pass
selects the `TriangleLoop` traversal, so the package needs Metal or Vulkan compute
but no hardware ray tracing (registry requirement `compute-ray-tracing`).

It reuses the `primary` pass and 32-byte hit record, then runs three shade passes
over every pixel. All three read one random layout:

| Dimensions | Draws |
| --- | --- |
| 2–5 | line `U`: light selection and three `SampleIncidentLight` shape coordinates |
| 6 | line `U`: position along the visible intervals |
| 7–10 | line `V`: light selection and three shape coordinates |
| 11 | line `V`: position along the visible intervals |
| 12–14 | `SampleStandardBsdf`: lobe, radius and angle |

`shadePoints` draws its area-light point from dimensions 2–5, so its point is the
one that seeds the `U` chord in the other passes, and every image shares the same
BSDF samples.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeMultipleImportance` | Emission plus a BSDF sample, a line `U` sample and a line `V` sample, each weighted against the other two | `color` → `output` export |
| `shadeLines` | `ShadeLineSampling` | Emission plus the two line samples, each weighted against the other | `lineSampling` → `lineSamplingOutput` |
| `shadePoints` | `ShadePointSampling` | Emission plus a BSDF sample and an area-light point sample, each weighted against the other | `pointSampling` → `pointSamplingOutput` |

Each output has its own **Accumulate → ToneMap → Export** chain. The viewport shows
the combined image first; choose `lineSamplingOutput` or `pointSamplingOutput` in
its output selector to compare. `pointSampling` is the
[Veach and Guibas](#compare-light-and-bsdf-sampling-with-mis) estimator with the
light strategy drawing area points, so it is the baseline the line samples improve
on.

**Line strategies.** `main_shaders/line_sampling.slang` extends the line-sampling
strategy to two directions on the selected emitter triangle `T`: `U` along its first
edge and `V = cross(n, U)` across it, in its plane. Each draws a chord through an
area-uniform point, finds the chord's visible intervals with
`FindVisibleLineIntervals`, draws a point uniformly by length over them and weights
it by the joint density `P(light) * c / (A_light * L_visible)`, converted to solid
angle. `EvaluateLineDensity` gives a strategy's density at a point drawn by another
strategy: it builds the chord through that point in its own direction, runs a line
query, and returns the joint density if the point lies in a visible interval and
zero otherwise. A sample therefore costs a line query for each other line strategy
that weights it. With no occluder both densities equal `EvaluateLightPdfSolidAngle`
for the same point. A chord shorter than `SCENE_UNIT_TOLERANCE` is never queried.
Its strategy proposes nothing there, and its density there is zero. An example
is the zero-length `V` chord through a vertex with an acute angle, which an area
point reaches when its radial draw is exactly zero. BSDF sampling still covers
those points in `color`.

**Weights.** `ComputeMisWeight(sampledDensity, otherDensity0, otherDensity1)` in
`main_shaders/multiple_importance.slang` calls FoundationMath's
[`ComputeMultipleImportanceWeight`](../modules/foundation/math.md#multiple-importance-sampling-weights). It is `p_s^β / (p_s^β + p_0^β + p_1^β)`, with
β = 1 for the balance heuristic and `POINT_LINE_MIS_POWER_EXPONENT` for the power heuristic. A
zero other density drops that strategy: `shadeLines` and `shadePoints` pass zero for
the strategy they omit, and a line strategy has zero density at a point that its
chord query finds occluded. For finite positive densities the three weights sum to
one, so the combined image converges to the same result as each other output.

**Other lights.** A directional, point, spot or environment light keeps the ordinary
point proposal in both line strategies, with its own density. The two line
strategies then propose such a sample with the same density, so each takes half of
it; BSDF sampling never reaches a delta light, and reaches the environment with
`EvaluateEnvironmentPdfSolidAngle`. A sample that crosses alpha-tested triangles is
confirmed with `TestVisibility`, as in the line-sampling template.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `POINT_LINE_MIS_HEURISTIC` | `0` (balance) | `0`–`1` | `0` balance, `1` power |
| `POINT_LINE_MIS_POWER_EXPONENT` | `2` | `1`–`16` | Exponent β of the power heuristic |

Graph settings are shared by every configuration in a package, so these names carry the
template's prefix. The Veach & Guibas template's `MIS_HEURISTIC` has a different range
(`0`–`3`), and Apply Configuration Template rejects two definitions of one setting, so
both templates can be applied to the same package. Packages that imported this template
before the rename keep their copied sources and settings and build unchanged.

Balance is the paper's choice. Change the settings in Properties or with the
canvas's **Edit Graph Settings...** action. A value outside its range is rejected
when the package is built.

**Budgets.** Passes in one sequence share a scene interface, which declares the
maximum over the passes:

| Pass | Surface | Visibility | Line |
| --- | --- | --- | --- |
| `shade` | 1 | 2 | 6 |
| `shadeLines` | 0 | 2 | 4 |
| `shadePoints` | 1 | 1 | 0 |
| declared | 1 | 2 | 6 |

The two visibility queries are a masked confirmation or a non-mesh shadow ray, one
per line strategy. The six line queries in `shade` are each line sample's own chord,
the other direction's density at its point, and both densities at an emitter a BSDF
sample reaches.

New shader programs have `PointLine`-prefixed IDs (`PointLinePrimary`,
`PointLineShadeMultipleImportance`, `PointLineShadeLineSampling`,
`PointLineShadePointSampling`) and sources under `salesin_jarosz_lines/main_shaders/`.
The MIS settings join the manifest's Graph settings, and the shared ray technique's
`visibility_queries` and `line_queries` rise to at least the template's.

`ProposeLine` and `EvaluateLineDensity` run their line queries in `[noinline]`
functions that take the query context by value and return it through an `out`
parameter. Inlined at every call path, the ten line queries of the three shade
passes made the merged Metal stage exceed the 2 MiB generated-artifact limit. Slang
inlines a `[noinline]` function that has an `inout` parameter, so keep that shape if
you add another query site.

Scope and limits. Lines are chords of one emitter triangle; chords across coplanar
triangles, the paper's solid-angle line strategy (which needs parallelogram
emitters) and its discontinuity-smoothing heuristic (which needs stratified
samples) are not part of this template. Line samples cost line queries. Those walk
the packed BVH, but the template's rays use `TriangleLoop`, so for large scenes set
each pass's `invocation.traversal` to `ComputeBvh`. There is no indirect bounce.

`ludus_render_graph_ray_tests` renders the template on Metal with the triangle loop:

- A [weights and densities fixture](../../tests/sdk_consumer/rg2/point_line_densities/main.lurender.json),
  which includes the template's own `line_sampling.slang` and
  `multiple_importance.slang`, checks that the three weights sum to one over
  densities from zero to 1e12, under both heuristics, including a delta light
  shared by the two line strategies. With no occluder, each line strategy's density
  at an area point equals `EvaluateLightPdfSolidAngle` within the test's 1e-5
  relative tolerance (largest measured difference 9.6e-7). Chords through the
  light triangle's vertices raise no failure, and a rejected chord has zero
  density.
- In the Cornell-box-style room, where the block casts a penumbra from the
  two-triangle quad light, `color`, `lineSampling` and `pointSampling` converge to
  one mean within 2% at 256 samples per pixel under both heuristics, and match the
  light-sampling output of the Veach and Guibas template.
- With an analytic point light and a constant sky instead of the ceiling light, the
  three outputs converge to one mean in the same way.
- After 16 samples per pixel, `color` has less than half the mean squared error of
  `pointSampling` in the penumbra on the floor, against an independently seeded
  1024-sample image. The test reports the GPU time of each pass beside it. Line
  samples cost line queries, so this is an equal-sample comparison and supports no
  speed claim.
- All three outputs are byte-identical, after one sample and after 64, to the
  template cooked with `line_traversal` `"TriangleLoop"`.
- At equal GPU time the result reverses on this 14-triangle room. A `color` sample
  (primary plus `shade` pass) cost 6.4-6.6 times a `pointSampling` sample (primary
  plus `shadePoints`). With 102-106 samples in the time of 16, `pointSampling`
  reached a penumbra mean squared error of 9.9e-5, against 3.05e-4 for `color`.
  The hidden test `[.point-line-performance]` repeats this measurement.
- On the 500,000-triangle Sponza export under a 6 m square light, with every pass
  on `ComputeBvh`, a `color` sample cost 23-30 times a `pointSampling` sample in
  three runs. Line queries took most of that time. At equal GPU time
  `pointSampling` reached 7-9% of `color`'s penumbra mean squared error, against
  a 32,768-sample reference. The hidden test
  `[.point-line-large-scene-performance]` repeats this measurement. The
  [point-and-line design](../../.kiro/specs/point-line-direct-lighting/design.md#5-large-scene-equal-time-measurement)
  records the setup, the device and the clock variation. These two scenes on one
  Metal device support no general claim.

A masked occluder cannot be tested yet, because render-graph scenes cannot hold
alpha-tested triangles. Vulkan has not been run for this template.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/salesin_jarosz_lines/main.lurender.json).

## Sample one more vertex with a geometry hierarchy

Create **One-more-vertex NEE — hierarchical geometry sampling** in the editor's
New Render Graph dialog, or insert the same configuration through the canvas's
Add Configuration Template menu. Both routes copy the editable shaders into the
project. The CLI uses the same sources:

```bash
ludus render-graph new graphs/Indirect --template one-more-vertex-nee \
  --output offscreen --renderer-static --profiles metal
```

Use `--profiles spirv` for Vulkan. Every pass selects `ComputeBvh`; native ray
tracing is unnecessary. The graph renders the selected World's current geometry,
materials, emitters and camera. It exports **output** (balance MIS),
**geometrySamplingOutput** (geometry sampling alone) and **bsdfSamplingOutput**
(BSDF continuation followed by NEE). All three estimate the same bounded integral:
visible surface emission, direct mesh-emitter lighting and indirect mesh-emitter
lighting through exactly one additional scattering surface. Primary misses are
black. Reflection is one-sided: incoming and outgoing directions must lie above
the authored geometric normal. Emission retains its authored sidedness. Longer paths, environment/analytic illumination, particle-tracer sensor
connections, transmission, participating media and coated-diffuse internal walks
are outside this profile. Unsupported lighting and encountered coatings report a
failed pixel with a repair instruction; they never select a different integrator.

Thanks to Jorge Garcia-Pueyo, Nestor Monzon, Adrian Jarabo and Adolfo Muñoz,
[*One-more-vertex Next-Event Estimation with Hierarchical Geometry Sampling*,
Computer Graphics Forum, EGSR 2026](https://doi.org/10.1111/cgf.70539),
sections 4–5, equations (2), (8–9), (14), (17), (19–21) and Table 1.
This is an independent implementation of the paper's surface-path construction.
The authors' implementation is linked from their
[project page](https://graphics.unizar.es/projects/OneMoreVertex26/).

The **prepare** pass reuses the renderer's spatial SAH BVH and aggregates each
node's triangle area, centroid, full second moment, geometric-normal first moment,
base color, metallic fraction, roughness and specularity. Moments use coordinates
relative to the scene-bounds centre. Statistics are cached by scene generation;
a camera or seed change reuses them, while a material or geometry generation
change rebuilds them. A new/resized buffer is zero-initialized. Preparation writes
its valid header last, and the ordered Buffer edge publishes it to shading.
There is no CPU transport or per-bounce readback. The first GPU invocation performs
the bottom-up preparation serially, once per scene generation; this is a setup
cost, and large dynamic scenes require further performance work.

At each shading vertex, the sampler first chooses a mesh emitter uniformly and
then a point by area within that emitter. A stochastic root-to-leaf walk chooses
children from endpoint-dependent importance weights. It samples triangles in a
leaf proportional to area, then points uniformly on the selected triangle. The
area density is the product of every branch probability divided by the leaf's
area. The cached triangle-to-leaf map evaluates that same density for a BSDF hit.
The competing BSDF proposal is converted to area measure with
`pdfSolidAngle * abs(dot(normalGeometric, directionToReceiver)) / distanceSquared`.
The emitter density is shared by both strategies and cancels in the MIS weights.
Direct paths are added once, separately from these two-scattering paths.

The importance proxy follows equation (21) with spatial Gaussian points, diffuse
normal statistics and a harmonically convolved vMF specular lobe. Deliberate
implementation differences affect variance, not the evaluated transport integral:

- Seven spatial points use a Cholesky covariance square root instead of principal
  eigenvectors. Singular planar/linear distributions are supported. If raw-moment
  cancellation prevents correlated factorization, the proxy uses the diagonal
  covariance. Exact transport uses real triangles; density evaluation reuses the same branch weights as sampling.
- The diffuse normal integral uses twelve deterministic vMF quadrature samples
  instead of the authors' fitted polynomial. Normal concentration uses a bounded
  rational inverse of the mean-resultant mapping. Near-aligned normals cap at
  concentration 10,000. Typed conductor importance uses metallic/color statistics;
  actual transport evaluates the conductor's complex-IOR BSDF.
- Material statistics sample each triangle at its centroid; actual shading,
  normal maps, emission maps and visibility use the sampled endpoint. Sampled
  intermediate/emitter endpoints test alpha coverage themselves; uncovered samples
  remain zero events without retries. The proxy
  omits visibility, as the paper does. Both connection segments receive actual
  shadow tests; a BSDF-traced first segment is already visible.
- Leaves use a bounded area scan instead of an alias table. The renderer's leaves
  contain at most four triangles. A small additive weight and bounded nonzero
  branch probabilities preserve support when a proxy is dark or poorly fitted.

Graph settings are available in Properties and the canvas's **Graph Settings**
menu, with the same undo/save behavior:

| Setting | Meaning |
| --- | --- |
| `OMV_DEFENSIVE_WEIGHT` | Positive minimum importance per square world unit; default `1e-6` |
| `OMV_FAR_SOLID_ANGLE` | Use one mean point when the bounding sphere is below this solid angle at both endpoints; default `0.1` sr, zero disables the shortcut |
| `OMV_OUTPUT_COMPONENT` | `0` total, `1` visible emission, `2` direct, `3` two-scattering indirect; applies to all three exports before accumulation and tone mapping |

The MIS pass traces both proposals once and publishes geometry-only and BSDF-only
comparison values to a second, automatically sized Buffer (64 bytes per pixel).
The comparison passes validate scene generation, sample, extent and producer
failure before returning those records. They issue no further rays.

The library's **hierarchy** Buffer defaults to 64 MiB. Required bytes are
`16 + 128 * nodeCount + 16 * triangleCount`, covering its generation header,
eight 16-byte statistic words per BVH node and triangle-to-leaf map. Insufficient
capacity rejects preparation and shading explicitly. Increase that Buffer's
**Bytes** through node Details or Properties, within device storage limits, or
reduce scene geometry. Rebuild to prepare new statistics. No triangles are
silently dropped. The shader interface budgets two surface and four visibility
queries per invocation: camera, BSDF continuation, direct shadow, two geometry
connection segments and the BSDF continuation's NEE shadow.

The renderer's `[one-more-vertex-nee]` regression compares raw linear GPU outputs
for all three estimators against an independently executable CPU HGS oracle on
matched Cornell-box inputs (diffuse, legacy metallic/roughness and rough conductor),
with two seeds, including fixed-mip color/surface/emission maps and alpha masks
on the second seed, 24×16 pixels and 128 samples per
pixel. Emission/direct/indirect/total means use absolute `0.025` plus relative
`8%` channel tolerance. PDF integration checks normalization. These are statistical
fixture tolerances; they do not establish the paper's convergence speedups or
qualification on every backend. No denoising or temporal reuse enters comparison.
Local validation passed on 2026-11-02 with Apple M5, macOS 26.6, Metal and pinned
Clang 23.1.3. The GPU-free `ludus_one_more_vertex_oracle_tests` additionally checks
sparse-reflector variance (geometry sampling below one quarter of BSDF variance)
and that uncovered sampled reflectors remain null events with fixed-mip maps;
its sampling/Gaussian sources pass ASan/UBSan. Vulkan execution remains a batch
qualification task; this local evidence does not qualify that backend.

## Use the Rao-Blackwellized MH template

Choose **Rao-Blackwellized MH and Jump Restore light transport** in the new-graph picker or the
canvas **Apply Configuration Template** menu. The CLI equivalent is:

```bash
ludus render-graph new graphs/Metropolis --template rao-blackwell-mh --output offscreen \
  --renderer-static --profiles metal
```

Use `spirv` for Vulkan. The `RaoBlackwellMh` library accepts `scene`, `view` and
`color`. Its main `color` output is the paper's practical RB estimator; optional
`standard` and `wasteRecycling` outputs expose the corresponding MH baselines.
The optional `jumpRestore` output adds Jump Restore RB beside these three MH
outputs in the default configuration. New-graph and CLI packages also include a
**JumpRestore** root configuration; select it on the canvas configuration control
to compare JR RB, standard and waste recycling through its `color`,
`standard` and `wasteRecycling` library outputs. Every route uses Accumulate and
ToneMap. The default admits four ray passes; the JR comparison admits three, within
the engine's four-pass limit. Both configurations share four callback sets: MH
advance, JR advance, standard resolve and waste-recycling resolve. Canvas import applies the four-pass
configuration to the chosen library. Its root
RenderSize defaults to half the drawable width and height to bound chain/film
memory; edit that node to change resolution. Buffer and device budgets still apply. It uses
compute BVH traversal, without hardware ray tracing. Shader sources and Graph
settings are editable project files; canvas and Properties use the existing
transactional template importer, undo and Save.

This is a bounded **per-pixel primary-sample-space MH** implementation, not the
paper's multiplexed bidirectional MLT implementation. One independent chain per
pixel mutates two camera-jitter dimensions and three BSDF dimensions per scattering
vertex. A state-independent mixture chooses a uniform large step or a symmetric
uniform small step wrapped around the unit cube. Symmetry gives acceptance
`min(1, p(proposed) / p(current))`. Defaults are a 0.3 large-step probability,
0.05 small-step radius, 128 discarded burn-in proposals and three scattering events.
Frame captures run the requested collection count after burn-in: requesting 64
samples with the default 128-step burn-in schedules 192 invocations. The capture
shows warm-up progress separately. Each of the four compute programs binds
`capture_warmup_setting` to the existing `MH_BURN_IN` graph setting, so editing it
changes both the shader and its capture budget. Other programs in the same package
keep their own budgets. See the [capture contract](../architecture/render-graph-frame-capture.md#estimator-warm-up)
for raw counts, old imported templates and package compatibility.

Depth is editable from one to three; initialization plus the first proposal use at
most eight surface queries. Every subsequent invocation evaluates one proposal,
keeping unfinished chains and RB state holding weights across frames.

The path integrand is jittered-camera RGB radiance with a finite scattering depth,
BSDF continuation sampling, emissive triangles and the environment. It includes
legacy metallic/roughness, typed diffuse and isotropic conductor reflection,
retained material maps and masked geometry through the existing scene interface.
It has no next-event estimation, roulette, denoising or cross-pixel film splats.
Analytic lights cannot be reached by this sampler and produce an explicit failure
with a repair: choose a light-sampling graph, or author mesh emission/environment.
Coated diffuse also fails explicitly because its stochastic internal walk needs
additional primary dimensions; choose a renderer supporting coatings or explicitly
change the material. These failures never silently remove authored lighting or
select another renderer. Tiny emitters can mix slowly; this baseline does not
promise a variance improvement for every scene.

The target is `p(u) = MH_TARGET_FLOOR + luminance(L(u))`, using Rec. 709 luminance.
The finite positive floor gives black paths support. Accumulation estimates the
unit-cube integral using `sum(w * L/p) / sum(w/p)`, so it needs no separate bootstrap
brightness estimate. Standard MH adds the current state with `w = 1` each iteration.
Waste recycling adds current and proposed states with `w = 1-alpha` and `w = alpha`.
The RB branch uses Holl, Singh and Seidel's section 5.4 / Algorithm 5.2 recurrence:
`P *= 1-alpha; holding += P`, starting both at one. It includes the accepting
proposal, adds the previous state's holding weight only at acceptance and then
resets the tour. An unfinished tour remains pending at a capture stop; it is not
flushed with an invented weight. No extra proposals are evaluated for RB.

Jump Restore follows section 6 / Algorithms 6.1–6.2 with a uniform global
kernel and unit-rate small-step MH local dynamics. Its killing rate is
`k(u) = JR_RESTORATION_SCALE / p(u)`; the positive scale defaults to 1 and is
editable from 0.0001 to 10000. It absorbs the unknown target normalization as in
Appendix C. Unlike the MH mixture probability, the event choice depends on the
current target. A restoration occurs with probability `k/(1+k)`, draws a new
uniform primary state and accepts it without an MH test. Otherwise a wrapped small
step uses ordinary MH acceptance. One event is processed per invocation, with at
most one new path evaluation after initialization. Independent addressed tickets
select the event and holding time, an equivalent simulation of the two competing
exponential clocks. Scopes 3/4 separate JR initialization/events from MH scopes 1/2;
the acceptance, event-choice and holding-time dimensions are independent of the
primary cube.

Standard JR weights the pre-event state by `dt ~ Exp(1+k)`. On a local event,
waste recycling splits that time between current/proposed states using `1-alpha`
and `alpha`; on a restoration it assigns the time only to the pre-event state.
The RB branch accumulates the same rejection-product holding weight as MH on
local proposals. At an accepted local move **or a restoration**, it adds
`holding/(1+k)` for the pre-event state and resets the pending weight. A restoration
does not add a fictitious local rejection or drop the last state. This uses the
conditional mean of the competing-clock minimum; it is not an IID equal-weight
average. The restore branch in Algorithm 6.2 line 34 prints the local-clock time;
we use the actual minimum clock time as specified by Algorithm 6.1 and section 6.2.
All six estimator variants use the existing ratio `sum(w L/p)/sum(w/p)`. The optional
completed-tour normalization estimator from Appendix C is not used. Burn-in
counts events rather than elapsed clock time, and captures stop at their event
budget, retaining unfinished RB weights for continuation. These finite ratios and
the practical RB truncation retain their documented bias; equal event budgets do
not imply equal elapsed process time or equal GPU cost.

**Bias and interpretation:** a finite self-normalized ratio is biased even for
standard MH. The paper's practical RB truncation introduces additional bias; the
authors describe it as an inexact method. Appendix B, Theorem B.1 gives the
expected shortfall of each holding weight as `(1-rho)/(1-r2)`, where `rho` is
the state's mean acceptance probability and `r2` the mean squared rejection
probability of its proposals. It depends on the state, not on the capture
length, so unlike the ratio's finite-sample bias it need not vanish as the
capture grows. The shortfall is largest at states that rarely
accept a move. Under the `min(1, p(proposed) / p(current))` test, these are
paths much brighter than their proposals, so RB can darken isolated bright
features. A wider **MH_SMALL_STEP_RADIUS** makes such states more common. When
the RB `color` output stays darker than `standard` as the capture lengthens,
trust `standard`. Finite depth truncates the transport
integral as well. Do not call these captures unbiased reference images. Keep the
independent CPU/GPU reference tracer as a correctness comparison. MALA, H²MC and multiplexed bidirectional transport are not implemented here.

Each process has two render-size Buffers holding 208 bytes per pixel: a 112-byte chain record with
primary samples, cached contribution/target, unfinished tour and validity metadata,
and 96 bytes for three compensated RGB numerator/scalar denominator accumulators.
The MH and Jump Restore chains are independent. The default uses four Buffers
(416 bytes per pixel) and four passes; the JR comparison uses two Buffers and three
passes. Within each process the owner pass updates all three estimators. The standard
and waste-recycling passes only resolve their own films, reusing the same resolver
callbacks for MH and JR. Preserve the buffer version edges from owner to consumers;
a missing owner invocation fails stored-record validation. Ordered buffer versions establish visibility without atomics. Keep the
three routes in each process's Accumulate limits equal when rendering them together. Generation,
extent, seed, layout version and the next expected invocation index validate
history. Invocation zero resets history after camera/scene replacement, including
cases where the graph's persistent buffer survives. Resize stages replacement
storage through the existing graph publication boundary. A failed proposal does
not publish its record or weighted sums.

`ResolveGraphRadiance` tells the renderer that a callback returns an already
resolved persistent estimate. Accumulate uses its sample limit to count completed
**MH iterations / Jump Restore events**, including burn-in and pending state weights, and publishes the latest
ratio. It never averages ratios from successive iterations. The existing raw HDR
capture sum/count encoding is preserved: the stored numerator is the resolved
image times the completed invocation count, not the estimator's weight sum. Divide
by that count to recover the image. Effective sample counts are lower and correlated;
these iteration counts must not be interpreted as IID samples. Captures that stop
within burn-in are black. Display exposure and tone mapping apply after resolution.

The CPU chain and BSDF path oracle are independently executable in the renderer;
FoundationMath owns the checked MH recurrence and compensated weighted accumulator
and their shader counterparts. `ludus_metropolis_tests` checks domains, failures,
burn-in, reflection/emission and multi-seed analytic integrals. The native compute
`[metropolis]` parity test runs the template's actual chain/path shaders over a
matched emissive scenes with diffuse, conductor and legacy metallic/roughness surfaces
for both processes,
comparing emission/direct/indirect path AOVs and
raw linear RGB for all estimators with
an absolute 0.001 tolerance after 512 iterations and 32 burn-in steps. These checks
are evidence for this profile, not qualification of every backend or material.

The [November 2, 2026 Vulkan check](https://github.com/The-Ludus-Project/Ludus/actions/runs/41469615159)
on Ubuntu 24.04 / Mesa 25.2.8 llvmpipe (LLVM 20.1.2, Vulkan 1.4.318) did **not**
meet that per-pixel tolerance. In the ordinary MH legacy metallic/roughness case,
pixel 44 had red-channel errors of 0.00207 for waste recycling and 0.00121 for RB.
The Jump Restore cases passed. The CPU suite and both cooked configurations'
165 HDR-capture assertions passed; no Vulkan validation-layer errors were reported.
This software-device result does not establish Vulkan reference parity or
hardware-GPU qualification. The
[focused validation mode](continuous-integration.md#run-focused-mcmc-vulkan-parity)
preserves the exact source revision, adapter and shader artifacts for reproduction.

The diagnostic kernel also records bit-exact primary-mutation probes and names
the material/process on failure. Its completed mutation probes passed; primary
mutation contraction has not been established as the cause of the image errors.
CPU mutation arithmetic disables contraction.
Source-level `precise` alone is not evidence that the pinned Slang 2026.1.2 emitted
SPIR-V contraction controls; an inspected module contained no `NoContraction`
decorations. Slang tracks the
[per-variable qualifier limitation](https://github.com/shader-slang/slang/issues/12198).
Precision control must be verified in emitted artifacts and both backend suites
before claiming a correction. The transport tolerance remains unchanged.

Thanks to Sascha Holl, Gurprit Singh and Hans-Peter Seidel,
[Rao-Blackwellized Markov chain Monte Carlo Light Transport](https://arxiv.org/abs/2605.09117),
arXiv:2605.09117v1 preprint, May 2026, section 5.4, Algorithm 5.2 and
Appendix B (bias of the truncated holding time).

## Use the forward-lit template

Choose **New Render Graph → Template → Forward lit**, or create an editable package:

```bash
ludus render-graph new graphs/Forward --template forward-lit --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. The package's shared RenderSize uses the current view
extent. Its Graphics Pipeline consumes the complete Scene bundle and produces
linear RGBA8 color with conventional Depth32 depth. It requires portable raster,
sixteen vertex attributes and the renderer-authored material binding/uniform limits;
it does not require ray tracing. Unsupported profiles reject preparation explicitly.

The technique opts into `"scene_interface": {"version": 1, "profile": "ForwardLit"}`.
The two editable shader functions use the renderer-authored `Input`/`Varying` types:
`VSMain` calls `VertexMain`, and `PSMain` calls `FragmentMain`. The builder captures
those engine functions and dependencies through the installed renderer recipe
manifest, with cache identities and stale-input checks. This initial profile has
one opaque ColorAndDepth technique with one pipeline recipe. Additional resource declarations or changes
to its engine binding/vertex ABI require a separately qualified profile.

Submit meshes, instances and `SceneShaderInputs` through `RenderGraph::Update`.
The existing editor World extraction already supplies these inputs. Material
slots and per-instance overrides resolve before drawing; each nonempty slot becomes
an explicit draw. Mesh normals are required. Base-color, packed normal/roughness/
metallic and emission maps use the existing authored material evaluation. Constant
and HDR environments reuse Renderer lighting/environment preparation. Fixed source
mip zero is used for these scene maps; this does not introduce texture streaming.
Base texture alpha and the material cutoff control masked coverage in the
color and depth attachments. The forward profile evaluates the authored strand
direction for [hair cards](../architecture/renderer-systems.md#raster-hair-cards).
Unassigned slots use the neutral material. Invalid references, error
materials, transparent coverage and missing normals reject the candidate.
The previous drawable scene remains available while a replacement is pending or fails.

The template connects **Baked Lighting** from **Scene** to its forward raster
subgraph. Disconnect the wire and rebuild to preview realtime diffuse only.
With the wire connected, the native editor supplies the World's ready
[always-on surface charts](editor-workspace.md#baking-always-on-lights).
Forward scene preparation checks each placement and chooses a separately
compiled chart fragment for matching draws. A chart samples incoming diffuse
irradiance and replaces realtime diffuse for the covered lights. The material
still supplies albedo and live specular. Ordinary draws use the realtime
fragment, which has no chart texture binding. The first profile requires all
forward raster passes in a configuration to agree on the bake connection. A
depth-only prepass has no lighting and is exempt. The `ClusteredForward`
profile does not accept the connection.

The SDK accepts the same typed chart inputs through `SceneShaderInputs`.
Callers supply charts matching the submitted scene revision and item order.
The editor owns its on-disk chart format. The engine's default deferred graph
reads the same charts through its own G-buffer fragment
([Baked lighting: probe GI and surface charts](render-graph-authoring.md#baked-lighting-probe-gi-and-surface-charts)).

Direct lighting uses L4's declared selection: validate at most 128 unique sources,
then retain the eight smallest source identities. `GetReport().Resources.DroppedLights`
reports omitted sources. Emission is visible on the emitting surface; this profile
does not generate area-light proxies, indirect illumination or shadow maps.
Linear RGBA8 clips values above one. Consumers own tone mapping/output encoding;
ordinary raster navigation remains independent of path tracing.

A private graph/device-local scene resource owner shares exact mesh/texture
incarnations across instances, passes and replacements. It compares complete copied
content and texture descriptors, including row-normalized texels; caller addresses
and fingerprints never establish equality. Current and pending scenes pin their
assets independently. Idle cached assets may be evicted under pressure; Renderer
and RHI retain outstanding submitted uses after logical release. The cache admits
128 MiB of CPU identity-copy payload across current, pending and idle assets;
one preparation key can additionally use up to 128 MiB of scratch. Metadata,
material preparation and HDR preprocessing are separate allocations. HDR preparation
has a 384 MiB CPU budget per retained generation, enough for a 4096×2048
latitude/longitude source, its sampling distribution and temporary encoding.
The caller's borrowed/copy-in pixel array and pending/retained generations are
additional storage. Device GPU/upload limits remain
independently enforced by RHI. Count/byte exhaustion rejects replacement.

For camera-only updates, retain the existing `contentRevision` promise, or provide
a fully nonzero `RenderGraphSceneRevisions` record for geometry, instances, materials,
lights and environment. Unchanged domain identities and coverage policy permit
camera-only preparation. All-zero domains preserve the legacy behavior; partial
records reject. Changing a domain stages a new generation and still permits exact
mesh/texture reuse. Domain identities are caller promises, not change detection.
`GetReport().Resources` exposes cumulative created/reused mesh/texture counts;
these are logical cache acquisitions, not driver allocation or GPU completion metrics.

The installed [forward consumer](../../tests/sdk_consumer/forward_lit.cpp) cooks
this same canonical template, renders a scene and replaces its material while
checking mesh reuse. The template is owned by
[Renderer's source package](../../modules/graphics/renderer/render_graphs/forward_lit/main.lurender.json).

## Prepare point features and neighborhoods

The engine provides native SDK preparation APIs for point-based/neural rendering.
The portable Light Transformer encoder, query decoder and executable template are
available below. The existing authored scene-compute limits described in
[Author scene compute passes](render-graph-ray-passes.md#author-scene-compute-passes)
remain in force; encoder dispatches use a prepared compute prefix. General preprocessing uses
[prepared RHI workloads](fullscreen-rendering.md#prepared-buffer-only-workloads-and-caches)
and shares their device, dependency and completion ledger.

`<ludus/graphics/renderer/surface_points.hpp>` exposes
`PrepareSurfacePointCloud(scene, sampling, output)`. Supply a complete static
`RenderGraphSceneDescription` with the material interface and explicit point-count,
attempt and logical memory budgets. Preparation reuses ordinary scene admission,
transforms, material assignment, texture filtering, vertex color, normal mapping,
emission and alpha coverage. It samples triangles by transformed area and samples
uniform barycentrics, rejecting masked holes within `MaximumAttempts`. Equal inputs
and seed replay the same points without camera/time dependence. It does not trace
transport, prune occluded surfaces, normalize for a specific model or generate
analytic/environment light samples. Those sources remain separate authored inputs.

The output contains World positions/normals and linear albedo/emission, source
identities and source generation. `ProposalAreaWorld` is triangle area before
mask rejection, not the normalization of accepted masked samples. Fully masked
geometry can exhaust any attempt budget. On failure the previous cloud survives;
reduce Count, raise the exhausted budget, or repair geometry/coverage as appropriate.
The memory budget covers candidate logical scene/output/sampling storage, excluding
old caller-owned output, allocator capacity slack and driver memory.

Build `FoundationGeometry::PointSearchTree` over embedding anchor positions, then
cook `renderer_point_neighbors` with `ludus_compile_renderer_shaders`.
`PreparePointNeighborWorkload` uploads that tree plus query positions and prepares
a buffer-only compute workload. Its result allocation is
`POINT_NEIGHBOR_RESULT_BUFFER`, containing query-major `PointNeighbor` records:
original anchor indices and squared World distances. Query counts need not be
multiples of the workgroup width. The preparation helper validates uploaded counts against every bound range;
the kernel bounds dispatch IDs and traversal against those trusted counts and uses `ABSENT_POINT_NODE` on malformed tree/query failures; a model decoder must
reject that sentinel before gathering embeddings. The CPU tree is qualified
against exhaustive distance sorting; GPU regression compares the portable recipe
against the CPU query. Physical backend qualification is reported separately.

### Decode trained Light Transformer queries

`<ludus/graphics/renderer/light_transformer.hpp>` implements the released model's
128-dimensional, six-block query decoder. Cook `renderer_light_transformer_decoder`
with the installed `ludus_compile_renderer_shaders` helper. The decoder, the encoder and the
encoded-query recipes are LUSL (`renderer_light_transformer_*.lusl`, sharing
`renderer_light_transformer_decoder.luslh`); the renderer binds each by its generated slot table. The implementation uses
ordinary float32 compute and point-tree queries on Metal and Vulkan. It includes
both query MLPs, inference BatchNorm folding, LayerNorm, vector attention over the
32 closest anchors, residual/feed-forward blocks and Softplus. Value projection
consumes the **projected keys**, matching the released network. Keys are processed
in two tiles so the declared group-shared arrays fit the Vulkan minimum 16 KiB;
128 invocations cooperate on each query. Metadata/tree and feature packets keep
the shader within four storage-buffer bindings. Dispatch uses a two-dimensional group
grid when the query count exceeds the device's X dispatch limit.

Adapt an externally supplied checkpoint with the optional offline tool:

```sh
python scripts/export-light-transformer /path/to/checkpoint.ckpt \
  --decoder-output /path/to/model.decoder.lltd
```

The tool requires PyTorch 2.6+ and NumPy 2+ in its own environment. The SDK installs
it at `lib/cmake/Ludus/render_graph/export-light-transformer.py`, with its shared
layout beside the renderer shader recipes. Neither package enters the engine
runtime. The adapter accepts a tensor-only state dictionary or a `model` dictionary,
with a consistent optional `module.` prefix. It checks every consumed tensor's
shape, finite values and running variance, and rejects unexpected decoder tensors.
It always uses restricted `weights_only` loading. Only the published checkpoint's
verified SHA-256 enables its narrowly enumerated NumPy optimizer-metadata types;
other checkpoints must load through the ordinary restricted tensor path. An export
failure preserves an existing destination file.

The decoder asset is little-endian. Its eight uint32 header words contain magic
`0x44544c4c`, version `1`, the exact packed scalar count, then five reserved zero
words. The payload contains finite IEEE binary32 parameters in the shared
`light_transformer_layout.h` order: folded query affines; for each block, attention
and feed-forward LayerNorm scale/bias, Q/K/V matrices, position MLP, attention MLP,
attention output affine and feed-forward MLP; finally the RGB output affine.
Affine weights use `[output,input]` row order followed by biases, except bias-free
Q/K/V. This layout is an inference asset, not a Python checkpoint or optimizer dump.

Read it with `ReadLightTransformerDecoderWeights`, then call
`PrepareLightTransformerDecoder` with the parameters, `LightTransformerAnchor`
records and `LightTransformerQuery` records. Positions must already use the
**same model coordinate system** as the encoder. Normals must be nonzero and
finite and are normalized during preparation; albedo is linear RGB in `[0,1]`.
Anchor latents must be genuine, finite encoder outputs; raw scene features or
zero-filled latent arrays do not implement the paper. Equal-distance neighbors
use original anchor index order, making the adapter's tie convention explicit.

Preparation validates storage/dispatch limits before allocating query scratch,
consumes source borrows synchronously and preserves an empty workload on failure.
Run its ordered graph through the RHI. `LIGHT_TRANSFORMER_RESULT_BUFFER` contains
query-major float4 predictions (raw network RGB, reserved W zero). For the
diffuse irradiance model, reconstruct outgoing radiance as
`emission + albedo * prediction / PI`. No GPU readback is required to consume that buffer through subsequent GPU
work. This standalone helper uploads CPU-provided latents and query records. The
encoder and template below keep scene latents on the GPU.

The regression fixture uses an independent PyTorch calculation, synthetic
parameters and stable distance sorting, with absolute tolerance `1e-5` plus
relative tolerance `1e-4` on raw RGB. A local checkpoint qualification uses the
same fixture generator's `--checkpoint` option and supplies its output through
`LUDUS_LIGHT_TRANSFORMER_TEST_FIXTURE`. No released weights or upstream scene data
are stored in those fixtures. Decoder agreement on supplied latents does not establish full-scene GI quality
or interactive performance. No CUDA, vendor-specific tensor API, training runtime
or upstream weights are bundled.

`RenderGraph::GetPersistentBuffer` borrows a stable graph-owned Buffer allocation
and capacity for prepared compute producers/consumers. Use it as a workload
buffer's `External` input, keeping the graph alive. A wired authored scene-compute
pass can consume GPU-produced data through named Buffer ports. Calls during pending
scene/attachment replacement, open recording or unfinished graph production return
`NotReady`. Reacquire and rebuild external bindings after pixel-buffer resize or
graph replacement. Submit external work through the RHI and build the consuming
graph after that accepted write so its imported revisions/dependencies are current.
The caller coordinates these generations; the borrowed handle grants no ownership
and never authorizes writes into a pending cache candidate's active generation.

The point-feature motivation follows Bing Xu, Mukund Varma T, Cheng Wang,
Tzu-Mao Li, Lifan Wu, Bartlomiej Wronski, Ravi Ramamoorthi and Marco Salvi,
*A Generalizable Light Transport 3D Embedding for Global Illumination*, SIGGRAPH
2026, section 3.2 ([paper](https://arxiv.org/abs/2510.18189)). The implementation follows the released inference architecture; the numerical
and scene limitations below are explicit parts of this adapter.

### Encode a trained scene and use the Light Transformer template

Create an editable native template with the CLI or choose **Light Transformer**
from the editor graph canvas template menu:

```sh
ludus render-graph new /path/to/graph --template light-transformer \
  --output offscreen --profiles metal spirv
python scripts/export-light-transformer /path/to/checkpoint.ckpt \
  --model-directory /path/to/graph/light_transformer \
  --world-units-per-model-unit <fixed-training-scale>
```

Use the same fixed scale as the checkpoint's training dataset, in World units per
model unit. Paper appendix A.3 translates each scene by its minimum and divides
by a **dataset-wide constant**. Ludus never fits each scene independently to a
unit cube. The consulted release does not provide an authoritative numerical
value for that constant; the template leaves it unset rather than inventing one.
A scene extending beyond that fixed extent fails with a repair diagnostic.

Export validates both networks before writing. It writes versioned little-endian
`encoder.llte` and `decoder.lltd`, then `model.json` with asset SHA-256 identities,
scale, seed, surface point count, GPU buffer budget, independent CPU surface
preparation budget and sampling attempt limit. Keep all three files together.
The editor verifies those identities before staging a candidate; a partial export
cannot silently pair different models. These external assets are not authored
shader sources and are not bundled with Ludus or downloaded at preview time.
The editable template includes only a setup placeholder. Preserve the model
subdirectory when moving the graph package. An installed SDK consumer supplies
`LightTransformerModelDescription` to `RenderGraph::Initialize` or activation
`Stage` when `RenderGraphPackage::HasLightTransformer()` is true.

`<ludus/graphics/renderer/light_transformer_encoder.hpp>` exposes the standalone
encoder. Cook the `renderer_light_transformer_encoder` recipe and call
`PrepareLightTransformerEncoder` with finite model-space position, normal, albedo
and emission records. The CPU prepares farthest-point samples, exact neighbors,
sparse voxel pairs, serialization orders and pooling maps. Both scene MLPs,
neighbor encoders, sparse convolutions, all 22 Point Transformer V3 blocks,
hierarchical pooling/unpooling and final feature gathering execute on the GPU.
Every kernel shares one prepared program; only descriptors and dispatch records
vary. Weight chunks stay below Vulkan's minimum storage-buffer range guarantee.
The algorithm uses binary32 compute, four storage bindings and bounded shared
memory, with no subgroup-width or floating-point atomic requirement.

Sparse preparation counts the points in each occupied neighboring voxel before
allocating pair storage. The encoder checks the total logical bytes for aligned
weight chunks, dispatch records, topology and the activation arena against
`maximum_buffer_bytes`. If the estimate exceeds that budget, the native Editor
shows both byte counts and keeps the presented frame. Reduce `scene_points` and
preview again. CPU scratch for sorting and row counts is measured independently
of this GPU budget. Within budget, the encoder writes the original point index
and kernel offset directly into the final topology buffer in stable order.

Run `ludus_light_transformer_render_tests "[occupancy]"` for the matched-count
append and two-pass comparison. It reports monotonic elapsed times, container
allocations and peak live array capacity for one sparse table. The measurements
exclude the input coordinates, allocator metadata, and other encoder stages.
The full encoder test reports host-observed GPU submission-to-completion time.
To exercise the public encoder against an installed native SDK, configure
`tests/sdk_consumer/light_transformer` with the SDK and Catch2 on the CMake
prefix path, build, and run CTest in that build directory. The consumer checks
the generated weights against the independent CPU oracle and checks preservation
of the caller’s encoding after budget rejection.

The following macOS arm64 Development measurements use 256 anchors and seven
runs per fixture. Times are medians in microseconds on a shared build host.
Spread places one anchor every four voxels, concentrated places all anchors in
one voxel, and adjacent distributes them equally among four consecutive voxels.

| Occupancy | Kernel width | Pairs | Topology bytes | Peak CPU bytes, append / two-pass | Append µs | Count µs | Fill µs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Spread | 3 | 256 | 3,076 | 8,196 / 7,172 | 306 | 274 | 244 |
| Spread | 5 | 256 | 3,076 | 8,196 / 7,172 | 1,245 | 1,402 | 1,516 |
| Concentrated | 3 | 65,536 | 525,316 | 791,556 / 529,412 | 596 | 27 | 81 |
| Concentrated | 5 | 65,536 | 525,316 | 791,556 / 529,412 | 1,035 | 25 | 31 |
| Adjacent | 3 | 40,960 | 328,708 | 791,556 / 332,804 | 425 | 29 | 26 |
| Adjacent | 5 | 57,344 | 459,780 | 791,556 / 463,876 | 1,237 | 41 | 47 |

Each two-pass fixture allocated twice during counting and once during fill.
Appending allocated eight times for spread input and sixteen times for either
clustered input. Reusing counts gives exact allocation and checked admission.
The second neighborhood lookup costs time on spread input. For clustered input,
copying identical rows within each voxel reduces fill time. All six fixtures
matched the previous row starts and pair words byte for byte. A 5,000-anchor
single-voxel count described 25,000,000 pairs in 550 µs using 100,004 bytes of
array storage, before allocating any of the 200,000,000 pair bytes.

`LightTransformerEncoding::Workload` buffer 3 contains a packet prefix with its
World-to-model transform, point-search tree, positions and 128-channel GPU latents.
`PacketBytes` excludes scratch. Optional decoder parameters make that packet
self-contained for the template. Run the encoder before its consumers.
`PrepareLightTransformerEncodedQueries` prepares cooperative batched decoding
against that packet; `PrepareLightTransformerPacketQueries` accepts a packet
borrowed from a completed graph frame. Neither helper reads latents back.

The template samples the selected World's material-aware surfaces deterministically
(20,000 points by default, twice reduced by FPS to 5,000 anchors), encodes them
on its first accepted frame and after scene changes, and reuses the packet for
camera-only updates. The encoder and visible-surface decoder share one ordered
GPU graph and resource dependency ledger. The decoder traces the authored World,
queries its visible surfaces and reconstructs diffuse outgoing radiance with
mesh emission. Pending or failed candidates preserve the last drawable image.
The template's declared 8 MiB embedding buffer admits its maximum packet; smaller
authored capacities fail with the required byte count and a concrete repair.

This first template admits typed diffuse materials with zero metallic response,
complete material assignments, mesh emission, and no analytic lights or environment
illumination. Unsupported inputs fail explicitly. It evaluates per-pixel queries
at one eighth the viewport width and height by default; edit the graph's render
size for other quality/cost tradeoffs. Serial surface decoding prioritizes the
existing graph callback ABI and portability. Interactive performance and trained
full-scene image quality have not been qualified.

One invocation evaluates a pixel's whole six-block query, because a scene
callback may run in divergent control flow, where workgroup barriers are unsafe.
The query bounds its memory latency rather than its arithmetic. It reads the
weight base once, keeps activations in four-channel words and issues the weight
loads of four input words for four output channels before accumulating them.
Every output channel keeps the model's bias-first, input-ordered binary32 sum.
On Intel UHD 620 with Mesa 26.2, one query takes about 130 ms of GPU time. That
GPU preempts compute only between dispatches, and i915 resets the context when a
dispatch outlives its preemption timeout (640 ms on the measured machine).
Interactive preview submits the whole surface in one dispatch, so surfaces
above roughly 4,000 queries can still reach that limit there.
[#3815](https://github.com/The-Ludus-Project/Ludus/issues/3815) tracks bounding
interactive dispatches.

The numerical policy is deterministic fixed Morton/Hilbert and transposed orders,
no inference dropout, stable original-index distance ties and binary32 attention.
The upstream implementation shuffles orders and uses half-precision FlashAttention.
Duplicate sparse voxels sum all indexed point contributions; upstream sparse
runtime duplicate-index behavior is not a bitwise contract of this adapter.
The released FPS near-origin exclusion is retained. These choices may change
predictions relative to an upstream CUDA execution.

The default CPU PyTorch oracle fixture has procedurally generated weights and
exercises all encoder stages without shipping trained assets. A local released
checkpoint comparison on Metal passed all 128 latent channels at 32 anchors with
absolute tolerance `5e-4` plus relative tolerance `5e-4`; it compares an independent
CPU inference calculation using the declared ordering/precision policy, not the
vendor sparse/FlashAttention runtime. A larger 4,100-input/1,025-anchor trained
comparison also passed every channel with the same tolerance, including a partial
1,024-point attention patch. Hilbert codes were separately checked
against the authors' serialization. End-to-end regressions compare template
surface output against cooperative packet decoding and retain the old scene after
failed replacements. Metal execution and SPIR-V compilation are distinct evidence;
Vulkan device execution must be qualified on the corresponding native batch runner.
