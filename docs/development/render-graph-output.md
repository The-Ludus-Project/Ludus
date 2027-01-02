# Scale, denoise and tone map output

Choose render sizes and add the passes that turn rendered radiance into the displayed image.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## Upscaling presets

**Bilinear and MetalFX Spatial are executable** in the single-sample RGBA8
renderer profile. MetalFX Spatial requires a supported Metal device and the
system MetalFX framework. Other vendor presets remain authoring-only and report
a mapped `Capability` diagnostic when selected. No algorithm is substituted automatically. An unused preset can remain in a graph
without blocking its existing render path. Validation/build failure retains the
previously drawable generation.

Use **Create Node → Upscale — Bilinear** or **Upscale — MetalFX Spatial**
on the canvas, or **Upscale — … (draft)** for an unavailable vendor preset. The same choices are available in
Properties' Add Node picker. Both create the same version-2 supporting operation:

```json
{"id": "upscale", "kind": "Upscale", "algorithm": "dlss-sr"}
```

These are **node presets**, not complete renderer configuration templates. Each
preset inserts an unused, sized target group around the fixed interface for one algorithm; vendor work is owned by a
Renderer/RHI adapter rather than a user-authored ComputePipeline shader.
Select **Edit Node…** on the canvas or use Properties to change `algorithm`.
Changing temporal to spatial requires disconnecting any ports that would disappear;
the editor rejects the edit and preserves wires until that is done. Creation,
changes, wiring, removal, copy/paste, undo/redo and Save use the ordinary document
operations. Properties may stay hidden throughout canvas authoring.

| Algorithm identity | Preset | Interface |
| --- | --- | --- |
| `bilinear` | Bilinear (implemented) | Spatial |
| `dlss-sr` | DLSS Super Resolution | Temporal |
| `fsr-1` | FSR 1 spatial | Spatial |
| `fsr-2` | FSR 2 temporal | Temporal |
| `fsr-3` | FSR 3 upscaling | Temporal |
| `metalfx-spatial` | MetalFX Spatial (implemented on supported Metal devices) | Spatial |
| `metalfx-temporal` | MetalFX Temporal | Temporal |
| `xess-sr` | XeSS Super Resolution | Temporal |

All presets consume `color: ColorTexture` and
`destination: ColorTexture`, and expose `color: ColorTexture` as the written
version of the destination. The source texture determines input resolution; the
separate destination determines output resolution. Targets can use the existing
fixed or shared RenderSize policies. The canvas infers the output descriptor
from destination storage. No quality preset silently changes either resolution.

Temporal presets additionally declare the following required per-frame inputs:

| Input | Graph type | Intended adapter contract |
| --- | --- | --- |
| `depth` | DepthTexture | Current frame depth |
| `motion` | ColorTexture | Current-to-previous motion in RG; multiply by `motion_scale` to obtain render pixels, excluding projection jitter |
| `jitter_pixel` | Float2 | Current projection jitter in render pixels |
| `motion_scale` | Float2 | Per-axis conversion from encoded motion to render pixels |
| `exposure` | Float32 | Positive linear exposure multiplier |
| `reset` | UInt32 | Zero retains history; nonzero resets it, including camera cuts |

