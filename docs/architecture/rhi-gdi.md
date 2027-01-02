# Ludus RHI and Graphics Device Interface Architecture

**Status:** Implemented bounded R0–R5 baseline and broader target architecture;
baseline reconciliation recorded 2026-10-11 at `5659894`; R0 negotiation and
R6 storage implemented at `5014834`; R7 measurement/workflow implemented with
physical Vulkan/Wayland and deployed-browser gates open (2026-10-12).
The R6–R18 milestone assignment includes the reference-resource gap review of
2026-10-13 and the 2026-11-11 design review of synchronization and attachment
lowering. The latter adds design and acceptance criteria for R5, R13 and R15.
The initial design was drafted on 2026-10-04 before opening the article map,
then refined through [five complete reference chapters](rhi-gdi-gems-review.md)
and primary API documentation. The [implementation record](#implementation-phases-and-acceptance)
separates shipped profiles from the [remaining work](#remaining-work-and-decision-gates).
Public declarations and the [rendering guide](../development/fullscreen-rendering.md)
define the current API and its bounds. The broader contracts below are design
targets wherever that implementation record does not identify a shipped path.

R5 adds opt-in raster pass merging. A paired Metal overlay workload measured
lower CPU acquire/encode/submit cost with full-image agreement; this is
workload-specific CPU evidence, not a GPU or presentation claim.

Ludus should use a **small explicit RHI, a Graphics Device Interface that plans
and manages GPU work, and a renderer that owns scene policy**. Make resource
lifetime, pass dependencies, pipeline state, and capability selection explicit.
Use one physical queue and predictable pass order first; add native optimizations
through measured capability paths. This gives Vulkan and WebGPU room to perform
well while keeping WebGL 2 a useful raster backend.

Here **GDI means Graphics Device Interface**, the proposed engine device services
layer, with `GraphicsDevice` as its proposed module name. These services currently
live inside `GraphicsRhi`; there is no separate `GraphicsDevice` module.
This interpretation is a naming assumption;
Windows GDI is outside the scope. RHI means rendering hardware interface. These
are proposed roles, not two duplicate wrappers around every graphics call.

The [low-level renderer systems architecture](renderer-systems.md) owns the
scene submission, views/virtual screens, materials, lighting and overlay
policy above this boundary, including the implemented L0–L3 profiles. Its
[Gems review](renderer-systems-gems-review.md)
records later renderer-specific refinements. Device/resource lifetime and pass
lowering remain owned here; broader renderer features retain their own
acceptance gates.

L1 renderer integration adds explicit depth comparisons/clear values and pass
viewport/scissor rectangles to these existing owners. Its usage and lifetime rules
are in the [renderer L1 guide](renderer-systems.md#views-and-depth-l1); the
[R3 contract](../development/fullscreen-rendering.md#ordered-raster-graphs-r3)
owns actual attachment bounds, full clears and completion semantics.

## Current implementation and compatibility

The current RHI has Vulkan on Linux, Metal on macOS, Direct3D 12 on Windows,
and WebGPU or WebGL 2 in the browser. Each explicit device owner has its own
registry. Calls through the device-less compatibility facade use the first
owner slot. Capabilities describe implemented operations on the enabled device.

| Existing boundary | Implemented scope | Design boundary |
| --- | --- | --- |
| [Lifecycle](../../modules/graphics/rhi/include/ludus/graphics/rhi/rhi.h), [explicit device](../../modules/graphics/rhi/include/ludus/graphics/rhi/device.h), [adapter catalog](../../modules/graphics/rhi/include/ludus/graphics/rhi/adapter.h) and [facade](../../modules/graphics/rhi/src/rhi.cpp) | Main-thread devices with a borrowed primary surface, [concurrent owners](../development/fullscreen-rendering.md#multiple-device-owners-r14c) on all five backends, copied requirements, asynchronous browser startup, owner validation, explicit native adapter selection and explicit loss/restart | Devices negotiate raster, compute and format constraints before Ready. Metal, Vulkan, Direct3D 12 and WebGPU support [additional surfaces per device](../development/fullscreen-rendering.md#multiple-surfaces-per-device-r14b). Each WebGL 2 owner presents to one canvas. |
| [Fullscreen resources](../../modules/graphics/rhi/include/ludus/graphics/rhi/render.h) | Eight resources per kind, one uniform binding, one fullscreen triangle and legacy `InUse` rejection | Preserve this compatibility contract separately from general resources |
| [Portable raster](../../modules/graphics/rhi/include/ludus/graphics/rhi/raster.h) | Typed generational resources, reflected immutable bindings/pipelines and indexed/instanced draws; renderer L1–L3 extend depth, targets and sampled mip formats | R8 adds bounded mutation/copy/readback; extended attachment/view and descriptor APIs remain deferred |
| [Lifetime services](../../modules/graphics/rhi/include/ludus/graphics/rhi/lifetime.h) | Retained command batches, actual completion tokens, bounded buffer/texture transfers, initialized mip primitives and canonical pipeline requests | Partial sampled views, sparse memory/eviction and persistent driver cache remain extensions |
| [Ordered graph](../../modules/graphics/rhi/include/ludus/graphics/rhi/graph.h) | Authored order, in-place versions, RAW/WAR/WAW reports, culling, completion-gated object pooling and opt-in raster merging | Conservative whole-resource hazards; opt-in Metal worker recording, no heap aliasing or async queues |
| [Compute](../../modules/graphics/rhi/include/ludus/graphics/rhi/compute.h) | Single-queue buffer dispatch, R12a indirect dispatch and indexed/non-indexed indirect drawing on Vulkan, Metal, Direct3D 12 and WebGPU, subject to profile limits | WebGL 2 requires an authored CPU/direct variant; native multi-draw and GPU-provided counts are deferred |
| [Vulkan](../../modules/graphics/rhi/src/rhi_vulkan.cpp) and [Metal](../../modules/graphics/rhi/src/rhi_metal.mm) | Both lower bounded raster/compute, R6 storage, R7 measurement and R8 transfers; Vulkan general allocations use private VMA, while legacy frame targets retain their allocation path | Keep native allocation, synchronization and presentation retirement private |
| [Direct3D 12](windows-direct3d12.md) | Bounded raster, transfers, buffer compute and ordered graphs; DXIL and the adapter's enabled profile govern admission | Hosted WARP tests verify the software regression lane. [D7 qualification](windows-direct3d12.md#d7-qualify-the-windows-profiles) owns the outstanding physical GPU and desktop evidence |
| [Browser dispatcher](../../modules/graphics/rhi/src/rhi_web.cpp) | WebGPU startup with one requirement-aware WebGL 2 fallback and Platform-managed canvas replacement | Preserve ADR 0014 and callback isolation |
| [Shader build helper](../../cmake/shaders/compile_shader.py) | Pinned Slang emits SPIR-V/WGSL and macOS MSL 2.3; pinned SPIRV-Cross emits GLSL ES 3.00, with bounded raster/compute reflection and target layout validation | Reject unverified layout forms; broader package/feature support is future work |

Retain `Start`, `GetStartup`, frame statuses, and `DrawFullscreen` as a facade
through the migration. Keep existing resource ownership and `InUse` rejection
semantics for that facade until an explicitly documented migration changes them.
The new API's deferred destruction must not silently change old call behavior.
The historical [Milestone 2](milestone-2.md) predates the current common API and
is not a statement that today's repository has no RHI.

Preserve startup-only fallback, forced-selection failure, Platform canvas
ownership, zero-size skips, and explicit loss/restart. Never change backend in a
ready session, conceal shader/validation defects through fallback, or revive an
old handle after restart. Supporting a new feature does not imply upgrading the
pins in `config/web_toolchain.json`, `config/shader_toolchain.json`, or
`config/spirv_cross_toolchain.json` as part of this design.

## Module boundaries and ownership

Today the runtime dependency is
`GraphicsRenderer -> GraphicsRhi -> Foundation/Platform`. Graph, pipeline-request,
upload/readback and pool services are implemented inside the RHI registry.
The diagram and ownership split below describe a possible future extraction of
those services into `GraphicsDevice`, not an additional shipped wrapper or registry.
Extract it only when a consumer and maintenance benefit justify the boundary.

```mermaid
flowchart TD
    App[Game and editor] --> Renderer[GraphicsRenderer scene and material policy]
    Renderer --> Device[GraphicsDevice services and pass planning]
    Device --> RHI[GraphicsRhi device API]
    RHI --> Vulkan[Private Vulkan backend]
    RHI --> Metal[Private Metal backend]
    RHI --> D3D12[Private Direct3D 12 backend]
    RHI --> WebGPU[Private WebGPU backend]
    RHI --> WebGL[Private WebGL 2 backend]
    RHI --> Platform[Platform window and canvas services]
    Tools[Offline shader tools] --> Package[Shader package and reflection]
    Package --> Renderer
    Package --> Device
```

The target dependency direction after that extraction would be
`GraphicsRenderer -> GraphicsDevice -> GraphicsRhi -> Foundation/Platform`.
Shader package arrows describe input data. A device need not have a surface;
Platform still owns any borrowed window/canvas. Initially instantiate one device
and one surface. Make those relationships explicit so offscreen work and future
editor views do not depend on a global current window.

| Owner | Responsibilities | Keep outside this owner |
| --- | --- | --- |
| `GraphicsRhi` | Native device/resources, one authoritative handle registry and submitted-use ledger, resource retention, encoders, binding/pipeline objects, semantic dependency lowering, submission/completion, surface acquisition/presentation | Entities, asset paths, materials, visibility, frame effects, streaming priority |
| `GraphicsDevice` | Upload/readback scheduling, frame storage, pipeline requests/prewarming, pass declarations and compilation, cross-frame import planning, transient resource pooling, retirement servicing | Native API objects, shader business meaning, gameplay quality policy |
| `GraphicsRenderer` | Immutable scene extraction, views, visibility, materials, effect variants, draw sorting/batching, desired quality and fallback | Vulkan flags, WebGPU objects, GL selectors, native heap placement |
| Content/resource layer | CPU source ownership, load priority, durable identity, recreation recipes, mip/residency decisions | Physical release of in-flight GPU allocations |
| Platform | Windows/canvases, input/listeners, legal browser canvas replacement | Graphics context/resource lifetime |

GDI calls the RHI's retain/release and completion operations; it does not keep a
second registry or competing generation counter. The RHI remains correct for an
expert direct client, which must provide the same resource-use and dependency
contracts explicitly. Direct work and GDI work share one submission owner and
state ledger, owned by RHI and updated on accepted submissions. GDI uses its
snapshot to plan imports; it cannot independently commit a different device
state. Unregistered backend calls cannot mutate tracked state.

Suggested layout follows the repository's public/private convention:

```text
modules/graphics/rhi/
  include/ludus/graphics/rhi/       small device, resources, commands, surface APIs
  src/internal/                   registry, use ledger, retention, dispatch, validation
  src/backends/vulkan/            device, resources, bindings, commands, surface
  src/backends/webgpu/            device, resources, bindings, commands, surface
  src/backends/webgl/             context, resources, state cache, commands
modules/graphics/device/
  include/ludus/graphics/device/   uploads, readbacks, pipeline requests, passes
  src/internal/                   pass compiler, pools, import planning
modules/graphics/renderer/        existing scene/material consumers
```

The backend subdirectories and separate device target are proposed; RHI and
Renderer already exist. Split large backend translation units by ownership as features grow; avoid a class per native function. Public
headers use Ludus aliases, small descriptions, opaque typed handles, and spans.
Backend SDK headers, heavy standard-library headers, owning caches, and private
headers stay behind `.cpp` boundaries. Explicit includes, `#pragma once`,
exception-free failure paths, `noexcept`, and header parse budgets apply.

For a future multi-device implementation, bind one small **private function table
per device** at startup. Current backends use the private single-session dispatch
boundary. Native single-backend builds can use direct binding; the browser uses its existing
selection boundary. Dispatch at meaningful encoder/resource operations, not
through an interface object attached to every draw/resource. Native encoders
record their actual command buffers; WebGPU records its encoders; WebGL executes
on the context owner. Worker-produced draw packets contain engine data, not a
second universal native-command bytecode or serialization framework. Each
device wraps one adapter; see
[Linked adapters and multi-GPU work](#linked-adapters-and-multi-gpu-work).

## Capability negotiation and portable behavior

A backend name is not a feature guarantee. Record four distinct facts: compiled
backends, adapter-supported features, device-enabled features/limits, and the
renderer path selected for this workload. The current API publishes `DeviceInfo`
with implemented Supported/Enabled
features, plus `GetRasterCapabilities`, `GetComputeCapabilities` and
`GetLifetimeCapabilities`. `DeviceInfo::Profile` now supplies an immutable enabled raster/interface/compute
and format snapshot, with copied required/preferred admission constraints. The
legacy `StartupInfo::Capabilities` uses `DeviceCapabilities` for fullscreen limits.
The [profile negotiation guide](../development/fullscreen-rendering.md#profile-format-and-limit-negotiation)
owns current request, diagnostic and fallback semantics. R14a adds the raw native
[adapter catalog and explicit selection](../development/fullscreen-rendering.md#adapter-catalog-and-selection-r14a),
reported separately from the enabled profile; new native feature enabling remains
a future extension.
Requests include required and preferred
features; unmet requirements fail before resource creation, while preferences
select a supported path. Browser Auto fallback must validate the application's
requirements against the fallback as well.

The broader target uses workload bundles with individually queryable capabilities:

| Workload bundle | Intended operations | Vulkan | Metal | WebGPU | WebGL 2 |
| --- | --- | --- | --- | --- | --- |
| Portable raster | Direct indexed/instanced draws, uniforms, sampled textures/samplers, color/depth passes, uploads/copies | Implement | Implement | Implement | Implement within verified limits |
| Portable compute | Compute dispatch, storage buffers/textures within format/access limits | Query and implement | Query and implement | Query enabled limits/formats | Unsupported |
| Indirect rendering | Indirect draw/dispatch and specified argument layouts | Query each operation | Query each operation | Query each operation and optional features | Outside the core baseline |
| Native advanced | Descriptor indexing/bindless, mesh shaders, ray tracing, multiple physical queues, heap aliasing, external sharing | Optional independent paths | Only individually verified capabilities | Only individually verified enabled features | Unsupported unless a specific extension is deliberately added |

This target table includes operations beyond the shipped profiles. Portable
raster, lifetime services and ordered raster graphs run on all four backends;
buffer compute, indexed/non-indexed indirect draws and indirect dispatch (R12a)
run on Vulkan, Metal, Direct3D 12 and WebGPU, and R12b storage textures where
each backend reports them; the rendering guide owns the exact per-profile restrictions.
No operation is enabled merely because a latest spec
or a proposal mentions it. The pinned browser C API and real runtime must expose
and pass its conformance case. WebGPU is not restricted by Ludus's WebGL baseline;
compute renderers remain available on suitable devices.

Formats need a matrix of sampled/filterable/renderable/blendable/storage/copy
uses, sample counts, dimensions, and compatible view formats. Query and validate
limits for each profile: bindings per stage, uniform range/offset alignment,
vertex attributes/stride, attachment count, texture dimensions, and copy layout.
Do not hardcode desktop counts or promise all float attachments are blendable.
A renderer chooses its format/effect variant before creating the frame plan.

Portable raster deliberately constrains several API mismatches:

- A sampled `TextureView` uses the original format/dimension and complete
  supported sampling range. An attachment view selects a legal mip/layer.
  Independently restricted sampled ranges and format reinterpretation are
  capabilities; WebGL 2 must not fake independent views by changing shared
  texture base/max-level state between incompatible bindings.
- Vertex formats, topology, index types, instance attributes, and sampler
  behavior have a reviewed portable set. Base-vertex and first-instance behavior
  are explicit capabilities. The initial portable draw contract uses zero
  values, mesh-local indices, and deliberate buffer slices, rather than an
  invisible CPU reindexing path.
- Backend copy restrictions, texture pitch/block alignment, and format
  compatibility are checked. An optional raster conversion is a declared GDI
  pass, not a hidden promise that every copy operation works everywhere.
- WebGL 2 general compute is unsupported. An ocean or particle effect can choose
  a raster ping-pong implementation or a CPU implementation; these are authored
  renderer variants with their own costs. Do not simulate compute/indirect work
  through transparent synchronous readbacks.

The current [WebGL 2 specification](https://registry.khronos.org/webgl/specs/latest/2.0/)
is an API constraint reference. Extension availability and the pinned Emscripten
surface must be checked during implementation; do not treat experimental WebGL
compute specifications as the deployed WebGL 2 baseline.

### Subgroup operations

Subgroup operations exchange or combine values among the invocations that one
GPU SIMD unit runs together. Vulkan calls the unit a subgroup, Direct3D 12 a
wave, Metal a SIMD-group and WebGPU a subgroup. Ludus does not admit them yet:
no profile reports a subgroup size, stage or operation set, and LUSL has no
syntax for them. Engine shaders must not depend on a subgroup width. No measured
workload needs them today, as the following cases show:

- The light-transformer encoder deliberately has no subgroup-width requirement.
- The tiled-NEE prefix loop accounted for at most 4.9% of a many-emitter frame
  ([profile](../development/render-graph-templates.md#profile-tile-preparation)).
- Ray-path capture's per-record atomic append is diagnostic-only.

[Issue 3226](https://github.com/The-Ludus-Project/Ludus/issues/3226) tracks
admission. Its trigger is a named workload that measures the cost these
operations would remove, such as the
[rough-pair exchange trial](https://github.com/The-Ludus-Project/Ludus/issues/2008)
or a GPU visibility/indirect proposal's compaction counter.

Admission must follow these rules:

- Query each operation category and stage separately. Vulkan 1.1 guarantees
  only the basic category in compute. Vote, ballot, arithmetic, shuffle,
  relative shuffle, clustered and quad operations are optional on every
  backend. WebGPU exposes subgroups only through its optional `subgroups`
  feature, which the pinned emdawnwebgpu port declares. WebGL 2 has none.
- Treat subgroup size as a reported range, not a constant. Vendors differ,
  and Vulkan size control, Direct3D 12 `WaveLaneCountMin/Max` and WebGPU's
  `subgroupMinSize/MaxSize` allow more than one size on a device. Algorithms
  must stay correct at every reported size and must not assume that a workgroup
  equals one subgroup.
- Operations combine only active invocations. Early returns, divergent branches
  and partial edge workgroups therefore change their results. A render-graph
  pixel callback runs after the generated entry point has dropped out-of-range
  and finished pixels, and an authored workgroup shape changes which pixels
  share a subgroup.
- Keep a workgroup-memory or atomic control path for unsupported categories.
  It must match the subgroup path's raw output, and adoption requires a timing
  gain beyond an A/A control on a physical adapter.

Thanks to Neil Henning for the query, guarantee and active-invocation model in
[*Vulkan Subgroup Tutorial*](https://www.khronos.org/blog/vulkan-subgroup-tutorial)
(Khronos blog, March 13, 2018), from its sections "How to Query for Subgroup
Support" and "Active Invocations are Happy Invocations", and for the
ballot/arithmetic stream-compaction example that motivates the compaction
trigger. The tutorial predates subgroup size control and WebGPU subgroups.
Ludus adds the size-range and fallback rules above.

A fixed width can also reject a capable device. In Jessica Hansen's account,
Unreal Engine 5.6.1's MegaLights required 32-lane waves, while Arm Mali GPUs
support 16. No part of the algorithm depended on 32 lanes, so lowering the
requirement to 16 was enough to run it on Mali. Admission therefore checks the
operations and widths that an algorithm actually uses, not one vendor's width.
Thanks to Jessica Hansen (Arm), *Enabling MegaLights on Mobile with Neural
Graphics*, Graphics Programming Conference 2026, slide 15 and its speaker notes.

## Resource and command contracts

Expose only the concepts needed by real consumers. This table describes target
concepts, not exact public symbol names. Current recording uses `CommandBatch`
and `OrderedGraph`; there is no general public `CommandEncoder` interface.

| Concept | Contract |
| --- | --- |
| `Device` and optional `Surface` | Explicit owner/session; surface images are borrowed frame attachments |
| `Buffer`, `Texture`, `TextureView`, `Sampler` | Immutable description and legal usage; mutable contents through scheduled writes/copies |
| `Shader` and `BindingLayout` | Validated target artifact and explicit layout identity |
| `BindingSet` | Immutable resource/range snapshot retaining its dependencies |
| `GraphicsPipeline`, optional `ComputePipeline` | Immutable shader/layout/state combination, independent of particular uniforms |
| `CommandEncoder` and pass encoders | Single owner, explicit begin/end, retained resource references, finish or discard |
| `SubmissionToken`, `UploadTicket`, `ReadbackTicket` | Explicit asynchronous state, owner identity, cancellation/loss semantics |

The old `PipelineDescription.Uniform` coupling ends at the compatibility facade.
A new pipeline specifies vertex inputs, topology, raster/depth/stencil/blend
state, sample count, attachment formats, layout, and shader versions. It does
not own a particular material's data. Viewport, scissor, and declared dynamic
buffer offsets are encoder data; target dimensions are not a pipeline key unless
an explicit specialization makes them so.

The target error vocabulary below describes distinctions the APIs must preserve;
individual headers define their actual status enums and output contracts.
Calls return an explicit status/result, with bounded diagnostics where supported.
Creation accepts a null output handle; Ready/Pending creates exactly one owned
incarnation, while validation/admission failure leaves it null and rolls back
private reservation. A published Pending incarnation consumes its generation
on cancellation/failure. No output overwrites a previously owned resource.
Separate Unsupported, InvalidDescription, InvalidHandle, InvalidState,
OutOfMemory, BudgetExceeded, Pending, and DeviceLost.

Descriptions and borrowed input bytes are consumed/copied before the call
returns, or the API takes an explicit ownership lease. A Pending result never
borrows the caller's stack, string, span, or editor memory. Callback storage is
bounded and engine-owned. Capacity exhaustion and integer/alignment overflow
are checked before creating partial backend state. Shipping checks retain
identity, range, capacity, and device-state validation; deeper hazard reporting
is a development layer. Diagnostics use `LUDUS_LOG_*` and cannot affect success.

Each asynchronous request carries its device owner, request/resource generation,
and operation identity. Completion publishes into a pre-reserved request record;
the owner drains it without reentrant device mutations. Configure or synchronize
the pinned API's callback mode explicitly, including spontaneous delivery.
Request bookkeeping outlives callback invocation, and stale delivery still
releases any callback-owned native result according to backend rules. Exhaustion
is rejected before launching the request; a mandatory completion cannot be
dropped like optional telemetry. Shutdown invalidates identities before teardown
and does not assume that cancellation prevents a late callback.

An encoder is a simple state machine:
`Recording -> Finished -> Submitted -> Retired`, or `Recording/Finished ->
Discarded`. It cannot be submitted twice in the initial contract. Nested passes,
commands in the wrong pass type, operations after finish, and failed-resource
binding return errors. GDI preflights declared plans and complete immutable draw
packets before execution, including WebGL requirements and bindings. Expert
direct calls validate each operation before issuing it. A later invalid direct
operation does not roll back earlier accepted WebGL calls; that path reports its
partial-work/failure state explicitly.

## Identity and physical lifetime

Use the following runtime identity rules for new public handles:
a typed owner token plus slot and non-wrapping generation, with null distinct
from a valid slot. Owner denotes the device registry lifetime, not its pointer.
Existing fullscreen IDs remain compatible. UUIDs identify content; they are not
GPU resource lookup keys. Keep hot slot metadata separate from diagnostic names
and creation records. Return IdentityExhausted/CapacityExceeded; never wrap or
silently evict a live slot.

Logical destruction prevents new handle resolution immediately. Physical
release requires **both** no retained CPU references and completion of all GPU
uses. The portable collector repeats dependency-release scans only while a
scan reclaims records, stopping at the first scan that changes no references.
Completion and pending native work are still polled on every collection call;
one call drains an eligible dependency chain without repeated idle pool scans.
A built packet, finished encoder, pending submission, binding set, and
readback request can retain a resource record before any submission token
exists. Therefore last submitted fence alone is insufficient. Each retaining
owner releases its references on discard, completion, or cancellation. Avoid
cycles: a view retains a texture, a binding set retains resources/layout, and a
pipeline retains its shader/layout; none retain their consumer.

An already accepted encoder keeps its retained records even if public ownership
is destroyed. Destroy cannot add new encoding through the stale handle. Handle
slots may be recycled only after their incarnation is safely detached and its
generation advanced; detached backend records/storage remain unreusable until
all leases and completion obligations end. The reference implementation can
retain the slot until physical retirement for simpler debugging.

On submit acceptance, assign an owner/queue-scoped monotonic `uint64` ordinal.
Its progress state is Pending, Complete, Failed, or DeviceLost; zero/foreign
owner is invalid, and ordinal exhaustion is explicit. A higher Complete ordinal
covers earlier accepted work on that ordered queue. Multiple physical queues,
when added, require one last-use token per queue unless a proven wait establishes
completion dominance. A displayed frame number, CPU fence, or queue-submit
return is not GPU completion.

| Backend | Initial completion lowering | Important limit |
| --- | --- | --- |
| Vulkan | Existing fences mapped to ordinals; timeline semaphores only when negotiated | Command/descriptor pools and staging cannot reset before completion |
| WebGPU | Queue work-done callbacks, coalesced at submission boundaries, generation-checked | Completion is asynchronous; buffer mapping has its own success/state |
| WebGL 2 | Sync after a submitted batch; zero-timeout polling on later event-loop turns, explicit flush where needed | Do not spin, wait with long timeouts, or substitute `glFinish` |

WebGPU's queue and mapping semantics are specified separately. A mapped
readback buffer proves that buffer is ready, not global queue completion. A
render pass has one usage scope, including resource-binding commands; do not
assume that only the final draw's active resources participate.
[WebGPU synchronization, mapping, and queues](https://www.w3.org/TR/webgpu/).

Presentation has a separate surface-generation obligation. Vulkan submission
completion does not establish present completion. Preserve the current per-image
semaphores and maintenance1 presentation fences during resize/shutdown;
timeline semaphores do not replace WSI binary acquire/present synchronization.
The [Vulkan swapchain semaphore guide](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html)
explains this distinction. Browsers control compositor presentation, so report
GPU completion and browser presentation availability separately; do not invent
an exact display-complete token.

On loss, invalidate device/surface generations, fail/cancel pending tickets,
stop new work, and run backend loss teardown. Do not convert failed work to
successful completion to satisfy a recycler. Content may recreate from recipes
in a fresh session, with fresh handles. Normal new-device shutdown can be
requested and polled while browser events continue; a main-thread destructor
must not wait for callbacks that require that thread. Preserve existing
`Shutdown` behavior while adding the new lifecycle, and keep the canvas/window
alive until the relevant teardown contract finishes.

### Reading native Vulkan object relationships

Thanks to Adam Sawicki's [Understanding Vulkan® Objects](https://gpuopen.com/learn/understanding-vulkan-objects/)
(GPUOpen, August 7, 2017) for distinguishing objects created or allocated by
the application, objects retrieved from a parent, and references recorded in a
command buffer. Use those distinctions when reviewing the Vulkan backend:

| Relationship | What to check in Ludus |
| --- | --- |
| A swapchain supplies its images; the backend creates their image views. | Destroy the views before the swapchain. Never destroy images returned by `vkGetSwapchainImagesKHR` individually. The headless frame image is created and owned by the backend, so it is destroyed explicitly. |
| An image view or descriptor refers to another resource. | A public handle can be invalidated while a retained view, binding set, or accepted batch still needs the backing record. Check the RHI retention chain and the relevant completion before release. |
| A command buffer comes from a command pool and can record references to resources. | Check command pool reuse and recorded resource lifetime against submission completion. For swapchain retirement also check the separate presentation obligation above. |

The [Vulkan object lifetime rules](https://docs.vulkan.org/spec/latest/chapters/fundamentals.html#fundamentals-objectmodel-lifetime)
and [swapchain rules](https://docs.vulkan.org/spec/latest/chapters/VK_KHR_surface/wsi.html)
are authoritative. The article shows the traditional render pass and framebuffer
objects used by Ludus's Vulkan lowering. Vulkan 1.3
[dynamic rendering](https://docs.vulkan.org/samples/latest/samples/extensions/dynamic_rendering/README.html)
can specify attachments at recording time without either object; it does not
remove resource lifetime or synchronization obligations.

## Memory uploads and readbacks

CPU allocation follows [Foundation memory policy](memory-management.md), using
existing fallible `Array`/`StaticArray` seams and explicitly reserved storage.
GPU allocation belongs to RHI. GDI manages budgets and schedules, without
assuming that FoundationMemory arenas are already implemented. Frame storage
resets only after its CPU packet jobs and GPU storage leases have retired.

General Vulkan resources use a **pinned private VMA adapter**. The
[3.5.0 release](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/releases/tag/v3.5.0)
includes GPUOpen's [buffer–image granularity fix](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/issues/517),
which corrects the free-space search when allocating buffers and optimal
images from the same device memory block.
Keep that allocation boundary rather than extending the legacy frame-target
allocation-per-resource helper into a second allocator. VMA returns explicit
errors and does not require
C++ exceptions; its implementation belongs in one private translation unit.
Respect memory requirements, dedicated allocations, heap budgets, and
non-coherent flush/invalidate alignment. Host allocation callbacks require a
separately verified Foundation-compatible failure/alignment contract.
[VMA integration](https://gpuopen-librariesandsdks.github.io/VulkanMemoryAllocator/html/quick_start.html),
[Vulkan allocation guidance](https://docs.vulkan.org/guide/latest/memory_allocation.html).

Do not put VMA handles/heaps in the common API. WebGPU/WebGL implementations
manage their own memory; expose logical sizes and estimates, marking physical
heap telemetry unavailable. Report requested bytes, logical live bytes,
allocated backing, retired-but-pending bytes, staging/readback bytes, and
backend-known budgets separately. Do not add suballocated payload to backing
and call the sum GPU memory usage. Streaming admission/eviction priorities
remain content policy.

Upload service accepts owned source blocks or immediately copies borrowed data
into a bounded staging ring. It schedules early, returns an `UploadTicket`, and
publishes destination use plus dependency information for pass imports. Distinct
states describe source bytes consumed, copy queued, and destination usable.
A consumer on the same queue can use a correctly ordered upload before host
completion; an asynchronous queue consumer needs an explicit wait/ownership
transfer. Recycle CPU staging only when the backend has consumed it or the GPU
copy completes, according to the actual API contract.

For small dynamic data, allocate aligned slices from retained upload blocks:
persistently mapped Vulkan memory where suitable, ordered WebGPU writes, and
WebGL uniform/vertex uploads to unoccupied ranges. Reuse binding objects with
dynamic offsets where legal; do not allocate a new descriptor for every object.
Validate maximum bound range separately from overall buffer size. Ring pressure
returns Backpressure or a budgeted growth request at a safe point; it never
silently overwrites in-flight bytes or grows in a warmed draw loop.

Keep streaming uploads **outside the transient render graph** initially. Import
one ready resource/dependency per consumed result; do not create one graph node
for every streamed block or hidden descriptor edit. This is a refinement from
Kapoulkine and Moore in the [reference review](rhi-gdi-gems-review.md).

Readback service schedules into staging, returns a ticket, and yields an owned
CPU result after completion and any required mapping/invalidation. Vulkan uses
host-readable staging; WebGPU uses copy-to-map-read staging; WebGL uses a pixel
pack/copy buffer and sync where supported, then retrieves bounded data. Browser
mapping remains asynchronous. Copy-out itself can cost time even after a fence.
No synchronous per-draw queries or readbacks in normal renderer behavior.
Cancellation removes the consumer but keeps physical staging retained until safe.

## Bindings shaders and pipelines

The [render graph authoring proposal](render-graph-authoring.md) adds an offline
graph/schema compiler and editor workflow above this boundary. It emits explicit
uses, reflected layouts and finite pipeline recipes through the existing graph
and pipeline-request seams. Shader configurations belong to the asset author;
resource connectivity cannot manufacture permutations. RHI retains sole ownership
of handle lifetime, hazard lowering and accepted-submission state.

Use explicit layouts and immutable binding snapshots. A recommended raster
scheme groups View/Frame, Material, and Draw data by update frequency, with
Draw data in uniform slices. These are renderer conventions, not three mandatory
sets in every pipeline. Compute and post-effects can have smaller purpose-built
layouts. Generated target mappings flatten logical groups to WebGL uniform
binding points/texture units and map them to Vulkan sets or WebGPU groups.
Sampled texture/sampler pairs must have a verified GLSL lowering; unsupported
pairing patterns fail the package build. Count actual per-stage requirements.

Keep frame descriptor pools separate from long-lived material sets on Vulkan.
Batch allocation/update work, bulk reset frame pools on completion, and preserve
binding/layout compatibility across pipelines. Never patch in-flight descriptors
or reuse a binding slot based only on a frame index. Material edits and texture
replacement publish a new binding snapshot; old packets use the old retained
version. Shader hot reload similarly builds new pipelines and atomically
publishes a ready compatible version at a frame boundary.

Select per-draw data with R11a dynamic offsets into a retained snapshot. Do not
use Vulkan push descriptors as a substitute for Direct3D 12 root parameters:
they rewrite a driver-versioned set on every draw. The
[binding review](rhi-gdi-gems-review.md#vulkan-bindings-and-per-draw-data)
records the source and when to revisit this.

A WebGL shadow cache belongs to its context and can cover program, VAO,
framebuffer, texture/sampler units, uniform ranges, blend/depth/raster state,
and dirty uploads.
Apply required state at a draw boundary and eliminate identical backend calls.
Use indexed slots/revisions, not a heap-allocated observer per uniform. Reset
known state on context recreation and invalidate touched cache categories if an
explicit foreign integration is ever allowed. Do not query GL to reconstruct
state per draw. **Large uploads still schedule before drawing**; state deferral
must not delay the bulk transfer work that should overlap GPU execution.

The [WebGL 2 draw-state measurement](../development/tools/web-browser-tests.md#webgl-2-draw-state-measurement)
records repeated calls and CPU encode time on the browser World viewport and
the packaged fullscreen consumer.

Keep the pinned offline shader chain: Slang to SPIR-V/WGSL and macOS MSL 2.3,
plus SPIR-V through SPIRV-Cross to GLSL ES 3.00. General packages add versioned
schema, source/tool hashes, target/profile/features, explicit entry names,
resource bindings/access, vertex/fragment interface, and layout identity. Native consumers do not need
host compiler tools at runtime. The helper already supports bounded raster and
buffer-compute reflection alongside the legacy one-uniform profile. Broader
package forms must continue rejecting every unverified layout.

Reflect the selected target and validate emitted artifacts, not only source
language declarations. Generate host upload structures/static layout checks or
explicit serializers; use a common layout only when proven identical across
targets. Names are authoring/debug metadata. Encoding uses numeric bindings and
validated layout IDs, with no shader-source parser or string lookup per draw.
Slang distinguishes types from their target/context-dependent layouts.
[Slang reflection documentation](https://shader-slang.org/slang/user-guide/reflection.html).

Pipeline requests are deduplicated by canonical field-wise keys containing
shader content/version, layout, fixed state, vertex interface, attachment formats,
samples, and specializations. Hash collisions compare the complete key. Do not
hash object pointers, padding, or a backend struct dump. A renderer draw packet
already holds a ready pipeline handle; it does not rebuild a key and create a
pipeline during draw encoding.

Request deduplication shares live pipeline objects within an RHI owner. A Vulkan
[`VkPipelineCache`](https://docs.vulkan.org/refpages/latest/refpages/source/VkPipelineCache.html)
instead lets the driver reuse work across native pipeline creations and can be
seeded from a previous run. Ludus currently passes `VK_NULL_HANDLE` for that
argument. When investigating cold startup, measure native pipeline creation
separately from shader artifact loading and request queueing before trialing a
driver cache.

Prewarm the finite technique variants required by installed content and graphics
settings, with a manifest of missing variants. Vulkan creation can run in
budgeted worker jobs with correct private cache synchronization; WebGPU uses
asynchronous creation when the pinned C API supports it; WebGL compiles on the
context owner and may use a verified parallel-compile extension. Offline source
compilation does not eliminate runtime driver pipeline compilation.

A Pending pipeline yields a predeclared compatible error/fallback technique or
an explicit skipped effect. A Failed required pipeline stops that content path
with diagnostics, never backend Auto fallback. The fallback must also exist and
be ready. Persist native driver caches only with validated identity/version and
bounded input; reject incompatible/corrupt caches and rebuild. Keep portable
technique manifests separate from driver blobs. Limit permutations before trying
to solve their explosion through more compilation threads.

## Pass declarations and deterministic compilation

The shipped [R3/R4 contracts](../development/fullscreen-rendering.md#ordered-raster-graphs-r3)
use complete retained packets and conservative whole-texture/whole-buffer hazards.
R10 implements selected attachment initialization and bounded offscreen resolves;
subresource hazard tracking, copy passes and physical aliasing remain target extensions. `CreateGraphTexture` acquires from a bounded whole-object
pool during setup; compilation validates and reports resource lifetimes, rather
than allocating transient storage from those intervals.

The first GDI execution API is an **ordered pass list with declared resources**.
That list is compiled as a graph for validation, dependencies, culling, and
lifetimes; no heuristic reordering is necessary. A renderer writes the intended
order. Reading a version produced only by a later pass is an error, not permission
to silently move the pass. Independent passes can overlap on the GPU where legal
without changing their authored CPU order.

Each pass has a stable name/source location, queue class, immutable owned packet,
explicit side effects, and resource uses. Buffer uses declare ranges; texture
uses declare mip/layer/aspect. Access modes distinguish read, write, read/write,
and relevant stage visibility: uniform, sampled, vertex/index, attachment,
storage, transfer, indirect, and present. Track hazards at actual backend
granularity; conservative whole-buffer tracking is acceptable initially, but
must be visible as such in diagnostics.

A logical compute pass initially contains one dispatch. Multiple dependent
dispatches require separate passes, or a later explicit internal use schedule
with synchronization; a broad StorageReadWrite declaration does not establish
ordering between them. Shader-local data races and workgroup barriers remain
kernel correctness responsibilities. Optional raster storage writes similarly
cannot rely on ordinary attachment draw order to synchronize arbitrary buffers.

Raster attachments specify format/view, extent, samples, Clear/Load/Discard,
Store/Discard, optional resolve, and depth/stencil read-only behavior. Every read
requires defined prior contents. Load requires a valid import/producer; discard
or partial write does not establish full initialization. These declarations
allow bandwidth savings, and the backend supplies required security
initialization rather than exposing undefined memory. Resolve is an attachment
operation where supported; do not always store a whole MSAA image and resolve
it later. Public subpasses are unnecessary for the first API.

Compilation proceeds through one inspectable implementation:

1. Validate requirements, handles/leases, descriptions, declared actual bindings,
   pass types, attachments, and capacity before executing anything.
2. Create logical resource versions. Read/write in-place access carries explicit
   RAW, WAR, and WAW dependencies against the same physical resource. A new
   version does not automatically allocate a new texture or remove hazards.
3. Verify producers and authored ordering. Reject incompatible same-pass uses,
   illegal feedback, cycles, and references to discarded/uninitialized contents.
   Reflection supplies binding types/visibility; it cannot discover every shader
   runtime access, so author declarations stay authoritative.
4. Mark roots: present, exported/history resources, readbacks, and explicit side
   effects. Cull only passes that contribute to none. Future-frame history writes
   are observable roots, even if this frame does not sample them.
5. Compute first/last uses and validate retained transient objects. The current
   setup-time pool matches complete descriptions and gates reuse on completion.
   Interval-driven allocation or heap aliasing would be separate extensions;
   fresh/aliased storage starts undefined.
6. Produce semantic dependencies and pass groups, including import and final-use
   obligations. The backend derives transitions from live uses and its tracked
   native state at encoding time. See [synchronization evidence](#synchronization-evidence).
7. Encode and submit, transferring leases to submission records. Commit the
   RHI's persistent state ledger only for accepted work. If execution has begun and
   fails, do not pretend that a partial plan rolled back; fault affected state or
   the session as required by backend error semantics.

No per-pass owning lambda may outlive captured stack references. Begin with
plain execution functions plus frame-owned packet data, explicit retention, and
an encoder limited to resources declared by that pass. Development validation
compares actual binds/commands against declarations, including extra WebGPU
bindings that contribute to its usage scope. Resolve handles once per packet
where possible, retaining all public boundary checks.

Packets expose their complete bindings and draw descriptions for preflight.
Execution functions traverse those validated packets; commands that need
additional resources or capabilities require rebuilding the plan. Backend
runtime errors can still happen after preflight and follow the partial-failure
rules above; validation is not a promise of transactional GPU execution.

Imported persistent resources carry known content validity, initial/final uses,
owner and pending dependency tokens. One owner-managed ledger connects graph
executions and direct submissions. A same-queue completion dependency can be
lowered without a host wait; native queue ownership still needs appropriate
barriers. History resources and double-buffered render targets are allocated
against completion, not `frameIndex % 2` alone. Plan-cache reuse is optional;
if later added, its key includes topology, requirements, layouts, attachment
compatibility, and external-state contracts, not just resolution.

### Concrete portable frame

| Ordered pass | Declared inputs | Outputs and required lifetime |
| --- | --- | --- |
| Scene | Uploaded geometry, View/Material/Draw bindings | Linear scene color cleared/stored; depth cleared and retained only as needed |
| Transparency | Scene color and depth as attachments, transparent packets | Same color loaded/stored; read-only depth; painter/depth ordering preserved |
| UI | Scene color as attachment, UI textures/packets | Linear color loaded/stored; painter order and linear blending preserved |
| Composite | Scene color sampled, acquired surface | Surface cleared/written with exactly one output encoding and handed to presentation |

Vulkan inserts the color-write to fragment-sample dependency and legal layout
transition. WebGPU closes the first rendering scope before sampling scene color
in a new pass. WebGL changes framebuffer and samples the offscreen texture in a
legal ordered draw. The graph exports why each dependency exists. It never
samples a texture while attaching it for conflicting write access. A compute
post-effect is a different selected variant, not part of the WebGL plan.

## Backend lowering and optional optimization

Semantic dependencies carry producer/consumer access, stages, subresources,
and execution placement. They are not Vulkan enums renamed into engine types.
Only the backend translates them to actual synchronization. Batch compatible
dependencies at the same boundary without broadening their scope unnecessarily.
RAW/WAW generally need memory ordering; WAR may need execution ordering only.
Queue submission order alone is not a complete Vulkan memory dependency.
[Vulkan synchronization examples](https://docs.vulkan.org/guide/latest/synchronization_examples.html).

| Backend | Lowering rule |
| --- | --- |
| Vulkan | Maintain one tested semantic mapper. Retain the Vulkan 1.1 barrier/render-pass path; negotiate synchronization2, timeline semaphores, and dynamic rendering as independent optional paths. Preserve narrow stages, correct layouts, queue ownership, load/store and WSI retirement |
| Direct3D 12 | Lower to transitions and UAV ordering on the direct command list for the admitted profile. Keep state promotion/decay at the native execution boundary. Dependent UAV accesses may require ordering even when the native state is unchanged |
| Metal | Use encoder boundaries and the selected hazard-tracking mode. Apply the synchronization required by explicitly untracked or externally shared resources |
| WebGPU | Use resource creation flags, legal scopes/pass boundaries, ordered queue operations, error scopes and asynchronous status. No fake explicit barriers, heaps, or queue families in the public API |
| WebGL 2 | Apply context state snapshots, legal FBO operations, copies/uploads and batch sync on its owner. Reject unsupported commands before execution. No desktop GL persistent mapping or memory-barrier assumptions |

Choose the existing legacy Vulkan lowering initially. If adopting an optimized
Vulkan baseline later, negotiate and test newer paths deliberately, then remove
an obsolete lowering only through a supported-device policy change. Permanent
duplication of two unmeasured implementations is a maintenance cost.

### Synchronization evidence

The Vulkan backend maps graph buffer uses to legacy stage and access masks in a
[private mapper](../../modules/graphics/rhi/src/internal/buffer_access_vulkan.h).
Tobias Hector's [*Simplified Vulkan Synchronization*, alpha.9](https://github.com/Tobski/simple_vulkan_synchronization/blob/a4c7ede63d29e2612d5ae1545d3b507c506fc5ed/thsvs_simpler_vulkan_synchronization.h#L866-L899)
informed the mapping boundary. Ludus supplies its own graph uses. The encoder
combines the destination scope with the resource's prior accesses and last writer
when recording the whole-buffer dependency.

`GraphReport` describes logical dependencies. The current encoder walks live
passes and asks backend helpers to lower their uses against native state. One
dependency can need several native operations, share an operation with other
edges, or be satisfied by attachment ordering or an API usage scope. A
read-to-read change of texture layout can still require a native transition.
Graph edges, encoded synchronization and submission completion answer different
questions.

R13a records opt-in observations at the existing Vulkan barrier call sites in a
[backend-private trace](../../modules/graphics/rhi/src/internal/synchronization_trace_vulkan.h).
It covers graph buffer and texture barriers, final role/state restoration, and
buffer upload, update and readback and texture transfer barriers. Each record
holds the emitted source and destination stage and access masks, the buffer
dependency range or the image layout pair and aspect/mip/layer span, and the
object's backend slot. Graph records also carry the GPU scope identity of the
following pass (graph pass index plus one), the graph resource, the frame
submission and the graph execution. The ordered encoder supplies that context
through a private
[lowering site](../../modules/graphics/rhi/src/internal/graph_lowering_site.h)
that other backends ignore. Transfer records name their own submission site and
keep the copied byte range separate from the dependency range: a readback copies
the requested bytes under a whole-buffer dependency. Storage holds 256 records
and counts later records as dropped. Disabled recording builds no records, and
recording never changes barriers, admission or resource state. Records describe
recorded commands; a failed submission does not remove them. Texture-creation
uploads, native interop, ray-scene builds, hosted surfaces and presentation are
not instrumented yet. WebGPU scope validation and Direct3D 12 UAV/state
transitions can supply their own evidence through the same test journeys.

The opt-in [buffer-range trial](../../modules/graphics/rhi/src/internal/buffer_range_vulkan.h)
keeps the whole-buffer plan as the control and the default. While a graph
executes, it tracks disjoint byte ranges of declared buffer uses, each with its
own prior accesses and retained writer. A new range starts from the buffer's
state before the execution's first narrowed use. A narrowed barrier covers only
the declared range and waits only for that range's prior accesses. Admission
already requires the declared range to cover every binding, vertex/index slice
and indirect command of the use. The buffer falls back to the conservative
whole-buffer barrier for a use without a range, a partial overlap with a tracked
range, and capacity exhaustion (16 buffers and 64 ranges per execution). Every
narrowed use also enters the whole-buffer state as a superset. Transfers, final
role restoration and later submissions therefore order against all prior
accesses. Each graph execution discards the previous snapshots and starts from
the whole-buffer state, and transfers and destruction forget the buffer. This
revalidates a snapshot after a direct update, readback or another submission.
Whole-resource version validation, culling, conservative texture state and
completion-based backing reuse are unchanged.

The [Vulkan trial test](../../modules/graphics/rhi/tests/synchronization_trial_vulkan_tests.cpp)
extends the ordered-compute fixture. Three counters share one storage buffer.
The graph advances one counter, then a disjoint counter, then the first counter
again (a dependent write in the same storage role). It then advances a third
counter through a use that partly overlaps the second, and generates an indirect
draw from the first. A readback, a direct update and a second graph cross
submission boundaries. The control and the trial must produce identical readback
bytes and pixels. The trace must show the disjoint write as a 4-byte dependency
without the earlier compute writer in its source scope. The dependent write keeps
that writer, and the overlap falls back to a whole-buffer barrier. The second
graph must start from the update's transfer write. Linux CI runs it on Mesa
lavapipe with synchronization validation and prints CPU encode time and GPU pass
duration for both modes. These lavapipe numbers are evidence, not a speedup claim.
Adopting the trial as the default still needs measurements on a named hardware
device. A reduced logical edge count alone establishes neither native ordering
nor a speedup.

Transient pooling reuses equivalent resource objects after all uses finish.
Native heap aliasing is a separate later feature: match memory requirements and
resource classes, order old/new users, issue backend-required alias transitions,
and initialize the new contents. Lifetime intervals on a CPU pass list are
insufficient once queues overlap. WebGPU/WebGL can pool objects without claiming
control over physical allocation aliasing.

### Attachment lifetime and pass groups

The shipped [R5 merging contract](../development/fullscreen-rendering.md#measured-pass-merging-r5)
is explicit opt-in through `GraphCompileOptions::MergeRasterPasses`; the default
keeps logical raster passes separate. It merges only compatible consecutive
passes while preserving draw order and legal resource scopes. Broader merging
with resolve or other attachment forms needs separate correctness and measurement
proof. One logical pass is not
necessarily one submission. Start with one graphics submission per rendered
frame plus budgeted upload work; split to feed the GPU sooner only when latency
and utilization measurements justify it. No fixed historical millisecond,
command-buffer, or submit count from a book is a shipping budget.

For a bounded attachment trial, use two compatible consecutive offscreen raster
passes that preserve color, with a depth clear in the first pass, a depth load
in the second, and an authored depth discard after the second. The physical
group must use the first pass's load/clear and the final pass's store for each
attachment. The compiler still validates every logical pass and its observable
outputs. Keep a scope boundary for feedback, a sampled or transferred attachment,
incompatible views/extents, intervening side effects, or a dependency requiring
a transition between draws. Start with the existing single-color, single-sample
shape. Resolves and multiple attachments keep the existing path until their own
cases are qualified.

Honor authored stores for imported, exported, history, readback, presented, or
otherwise externally accessible contents. Any later automatic store elision
requires a lifetime proof covering all live uses and external observers. An
attachment returned as a texture handle, or a pooled allocation, does not by
itself establish that proof. Pass-local storage is a separate capability from
completion-gated pooling and heap aliasing.

Run the two-pass fixture with merging disabled and enabled. Compare color
readback and verify that a later depth load after discard is rejected in both
modes. Add a preserved-depth case and a case that must retain a scope boundary.
Measure physical groups, GPU time and attachment traffic on a tile-based device
where hardware counters are available. Planned bytes and host encode time are
separate observations. Keep the unmerged path for each profile.

Renderer packets are compact contiguous data with stable pipeline/binding/mesh
references. Sort opaque objects within the declared pass by pipeline/material
with suitable depth buckets; preserve transparency, UI painter order, queries,
and side effects. Batch adjacent compatible UI draws and instanced geometry.
Add GPU culling/indirect submission as a compute-capable renderer path; it still
buckets by pipeline and retains direct raster fallbacks.

## Threads surfaces and rendering conventions

One owner thread controls startup, surfaces, submission, state-ledger updates,
loss, and retirement. It remains the browser main/context thread initially.
Jobs can extract immutable scene packets, prepare uploads, and request pipelines
through bounded queues; publication establishes CPU synchronization, separately
from GPU completion. Creation mutations do not race frame encoding.

Native parallel recording is optional. The compiler fixes execution order and
initial states before jobs start; each worker receives a disjoint packet and
private recording pools per completion domain. Vulkan command/descriptor pools
are never concurrently mutated or reset before GPU completion. Join finished
buffers in deterministic order and submit through the owner. Small passes remain
serial. Measure worker idle time, command memory, join cost, and input-to-display
latency as well as throughput; extra buffering is not automatically a win.

A surface publishes acquired extent, format/encoding, sample count, transform,
and generation. Surface attachments cannot escape their acquired frame. Resize
invalidates extent-dependent pools/plans and reacquires images; pipeline rebuild
is required only for format/sample/layout/specialization changes. Preserve the
current facade's restart-on-format-change contract until its replacement is
implemented and documented. Suspended/zero-size surfaces skip acquisition and
drawing; they do not require zero-size GPU textures. Browser composition clears
or replaces drawing buffers, so history uses engine-owned textures.

Desktop presentation waits for vertical sync with two images and two frames in
flight on every backend. A third FIFO image adds up to one refresh of queued
latency, so request it only for a measured throughput need, such as the
[Android baseline](../development/mobile-support-plan.md). A frame acquires its
surface image when it opens and records one submission. Moving acquisition after
offscreen work waits on the acquisition-wait measurement in
[#2978](https://github.com/The-Ludus-Project/Ludus/issues/2978). Tearing and
mailbox modes stay unsupported until an app selects them through a presentation policy.
Present only from the platform's present layout or state.

Set `DeviceDescription::ShouldCollectPresentationFeedback` before device
creation. On the owner thread, poll `GetPresentationFeedback` with the surface
and its one-based `SurfaceInfo::SubmittedFrames` ordinal. Zero selects the
latest submission. A skipped acquisition leaves that ordinal unchanged.
Poll a pending ordinal again on later frames. The most recent 32 submissions
share a bounded history per surface. A resize or swapchain replacement starts
a new sequence and discards old samples. Destroying the surface invalidates
its handle. Keep sequence and submission together when recording results.

Only `Available` carries a display time in FoundationTime nanoseconds.
`Pending` awaits a result, `Dropped` means the backend reported a skipped
image, and `Failed` indicates a query or conversion failure. `Unavailable`
covers disabled, unsupported, missing and expired observations. No path
substitutes a CPU return time or GPU completion. The refresh interval can be
known independently. Zero means unknown. For reported variable refresh the
interval is the minimum and `IsVariableRefresh` is true.

- Metal reads [drawable presented time](https://developer.apple.com/documentation/metal/mtldrawable/presentedtime)
  in the presented handler. A zero result there means a dropped drawable.
  Each request pairs [Core Animation host time](https://developer.apple.com/documentation/quartzcore/cacurrentmediatime())
  with bracketed FoundationTime readings to account for sleep. The window's
  screen supplies the minimum and maximum refresh intervals.
- D3D12 matches the flip chain's last present ID with
  [DXGI frame statistics](https://learn.microsoft.com/windows/win32/api/dxgi/ns-dxgi-dxgi_frame_statistics).
  It converts QPC only when the sync and present refresh counts match.
  The monitor mode supplies a nominal integer frequency. It cannot establish
  variable refresh or fractional rates.
- Vulkan requests [EXT timing](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_present_timing.html)
  with present ID 2 and calibrated timestamps. It chooses first pixel visible
  or, if absent, first pixel out (start of scanout). It uses a monotonic time
  domain directly. Otherwise it pairs the
  [stage-local domain](https://docs.vulkan.org/refpages/latest/refpages/source/VkSwapchainCalibratedTimestampInfoEXT.html),
  the only one the extension requires, with the monotonic clock and converts each
  result. A pairing uncertainty above 50 µs leaves the time unavailable. [GOOGLE display timing](https://docs.vulkan.org/refpages/latest/refpages/source/VK_GOOGLE_display_timing.html)
  supplies actual presentation time and refresh duration as a fallback.
  Missing extensions, incompatible clocks and full queues leave an observation
  unavailable. No target time is scheduled.
- WebGPU, WebGL 2, headless and offscreen targets have no display feedback.
  The Editor's hosted viewport passes an image to a compositor and reports
  `Unavailable` for application scanout.

See the [native pacing measurements](high-resolution-time.md#native-frame-pacing).

The [presentation review](rhi-gdi-gems-review.md#presentation-queue-depth-and-surface-acquisition)
records the sources and triggers.

Choose canonical shader clip coordinates with Y up and depth in `[0, 1]`, and
pixel rectangles with a top-left origin. WebGL lowering converts depth to its
clip range; viewport/scissor/winding and render-target sampling transforms are
explicit per backend. Do not blindly flip every texture or double-transform
compiler-adjusted output. Imported image origin is package metadata. Verify
ordinary sampling, render-to-texture sampling, front face, depth, readback row
order, and viewport/scissor through diagnostic scenes on every backend.

Keep linear light through scene rendering/blending. Declare texture encoding,
attachment conversion, output color space, and canvas alpha/premultiplication
separately. An sRGB presentation color-space label does not make a UNORM
attachment blend in linear light. For a browser UNORM final target, composite UI
into the linear offscreen color and encode once in the final output shader;
otherwise blending UI after encoding would be wrong. Use a verified sRGB
attachment conversion when available, with no duplicate shader encoding. HDR,
wide gamut and surface transforms are future negotiated output policies, not
implicit consequences of backend selection.

## Debugging and measurement

Every resource, pipeline, pass, encoder, upload and submission gets a stable
numeric identity and optional bounded name/source context. Report the offending
pass, handle owner/generation, actual versus declared use, prior writer, format,
layout, and completion obligation. Store native errors alongside engine status
rather than flattening every failure to a generic rendering error.

The current `GraphReport` exposes authored/culled passes, dependency reasons,
resource versions/lifetimes, raster groups and logical plan/buffer/texture byte
counts. These are not driver allocations or physical backing estimates. The
[R5 guide](../development/fullscreen-rendering.md#measured-pass-merging-r5) owns
report definitions and measurement limits.

Correlate backend observations with the logical report as described in
[synchronization evidence](#synchronization-evidence). Other useful diagnostic
data includes binding layouts, pipeline keys, pool assignments, upload/readback
traffic, pending retirements, and surface generation. Normal logging and
profiling may drop optional records under pressure. Record diagnostic loss and
never crash device work because a
name, capture, or telemetry allocation failed. Do not build a custom capture
viewer before existing logs/artifacts answer the needed questions.

`GraphCompileOptions` independently controls culling, merging and
[Metal worker recording](../development/fullscreen-rendering.md#metal-worker-recording-r15a).
One physical queue and separate resource backing remain structural bounds. Future investigation modes can include
fresh transient resources and disabled state-cache elision. All modes still produce valid dependencies and initialization.
A graph dump maps execution functions back to setup sites. Debug changes can
hide timing or lifetime bugs, so compare the original optimized plan as well.
Epic's [RDG debugging documentation](https://dev.epicgames.com/documentation/en-us/unreal-engine/render-dependency-graph-in-unreal-engine)
illustrates why deferred execution needs those controls; this design adopts the
principle without requiring Unreal's framework.

Use Vulkan validation including synchronization validation, GPU debug markers,
and RenderDoc/vendor captures where the actual platform supports them. Browser
validation/error scopes, program logs and extension-based timers complement
image tests. GPU timestamps are optional: report clock domain/availability and
browser precision, never substitute CPU encoding time or zero for unavailable
GPU duration. Do not compare unrelated queue clocks without calibration.

## D3D12 Metal and compute expansion

The current macOS Metal backend implements the same bounded device, raster,
lifetime, ordered graph, buffer-compute and merging profiles as Vulkan, within
its enabled capabilities. The [public rendering guide](../development/fullscreen-rendering.md#macos-metal)
owns setup and platform limits. The [Direct3D 12 backend](windows-direct3d12.md)
has its own admitted profiles, including
[buffer compute and ordered graphs](windows-direct3d12.md#compute-and-ordered-graphs-d4b).
Their binding systems, residency, heaps, native barrier choices, command allocator
reuse and completion mechanisms stay private. Future backend conformance must prove all common semantics before the renderer uses it.
D3D12 allocator reset requires completed GPU uses, and Metal resource
synchronization depends on its selected API and hazard mode; portable dependencies
remain meaningful in both.
[Microsoft allocator lifetime](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12commandallocator-reset),
[Apple resource synchronization](https://developer.apple.com/documentation/metal/resource-synchronization).

CUDA and other compute infrastructures are **future execution domains**, not
raster backends that implement empty graphics methods. Keep the current API
surface-free where possible, but do not implement a universal GPU interface now.
When a compute consumer arrives, extract the genuinely shared buffer/range,
capability, lifetime and completion vocabulary into a small common module;
implement kernel artifacts/arguments/streams in its compute executor. There is
no promise that a Slang raster package automatically becomes a CUDA kernel, or
that CUDA and graphics workloads share storage merely by running on one GPU.

The [native texture sharing contract](../development/fullscreen-rendering.md#native-texture-sharing)
provides retained same-logical-device, same-queue color reads and admission of an
existing Metal/Vulkan device. It is independent of external compute and does not
complete cross-device external memory/semaphores or R14's multi-device scope.

A later GDI external-compute node imports declared inputs/outputs and completion
obligations. Native zero-copy interop is a separate bridge requiring matching
physical-device identity, compatible export/import handle types, layout/format,
allocation/dedicated requirements, OS handle ownership, semaphore protocol,
and explicit release/acquire of ownership. Keep resources retained across both
APIs. Unsupported interop uses an explicitly scheduled host copy or an alternative
kernel path, with its cost visible. Browser WebGPU/WebGL have no ordinary
CUDA memory-import path to expose. NVIDIA documents device UUID matching and
external memory/semaphore interoperability.
[CUDA interoperability](https://docs.nvidia.com/cuda/cuda-programming-guide/04-special-topics/graphics-interop.html).

## Implementation phases and acceptance

All initial bounded profiles are implemented. Phase completion does not claim
that every broader target contract in this document is available.

| Phase | Shipped baseline | Contract and acceptance owner |
| --- | --- | --- |
| R0 Contracts | Copied requirements, explicit device/target owners, required/preferred workload admission, reference lifecycle validation, copied enabled profile/format constraints and compatibility facade | [Explicit device ownership](../development/fullscreen-rendering.md#explicit-r0-device-ownership); general slot/generation identities arrived with R1/R2 |
| R1 Portable resources | Typed resources, reflected immutable bindings/pipelines and indexed/instanced raster; renderer L1–L3 extend attachments, depth and sampled formats | [Portable raster](../development/fullscreen-rendering.md#portable-raster-r1) and linked renderer extensions |
| R2 Lifetime services | Completion tokens, retained batches/records, buffer upload/readback rings, private Vulkan allocator and canonical pipeline requests | [Lifetime services](../development/fullscreen-rendering.md#lifetime-services-r2) |
| R3 Ordered graph | Authored order, in-place versions, RAW/WAR/WAW reports, roots/culling, completion-gated object pool and attachment lowering | [Ordered graphs](../development/fullscreen-rendering.md#ordered-raster-graphs-r3) |
| R4 Buffer compute | Single-queue storage buffers, reflected dispatch, indexed indirect draw and authored CPU/direct variant | [Compute and indirect rendering](../development/fullscreen-rendering.md#buffer-compute-and-indirect-rendering-r4) |
| R5 Measured optimization | Opt-in raster merging, independent culling/merging controls, paired benchmark and image comparison | [Measured pass merging](../development/fullscreen-rendering.md#measured-pass-merging-r5) |

### Baseline and evidence record

The initial milestone series ends with [R5, PR 189](https://github.com/The-Ludus-Project/Ludus/pull/189),
merged at `859d02d`; its evidence reconciliation used repository revision `5659894`.
[R0 negotiation, PR 201](https://github.com/The-Ludus-Project/Ludus/pull/201), subsequently
merged at `fb6842c`, adds copied enabled limits, format/use constraints and
required/preferred admission. The follow-up roadmap was assigned against comparison revision `0344d67`;
current statuses and evidence are recorded below. R6 was merged in
[PR 215](https://github.com/The-Ludus-Project/Ludus/pull/215); R7 in
[PR 216](https://github.com/The-Ludus-Project/Ludus/pull/216). R8 is submitted in
[PR 219](https://github.com/The-Ludus-Project/Ludus/pull/219).
R5 source revision `e4a6b7a83ef9a1572e77c92af55ca57c681c5b98` passed all 28
executed CI checks, including native/browser builds, sanitizer and static-analysis
checks, installed/relocated SDK consumers and packaged browser rendering tests.
The [device lifecycle tests](../../modules/graphics/rhi/tests/device_tests.cpp),
[raster tests](../../modules/graphics/rhi/tests/raster_tests.cpp),
[render tests](../../modules/graphics/rhi/tests/raster_render_tests.cpp),
[compute tests](../../modules/graphics/rhi/tests/compute_tests.cpp) and
[installed raster consumer](../../tests/sdk_consumer/raster.cpp) are reproducible
acceptance sources, not substitutes for target-hardware qualification.

The [rendering guide](../development/fullscreen-rendering.md#paired-native-measurements)
owns diagnostic workloads, reproduction commands and the paired R5 measurements.
Use the toolchain pins in `config/tool_versions.json`, `config/web_toolchain.json`,
`config/shader_toolchain.json` and `config/spirv_cross_toolchain.json` at the
comparison revision. The headless Metal runs establish a workload-specific CPU
benefit with identical full images and logical byte counts. GPU duration,
input-to-display latency and driver allocation/backing measurements are
unavailable and recorded as such. Software Vulkan/browser correctness evidence
does not establish physical GPU performance or complete Wayland/hosted-iframe
qualification.

This bounded baseline is ready for selected trials from the
[research queue](rhi-gdi-gems-review.md#research-after-the-initial-implementation).
Before each trial, pin its comparison revision, backend/profile, workload and
reproduction command; retain the original path and report unavailable measurements
explicitly. Reading a source does not adopt it. Adoption needs a consumer,
correctness evidence and measurements relevant to the proposed benefit, with
maintenance cost assessed. API/specification checks remain normal implementation
work; the queued conference/journal sources are not prerequisites for this baseline.

### Remaining work and decision gates

R0 capability, format and limit negotiation is implemented. The remaining
one-device/surface scope, resource table bounds and restricted operations are
assigned below. R6 implements configurable, budgeted storage, and R7 provides
measurement and qualification tooling with explicitly open host acceptance.
R8 adds mutable transfers and incremental initialized mip primitives; partial
sampling is supplied by implemented R9a; R9 also supplies its documented texture
types and formats. R11 adds the bounded binding and table profiles below; R12–R17 retain their
separately tracked subprofiles, and R18 is implemented. They extend the shipped
R0–R5 profiles rather than reopening their original acceptance.

<a id="follow-up-milestones-r6r17"></a>

#### Follow-up milestones R6–R18

This is the canonical RHI/GDI milestone assignment. The scope is device APIs,
GPU resources, shader interfaces, command execution and graph services. Scene
import, asset decoding, materials, visibility algorithms, animation, lighting,
and path-tracing estimators belong to their existing owners. Low-level tests
may supply prepared scene-sized geometry, textures and command streams without
requiring those higher-level systems to be implemented first.

| Milestone | Deliverable | Dependencies | Acceptance gate |
| --- | --- | --- | --- |
| **R6: scalable resource and plan storage (Implemented)** | Replace fixed general-resource/backend tables and GDI graph/batch storage with stable, budgeted capacity. Negotiate configured maxima before Ready; grow backing between frames, without changing published limits or allocating during command execution. Keep the fullscreen facade's separate compatibility bounds. | R0/R1/R2/R3 | Exceed the historical 64 records per kind, 16 resources/32 passes per graph, 256 draws per retained batch/graph and 1024 draws per frame in independently budgeted fixtures. Include at least 72 small resident textures and 405 prepared draw packets. Test stable handles through growth, allocation rollback, checked capacity arithmetic, generation exhaustion, pending/detached/in-flight retention and loss/restart. Optional RT0 now uses stable pages with independently configured ray resource and instance counts; [renderer L5.1](renderer-systems.md#l51-budgeted-scene-capacity) owns its integration and capacity evidence. Counts prove capacity, not full reference-scene performance. |
| **R7: GPU measurement and qualification (Measurement/workflow implemented; host gates open)** | R7a: optional GPU timing and actual allocation/retirement telemetry, with logical, API-allocated and physical/resident bytes distinguished. R7b: named physical-GPU and host/surface qualification records. R7c: prepared reference-scene resource/command qualification, including large textures, hundreds of draws, thousands of instances and measured peak memory. | Existing R2/R3/R5; extend telemetry for each later milestone | Query lifecycle, clock domains, precision/disjointness, reporting overhead and unavailable results are explicit. CPU acquire/encode/submit time is not GPU duration or display latency. Qualification records pin hardware, workload and enabled profile, include resize/loss and selected Wayland/hosted-browser journeys, and report measured CPU/GPU distributions and peak memory. Unavailable physical residency/display observations are not invented; their qualification remains open. |
| **R8: mutable transfers and residency primitives (Implemented, RGBA8 transfer profile)** | R8a: existing-buffer updates and bounded 2D texture upload/update/copy/readback. R8b: incremental initialized mip residency and staging budgets with explicit source ownership, completion and cancellation. | R8a: R6 plus existing R2/R3; R8b initialization: R8a; sampling partial residency: R9a initialized-view contracts; use R7 evidence | Round trips, offset/pitch/range checks, partial initialization, RAW/WAR/WAW and cancellation/pressure/loss tests. Mutation must reject, order or rename around retained/in-flight uses; never overwrite host-visible GPU data still in use. Reuse staging only after actual completion. Later texture types/block formats extend these checks in R9. Residency here does not promise sparse GPU memory or consumer eviction policy. |
| **R9: texture types, formats and views (Implemented, sampled color/BC profiles)** | R9a: partial sampled views/mip/layer/aspect ranges and uploaded HDR formats. R9b: arrays/cubemaps. R9c: 3D textures and compressed formats, each with explicit enabled format/use support and target reflection. | R6/R8a; partial views initially use conservative R3 hazards | Validate block-edge layouts, mip/slice bounds, cube orientation, 3D addressing, initialized sampling and retained view lifetimes. Installed SDK pixels/readback qualify every claimed backend/profile. Unsupported format/use combinations reject explicitly; array/cube/3D and compression capabilities are independent. |
| **R10: attachment extensions (Implemented, bounded offscreen profiles)** | R10a: multiple color attachments, sampled depth and stencil. R10b: MSAA/resolve. R10c: partial attachment views and extended GDI load/store declarations. | Existing R1/R3 plus R6; R9a/view aspects for sampled depth and R10c; no dependency on all texture types or transfers | Validate per-format/sample limits, attachment compatibility, resolves, depth/stencil behavior, feedback and undefined loads. Prove graph/direct image agreement, loss/resize retirement and authored alternatives. Conservatively track full-resource hazards until R13a; stencil, attachment counts and MSAA are separate capabilities. |
| **R11: scalable binding and optional bindless (Implemented, bounded binding and table profiles)** | R11a: descriptor arenas and dynamic offsets. R11b: reflected binding arrays and separately enabled descriptor indexing/bindless, with explicit reachable-resource declarations and completion-gated reuse. R11c (Implemented): wider fixed color texture/sampler/buffer descriptor kinds, separately enabled bounded runtime texture arrays, logical partially populated tables with retained fallback descriptors, and safe publication of replacement snapshots after earlier binds/submissions. Native in-place UPDATE_AFTER_BIND semantics are not claimed by this immutable snapshot profile. Each operation retains its documented backend and descriptor budgets. | R11a: R6 and existing R1/R2; R11b: R11a plus verified target reflection/capabilities; R9 only for new texture types/views | Alignment/range checks, descriptor exhaustion/rollback, in-flight replacement and stale index tests. Arrays do not imply runtime-sized/non-uniform indexing or update-after-bind. Retain all declared reachable resources; unsafe or undeclared access rejects. Compare binding CPU cost and retained memory through R7. Bindless is optional and does not remove table/memory budgets. |
| **R12: expanded compute and indirect commands** | R12a (Implemented): indexed/non-indexed indirect arguments with enabled offsets, bounded ordered command counts/strides and indirect dispatch. R12b (Implemented): raster-stage storage buffers and write-only D2 storage textures through explicit graph declarations. R12c: optional native multi-draw/GPU-provided draw counts. Preserve R4's bounded indexed-indirect path. | R12a/R12c: R6 and existing R4/R3; R12b: R6 and target shader reflection, plus R9 only for new texture/view types; bindless and mutable transfers are not prerequisites | Validate argument ABI/alignment/count/stride and enabled offsets, producer-to-command/shader dependencies, zero work and overflow. GPU-produced command fixtures match direct draws without reading counts back to the CPU. R12c reports native support separately from CPU loops over indirect commands. Retain a bounded single-command path and authored WebGL CPU/direct alternative. Visibility/compaction algorithms remain renderer policy. |
| **R13: finer GDI hazards and transient aliasing** | R13a: [observe lowering, then trial buffer ranges](#synchronization-evidence) before texture mip/layer/aspect tracking. R13b: transient backing/heap aliasing with explicit initialization and lifetime intervals. | R13a: R6 and existing R3; incorporate R8–R10/R12 uses when those profiles exist. R13b: R13a plus RHI allocation/alias capabilities and R7 memory evidence | Adversarial overlapping ranges/views, cross-frame imports, alias transitions/reuse, RAW/WAR/WAW, feedback and undefined loads. Aliasing excludes imported/persistent/in-flight backing unless ownership and last use explicitly permit it. Reject invalid plans before side effects. Compare images/synchronization with whole-resource, non-aliased execution and measure peak API-allocated memory. |
| **R14: independent devices and surfaces (R14a Implemented; R14b implemented, native evidence pending; R14c implemented, native evidence pending)** | R14a (Implemented): raw native adapter catalogs separated from enabled profiles, with explicit adapter selection. R14b (implemented on Metal, Vulkan, Direct3D 12 and WebGPU; Vulkan and Direct3D 12 hardware evidence pending): multiple surfaces per device with independent resize, loss and presentation retirement. R14c (implemented on Metal, Vulkan, Direct3D 12, WebGPU and WebGL 2; Vulkan and Direct3D 12 hardware evidence pending): multiple device owners with per-owner registries/completion and independent loss. | R6 plus existing R0/R2 ownership; independent of aliasing, bindless and GPU-driven commands | Concurrent owners, stale/cross-owner rejection, independently resized/lost surfaces, pending browser callbacks and separate render/present completion. One owner's failure must not corrupt another. Preserve the single-owner facade. A separate GraphicsDevice module remains an ownership decision, not a duplicate registry. |
| **R15: parallel recording and multiple queues** | R15a: native worker-owned recording/pools, deterministic owner-thread submission. R15b (Implemented on Metal): optional queue domains, async compute, per-dependency waits and completion joins; Vulkan/Direct3D 12 queues are follow-ups. Preserve the [serial, single-queue control](#schedule-comparison-for-r15). | R15a: existing R2/R3 plus R6 and R7 evidence. R15b: existing R3/R4 plus R6/R7 and explicit per-queue state/completion; R8a for transfer queues. Neither requires R12, R13b or R14; R13a is an optimization for overlap, not a correctness prerequisite | Worker/pool ownership, cancellation/loss, delayed completion and cross-queue RAW/WAR/WAW under stress. Whole-resource synchronization remains a legal conservative baseline. Validate ownership transfers and wait graphs without deadlocks; retain all backing until every participating queue completes. Prove image agreement and measured join/submit cost, tail latency and overlap memory. |
| **R16: ray-tracing resource foundation (R16a/R16b Implemented)** | R16a (Implemented): native acceleration-structure handles, static triangle BLAS/TLAS builds, instances and scratch sizing. R16b (Implemented): supported update/refit and compaction into new incarnations. R16c: independent procedural bounds and vertex-motion profiles with explicit build inputs and limits. Motion instances remain planned. Declare build/read/copy uses in GDI and completion-gated retirement. | R6 plus existing R0/R2/R3 buffer/lifetime contracts; R8 for mutable input journeys; R7 for qualification. No scalable descriptors, bindless, aliasing, multi-device or multi-queue prerequisite | Input role/usage, size/alignment and build/update limits are explicit. Test rollback, invalid geometry, retained geometry/scratch/instances, topology-change rejection/rebuild, stale handles, loss and compaction retirement. Initial R16a can use immutable uploaded buffers. Build/lifetime completion does not claim traversal correctness: build-to-query and hit/miss qualification are completed jointly with R17a. |
| **R17: ray queries and ray pipelines (R17a/R17b Implemented)** | R17a (Implemented): reflected acceleration-structure binding and compute-stage ray queries/intersectors. R17b: independently supported dedicated ray pipelines, trace commands and shader/function tables. R17c: reflected compute traversal of procedural bounds and moving triangles, gated with R16c. Broader query stages remain planned. | R17a: R16a and existing R4 compute/reflection; extend ordinary R1 binding for acceleration structures. R17b: R16a and a verified backend/toolchain pipeline profile. R11, R12c, R13b and R15 are not prerequisites | Independent triangle intersection fixtures verify hit/miss, ray intervals, transforms, IDs, masks and admitted opacity behavior. Validate build-to-read synchronization, shader interfaces, table ranges, payload/recursion limits where relevant and in-flight replacement. Native query support never implies dedicated pipeline support. Test every claimed lowering; unsupported backends reject or use an authored raster alternative. Shading/denoising/path-tracing algorithms remain outside RHI/GDI. |

| **R18: reference-scene texture and resource profiles** | R18a (Implemented): original BC5_UNORM two-channel sampled D2/array/cube uploads and views, including independently negotiated native unaligned base edges. R18b (Implemented): enabled texture width/height negotiation beyond the historical 4096 ceiling. R18c (Implemented): enabled buffer/complete-upload and compute-storage ranges, sixteen-slot binding metadata with per-stage count admission, and independent backend array/volume limits. | R18a/R18b: existing R0/R6/R9; R18c: R0/R6 and existing R4/R8, with R12 only for new operations; R7c for scene qualification | BC5 block/pitch/mip/slice validation, capability rejection and retained-view lifetime; installed SDK pixels prove both channel palettes, zero blue and opaque alpha. Required/preferred dimensions use enabled device/context and per-format/use limits, not raw adapter claims. Include 8240-wide prepared textures, exact-limit/over-limit rejection and checked byte budgets without implicit resizing/transcoding. Larger limits require explicit admission, arithmetic/rollback and producer/consumer fixtures; no limit is raised solely to silence a failure. |

R6 storage and R7a measurement support are implemented; R7b physical Vulkan/Wayland
and deployed physical-browser journeys remain open. See the
[R7 usage and named qualification evidence](../development/fullscreen-rendering.md#gpu-measurement-and-qualification-r7).
[R8a transfers and R8b mip initialization/staging budgets](../development/fullscreen-rendering.md#mutable-transfers-and-mip-initialization-r8)
are implemented for the RGBA8 transfer profile. R8b initializes mips incrementally
and gates the existing full-resource view until all mips are defined. R9a adds sampling of initialized subsets through partial color views; its
[texture contract and SDK journey](../development/fullscreen-rendering.md#texture-types-formats-and-views-r9)
record the enabled dimensions, compression profile and backend limitations. R10 adds [bounded attachment extensions](../development/fullscreen-rendering.md#attachment-extensions-r10).
R11a/R11b are Implemented in [PR #239](https://github.com/The-Ludus-Project/Ludus/pull/239), with the
[binding profile and SDK/CI evidence](../development/fullscreen-rendering.md#scalable-bindings-and-optional-bindless-r11)
recording dynamic offsets, fixed native texture arrays and independently enabled non-uniform indexing.
R12a reuses R4 and R15a reuses R3 without waiting for the texture/attachment
series. R14 is a separate ownership
track. R16a/R17a provide an early native RT query track; scalable bindings,
native ray pipelines, compaction and async queues do not block that baseline.
Numbers identify scope; only the subprofile prerequisites define order.

A dependency on an interface extension does not require every optional
subprofile of that milestone. Later resource types add their own reflection,
hazard and lifetime cases to the existing tests. Fine-grained synchronization,
bindless, aliasing and queue overlap must retain conservative reference paths.
RHI exposes validated operations; GDI schedules their declared uses. It does not
silently supply renderer visibility, material, lighting or streaming-priority
algorithms.

Each named subprofile is tracked separately as **Planned**, **In progress**,
**Implemented** or **Qualified**, with PR/revision, backend/profile matrix and
evidence links. R6 is Implemented with the
[storage contract and SDK fixture](../development/fullscreen-rendering.md#scalable-resource-and-plan-storage-r6);
R7a is Implemented and R7b physical host gates remain open. R8a and R8b's
initialized-mip/staging primitives are Implemented with their
[transfer contract and SDK journey](../development/fullscreen-rendering.md#mutable-transfers-and-mip-initialization-r8);
R9a/R9b/R9c and R10a/R10b/R10c are Implemented with explicit backend profiles;
[the R10 contract and SDK journey](../development/fullscreen-rendering.md#attachment-extensions-r10)
record MRT, private aspect loads, stencil, color resolves and selected attachment initialization.
R11a/R11b are Implemented with the bounded backend matrix and correctness evidence
linked above. R11c is Implemented in [PR #266](https://github.com/The-Ludus-Project/Ludus/pull/266)
with the independently enabled table profiles documented in that same contract;
physical-host qualification remains R7b/R7c. R12b is Implemented with the
[raster-storage contract and evidence](../development/fullscreen-rendering.md#raster-stage-storage-buffers-and-textures-r12b):
vertex storage reads, fragment storage writes and write-only RGBA8/RGBA16F D2
storage textures in fragment and compute stages, declared in ordered graphs, with
WebGL 2 reporting the profile unavailable. Read/write storage textures, mips,
arrays and finer-grained hazards are not part of R12b. R12a is Implemented with the
[indirect command contract and evidence](../development/fullscreen-rendering.md#expanded-indirect-draws-and-dispatches-r12a):
GPU-written indexed and non-indexed draws with enabled first-index/base-vertex/
first-instance offsets, up to 64 ordered commands per packet at an explicit
stride, and indirect dispatch, again with WebGL 2 reporting the profile
unavailable. Native multi-draw and GPU-provided counts remain R12c. R16a/R17a are
Implemented with the
[acceleration-structure graph contract and evidence](../development/fullscreen-rendering.md#acceleration-structure-builds-and-graph-reads-r16ar17a):
the [RT0 static native-query profile](renderer-systems.md#l6-implemented-scope-rt0-and-rt1)
supplies immutable BLAS/TLAS builds and compute-stage queries, and ordered graphs
import Ready scenes, require a declared `AccelerationStructureRead` for every bound
scene, report each RHI-owned build as the external producer of its first read, and
retain detached scenes and geometry until GPU completion. Native hit/miss evidence
runs on Metal; the Linux CI adapter lacks the profile, so Vulkan hit/miss remains
open until a ray-capable host runs it. R16b is Implemented with the
[refit and compaction contract and evidence](../development/fullscreen-rendering.md#acceleration-structure-refit-and-compaction-r16b):
Metal and Vulkan refit update-enabled geometry and scenes, and compact
compaction-enabled geometry. Each operation publishes a new incarnation, rejects
topology changes and retains its source until completion. Metal parity with rebuilt
structures ran locally. Vulkan parity waits for a ray-capable host. R17b implements
[dedicated triangle ray stages on Metal](../development/render-graph-ray-passes.md#qualify-dedicated-ray-stages).
Metal devices must enable hardware ray traversal and function pointers. Vulkan,
Direct3D 12, WebGPU and WebGL 2 report dedicated stages as unsupported. The R16c/R17c
[procedural bounds and triangle motion contract](../development/fullscreen-rendering.md#procedural-bounds-and-triangle-motion-r16cr17c)
describes the two independent Metal compute profiles and their source and SDK
fixtures. Graph-owned builds, acceleration-structure copies, motion instances and
other query stages remain Planned. R15a supports the Metal raster trial below.
Cross-queue scheduling remains planned.
R14a is Implemented with the
[adapter catalog and selection contract](../development/fullscreen-rendering.md#adapter-catalog-and-selection-r14a):
Metal, Vulkan and Direct3D 12 list their adapters without a session, creation
selects a catalog identity or keeps the automatic choice, and `DeviceInfo`
reports the raw adapter apart from the enabled profile. Browser builds report
the catalog as Unsupported. R14b is implemented on Metal, Vulkan, Direct3D 12 and
WebGPU with the
[multiple-surface contract](../development/fullscreen-rendering.md#multiple-surfaces-per-device-r14b):
a device hosts further surfaces with their own targets, presentation resources,
loss and render/presentation counters, and WebGPU ignores late callbacks of a
destroyed canvas surface. WebGL 2 cannot share one context between canvases, so
it hosts only its primary surface. R14c is implemented on Metal, Vulkan, Direct3D 12, WebGPU and WebGL 2 with the
[multiple-owner contract](../development/fullscreen-rendering.md#multiple-device-owners-r14c):
the facade keeps per-owner registries, frames, completion ordinals, transfer
rings, preparation workers and loss, and every backend gives each owner its own
device state and queue. Each Vulkan, WebGPU and WebGL 2 owner has its own device
or context. Direct3D 12 devices are per-adapter singletons, so Direct3D 12 owners
on one adapter share one device and its removal, and Metal owners may share one
`MTLDevice`. Vulkan owners share one instance and host an
adopted native device only alone. In the browser each owner binds its own WebGPU
device or WebGL 2 context and canvas, so WebGPU and WebGL 2 owners can run side
by side.
R18a/R18b are Implemented in [PR #242](https://github.com/The-Ludus-Project/Ludus/pull/242); R18c is Implemented in [PR #246](https://github.com/The-Ludus-Project/Ludus/pull/246). The [R18 texture contract and SDK fixture](../development/fullscreen-rendering.md#reference-scene-texture-profiles-r18) record the scoped format, dimension and byte-budget behavior. BC5 addresses ATI2 DDS data in the
reference sets; width/height negotiation addresses images as large as 8240 by
8200. R18c removes the former 64 MiB allocation/complete-upload ceiling, 16 MiB compute
storage-range ceiling and four-storage/eight-total binding profile. Enabled limits
remain independent of logical byte budgets and the bounded R8 transfer rings;
R12 retains ownership of new compute/indirect operations.
The R4 indexed indirect path remains the bounded single-command baseline; R12a
adds nonzero offsets, non-indexed commands, ordered command counts and indirect
dispatch, and R12c owns native multi-draw and GPU-provided counts. R13/R15
optimize memory/scheduling; R14 independent owners is a separate track.
R7c remains Planned: capacity fixtures alone do not qualify a full reference
scene or establish physical-GPU performance.
Implemented means
the declared operations and failure paths pass SDK/correctness gates; Qualified
adds the named hardware/workload measurements. Unavailable evidence stays open.
An umbrella milestone cannot be marked complete by selecting only its easiest
subprofile: every named subprofile needs its own recorded disposition and all
promised operations must be implemented on their stated supported matrix.
Unsupported backend entries are explicit capability results, not silently
omitted deliverables. Optional optimizations require measured benefit before
default enablement; they need not improve every workload.

Portable raster remains supported on Vulkan, Metal, WebGPU and WebGL 2.
Compute/indirect extensions preserve the declared WebGL CPU/direct alternative.
Bindless, parallel/multi-queue execution and RT require explicit capability
selection; no milestone silently changes toolchain pins, enables unimplemented
native features or removes a supported backend. Implementation PRs specify the
backend/profile matrix, required/preferred admission, authored alternatives and
failure behavior before claiming completion.

Thanks to Khronos Group's [Vulkan Guide, Descriptor Arrays](https://docs.vulkan.org/guide/latest/descriptor_arrays.html)
and [Ray Tracing](https://docs.vulkan.org/guide/latest/extensions/ray_tracing.html)
(sections VK_KHR_acceleration_structure, VK_KHR_ray_query and
VK_KHR_ray_tracing_pipeline), and Apple's
[Ray tracing with acceleration structures](https://developer.apple.com/documentation/metal/ray-tracing-with-acceleration-structures)
for the independently gated binding/query/pipeline distinctions used here.
These are API checks for the milestone review on 2026-10-12, not adoption of a
new renderer algorithm. R17 must not impose Vulkan's shader-binding-table model
on Metal intersectors/function tables; the backend-specific package and lowering
must be verified against Ludus's pinned toolchains before support is enabled.

External compute interoperability remains consumer-triggered work outside this
assignment. A new backend or bridge needs its own scope and evidence alongside
the R14 and native RT work.
Research trials continue to use the [review queue](rhi-gdi-gems-review.md#research-after-the-initial-implementation)
and must retain a baseline/control path. Persistent driver pipeline caching and
other unassigned optimizations remain consumer-triggered extensions.

#### Schedule comparison for R15

Use one authored pass list and a serial, single-queue execution as the control
for each candidate recording or queue schedule. The candidate preserves the
control's observable outputs, pass dependencies and ordering of side effects.
Name the exact workload, enabled profile, queue assignment and schedule in the
capture. Qualify worker recording on one queue before measuring a change that
also adds queue overlap, so the evidence identifies the source of any gain.

The [Metal trial](../development/fullscreen-rendering.md#metal-worker-recording-r15a)
uses the same compiled physical passes and a single command buffer. Child render
encoders execute in creation order. The owner creates them in draw order and
ends the parent after the workers finish. An attachment load, blend or store
therefore observes the same order even when the last partition records first.
The next physical pass still follows the whole producer group. A CPU join here
establishes that all encoders have finished recording. Only completion of the
frame command buffer releases its slot for reuse.

For an asynchronous schedule, report which dependency requires each queue wait,
which queue owns each resource, and which completion tokens allow reuse. A
queue wait orders the consumer only within its verified scope. A wait also
allows a single token to cover both queues only when that token is known to
complete after the wait and the relevant work. Test a delayed producer, a
consumer that stays in flight, and cancellation before submission. Compare
images or buffer bytes with the control and report tail GPU/CPU time and peak
backing in the same run. Keep the control selectable on each enabled profile.

Count overlap from a timeline of each queue's execution, such as a vendor or
operating-system GPU trace, not from the difference between pass timestamps.
Report how often one queue switches between compute and graphics work, since
some drivers serialize at that switch. A queue priority is a scheduling hint:
it does not establish that a running dispatch yields to a waiting one. Matt
Pettineo's [*Breaking Down Barriers*, part 6](https://mynameismjp.wordpress.com/2018/12/09/breaking-down-barriers-part-6-experimenting-with-overlap-and-preemption/)
measured all three effects; see the [review](rhi-gdi-gems-review.md#synchronization-attachments-and-schedules).

R15b's asynchronous compute queue implements this comparison on Metal; see the
[usage and evidence](../development/fullscreen-rendering.md#asynchronous-compute-queue-r15b).
The candidate keeps whole-resource hazards, since no range-aware candidate
exists yet. Each cross-queue dependency is reported with the wait that orders
it, and one completion token covers both queues only after the end-of-graph
join. Its overlap comes from each queue's command-buffer GPU interval, not from
pass timestamps. The schedule sets no queue priority. On the Apple M5 the two
queues measured no overlap for the spin workload. Host submission overlapping
transfers has no triggering workload and was not trialed. Vulkan and
Direct3D 12 queues are follow-ups
[#3846](https://github.com/The-Ludus-Project/Ludus/issues/3846) and
[#3847](https://github.com/The-Ludus-Project/Ludus/issues/3847).

### Qualification targets

The following remains the acceptance checklist for new extensions and broader
shipping profiles, not a claim that every case or metric has already been proven.

The validation suite must include resource failure rollback; handle and token
exhaustion; binding replacement while old packets remain; shader hot reload with
layout changes; mapping/copy pitch/range errors; RAW/WAR/WAW transitions; persistent
cross-frame data; feedback and undefined loads; graph capacity failure before
side effects; zero-size/minimize/restore; format changes; startup fallback,
failed canvas replacement and stale browser callbacks; and separate render/present
retirement. A null/reference backend validates plans and lifecycle only; it is
not evidence of GPU correctness or image quality.

Implementation uses the pinned native tools and required warning-clean builds,
unit tests, ASan/UBSan, format/tidy, header self-sufficiency/foundational includes,
parse-budget gates, and installed-SDK consumers. Browser builds use the pinned
web toolchain. Test Vulkan headless and real Wayland, real forced browser backends
and Auto, physical GPUs and hosted HTTPS/iframe scenarios. Software GPUs and
mock callbacks are additional evidence, not substitutes for those environments.
Game-project setup/repair must also follow AGENTS.md preset/toolchain checks.

Benchmark the existing fullscreen baseline and representative textured/instanced,
UI/transparent, multi-pass, upload-pressure, resize and compute scenes. Record
median and tail CPU/GPU frame times where measurable, input-to-display latency,
submit/command/state-change counts, driver compilation stalls, descriptor
traffic, upload/readback bytes, live/backing/pending memory, waits and high-water
capacities. Count engine warm-path allocations separately from opaque driver or
browser allocation. Reserved engine buffers can be allocation-free after warmup;
this design makes no promise of allocation-free driver internals.

Establish budgets per supported profile on actual target hardware. Require an
image-correctness/synchronization result before accepting a speedup, and reject
optimizations that improve one workload while making the supported baseline
unmaintainable. The first success criterion is a small readable implementation
whose cost and lifetime can be explained from a frame report.

## Decisions from the reference review

The [reference review](rhi-gdi-gems-review.md) records reading scope, exact pages,
and adopted/rejected techniques. Its concrete refinements are integrated above:
explicit ordered graph compilation; separate streaming dependencies; VMA-backed
Vulkan allocation; completion-based staging/pool reuse; frequency-based immutable
bindings; private WebGL state deferral without delaying large uploads; explicit
attachment load/store/resolve intent; enumerated/prewarmed pipeline variants;
compact packets with measured recording granularity; and debugger controls that
preserve resource-use validation.

The [2026-11-11 conference review](rhi-gdi-gems-review.md#synchronization-attachments-and-schedules)
adds a staged path to compare actual backend synchronization with graph intent,
qualify an authored final depth discard in a physical pass group, and evaluate
queue schedules against the serial control. These are design decisions with
implementation and measurement gates.

Do not adopt a universal software command interpreter, mandatory bindless path,
public Vulkan subpasses/heaps, automatic arbitrary pass reordering, live resource
relocation, per-draw uniform observers, or always-on async queues. Each introduces
an ownership or portability cost without a current Ludus consumer proving its
benefit. The architecture leaves measured extension points for them without
making them prerequisites for a correct portable frame.

### Linked adapters and multi-GPU work

R14 treats each GPU as a separate device owner. An owner wraps exactly one
catalog adapter and keeps its own registry, completion and loss. Owners share
no resources or synchronization, and the RHI rejects a handle from another
owner. Linked-adapter APIs instead present several GPUs as one logical device
and address each resource, update and command with a per-GPU mask: Vulkan
device groups, Direct3D 12 node masks, and Metal peer groups with remote buffer
and texture views. WebGPU has no equivalent. Ludus does not expose them. The
[proposed heterogeneous graph executor](render-graph-authoring.md#heterogeneous-multi-device-execution)
will schedule whole passes across independent owners, with explicit staged
transfers. One graph can then use two GPUs without requiring a linked device.
The three native APIs differ in what a mask addresses and which copies stay
on the GPUs.

Tobias Persson's *Explicit Multi-GPU Programming* (Our Machinery blog,
22 January 2018, sections "Render Backends & Devices" through "Scheduling,
Execution and Synchronization";
[archived post](https://ruby0x1.github.io/machinery_blog_archive/post/explicit-multi-gpu-programming/index.html))
describes such a design for The Machinery. Every resource creation and update,
and every bound pass or queue, carries a device affinity mask. Contents may
differ per GPU, but sizes may not. Queue fences synchronize GPUs only within
one linked device, and data moves between separate devices by readback and
upload. The post informs these Ludus decisions:

- **Separate adapters.** R14c owners already cover separate devices. Data that
  must cross owners moves through an explicitly scheduled readback and upload,
  with its cost visible, as for unsupported interop above. Play in the viewport
  is where two adapters currently meet: a Vulkan or Direct3D 12 game prefers the
  editor's adapter, and when the editor cannot import its images it refuses them
  and offers Play in a separate window rather than copying frames through the
  host.
- **Queues.** Queue families, semaphores and fences within one device belong to
  R15b and its [schedule comparison](#schedule-comparison-for-r15), not to a
  device mask.
- **Alternate frames.** The post notes that alternate-frame rendering conflicts
  with history needed late in the frame. Progressive accumulation and denoiser
  reprojection history would cross GPUs every frame, so a multi-GPU schedule
  would start from view or job distribution, not alternate frames.
- **When to revisit.** Reconsider linked adapters when a qualified consumer
  needs more than one GPU for one frame or view. Hypothetical examples are one
  XR eye per GPU and offline sequence capture on a multi-GPU host; neither is
  planned. Compare distribution across R14c owners with a linked-adapter
  lowering on a named two-GPU host against a single-GPU control. Match the
  output and measure throughput, frame latency, cross-GPU copy time and peak
  memory.


## Historical first implementation slice: capability negotiation

`StartupInfo.Capabilities` is a value snapshot of the implemented fullscreen
API's effective limits while the session is Ready. It is zero during startup,
failure, device loss and shutdown. Raw adapter support is not advertised as an
engine operation. Frame dimensions are bounded by the backend's image/viewport
(and Vulkan framebuffer) limits; uniform sizes are capped by the negotiated
binding/allocation limits, the 16 KiB engine capacity, and 16-byte size granularity.
Resource capacities and the single draw per frame describe the compatibility
facade, not the current general raster/graph APIs.

The four-argument `Start(app, window, selection, requirements)` copies minimum
frame/uniform requirements before asynchronous requests. Every backend attempt
checks these before publishing Ready. Auto may fall back once when requirements
are unmet; forced selections fail. `RequirementsUnsatisfied` and the first unmet
limit remain visible in startup diagnostics. Unsupported compiled backend policy
reports `BackendUnavailable`. Existing Start overloads impose no extra minima.
This slice retains WebGPU's default feature/limit request policy: it checks the
enabled device's limits without elevating them to raw adapter maxima. General
required/preferred feature enabling belongs to the explicit device API.

The smoke renderer declares its own requirement from its actual uniform type.
Lifecycle tests exercise rejection, accepted boundary values, reduced limits,
Busy requests, copied inputs, stale completion, loss and both fallback outcomes.
Browser tests inject insufficient negotiated limits on WebGPU and WebGL to prove
that fallback and rejection occur before any resource creation or frame.

This historical slice retained the singleton owner and monotonic facade handles.
The explicit device API and R1/R2 subsequently added owner-validated typed
generational resources and retained lifetime services; R3 added the reference
plan validator. Independent multi-device/surface ownership and a separate
`GraphicsDevice` module remain possible extensions, as recorded in
[remaining work](#remaining-work-and-decision-gates).

## Optional static ray-query profile

`ray.h` exposes independently requested native static triangle BLAS/TLAS and
asynchronous closest/visibility batches. Public declarations own validation,
lifetime and failure contracts; the [RT0/RT1 implementation profile](renderer-systems.md#l6-implemented-scope-rt0-and-rt1)
owns backend/toolchain, memory accounting and reference transport details. Required
ray requests reject unsupported startup; preferred requests preserve raster.
Browser backends return Unsupported and never silently select CPU traversal.
Texture CPU content is separately opt-in for initialized RGBA8 mips; retained
views keep the upload shadow alive after the texture owner detaches.


### Native compute library adapters

`CreateNativeComputePipeline` admits a storage-buffer-only adapter into the ordinary
compute registry. The immutable binding snapshot, layout and context are retained
through graph and GPU completion. Prepare runs between frames and can return
Pending while a worker initializes
private resources, without touching bound buffer contents. Context and bindings
remain retained until preparation completes, including cancellation; shutdown
drains pending setup before native resources disappear. Submit must use the exact
prepared private queue without waiting or reentering RHI.
Dispatch uses the exact snapshot and unit workgroup counts. The shared
`MAX_NATIVE_COMPUTE_PASSES_PER_FRAME` limit is checked before encoding, so excess
work preserves the graph and completion output. The initial Metal
implementation commits the preceding RHI encoder, signals a native event,
orders the library's private queue after that event, and orders subsequent RHI
work after the library's completion event. Completion of the last RHI command
buffer covers all preceding operations. Private preparation never submits on a
borrowed framework queue. The shutdown-only Drain callback completes private
preparation before buffers or the private queue are destroyed. Prefix command
buffers remain
retained for error checks. The renderer owns OIDN policy and library objects; RHI
contains no denoising dependency. Vulkan/browser adapters are unsupported.
See the [OIDN graph contract](../development/render-graph-scene-shaders.md#denoise-ray-output-with-oidn)
for quality, signal and accounting limitations.

## Native spatial reconstruction

`spatial_upscale.h` prepares device-scoped MetalFX Spatial effects outside frames.
The current profile accepts distinct single-sample RGBA8 D2 textures with one mip
and layer, exact configured dimensions, initialized source color and an offscreen
private attachment destination. Output dimensions cannot be smaller than input.
Linear and Perceptual modes describe stored channel interpretation; no implicit
AA, tone mapping or display conversion occurs. GetSpatialUpscaleCapabilities
reports device support; unsupported backends do not create substitute effects.

Effects use the existing raster resource generations, per-kind instance bound,
frame retention and completion retirement. Encoding uses the current Metal command
buffer after ending the raster encoder. Validation failures leave the current pass
intact; a successful native operation defines destination color, invalidates private
depth/stencil, and requires BeginRasterPass before subsequent raster draws.
Framework-private GPU allocations are opaque, and cannot be reported as measured
texture bytes. Prepare/reuse effects outside frames because creation may compile
vendor pipelines. See [graph integration](render-graph-authoring.md#upscaling-operations-and-presets)
and the [authoring workflow](../development/render-graph-authoring.md#run-metalfx-spatial).
