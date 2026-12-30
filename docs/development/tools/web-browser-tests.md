# Packaged browser CI tests

This test-only runner executes the exact extracted Release ZIP in pinned
Playwright 1.55.1 / its bundled Chromium under Xvfb with a forced SwiftShader adapter.
Node is pinned to 22.16.0 in CI and npm dependencies have a committed integrity
lock. None of these files or dependencies ship in the game ZIP.

The software-GPU job follows the compile/package job and downloads its ZIP.
It checks real WGSL rendering by reading orange triangle pixels and animated
clear pixels, rather than trusting only frame counters. It also tests keyboard/
pointer movement, blur, hidden canvas, controlled RAF callback suspension, resize, DPR, a
sandboxed iframe, fullscreen, stop/restart and device destruction. Separate
contexts inject missing WebGPU and adapter/device rejection, delay startup for
cancellation, or abort asset requests. These contexts use a real DOM and the
production wasm; injected failures and callback suspension remain explicitly synthetic.
Native tab background/freeze/resume is a separate hosted hardware requirement:
Playwright's focus emulation prevented reliable lifecycle transitions in this CI setup.

Existing Node provider tests cover pipeline cancellation, callback generations,
validation errors and ownership release without claiming pixels. This browser
runner adds compositor/shader/DOM coverage. It fails if SwiftShader cannot render;
there is no skip or automatic mock fallback for the pixel case.

