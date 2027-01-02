# CPU render-graph compute and raster

`Ludus::RenderGraphCpu` (`modules/graphics/render_graph_cpu`, headers under
`ludus/graphics/render_graph_cpu/`) runs ordered compute and raster passes over host
memory. It is the CPU3 and CPU4 delivery ([#4172](https://github.com/The-Ludus-Project/Ludus/issues/4172),
[#4173](https://github.com/The-Ludus-Project/Ludus/issues/4173)) of the [CPU execution contract](../../architecture/render-graph-authoring.md#cpu-execution-of-a-graph).
It depends on Foundation modules and `Ludus::RenderGraphFormat`, never on
`Ludus::GraphicsRhi`, and is installed in the SDK.

The module executes kernels that the
[CPU builder](../../architecture/render-graph-authoring.md#admission-and-native-boundary)
compiled from the same shader sources as the GPU packages. The CLI and installed SDK use
`Ludus::GraphicsRenderer` to bind a frozen World and camera for a whole configuration
([#4175](https://github.com/The-Ludus-Project/Ludus/issues/4175)).
The native Editor uses the same executor for [one capture](../../development/editor-workspace.md#capture-the-render-graph)
and [paused steps with raw pixel inspection](../../development/editor-workspace.md#pause-the-world-graph-and-inspect-a-pixel).
See [Run scene compute passes](#run-scene-compute-passes) for the lower-level scene API.

## Capture a configuration on the CPU

Install the native SDK, the matching `ludus-tools` package, CMake 3.29 or newer, Ninja,
a compatible C++23 toolchain and the [pinned Slang compiler](../../development/render-graph-packages.md#build-explicit-shader-packages-rg1).
Set `SDK` to the install prefix and `SLANGC` to the compiler executable. The SDK provides
`luslc`, shader helpers and a small C++ consumer under `lib/cmake/Ludus/render_graph/cpu_host`.
No graphics adapter, display server or Editor is required.

| Host | C++ compiler that builds the CPU programs |
| --- | --- |
| macOS | Clang from Xcode or its command-line tools |
| Linux | Clang or GCC on `PATH`, with C++20 coroutines |
| Windows | MSVC for x64. Run from a Visual Studio developer shell. |

Slang chooses the compiler and the builder records its family and version in the package. Automated
tests build and run the CPU programs of these graphs on all three hosts. The Windows SDK job also runs
the installed CLI capture below from a relocated SDK. On Windows that command always builds its capture
program with `cl.exe`, because the SDK's libraries need MSVC.

```bash
ludus render-graph new starter --template secondary-ray-starter \
  --output offscreen --renderer-static --profiles spirv
ludus render-graph run starter/main.lushader.json capture \
  --executor cpu --sdk "$SDK" --compiler "$SLANGC" --trust-source \
  --configuration Default --width 32 --height 24 --frames 3 --reset-at 3
```

Only pass `--trust-source` for inputs you have reviewed. Native code runs with your
account's permissions. The CLI builds fresh host kernels in a private directory,
verifies and authenticates those artifacts for this run and loads them in the child
consumer process. The process provides no sandbox. The manifest keeps its ordinary
shader profiles. The executor selects CPU compilation once, without probing adapters.

The CLI uses a reproducible test World with one white triangle in the XY plane,
viewed orthographically down −Z. Read `capture/capture.json` for the selected order,
dependencies, traversals, export IDs, filenames, formats and sizes. Directories
`1`, `2` and `3` contain tightly packed rows, starting at the top left, without file
headers. In this example the center pixel of `Main/visibilityOutput` has RGBA bytes
`0 0 0 1`, `Main/depthOutput` holds float32 depth 0.5 and `Main/output` shows the
encoded normal `128 128 255 255`. Frame 3 starts a new history. The output directory
must be new. The CLI publishes it only after all frames and byte counts succeed.
It accepts up to 4096 frames and 4 GiB of exports. Allow space for temporary copies.

For validation without a frame, add `--validate-only`. To allow selected GPU
exports, inspect placement or replay a frozen assignment, see
[Control and inspect execution](../../architecture/render-graph-authoring.md#control-and-inspect-execution).

### Use the SDK with your own World

Link `Ludus::GraphicsRenderer` and include `<ludus/graphics/renderer/cpu_graph.hpp>`.
Select `ludus::graphics::renderer::CpuRenderGraph` in the host. The graph asset
contains no executor setting.

1. Admit and prepare kernels as in [Run a plan](#run-a-plan). Keep kernels, their
   libraries and parameter names alive. Bind `CpuGraphResource` entries and ordered
   `CpuGraphOperation` records to the selected configuration, as the CLI does in
   `ludus_tools.render_graph_cpu_run`. Supply exact initial bytes for imported images.
   Copy each dispatch's `scene_data` mask to `SceneData`. Passes share packed scene
   records only when they request the same groups. Geometry is mandatory.
2. Call `Prepare` with a frozen scene, camera, resources, operations and store limits.
   Preparation validates the full plan without invoking shaders. Repeat for a new
   extent or scene. A rejected replacement preserves the prior graph.
3. Call `Execute` once per frame. `CpuGraphFrame` accepts optional workers, progress
   after joined physical passes, cancellation and `ShouldReset`. The scene kernel
   computes the selected sample mean and Reinhard or PBR Neutral display curve.
   A resolve converts its float RGB to opaque RGBA8Unorm, RGBA16Float or RGBA32Float.
   Accumulate and ToneMap retain their own dependencies in the package plan.
4. After success, use `ReadOutput` with an exact byte count for exports or persistent
   Buffers. Use `ReadAccumulation` for the raw sum and compensation words, and
   `ReadFailures` for shader-reported pixel failures. The CLI rejects failed pixels.
   Cancellation or executor failure leaves the prior exports, history and frame
   count intact, even when cancellation occurs at the final progress callback.
   `GetStorage` reports store use and reuse, excluding scene preparation and compiler memory.

Run `python scripts/python/test_render_graph_cpu_run.py` with `LUDUS_CPU_SDK` set
to the relocated SDK prefix, the installed `ludus` on `PATH` and `LUDUS_SLANG_COMPILER`
set to the compiler path to repeat the clean consumer check.

## Run a plan

1. Build the package with `ludus render-graph build-cpu` and admit it. Each program
   directory holds the native library and `layout.bin`, its checked global layout.
2. Load the library in the host application and prepare a `CpuKernel` from the layout
   bytes and two exported functions: the program entry and `LudusCpuTakeAccessFailures`.
   Native shader code has the full rights of the process. The module does not open
   libraries, so the host decides which deployment it trusts.
3. Create resources in a `CpuResourceStore` and publish inputs with `Write`. Scene
   records and constants are buffers. Images and depth are textures.
4. Describe each compute pass with a `CpuDispatchRecord` and one `CpuPassBinding` per kernel
   parameter, in the order that `CpuKernel::FindParameter` reports. Describe a raster pass
   with a [`CpuRasterPass`](#rasterize-authored-stages).
5. Call `CpuGraphExecutor::Execute`. Read the exports, then release them.

```cpp
CpuResource result;
store.CreateBuffer(byteExtent, result);

CpuPassBinding bindings[2];
bindings[sourceIndex] = {.Resource = source.Resource, .ReadVersion = source.Version};
bindings[resultIndex] = {.Resource = result, .WriteVersion = 1};

CpuPass pass{.KernelOrNull = &kernel, .Bindings = bindings};
pass.Dispatch.Groups.End[0] = groupCountX;
pass.Dispatch.Groups.End[1] = groupCountY;
pass.Dispatch.Groups.End[2] = 1;
pass.Dispatch.BindingCount = 2;
std::memcpy(pass.Dispatch.LayoutDigest, kernel.GetHeader().LayoutDigest, IDENTITY_BYTES);

const CpuResourceVersion exports[] = {{result, 1}};
CpuExecutionReport report;
const CpuGraphStatus status = executor.Execute(
    store, {.Passes = {&pass, 1}, .Exports = exports, .JobSystemOrNull = &jobs}, report);
```

Every call returns a `CpuGraphStatus`; the example omits the checks. After a failure,
`CpuExecutionReport` names the pass, the draw, the binding or the lowest failing group range.

## Run scene compute passes

A scene compute pass runs its authored launch, hit and miss callbacks and traces rays with
ComputeBvh or TriangleLoop. `ludus/graphics/renderer/cpu_ray.hpp` prepares the same scene
data and pass constants as the GPU path, without an RHI device:

1. `CpuRayScene::Prepare` freezes, validates and packs a `RenderGraphSceneDescription`. It
   rejects what the GPU ray scene rejects. `Publish` copies the packed scene to a store.
2. `CpuRayPass::Initialize` takes the kernel, the camera, the launch and the callback program.
   Copy the last two from the pass's `ray` record in the package's `plan.json`.
3. `CpuRayPass::Encode` fills a `CpuPass`. Bind graph buffers by the kernel's parameter names
   (`LudusPrivateGraphBuffer0` for the pass's first Buffer) with the versions that connect
   your passes. The scene, constants and history are bound for you.
4. List `GetOutputs()` in the plan's `Exports`. After a successful `Execute`, call `Commit`.
   After a failure, encode the pass again: it still holds the previous history.
5. Read `GetAccumulation` for raw linear values, `GetColors` for the image and `ReadFailures`
   for the number of failed pixels and their reasons.

```cpp
CpuRayScene scene;
scene.Prepare(sceneDescription);
scene.Publish(store);

CpuRayPass primary;
primary.Initialize(store, scene, kernel,
                   {.Camera = camera, .Width = width, .Height = height, .Program = program});

const CpuRayBinding hits{"LudusPrivateGraphBuffer0", {.Resource = hitRecords, .WriteVersion = 1}};
CpuPass pass;
primary.Encode({&hits, 1}, pass);
executor.Execute(store, {.Passes = {&pass, 1}, .Exports = primary.GetOutputs()}, report);
primary.Commit();
```

Each committed execution is one sample. The sample index selects the random addresses, so the
CPU draws the numbers that the GPU draws for the same scene generation, pixel, sample and
dimension. A pass without an `AccumulationSamples` limit keeps only its latest sample. A
work-item launch has no image, and its sample index is always zero, as on a GPU.

The `ray` record of each pass in `plan.json` names the device, kernel, callback program,
traversal, launch, query budgets and Buffer versions. The authored traversal is compiled
into the kernel. A configuration that requires NativeQuery or a hardware ray pipeline is
rejected before anything compiles, and never runs with a different traversal.

## Versions and storage

A `CpuResource` is a logical identity and a `CpuResourceVersion` is one immutable
generation of its contents. Neither contains an address. Version numbers rise by one
for each write, and a later version never reuses an earlier number after publication.

Leases connect versions to host storage:

- The caller holds one lease for each version it writes with `Write` or lists in `Exports`.
- During `Execute`, each remaining use of a version in the plan holds a lease. The executor
  ends it after every group range of that pass has returned.
- Storage becomes reusable when the last lease ends. `GetBackingIdentity` returns the
  backing slot and its use count, so a test can prove when storage changed owner.

A read/write binding with a `ReadVersion` starts from that version's contents. The new
version takes over the same storage when no other use or caller lease remains, and
copies it otherwise. A binding without a `ReadVersion` starts from zeros. Reading version
1 after another pass produced version 2 is therefore valid and returns version 1.

`MaxBytes` bounds live and retained storage together. `MaxRetainedBytes` bounds unused
storage kept for reuse; zero frees every allocation as soon as its last lease ends, which
lets a sanitizer detect a use after that point.

## Rasterize authored stages

The CPU builder compiles a technique's vertex and fragment programs from the same source
files as the GPU package. `layout.bin` lists each stage's inputs and outputs with their
location, component count and interpolation. The package plan names the raster recipe
(cull, front face, depth compare and write, blend), which the host copies to `CpuRasterState`.

```cpp
const CpuVertexStream streams[] = {
    {.Resource = vertices.Resource, .ReadVersion = 1, .Stride = vertexStride}};
const CpuVertexAttribute attributes[] = {
    {.Location = 0, .Stream = 0, .ByteOffset = 0, .ComponentCount = 3}};
const CpuRasterDraw draws[] = {{.VertexOrNull = &vertexKernel,
                                .FragmentOrNull = &fragmentKernel,
                                .Streams = streams,
                                .Attributes = attributes,
                                .VertexCount = vertexCount}};
const CpuColorAttachment color{.Resource = image, .WriteVersion = 1};
const CpuRasterPass raster{.ColorOrNull = &color,
                           .Depth = {.Resource = depth, .WriteVersion = 1},
                           .Viewport = {.Width = width, .Height = height},
                           .Draws = draws};
const CpuPass pass{.RasterOrNull = &raster};
```

An attachment without a `ReadVersion` is cleared. With one, it starts from that version.
Later compute passes read color and depth as ordinary texture versions.

Each draw runs these steps:

1. **Vertices.** Fetch binary32 attributes by index and instance, then run the vertex kernel.
2. **Clipping.** Clip in homogeneous space against the near and far planes and a guard band
   32768 pixels from the viewport center. A triangle with a position that is not finite is
   dropped and counted in `NonFinitePrimitiveCount`.
3. **Coverage.** Snap vertices to 1/256 pixel, apply winding and cull, and test pixel centers
   with integer edge functions and the top-left rule. Triangles that share an edge
   cover each of its pixels once. One sample per pixel.
4. **Interpolation.** Attributes are perspective-correct or, for `flat`, taken from the first
   vertex. Depth is linear in screen space. `SV_Position` holds the pixel center,
   depth and 1/W, as on Vulkan, Metal and WebGPU. D3D12 supplies W there.
5. **Fragments.** Test depth, run the fragment kernel for the remaining pixels, then apply
   `discard`, blend, convert to the target format and write depth. A discarded fragment
   writes neither color nor depth, and an index outside a buffer after `discard` is not a
   failure, so `discard` can guard a read.

Vertex chunks run in any order. Each 64 × 64 pixel tile then has one worker, which handles
its triangles in draw order. The stored bytes are therefore equal for every worker count.
`MaxPrimitivesPerPass` bounds one pass, and cancellation is polled between chunks and tiles.

## Compare with a GPU

`ludus_render_graph_cpu_parity_tests` runs unchanged render graphs twice from one set of
shader sources: through the renderer on the selected device, and through this module. The
CPU programs come from the package builder that the CLI uses, and their passes from the
CLI's planner. Every graph draws 96 × 64 pixels. Windows compares with Direct3D 12, Linux
with Vulkan and macOS with Metal.

| CTest name | Unchanged graph | Compared raw data |
| --- | --- | --- |
| `ludus_render_graph_cpu_parity_raster` | [`visibility_buffer`](https://github.com/The-Ludus-Project/Ludus/tree/develop/modules/graphics/renderer/render_graphs/visibility_buffer) | RGBA8 identities and binary32 depth |
| `ludus_render_graph_cpu_parity_starter` | `secondary-ray-starter`, from the same directory | Identities, depth and final color |
| `ludus_render_graph_cpu_parity_virtual-detector` | [`virtual_detector`](https://github.com/The-Ludus-Project/Ludus/tree/develop/modules/graphics/renderer/render_graphs/virtual_detector), float32 UTD, in the 12 benches of its GPU test | Samples, cells, final color |
| `ludus_render_graph_cpu_parity_history` | [`compute_ray_tracing`](https://github.com/The-Ludus-Project/Ludus/tree/develop/modules/graphics/renderer/render_graphs/compute_ray_tracing), ComputeBvh | Primary hit records and the accumulation after 4 frames |
| `ludus_render_graph_cpu_parity_float64` | [`optical_path`](https://github.com/The-Ludus-Project/Ludus/tree/develop/tests/sdk_consumer/rg2/optical_path), binary64 | Path lengths, field and power |

`ludus_render_graph_cpu_parity_host` needs no device. It runs the last four graphs on the CPU
and checks them without another execution of the same shader: the starter against normals
computed from the triangles, UTD against its binary64 reference, the history by its sample
counts, and binary64 against closed forms.

Direct3D 12 scene compute needs an
[ordered structured record](../../development/render-graph-ray-passes.md#access-an-ordered-buffer-by-port-name) and reads no visibility
buffer. Its profile rejects the unchanged starter, UTD and history graphs, so Windows runs
their host checks only ([#3242](https://github.com/The-Ludus-Project/Ludus/issues/3242)).
The bounds below were chosen from the arithmetic before the comparison.

On Linux, CTest runs the binary64 comparison with `LP_NATIVE_VECTOR_WIDTH=128` and
`MESA_SHADER_CACHE_DISABLE=true`. Without the first, Mesa 25.2.8's software driver (llvmpipe)
returns 0 for `x - float64(int32(x))` with this graph's 116 million wavelengths on a processor
without AVX-512. The second is needed because the driver's shader cache does not record the
width: a program that loads shaders cached at the other width can crash or return wrong values.
Set both when you run your own binary64 graph on that driver. Hardware drivers ignore the width,
and compile their shaders again in each run without the cache.

### Bounds and edge rules

The raster scene has shared edges on a grid and on spheres, a ground plane that the far
plane cuts, a rectangle that the near plane cuts in view, and coincident triangles inside
one draw and between two draws.

| Data | Bound |
| --- | --- |
| Identity farther than 1/16 pixel from every projected triangle edge | Equal |
| Identity within 1/16 pixel of an edge (at most 15% of the image) | A different GPU identity names a triangle that reaches the pixel within that distance, or a neighboring background |
| Depth where identities are equal | The triangle's screen gradient × 1/16 pixel + 2⁻²¹ |
| Starter color where identities are equal | 1/255 per channel. The CPU color is also within 1/255 of the triangle's normal, computed without the shader. |
| UTD sample status | Equal, except for a sample at the binary32 phase bound |
| UTD total field of one sample | 1.5 × 10⁻³ of the unobstructed amplitude |
| UTD diffracted field of one sample | 1.5 × 10⁻³ where both executions agree on the visibility of the direct path. At a shadow boundary the direct and diffracted fields exchange the same share, so only the total is compared. |
| UTD cells of either execution against the binary64 reference | Field 1.5 × 10⁻³, power 4 × 10⁻³ |
| Hit records | Equal jitter bits, sample index and flags. The triangle may differ in 0.5% of the pixels, at edges. Distance and barycentrics differ by at most 10⁻⁵ elsewhere. |
| Accumulation | Equal sample count, and a mean within 10⁻⁵ of the brightest pixel where the triangles are equal |

The raster distance follows from Vulkan's minimum of four subpixel bits. A device may move a
vertex by 1/32 pixel per axis and the CPU by 1/512, which is less than 0.047 pixels together.
The test projects the edges separately, in binary64. It also requires a mismatch when the CPU
uses `LessEqual` instead of `Less`, or shifts the image by a quarter pixel.

### Binary64

The `optical_path` graph adds two coherent paths of 64 m at a wavelength of 550 nm. One
binary32 step at 64 m is 14 wavelengths, so a conversion to binary32 anywhere destroys the
result. The expected values come from closed forms that never subtract nearly equal lengths.
Paths may differ by 10⁻¹⁵ of their length and fields by 10⁻⁵. The graph also computes its
power in binary32, and the test requires that value to be wrong by more than 0.5.

The CPU runs binary64 on every supported host. A device needs `HasShaderFloat64`: Vulkan
`shaderFloat64`, or Direct3D 12 shader model 6.0 with `DoublePrecisionFloatShaderOps`. Metal and
WebGPU have no binary64 shaders. There, cooking a graph with `float64` fails and names the
line, and a device that must have the feature is not created. A CPU host profile without
binary64 rejects the graph before anything compiles, with the node, the source line and a
repair. No case converts the graph to binary32.

### Results

| Comparison | Apple M5, Metal, macOS 26.6 | llvmpipe, Vulkan, Ubuntu 24.04 | WARP, Direct3D 12, Windows Server 2022 |
| --- | --- | --- | --- |
| Pixels in the edge mask, of 6144 | 325 | 325 | 325 |
| Different identities outside / inside the mask | 0 / 0 | 0 / 1 | 0 / 0 |
| Largest depth difference | 4.0 × 10⁻⁴ | 2.7 × 10⁻⁴ | 8.2 × 10⁻⁵ |
| Largest surface displacement, pixels | 0.0015 | 0.0049 | 0.0031 |
| Starter color difference | 0 | 0 | Not cooked |
| UTD samples compared / different statuses | 5294 / 0 | 5294 / 0 | Not cooked |
| Largest UTD field difference | 1.29 × 10⁻⁴ | 1.29 × 10⁻⁴ | Not cooked |
| Hit records compared / different | 4608 / 0 | 4608 / 0 | Not cooked |
| Largest accumulated mean difference | 6.0 × 10⁻⁸ | 6.0 × 10⁻⁸ | Not cooked |
| Binary64 path error, CPU and device | 2.2 × 10⁻¹⁶, CPU only | 2.2 × 10⁻¹⁶ | 2.2 × 10⁻¹⁶ |
| Binary64 field difference, CPU and device | No binary64 | 8.2 × 10⁻⁸ | 8.2 × 10⁻⁸ |

llvmpipe and WARP are software adapters. They test the comparison and the shader translation, not
a GPU. The [coverage ledger](../../development/gpu-coverage-ledger.md) lists the physical adapters
that remain ([#4519](https://github.com/The-Ludus-Project/Ludus/issues/4519)).

These comparisons run one shader on two executors, so an error in the shader appears in both. They
do not replace the binary64 UTD reference or the
[CPU reference path tracer](../../architecture/renderer-systems.md#cpu-and-gpu-reference-implementation-requirement),
which share no code with the shaders.

### Reproducibility

One host and compiler reproduce every byte for any number of workers and in every frame. The
tests require this for raw buffers, history and pictures.

Different hosts agree within the bounds above, not in every byte. The host test prints a digest
of each raw output as `cpu_digest <name>=<16 hexadecimal digits>`. Three hosts gave:

| Raw CPU output | macOS arm64, Clang | Linux x64, Clang | Windows x64, MSVC |
| --- | --- | --- | --- |
| Starter identities and picture, UTD picture | Same bytes | Same bytes | Same bytes |
| Starter depth, hit records, binary64 records | Differ from x64 | Same bytes | Same bytes |
| UTD samples and cells, accumulation | Differ | Differ | Differ |

The builder disables fast math. The remaining differences are in low-order bits and probably come from
fused multiply-add on arm64 and from each platform's `sin`, `cos` and similar functions.
Compare stored captures from another host with tolerances.

### Timings

Both executors ran the same scene, view, settings and sample count on one Apple M5 (macOS 26.6,
4 performance and 6 efficiency cores) from the `macos-clang-development` preset. The CPU programs
are compiled with `-O2`. GPU times are timestamps of the whole frame. CPU times cover
`CpuRenderGraph::Execute`. Both exclude scene preparation and compilation.

| Workload | GPU, typical / fastest | CPU, 1 thread | CPU, 4 threads | CPU, 8 threads |
| --- | --- | --- | --- | --- |
| Starter, 960 × 640 | 1.48 / 0.54 ms | 50.9 ms | 17.2 ms | 18.2 ms |
| UTD detector, 48 × 6 cells, 3 × 3 samples | 0.41 / 0.12 ms | 6.0 ms | 1.7 ms | 1.6 ms |

CPU columns show the fastest of 1215 frames (81 runs of 15), because other programs were running on
the machine and slowed most frames. The typical GPU time is the median of the run medians. It
is about three times the fastest because the GPU probably lowers its clock between short, isolated frames.
Do not read these numbers as a general CPU to GPU ratio. They describe two small workloads on one chip.

Repeat the measurement from an optimized build on an idle machine:

```bash
LUDUS_CPU_KERNEL_DIRECTORY="$PWD/<build>/modules/graphics/renderer/cpu-parity/captures" \
  <build>/modules/graphics/renderer/ludus_render_graph_cpu_parity_tests "[cpu-timing]"
```

Run the `ludus_render_graph_cpu_parity_captures` test first. It builds the CPU programs.

## Execution guarantees

- The executor validates the whole plan first: kernels, layout digests, group ranges,
  version order, resource kinds, access, ranges, strides, formats, aliases, attachments,
  vertex streams and version capacity. A rejected plan runs no kernel.
- Passes run in order. A pass starts after every group range of the previous pass returned.
- Inside a pass, group ranges run in any order on the
  [FoundationThreading](../foundation/threading.md) job system, and the calling thread helps.
  Without a job system, ranges run in ascending order on the calling thread. That is
  the reference schedule.
- Groups that write separate elements produce the same bytes for every worker count.
  Atomic sums, minima and bit operations match too. A result that depends on the order of
  atomic updates varies, as it does on a GPU.
- Cancellation is polled before each range. A failing range stops new ranges, and every
  range below it still runs, so the reported failure does not depend on the worker count.
- Any failure or cancellation removes the versions that the plan wrote and returns their
  numbers. Versions that the caller leases keep their contents.

## Supported operations

| Area | Supported |
| --- | --- |
| Buffers | Constant, structured and raw buffers with checked ranges. Offsets are multiples of 16 bytes. |
| Textures | Two-dimensional, with mip levels: `rgba8`, `rgba16f`, `rgba32f`, `r32f`, `r32ui`, `rgba32ui`; `Depth32Float` for sampling only |
| Samplers | Nearest and linear filters, clamp and repeat, no, nearest or linear mip selection through `SampleLevel` |
| Raster | Indexed or consecutive triangle lists with instances, one optional color and one `Depth32Float` attachment, seven depth comparisons, opaque and premultiplied blending, `discard` |
| Atomics | `Interlocked` functions and `Atomic<T>` on 32-bit integers in storage buffers and group memory, and the methods of `RWByteAddressBuffer` |
| Group memory | `groupshared` scratch, 32-bit integer atomics and group, device and all-memory barriers |

An index outside a buffer or fixed array reports `AccessViolation`, and the plan publishes
nothing. Texel loads and stores outside a texture return zero or do nothing, as on a GPU.
`OutsideTexelCount` counts them.

### Workgroup execution

Rebuild older CPU packages for adapter version 4. The builder uses the pinned Slang
compiler to emit compute C++ and its reflection together. It moves the storage behind
Slang's group pointers into one zero-initialized record per group. Ordinary variables
stay private to each invocation. The generated library keeps Slang's range entry point.

For a synchronizing kernel, the downstream compiler needs C++20 coroutines. Each
invocation keeps its local variables and group coordinates in a suspended frame.
The current worker advances every lane to the same barrier before resuming any
lane. A loop can revisit that barrier. The three `WithGroupSync` operations rendezvous
within one group. Their fence-only counterparts do not wait for other lanes.

Keep tail lanes in the group until the last barrier. For example, in a reduction,
load zero for an inactive lane and let it participate in every synchronization.
If a lane exits early or reaches a different barrier site from its peers, the worker
discards the frames and reports a failed kernel check (`AccessViolation`). The plan
publishes no writes. This check does not diagnose all invalid control flow or data races.

The builder limits groups using shared storage or synchronization to 64 lanes and
32 KiB of shared data. Each suspended lane can allocate up to 32 KiB for its frame.
A failed frame allocation also fails the kernel check. Programs without synchronization
run directly, without allocating coroutine frames.

### Baseline gaps

The builder rejects unsupported workgroup shapes and raster operations before dispatch. Its
diagnostic names the node, the program, the required feature and a repair.

| Gap | Result today |
| --- | --- |
| Synchronization left in an out-of-line helper by Slang | Build rejects the program. Place the barrier in the compute entry point. |
| Texture arrays, cubes, volumes, signed texels, comparison samplers, other storage formats | Reflection rejects the program |
| `Sample` with implicit derivatives in compute | `UnsupportedOperation` at run time |
| Storage-texture quantization inside a pass | A pass that reads back a texel it wrote sees the unrounded value; the output version holds the rounded one |
| Dynamic index of a vector or matrix component | Not checked by the generated bounds checks |
| Derivatives and implicit level of detail in a fragment stage (`ddx`, `ddy`, `fwidth`, `Sample`, `SampleBias`) | Build rejects the program. Use `SampleLevel`. |
| Raster programs without vertex and fragment schemas, which need the renderer's forward scene, light and shadow bindings | Build rejects the pass |
| Storage writes from a vertex or fragment stage | Build rejects the program |
| Multisampling, several color attachments, stencil, depth bias, authored `SV_Depth`, primitives other than triangles | Not available |
| NativeQuery traversal and hardware ray pipelines | The builder rejects the configuration. Select ComputeBvh or TriangleLoop. |
| Headless CLI inputs beyond opaque RendererStatic draws, scene kernels, graph Buffers and visibility textures | Use offscreen exports. The CLI rejects imports, presentation and other binding profiles. Supply custom scenes and initial data through the SDK. |

No gap falls back to another device or a second shader.

## Checked kernels

The builder includes `cpu_kernel_prelude.h` before Slang's generated C++. The
prelude defines Slang's bound-check macros, implements the atomics and exports the failure
counter. A failed check reads or writes element zero and records the failure on the
calling thread; 256 guard bytes after each allocation keep that access inside the storage.
A kernel library without the export cannot be prepared.

Thanks to the Slang contributors, [*Slang CPU Target Support*, v2026.1.2](https://github.com/shader-slang/slang/blob/v2026.1.2/docs/cpu-target.md)
(compute invocation ABI and the texture interfaces of `slang-cpp-types.h`), for the
binary interface that the private adapter restates.

## Tests

`ludus_render_graph_cpu_tests` uses kernels written by hand against the kernel ABI and
needs no shader tools. It covers partial groups, one and several workers, ordered passes,
racing atomics, cancellation, malformed layouts and bindings, every allocation failure and
storage reuse. When the configuration has a Slang compiler, `ludus_render_graph_cpu_kernels`
compiles real kernels, including one through the complete package builder, and
`ludus_render_graph_cpu_compiled_tests` runs them with the same comparisons. The group fixtures check
neighbor exchange, atomic counts and maxima, a reduction with inactive tail lanes,
and rejection when a lane exits before a barrier.

The raster cases check top-left coverage, shared edges, near, far and guard-band clipping,
perspective and flat values, depth ties for every comparison, culling, viewports, discard,
blending, conversion, equal bytes for several worker counts, and failure and cancellation.
The compiled fixture draws with a package's vertex and fragment programs and reads both
attachments in a compute pass.

`ludus_renderer_cpu_ray_tests` runs scene compute passes that `ludus_renderer_cpu_ray_kernels`
builds from authored packages. It compares both traversals with a binary64 full scan of the
scene, not with each other alone: closest hits, misses, visibility, interval ends, exact ties,
masked holes, exclusions, exhausted budgets and rejected records. It also checks hit records,
random addresses, direct lighting and accumulated samples across two passes against closed
forms, and requires the same bytes for every worker count.

```bash
ctest --test-dir <build> -R "ludus_render_graph_cpu|ludus_renderer_cpu_ray" --output-on-failure
```
