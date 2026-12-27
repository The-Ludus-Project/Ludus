# CPU render-graph compute

`Ludus::RenderGraphCpu` (`modules/graphics/render_graph_cpu`, headers under
`ludus/graphics/render_graph_cpu/`) runs ordered compute passes over host memory.
It is the CPU3 delivery ([#4172](https://github.com/The-Ludus-Project/Ludus/issues/4172))
of the [CPU execution contract](../../architecture/render-graph-authoring.md#cpu-execution-of-a-graph).
It depends on Foundation modules and `Ludus::RenderGraphFormat`, never on
`Ludus::GraphicsRhi`, and is installed in the SDK.

The module executes kernels that the
[CPU builder](../../architecture/render-graph-authoring.md#admission-and-native-boundary)
compiled from the same shader sources as the GPU packages. It is a component for
hosts, not a device choice: nothing in the player, CLI or Editor calls it yet.
[CPU6](https://github.com/The-Ludus-Project/Ludus/issues/4175) adds that consumer.
Scene compute passes also need the frozen World, which `Ludus::GraphicsRenderer` binds for
them. See [Run scene compute passes](#run-scene-compute-passes).

## Run a plan

1. Build the package with `ludus render-graph build-cpu` and admit it. Each program
   directory holds the native library and `layout.bin`, its checked global layout.
2. Load the library in the host application and prepare a `CpuKernel` from the layout
   bytes and two exported functions: the program entry and `LudusCpuTakeAccessFailures`.
   Native shader code has the full rights of the process. The module does not open
   libraries, so the host decides which deployment it trusts.
3. Create resources in a `CpuResourceStore` and publish inputs with `Write`. Scene
   records and constants are buffers. Images and depth are textures.
4. Describe each pass with a `CpuDispatchRecord` and one `CpuPassBinding` per kernel
   parameter, in the order that `CpuKernel::FindParameter` reports.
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
`CpuExecutionReport` names the pass, the binding or the lowest failing group range.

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

## Execution guarantees

- The executor validates the whole plan first: kernels, layout digests, group ranges,
  version order, resource kinds, access, ranges, strides, formats, aliases and version
  capacity. A rejected plan runs no kernel.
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
| Atomics | `Interlocked` functions and `Atomic<T>` on 32-bit integers in storage buffers and group memory, and the methods of `RWByteAddressBuffer` |
| Group memory | `groupshared` scratch, 32-bit integer atomics and group, device and all-memory barriers |

An index outside a buffer or fixed array reports `AccessViolation`, and the plan publishes
nothing. Texel loads and stores outside a texture return zero or do nothing, as on a GPU.
`OutsideTexelCount` counts them.

### Workgroup execution

Rebuild older CPU packages for adapter version 3. The builder uses the pinned Slang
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

The builder rejects unsupported workgroup shapes before dispatch.

| Gap | Result today |
| --- | --- |
| Synchronization left in an out-of-line helper by Slang | Build rejects the program. Place the barrier in the compute entry point. |
| Texture arrays, cubes, volumes, signed texels, comparison samplers, other storage formats | Reflection rejects the program |
| `Sample` with implicit derivatives in compute | `UnsupportedOperation` at run time |
| Storage-texture quantization inside a pass | A pass that reads back a texel it wrote sees the unrounded value; the output version holds the rounded one |
| Dynamic index of a vector or matrix component | Not checked by the generated bounds checks |
| Rasterization | [#4173](https://github.com/The-Ludus-Project/Ludus/issues/4173) |
| NativeQuery traversal and hardware ray pipelines | The builder rejects the configuration. Select ComputeBvh or TriangleLoop. |
| Accumulate, ToneMap and Export nodes, history across a whole configuration | [#4175](https://github.com/The-Ludus-Project/Ludus/issues/4175) |

No gap falls back to another device or a second shader.

## Checked kernels

The builder force-includes `cpu_kernel_prelude.h` before Slang's generated C++. The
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

`ludus_renderer_cpu_ray_tests` runs scene compute passes that `ludus_renderer_cpu_ray_kernels`
builds from authored packages. It compares both traversals with a binary64 full scan of the
scene, not with each other alone: closest hits, misses, visibility, interval ends, exact ties,
masked holes, exclusions, exhausted budgets and rejected records. It also checks hit records,
random addresses, direct lighting and accumulated samples across two passes against closed
forms, and requires the same bytes for every worker count.

```bash
ctest --test-dir <build> -R "ludus_render_graph_cpu|ludus_renderer_cpu_ray" --output-on-failure
```
