# Use the ReSTIR templates

These templates reuse light and path samples across pixels and frames.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## Use the built-in ReSTIR DI template

In an open graph, right-click the canvas or a configuration in **Outline**
and choose **Apply Configuration Template... → ReSTIR DI — mesh emitter lighting**.
In a library such as `raytracing.lurender.json`, enter `RestirDi` to add that
configuration or populate an existing empty `#RestirDi`. Existing nonempty
configurations are never overwritten. In the root graph, the same action creates
a new library file and inserts a Subgraph node into the selected parent
configuration. Cancellation and failed imports preserve all authored files.

The reusable configuration exposes these ports:

| Parent connection | ReSTIR Subgraph port |
| --- | --- |
| Scene output | `scene: Scene` input |
| Camera view (camera targets the same color texture) | `view: View` input |
| Initialized or writable RGBA8 color target | `color: ColorTexture` input |
| Subgraph `color: ColorTexture` output | Next pass or Export input |

For an existing Subgraph node, choose `raytracing.lurender.json` and configuration
`RestirDi` in its fields; the same field editor is available from its canvas
context menu. Connect the three inputs and route its color output. The library
contains the initial, temporal and spatial/shading pipeline nodes, both reservoir
buffers and a texture-derived RenderSize node. Opening `#RestirDi` shows the full
editable wiring. Import, shader/manifest changes and any inserted Subgraph are
one undo step; **Save** publishes them together. New shader programs have `Restir`
prefixed IDs and sources under `restir_di/main_shaders/`. No shader copying or
pasting is required. Import captures every declared ray shader and its transitive
local includes before committing the draft. If an embedded source is missing,
application fails with its path instead of publishing a manifest that cannot build.
Explicit **Compile Shaders** includes these new files in its immutable draft snapshot
before Save; building does not publish them to the project. Existing callbacks remain unchanged; a shared custom payload
keeps its fields and gains `RayLaunch Launch`. Importing upgrades unchanged Raster
admission defaults to the ReSTIR template capacity of 16 programs, so an existing
ray pipeline can coexist with the imported programs. Custom
admission limits are retained unless you approve a program-budget increase. If the
merged programs exceed `budgets.programs`, the template picker shows the current
and required counts and offers **Increase and apply** or **Cancel**. Approval raises
only that limit to the required count in the same undoable edit; Cancel preserves
the draft. A shared ray technique that also permits visibility-buffer inputs is
shared as is: ReSTIR's passes keep their ordinary bindings. An incompatible payload
or other insufficient admission budget reports a repair and preserves the draft; a program capacity error
gives the required count and `budgets.programs` limit. Sources, programs or settings
that already use the template's names never block it: see
[When template names are already in use](render-graph-templates.md#when-template-names-are-already-in-use).
Undo restores the previous budgets along with the graph and shader edits.
Settings are shared by this package's ReSTIR
configurations. A manifest holds up to 128 settings, enough for every built-in
template together. Float32 settings admit signed finite values within +/-1,000,000;
UInt32 settings remain nonnegative. Spatial positions and directions can therefore
be edited directly in Graph settings. If a template's settings would exceed that limit and removing
authored settings that no `.slang` source names would make room, the picker lists
those settings and offers **Remove and apply** or **Cancel**. Approval removes only
the listed settings in the same undoable edit as the template; a template's own
settings and every setting a shader names, even in a comment, are kept. When no
removal can make room, the error gives the counts and the draft is preserved.
Keep explicit payload byte caps large enough for the extended
payload; the compiler remains authoritative for that admission check.

To start a whole package instead, choose **New Render Graph → Template → ReSTIR DI**.
It creates `graphs/<name>/` with a root graph instantiating the same reusable
[library](../../modules/graphics/renderer/render_graphs/restir_di/library.lurender.json).
The default New Render Graph choice remains Raster. Both workflows use your
World and camera when built/selected. ReSTIR DI requires native Metal or Vulkan
ray tracing; it cannot execute in the browser.

Change **Graph settings** in Properties, or right-click the canvas and choose
**Edit Graph Settings...** with Properties hidden. Both use the same controls and
undoable document edit. **Save** publishes changes, then rebuild (or let Live
Preview rebuild the saved graph). Cancelling graph creation writes nothing;
existing graph folders are never replaced. Created shaders belong to your project.

| Setting | Default | Range |
| --- | --- | --- |
| Initial candidates | 8 | 1–32 |
| History candidate limit | 128 | 1–1024 |
| Temporal reuse | Enabled | Enabled/disabled |
| Spatial neighbours | 4 | 0–4 |
| Minimum normal cosine | 0.95 | 0–1 |
| Maximum neighbour distance (world units) | 0.25 | 0–1000 |

These are typed `settings` in the build manifest. The offline builder validates
their ranges and emits shader constants, including them in stage/cache identity.
They are compile-time settings, so changing one requires a shader rebuild and
starts a new runtime generation with empty history. No shader text parsing is
used to discover settings. You can also create the same template with the CLI:

```bash
ludus render-graph new graphs/Lighting --template restir-di --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for a Vulkan build. The canonical [template sources](../../modules/graphics/renderer/render_graphs/restir_di/main.lurender.json)
and manifest are shipped with the SDK. Its raster declarations provide the graph
package's required static setup; the three ray callbacks own direct lighting.

| Pipeline node | Closest-hit source | Shader slots and work |
| --- | --- | --- |
| `initial` | `main_shaders/initial.lusl` | Generate eight mesh-light candidates and write initial RIS into scratch |
| `temporal` | `main_shaders/temporal.lusl` | Read old history, merge with this pixel's initial RIS, update scratch in place |
| `shade` | `main_shaders/spatial.lusl` | Read scratch neighbours, write history, test final visibility and output radiance |

All three use `generate.lusl` and `miss.lusl`. The ray-generation callback
copies `RayLaunch` into the shared payload and traces the camera ray once, so the
closest-hit callbacks have the pixel/extent and current receiver. Misses clear
the current pass's destination record. Emissive primary hits retain their authored
emission; misses return black, matching the supplied direct-light estimator's
registered-mesh-emitter scope. Analytic lights, environment lighting, indirect
bounces and the old separate BSDF-light sampler are not included.

Use **Buffer** nodes for this ordered profile. Its named shader resources are
`resources.History` and `resources.Reservoir`; this is distinct from
the single-job **StructuredBuffer** schema profile. `reservoir.luslh` defines a
named logical `Reservoir` and explicitly encodes it into four sixteen-byte words
per pixel, preserving full binary32 barycentrics and weights:

| Word | Contents |
| --- | --- |
| 0 | Light triangle index, two barycentrics, finalized normalization weight |
| 1 | Effective candidate count, receiver triangle index, two receiver barycentrics |
| 2 | View direction in world space, layout/version tag |
| 3 | Scene generation and image extent |

The graph always connects **history first** and **scratch second**, binding them
to `resources.History` and `resources.Reservoir` respectively. Its exact buffer-version wires
are `history.buffer → initial.history → temporal.history → shade.history` and
`reservoir.buffer → initial.reservoir → temporal.reservoir → shade.reservoir`.
The library color chain ends at its `color` output, connected by the parent to
`output.texture` or a later pass. History persists through the
frame boundary in the same allocation; no cyclic graph wire is needed.
The final `shade.history` and `shade.reservoir` outputs may remain unconnected:
those output ports name the updated logical resource versions; they do not allocate
copies or control retention. All declared pass reads/writes and their resource
hazards remain in the execution plan. The graph owns both persistent allocations
through the frame boundary, until their generation is replaced or destroyed.
Expose a Buffer output from the library only when a later parent pass needs it;
that consumer must connect to the updated version. Do not
swap the two buffer input positions between these particular passes. Temporal
reuse writes only each invocation's own scratch record; spatial reuse reads only
scratch while writing history. Thus neither pass races a neighbouring reader.

The standalone root connects a view-relative **RenderSize** to its output Target.
Inside the reusable library, a texture-derived **RenderSize** reads the parent's
`input.color` and sizes both Buffer nodes. Its extent and scale therefore follow
the connected target, including a parent's view-relative policy. Each buffer declares `"extent": "RenderSize"` and
`"bytes_per_pixel": 64`, with a `size` input; it has no fixed `bytes` field.
The runtime computes **each** capacity as `ceil(width × scale) × ceil(height × scale) × 64`.
For 1920 × 1080 at full scale this is 132,710,400 bytes per buffer. Change the
RenderSize scale to change output resolution and both reservoirs together.

Growing or shrinking capacity stages zeroed replacement buffers and matching ray
jobs. They publish with the ready scene/output size; pending or failed preparation
keeps the last drawable generation. An unchanged capacity retains its allocation,
and the shaders' extent/scene/receiver checks still govern history reuse. Fixed
Buffer nodes with a `bytes` capacity remain supported.

Every dispatch checks buffer capacity with `GetDimensions`; Metal supplies the
SPIRV-Cross auxiliary length table from the bound ranges. Four-word records at
3840 × 2160 exceed the current 256 MiB per-buffer limit. Reduce the connected
RenderSize scale (for example to 1/2); oversized requests fail without replacing
the working view. Automatic sizing does not bypass resource budgets. Merely
changing `RESERVOIR_WORD_COUNT` or buffer stride does not redesign the encoding.

The original emitter-selection and uniform/area-weighted triangle proposal modes
remain in `emitter_sampling.luslh`. All RIS densities use area measure:
`q = emitterSelectionPmf × conditionalPdfArea`. The target is the luminance of
`emission × BSDF × cosReceiver × cosEmitter / distanceSquared`, with a small
positive floor to retain proposal support at other receivers. Visibility is
excluded from selection and queried for the final selected sample. Initial
normalization is `W = sum(target / q) / (M × target(selected))`; reuse streams
`targetAtCurrentReceiver(selected) × source.W × source.M`, then normalizes again.
The effective count is capped only after normalization, leaving finalized `W`
unchanged. Reuse selection coins use FoundationMath addressed-random scopes
separated by pass index, so they do not repeat the initial proposal stream.
This is a bounded-history ReSTIR template, not a full unbiased spatiotemporal
reference implementation. The
original light/BSDF power or balance MIS weights cannot be applied to these
resampled light estimates; the template uses a light-only estimator with reservoir
normalization. Debug emitter-index display is not part of these passes.

Temporal reuse is deliberately conservative: generation, extent, layout tag,
receiver triangle/barycentrics and view direction must match exactly. A zeroed
buffer is empty history; `launch.SampleIndex` is not used as its validity flag.
Moving the camera normally rejects that pixel's history and starts with fresh RIS.
There is no motion-vector reprojection or history reuse across World generations.
Spatial reuse checks the four immediate axial neighbours, matching material,
normal cosine and world-space distance. The thresholds and history/candidate
limits are named constants in `reservoir.luslh`; tune distance in your scene's
world units. Reprojection, denoising and reduction of correlations from overlapping history remain
separate shader improvements.

Initial proposal generation evaluates the distance-weighted emitter geometry once
per receiver, sharing those weights across all eight initial candidates. For up
to 16 emitters it builds a
[prepared cumulative table](../architecture/renderer-sampling.md#prepared-emitter-selection-in-restir-di).
Larger sets use independent weighted reservoir selections over one shared
emitter stream. Each candidate uses the prepared selection mass and the
conditional triangle/area proposal in its RIS weight. The new random schedule
produces statistically comparable images under a different draw sequence.
Conditional triangle sampling scans the chosen emitter's triangles per
candidate, and three passes trace their camera rays.

That proposal is the default of a project binding. To draw initial candidates
your own way, add a LUSL provider under `main_shaders/` and set
`INITIAL_CANDIDATE_PROPOSAL` to its type in
`main_shaders/initial_candidate_proposal.luslh`. Keep the standard provider
include for the interface. The provider prepares its shared state once per
receiver, then returns each candidate's emitter point with its joint area
density: the emitter's selection mass times the density of the point on that
emitter. The template keeps the target, the candidate weight, visibility and
temporal and spatial reuse. Default and StochasticPairwise use the binding.
Production keeps its presampled light pool. Rebuild the graph after editing the
binding, the provider or a table inside it. Each such edit starts a new runtime
generation with empty history. The Editor's shader diagnostic identifies the
authored source and line for a bad binding, and the previous drawable graph
remains available while you repair the candidate. See the
[interface contract and the authored-weight example](../architecture/renderer-sampling.md#bind-restir-dis-initial-candidate-proposal).

Created template shaders are project-owned copies. Upgrading the SDK updates the
built-in template for future imports, but does not overwrite those copies. To
upgrade an existing package, save and close its graph in the editor, then use the
updated SDK's CLI (preview first):

```bash
ludus --json render-graph update-template graphs/Main/main.lushader.json
ludus --json render-graph update-template graphs/Main/main.lushader.json --apply
```

This operation recognizes shipped initial-RIS callbacks, emitter selectors,
initial-reservoir helpers and default providers by exact content hash. It also
replaces an unedited `emitter_sampling.luslh` and leaves one with your sampling
mode as it is. It updates standalone and imported/prefixed programs
and publishes the emitter selector and initial-reservoir helper before replacing
an older callback. It adds the default provider and, when the package has none,
the proposal binding. An existing `initial_candidate_proposal.luslh` is never
replaced, so a project keeps its bound provider. The JSON report lists customized callbacks for manual adaptation.
A conflicting helper aborts the update. Backups preserve relative paths under
`out/template-updates/restir-initial-sampling-v7/`. Earlier backups are retained.
Repeated application is harmless; a missing helper beside an already-current
callback is repaired. Failed publication rolls back this operation's writes if
those bytes have not changed externally. Keep the graph closed during the update,
then reopen it and rebuild so the editor captures the updated include closure. If the package predates
named arguments, run [`migrate-arguments`](render-graph-scene-shaders.md#migrate-calls-to-direction-operators) before rebuilding: the
new helpers name the parameters of the package's other copied helpers.

The opt-in native editor test `[.restir-benchmark]` compares baseline/candidate
runtime packages against a supplied project's `assets/staircase2.world.json`.
Set `LUDUS_RESTIR_BENCHMARK_PROJECT`, `LUDUS_RESTIR_BASELINE_RUNTIME`,
`LUDUS_RESTIR_CANDIDATE_RUNTIME` and `LUDUS_RESTIR_BENCHMARK_OUTPUT` to explicit
paths. It uses the same extracted scene/camera at 640×480, three warmup and sixty
measured frames per round in baseline/candidate/candidate/baseline order. It writes
raw GPU frame and first-compute durations plus adapter identity; preparation is
excluded. Compare matching workloads, rather than treating a different viewport's
profiler capture as the baseline.

Thanks to Benedikt Bitterli, Chris Wyman, Matt Pharr, Peter Shirley, Aaron Lefohn
and Wojciech Jarosz, [*Spatiotemporal reservoir resampling for real-time ray tracing
with dynamic direct lighting*, ACM TOG 39(4), 2020](https://doi.org/10.1145/3386569.3392481),
and its [supplemental reservoir-combination algorithms](https://benedikt-bitterli.me/restir/bitterli20restir-supplemental.pdf).
The authored source retains the supplied emitter-sampling attribution to Pharr,
Jakob and Humphreys, PBRT 4e, Appendix A.2. The previous alias baseline adapts
[Appendix A.1, “The Alias Method”](https://pbr-book.org/4ed/Sampling_Algorithms/The_Alias_Method).
The current selector uses FoundationMath's cumulative inversion and retains the
shared emitter stream based on [Appendix A.2, “Reservoir Sampling”](https://pbr-book.org/4ed/Sampling_Algorithms/Reservoir_Sampling).

## Use stochastic pairwise MIS for large spatial kernels

Newly created **ReSTIR DI** and **ReSTIR GI** packages provide the **StochasticPairwise**
configuration in its root graph and reusable library. Select this configuration
on the ReSTIR Subgraph (the configuration field is available on the canvas),
then **Compile Shaders** and select the built graph for the viewport. From the CLI,
create the editable package with `--template restir-di` or `--template restir-gi` and build with
`--configuration StochasticPairwise`. Existing copied packages keep their authored
sources; create a fresh package to obtain this configuration.

This implements Hedstrom, Kettunen, Lin, Wyman and Li's
[*Stochastic Pairwise MIS for Unbiased Large-Kernel Reuse in Real-Time*,
Computer Graphics Forum 45(2), 2026](https://doi.org/10.1111/cgf.70391),
equations 16, 18 and 19 and the confidence adjustment in section 4.3, for **direct
lighting from mesh emitters**. It uses common emitter-area coordinates, so shifts
have unit Jacobian. It does not extend the reference path tracer or implement
multi-bounce ReSTIR PT, environment sampling, motion reprojection or temporal reuse.
Fresh initial RIS samples feed this configuration every frame; the existing
Default and Production configurations retain their separate reuse policies.

The configuration uses three ordered scene compute kernels with native ray
queries. Camera misses explicitly clear the appropriate reservoir region,
independently of the configuration's indices in a containing ray sequence.

1. **initial** generates a positive-support reservoir at each nonemissive receiver.
2. **cells** builds one inclusive selection CDF per 8×8 screen tile, using
   `confidence * source target * source UCW`. One invocation owns each tile and
   evaluates each source target once; partial edge tiles use only in-bounds pixels.
3. **shade** excludes the canonical pixel and draws neighbors with replacement.
   Each draw receives its actual `1 / (draw count * selection probability)`
   correction. An independent uniform set of cell pixels estimates the canonical
   MIS weight. Duplicate selections retain their multiplicity. Neighbor confidences
   are scaled by `min(draw count / neighbor count, 1)` before either MIS calculation.
   The selected reservoir's UCW is the streaming weight sum divided by its target,
   without an additional candidate-count division. Final shading traces visibility.

**Graph Settings** exposes `RESTIR_PAIRWISE_SAMPLES` (default 3) and
`RESTIR_PAIRWISE_CANONICAL_SAMPLES` (default 1), each from 1 to 8. The shared setting IDs and ranges are identical in both packages;
together the draws fit GI's 16-query visibility budget. The scalar API itself
does not impose this graph-preset draw limit. These settings
control expensive shifted target evaluations, independently of the tile's up to
63 neighbors. Selection mixes the cached importance CDF with 5% uniform sampling;
this preserves selection support even when tiny positive CDF increments round to
zero. Empty neighbors have zero confidence; empty and single-pixel cells retain
the canonical estimator. Visibility is excluded from the positive target and is
reevaluated for the final sample, so source-side darkness does not remove samples
that can contribute elsewhere.

The immutable cell records occupy a 16-byte-per-pixel tail after the 64-byte
history region in the `history` buffer (80 bytes per pixel total). `reservoir`
remains 64 bytes per pixel. Final reservoir writes touch only the history region;
no invocation overwrites cell data or initial reservoirs that another invocation
reads. The graph orders initial sampling, CDF construction and shading, and
resizes both buffers with RenderSize. Capacity failures are reported before indexing.

This first implementation uses fixed screen tiles. It does **not** implement the
paper's normal/object classification, hashed multimaps or expanding-radius
neighbor-cell search in section 5. Tile boundaries can therefore remain visible
in noise and dissimilar surfaces can increase variance. Scalar CDF scans are
bounded by tile size; only the selected samples need BSDF reevaluation. No
real-time performance improvement is claimed without scene/device measurements.
Unbiasedness refers to the raw direct-light estimator with valid input UCWs and
full emitter proposal support, before display tonemapping and finite precision.

Validation includes an independent CPU enumeration of a finite three-element
integral, and native GPU evaluation of the production MIS helpers and cell sampler
against that integral, with 1, 3 and 8 draws, unequal confidences, zero targets,
sparse cells, canonical exclusion and repeated selections (`[pairwise-reuse]` in
`ludus_renderer_render_tests`). The graph fixture also covers mesh-emitter energy,
undersized storage, resize and scene replacement (`[restir]` in
`ludus_render_graph_ray_tests`). These tests establish the implemented DI scope;
they do not qualify the paper's full path-space implementation.

The GI configuration uses four ordered passes: fresh initial sampling into a
64-byte reservoir, cell construction, stochastic spatial reuse, and the existing
GI shading pass. Its spatial buffer uses 80 bytes per pixel: a 64-byte result
followed by the immutable 16-byte cell record. A valid receiver retains confidence
one even when its initial ray misses; dropping those null proposals would change
the canonical correction. It honors GI's source distribution, target, path-bounce
and spatial-enable settings. Temporal settings and the legacy neighbor-count/M
settings do not control this fresh pairwise configuration.

GI evaluates solid-angle reconnection Jacobians. Both neighbor MIS and canonical
correction use `sourceTarget / abs(forwardJacobian)`; resampling multiplies by the
forward Jacobian. A canonical correction also checks whether the neighbor's
hemisphere and visible first-hit distribution could have proposed that sample.
Each shifted neighbor tests destination visibility before entering the reservoir.
These support checks apply regardless of the legacy `IS_RESTIR_GI_UNBIASED`
setting. `[restir-gi]` compares raw linear accumulation against the independent
GI estimator without reuse; it does not use denoising to establish convergence.
The maximum-draw regression also exercises cosine sampling, the scattered target,
maximum path depth and triangle-edge reconstruction with no latched failures.

### Use the method in custom shaders

The installed SDK exposes the scalar operations independently of any graph:

```slang
#include "stochastic_pairwise_mis.slang"

float proxy = 0;
float mis = 0;
float corrected = 0;
if (TryComputePairwiseShiftedTarget(sourceTarget, forwardJacobian, proxy) == true &&
    TryComputePairwiseNeighborMis(confidence, confidenceSum, canonicalConfidence,
        proxy, destinationTarget, mis) == true &&
    TryComputeStochasticMisWeight(mis, selectionPmf, drawCount, corrected) == true)
{
    // Stream this occurrence using TryComputePairwiseResamplingWeight.
}
```

Compile standalone shaders with the installed `ludus_compile_shader` helper,
which supplies the installed shader include directory. C++ callers include
`<ludus/foundation/math/stochastic_pairwise_mis.hpp>` and link
`Ludus::FoundationMath`. See the [Math API contracts](../modules/foundation/math.md#stochastic-pairwise-mis)
for status and output-preservation behavior. The Shader API panel and completion
also expose these functions in scene compute programs.

Scene compute programs receive both the scalar API and Renderer-owned
`stochastic_reuse.slang` automatically. A custom `IPairwiseCellReader` supplies
immutable inclusive CDF prefixes through `ReadPrefix(absolutePixel)`; it can read
the caller's own bound buffer without adopting the supplied DI/GI record layout.
`GetReuseCellExtent`, `GetReuseCellPixel` and `GetReuseCanonicalSlot` describe the
clipped tile. `ComputeReuseCellMass` recovers prefix differences, and
`SampleReuseCellNeighbor` returns a noncanonical slot plus its mixture PMF.
Supply the sum of recovered noncanonical masses, reserve three disjoint random
dimensions per call and use a separate reservoir coin. `GetGraphPassIndex()` is
the package program index and can change when programs are added or renamed;
use caller-owned stable scope constants for streams that must survive graph edits. Cells need at least two
pixels; single-pixel cells keep only their canonical estimator. The reader's
storage must stay alive and immutable throughout reuse. Custom kernels using
Renderer's scene types can explicitly include `stochastic_reuse.slang` after
those types are declared. Neither helper allocates resources or binds buffers.

## Run the production ReSTIR DI configuration

A newly created `restir-di` package also contains **Production**, in both
`main.lurender.json` and `library.lurender.json`. Select **Production** in the root
configuration picker, or instantiate the library's **Production** configuration
with the same `scene`, `view` and `color` inputs. **Default** still instantiates
`RestirDi`. The configuration-template snippet imports that original configuration;
create a complete package to get both variants. Existing project-owned shader copies
are preserved; the initial-sampling updater above does not install this configuration.

Thanks to Chris Wyman and Alexey Panteleev, [*Rearchitecting Spatiotemporal
Resampling for Production*, High-Performance Graphics 2021](https://doi.org/10.2312/hpg.20211281).
This configuration adapts their sections 5.2, 6.2, 6.4 and 7:

| Pass | Work |
| --- | --- |
| `presample` | Generate 128 light-point pools of 1024 records once per frame, independently of receivers. An 8 × 8 pixel tile shares one randomly chosen pool; each pixel draws its initial candidates uniformly from that pool. |
| `shade` | Trace one primary ray, perform initial RIS, reuse this pixel's and neighbours' previous-frame reservoirs, shade the three candidate groups, and select one reservoir for next frame. |

The light proposal is uniform over emitters and then their triangles, with uniform
area sampling on the selected triangle. Each pool record retains its inverse area
PDF. This deliberately replaces the paper's power proposal; it preserves support
and avoids receiver-dependent emitter scans in the pixel loop. Initial candidates
still use the **Initial candidates** setting. Pool size and tile width are named
shader constants, matching the paper's example values. Pool records occupy a fixed
2 MiB buffer, refreshed every frame, including when the image has fewer pixels than
the number of records.

History occupies 128 bytes per pixel: two banks of 64-byte records. Frame parity
selects the read and write banks, so all spatial reads see the completed previous
frame. Only the owning pixel writes its current-bank record. Scene generation,
extent, layout and the immediately preceding sample index must match. Zeroed,
failed, skipped-frame and resized histories are rejected. Temporal reuse additionally
requires the original exact receiver/view match; there is no motion reprojection.
Spatial reuse retains the original material, normal and world-distance tests, using
random axial neighbours. This is a smaller spatial footprint than the paper's
implementation and can converge more slowly after motion.

| Production-only setting | Default | Range |
| --- | --- | --- |
| Previous-frame spatial taps | 1 | 0–4 |
| Approximate visibility reuse distance (world units) | 0 | 0–1000 |

Decoupled shading evaluates the fresh, temporal and spatial candidate groups even
when the final reservoir coin discards them. Contributions are weighted by the
resampling probabilities: with `Z = sum(M)`, the conditional estimate simplifies
to `sum(f_i × V_i × W_i × M_i) / sum(M_i)`. If multiple spatial taps are requested,
they first form one spatial reservoir, so only its selected sample needs a shadow
ray. Only the fresh candidate's visibility affects resampling weights; temporal
and spatial visibility affect shading alone, avoiding repeated visibility rejection
inside the stored weights (section 7.2).

A valid exact temporal match reuses cached visibility. Spatial visibility is
retested unless the selected source receiver falls within the visibility-distance
threshold. At zero, only an identical world-space receiver can reuse it. Positive
thresholds apply section 7.3's biased quality/cost tradeoff and can leak light or
lose contact shadows; the cached result never changes resampling weights. World
edits invalidate all history, so visibility is never reused across scene generations.
The kernel needs at most two shadow queries plus its primary ray, independently of
the spatial tap count. The pool pass traces none.

This is the paper's **biased DI variant**, including fresh-candidate visibility
reuse. It is not an unbiased reference profile. The scope remains registered mesh
emitters and direct lighting; analytic/environment lights, indirect transport,
motion reprojection and denoising are not added. No paper speedup is claimed for
Ludus. At 1920 × 1080 history alone is 265,420,800 bytes, just below the 256 MiB
per-buffer limit. Larger images must reduce RenderSize scale; an oversized request
preserves the last drawable view.

## Use the built-in Guided ReSTIR FG+ template

Choose **Guided ReSTIR FG+ — photon guiding and caustics** when creating an offscreen
Renderer graph, or insert its configuration from the graph canvas. Its identity is
`guided-restir-fg-plus`, and the reusable configuration is `GuidedRestirFgPlus`.
The installed SDK and editor copy the same canonical sources from
`modules/graphics/renderer/render_graphs/guided_restir_fg_plus/`. CLI creation is:

```bash
ludus render-graph new graphs/Photons --template guided-restir-fg-plus \
  --output offscreen --renderer-static --profiles metal
```

Select `spirv` for Vulkan instead. This is compute-BVH transport on the GPU and
does not require hardware ray queries. Connect `scene`, `view` and `color` when
inserting the configuration into another graph. Accumulate and ToneMap remain
editable nodes outside the library. The new graph defaults to half the view
resolution to keep its storage modest. Changing RenderSize resizes all path and
caustic records together.

The implementation thanks René Kern, Felix Brüll, Jonas Kastning and Thorsten
Grosch, **Guided ReSTIR FG+: Photon Resampling for Large Scenes and Many Lights**,
Eurographics Symposium on Rendering 2026, sections 3–4,
[DOI 10.2312/sr.20261001](https://doi.org/10.2312/sr.20261001).
It is an independent, bounded implementation of their reflective, static-history
subset. It does not reproduce the paper's entire material, motion or performance
profile. The authors' [implementation](https://github.com/TU-Clausthal-Rendering/Guided-ReSTIR-FG-Plus)
provided additional algorithm context; no Falcor implementation code is included.

The ten ordered compute passes are:

| Pass | Operation |
| --- | --- |
| Guide directions | Normalize the previous frame's finalized reservoir contributions and update each light's 4×4 directional histogram with an exponential moving average. |
| Guide lights | Reduce contributions, update light probabilities, reserve a photon for every finite source and construct an integer prefix distribution. |
| Reset map | Clear hash-grid and camera-backprojection heads. |
| Trace photons | Emit mesh, point and spot photons; trace up to four surface events; link diffuse endpoints into the spatial map and visible caustics into pixel lists. |
| Initial paths | Trace a glossy camera prefix, sample a BSDF final gather and select a proxy photon with RIS. A caustic density estimate behind a glossy prefix also competes in this reservoir. |
| Temporal paths | Replay the glossy prefix, reconnect at the diffuse gather endpoint, and merge history using a reconnection Jacobian and binary GRIS balance weights. |
| Spatial paths | Merge one neighboring temporal reservoir with forward and reverse shifts and visibility checks. |
| Caustics | Resample backprojected caustic photons and the previous temporal caustic reservoir. Caustics never enter spatial path reuse. |
| Record guiding | Record the finalized path reservoir's photon contribution; the caustic pass records its own finalized reservoir. |
| Shade | Sum emission, MIS direct lighting, the path reservoir estimate and backprojected caustics in raw linear RGB. |

Every pass declares its writable Buffer dependencies. A later pass sees complete
photon records and linked lists; reservoir readers never read a concurrently
written neighbor. Both photon and path records preserve the original emission UV,
source random key, light/cell identity and flux scale. The density estimate sums
`BSDF × photon flux / (pi × radius²)` before RIS selects its proxy. Hash collisions
are filtered by the original grid cell before the distance/normal test, so they
never count a photon twice.

Guiding follows Algorithm 1 with smaller directional maps and a serial bounded
light-prefix reduction instead of a mipmapped quadtree. Each light's integer
quotas can leave uniform-direction leftovers. This implementation evaluates their
combined mixture density for **both** guided and leftover samples: a cell with
`n` guided photons and `r` uniform leftovers uses flux scale `1 / (16*n + r)`.
This preserves emitted energy even when floor rounding leaves a remainder.
Contributions are discretized with factor 255 and capped at 255 per reservoir;
two reservoirs per pixel cannot overflow the unsigned histogram sum at the
admitted pixel count. Clipping changes the proposal, whose actual density is
still accounted for in photon flux.

Graph Settings, available in Properties and the canvas menu, expose photon count
and depth, glossy camera-prefix depth, gather radius in World units, glossy
roughness threshold, guiding EMA, confidence limit, and independent guiding,
temporal and spatial switches. Direct light uses NEE plus a BSDF sample with
power MIS. **Radiance output** selects combined (0), emission and direct (1),
final gather (2), directly visible caustics (3), or caustics after a glossy
camera bounce (4). The fourth diagnostic component exports the part of final
gather selected from caustic-density candidates. Selection happens in the
production Shade callback after transport. Read its linear accumulation for
numerical comparison. The normal color export applies ToneMap.

The photon pool is 64 MiB. Three path buffers use 192 bytes per render pixel each;
the double-buffered caustic history uses 256 bytes, for 832 bytes per pixel in
addition to the pool and renderer scene/film resources. A 320×240 render therefore
uses about 125 MiB for these five buffers. The pool admits up to 32,768 light
records, 65,536 photon paths, four stored endpoints per path and 2,097,152 pixel
heads. The shared per-buffer byte ceiling can reject a smaller image first.
Requested photon paths are clamped to render pixels and increased to at least one
per finite light. If there are fewer render pixels than finite lights, the shader
reports `PhotonCapacity`: increase RenderSize or reduce the finite source count.
A shortened pool reports the same repair. Per-pixel storage failures name the
ordinary storage-size repair; no photons are silently dropped on overflow.
The ordered ray/scene-compute ceiling is 12 invocations per configuration,
which admits all ten passes with headroom. Renderer job slots derive from that
ceiling for current, candidate, idle and retiring generations. The RHI's default
per-kind record ceiling is 128, admitting the current and replacement ten-pass
generations together. A World edit can therefore prepare a replacement while
the last view remains drawable. The package callback ceiling is 16,
matching the overall plan pass ceiling, with four
selector bits below the camera-history epoch. Older eight-callback packages
remain admissible; rebuild shader packages with the matching SDK.

The following limits are deliberate and visible:

- Perspective cameras only. Orthographic views report `PhotonCamera` and suggest
  a perspective camera or another graph.
- Reflection only: diffuse, metallic/roughness and isotropic conductors use the
  existing scene BSDFs. Coated diffuse reports the material-profile repair.
  Dielectrics shade through their legacy opaque fields; external transmission and
  glass caustics are unavailable to this graph. Photon continuation in
  `photons.slang` and camera continuation in `path.slang` share
  `TrySampleFgBsdf`, which uses the reflection BSDF, shading cosine and
  proposal density. This profile has no importance correction for tilted
  shading normals. See the [adjoint scattering conventions](../architecture/renderer-systems.md#adjoint-scattering-conventions)
  for the transport contract a future light-side implementation would need.
  Low-roughness conductors use random replay. Other surfaces reconnect.
- Indirect photons originate from finite mesh, point and spot sources. Environment
  and directional sources contribute through direct lighting and terminal camera
  emission, not through indirect photon transport.
- Camera rays use pixel centers. Camera/World edits and resize restart the sampling
  epoch, histograms and reservoirs. There are no motion vectors, moving-geometry
  photon replay, cross-camera splats or motion-history confidence interpolation.
  Static reprojection reduces caustic confidence interpolation to the same pixel's
  confidence, independent of the number of backprojected photons.
- The gather radius is fixed and the transport depth is bounded. The output is a
  biased photon-density approximation, not an unbiased or consistent full rendering
  equation solver. No denoiser or temporal reconstruction establishes parity.
- Global-map construction, spatial reuse and guiding require a whole-image dispatch.
  Keep ray tile count at one. A row-band dispatch reports `PhotonDispatch` and
  suggests reducing capture resolution or selecting another graph; it cannot
  publish a partial photon map as a correct whole-image estimate.
- The hash grid and 4×4 atlas are correctness-oriented bounds. Million-photon,
  large-scene performance, animated glass and the paper's quality/speed claims
  require separate qualification; a populated viewport alone establishes none of them.

The independent CPU oracle in `guided_fg_oracle.cpp` traces reflection paths with
CPU reference BSDFs and brute-force triangle intersections, then performs disc
photon density estimates. CPU tests cover diffuse flux, glossy-to-diffuse caustic
classification, empty/support rejection, guiding energy conservation and reversible
reconnection. The GPU parity test executes the template's own core functions for
flux density, reconnection, balance weights and backprojection against float64
checks. Graph execution tests compare raw linear emission with CPU intersection,
exercise all ten callbacks and scene-history reset, and compare guided/reused image
means with independent sampling. A 64-frame test splits one point source into 64
coincident, equal-total-intensity sources and checks raw linear image means within
15%, exercising per-light quota normalization.

The `[guided-fg][template]` image case reads
`tests/scenes/reflective_caustics/reflective-caustics.luscene.json`. Import this
source into a World to use its authored camera, finite one-sided emitter,
diffuse panel, finite glossy reflector, isolated receiver strip and shielded
receiver. The image comparison uses 24×16 pixels, a 0.25 m disk, two photon
events, zero glossy camera-prefix events and 32 complete samples per seed
(1, 17 and 43). Each frame launches 384 uniform photon paths. Guiding and both
forms of reuse are off. The CPU traces triangles independently and sums the
disk estimate and the visible-caustic splats separately. The GPU reads the
production Shade accumulation. The receiver crop uses columns [6, 17) and
rows [4, 12), and the blocked control uses column 20 and rows [7, 9), in
top-left pixel coordinates. Directly visible caustics use a perspective pixel
splat. The gather radius controls the final gather and caustics behind a
glossy camera prefix.

The frozen guide math test uses 53 paths in each schedule. The skewed histogram
allocates 50 guided paths and leaves three uniform paths. It checks the assigned
cell and flux of every path, probes the leftover weight in every cell, and
integrates the combined proposal's power in each cell. A zero-score cell still
has support. The analytic edge test uses uniform unit incident flux on a
half-plane. It checks the disk's expected edge response and exposes leakage
to a disconnected parallel probe inside the plane tolerance. The no-reuse
image fixture uses the same scene source as the Editor capture below.

A Metal run on Apple M5 completed all 32 samples per pixel for each component.
These are linear red-channel crop means. The paired standard error is computed
from the three GPU-minus-CPU differences.

| Component | CPU mean | Metal mean | Paired standard error |
| --- | ---: | ---: | ---: |
| Final gather | 0.00046985 | 0.00049891 | 0.00003733 |
| Directly visible caustics, uniform | 0.00388400 | 0.00380145 | 0.00014964 |
| Directly visible caustics, frozen guide | 0.00497193 | 0.00476042 | 0.00074978 |

The CPU retained 4,479, 4,476 and 4,424 diffuse photon records out of 12,288
launched paths per seed. It projected 198, 180 and 184 visible-caustic records,
respectively. Under the frozen histogram each frame assigns 376 paths to
cells and leaves eight uniform paths. Cell 14 has zero input weight. Across
the three seeds that cell emitted 43, 53 and 56 paths and contributed 4, 6 and
8 visible caustic samples in the CPU record. The standalone installed SDK
read the cooked World and returned a seed-1 visible-caustic crop mean of
0.00386326, with all 384 pixels completed and zero failures. The blocked
crop returned zero in both hosts. For seed 1, graph setup took 7.20 s for final gather and 8.07 s for visible caustics. The first
32-frame captures took 1.45 s and 1.41 s, respectively. The five photon and
reservoir buffers for this extent occupy 64 MiB plus 312 KiB of logical storage
per live graph. This figure excludes scene, film, and backend allocations.

To capture the saved World, run the Editor's hidden `[.guided-fg-world]` case
with `LUDUS_FG_WORLD_PACKAGE` set to the native no-reuse visible-caustic
`.lurgrt`, `LUDUS_FG_WORLD_PATH` set to the saved World, and
`LUDUS_FG_WORLD_OUTPUT` set to a fresh directory. The test opens the saved
World and exports its resident scene, then records the graph capture and a pair
of 4,096-sample RT1 captures at four scattering events.
The paired CPU and Metal RT1 captures returned a red-channel indirect crop
mean of 0.00531172 with 4,096 completed samples per pixel. The RT1 indirect
channel combines later-surface paths. Treat the comparison with the photon
channels as a transport comparison. The independent CPU photon estimates
check the actual disk and splat estimators. The Editor and installed-SDK
graph captures used identical cooked scene bytes. Their raw caustic outputs
differed by at most 2.10 × 10⁻⁹ in any channel.

### Glossy camera parity and physical receiver edge

The glossy-camera regression uses the same reflective-caustics World. Its
24×16 perspective view looks from `(-3, 1.1, 1.9)` toward `(0.92, -0.25, 0.53)`
with a 0.17 rad vertical field of view. The camera samples one finite glossy
event and the photons trace two events. Each frame launches 384 photon paths.
The 0.25 m gather disk uses uniform emission with guiding and both forms of
reuse off. The CPU traces the glossy bounce independently and evaluates the
fixed-radius caustic density through its sampled BSDF throughput. Metal runs all
ten production graph passes and reads component 4 from the raw accumulation.

The installed SDK on Apple M5 captured the same cooked World bytes at three
budgets for seeds 1, 17 and 43. Every pixel completed and all pass failure
counters were zero. All three RGB channels met the paired tolerance at each
budget. The tolerance is five paired standard errors plus 3% of the CPU mean
for projections and gather-boundary differences. The table shows the red
channel and the paired standard error across seeds.

| Samples per pixel | Launched paths per seed | CPU image mean | Metal image mean | Paired standard error |
| ---: | ---: | ---: | ---: | ---: |
| 32 | 12,288 | 0.00113276 | 0.00116721 | 0.00004916 |
| 128 | 49,152 | 0.00114900 | 0.00111945 | 0.00006107 |
| 512 | 196,608 | 0.00113887 | 0.00112590 | 0.00002776 |

At 128 samples the regression also compares red means in pixels where the
CPU path landed on the disconnected strip in at least one eighth of samples
and at least half of reflected receiver hits. The region contains 6–7 pixels
per seed and its red means are 0.00091173 on CPU and 0.00073361 on Metal, with a
paired standard error of 0.00018846. At 512 samples the CPU retained 2,989,
2,931 and 2,934 caustic records and counted 2,161, 2,199 and 2,096 camera samples
reaching the strip through the reflector. In the repeated SDK capture, setup
took 7.40 s and seed 1 took 23.85 s across the three capture intervals through
512 samples, including readbacks. The five photon and reservoir buffers used
64 MiB plus 312 KiB of logical storage. Peak reported logical graph storage was
72,143,260 bytes across resources.

The native Metal Editor also captured component 4 using a copy of the saved
World with the glossy camera pose. The installed SDK used the Editor's cooked
scene export. Both completed 32 samples per pixel with zero failures.
Their raw captures differed by at most 2.43 × 10⁻⁸ in any pixel channel.
The Editor's separate depth-four RT1 indirect crop was 0.02059681 on both CPU
and Metal at 4,096 completed samples per pixel. That crop includes other
indirect paths alongside the glossy caustics.

The world-space sweep evaluates the same CPU disk at eight column centers across
the strip's X span and at 40 main-receiver and eight disconnected-strip row
centers. It measures the photon kernel before the glossy camera lobe. Distances
are relative to the main receiver's physical edge. The disconnected strip is
0.02 m beyond that edge and 0.015 m off its plane. Cross-surface excess is the
strip mean contributed by photons recorded on another receiver, measured from
the same photon draws. The independent radius-free reference bins emitted
caustic flux on its hit surfaces over 9,437,184 paths from seeds 701, 1701 and
2701. Patch width is the distance between the 10% and 90% quantiles of main
receiver area-integrated red radiance in the sampled band.

| Samples per pixel | Main area-integrated red | Patch width (m) | Strip mean red | Strip cross-surface excess |
| ---: | ---: | ---: | ---: | ---: |
| 32 | 0.00137163 | 0.67575 | 0.00165761 | 0.00100747 |
| 128 | 0.00128614 | 0.71312 | 0.00198567 | 0.00105340 |
| 512 | 0.00133412 | 0.71377 | 0.00190655 | 0.00098551 |
| Radius-free reference | 0.00130441 | 0.67583 | 0.00321163 | 0 |

At 512 samples, the three-seed standard errors for patch width and strip excess
were 0.01155 m and 0.00006251. The disk broadened the measured patch by about
0.038 m relative to the radius-free profile. It also admitted foreign photons
on the strip while smoothing the strip's own caustic. The strip's net red mean
was 0.00131 below the radius-free result even with the foreign contribution.

Run the renderer test named
`Guided FG matches the CPU disk estimate for caustics seen through a glossy reflector`
for the 128-sample regression. Run `ludus_render_graph_ray_tests '[.guided-fg-edge-profile]' -s`
to print the physical rows for the three budgets and the radius-free reference.

## Use the built-in ReSTIR GI template

The **ReSTIR GI — path resampling for indirect lighting** template (`restir-gi`)
implements Yaobin Ouyang, Shiqiu Liu, Markus Kettunen, Matt Pharr and Jacopo
Pantaleoni, [*ReSTIR GI: Path Resampling for Real-Time Path Tracing*, Computer
Graphics Forum 40(8), High-Performance Graphics 2021, pp. 17–29](https://doi.org/10.1111/cgf.14378).
Every pixel traces one indirect sample point per frame and path traces the light
that point scatters back. Reservoirs then share good sample points across frames and
nearby pixels. Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Indirect --template restir-gi --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. Every pass issues native ray queries, so the template
requires native ray tracing; a `wgsl`-only package is rejected with a `Capability`
diagnostic. **Apply Configuration Template...** and Quick Add also offer the
`RestirGi` configuration, with `scene`, `view` and `color` inputs and a required
`color` output. Imported programs have `RestirGi`-prefixed IDs and sources under
`restir_gi/main_shaders/`. Import raises the shared ray technique's budgets to five
surface and sixteen visibility queries per invocation. The root graph accumulates
and tone maps the shaded color; remove its **Accumulate** node to see each frame's
real-time estimate instead.

The **Default** configuration's four scene compute passes map onto the paper's workflow (its Figure 4). Each pass
traces its pixel's camera ray to the same visible point. Three **Buffer** nodes,
sized from the color target through a texture-derived **RenderSize**, hold the
paper's three image-sized buffers:

| Pipeline node | Function | Buffer ports | Work |
| --- | --- | --- | --- |
| `initial` | `GenerateInitialSample` in `initial.slang` | `samples` | Algorithm 2: sample a direction, trace the sample point, estimate its outgoing radiance |
| `temporal` | `ResampleTemporal` in `temporal.slang` | `samples`, `temporalReservoirs` | Algorithm 3: merge the initial sample into the pixel's temporal reservoir |
| `spatial` | `ResampleSpatial` in `spatial.slang` | `temporalReservoirs`, `spatialReservoirs` | Algorithm 4: merge similar neighbours' temporal reservoirs into the pixel's spatial reservoir |
| `shade` | `ShadeRestirGi` in `shade.slang` | `spatialReservoirs` | Emission, direct lighting and the RIS estimate of indirect lighting |

`samples` stores 32 bytes per pixel (the sample point's triangle and barycentrics,
its radiance, the source PDF and the frame). Each reservoir stores 64 bytes per
pixel: the sample, `W`, `M`, the visible point's triangle and barycentrics, the
scene generation and the extent. At 1920 × 1080 the three buffers take 332 MB.
Positions and normals are rebuilt from the stored triangles with `GetSurfaceHit`,
so neither buffer quantizes them. Every pass reads only records that earlier passes
finished, and writes only its own pixel's record, so no pass races another and no
reservoir is double-buffered. A pass that fails stores its failure reason in its
record; later passes report that reason instead of hiding it.

The sample point's radiance `L_o` is reflected light only: next-event estimation at
the sample point, plus `RESTIR_GI_PATH_BOUNCES` further BSDF-sampled vertices, each
with next-event estimation combined by the power heuristic (section 4.1, Figure 5).
Emission at the sample point and sample rays that reach the environment are left
out, because the shade pass estimates direct lighting at the visible point with
light and BSDF sampling, as the [MIS template](render-graph-templates.md#compare-light-and-bsdf-sampling-with-mis)
does. Resampling follows the paper:

- **Target function.** The luminance of `L_o` (Equation 10), or of
  `L_o · f · cos` (Equation 9) with the scattered-target setting. The target is zero
  where the sample point lies below the visible point's hemisphere.
- **Reconnection Jacobian.** A sample reused at another visible point is weighted by
  `|J| = (|cos φ_r| / |cos φ_q|) · (‖x_q − x_s‖² / ‖x_r − x_s‖²)` (Equation 11).
- **Spatial reuse.** Neighbours are chosen uniformly in a disk of 10% of the image's
  larger dimension, halved after each neighbour that provides no sample, down to
  3 pixels. They must pass the similarity test: normals within 25° and depths within
  5%. Spatial reservoirs with fewer than half their sample limit use the sparse
  neighbour count (section 5).
- **Unbiased reuse.** A neighbour's sample is merged only if it is visible from this
  visible point (Algorithm 4, lines 12–13). The count `Z` then keeps only the `M`
  of candidates whose own visible points could have proposed the selected sample:
  above their hemisphere and visible (lines 16–19). The biased variant traces none
  of these rays and normalizes by every merged `M`.

| Setting | Default | Range |
| --- | --- | --- |
| Initial sample directions (0 uniform hemisphere, 1 cosine-weighted) | 0 | 0–1 |
| Target includes BSDF and cosine (Equation 9) | Disabled | Enabled/disabled |
| Path bounces after the sample point | 1 | 0–2 |
| Temporal reuse | Enabled | Enabled/disabled |
| Temporal reservoir sample limit (M) | 30 | 1–1000 |
| Spatial reuse | Enabled | Enabled/disabled |
| Spatial reservoir sample limit (M) | 500 | 1–10000 |
| Spatial neighbours | 3 | 0–7 |
| Spatial neighbours below half the sample limit | 7 | 0–7 |
| Unbiased reuse (visibility rays) | Enabled | Enabled/disabled |

The defaults are the paper's: uniform hemisphere sampling and Equation 10, which
section 6 found more stable, and `M` limits of 30 and 500. One path bounce gives
two-bounce global illumination. The settings are compile-time constants like the
[ReSTIR DI settings](#use-the-built-in-restir-di-template), so a change rebuilds the
shaders and starts with empty reservoirs.

Departures from the paper, also listed in `reservoir.slang`:

- Algorithm 4 writes `p̂′ = p̂ / |J|`, while section 4.2 divides the source PDF by
  `|J|`. The template multiplies the resampling weight by `|J|`, which is what
  dividing the PDF means, and which makes reuse agree with the estimator without
  reuse (below).
- There are no motion vectors. Temporal history is the same pixel's reservoir. It is
  kept when its visible point passes the similarity test, and shifted to this frame's
  visible point with the Jacobian, a visibility ray and the count `Z`. With a still
  camera the visible points are identical and none of these change the weight.
- The paper uses 9 neighbours while a spatial reservoir is sparse. The template
  allows 7: with two visibility rays per neighbour and two for the previous spatial
  reservoir, that fills the interface's limit of 16 visibility queries.
- Spatial reuse also merges the pixel's own temporal reservoir, so fresh samples
  reach the spatial reservoir when no neighbour is similar. Spatial reservoirs never
  reuse other spatial reservoirs (the paper's Figure 10): that would read records
  that the same pass writes.
- Sample points are assumed Lambertian when reused elsewhere, as in the paper's
  implementation (section 5). Directions are sampled around the interpolated vertex
  normal; normal maps change the BSDF evaluation only.
- The scene is static within a scene generation. A World edit starts a new
  generation, which empties every reservoir, so the periodic sample validation of
  section 4.3 is not implemented. Multi-bounce paths run in every pixel rather than
  in a quarter of the tiles.

The root and library also offer **Production**, adapting Wyman and Panteleev's
[2021 production ReSTIR paper](https://doi.org/10.2312/hpg.20211281), sections 6.2
and 7.1, to this GI estimator. **Default** and the imported `RestirGi` snippet
retain the four-pass implementation above. A complete new package includes both
configurations; existing project-owned copies are not replaced.

Production runs one scene compute pass: it traces the visible point, generates the
fresh path sample locally, merges this pixel's previous reservoir and one
previous-frame disk neighbour, shades their contributions, and writes one new
reservoir. The initial source distribution and path estimator are shared with the
Default configuration; fresh samples remain local rather than passing through an
intermediate buffer or depending on another pass's sample counter. No current-frame
neighbour result is read and no second camera ray is needed. One 128-byte-per-pixel
history buffer holds two 64-byte banks, selected by frame parity. Reads require
the immediately preceding sample index and matching scene generation, extent and
layout. Every invocation writes its own record in the other bank. Each borrowed
history's `M` is bounded by the temporal limit; the result uses the spatial limit.
The separate spatial-neighbour-count settings apply to Default; Production uses
one tap, as recommended by section 6.4 of the production paper. Temporal/spatial
enable switches, source distribution, target, bounce count and sample limits apply
to both. Path sampling, reservoir coins, neighbour selection and direct lighting
use disjoint addressed random dimensions within the fused pass.

GI retains its reconnection Jacobian and support tests. In unbiased mode it computes
a separate visibility-dependent `Z_i` for **each shaded candidate**, including
zero-weight source reservoirs where their receivers could generate that candidate.
The candidate contribution is `f_i × w_i / (Z_i × target_i)`, where
`w_i = target_i × |J_i| × W_i × M_i`. This is the conditional expectation of the
same reservoir-selection estimator; the selected candidate's `Z_i` also finalizes
the reservoir forwarded to the next frame. Replacing every `Z_i` by `sum(M)` would
incorrectly transfer the biased DI shortcut. The existing **Unbiased reuse** setting
still controls the explicit biased GI alternative.

Global light pools do not replace GI's receiver-dependent path samples. Approximate
DI visibility reuse is not applied to GI's reconnection or normalization queries;
those queries preserve the existing unbiased-mode contract. The shade kernel fits
within five surface/sixteen visibility query budgets: at the maximum two path
bounces it traces the primary ray, the sample-point ray, two continuations and the
visible point's direct-light BSDF ray. The maximum-bounce cosine-source/scattered-
target profile is also covered by a GPU regression. Direct lighting,
scene-generation invalidation and the Lambertian sample-point approximation are
unchanged. No GI speedup or production-paper DI equivalence is claimed.

Evidence, on an Apple M5 GPU with Metal, in a diffuse Cornell box at 96 × 64 lit only
by its ceiling light (`[restir-gi]` in `ludus_render_graph_ray_tests`):

- **Unbiased.** After 256 frames, the image mean with temporal and spatial reuse
  (0.285, 0.286, 0.241) agrees within 0.3% with the template's own estimator without
  reuse (0.285, 0.287, 0.241), which keeps each pixel's initial sample with weight
  `1 / p_q`. The Veach and Guibas template's direct lighting alone reads 0.204, so
  indirect lighting adds about 40% that both estimators share.
- **Less error.** After 32 frames of resampling, one frame with reuse has 2.5 times
  less mean squared error than one frame without it (0.0064 against 0.0161), against
  an independently seeded 2048-frame image. Both frames carry the same direct
  lighting noise, so the indirect gain alone is larger.
- **Biased reuse** renders failure-free; in the closed box, where every wall sees
  most others, its mean stays within 0.1% of the unbiased one.

Vulkan has not been run for this template. See the canonical
[package](../../modules/graphics/renderer/render_graphs/restir_gi/main.lurender.json).

Thanks also to Benedikt Bitterli, Chris Wyman, Matt Pharr, Peter Shirley, Aaron
Lefohn and Wojciech Jarosz for the reservoir algorithms the paper builds on, to
Eric Veach and Leonidas J. Guibas for the power heuristic, and to Tom Duff, James
Burgess, Per Christensen, Christophe Hery, Andrew Kensler, Max Liani and Ryusuke
Villemin, [*Building an Orthonormal Basis, Revisited*, JCGT 6(1), 2017](https://jcgt.org/published/0006/01/01/),
for the tangent frame of the hemisphere samples.

## Use the conditional ReSTIR template

Choose **Conditional ReSTIR — suffix path tracing** in New Render Graph, canvas
Quick Add, or Apply Configuration Template. The CLI and installed SDK expose the
same editable package:

```bash
ludus render-graph new graphs/Conditional --template conditional-restir --output offscreen \
  --renderer-static --profiles metal
```

Use `spirv` for Vulkan. The `ConditionalRestir` configuration takes `scene`, `view`
and `color`, and outputs `color`. Four scene compute passes generate fresh suffix
proposals, merge temporal history, merge spatial neighbours, and shade. Each of
the three render-sized buffers holds one 96-byte record per pixel; accumulation
and tone mapping happen after shading. Native ray queries are required. At
1920 × 1080 the three suffix buffers use about 597 MB, excluding scene and image storage.

This implements variable-length Suffix ReSTIR PT using Markus Kettunen, Daqi Lin,
Ravi Ramamoorthi, Thomas Bashford-Rogers and Chris Wyman's [*Conditional Resampled
Importance Sampling and ReSTIR*, SIGGRAPH Asia 2023, sections 4–7, Equations 12–17
and 22](https://doi.org/10.1145/3610548.3618245). Thanks to the authors for conditional
unbiased contribution weights and independent final-gather prefixes. This version
uses a common marked surface-area domain, rather than their prototype's
view-conditioned BSDF proposal and hybrid shift. A suffix stores either an
emissive mesh endpoint or a scattering point, its first outgoing direction, and
a cached multi-bounce transport coefficient. The first suffix BSDF is deliberately
excluded from that coefficient: both BSDFs on the gather connection must be
evaluated for the new incoming direction. Glossy and coated receivers therefore
do not reuse radiance evaluated for a different view.

The declared integral is primary emission plus mesh-emitter reflection paths with
one through `1 + CRIS_PREFIX_BOUNCES + CRIS_SUFFIX_BOUNCES` scattering vertices.
This is a finite-depth path-tracing integral, not an infinite-series estimator.
The default admits five scattering vertices. Set `CRIS_SUFFIX_BOUNCES` to zero
for the former endpoint specialization; additionally set `CRIS_PREFIX_BOUNCES`
to zero for direct mesh lighting alone. With a delayed prefix, primary direct
lighting and secondary-prefix gathering own disjoint scattering orders.

The initial pass draws a supporting camera prefix, optionally ending at a
BSDF-sampled secondary surface, independently of suffix generation. It then draws
a suffix scattering count uniformly from zero through `CRIS_SUFFIX_BOUNCES`:

- Zero selects an emissive endpoint using uniform emitter, triangle and area
  proposals, with `CRIS_INITIAL_CANDIDATES` internal RIS candidates.
- Positive counts select the first suffix point uniformly among all scene triangles
  and in its area. A one-vertex scattering tail uses terminal next-event estimation
  (NEE). Longer tails draw the first outgoing direction uniformly on the sphere,
  trace later edges with the material's BSDF, and terminate with mesh-light NEE.
  Each tail represents exactly its sampled length. Intermediate emitter hits do
  not add emission, because the length's terminal NEE already owns that contribution.

The cached coefficient contains the outgoing cosine, proposal reciprocals, later
BSDF transport weights and terminal visibility. Coatings retain the walk's returned
weight instead of reconstructing it from a new BSDF evaluation. Independent material
random events are used at successive vertices and at both gather BSDFs. No tail
is retraced in temporal reuse, spatial reuse or final gathering.

The initial area weight is multiplied by the reciprocal length probability.
Internal endpoint RIS produces **one** canonical mixture sample: its published
confidence is one regardless of the sampled length. Giving shorter paths a larger
confidence because they used more internal endpoint candidates would bias later
confidence-weighted reuse.

All prefixes share the complete marked suffix domain. The target combines a prefix-independent
intrinsic coefficient luminance with unshadowed connection luminance:
`intrinsic × (1 + connection / (intrinsic + connection))`, where `intrinsic` has
a positive floor. Retargeting any fixed suffix between prefixes therefore changes
its target by at most a factor of two, including missed supporting prefixes.
This regularizes sample selection; final radiance and contribution weights are
never clamped. Zero-radiance tails retain positive proposal support. Coatings use
a base-lobe selection surrogate; final shading uses the layered BSDF. No source-side visibility or hemisphere
rejection removes area support. The identity shift in this common domain has
Jacobian one. A source reservoir contributes `target_here × W_source × M_source`;
the final weight is `sum / (M_total × selected_target_here)`, finalized before
confidence is capped. Constant confidence shares partition unity, so this proposal
does not need the support-dependent canonical MIS correction required by the
paper's BSDF-conditioned reconnection domains. Fresh canonical suffixes are still
injected every frame. Tail occlusion and ordinary BSDF rejection are zero-valued
marked outcomes, not discarded proposal domains.

The shade pass draws a new integration prefix from a separate addressed random
scope, tests the connection visibility, and multiplies the stored conditional area
weight by the integration prefix's transport weight (Equation 22). Neither the
integration prefix nor its throughput participates in suffix selection.

Graph settings are available from the canvas's node Details as well as Properties:

| Setting | Default | Meaning |
| --- | --- | --- |
| `CRIS_PREFIX_BOUNCES` | 1 | Delay the gather by one BSDF-sampled edge; zero gathers at the primary surface. |
| `CRIS_SUFFIX_BOUNCES` | 3 | Maximum scattering vertices in a cached suffix, 0–7; zero stores emissive endpoints only. |
| `CRIS_INITIAL_CANDIDATES` | 8 | Internal endpoint RIS candidates when the sampled suffix count is zero, 1–32. |
| `IS_CRIS_TEMPORAL_ENABLED` | true | Merge the preceding frame's conditional reservoir. |
| `IS_CRIS_SPATIAL_ENABLED` | true | Merge completed neighbours' temporal reservoirs. |
| `CRIS_HISTORY_LIMIT` | 30 | Cap represented confidence after finalization, 1–1000. |
| `CRIS_SPATIAL_NEIGHBORS` | 3 | Screen-space neighbour attempts, 0–7, within an eight-pixel radius. |

History validates its layout, both configured depths, scene generation, extent and
preceding frame. Spatial reads use the completed temporal buffer with separate
output storage. Failed records carry their original diagnostic to later passes.
The initial pass budgets eight surface queries: camera, optional prefix edge and
up to six cached-tail continuation queries. Shading needs at most two surface and
two visibility queries. Arbitrary sampled lengths are supported within this native
query bound; longer configured paths require a continuation-dispatch implementation.

Hybrid shifts, prefix resampling, motion reprojection and world-space nearest-neighbour
gathers are not implemented. Analytic lights and environment illumination remain
outside this mesh-light integral; the environment is displayed only when the primary
camera ray misses. The primary surface lies past any smooth glass the camera sees
through (`FollowSpecularChain`), and suffix continuations refract through glass,
but a smooth-glass reconnection or terminal vertex contributes nothing, because
reconnection and terminal next-event estimation cannot reach a delta lobe; glass
caustics are therefore absent. Uniform area and sphere proposals preserve support but can have high variance,
especially for narrow glossy lobes, nearby coplanar geometry and long paths. This
implementation makes no performance or variance-improvement claim.

The `[conditional-restir]` GPU regressions compare raw linear RGB against the
independent CPU path tracer using matched center rays and scattering counts of
one, two, four, five and nine. The CPU uses emitter-power proposals and BSDF/light
MIS; it shares neither reservoirs nor tail weights with the GPU. Both reuse-disabled
and reused GPU configurations are exercised, with no denoising. Coated-material
and scene-replacement cases are included. Validation uses Apple M5 Metal on
macOS 26.6 with Clang 23.1.3. The CPU oracle uses 128 samples per pixel; GPU
comparisons use 2,048 frames for the default/direct modes and 4,096 for depth and
material cases. Per-channel image means must agree within 5%; subtracting the
independent direct result isolates indirect energy with a 10% tolerance. An
emission-only case agrees within 0.001% over two GPU frames. These statistical
checks qualify this mesh-light profile on Metal; Vulkan execution and full batch
qualification remain separate. Template tests cover installed SDK relocation,
capability rejection, preserved destinations, editor creation, canvas configuration
import, shader closure, settings and the maximum query-budget contract.