These names record a draft interface, **not an implemented native texture ABI**.
The current RGBA8 graph texture vocabulary cannot establish HDR or motion-vector
precision. Typed wiring checks remain active, including on unused branches. Vendor presets
do not allocate history or perform SDK resource/content validation. A future
adapter must qualify texture formats, color/exposure and depth conventions,
initialization, resource aliasing, dynamic extents, jitter/motion producers and
history lifetime before execution is admitted. The current raster profile does
not manufacture these temporal inputs. There is no automatic algorithm fallback.
The draft also declares no reactive, responsive or transparency-and-composition
mask. FSR, XeSS and MetalFX accept such masks, and DLSS does not. Without one, an
adapter cannot weight surfaces that have no motion, such as particles and
transparency. An adapter that admits that content must first define a portable
mask input and its mapping to each algorithm. See
[temporal technique selection](../architecture/renderer-systems.md#modern-technique-selection).
Frame generation, ray reconstruction, driver overrides and SDK version selection
are separate work and are not represented by these super-resolution presets.

Thanks to NVIDIA, [DLSS Programming Guide](https://github.com/NVIDIA/DLSS/tree/main/doc),
AMD, [FidelityFX Super Resolution 2.3.3, Inputs](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-temporal/),
Apple, [MTLFXTemporalScaler](https://developer.apple.com/documentation/metalfx/mtlfxtemporalscaler),
and Intel, [XeSS Super Resolution Developer Guide](https://github.com/intel/xess/blob/main/doc/xess_sr_developer_guide_english.md),
for the spatial/temporal input distinction. Ludus adapts that distinction into a
shared draft interface; it does not copy their SDK implementations or imply
that their native contracts are interchangeable.

### Run MetalFX Spatial

Create **Upscale — MetalFX Spatial**, then wire the source renderer's stored color
output to `color` and the distinct output-sized target to `destination`. Route the
camera target and final presentation/export through that destination, as in the
bilinear workflow below. Its OutputSize and RenderSize providers use the same
**Project → Project Settings → Rendering resolution** output resolution and render scale controls.
Output width and height must each be at least the render dimensions; equal sizes
are allowed. Odd viewport dimensions follow the existing size-provider rounding.

Edit `color_processing` through **Edit Node…** on the canvas or Properties:

- **Linear** (default, including older nodes without this field): stored RGBA8
  channels represent linear light in [0,1]. Use with the ordinary linear raster path.
- **Perceptual**: stored channels already represent tone-mapped perceptual/sRGB
  values in [0,1]. Choose it when the source producer performs that encoding.

```json
{"id": "upscale", "kind": "Upscale", "algorithm": "metalfx-spatial", "color_processing": "Linear"}
```

Neither mode inserts tone mapping, display conversion or anti-aliasing. Apple
recommends perceptual input after tone mapping and an anti-aliased, noise-free
source; Spatial does not reconstruct temporal history or provide temporal AA.
The current graph adapter supports RGBA8 only, with one mip, layer and sample;
HDR formats and temporal inputs are outside this profile. Temporal MetalFX stays
an unavailable authoring preset.

Scaler setup can compile vendor pipelines, so Ludus prepares and reuses it between
frames. Scene and camera edits reuse the scaler; dimension changes prepare a new
attachment/effect generation before publication. Pending or failed replacements
retain the previous drawable view. Offscreen output is written directly; surface
output uses a private RGBA8 intermediate and the existing fullscreen composition
pass. There is no CPU image transfer or per-frame scaler creation. Framework-private
GPU allocation sizes are opaque; RHI resource-instance limits still apply.
Unsupported devices/backends report `Unsupported` at runtime without fallback.

Thanks to Kelvin Chiu / Apple, [“Boost performance with MetalFX Upscaling”,
WWDC22 session 10103](https://developer.apple.com/videos/play/wwdc2022/10103/),
spatial setup and frame encoding (3:39 and 9:16), for the integration, color
interpretation and effect-reuse guidance. MetalFX owns the reconstruction algorithm.

### Run a bilinear upscale

Create the Bilinear preset to add OutputSize, RenderSize, render-sized source
storage and an output-sized destination as one undoable group. The initial render
scale is 1/2. Wire the existing renderer as follows:

1. Connect `OutputSize.size` to `RenderSize.output` and the destination Target's
   `size`. Connect `RenderSize.size` to the scene color and depth Targets' `size`.
2. Render the scene into those smaller color/depth Targets. Replace the preset's
   raw `color.texture → upscale.color` connection with the renderer's **written
   color output**, which must retain initialized contents.
3. Connect the output-sized destination Target to `upscale.destination` and the
   upscaler's color output to Export or Present. The camera's target must name
   that final destination; its rendered camera route survives the upscale.
   Present additionally requires an imported presentation Target; the preset's
   destination starts as an ordinary offscreen Target for Export.
4. Use Project Settings → Rendering resolution to edit the exposed provider pair,
   or edit either provider through its canvas menu. Build and Preview the graph.

The pass samples the source with bilinear filtering, edge clamping and normalized
pixel-center coordinates, covering the complete destination. Both textures must
be distinct, single-sample RGBA8 images; the source must be initialized offscreen
color with one camera route. Fixed dimensions and viewport-relative fractions
both work. Odd render dimensions round up using the existing size-provider policy.
Equal source/output dimensions are permitted. The pass interpolates stored RGBA
channels; it does not apply tone mapping, color-space conversion, sharpening,
alpha conversion or anti-aliasing. It needs no depth, motion, jitter or history.
This initial profile does not expose HDR texture formats or temporal reconstruction.

The installed renderer composition recipe supplies the shader stages. Its sampler
is explicitly linear/clamp; ordinary viewport composition retains its own sampling
policy. Shaders, buffers and pipelines are prepared outside drawing and reused
across camera/scene edits and resize. Replacement source bindings become visible
with their Ready scene/resource generation; pending or failed preparation retains
the last drawable view. RHI tracks attachment-to-sampling dependencies and leases
through submission completion. No CPU image copy or GPU readback runs in the pass.

### Present a fixed pixel grid on macOS

For a low-resolution raster project, keep the camera projection and the dither
pattern on the authored grid. The [Metal SDK fixture](../../tests/sdk_consumer/raster_baseline/pixel_grid.py)
builds two versions of the same `Default` graph. Each renders five opaque cubes
through the saved World camera to a single-sample **320 × 240** RGBA8Unorm
target with matching Depth32Float depth. The offscreen camera targets
`Main/color`. Use the `Main/output` Export in both hosts.

1. Leave **Four levels and ordered dither** (`EnablePixelPalette`) off to
   preserve the authored RGB bytes. Enable it and rebuild to run the
   [project fragment shader](../../tests/sdk_consumer/raster_baseline/pixel_grid.slang)
   in the color pass. Each channel rounds to adjacent codes among 0, 85, 170
   and 255. The upper code wins when the fractional interval reaches the
   threshold. From the top left, the repeating 2 × 2 thresholds are
   `[1, 5] / 8` above `[7, 3] / 8`. Black clear pixels stay black.
2. In the app, resolve `ScreenFit::IntegerFit` for the **backing pixel** extent
   from `GetNativeWindowInfo()`. Rebuild the presentation after resizing. Pass
   the exported texture, mapping and `PresentationTransfer::Srgb` to
   `PrepareSdrPresentation` and call `DrawPresentation` inside the acquired
   frame. The nearest sampler replicates the stored display codes. Keep the
   graph and export alive through submission.
3. On Retina, a resize from 320 × 240 to 640 × 480 points at backing scale 2
   changes the drawable from 640 × 480 to 1280 × 960. Applying the scale again
   would double both dimensions. Below 1×, `FractionalFallback` selects a
   centered aspect fit. Nearest minification skips texels and can lose dither
   phases.

| Drawable pixels | Content pixels | Left and top margins | Sampling |
| --- | --- | --- | --- |
| 640 × 480 | 640 × 480 | 0, 0 | 2 × 2 blocks |
| 1280 × 960 | 1280 × 960 | 0, 0 | 4 × 4 blocks |
| 854 × 602 | 640 × 480 | 107, 61 | 2 × 2 blocks |
| 256 × 200 | 256 × 192 | 0, 4 | 0.8× fractional fit |

**Scope.** The static raster profile has no general sampled input for a second
full-screen color pass. This fixture applies the effect to the final opaque
fragment before storage. Subsequent overlays would need their own policy.
World preview uses the fixed export and fits it to the widget. The Qt display
path has its own filtering, so inspect the export at native size to judge
phase. The app owns integer presentation. The built-in bilinear upscale
would interpolate the palette.

#### Run the pixel comparison

Use a logged-in Mac with Metal, the [development tools](../wiki/contribute/index.md),
Qt 6 including Quick and `macdeployqt`, Pillow, a development SDK with bundled
dependencies and the preview-enabled `ludus_editor_tests` executable. Supply
the Qt base prefix and choose a fresh output directory.

```bash
python3 tests/sdk_consumer/raster_baseline/pixel_grid.py \
  --editor out/build/macos-clang-development/apps/editor/ludus_editor_tests \
  --sdk out/install/macos-clang-development --qt "$(brew --prefix qtbase)" \
  --output out/pixel-grid
```

The driver stages a standalone consumer, cooks both graphs with the installed
SDK, bundles and signs the app locally, then moves it before launch. It compares
the World viewport raster capture at an 854 × 602 requested size and the SDK
export against independently projected RGB patches. Each mode repeats the
stationary pose and pans the orthographic camera by 0.025 m and 0.05 m from
the start. Edges move one and two source pixels left. The threshold at a given
screen pixel stays fixed even as a material moves through it.

The Metal drawable is framebuffer-only. The app checks the acquired size and
draws the same export and mapping to a readable RGBA8 attachment in the same
frame. Every RGB byte of that attachment, including magenta margins, must
match nearest replication or the fractional reference. This covers GPU
composition through submission. It does not measure panel scanout or the
window compositor. Inspect the per-case PNGs, logs and `results.json` under
the output directory. A pixel mismatch writes a difference image.

On 19 December 2026, World preview and the relocated Metal app passed
all 48 RGB comparisons on an Apple M5 at backing scale 2. Both hosts
used engine revision `eb224cba8`. The checks covered eight World exports,
eight SDK exports and 32 GPU presentations.
The west patch at (80, 160) was (40, 64, 180) throughout the bypass tile.
With the palette enabled the top row was (85, 85, 170), (0, 85, 170) and
the bottom row was (0, 0, 170), (85, 85, 170). In each mode the repeat
changed zero pixels. The two pans changed 576 and 1,152 pixels respectively
against the stationary export.

## Output and render resolution

Configure rendering resolution in the **project's saved render graph**. Select an
**OutputSize** or **RenderSize** node in Properties, or choose **Edit Node…** from
its canvas menu. These are renderer settings, saved and reviewed with the graph;
they are not machine preferences or shader compiler options. Separate graph
configurations can own different output sizes and render scales.

For everyday changes, open **Project → Project Settings → Rendering resolution**.
Choose the renderer configuration/provider pair, **Viewport pixels** or **Fixed
resolution**, and a **Render scale** preset or exact custom numerator/denominator.
The 100% preset uses 1/1. These controls edit the same nodes as the canvas;
Undo/Redo while focused in this section uses render-graph history. When several
RenderSize nodes share an OutputSize, editing that output changes all its consumers.

The built-in default renderer already exposes one pair (`outputSize` at Viewport
pixels, `renderSize` at 1/1), so its controls need no setup. An ordinary root
renderer with one color Target can use **Enable resolution controls** to add the
pair in one undo step. Fixed target dimensions are retained,
as are existing fixed/view-relative RenderSize dimensions and scale. Matching
fixed Targets (including depth) are wired to the new render provider. Custom or
ambiguous layouts are left intact with a setup message; expose the desired pair
on the canvas instead. Simply opening settings never creates or changes nodes.

**Save settings** saves the project descriptor and the active renderer's pending
graph edits. Editing the built-in default creates its project copy under
`graphs/Main/` on Save. The resolution values remain in the graph, so there is no
second resolution override in `ludus.project.json` or machine preferences.
Selecting another graph changes which providers these controls expose. Source-root
changes retain the existing save/discard confirmation for the previous renderer.
Lower render scale changes target sizing. Connect an explicit Bilinear Upscale
operation to reconstruct the full output; resolution controls do not insert passes
or make a vendor backend available.

- **OutputSize → Viewport pixels** follows the current viewport drawable in
  physical pixels, including display scaling and subsequent resizes. For an
  offscreen image or fixed resolution, choose **Fixed dimensions** and edit the
  pixel width and height.
- **RenderSize → From OutputSize** receives the output provider on its `output`
  input. Edit the adjacent multiply/divide controls for the render scale.
  **1/1** gives native resolution; **1/2** gives half the width and height.
  Each dimension uses `ceil(output × numerator / denominator)`, so 1921 × 1081
  at 1/2 becomes 961 × 541. Bounds are checked against the actual drawable at
  runtime, rather than the offline Plan's nominal reporting dimensions.

```json
[
  {"id": "outputSize", "kind": "OutputSize", "extent": "Viewport"},
  {"id": "renderSize", "kind": "RenderSize", "extent": "OutputSize", "scale": [1, 1]}
]
```

Connect `outputSize.size` to `renderSize.output`. Connect `renderSize.size` to
scene color/depth/motion Targets' `size` inputs, and `outputSize.size` to the final
output Target's `size` input. Those Targets use `"extent": "RenderSize"`, the
existing size-input representation. Both providers expose the existing
`RenderSize` graph value type, which can cross subgraph interfaces. Neither
provider allocates GPU storage or emits a GPU pass. Other targets, including
shadow maps, keep their independently authored dimensions.

New RenderSize nodes default to **From OutputSize**, with a 1/1 scale. Existing
fixed, texture-derived and view-relative RenderSize records retain their saved
behavior and controls. A derived RenderSize accepts fixed output dimensions or
the full viewport reference. A second already-scaled view reference is rejected;
this keeps output ownership explicit and avoids ambiguous repeated rounding.
A connected `output` input must be disconnected before changing the RenderSize
source policy. Rejected edits preserve the graph, wires and history.

Every **Upscale — … (draft)** preset now inserts one unused group: an OutputSize
provider, a RenderSize provider at 1/2, render-sized source targets, an output-sized
destination target and the Upscale node. Color, depth and motion sources use
RenderSize; destination uses OutputSize. Edit the two named size providers to
configure that preset. The entire insertion is one undoable operation, and IDs
are made unique when multiple presets coexist. The preset does not replace the
active renderer path or invent scene/motion producers. Its source targets need
authored render passes and its temporal values need per-frame providers.
Vendor execution remains explicitly unavailable as described above.

## Share render sizes

Use a **RenderSize** node when targets should share a resolution. Its
**Fixed dimensions** policy owns one width/height pair in pixels. Select each
Target's **extent > From size input**, then connect the size output to its new
`size` input. For example, this size node can drive both `color.size` and
`depth.size`:

```json
{"id": "scene_size", "kind": "RenderSize", "extent": [1280, 720]}
```

```json
[
  {"from": "scene_size.size", "to": "color.size"},
  {"from": "scene_size.size", "to": "depth.size"}
]
```

Targets using that input store `"extent": "RenderSize"`. Existing targets with
`"extent": [width, height]` keep their fixed dimensions and source representation.
Adding a RenderSize node or selecting **From size input** upgrades that graph's
draft to version 2. These edits, including size-mode changes, support undo/save.
Disconnect an existing size/texture input before switching its owner back to fixed
dimensions; a rejected edit preserves the connected policy. All controls and node
creation are also available from the canvas context menu with Properties hidden.

To derive a size from another texture, select the RenderSize node's
**extent > Match texture** policy (`"extent": "Texture"`). Connect a color or
depth texture output to its `texture` input. This reads dimensions rather than
pixel contents, so a Target's uninitialized `texture` output is sufficient. A
target consulted only for size metadata does not enter the GPU resource table.
Using a rendered texture output retains its producer dependency; connect the
underlying Target's output when only its declared dimensions are needed. Size
dependencies are explicit graph edges and cannot form within-frame cycles.

`RenderSize` is a graph value type available on version-2 subgraph inputs and
outputs. It is distinct from GPU textures/buffers and shader parameters, and it
cannot be an Export/Present or root configuration output. Subgraphs resolve sizes
through each caller's bindings. No size node allocates a GPU resource or creates
a shader program; the compiled Plan and generated SDK resources contain concrete
numeric nominal extents and, for view-relative targets, their scale policy.

Texture compatibility belongs to the operation using the texture. The current
color/depth raster operation requires equal attachment extents and sample counts;
GraphicsPipeline writable resources must match their declared format and pipeline
samples. The triangle ray profile requires a single-sample offscreen RGBA8Unorm
color target. Ray launch dimensions can follow the target or use fixed counts.
The canvas and Properties connection controls reject newly provable mismatches,
including ones resolved through nested subgraphs. The message names the operation,
dimensions or format/samples, and the repair. A size alone does not imply that two
textures have compatible formats, sample counts or usages.

Unbound subgraph inputs and incomplete drafts may not yet have a known size.
Bounded editor inference defers unknown contracts to build validation, which checks
the selected concrete graph instance. Existing unrelated draft problems do not
block an otherwise compatible new connection. This is not a universal same-size
rule for sampled textures; future resize/composite operations need their own
declared relationships. Adaptive resolution and arbitrary texture resampling remain
separate work.

Choose **Full view**, **Half view**, **Quarter view**, or **Custom view scale** in
the RenderSize node's extent control. The same controls are available from the
canvas node menu with Properties hidden. Half view scales both dimensions, so it
uses one quarter of the full-view pixel count. Custom scale is a positive integer
numerator/denominator; each component is at most 16384. The source representation is:

```json
{"id": "scene_size", "kind": "RenderSize",
 "extent": {"reference": "View", "scale": [1, 2]}}
```

The reference belongs to each viewport or export request, in **drawable pixels**
(after display scaling, before render scaling), rather than to the project or a
particular output texture. Each dimension resolves with integer ceiling; a
193 × 129 view at half size produces 97 × 65 attachments. A positive reference
always produces at least one pixel. Resolved dimensions above 16384 or the device's
attachment limit reject. Zero/minimized view sizes suspend new work and retain the
last view. Fixed targets ignore the reference, so a 1920 × 1080 export stays fixed
while the window changes. Independent graph instances supply independent references.

If a view-relative ray buffer would exceed 256 MiB, **Live Preview** reduces
the viewport reference proportionally until all such buffers fit. The Render
Preview panel shows the adjusted and original dimensions. Shrinking the window
restores full resolution as soon as the buffers fit. The saved graph, fixed
targets and explicit capture sizes stay unchanged. For an oversized capture,
reduce the requested resolution or the connected **RenderSize** scale.

The compiler normalizes scale fractions, propagates them through texture metadata
and subgraph bindings, and retains them in generated plans/runtime packages.
Attachment compatibility compares policies as well as nominal dimensions: a fixed
320 × 240 image and a half-view image are not guaranteed to match. A ray pass
that returns an image to a view-relative target uses **Match color target**.
A [storage texture dispatch](render-graph-ray-passes.md#write-a-texture-by-port-name-from-a-ray-shader)
can use a fixed launch with a view-relative texture.

For direct SDK use, pass the drawable width/height after the optional pool argument
to `RenderGraph::Initialize`. For `RenderGraphActivation`, call `Resize(width, height)`
before `Stage`. To prepare a replacement at a different resolution while the
current graph keeps drawing, use `StageAtSize`. It sets only the candidate's
initial reference. The next `Resize` applies to both graphs.
Supply an explicit reference for an offscreen export that uses a
relative policy; no global window is inferred. On a later view change, finish
outstanding export/readback consumers, call `Resize`, then `Update` with the current
World/camera extraction (even if the scene revision did not change), and `Poll`
between frames. `HasPendingResize` reports resource preparation. Repeated identical
requests reuse the pending candidate; a newer request supersedes it. Read the actual
published extent through `GetResourceDescription`.

Resize allocates a candidate attachment set and prepares its scene beside the
current one. It reuses existing shader/pipeline contexts, with no offline compiler,
source rewrite or shader variant. The replacement attachments and scene publish
together only when Ready. Pending or failed replacement keeps the old drawable
scene and the editor's last completed image; retired GPU resources follow the
existing RHI completion/pool ledger. The editor reads physical viewport dimensions
before its ordinary edit-preview cap, and updates target inspection dimensions
only after publication. Resolution changes create fresh ray jobs and reset their
accumulation. Fixed-capacity graph buffers retain their contents across resize. Pixel buffers
follow their connected RenderSize and stage zeroed replacement allocations when
capacity changes. Shaders must validate capacity and invalidate incompatible history; foreign
texture/history imports remain unsupported. See [ordered ray passes](render-graph-ray-passes.md#order-ray-passes-and-share-persistent-buffers).

## Denoise ray output with OIDN

Add **Denoise** from the canvas's **Add Node** menu or Properties. Connect its
`color: ColorTexture` input to a Ray Tracing Pipeline output, or to an Accumulate
output. Connect its color output to ToneMap, Export or Present:

```text
RayTracingPipeline → Accumulate (optional) → Denoise → ToneMap → Export / Present
```

```json
{"id": "denoise", "kind": "Denoise", "quality": "Balanced"}
```

Denoise uses Intel Open Image Denoise (OIDN)'s `RT` filter with HDR enabled.
The graph retains linear float32 radiance until filtering finishes. A connected
ToneMap applies exposure, Reinhard compression and sRGB encoding after filtering,
followed by RGBA8 presentation. Without ToneMap, RGBA8 output clamps raw radiance.
The compensated accumulation buffer remains unfiltered. An unused draft has no
runtime effect; [disable the node](render-graph-scene-shaders.md#disable-a-node) to turn filtering off
without rewiring, which also keeps the graph buildable without OIDN. A ray output admits one
Denoise operation. Raster RGBA8 inputs, filtering after ToneMap, repeated filtering
and accumulation after filtering are rejected during graph validation.

| Quality | Intended preference |
| --- | --- |
| **Fast** | Lower cost and memory use for previews; lower reconstruction quality. |
| **Balanced** (new-node default) | Quality/cost tradeoff for interactive rendering. |
| **High** | Favor final-image quality over filter cost. |

These are explicit processing-quality values, not shader permutations or promises
of a frame rate. OIDN can share model weights between quality modes depending on
the supplied features; distinct settings do not guarantee distinct cost or output.
The shared `ProcessingQuality` format enum and authoring quality vocabulary provide the same policy pattern for future image-processing nodes.
Changing quality changes the cooked graph generation. There is no automatic
hardware-dependent selection. Edit quality through Properties or the canvas's
**Edit Node** action; both use the same validation, undo, redo and Save path.

### Build and platform requirements

`./init.sh` includes the denoiser by default on macOS Apple silicon: the
**Include OIDN denoiser** setup checkbox, or `--with-denoiser` on the command
line. It downloads the official **OIDN 2.5.1** release from the
[RenderKit releases](https://github.com/RenderKit/oidn/releases/tag/v2.5.1),
verifies the SHA-256 pinned in `config/tool_versions.json`, unpacks it to
`out/denoiser/oidn` and saves the choice for the prepared presets. To build
without the denoiser, uncheck the box or run:

```bash
./init.sh --no-denoiser
```

Configuration and graph loading never download OIDN. A configure without a
saved init choice turns the denoiser on only when it finds the official 2.5.1
release layout (runtime libraries, device modules and notices) in
`out/denoiser/oidn` or on `CMAKE_PREFIX_PATH`; otherwise it builds without it.
Custom CMake builds may still set `LUDUS_ENABLE_OIDN` (`OFF`, or `ON`, which fails
with setup instructions when that release is missing or incomplete). On Linux, browser and
Windows setups the option is unavailable: init notes that the build goes
without it, and `--with-denoiser` there is rejected.

An installed SDK built with the denoiser carries OIDN's runtime libraries,
device modules and CMake package under `lib/`, and its license and third-party
notices under `share/Ludus/licenses/OpenImageDenoise/`. The SDK's
`find_package(Ludus)` resolves that bundled copy. Executables that link
`Ludus::GraphicsRenderer` load the runtime; a project's generated macOS
release component calls `ludus_install_denoiser_runtime`, which copies it into
the app's `Contents/Frameworks` only when the game links it. Projects created
before this helper existed should add the same call to `cmake/GameRelease.cmake`
before packaging a renderer-linked game:

```cmake
if(COMMAND ludus_install_denoiser_runtime)
    ludus_install_denoiser_runtime(TARGET MyGame DESTINATION MyGame.app/Contents/Frameworks COMPONENT GameRelease)
endif()
```

The standard release helper already copies the SDK's license directory. The
engine's static library does not embed the neural models or device modules.
OIDN headers stay private to Renderer.
The integration uses OIDN's C API and explicit status results; it does not enable
C++ exceptions in engine translation units.

This initial execution profile requires an OIDN-supported **Apple silicon Metal
GPU**. It shares the renderer's native buffers on the same Metal device, caches one
filter per immutable ray job, and submits filtering on a dedicated queue. Native
events order the ray producer, filtering and presentation without CPU waits.
This keeps model initialization off the renderer/framework queue. Filtering runs
between ray transport and presentation. There is no CPU pixel readback, CPU filter fallback,
or alternate-device selection. Builds without OIDN reject a graph with an enabled
Denoise node with `Unsupported` when the graph is set up, before any World is
supplied. A host may call `RenderGraphPackage::BypassDenoising` first to run it as
if its Denoise nodes were disabled; the editor does this, so its preview shows
unfiltered color and says the denoiser was skipped. Vulkan and
browser execution are not yet supported; explicitly enabling the build option on
those platforms is a configuration error. Libraries advertise
broader hardware support, but that does not establish engine interoperability.

The initial filter uses **color only**. Albedo/normal guide ports and temporal
reprojection are not implemented. Measure moving-image stability and fine-detail
preservation on the intended content; a clean still image does not establish
stable motion. OIDN's internal model/scratch allocations are outside Renderer/RHI
resource byte accounting. The adapter requests a 256 MiB scratch target through
`maxMemoryMB`; upstream treats this as a target, not a hard memory ceiling.
Filter allocation, model uploads and initialization run on a dedicated worker;
preparation remains Pending until that task completes. Shutdown drains outstanding
initialization before releasing native resources. Frame GPU wall timing is reported as disjoint when the native queue is split; ordinary
measured RHI passes retain their own timings, which exclude OIDN's internal work.

Thanks to Intel and the RenderKit contributors for the
[*Open Image Denoise API*](https://www.openimagedenoise.org/documentation.html),
particularly the RT filter's quality modes, Metal buffer sharing and asynchronous
execution contracts. OIDN filters each image; this integration adds no temporal
history reconstruction.

## Tone map ray output explicitly

Add **ToneMap** from the canvas's **Add Node** menu or Properties. Connect its
required `color: ColorTexture` input to a ray pipeline's color output, to an
Accumulate output, or to the color output of a clustered deferred raster pass
(the [engine default](render-graph-authoring.md#default-clustered-deferred-lighting) does this), then
connect its `color: ColorTexture` output to Export, Present or the containing
subgraph's output:

```text
RayTracingPipeline → Accumulate → ToneMap → Export / Present
RasterizeGraph (ClusteredDeferred) → ToneMap → Export / Present
```

```json
{"id": "tonemap", "kind": "ToneMap", "exposure": 1, "curve": "PbrNeutral"}
```

**Curve** selects the display curve in Properties or the canvas's **Edit Node**
action. Nodes that omit `curve` display **Reinhard** in both controls. `Reinhard`
applies `x / (1 + x)` to each channel independently, which can shift hue as bright
channels compress by different amounts. `PbrNeutral` subtracts a common
offset from the channels, then compresses bright peaks and blends them toward
white. The engine's default clustered deferred graph selects `PbrNeutral`
explicitly.
Both curves apply to ray and raster output, including after OIDN denoising.
[Khronos PBR Neutral](https://github.com/KhronosGroup/ToneMapping/tree/main/PBR_Neutral)

**Exposure multiplier** is a finite linear multiplier from 0.01 to 64; one leaves
exposure unchanged, two doubles it, and 0.5 halves it. Edit it in Properties or
through the canvas's **Edit Node** action. Both use the same validation, undo,
redo and Save operations. The canvas displays the exposure and curve.
The conversion applies exposure to linear RGB, then the curve, then encodes sRGB. Connect Accumulate before ToneMap so averaging
uses linear radiance. Accumulating already mapped colors is rejected.

Choose the curve early using a representative view of the saved World. Make
two saved graph configurations that differ only in the curve. Give both the
same authored exposure, output and extent. In
[Compare with…](editor-workspace.md#compare-several-render-graphs), add both
saved configurations and choose **Display frame** for raster output. The run
freezes the World and camera. Inspect both PNGs for shadow detail, midtone
contrast and the colour and detail of bright surfaces. If brightness dominates
the comparison, match a neutral mid-grey patch with the exposure multipliers
and repeat. Save the chosen curve and exposure in the graph so consumers of
its cooked package can reproduce those settings. Check the app's presented
image separately when it uses a different rendering path or exposure override.
[Promit, *Games Look Bad, Part 1: HDR and Tone Mapping*](https://ventspace.wordpress.com/2017/10/20/games-look-bad-part-1-hdr-and-tone-mapping/)

Bypass ToneMap without rewiring by [disabling it](render-graph-scene-shaders.md#disable-a-node), or by
connecting its input's source directly to its consumer. An unused draft does not
enable conversion. With no connected ToneMap, the graph
writes clamped linear RGB to RGBA8; this is useful for inspecting raw samples,
but does not preserve HDR values in the exported texture. The ReSTIR DI and
Visibility + Secondary Rays templates include explicit ToneMap nodes at unit
exposure. Existing source graphs need this node added when recooked to retain
historical scene-ray display conversion. Cooked packages before version 14 keep
their historical display behavior until recooked.

The operation accepts ray output (including subgraphs and persistent
sequences), optionally through one Accumulate, or the color output of a
ColorAndDepth raster pass. Already tone-mapped inputs are rejected. A raster
producer must use the `ClusteredDeferred` scene profile; the package build reports
a Capability error otherwise. Its conversion runs inside the deferred lighting
resolve, before the RGBA8 write, so it also adds no pass or texture. Overlays that
the renderer draws after the resolve (the World grid and diagnostic markers) keep
their colours and blend onto the display-encoded image. The offline plan retains the node, exposure, ordering and
resource version; the GPU backend fuses conversion into the producing ray
dispatch, after optional accumulation and before quantizing RGBA8. It does not
allocate another texture or GPU pass. Route other consumers through its output;
simultaneous raw and mapped images require separate ray targets. Editing exposure
recooks the graph and restarts its sample history through normal graph activation.

## Antialias raster output

Add **Antialias** from the canvas's **Add Node** menu or Properties, after the
ToneMap of a clustered deferred raster pass. It smooths the visible edges of the
finished display image with FXAA 3.11. The
[engine default](render-graph-authoring.md#default-clustered-deferred-lighting) includes the node in
**Fast**, so the Editor's **Final output**, **Play This World** and a packaged
game that cooks the default graph show the same filtered image:

```text
RasterizeGraph (ClusteredDeferred) → ToneMap → Antialias → Export / Present
```

```json
{"id": "antialias", "kind": "Antialias", "mode": "Fast"}
```

| Mode | Effect |
| --- | --- |
| `Off` | Shows the raster image unfiltered. Adds no pass and no image. |
| `Fast` | Searches up to 4 pixels along each visible edge. The default. |
| `Balanced` | Searches up to 16 pixels, accepts weaker edges and blends more. Nearly horizontal and vertical edges look smoother; fine detail and acute corners soften more. |

Change **Mode** in Properties or through the canvas's **Edit Node** action. Both
use the same validation, undo, redo and Save. The edit rebuilds the graph, and the
viewport keeps its last image until the new one is ready. To compare modes, switch
between them, or [disable the node](render-graph-scene-shaders.md#disable-a-node), which has the same result as
`Off`.

The filter works on the display-encoded image, so connect it after ToneMap. With
ToneMap disabled it filters the clamped linear image instead. It includes what the
renderer draws after the lighting resolve: transparent and glass surfaces, the
World grid and diagnostic markers. The Editor's selection outline is drawn later
and stays sharp. A feature thinner than a pixel can still vanish between samples
as the camera moves; the filter only sees edges that the raster image contains.
See the [measured coverage](../architecture/renderer-systems.md#measured-coverage-of-spatial-antialiasing).

The input must be the color output of a `ClusteredDeferred` ColorAndDepth raster
pass, optionally through one ToneMap. Images from ray pipelines and scene compute
passes go through unchanged, and the node adds no pass for them, so you can replace
the raster node with a ray subgraph without editing Antialias. Accumulate jittered
samples to antialias those images. Other raster profiles, a second Antialias and a
ToneMap after Antialias are rejected. Like ToneMap, the node is fused into its producing raster pass: the
pass draws into a private RGBA8 image with depth, then one fullscreen draw writes
the graph's output and copies the depth. The private image costs 8 bytes per pixel,
16.6 MB at 1920 × 1080, reported as
`RenderGraphAllocationReport::AntialiasingAttachmentBytes`.

These views stay unfiltered whatever the node selects:

- the World viewport's lighting views and built-in debug views;
- the raster image of a [reference comparison](editor-workspace.md#compare-several-render-graphs),
  which measures shading against converged samples;
- any view whose `ViewDescription::ShouldSkipAntialiasing` is set. SDK code that
  exports or compares raw output uses this flag.

A package whose graph filters its image uses runtime package version 55. Update
the SDK and recook such a graph together.

Thanks to Timothy Lottes, NVIDIA, for FXAA 3.11, and to Johan Andersson,
[*DirectX 11 Rendering in Battlefield 3*](https://www.ea.com/frostbite/news/directx-11-rendering-in-battlefield-3),
GDC 2011, slides 39–49, for presenting post-process antialiasing as a selectable
stage of a deferred frame.

## Accumulate ray samples explicitly

Add **Accumulate** from the canvas's Add Node menu or Properties. Connect the ray
pipeline's color output to `accumulate.color`, then connect `accumulate.color` to
ToneMap, Export or the containing configuration's color output. The node has one required
ColorTexture input and one ColorTexture output, both named `color`:

```json
{"id": "accumulate", "kind": "Accumulate", "samples": 4096}
```

**Sample limit** is a positive integer from 1 to 4096, editable through either
Properties or the canvas's **Edit Node** action, with shared undo and Save. The
canvas displays the limit and explains reset behavior on hover. [Disable the
node](render-graph-scene-shaders.md#disable-a-node) to display individual samples. An unused Accumulate draft does not enable averaging.
The Visibility + Secondary Rays template includes this node explicitly; ReSTIR DI
keeps its reservoir reuse without color averaging unless you add it.

The operation computes a compensated running mean of linear radiance before
exposure and display conversion. The offline plan retains the Accumulate operation
and its resource version; the GPU backend fuses it into its producing ray dispatch.
It does not average quantized RGBA8 pixels or allocate an extra display pass.
It accepts ray output, including the final ray output of a subgraph or a persistent
sequence. Raster inputs and already accumulated images are rejected; a second
running mean would overweight early frames. When a subgraph output already passes
through its own Accumulate, the diagnostic names that node: clear **Enabled** on
the outer Accumulate, or remove the inner one so its ray output reaches the outer
node. The input
version belongs to this operation: route its other consumers through its output.
For simultaneous raw and averaged images, author separate ray targets.

Accepted camera, scene, extent or shader replacement starts a new mean and sample
budget. Pending or failed replacements preserve the drawable history. Camera and
scene revisions also reseed sampling; replaying identical revisions and inputs
remains deterministic. `RenderGraph::HasPendingSamples()` schedules another frame
when a final ray writer has unfinished averaging or outputs individual samples.
An averaged final output stops at its limit, even when earlier reservoir passes
share its target. Finish the previous producer and export consumers before
rendering again. Raster-only graphs remain on demand. History and presentation
stay on the GPU; an optional ToneMap node owns exposure and display conversion.

Recook source graphs to use this explicit policy. Runtime packages before version
13 retain their historical implicit averaging or persistent-sequence behavior.
Selective history preservation when changing only the stop limit remains unsupported.

See the [installed-consumer scene ray fixture](../../tests/sdk_consumer/rg2/scene_ray/main.lushader.json.in)
and its [raygen source](../../tests/sdk_consumer/rg2/scene_ray/main_shaders/generate.slang).
That acceptance shader exercises scene data and queries without implementing NEE
or bounce transport, so it is also a minimal place to start authoring.