The CI-only launch arguments are recorded in report.json. The forced adapter
follows [Chromium's SwiftShader Vulkan pixel-test configuration](https://chromium.googlesource.com/chromium/src/+/354553e304d2ac575cd02d5dcb0d1551a09eac6f%5E%21/).
Experimental CI flags never establish flag-free player compatibility and must
not be copied into a user-browser acceptance procedure.

Reproduce on a disposable Linux CI/test host after preparing the package:

```bash
python3 -m zipfile -e out/packages/ludus-web-smoke-release.zip out/browser-qa/extracted
cd tools/web-browser-tests
npm ci
npx playwright install --with-deps chromium
xvfb-run -a npm test
```

The runner accepts extracted-directory, ZIP and output-directory paths as its
three optional arguments. Its report records the ZIP hash, browser version,
adapter, launch flags, HTTP requests and individual results. PNG screenshots
and report.json go under out/browser-qa/results, uploaded even on CI failure.
No special isolation headers are served. Real hardware/itch.io acceptance is
separately tracked in [hosted acceptance](../webgpu-hosted-acceptance.md).

## LUSL output initializers on WebGPU

The compiler test compares WGSL and reflection. To check what the browser
actually writes, run the two compute shaders built by the Linux renderer
tests. The probe dispatches one group of 64 threads per kernel, then compares
all 512 words from LUSL and explicit Slang with each other and with host
expectations. The words include the cursor after one evaluation of the indexed
destination on early failure, success and failure after a write.

From the repository root, after configuring a Linux build with tests and the
pinned shader tools, use the browser dependencies above and run

```sh
cmake --build out/build/linux-clang-debug --target ludus_renderer_render_tests
node tools/web-browser-tests/lusl_outputs.mjs out/build/linux-clang-debug
LUDUS_QA_GPU=hardware node tools/web-browser-tests/lusl_outputs.mjs out/build/linux-clang-debug
```

The first Node command requires SwiftShader. The second rejects fallback
adapters. Match its reported vendor and architecture with the selected device
and driver before recording [physical evidence](../gpu-coverage-ledger.md).
The probe loads the emitted WGSL directly into Chromium. Its scope is
[output initialization](../../modules/tooling/shader-language.md#output-initializers)
and copy-out on WebGPU. The packaged player and browser RHI have separate tests.

## Edge record parity on WebGPU

WebGPU cooks a scene-compute kernel only when the graph passes its records
through an ordered structured Buffer. The `edge_hit` and `edge_visibility`
fixtures therefore have `Records` configurations (and `RecordsLoop` for the
triangle loop) beside their word-buffer ones. `tools/web-edge-parity-probe`
compiles the native test source, `render_graph_edge_record_tests.cpp`, to Wasm
with the CPU twin. It draws the cooked graphs through the engine's WebGPU
backend, reads the records back and makes the same comparisons as the Vulkan,
Metal and Direct3D 12 suites. `tools/web-catch2` stands in for Catch2.

The cook needs the host shader tools and `luslc`, so the probe is off by
default. After building the native tests and installing the browser
dependencies above, run these commands from the repository root:

```sh
cmake --preset web-emscripten-development -DLUDUS_BUILD_WEB_EDGE_PARITY=ON \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross" \
  -DLUDUS_LUSLC="$PWD/out/build/linux-clang-debug/tools/luslc/luslc"
cmake --build out/build/web-emscripten-development --target ludus_web_edge_parity_probe
node tools/web-browser-tests/edge_parity.mjs out/build/web-emscripten-development
LUDUS_QA_GPU=hardware node tools/web-browser-tests/edge_parity.mjs out/build/web-emscripten-development
```

The first Node command requires SwiftShader and the second rejects fallback
adapters. Set `LUDUS_QA_BROWSER` to use an installed Chromium instead of the
pinned one. The browser must support WebAssembly JavaScript Promise
Integration, because the tests wait for the GPU inside Wasm. The report prints
the browser version, adapter and assertion count for the
[GPU coverage ledger](../gpu-coverage-ledger.md). CI does not run this probe.

## RT1 reference parity on WebGPU

Run the geometric reference tracer on a physical adapter with
`tools/web-reference-parity-probe`. It compiles the [L6 fixture](../../architecture/renderer-systems.md#gpu-compute-reference),
the CPU oracle and the renderer to Wasm. It uses the production trace and
reduce recipes and a canvas device with WebGPU forced. The runner checks
the selected adapter and rejects software fallback.

Build on the Linux shader-tool host with the [browser prerequisites](web-foundation-probe.md).
The probe is opt-in. Keep the host shader tools enabled during setup.

```sh
./init.sh --cli web-emscripten-development --preset-only --with-web-probes
out/host-tools/venv/bin/cmake --preset web-emscripten-development -DLUDUS_BUILD_WEB_REFERENCE_PARITY=ON
out/host-tools/venv/bin/cmake --build out/build/web-emscripten-development --target ludus_web_reference_parity_probe
```

On the test machine install the Playwright dependencies above and run the
following command from the checkout root. To use another Linux or macOS host,
copy the probe's `index.html`, `index.js` and `index.wasm` together under
`tools/web-reference-parity-probe/` in the build directory passed to the runner.
The host needs `ps` for process measurements and a Chromium build with JSPI.
Set `LUDUS_QA_BROWSER` to select another executable.

```sh
node tools/web-browser-tests/reference_parity.mjs out/build/web-emscripten-development
```

The first page substitutes Intel `gen-9` adapter metadata. It requires
`EnableReferenceRendering` to return `Unsupported` before creating either RT1
shader and checks that an explicit `CpuOracle` request still succeeds.
The second page uses the browser's actual metadata. Chromium can withhold
the device model, so the guard covers the reported Intel family. If either
vendor or architecture is hidden, the guard cannot identify that family.
Other compute work and native backends retain their existing admission rules.

On an admitted device the runner requires both pipelines and two raw linear
8 × 8 captures per traversal, each at 16 samples per pixel. The orthographic
camera includes the emitter and the receiving wall. Depth 1 uses seed 123
and depth 4 uses seed 871. The test checks matching scene fingerprints,
sample counts and zero invalid contributions. The maximum RGB distance is
0.002 per pixel for emission, direct, indirect and total radiance. Total
radiance also has an RMS distance limit of 0.0002. A rejection reports no
pairs and gives no transport coverage. The runner prints the browser version,
flags, adapter, pipeline creation times and sampled GPU-process peak RSS
for the [GPU coverage ledger](../gpu-coverage-ledger.md).

### RT1 compilation measurements

On 2026-12-29, Chromium 140.0.7339.186 on a physical Apple M5
(`apple`, `metal-3`, macOS 26.6 build 25G72, 16 GiB) accepted the full
435,345-byte trace WGSL at `7873a13fb` (kernel version 27).
Each measurement launched a fresh browser with `--enable-unsafe-webgpu`,
waited for module compilation information and timed
`createComputePipelineAsync` with automatic layout. The diagnostic variants
replaced the indicated emitted function bodies with zero returns in separate
copies. They were never dispatched.

| Entry or diagnostic | Pipeline time | Peak GPU process RSS |
| --- | ---: | ---: |
| ReduceMain | 544 ms | 122,832 KiB |
| TraceMain | 43,730 ms | 180,400 KiB |
| TraceMain without TracePath | 339 ms | 176,880 KiB |
| Without SampleResampledEmitter | 21,157 ms | 180,528 KiB |
| Without TraceMediumScattering | 22,131 ms | 180,192 KiB |
| Without all three EvaluateBsdfAndSpecularLobe bodies | 32,889 ms | 178,288 KiB |

The trace module itself took 92 ms. Reachable path transport dominated
pipeline time. Removing either resampling or medium scattering roughly halved
the observed time. These single runs share callees and vary with host load.
The 50 ms RSS samples cover module and pipeline creation, exclude swap and
separate driver compiler processes and show no comparable drop in peak RSS.

The [original UHD 620 trials](https://github.com/The-Ludus-Project/Ludus/issues/4324)
used Chrome 159.0.8154.112, Mesa 26.2.4 on Ubuntu 26.04.1 and kernel
version 24. Reduce took 73 ms. The GPU process disappeared after 10–18 minutes
in all three trace attempts, with 5.3 GB resident plus swap last observed
in two trials. The cause of the trap remains unknown.

The integrated Wasm run at `01409f473` on the same M5 passed 839 assertions,
including both raw comparisons. The renderer's explicit pipeline layout took
118 ms for trace and 64.7 ms for reduce after the standalone experiments.
Compiler caches may have been warm. The 100 ms sampler recorded 31 GPU-process
RSS readings during the page run, from a baseline of 109,792 KiB to a peak of
166,416 KiB. The synthetic Intel page passed six assertions with no RT1
pipeline calls. [#4489](https://github.com/The-Ludus-Project/Ludus/issues/4489)
tracks the physical Intel check.

The Mac build used Emscripten 7.0.5, Slang 2026.1.2 and a local validator
lock for a native build of SPIRV-Tools v2025.1.rc1 (`f289d047`). The SDK
pins a Linux executable. The probe's WGSL matched both measured kernels
byte for byte. Use the Linux setup above to reproduce with the SDK pin.

## Browser editor viewport

After building the [browser editor payload](../browser-editor.md), run its actual
Qt/Wasm import and viewport acceptance with the same test dependencies:

```sh
cd tools/web-browser-tests
node editor_viewport.mjs ../../out/editor-pages ../../out/editor-viewport-qa
```

This separate runner opens a World, imports a small PBRT scene through SceneCook
and MEMFS, checks visible GPU pixels in Solid/Albedo/Lit, exercises directional shadow
preparation, navigates with Qt mouse
input, resizes, hides/shows its tab, destroys the real GPU device and tests an
unavailable WebGPU API. Explicitly synthetic pipeline delay/rejection also checks
that pending and failed candidates retain prior pixels and can recover. A late frame of
the previous scene must not publish an import; `--import-frames` runs only that case. It saves
screenshots and a report with the adapter, browser version and launch flags. The default uses SwiftShader; set `LUDUS_QA_GPU=hardware`
for an installed physical adapter and optionally `LUDUS_QA_BROWSER` to an explicit
browser executable. These test flags do not establish flag-free hosted acceptance.

The Qt controls are canvas-drawn, so this runner uses a fixed 1440×1000 layout
and explicit input coordinates. Update its interaction steps when that layout
changes. Frame counters are paired with composited screenshot checks; neither
Qt widget pixels nor a completed shader build alone proves scene rendering.
The material checks sample a small triangle-interior patch away from the World
axes, which remain colored in Solid mode. Reports retain those RGB samples and
failure screenshots so an overlay or layout change cannot silently qualify a
material result.

The Editor draws an imported scene before it publishes it, and it disables Save
and **Import scene…** until then. A click on either has no effect during that
time. When the next step uses one of them, wrap the import in `publishImport`
from `editor_world_edit.mjs`, and call `traceWorldActions` before opening the
page. The wait ends when the World holds the scene and both actions are enabled.
Drawn frames or a new asset catalog do not show that.

The authored-graph acceptance takes the browser Editor payload and an
installed browser SDK.

```sh
node tools/web-browser-tests/editor_viewport.mjs --authored-graph \
  out/editor-pages out/editor-authored-graph-qa out/install/web-emscripten-development
```

The runner cooks the SDK fixture, opens its World in the actual Editor and
checks the requested and effective names and exported pixels. It saves a tint
edit through the World inspector. It then recooks the graph once and replays the
same saved World and package on both browsers' graphics APIs. Screenshots and
the saved World are included in the report directory.

## Browser editor project folders

[Project folders on disk](../browser-editor.md#project-folders-on-disk) have two
runners. `host_folder_fs.mjs` checks `apps/editor/browser/host_folder.js`
without Qt, through a small WebAssembly harness and mock folder handles over a
temporary directory; build and run it with
`python scripts/build-web-editor --test-host-folder`. `editor_host_folder.mjs`
drives the real editor payload in Chromium:

```sh
cd tools/web-browser-tests
node editor_host_folder.mjs ../../out/editor-pages ../../out/editor-host-folder-qa
```

It creates a project folder with a 40 MiB asset in Chromium's origin-private
file system, returns its `FileSystemDirectoryHandle` from a stubbed
`showDirectoryPicker`, opens it with the **Open** toolbar button, edits the
project name in **Project Settings**, saves, and reads the descriptor back from
the folder. The report records how many file bytes the editor read. Pass a
project folder as the third argument to copy that project instead (generated
folders are skipped); set `LUDUS_QA_NAME_FIELD='[x,y]'` when its settings page
places the Name field elsewhere, and `LUDUS_QA_OPEN_WORLD='[x,y]'` to also open
a World from the Project Explorer. The origin-private folder exercises the same
handle API as a folder on disk, but not the browser's permission prompt.
## Offscreen WebGPU frames

A web configuration with `LUDUS_BUILD_WEB_PROBES=ON` builds
`ludus_web_offscreen_probe` alongside the existing frame semantics probe. Serve
`out/build/<configuration>/tools/web-frame-probe` over localhost and open
`offscreen.html` in a WebGPU browser. It presents one red canvas frame, renders
three green offscreen texture frames, and reads back the texture through the
public RHI. Passing requires green readback pixels and exactly one canvas
texture acquisition; visually confirm that the canvas remains red.

The fixture exposes `data-state`, `data-stage`, `data-offscreen-frames` and
`data-surface-acquisitions` on its status paragraph. This is a real-browser
qualification fixture; it does not replace the Node provider semantics tests
or establish that an imported World's shadow output is correct.

## Full-authoring World edit qualification

The viewport runner also exercises [the World authoring qualification](../../architecture/editor-browser-strategy.md#full-authoring-frontend-qualification).
It imports the same redistributable triangle through SceneCook, uses its cooked
mesh and material for 9 and 49 independently selectable placements, and opens
a fresh copy of each World from Chromium's origin-private folder. WebGPU and
WebGL 2 use the same camera, scene, browser window and pixel ratio. One WebGL 2
run simulates ordinary startup without WebGPU. The other forces WebGL 2 using
the editor's supported override. The seed project uses one plain World and
changes its authoring data to construct the two sizes before the timed runs.

Each report records the browser, viewport API, output size, editor startup
payload, time to the editor-ready marker and time from Open World to matching
pixels. The test picks the named origin marker and changes its X placement
through Properties while checking every other placement. It measures the
pointer event to publication of the validated World draft, which the matching
recovery checkpoint corroborates. It then measures from core acceptance to
the first ready browser frame carrying the published extraction identity.
A screenshot checks the marker itself. Screenshot sampling adds browser and
capture overhead and is reported separately. The test checks that an older
accepted extraction does not draw after the latest one. It types that latest
edit while it holds the earlier edit's recovery checkpoint write open, so the
editor is suspended in a folder call and Qt queues the click and keys.
`typedDuringFolderWrite` records the unsent Qt events and the focused element;
the edit must still apply exactly. Draw calls and upload
bytes cover the instrumented browser graphics calls. Snapshot bytes, hardware
memory traffic and CPU picking time need independent instrumentation. The
accessibility-tree snapshot records browser-exposed roles for manual follow-up.

The final edit survives a narrow and wide layout, a refusal targeted at the
World file, a retry after write access returns, and a fresh open of the result.
The test checks the saved bytes before retrying and the identity and transforms
after reopening. Refusal and resize screenshots preserve the visible state and
any repeated warnings. Set `LUDUS_QA_BROWSER` to the named Chromium-family
executable under test and record the host, device and run conditions. A forced
backend or simulation only establishes that particular execution path.

A failed step records `failureState` in its sample: the latest published and
drawn extraction identities, the viewport canvases and `qtEvents`, read from
Qt 6.11's private suspend/resume control. If its
`isWaiting` stays false while `unsent` browser events remain, Qt's event loop
has stopped, rather than the renderer. The run fails on any page error, including the Qt
`TypeError` that once stopped that loop (see
[Ludus changes to Qt](../browser-editor.md#ludus-changes-to-qt)).

## WebGL 2 draw-state measurement

Run the opt-in measurement on a packaged editor payload that includes the
Cornell Box player. The regular viewport qualification remains available
without the measurement flag.

```sh
cd tools/web-browser-tests
npm ci
npx playwright install chromium
node editor_viewport.mjs ../../out/editor-pages ../../out/webgl-state-qa --webgl-state
```

Set `LUDUS_QA_GPU=hardware`, `LUDUS_QA_HEADED=1` and
`LUDUS_QA_BROWSER=/path/to/chrome` to use an installed browser with an
accelerated desktop context. The report records the browser, launch mode,
WebGL renderer and vendor, drawable dimensions, and the verified Wasm hashes.
Check the reported adapter when using a different browser or host.

The fixture uses SceneCook to import two opaque Albedo meshes into one saved
World. It places 24 triangles and 24 two-triangle squares in disjoint cells,
then reopens that World through the editor. Its fixed camera and raster
**Reference** setting preserve explicit draw order and disable instancing and
culling for this experiment. Both orders issue 48 single-instance geometry
draws. The browser probe checks the actual index-count order and whole-frame
draw stream. Resize changes the drawable pixels while preserving the draw
stream for each order. Both meshes must be visible, and grouped and alternating
screenshots must have identical decoded RGBA at each size.

The warm run samples CPU timing, state calls and GPU timing in separate windows.

- **CPU encode and presentation.** Measure from the first WebGL framebuffer
  bind through the RHI submission flush on the World viewport, or through the
  final WebGL error check in the packaged fullscreen player. Presented-frame
  intervals use the application's DOM frame markers. They measure publication
  cadence, with compositor pixels checked separately.
- **State calls.** Count attempted calls and calls that leave the last known
  WebGL state unchanged. Compare vertex attributes per VAO, indexed bindings
  per slot, textures per unit and sampler uniforms per program. The count
  includes pass and fullscreen transitions in the measured context. The
  first inspected frame establishes state for subsequent frames.
- **GPU execution.** Sample independently via
  `EXT_disjoint_timer_query_webgl2` when the browser supplies a timer.
  Disjoint, unavailable and unfinished samples are reported separately from
  valid elapsed times.

The report contains raw CPU samples and nearest-rank p50/p95 in milliseconds,
per-category state counts, the complete draw stream, and screenshot hashes.
The saved World and screenshots are written beside the report. The packaged
Cornell Box run exercises the fullscreen WebGL 2 consumer after the matrix.
The test uses the WebGL fallback by removing WebGPU availability in that page,
and checks a lit image after warm-up.

Rama C. Hoetzlein's [*Graphics Performance in Rich Internet Applications*,
“Implementation” and “Testing and Results”](https://ramakarl.com/pdfs/2012_Hoetzlein_Graphics_in_RIA.pdf)
motivates isolating workload variables and reporting separate timing
boundaries. Andre Weissflog's [*A Tour of sokol_gfx.h*, “Pipeline Creation
Parameters”](https://floooh.github.io/2017/07/29/sokol-gfx-tour.html#pipeline-creation-parameters)
motivates the context-local state cache in the [RHI design](../../architecture/rhi-gdi.md#bindings-shaders-and-pipelines).

### Baseline result for issue 1393

The released browser payload at
`dd6f825d6eb17b6123a0f62e9cae542384070b11` ran on December 2, 2026 with
Chrome 158.0.8127.88, ANGLE OpenGL ES 3.2, Mesa Intel UHD Graphics 620
(hardware), and an Intel Core i5-8265U on Ubuntu 26.04.1. Window device pixel ratio
was 1. Each CPU distribution uses 80 warm frames. The World issued 52 draw
calls per frame, including the 48 explicit scene draws and four auxiliary
draws. Each GPU distribution uses 24 valid samples with zero observed
disjoints. Three World queries were still pending at the end of their windows.

| WebGL 2 workload | Drawable pixels | CPU encode p50 / p95 (ms) | Frame interval p50 / p95 (ms) | GPU p50 / p95 (ms) |
| --- | ---: | ---: | ---: | ---: |
| World, grouped | 328,185 (585×561) | 33.7 / 64.1 | 48.8 / 80.2 | 4.36 / 8.20 |
| World, alternating | 328,185 (585×561) | 23.8 / 55.1 | 35.2 / 70.6 | 4.22 / 5.19 |
| World, grouped | 168,462 (441×382) | 18.6 / 45.1 | 27.8 / 55.4 | 2.33 / 5.66 |
| World, alternating | 168,462 (441×382) | 20.5 / 87.9 | 27.8 / 116.2 | 2.49 / 6.83 |
| Packaged Cornell Box | 115,500 (385×300) | 0.6 / 2.1 | 16.6 / 19.1 | 2.33 / 3.07 |

Both World sizes produced the following per-frame state counts.

| State category | Grouped redundant / total | Alternating redundant / total |
| --- | ---: | ---: |
| Vertex inputs (buffers, attributes and divisors) | 1,125 / 1,476 | 941 / 1,476 |
| Fixed function (depth, color mask and blend) | 260 / 268 | 260 / 268 |
| Capabilities (enable and disable) | 212 / 222 | 212 / 222 |
| Viewport and scissor | 108 / 108 | 108 / 108 |
| Texture units and bindings | 94 / 100 | 48 / 100 |
| Indexed uniform buffer bindings | 46 / 49 | 0 / 49 |
| Sampler object bindings | 47 / 50 | 1 / 50 |
| Sampler uniforms | 50 / 50 | 50 / 50 |
| Programs | 47 / 52 | 47 / 52 |
| Framebuffers | 3 / 10 | 3 / 10 |
| VAO bindings | 0 / 104 | 0 / 104 |

Pixels matched byte for byte between both orders at each size. The World
performed zero buffer or texture uploads during each observed warm batch.
Cornell Box issued one visible draw, one uniform upload before it, and 12
redundant calls across 14 tracked state calls per frame.

A separate run with headless Chromium 140.0.7339.186 and SwiftShader also
matched both image pairs and completed the packaged fullscreen workload.
World CPU encode p50 was 20.7 ms grouped and 46.7 ms alternating at
326,430 drawable pixels, and 27.9 ms grouped and 34.0 ms alternating at
167,139 pixels. The packaged sample's CPU encode was 0.8 / 8.1 ms p50 / p95.
Its GPU timer stayed pending through the sampling window, leaving the
GPU duration unavailable for that sample.

Vertex input accounted for the most redundant calls. Grouping increased the
redundant vertex-input calls by 184 per frame while the total attempted calls
stayed constant. CPU encode medians moved in opposite directions across the
two drawable sizes. An earlier hardware pass also put grouped CPU p50 higher
at the large size (21.7 vs 18.3 ms) and lower at the small size (16.6 vs 18.6 ms).
The mixed timing results support deferring the cache prototype until a
workload isolates a repeatable CPU encode cost from the redundant calls.
