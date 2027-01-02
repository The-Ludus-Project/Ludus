# Public rendering: fullscreen and portable raster

Link `Ludus::GraphicsRhi` and include `rhi.h` and `render.h` under
`ludus/graphics/rhi/`. This slice supplies one vertex/fragment pipeline, one
uniform binding and one non-indexed fullscreen triangle per frame. Ludus owns GPU
creation, binding, upload synchronization, submission and cleanup. Applications
own shader source, upload layout, colors, simulation, camera and UI.

## Fullscreen geometry

With `DrawFullscreen`, generate clip positions from vertex indices 0 through 2.
An oversized triangle with corners `(-1, -1)`, `(3, -1)` and `(-1, 3)` covers
the viewport after clipping. If the fragment stage needs interpolated UVs, map
the visible viewport to the intended UV range and extend that mapping to the
offscreen vertices. Match the image origin used by the consuming shader.

A quad made of two triangles has a shared diagonal. The GPU can run extra
fragment lanes along that edge, even when every covered pixel is written once.
Carolin Fiedler's [OpenGL comparison](https://www.cginternals.com/en/blog/2018-01-10-screen-aligned-quads-and-triangles.html)
found that the GPU cost varied across the tested adapters. Measure the actual
shader on the target adapter before changing existing geometry for performance.

The [clustered-deferred resolve](render-graph-authoring.md#default-clustered-deferred-lighting)
uses general raster draws with an indexed quad. Its vertex input belongs to the
renderer's pipeline contract. For an existing render-graph pass, compare color and
depth outputs at odd and resized extents before timing a geometry change. Include
the viewport edges and the old diagonal in the comparison, along with filtered
samples if the shader uses interpolated UVs.

## Shader build and upload contract

After `find_package(Ludus CONFIG REQUIRED)`, compile an application-owned shader:

```cmake
add_executable(fullscreen main.cpp)
target_link_libraries(fullscreen PRIVATE Ludus::GraphicsRhi)
ludus_compile_shader(TARGET fullscreen NAME display SOURCE shaders/display.slang
    VERTEX vertexMain FRAGMENT fragmentMain
    INCLUDES shaders DEFINES DISPLAY_SCALE=1 DEPENDS generated_settings.slang)
```

Set `LUDUS_SLANG_COMPILER` to the pinned host tool. Linux/browser builds also
require `LUDUS_SPIRV_VALIDATOR`; macOS builds emit MSL directly.
Python 3.10+ is required. Configure/build never downloads tools. Slang 2026.1.2
compiles both targets; SPIRV-Tools validates Vulkan 1.1 SPIR-V at build time. The
manifest records exact expanded commands, emitted entries, profiles, sizes and
artifact hashes. WGSL receives actual browser shader/pipeline validation through
resource creation; successful compilation alone does not establish runtime proof.

### macOS Metal

Run `./scripts/shader-probe bootstrap` on macOS to acquire the SHA-256-verified
Slang 2026.1.2 release for arm64 or x86_64. Configure with
`-DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"`.
`ludus_compile_shader` emits separate `<name>.vertex.metal` and
`<name>.fragment.metal`, reflection JSON, a manifest, a depfile and the same
generated `Vertex()` / `Fragment()` descriptions used by other backends.
Source, include and define changes rebuild the artifacts; no-op builds do not.
Slang's emitted `#line` directives name the source and its includes relative
to the source directory or an `INCLUDE` directory, never by absolute path, so
the generated header and manifest hashes are identical in every checkout. A
compiler cache shared between checkouts (see
[building](building.md#compiler-cache-across-checkouts)) can otherwise reuse a
translation unit whose embedded MSL literal has another length. An included
file outside those directories fails the build; add its directory to `INCLUDE`.

Slang 2026.1.2's Metal backend drops `[noinline]`, and the Metal compiler then
inlines every helper into the entry point. The shader helpers (fullscreen,
raster/compute and render-graph stages) restore it: an emitted function whose
`#line` source line, or the line above it, applies `[noinline]` to that name is
defined with `__attribute__((noinline))`. Without that, the reference path
tracer's resampled light sampling made its pipeline take 34–54 s to build on an
Apple M5. On the macOS 15.7 CI runner the build failed with a bare "Compilation
failed", and every later pipeline in the process failed too. With it, the
pipeline builds in about 6 s. The rule matches by name, so keep `[noinline]` on
the line of the function name or the line just above it. Methods, whose emitted
names carry their type, are not matched. Code without `#line` directives is not
matched either. That includes render-graph packages compiled through the in-process
shader worker (`ludus-shader-worker`), whose Metal stages the Metal compiler may still
inline.

The macOS header supplies `Msl` and `MslEntry`. Source is compiled as MSL 2.3
during `CreateShader`; entries and stages are checked against the actual library.
Pipeline reflection rejects used textures/samplers/storage or buffers outside
read-only buffer 0, and checks occupied bytes against the declared uniform size.

`Start` is synchronous and selects Metal under native Auto. It accepts a borrowed
Cocoa window/content view or Headless, exposes a conservative 16384 texture limit
on Mac2 / Apple4 devices and later, and caps uniforms at 16 KiB. Cocoa uses a
`CAMetalLayer` with BGRA8Unorm, two drawables and bounded acquisition; hidden,
minimized, zero-size or unavailable drawables skip. Keep the Platform window alive
through shutdown. RHI restores its previous layer when disconnected.
Headless uses a private BGRA8Unorm render target. Both report Unorm attachments.
Two command-buffer-fenced uniform slots protect CPU/GPU reuse; submitted buffers
retain resources after handle destruction. Shutdown drains submitted work and
aborts open frames. Command-buffer errors fail the session at a subsequent frame
boundary, requiring shutdown/restart; there are no facade mutations on GPU threads.

Tests verify clear/readback, live Cocoa presentation, shader and binding errors,
changing uniforms, 40-frame bursts, resize, maximum-sized uploads and restart.
GPU cases explicitly skip when no Metal adapter is present; policy/window checks
still execute. `LUDUS_TEST_COCOA=1` enables the WindowServer presentation case.
Clang 18 ASan cannot start on the local macOS 26.6 host; macOS 14 CI executes
the sanitizer suite. This slice provides the existing fullscreen API; general
meshes, compute, textures, depth and blending are covered by the later R1–R4 slices below.

### Optional GLSL ES 3.00 (WebGL 2) backend artifact

Set `LUDUS_SPIRV_CROSS` to the pinned build-time SPIR-V -> GLSL ES translator
(`config/spirv_cross_toolchain.json`, SPIRV-Cross `vulkan-sdk-1.4.313.0`) to also
emit GLSL ES 3.00 for the WebGL 2 fallback. With it unset, SPIR-V/WGSL builds are
unchanged. When set, each stage's validated SPIR-V is translated to
`<name>.<stage>.essl`, the browser build of the generated header carries both WGSL
and GLSL ES, and `ShaderDescription` exposes `GlslEs` / `GlslEsEntry` (which link
through `main`). The manifest adds `glsl_es_entries`, a `glsl_es_layout` derived
independently from the emitted std140 block, the `300 es` profile and translator
provenance. See ADR 0013 and `docs/development/webgl-shader-feasibility-evidence.json`.

Author vertex inputs with `SV_VulkanVertexID` / `SV_VulkanInstanceID` (not
`SV_VertexID` / `SV_InstanceID`): the latter require base-vertex/instance
(`SPV_KHR_shader_draw_parameters`), which has no GLSL ES / WebGL 2 equivalent and
the translator rejects. For a non-indexed, zero-base-vertex draw the values are
identical on Vulkan, WebGPU and WebGL 2.

The generated `display.h` provides
`ludus::shaders::display::Vertex()` and `Fragment()` descriptions, with explicit
backend entry names and minimum uniform sizes from each target's reflection.
Include it in application implementation code. Only the selected target's bytes
are embedded in the application. Shader description storage is borrowed during
CreateShader only. Raw descriptions can instead supply SPIR-V words and WGSL
text with separate explicit entry names. Use validated artifacts; runtime shader
creation does not replace full offline SPIR-V validation.

The shader has set/group **0**, binding **0**, one uniform block visible to both
stages, vertex-index-generated positions, and location 0 RGBA fragment output.
No vertex attributes, textures, samplers, storage, compute, blending, depth,
culling, multiple draws, dynamic offsets or push constants are provided.
Uniforms are 16..16384 bytes in multiples of 16. The 16 KiB ceiling permits
full-resolution simulation snapshots while staying within OpenGL ES 3.0's
minimum uniform-block limit. Shader reflection and runtime admission share this
ceiling. CPU staging remains fixed (128 KiB per active backend for eight slots);
updates allocate nothing. Eight resources of each kind are
available; exceeding the pool or exhausting never-reused IDs fails explicitly.

CPU layouts are application contracts. Read separate SPIR-V, WGSL and Metal reflection
and emitted layout; use explicit padding and C++ standard-layout/offsetof/size/
alignment assertions. Different targets may need different upload structs. The
helper carries occupied size to prevent undersized bindings; it does not infer
CPU field types or assert that packing matches. The diagnostic's independently
checked fields are resolution float2 at 0, elapsed float at 8, direction float3 at
16 and tint float4 at 32: 48 bytes, alignment 16 for each target, padding at
12..15 and 28..31. These measurements apply to that shader only (ADR 0010).

### Browser backend selection (WebGPU / WebGL 2)

On the browser, `Start(app, window)` selects `BackendSelection::Auto`: it attempts
WebGPU (including its compatibility retry) and, only on a capability/startup
failure, makes exactly one WebGL 2 attempt. `Start(app, window, selection)` forces
`WebGPU` or `WebGL2` for diagnosis; a forced backend that is unavailable fails
explicitly rather than switching. Native accepts only Auto, selecting Vulkan on Linux and Metal on macOS.
`StartupInfo::SelectedBackend` reports the committed backend, and `WebGpu`/`WebGL2`
carry bounded per-attempt errors for QA. The GLSL ES artifact requires
`LUDUS_SPIRV_CROSS` at build time (ADR 0013/0013); otherwise the browser build is
WebGPU-only. `apps/smoke` is the worked example of a backend-agnostic renderer
driving this through the public API. See ADR 0014 and
`docs/development/webgl-fallback-sandbox-handoff.md`.

## Readiness and ownership

### Explicit R0 device ownership

Include `ludus/graphics/rhi/device.h` for the first explicit R0 contract slice.
It links through the same `Ludus::GraphicsRhi` target and shares the facade's
single session, authoritative resource registry, callback isolation and backend
teardown. Every explicit operation validates its device owner before delegating.
Frame operations also validate the borrowed surface owner. A headless target is
a surface in this slice; independent device-only/offscreen resource APIs remain
future work. Serialize all operations on the main thread.

```cpp
namespace rhi = ludus::graphics::rhi;
rhi::DeviceHandle device;
rhi::SurfaceHandle surface;
rhi::DeviceDescription request;
request.Limits.MinUniformBufferSize = 48;
request.Preferred.Compute = true;
rhi::StartupInfo failure;
const auto started = rhi::CreateDevice(app, window, request, device, surface, &failure);
// Ready or Pending owns both outputs. Otherwise inspect started and, for a
// synchronous backend startup failure, failure. Admission preserves all outputs.
if (started == rhi::DeviceStatus::Ready || started == rhi::DeviceStatus::Pending)
{
    rhi::DeviceInfo info;
    const auto polled = rhi::GetDeviceInfo(device, info);
    if (polled == rhi::DeviceStatus::Ready)
    {
        // Use device-aware CreateShader/CreateUniform/CreatePipeline, GetStatus,
        // UpdateUniform and DrawFullscreen overloads; check every result.
        // Inspect info.Enabled.Compute before choosing the GPU compute variant.
    }
    (void)rhi::DestroyDevice(device);
}
```

Poll once per application tick while Pending; continue only after Ready. Keep
the borrowed Platform window/canvas alive until `DestroyDevice`. Required `Compute` or `IndirectRendering` rejects forced WebGL 2 before
launching startup; other backends validate their enabled compute limits before Ready.
Required `PortableRaster` validates the negotiated bounded
profile before Ready, including each browser Auto attempt; see the
[portable raster contract](#portable-raster-r1). `GetCompiledBackends` reports compiled code, independent of
adapter availability. Supported/Enabled report implemented fullscreen, portable raster and bounded compute operations
only after Ready; they make no claim about raw adapter features. The copied
request retains its preferred features, including unavailable ones. Effective
limit requirements apply to every Auto attempt through the existing negotiation.

Use `SetFrameTarget(device, surface, target)`, `BeginFrame(device, surface)` and
`EndFrame(device)` for explicit frames. Skipped opens no frame. The output form
`GetFrameInfo(device, surface, info)` preserves `info` on invalid ownership,
pending startup or a closed frame. Resource overloads preserve the existing
fullscreen ownership, failed-resource inspection and InUse rules; this slice
does not introduce deferred destruction or a second resource registry.

WebGPU also accepts `FrameTarget::ShouldPresentToSurface = false` for an
offscreen-only frame. Use nonzero logical dimensions, then record texture
attachment passes or compute work through the normal frame/submission APIs.
This mode does not configure, acquire, clear or present the canvas. Surface
attachment passes and compatibility fullscreen draws return `InvalidState`;
`GetFrameInfo` reports the logical target extent. Other backends return
`Unsupported` from `SetFrameTarget` and preserve the previous target. The default
remains a surface frame. This lets browser shadow preparation retain the last
presented image while its candidate resources are pending.

Device owners never wrap/reappear across restart; callback attempt tokens remain
separate so fallback retries keep the same device owner. Stale/foreign devices
and surfaces return InvalidHandle without changing another session. Device loss
stops explicit work with DeviceLost, clears enabled capabilities and invalidates
resources; the owned lifecycle record remains queryable until destruction.
Published asynchronous failure likewise still requires `DestroyDevice`. A
synchronous startup failure preserves null outputs, copies optional startup
diagnostics, tears down and leaves the session idle. Successful `DestroyDevice`
clears its device argument; clear stale surface/resource variables yourself before
reusing them as creation outputs.

Use either the explicit lifecycle or the facade lifecycle for a session.
Duplicate starts are rejected; Metal can own several explicit devices at once
(see [multiple device owners](#multiple-device-owners-r14c)). The compatibility `Shutdown` still cancels the
shared session, making all explicit handles stale; it cannot leave an explicit
owner pointing to a later facade session. Existing facade-only callers retain
their behavior.

The reference-backend lifecycle suite tests admission, copied requirements,
output preservation, cancellation, late completions, fallback generations,
cross-owner misuse, loss and non-wrapping owner exhaustion. R1/R2 add typed
slot/generation resources, retained command batches and deferred retirement;
R3 adds ordered graph compilation. [Profile negotiation](#profile-format-and-limit-negotiation)
adds enabled limit/format admission; [adapter selection](#adapter-catalog-and-selection-r14a)
picks the native adapter; [multiple surfaces](#multiple-surfaces-per-device-r14b) and
[multiple device owners](#multiple-device-owners-r14c) extend the single owner.

### Adapter catalog and selection (R14a)

Include `ludus/graphics/rhi/adapter.h` to list a native build's adapters
without starting a device. `GetAdapterCatalog` reports, in API order, each
adapter's stable identity, name, kind, PCI vendor/device IDs, driver properties,
reported memory, raw 2D texture edge and whether it meets the backend baseline (Vulkan 1.1 with a
graphics queue, Metal Mac2/Apple4, Direct3D 12 feature level 11.0). It works
before, during and after a session and never changes it. The catalog holds
`MAX_CATALOG_ADAPTERS` entries; `ReportedCount` greater than `Count` means it
was truncated. Browser builds return `Unsupported`, because WebGPU exposes only
the one adapter the browser grants.

```cpp
namespace rhi = ludus::graphics::rhi;
rhi::AdapterCatalog catalog;
if (rhi::GetAdapterCatalog(catalog) == rhi::AdapterStatus::Ready)
{
    for (ludus::foundation::usize i = 0; i < catalog.Count; ++i)
    {
        // Offer Name and Driver.Name; keep the full Identity in the user's settings.
    }
}
rhi::DeviceDescription request;
request.Adapter = chosen.Identity; // All-zero bytes keep the automatic choice.
rhi::StartupInfo failure;
const auto started = rhi::CreateDevice(app, window, request, device, surface, &failure);
// On AdapterUnavailable, show failure.AdapterSelectionMessage when present.
// Refresh the catalog or let the user clear request.Adapter for Auto.
```

Vulkan identities combine the device UUID with the reported `VkDriverId`.
Two implementations can share a device UUID, and the driver ID stays stable
across driver updates. Persist both fields. A legacy UUID-only selection (zero
`DriverId`) still opens the device when its UUID has exactly one match in a
complete catalog. When several entries match, `CreateDevice` fails with
`StartupError::AdapterUnavailable` and an `AdapterSelectionMessage` that names
the conflicting drivers when available. Refresh the catalog and choose a
driver-specific entry. If the entries still have equal identities, restrict
the Vulkan loader to the preferred driver manifest with `VK_DRIVER_FILES` and
retry. A truncated catalog also prevents resolving a UUID-only selection.

Direct3D 12 uses a LUID valid until reboot. Metal uses the native registry ID.
An identity from another backend returns `InvalidDescription`. An explicit
identity on a browser build returns `Unsupported`. Missing, ambiguous and
below-baseline choices fail before a device is published. RHI checks the actual
adapter after startup, including for an imported native device. Required
workloads still apply to the selected adapter.

Vulkan reads the registered implementation ID, name, additional information and
four-component conformance test suite version using Vulkan 1.2 driver properties
or `VK_KHR_driver_properties`. Ludus stores both the native ID and a portable
`AdapterDriverKind`. A newer ID remains selectable even if this build maps it
to `Unknown`. A zero driver ID and `Unavailable` kind mean the backend could
not report these properties. Compare the raw `DriverVersion` only within the
same implementation. The conformance version describes the test suite version
the driver passed.

Metal reports its device name and registry ID in the catalog. Its measurement
identifies a Metal device by name, with PCI IDs and driver fields unavailable.
Direct3D 12 reports the DXGI adapter name, PCI IDs and software classification,
with the driver fields unavailable. Browser measurements expose the identity
fields the browser grants and leave the driver fields unavailable.
`GetMeasurementAdapter`, graphics-capture manifests and runtime-profile reports
carry the driver's identity alongside the device. Capture manifests retain
`driverVersion` and add `driverKind`, `driverId`, `driverName`, `driverInfo` and
`driverConformanceVersion`. These use zero identifiers and empty strings for
unavailable values. See Khronos's
[driver properties](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceDriverProperties.html)
and [device UUID](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceIDProperties.html)
contracts.

`DeviceInfo::Adapter` reports the catalog entry of the session's adapter while
Ready, including an automatic choice; browser sessions leave it zero. These are
raw adapter claims. Admission, limits and formats come only from
`DeviceInfo::Profile`, so a larger raw texture edge never raises an enabled
limit. A hosted Direct3D 12 or Vulkan game started on an explicit adapter other
than the hosting editor's keeps it; the editor then refuses its images as an
adapter mismatch.

The reference-backend lifecycle suite covers truncation, output preservation,
UTF-8 name shortening, foreign/browser/absent/below-baseline rejection without
backend work, raw-versus-enabled reporting and post-Ready mismatch teardown. The
macOS Metal suite lists the system devices, starts on a catalog entry and
rejects an unknown identity. Vulkan and Direct3D 12 use the same contract;
their hardware lanes are the Linux batch and Windows Direct3D 12 lanes. Linux
coverage checks the driver fields through native Vulkan, including llvmpipe
catalog, measurement and capture records. The dual-driver qualification test
requires one physical GPU exposed by two Vulkan drivers.

### Multiple surfaces per device (R14b)

`CreateDevice` publishes the device's primary surface. `CreateSurface` borrows
another platform target as a further surface of the same ready device, up to
`MAX_DEVICE_SURFACES` in all. Each surface keeps its own frame target,
presentation resources (a drawable layer, hosted producer or headless texture),
depth attachment and counters, so surfaces resize, present and retire
independently. A device still has one open frame at a time; `BeginFrame` chooses
the surface it acquires, and `EndFrame` presents it.

```cpp
namespace rhi = ludus::graphics::rhi;
rhi::SurfaceHandle inspector;
const auto created = rhi::CreateSurface(device, inspectorWindow, inspector);
// Unsupported: this backend hosts only its primary surface; draw the inspector
// into a texture of the primary frame instead.
rhi::SetFrameTarget(device, inspector, { .Width = width, .Height = height });
if (rhi::BeginFrame(device, inspector) == rhi::DeviceStatus::SurfaceLost)
{
    // The inspector's view left its window. The device and other surfaces still
    // work: destroy this surface and create one for the new target.
    rhi::DestroySurface(device, inspector);
}
```

Creation requires a Ready device and no open frame, and returns
`CapacityExceeded` when the device hosts its maximum. A target that another live
surface of the device already borrows, an invalid window or an extent above the
enabled frame dimension returns `InvalidDescription` with the output still null.
On WebGPU, another selector that names a canvas a live surface already uses is
the same target. Every surface shares the primary surface's color format, because pipelines are
created for it; a target that needs another format (a Metal or Direct3D 12 hosted
surface on a windowed or headless device) returns `Unsupported`. Vulkan surfaces also share the
primary's window system, because the surface render pass and its final image
layout come from it: a Wayland device hosts Wayland surfaces, a headless device
headless ones and a hosted device hosted ones. Vulkan builds the new surface's
swapchain during `CreateSurface`, so a Wayland surface the queue cannot present
to, or one whose swapchain needs another format, returns `Failed`. Direct3D 12
creates a Win32 surface's swap chain during `CreateSurface` too. WebGPU surfaces
are canvases: a canvas that already holds another context mode, such as WebGL 2,
returns `Failed`. Surface
identities are never reused. A destroyed surface, a surface of another device and a surface from a
previous session return `InvalidHandle`, and `GetFrameInfo` for a surface other
than the open frame's returns `InvalidState`.

A created surface is lost when its platform target stops accepting frames: a
Cocoa view that left the window it was borrowed from, a Vulkan surface that
reports `VK_ERROR_SURFACE_LOST_KHR` or whose swapchain cannot be rebuilt, a
Win32 window that was destroyed or whose swap chain fails to resize or present
without device removal, a hosted consumer that failed, or a WebGPU canvas that
left the document, whose configuration fails validation or whose context cannot
supply a texture. The backend waits for that surface's submitted frames (Vulkan
and Direct3D 12 wait for the queue to idle; WebGPU keeps the canvas textures of
submitted work alive itself), retires its presentation resources and restores
the borrowed view. Its frame calls then
return `SurfaceLost`, while the device, its resources and its other surfaces keep
working. `DestroySurface` retires a created surface in the same way, also after
its loss or after device failure. The primary surface keeps the facade's
contract: it is retired only by `DestroyDevice`, and its acquisition failures
still fail the device.

`GetSurfaceInfo` reports a surface's state, window system, last accepted target
and three counters. `SubmittedFrames` counts frames ended on the surface.
`RenderedFrames` counts those whose GPU work the owner thread has observed
complete; it is polled without waiting, so it can lag the GPU.
`PresentedFrames` counts frames scheduled on the platform presentation queue or
handed to the hosted consumer. It is not a display time, and headless surfaces
present nothing.

WebGPU validates a created canvas's configuration asynchronously, so
`CreateSurface` can return `Ready` for a canvas that is lost before its first
frame. Configuration results and completion callbacks carry the identity of the
surface that issued them: after `DestroySurface`, a late result is ignored, also
when a new surface reuses the slot, and frames still in flight are not counted.
WebGPU asks the queue for completion only when `GetSurfaceInfo` reads the
counters, so `RenderedFrames` advances on a later call. `PresentedFrames` counts
frames that submitted their canvas texture, which the browser presents when the
current task returns.

Metal implements additional surfaces for Cocoa, headless and hosted targets,
Vulkan for Wayland, headless and hosted targets, Direct3D 12 for Win32,
headless and hosted targets, and WebGPU for browser canvases. A Vulkan device imported through
`CreateNativeDevice` renders only its headless primary. On Vulkan,
`RenderedFrames` follows each frame's fence and `PresentedFrames` counts
presentations the queue accepted (`VK_SUCCESS` or `VK_SUBOPTIMAL_KHR`). On
Direct3D 12, `RenderedFrames` follows each frame's queue fence value and
`PresentedFrames` counts successful `Present` calls (an occluded window still
succeeds). Direct3D 12 surfaces share one surface depth buffer, which is resized
when consecutive frames target different extents. A WebGL 2 context belongs to
one canvas, so a WebGL 2 device, including an Auto fallback, hosts only its
primary surface: `CreateSurface` returns `Unsupported`, and the primary reports
`SubmittedFrames` but not render or presentation completion.

The reference-backend lifecycle suite covers independent targets and counters,
one frame per device, primary-surface protection, borrowed-target, capacity and
backend refusals, loss isolation, slot reuse under a new identity, stale and
cross-session rejection, and destruction after device loss. The macOS Metal
suite clears and reads back two headless surfaces at different, independently
resized extents, checks render completion, and retires one while the other keeps
rendering. On Apple GPUs with memoryless texture support, Metal uses tile
memory for surface depth when a physical pass clears or discards on entry and
discards on exit. A pass that loads or stores depth uses a lazily allocated
private texture, which also serves as the fallback on other Metal devices.
Surface depth takes its extent from the acquired frame's color texture: a
surface graph prepared before a frame is acquired defers the allocation to its
first pass in that frame.
Offscreen depth keeps its existing storage and access rules. The Metal suite
checks native allocation sizes and reads back depth-tested color for both
storage paths. See [Apple's storage-mode guidance](https://developer.apple.com/documentation/metal/choosing-a-resource-storage-mode-for-apple-gpus).

With `LUDUS_TEST_COCOA=1` the suite also presents to two Cocoa windows,
loses the second when its content view is replaced, verifies the restored layer
and keeps presenting the first. The shared native render suite draws one
pipeline into two headless surfaces of a device and compares the images, then
resizes and retires the second while the primary keeps its image; it runs on
Metal and, in the Linux batch, on Vulkan. The Windows Direct3D 12 suite clears
and reads back two headless surfaces at independently resized extents, and
loses a second Win32 surface when its window is destroyed while the first keeps
presenting. The browser surface probe (`ludus_web_surface_semantics`) runs the
real WebGPU port against a recording Node provider with one context per canvas.
It renders and resizes several canvases of one device; rejects borrowed,
missing, WebGL 2 and over-capacity canvases and stale handles; ignores late
configuration and completion results of destroyed surfaces whose slot was
reused; and loses one canvas when its configuration fails during an open frame
and another when it leaves the document, while the primary keeps presenting.
The [Wayland test](vulkan-wayland.md#verification) injects Vulkan surface-loss
results with two live swapchains and checks that the surviving surface keeps
presenting.

### Multiple device owners (R14c)

On Metal, Vulkan, Direct3D 12, WebGPU and WebGL 2, one process can own up to
`MAX_DEVICE_OWNERS` devices at once. Each `CreateDevice` call starts an independent owner. An owner
has its own command queue, native device (except as the backend notes below say), startup and loss state, resource
registries, ordered graphs, transfer rings, pipeline-preparation worker,
submission ordinals and surfaces. Every native owner can select its own catalog adapter. All owners are used from the one
owner thread. Frames of different owners are independent: one device can hold an
open frame while another opens, submits and completes its own.

```cpp
namespace rhi = ludus::graphics::rhi;
rhi::DeviceHandle preview;
rhi::SurfaceHandle previewSurface;
const auto created = rhi::CreateDevice(app, previewWindow, request, preview, previewSurface);
// CapacityExceeded: every owner slot is live; destroy an owner first.
// InvalidState: a Vulkan device adopted with CreateNativeDevice is live, or a
// facade session from rhi::Start is running; reuse the existing device instead.
```

The facade keeps every owner's state apart. Handles carry their owner, so a
buffer, texture, binding set, graph, submission token, surface or fullscreen
resource from one owner returns `InvalidHandle` from every other owner. Handles
of a destroyed owner stay stale after a new owner takes its place. A
native-interop lease or read names its owner, so it resolves without a device
handle, even after its device was destroyed while a foreign consumer finished.
A loss, failure or `DestroyDevice` on one owner retires only that owner's
resources and completion state. The other owners keep rendering, except that a
Direct3D 12 device removal reaches every owner sharing that device (see below). A view, window,
canvas or hosted target holds one presentation layer, so `CreateDevice` and
`CreateSurface` return `InvalidDescription` for a target that a live surface of
any owner already borrows; destroying that owner releases it.

The device-less compatibility facade (`Start`, `BeginFrameStatus`, `CreateShader`
without a device, and so on) addresses the first owner slot. That slot holds the
device created while no other device was live, so a single-device program
behaves as before. A facade session from `Start` or `Initialize` runs only while
no explicit owner is live, and explicit creation returns `InvalidState` while
one runs. Native interop teardown that is still waiting for foreign consumers
also makes creation return `InvalidState` until its pins retire. One graphics
capture runs per process, because native capture tools such as
`MTLCaptureManager` are process-wide, so a request while another owner captures
returns `Busy`.

Backend notes:

- **Vulkan.** Owners that create their device share one `VkInstance`; the first
  owner's application name and version describe it, and the last owner to leave
  destroys it. A command pointer from `vkGetInstanceProcAddr` may only be called
  with that instance or its children, and volk keeps one process-wide table, so
  every owner's device dispatches through the shared instance's loader
  trampolines; the backend no longer loads one device's direct table. Each
  device command, including every `vkCmd*` during recording, therefore makes one
  extra indirect call through the loader. Layers still see every call either way.
  An adopted device is the only owner, so it loads its own direct table. A
  per-owner `VolkDeviceTable`, which the loader guide recommends for
  CPU-limited applications, waits for a trace that shows recording or submission
  limiting a named workload
  ([#3213](https://github.com/The-Ludus-Project/Ludus/issues/3213)). The shared
  instance requests Vulkan 1.2 whenever the loader offers it, so a later owner's
  ray or binding-model profile is never limited by the first owner's request;
  each device still enables only what its own owner requested. A device adopted
  with `CreateNativeDevice` brings its source's instance, so Vulkan hosts it only
  as the sole owner: `CreateNativeDevice` returns `InvalidState` while another
  owner is live, and `CreateDevice` returns `InvalidState` while it lives.
- **Direct3D 12.** Each owner creates its own DXGI factory, direct queue and
  fence. Direct3D 12 devices are singletons per adapter: creating a device on an
  adapter that already has one in the process returns that device. Owners on one
  adapter therefore share one `ID3D12Device`, and their native-interop leases
  name the same device with different queues; owners on different adapters have
  different devices. The shared device's removal (a driver reset, or
  `ID3D12Device5::RemoveDevice`) reaches every owner on that adapter, and each of
  them must be recreated. Enabling the debug layer after a device exists removes that device,
  so in Debug and Development builds the layer is enabled only by an owner that
  starts while no other owner holds a device. Once enabled it stays enabled for
  the process, so later owners use it too. The optional PIX event runtime is
  loaded once per process and unloaded when the last owner releases it. An
  adopted device may run beside owned devices.
- **WebGPU and WebGL 2.** Each owner binds its own sub-backend, so one owner can
  run WebGPU beside another's WebGL 2 context, and an Auto owner falls back to
  WebGL 2 on its own. A WebGPU owner requests its own adapter and device. A
  WebGL 2 owner has its own context, and the backend makes that context current
  before every call into it, because GL calls address whichever context is
  current. Every asynchronous WebGPU callback identifies its owner, by the
  owner's startup token, a process-wide resource identity or its transfer cell,
  before it touches owner state, and timer queries are kept per owner. A canvas holds one context, and startup
  replaces the canvas node, so a selector that names a canvas another owner
  presents to is refused even when the selector string differs (`canvas#view`
  for `#view`): `CreateDevice` fails with `StartupError::InvalidWindow`, and
  `CreateSurface` returns `InvalidDescription`. Each further owner adds about
  260 KiB of zero-filled static memory to a browser build, mostly the fullscreen
  uniform slots.

The reference-backend lifecycle suite creates two owners and checks capacity,
cross-owner rejection of resources, surfaces and borrowed targets, independent frames and
submission counters, loss of one owner, stale handles after destruction and slot
reuse, device-less facade addressing, facade-session exclusion and the
single-owner refusal. It also checks that a native device hosted only alone is
refused while another owner is live, even when the first slot is free, and
admitted once it is alone. The portable owner conformance suite
(`portable_device_owner_conformance_tests.cpp`) runs on Metal, Vulkan and
Direct3D 12. It starts two owners and reads back distinct storage buffers
through each owner's transfer ring. It clears each owner's surface, draws the
same fullscreen pipeline through each owner's own shaders and compares the
images, and leases each native device and queue. It then destroys one owner
while the other keeps reading and rendering, and starts a replacement beside
the survivor. A second case starts owners on an explicit and an automatic
adapter, lists adapters while they live, and fills every owner slot before
checking `CapacityExceeded`.

The browser SDK consumer (`tests/sdk_consumer/r14c.cpp`, run by
`raster-browser-test.mjs`) starts two owners on two canvases: both on WebGPU,
both on WebGL 2, and one of each. Each owner clears its canvas between the other
owner's operations and reads back its own buffer, and neither resolves the
other's buffer. A selector that aliases the first canvas is refused. The test
checks both canvases' colors, destroys the first owner while the second keeps
drawing, and starts a replacement on the freed canvas that rejects the destroyed
owner's handle.

### Profile, format and limit negotiation

`DeviceDescription::RequiredProfile` adds copied raster, compute and format
constraints to the existing workload flags and fullscreen minima. Admission checks
the selected backend's enabled limits before publishing Ready and before resource
creation. Every Auto fallback attempt checks the same copied request. A nonzero
required raster constraint or format request implies portable raster admission;
a nonzero compute constraint implies compute admission. A forced WebGL 2 compute
requirement rejects before launching startup.

```cpp
rhi::DeviceDescription description;
description.RequiredProfile.Raster.MinBindings = 3;
description.RequiredProfile.Raster.MinVertexBuffers = 2;
description.RequiredProfile.Raster.MinUniformRange = 48;
description.RequiredProfile.Raster.MaxUniformOffsetAlignment = 256;
description.RequiredProfile.FormatCount = 1;
description.RequiredProfile.Formats[0] =
{
    .Format = rhi::RasterFormat::Rgba8Unorm,
    .Uses = { .Sampled = true, .Filterable = true, .ColorAttachment = true, .Blendable = true },
    .MinDimension2D = 96,
};
```

Zero limit fields impose no additional constraint. `Min*` fields ask for at least
that effective capacity; `MaxUniformOffsetAlignment` and
`MaxStorageOffsetAlignment` ask for an alignment no larger than that value.
Workgroup axis limits and invocation product are independent bounds, not a promise
that every combination fits. Limits are not memory reservations: resource creation
still checks dimensions, mip packing, aggregate upload size and allocation errors.

While Ready, `DeviceInfo::Profile` contains the immutable raster/interface/compute
limits and five `FormatCapabilities` entries indexed by `RasterFormat`. Include
`profile.h` to use the profile vocabulary directly, or `raster.h` to call
`GetFormatCapabilities(device, format, output)`. Invalid owners or malformed format
enums preserve query output; pending, failed or lost devices zero it. A known but
unavailable format returns Unsupported with zero output. `DeviceInfo` profile
snapshots are also zero outside Ready, so an earlier ready snapshot must not be
used after loss/restart.

Format use flags describe implemented operations. All supported formats allow
original-format sampled views and linear filtering. Only RGBA8 linear/sRGB support the
current RGBA color/private-depth attachment and blend path, within backend
format limits. R8/RG8 remain sampled only. L4 adds RGBA16F when `HdrColor` is enabled: it supports
sampling/filtering/blending through an enabled color attachment. R9 also accepts
original binary16 uploads and sampled mip chains. Attachment/blending capability
is independent of sampled HDR support.
SampleCounts is a bit mask (value 1 for
one sample); R10 independently enables four samples and color resolves. Storage texture uses remain false. R8 enables
bounded RGBA8Unorm texture copy source/destination uses; other formats remain false.
Creation uploads and frame readback alone do not constitute those uses. Vulkan
checks combined sampled/upload/copy/attachment usage and private-depth bounds; portable
backends intersect their guaranteed normalized formats with Ludus's implemented
profile. Texture and offscreen pipeline creation enforce the admitted snapshot.

A request contains up to seven unique format entries; invalid format values, counts,
duplicates, empty use sets or invalid sample counts return InvalidDescription
without launching a backend or publishing outputs. A required constraint miss
reports `StartupError::RequirementsUnsatisfied`, `RequirementFailure::Profile`
and `StartupInfo::ProfileFailure`. That bounded diagnostic records the first
unmet field, requested/effective bound, format and axis where relevant. Browser
attempt records retain their own profile failure; a successful fallback clears the
final failure while preserving the first attempt's reason.

`PreferredProfile` uses the same vocabulary without failing admission or elevating
limits. Inspect `DeviceInfo::UnmetProfilePreference` for its first unmet constraint
and `UnmetPreferences` for unavailable preferred workload flags. These diagnostics
are valid only while Ready. Supported/Enabled remain implemented operations on
the enabled device; this API does not enumerate raw adapter maxima or enable a
feature based on its backend name. The pinned WebGPU default-device request policy
is preserved. Independent devices/surfaces remain a separate extension.

### Compatibility facade

1. Start RHI with the Platform window/canvas and poll GetStartup. Continue only
   when Ready. Browser startup is Pending; failures require Shutdown before Start.
2. Create vertex/fragment shaders and one uniform into default handles. Ready or
   Pending transfers ownership of a handle. Poll GetStatus for each; Pending is
   never drawable. Wait for all three Ready before CreatePipeline, then poll it.
   Pending dependencies return NotReady without creating a pipeline; Pending
   creation always supplies an owned output handle.
   Failed creation can retain a Failed handle for inspection/destruction; partial
   backend objects are already released. Invalid descriptions/admission failures
   leave the output unchanged. Never retry into a nondefault handle.
3. Update the complete uniform byte range. It must be updated before first draw.
   Upload storage is copied immediately, so application stack data is safe.
4. SetFrameTarget from framebuffer dimensions, then BeginFrameStatus. Skipped
   opens no frame: retain resources and retry next tick. After Ready,
   GetFrameInfo reports actual pixels and Unorm/Srgb attachment conversion. Update
   resolution from that extent before the draw if native negotiation changed it.
5. DrawFullscreen only with a Ready pipeline, once inside that frame. UpdateUniform
   is allowed before the first draw, including after begin; updates after draw
   are rejected. EndFrameStatus submits. Do not end a skipped/failed begin.
6. Between frames destroy pipeline, then shaders/uniform. Dependencies of Ready
   or Pending pipelines return InUse. A failed pipeline holds no dependencies.
   Shutdown can replace individual destruction and also abort an open frame.

Copied handles refer to the same ownership; destroying one invalidates every
copy. Destroy does not clear your local value: assign `{}` before reusing it as a
creation output. Stale/default/previous-session handles return InvalidHandle.
IDs are monotonic across shutdown/restart, and asynchronous callbacks carry only
IDs in process-owned storage. They neither retain application pointers nor write
into a reused resource slot. Serialize all operations on the main thread.

Vulkan allocates/map-persistently uploads two uniform slots at creation; draw
copies the latest CPU shadow into the slot whose frame fence has completed.
Resource destruction waits for GPU use; presentation fences retire WSI objects
before resize/shutdown. WebGPU writes are ordered with submissions and submitted
commands retain references when host resources are released. The engine creates
no shader/buffer/pipeline resources or heap allocations per draw. Existing
backend frame encoder/texture objects continue to follow the frame lifecycle.

## Errors, resize and restart

Inspect each returned status and GetStartup after failures. Failed or DeviceLost
sessions release resources and require Shutdown/Start plus recreation and upload.
A zero-size target skips without invalidating resources. Frame acquisition
outdated/timeout conditions skip; native suboptimal presentation schedules resize.
Native attachment format changes fail rather than reuse an incompatible pipeline.
GetFrameInfo outside an open frame returns zero dimensions.

Fragment coordinates have a top-left origin; positive viewport heights/no
culling match the diagnostic on all targets. Shader output is numeric RGBA;
Unorm attachments quantize it, while Srgb attachments apply linear-to-sRGB RGB
conversion. GetFrameInfo reports the attachment conversion, so applications can
choose their output convention explicitly. Palette and display choices belong to
the application. Monitor/browser color management is outside these pixel tests.

See `tests/sdk_consumer/render.cpp` for complete exception-free public usage,
layout assertions, skipped frames, resize, dependency rejection and restart.

## Portable raster (R1)

Raster and fullscreen contiguous inputs use FoundationContainers' `BorrowedView`.
Construct a view from a built-in array or `{storage.GetData(), storage.GetSize()}`
for Ludus containers. Existing span callers pass `{span.data(), span.size()}`.
Counts are elements, so SPIR-V counts words and upload/uniform counts bytes.
Views allocate nothing and leave storage ownership with the caller. Keep storage
alive through the operation's documented consumption period. A null address with
a nonzero extent returns `InvalidDescription` at the RHI entry point. Empty
views retain each operation's existing meaning. Use `GetSize`, `GetDataOrNull`
and `IsEmpty` to inspect a view, and range-for to iterate valid storage.

Include `ludus/graphics/rhi/raster.h` and link the same `Ludus::GraphicsRhi`
component. The first portable raster profile supplies immutable buffers,
sampled textures, complete views, samplers, reflected stages, binding layouts,
binding snapshots and indexed/instanced triangle pipelines on Vulkan, Metal,
WebGPU and WebGL 2. It uses the explicit device and existing acquired frame
surface/headless color target. It does not introduce a second device session.
Request `DeviceDescription::Required.PortableRaster = true` when this workload
is mandatory. [R4](#buffer-compute-and-indirect-rendering-r4) separately enables
buffer compute and indexed indirect rendering on Vulkan, Metal and WebGPU;
WebGL 2 requires an authored CPU/direct variant.

`GetRasterCapabilities` reports effective allocation, texture dimension,
uniform offset/range, record and per-frame draw bounds. Limits are verified on
the negotiated device/context, independently of the backend name. Creation
requires a ready device and a null output; it is forbidden in an open frame.
Only Ready or Pending publishes ownership. WebGPU creation returns Pending while
both validation and out-of-memory scopes drain; poll the typed `GetStatus`
once per tick. A dependency that is still pending returns NotReady without
publishing an output. A published failed resource must still be destroyed.
All public operations are serialized on the device's owner thread.

For native live development, set `RasterShaderDescription::ShouldPrepareAsynchronously`
before creation. The backend consumes/copies the source and metadata before
returning Pending and prepares it on one dedicated driver worker. Graphics and
compute pipelines inherit that policy from their shader inputs; their description
can also explicitly select it. Pending owns a handle: poll `GetStatus`, retain the
active replacement target, and never bind a candidate before Ready. One-shot
callers retain synchronous native creation by default; WebGPU keeps its existing
asynchronous API and WebGL its context-thread policy.

Native preparation admits at most `MAX_WORKER_QUEUE_TASKS` jobs, including
uncollected completions. Queue/startup/allocation failure is explicit and never
falls back to blocking driver compilation. Captured shader bytes and task storage
are charged to RHI host storage. The worker never mutates facade records, resource
tables or render-pass caches. Owner-thread polling publishes results; pending
callbacks retain dependencies even after public handles are detached. Shutdown
joins the preparation lane before releasing the device, shaders, layouts or pass
cache. Vulkan pipeline work uses no shared `VkPipelineCache`. See the
[development reload transaction](render-graph-authoring.md#native-shader-worker-and-live-development-builds).

The historical R1 profile below is deliberately bounded. L1 adds targets/depth,
L2 adds R8 coverage, and [L3 material/content versions](../architecture/renderer-systems.md#implemented-l3-material-and-content-versions)
expanded the original tables to 32 records per kind, sampled R8/RG8/RGBA8 mip chains
and explicit mip samplers. [L4 lighting](../architecture/renderer-systems.md#implemented-l4-bounded-forward-lighting)
expanded tables to 64, enables up to sixteen queried vertex attributes, and adds
capability-gated single-mip sampleable/filterable/blendable RGBA16F attachments.
Public declarations are the current API contract.

The original R1 profile:

| Facility | Contract |
| --- | --- |
| Records | Configured `Storage.ResourcesPerKind` (default 128), including pending/detached records retained by dependencies or submitted work |
| Buffers | Complete immutable initial bytes up to enabled `MaxBufferSize`, subject to logical resource budgets; Vertex, Index16, Index32 or Uniform role |
| Uniforms | Bound range at most 16 KiB, range size a multiple of 16, offsets aligned to the queried limit (at least 256); allocation may be larger than a bound range |
| Textures | RGBA8 linear or sRGB sampling, within the enabled per-format/device dimensions; one mip/layer/sample |
| Uploads | Complete top-left RGBA8 rows, explicit pitch divisible by four; caller bytes consumed/copied before return; aggregate upload at most the maximum buffer size |
| Views | Complete original-format sampled views; no reinterpretation, partial sampled range or attachment view |
| Bindings | One group/set, up to sixteen implemented slots intersected with enabled binding/descriptor limits; uniform ranges, sampled 2D textures and non-comparison samplers |
| Vertex input | At most two streams, per-vertex or divisor-one per-instance, stride divisible by four, 4..256 on native/WebGPU and 4..252 on WebGL 2; up to the queried maximum (at most sixteen) unique float2/3/4 attributes |
| Draw | Triangle list, Index16/Index32, zero base vertex/first instance, configured `Storage.DrawsPerFrame` (default 1024); fixed primitive-restart indices are rejected |
| State | No culling, one color target, one sample; explicit depth comparison/write and premultiplied-alpha blend; defaults retain less-than |

Draws use canonical clip depth [0,1], Y-up geometry and texture UV (0,0) at
the first uploaded row. Vulkan uses a negative-height viewport; the GLSL ES
artifact converts clip depth. The frame's private depth attachment clears to
one. Pipelines remain valid on resize because the session target format stays
fixed. [R2 lifetime services](#lifetime-services-r2) add retained batches and
bounded buffer upload/readback rings; [R3](#ordered-raster-graphs-r3) adds offscreen
raster passes and [R4](#buffer-compute-and-indirect-rendering-r4) adds buffer compute.
[R8](#mutable-transfers-and-mip-initialization-r8) adds completion-gated buffer
updates and bounded RGBA8 texture update/copy/readback. Mip generation and storage
textures remain extensions.
Initial Vulkan texture uploads normally use a synchronous setup copy. A timed-out
copy remains Pending and retains staging until its fence signals; poll GetStatus.
This is not a
streaming upload strategy or a performance claim.

### Shader generation and binding snapshots

```cmake
ludus_compile_shader(TARGET renderer NAME mesh RASTER
    SOURCE shaders/mesh.slang VERTEX vertexMain FRAGMENT fragmentMain)
```

The RASTER option emits `RasterShaderDescription`, separate per-stage artifacts,
and a manifest with per-target bindings, vertex inputs, occupied uniform sizes
and member offsets. Tool acquisition and pinning follow the shader workflow
above. Vulkan/Metal layouts are independent: match CPU packing to the selected
artifact and verify offsets/size/alignment. Hand-authored artifacts must supply
independently verified target metadata. Metal pipeline reflection and the actual
linked WebGL program independently reject incompatible used resources/inputs.

Browser generation verifies emitted WGSL and GLSL ES uniform member offsets and
sizes, rather than accepting equal total sizes alone. The first browser parser
accepts flat float/vector uniform members and rejects unsupported shapes.
Generation also rejects a constant bitcast to a NaN or infinite `f32`: WGSL
constant expressions hold only finite values, so Dawn refuses the module when
the browser creates it while desktop targets accept the same source. Derive such
bits from a runtime value, as FoundationMath's `DecodeSrgb` does.
It compiles WGSL stages separately because pinned Slang 2026.1.2's combined
reflection omits per-stage resource-usage flags. The tool matches emitted named
float inputs to stage reflection and explicitly normalizes their locations;
inter-stage outputs and builtins are not rewritten. GLSL ES varyings are named
from their independently verified SPIR-V location map so ES 3.00 can link stages
by identifier. Mismatched interfaces reject generation. A texture paired with
multiple samplers in one stage is outside this first GLSL profile. SPIRV-Cross
gives a separate texture's `Load` and `GetDimensions` a dummy sampler; when the
stage also samples that texture with exactly one sampler, generation routes its
`texelFetch` and `textureSize` calls through that sampler, which they ignore.

Create a binding layout covering both shader stages, using the union of their
requirements and visibility. `CreateBindingSet` requires exactly one entry per
layout binding, with correct kinds, uniform roles, offsets and accessible sizes.
The snapshot retains its layout and referenced buffers/views/samplers; a view
retains its texture. A pipeline retains stages and layout independently of
binding contents. `DrawIndexed` requires the exact layout identity, not just
structural similarity, and a declared vertex slice for each stream. It checks
every mesh-local index against VertexCount, accessible vertex/instance records,
index bounds and completion capacity before issuing native work.

Create resources outside frames, then set a target, BeginFrame, DrawIndexed and
EndFrame. Check every result. Portable draws and DrawFullscreen cannot share
one frame. The complete public-only example is
[`tests/sdk_consumer/raster.cpp`](../../tests/sdk_consumer/raster.cpp), with its
[application-owned LUSL shader](../../tests/sdk_consumer/shaders/raster.lusl), which it
binds through the generated `raster_slots.h` constants.

### Destruction and validation evidence

Typed Destroy takes the handle by reference, invalidates public resolution and
zeros that variable. Other copies become stale immediately. Physical release
waits for immutable dependencies, the current frame's CPU leases, successful
GPU completion, and pending backend validation scopes. Resource generations,
callback request IDs and ordered submission ordinals never wrap/reappear.
A capacity failure can therefore occur after public destruction while old work
is still live. Shutdown/loss invalidates all records and drains/drops the native
device; late browser callbacks cannot affect the next session.

Vulkan general allocations use the private MIT-licensed
[Vulkan Memory Allocator 3.5.0](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/releases/tag/v3.5.0),
pinned by commit and header/license hashes in `config/vulkan_memory_allocator.json`.
VMA handles mapped allocation flush alignment. The existing ordered queue's
fences establish resource retirement; Metal uses command-buffer completion,
WebGPU queue work-done callbacks, and WebGL nonblocking sync polling.
The minimum retirement mechanism accompanies the first general resources;
R2 exposes this same retirement ledger through the services below; dynamic
descriptor arenas and texture streaming remain deferred.

The native RHI pixel fixture draws two textured instances, then a farther,
differently tinted background; it checks texture orientation, instancing and
depth after public resource destruction. Installed shader-helper checks compile
and run the public-only SDK consumer, verify per-target interfaces, dependency
rebuilds and binding rejection. The browser SDK harness
`tests/sdk_consumer/raster-browser-test.mjs` checks pixels on forced WebGPU,
forced WebGL 2, Auto and capability fallback, plus invalid shader/pipeline and
device-loss paths in pinned Chromium. Browser software-GPU results are separate
from physical GPU and hosted-browser acceptance. These checks make no throughput
or allocation-performance claim. See the architecture's
[phase evidence](../architecture/rhi-gdi.md#implementation-phases-and-acceptance).

## Lifetime services (R2)

Include `<ludus/graphics/rhi/lifetime.h>` with a ready device that enabled
`PortableRaster`. These services share R1's registry and dependency graph;
there is no second device or ownership ledger. All calls run on the device's
owner thread, between frames unless a query or tracked `EndFrame` says otherwise.

The first service profile has four command batches, 256 draw packets per batch,
four upload slices and four readback slices independently, 256 KiB per slice,
and sixteen independently owned pipeline requests. These are historical R2 bounds;
R6 configures batch/packet/pipeline-request limits. R8 configures transfer
rings within the initial four-slice, 256 KiB upper bounds. Query
`GetLifetimeCapabilities`; retained/cancelled work counts against capacity.
Records still count against the R1 per-kind limits. `CapacityExceeded` is
retryable after safe retirement, without waiting inside an admission call.

### Record, finish, submit or discard

`BeginCommands` creates a Recording batch. `RecordDraw` validates and copies
one complete draw, retaining geometry, the binding snapshot, pipeline and their
resource dependencies. No backend command is emitted during recording. Destroy
public handles after acceptance if desired: the retained packet uses the same
physical records. `FinishCommands` closes recording once. Submit the Finished
batch to its device/surface or `DiscardCommands` either Recording or Finished
work; discard emits no GPU work.

```cpp
rhi::CommandBatch batch;
rhi::SubmissionToken completion;
// Check each result; these calls require Ready before advancing.
rhi::BeginCommands(device, batch);
rhi::RecordDraw(device, batch, draw);
rhi::FinishCommands(device, batch);
rhi::SubmitCommands(device, surface, batch, completion);
```

The snippet shows call order; the complete checked consumer is
[`tests/sdk_consumer/raster.cpp`](../../tests/sdk_consumer/raster.cpp).
A skipped target returns `NotReady` and preserves the Finished batch for retry.
Preflight or completion-capacity rejection preserves it too. Once encoding
starts, an error may accompany an accepted partial submission; inspect both
status and completion. A successful submission consumes the batch and shifts
its leases to GPU retirement. A later resize acquires the current target without
changing immutable pipeline identity. Shutdown/loss invalidates batches and
releases their physical dependencies at the backend's safe teardown boundary.

`EndFrame(device, completion)` tracks direct and clear-only frames as well.
`GetStatus(device, completion)` is a zero-wait query: `Pending` means accepted
ordered work is outstanding, `Ready` means GPU execution completed. A complete
higher token covers earlier accepted work on the same queue/session. Tokens are
borrowed, require no release, never wrap, and are invalid across device restart.
GPU completion does not prove presentation or pixel correctness.

### Upload and readback rings

`RequestBufferUpload` copies complete immutable initial bytes before return.
The ticket owns a ring slice and destination buffer; the caller can immediately
reuse its byte storage. Poll its status on later owner/event-loop turns, then
`TakeUploadedBuffer` transfers the Ready buffer into a null output.
`Release(ticket)` cancels publication, preserving staging and the private result
until GPU work and creation validation retire. Uniform/vertex/index role and
size/alignment rules still apply. Index16 uploads pad only the private copy to
four bytes; public size and index validation keep the original byte count.

`RequestBufferReadback` retains a Ready buffer and copies a bounded range to a
separate ring. Offsets and sizes must be multiples of four within the original
buffer size. After status becomes Ready, `CopyReadback` copies into caller
storage; it never exposes a native mapping and preserves destination bytes on
Pending/rejection/failure. Release the ticket even after a terminal request
failure. Destroying the source handle before completion is safe. Logical
cancellation does not recycle an in-flight copy or mapping.

Vulkan uses the existing private VMA adapter, cached mapped staging, narrow
transfer/host barriers and zero-timeout fence queries. Direct3D 12 uses the
existing direct queue, upload/default/readback heaps and exact fence queries;
its [D4a port record](../architecture/windows-direct3d12.md#transfers-readback-and-lifetime-d4a)
records the admitted transfer formats, offscreen support and validation scope.
Metal uses shared staging
and submitted blits. WebGPU uses copy buffers, asynchronous validation/work-done
and read mapping; mapping success is separate from queue progress. WebGL 2 uses
type-compatible copy buffers, zero-timeout sync queries and `getBufferSubData`
only after completion. That final browser copy can incur IPC/CPU cost; this
profile promises no driver time budget or throughput improvement. Native
shutdown may wait for submitted work; browser callback cells stay occupied
across shutdown until late callbacks drain safely.
Admission skips those occupied callback cells so the remaining free slices stay
usable after restart.

Use `GetUploadRingUsage(device, sample)` on the owner thread to observe this
device's upload-side ring. Poll transfers separately when you need a sample
after retirement. `LivePayloadBytes` covers published tickets,
`CancelledRetainedPayloadBytes` follows completion ownership, and
`AlignmentPaddingBytes` counts the extra copy bytes across both. Compare their
sum with `OccupiedBytes` to measure fixed-slice slack. A GPU-only texture copy
also holds a slice and contributes zero staging payload. `ReusableBytes`
counts immediately usable slices. Check `Observation` before treating the
logical totals as complete and check `BackingScope` before using
`BackingBytes`. The [memory profiling design](../architecture/memory-profiling.md#rhi-upload-ring)
describes how those bytes relate to existing allocator telemetry.

The deterministic RHI fixture holds completion while two uploads overlap,
destroys the caller's source, cancels a ticket and verifies safe reuse and
readback. It also submits the same texels in one and two texture updates and
checks the copy padding, occupied capacity and every readback byte. The
installed SDK raster project runs the same accounting and readback controls
against real native completion with
`ctest --test-dir <sdk-raster-build> -R ludus_sdk_upload_ring_consumer -V`.
The [GPU coverage ledger](gpu-coverage-ledger.md#ledger) records adapter evidence.

### Pipeline requests

`RequestPipeline` copies the description and retains immutable shader/layout
incarnations immediately. Equivalent descriptions share one pending/ready/failed
record; comparison includes every active field, canonical attribute locations,
fixed state and device session, with no pointer/padding/hash identity.
`PollLifetime` launches at most one queued pipeline per call. WebGPU uses
asynchronous driver creation; Vulkan, Metal and WebGL create on the context owner
and may occupy that call. There is no portable worker-thread compilation or
persistent driver-cache promise in this slice.

`GetRequestedPipeline` borrows the Ready pipeline while its request is owned.
Do not Destroy that borrowed handle: release the request. Other requests and
accepted batches retain independent leases. The last request removes the cache
entry; callbacks and CPU/GPU work keep physical records until safe retirement.
Cancelling a queued request before launch creates no backend pipeline. Failures
remain explicit; no backend switch or fallback pipeline is inserted.

Reference tests cover finish/discard/submit, destruction at each boundary,
capacity and delayed completion, cancellation, memory/validation failure and
restart. Native pixel tests render from detached retained records; native
transfer tests compare all four buffer roles. The installed SDK consumer checks
uploads/readbacks, shared pipeline requests, completion and final-frame
resource release on forced WebGPU/WebGL 2 and Auto. The browser harness adds
pipeline, transfer and mapping failures and device loss. Software-GPU browser
results remain separate from physical GPU/browser acceptance.

[R8](#mutable-transfers-and-mip-initialization-r8) extends these same rings with
mutable buffers, texture transfers and mip initialization. Descriptor suballocation,
extended pass APIs and a separate GraphicsDevice module remain later extensions.

## Ordered raster graphs (R3)

Include `<ludus/graphics/rhi/graph.h>` and inspect
`DeviceInfo.Enabled.OrderedRasterGraph`. Requiring this feature also requires
portable raster admission. The compiler and direct raster passes use the existing
RHI registry, ownership leases and ordered submission tokens. All calls run on
the owner thread; setup, compilation and execution start between frames.

R6 makes graph, resource, pass, declaration, draw and transient-pool ceilings
configurable through `DeviceDescription.Storage`. The historical first profile
was four graphs, sixteen logical resources per graph, thirty-two
ordered raster passes, sixteen declarations per pass, 256 retained draws per
graph, and 512 semantic dependency report entries. Capacity rejection occurs
before frame acquisition. The historical R3 attachment profile was one color and
private same-size depth, one mip/layer/sample. [R10](#attachment-extensions-r10)
extends it with explicit color views, stencil, private aspect loads and color
resolves, while retaining conservative whole-allocation hazards. R4 adds buffer
compute; general copy passes and physical heap aliasing remain deferred.
[R5](#measured-pass-merging-r5) adds explicit opt-in merging of compatible
consecutive raster passes.

### Author, compile and execute

Create an `OrderedGraph`, import each physical buffer/texture once, reserve new
attachment versions with `NextGraphVersion`, then append `GraphPassDescription`
values in intended execution order. Each pass copies its diagnostic name/source,
resource declarations and complete draw packets, retaining their physical
records. It does not retain callbacks or caller arrays. Declarations must cover
vertex/index slices and every immutable binding entry, including unused extra
bindings that contribute to WebGPU's rendering scope. Samplers are retained by
binding snapshots and have no memory-content hazard declaration.

Buffer declarations carry byte ranges and roles. Reports explicitly identify
conservative whole-buffer hazard tracking; the implementation does not claim
subrange scheduling. Textures declare their complete color image. A pass cannot
sample its own color attachment or declare conflicting uses of one physical
resource. Clear establishes full initialization; Load requires defined prior
contents; Discard followed by partial draws does not establish initialization.
Store Discard invalidates contents. The acquired surface begins cleared by the
existing frame path and must finish with defined stored color for presentation.
Depth Clear uses explicit `ClearDepth` in [0,1], defaulting to one; Depth Load
requires a stored prior depth image. A read-only
depth pass requires Load and rejects pipelines that write depth. `DepthWrite=false`
allows a depth-testing pipeline in that pass.

L1 adds `RasterDepthCompare` (Less, LessEqual, Greater, GreaterEqual and Always).
Pipeline requests compare that field explicitly, so reverse-Z and conventional
variants cannot alias. Existing R1 descriptions keep Less/clear one. Pass rectangles
use top-left physical pixels and half-open edges. An explicit viewport must be nonempty
and fit the actual attachment; scissors intersect drawable bounds and an empty
intersection encodes no draw. Disabling either rectangle selects the complete actual
attachment. Clears are whole-attachment regardless of rectangles, preserving R3's
initialization contract. Use separate offscreen targets and Load composition for
independently cleared split views; see [L1 usage](../architecture/renderer-systems.md#views-and-depth-l1).

Offscreen viewport bounds validate during setup. Surface bounds validate against the
actual acquired extent before switching direct passes; rejection preserves the current
pass. A frozen graph can encounter a changed surface extent only after acquisition:
an invalid surface viewport consumes that graph and returns InvalidDescription with
any accepted clear-only completion published separately. It does not fault the device.
`GetTextureDescription` copies an owned texture's immutable descriptor without native
objects; `IsNull(TextureHandle)` identifies the surface selector, not resource readiness.

Versions identify contents, not new storage. Reads must name the current produced
version at that authored position. A later producer, an overwritten version,
a missing declaration or an undefined load/root fails compilation. In-place
writes produce RAW, WAR and WAW dependencies against the same physical image.
No pass is silently reordered. Present/surface passes, explicit side effects,
and Export/History/Readback roots retain observable work; future-frame history
writes are roots even when this frame never reads them. Culling follows content
dependencies rather than retaining overwritten work solely for WAW/WAR edges.
Reference compilation disables culling while retaining the same validation.

`CompileOrderedGraph` returns totals and copied diagnostic prefixes in `GraphReport`,
including names, source locations, culling flags, first/last live uses, and
RAW/WAR/WAW dependencies. Iterate the prefix arrays with `ReportedPasses`,
`ReportedResources` and `ReportedDependencies`; full counts may exceed those
arrays. Use the indexed diagnostic queries for the complete compiled plan.
`GRAPH_EXTERNAL_INDEX` denotes external boundaries, unused resources and
inapplicable error/group indices. No GPU work
occurs during compilation. Successful compilation freezes setup. Discard a
rejected plan and rebuild if its declarations need changing.

`ExecuteOrderedGraph` rechecks frozen import revisions, packet readiness,
completion capacity and backend pass preparation before acquiring the current
surface. Target skip and preflight failure preserve graph/token for retry. Once
encoding begins, the graph is consumed even on failure; partial native/browser
work faults the session rather than claiming rollback. Accepted execution
publishes an R2 completion token and commits texture validity/use into the same
registry used by direct drawing. Discarding an unexecuted graph drops CPU leases
without GPU work. Shutdown/loss invalidates every graph incarnation.

The fully checked packet authoring is
[`tests/sdk_consumer/ordered_frame.h`](../../tests/sdk_consumer/ordered_frame.h),
used by both native pixels and the installed-SDK consumer. It compiles an unused
color pass, a depth-tested instanced scene, a Load pass with read-only depth,
and a scene-texture composite to presentation. Pipeline `Target` selects the
surface format or a matching RGBA8/RGBA16F offscreen format; dimensions are dynamic.

### Imports, history and transient objects

`GetTextureState` returns the registry's exact accepted-content snapshot:
non-wrapping revision, last submission dependency, semantic use, and color/depth
validity. `ImportGraphTexture` requires that snapshot and a final semantic use.
The compiler and executor reject stale snapshots, including changes made by
accepted direct passes or sampled direct draws. Pending same-queue dependencies
are ordered by GPU commands and barriers, without a CPU completion wait.
History uses persistent owned attachment textures, roots their produced version,
and imports the resulting snapshot on the next execution. The caller decides
which persistent image is the history source/destination; there is no automatic
frame-index rotation. Readback roots preserve a consumer's data; scheduling and
copy-out remain separate lifetime services. R8 adds bounded texture transfers and
readback between frames; see [mutable transfers](#mutable-transfers-and-mip-initialization-r8).

`TextureDescription.Attachment=true` allocates undefined color/private depth
with an empty upload. Direct `BeginRasterPass` switches attachments inside an
acquired frame with the same load/store checks. Direct frame end makes written
attachments sampleable for subsequent draws and records that final use. R2
command batches remain surface-only; offscreen packet sequences use R3 graphs
or explicit direct passes. Direct draws and R2 batches require a texture's last
committed/draft sampled use to cover its binding visibility. Choose `SampledBoth`
when exporting to arbitrary direct bindings; incompatible final color or narrower
sampled use returns `InvalidState` before a draw/batch submission. Graph execution
can transition these imports according to its declarations.

`CreateGraphTexture` acquires from a configured whole-description pool (default eight objects) during
setup, before compilation. This early bounded acquisition lets callers build
ordinary immutable texture views/binding snapshots before graph preflight; it
is not interval-based physical aliasing. Every graph resource stays physically
distinct through execution. Pool reuse requires all graph/view/binding/packet
leases to end, validation callbacks to drain, and actual GPU completion. Idle
objects may be evicted when descriptions change, such as resize. Fresh/reused
contents start semantically undefined. The returned texture handle is borrowed:
Destroy rejects it, graph consumption/discard invalidates it, and a later lease
gets a new generation. Destroy owned views/binding sets when no longer needed
or they keep the pool object retained. Persistent imports cannot borrow another
graph's pool image; transient resources cannot escape through roots.

### Backend lowering and acceptance

Vulkan retains the legacy 1.1 render-pass path, privately cached compatible pass
objects and VMA attachment allocation. One mapper translates semantic texture
uses to color-output, shader-stage and depth-test barriers/layout transitions;
there are no ALL_COMMANDS barriers or newer feature requirements. WebGPU closes
rendering scopes before sampling an earlier attachment, uses creation flags and
private depth views, and relies on ordered queue validation/completion rather
than exposing fake barriers. Metal uses separate render encoders with explicit
load/store state. WebGL 2 uses owned FBOs, depth renderbuffers and owner-context
commands. Its portable top-left texture convention requires a private flipped
color blit at stored attachment boundaries; this copy cost is deliberate and
has no performance-improvement claim. Discard still remains semantically
undefined when a browser backend security-clears its storage.

Reference regressions cover packet retention, missing uses, forward/stale
versions, feedback, undefined loads/stores/roots, RAW/WAR/WAW reports, history
roots, direct/graph revision conflicts, retry/partial failure, identity/capacity
and pool retirement across GPU completion and view leases. Native pixel tests
exercise offscreen scene/UI/composite on Metal and Vulkan. The installed browser
SDK harness adds forced WebGPU/WebGL graph/reference variants, validates pixels,
compares complete optimized/reference images, and renders 120 frames. It retains
all R1/R2 failure, fallback and transfer scenarios. Pinned Chromium software-GPU
acceptance remains separate from physical-GPU/hosted-browser acceptance.

## Buffer compute and indirect rendering (R4)

Include `<ludus/graphics/rhi/compute.h>` for compute pipelines and limits, and
`<ludus/graphics/rhi/graph.h>` to execute dispatches. Vulkan, Metal and WebGPU
expose `DeviceInfo.Enabled.Compute` and `IndirectRendering` only when their
negotiated buffer profile is available. Vulkan requires compute support on its
existing graphics queue. WebGL 2 exposes neither. Requiring either feature
checks every Auto attempt before Ready; forced WebGL 2 fails before startup.
Preferences allow an application to select its own CPU/direct-draw variant after
Ready. The engine does not translate or emulate a compute kernel on WebGL 2.

### Prepared buffer-only workloads and caches

`<ludus/graphics/rhi/compute_workload.hpp>` adds `ComputeWorkload`: an owned,
reusable sequence of ordinary buffer compute kernels. Dispatch sizes are
independent of image dimensions. It does not require Scene/View inputs, a color
target, native ray queries, a machine-learning SDK or a runtime shader compiler.
Vulkan and Metal use the existing compute backend; WebGPU can use the same
contract where its negotiated limits admit the cooked kernels. WebGL 2 and
unimplemented compute backends reject explicitly.

Describe immutable weight/model uploads, persistent embeddings and mutable
scratch with `ComputeWorkloadBuffer`. `InitialBytes` must cover `Size` exactly;
an empty upload zeroes the allocation. `IsReadOnly` rejects writable kernel
bindings. `External` borrows an existing same-device storage allocation instead
of uploading: retain its public owner until workload reset. `MaximumBufferBytes`
charges every described buffer, including borrowed storage; simultaneous cache
generations and device-wide resource budgets remain independent. It is a logical
storage limit, not a limit on driver allocations or preparation metadata.

Each `ComputeWorkloadKernel` supplies a cooked Compute artifact, reflected
storage bindings, exact ranges/access and workgroup counts. One allocation can
appear only once in a kernel. Initialization copies metadata and uploads;
artifact bytes remain alive until `Poll` completes. `Ready` or `Pending`
acquires workload ownership; other results leave an empty owner unchanged.
Preparation, reset and destruction run between frames on the device owner thread.

`UseProgramFrom` can name an earlier kernel that owns a program. Its shader is
ignored, its bindings are checked against that owner's reflection, and it keeps
its own descriptor set and dispatch. References to self, later kernels or another
reference reject. This permits a deep inference workload to share one compiled
shader/layout/pipeline without duplicating ownership or losing graph hazards.
Default admission limits allow 512 compute passes, 2,048 dependencies, 1,024
resources per kind and 4,096 binding descriptors. These are lazy admission limits,
not preallocated storage; host/device byte budgets still apply independently.


`BuildGraph` returns an uncompiled RHI `OrderedGraph`. Compile/execute it normally,
or supply an output-version view to `BuildGraph` and append consumers using
those final versions before compilation. When appending additional writers, pass
`shouldRootBuffers=false` and root their final versions after the consumers; the
graph does not allow conflicting roots for different versions of one allocation.
It imports each allocation once and tracks
versions across kernels; mutable final versions are history roots. Limits come
from the negotiated RHI device, including `StorageLimits::PassesPerGraph`, not
from the authored ray profile's four-pass bound. The workload reuses buffers and
pipelines across graph builds. A frozen graph is valid only while its imported
revisions remain unchanged; rebuild it after another writer executes.
`GetBuffer` borrows a result for a subsequent GPU consumer. Workloads themselves
never read results back to the CPU. RHI graph/submission leases retain resources
when an owner resets, and no private queue or second lifetime ledger is added.

`<ludus/graphics/rhi/compute_cache.hpp>` adds completion-gated publication:

1. Call `Stage(device, key, description)`. Scene and model revisions are nonzero
   caller promises covering all relevant input bytes and preprocessing policy.
   Camera-only changes can reuse a view-independent scene key.
2. Poll preparation until `GetPhase()` is `Prepared`, then call
   `BuildCandidateGraph`, compile and execute its graph.
3. Call `SetCandidateCompletion` with the exact ticket from `GetCandidateTicket`
   and the submission covering its kernels. Foreign/stale attempts and invalid
   tokens are rejected, including retries of the same scene/model key.
4. Drive ordinary `PollLifetime` and cache `Poll`. The active result changes only
   after GPU completion. Pending or rejected replacement leaves it available.

Cache candidates write only fresh owned buffers; writable `External` buffers are
rejected. Shared read-only weights may be external, but their public owner must
live outside the cache and outlive both generations. Do not borrow an active
cache-owned allocation into its replacement: publication releases that owner.
Admission failure preserves both generations. A failed prepared candidate remains
inspectable; cancel it or stage a different key to repair. Superseding/cancelling
an unsubmitted candidate also requires discarding its returned graph. The cache
cannot prove that a caller-provided submission actually executed that graph;
that association is an explicit API precondition. It does not promise temporal
coherence for a model or execute a trained network automatically.

### Buffers, kernels and limits

`BufferRole::Storage`, `StorageVertex` and `StorageIndirect` allocate buffers
with complete initial bytes. The latter two also support vertex/instance input
or indexed indirect arguments, respectively. Their role never changes. Initial
sizes and storage binding lengths are multiples of four; binding offsets obey
`GetComputeCapabilities().StorageOffsetAlignment`. Storage allocations obey `Raster.MaxBufferSize`; each bound range independently
obeys `Compute.MaxStorageRange`. Layouts obey `Compute.MaxStorageBindings`,
`Interface.MaxBindings` and each enabled per-stage descriptor count. Uniform buffers can also be read by
compute. Compute storage entries use `StorageRead` or `StorageReadWrite`,
`RasterVisibility::Compute`, and a reflected minimum element stride. A storage
binding whose shader declares `ByteAddressBuffer` or `RWByteAddressBuffer` sets
`RasterBinding::IsByteAddressed`; the shader's reflected binding and the layout
entry must agree on it. Only Direct3D 12 binds it differently, through
[raw views](../architecture/windows-direct3d12.md#compute-and-ordered-graphs-d4b)
that admit records above its structured stride limit. Read-only
`StorageRead` also admits `RasterVisibility::Fragment` on the compute/storage
profile (Metal, Vulkan, WebGPU and Direct3D 12). Ordered raster passes declare that exact
fragment read and receive compute-write-to-fragment-read synchronization. Vertex
storage reads, fragment storage writes and storage textures are the separate
[R12b raster-storage profile](#raster-stage-storage-buffers-and-textures-r12b);
WebGL has no storage profile. The renderer's GPU image recipe uses fragment reads
to present an image with constant draw geometry.
Custom raster programs using this profile pass `RASTER FRAGMENT_STORAGE` to
`ludus_compile_shader`; it emits native/WebGPU artifacts and omits the unsupported
WebGL artifact. Built-in recipes declare this requirement in their manifest. Existing buffer
updates follow the completion and lease rules of R8.

Compute WGSL uniform verification also admits signed/unsigned 32-bit scalars
and vectors, plus bounded fixed vec4 integer arrays. Their emitted alignment,
occupied range and named offsets must match that target's independent reflection.
Integer fields use the existing opaque public uniform shape; they do not acquire
a float material schema. Raster/WebGL uniform admission retains its float-only
rules. This distinction avoids reinterpreting counters/random keys as floats.

The installed shader helper accepts one compute entry:

```cmake
ludus_compile_shader(TARGET my_renderer NAME cull
    SOURCE shaders/cull.lusl COMPUTE ComputeMain)
```

The generated `ludus::shaders::cull::Compute()` description selects the native
MSL/SPIR-V or browser WGSL artifact, with target-specific reflection and verified
workgroup dimensions. No GLSL ES compute artifact is generated. The bounded
helper accepts structured-buffer scalar32, vector2 or vector4 elements
(`float32`, `uint32`, `int32`); arbitrary structures, resource arrays and
specialization-controlled local sizes are outside this helper profile.
`CreateRasterShader` accepts its Compute stage, then `CreateComputePipeline`
retains that shader and its exact group-zero layout. Poll Pending creation and
check every result, as with raster resources. Pipeline creation, binding
snapshots and destruction share the existing RHI registry and R2 leases.

Local dimensions are nonzero, at most 256/256/64 along x/y/z, and at most 256
invocations in total, further bounded by enabled device limits. Dispatch counts
are nonzero and at most 65535 on each axis, again clamped to enabled limits.
`GetComputeCapabilities` is authoritative. The renderer checks these limits and
reflection; bounds checks, shader-local synchronization and race freedom are
kernel obligations. Ordered graphs can run ordinary dispatches on a separate
[asynchronous compute queue](#asynchronous-compute-queue-r15b); indirect dispatch is
the [R12a profile](#expanded-indirect-draws-and-dispatches-r12a).

### Choose a compute dispatch ID

`[numthreads(x, y, z)]` declares the local shape of one workgroup in Slang.
`ComputeDispatch::Groups` specifies how many workgroups to launch along each
axis. Choose the entry-point semantic that matches the storage you index.

| Slang semantic | Type | Use |
| --- | --- | --- |
| `SV_DispatchThreadID` | `uint3` | Coordinate in the dispatch. Use `.x` for a 1D buffer or `.xy` for a 2D image with one invocation per element. |
| `SV_GroupID` | `uint3` | Workgroup coordinate. Use it for one record per tile or for the partial result of a workgroup reduction. |
| `SV_GroupThreadID` | `uint3` | Coordinate within the workgroup. Use it to address a tile in `groupshared` memory. |
| `SV_GroupIndex` | `uint` | Linear index within the workgroup, with x varying fastest. Use it for a flat `groupshared` array. |

The dispatch coordinate is `groupId * groupSize + groupThreadId` componentwise.
The linear local index is `groupThreadId.x + groupSize.x * (groupThreadId.y +
groupSize.y * groupThreadId.z)`. Request these values through the built-ins.
Slang lowers them for the selected target. [Microsoft's HLSL system-value
reference](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-semantics)
and [Slang's target-specific reference](https://docs.shader-slang.org/en/latest/external/slang/docs/user-guide/a2-target-specific-features.html)
describe those semantics and lowerings.

For one invocation per element, round the logical extent up to whole groups on
each axis using the reflected local size. Integer ceiling division can use
`extent / localSize + (extent % localSize != 0)`. Skip a direct dispatch with an
empty logical extent. For example, a 19 × 11 image and `numthreads(8, 8, 1)`
need `Groups = {3, 2, 1}`. This launches a 24 × 16 grid. Guard image reads and
writes against the logical extent. In a cooperative kernel, have invocations
outside the extent initialize their shared slots with suitable padding and
participate in the same group barriers as the other invocations. Predicate
out-of-range resource accesses. [Group barrier reference](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/groupmemorybarrierwithgroupsync).

The [point-neighbor kernel](../../modules/graphics/renderer/shaders/renderer_point_neighbors.lusl)
shows a 1D bounds check. For a 2D example, the [generated scene compute
entry point](render-graph-ray-passes.md#author-scene-compute-passes) handles
dispatch coordinates and edge groups before calling authored shader functions.

Try manual ID arithmetic only for a measured kernel on a named target, with
generated-code inspection and matching output. Thanks to dickyjim for the 1D
and 2D examples that informed this guide. [*Which Compute ID for me?*
(2017)](https://dickyjim.wordpress.com/2017/09/05/which-compute-id-for-me/)

### Ordered dispatches and indirect commands

Set `GraphPassDescription.Dispatch` to one `ComputeDispatch`; omit raster draws
and attachments. The graph copies and retains the packet. Multiple dependent
dispatches need separate authored passes. Declare every buffer binding, including
unused extra entries, with matching byte range and Compute visibility. Read-only
storage names the current version. Read/write storage reserves the next version
with `NextGraphVersion`; it also depends on the preceding contents, preserving
bytes outside the declared write range. Complete creation bytes establish initial
contents. Whole-buffer RAW/WAR/WAW tracking remains conservative; there is no
subrange scheduling or physical aliasing. Export/History/Readback buffer roots
preserve observable compute work. Frozen imports reject accepted writes from
another graph, and successful submissions advance the shared content revision.

An indirect `RasterDraw` supplies a ready `StorageIndirect` buffer and a
four-byte-aligned `IndirectOffset` containing `IndexedIndirectArguments`.
Declare those twenty bytes with `GraphAccessMode::Indirect`. The same packet
still supplies mesh/index/instance slices and nonzero maximum `IndexCount` and
`InstanceCount`, which are validated before execution. The producing kernel
must keep actual counts within those maxima and write zero `FirstIndex`,
`BaseVertex` and `FirstInstance`; packet `IndexOffset` selects the mesh. Zero
actual instance count culls the draw. The GPU arguments are not read back on the
rendering hot path, so kernel correctness is part of this contract. This R4 path
issues one indexed indirect command per packet, without indirect count buffers.
Nonzero offsets, non-indexed commands, command counts with strides and indirect
dispatch are the [R12a profile](#expanded-indirect-draws-and-dispatches-r12a).

Vulkan lowers declared buffer uses to compute shader, vertex input, uniform
shader or draw-indirect access/stage barriers on the existing queue. It retains
writer visibility across multiple readers and subsequent R2 readback/copies.
Metal uses tracked resources and separate compute/render encoders; WebGPU uses
storage/vertex/indirect creation flags and ordered compute/render usage scopes.
Neither exposes invented native barriers. Completion, deferred destruction,
preflight retry and partial-encoding failure follow R2/R3.

### Acceptance fixture

The shared [`ordered_frame.h`](../../tests/sdk_consumer/ordered_frame.h) fixture
has an authored CPU culling function and the
[`cull.lusl`](../../tests/sdk_consumer/shaders/cull.lusl) GPU variant. A single
invocation compacts four candidates into two visible instances and writes one
indexed indirect command. GPU output buffers start at zero. Native tests read
back the generated command through R2 and compare the complete rendered image
against the CPU/direct variant. The installed browser consumer also reads back
the command. Its harness compares compute/reference images to the CPU oracle,
checks WebGL 2 and Auto fallback, rejects required compute on WebGL 2 before any
frame, and preserves the existing readiness/loss/transfer scenarios over 120 frames.

Reference tests cover negotiated failure, layouts/local/dispatch bounds, missing
uses, mutable-buffer RAW/WAR/WAW and history roots, culling, frozen revisions,
retry, retention through completion and failure after encoding begins. Metal and
pinned Chromium software-GPU checks run locally; Linux Vulkan, formal pinned
SPIR-V validation and supported-host sanitizers are CI gates. Browser software
GPU evidence remains separate from physical GPU/browser qualification. This
fixture establishes correctness; it makes no performance improvement claim.


## Metal worker recording (R15a)

Use `GraphCompileOptions` to compare one authored graph on the same Metal
queue. Leave `RecordingWorkers` at zero for the serial control. Set it to one
to measure dispatch and handoff overhead, or two to record in parallel. This
is an opt-in experiment. The editor and existing graphs keep serial recording.

```cpp
GraphCompileOptions options;
options.MergeRasterPasses = true;
options.RecordingWorkers = 2;
options.MinimumDrawsPerWorker = minimumDraws;
const RasterStatus status = CompileOrderedGraph(device, graph, report, options);
```

Choose a positive draw threshold from a trace of the target workload.
A physical raster group qualifies when each contiguous partition has at least
that many packets. A split can fall inside a logical pass because each packet
already describes all its bindings and each encoder starts with the group's
resolved viewport and scissor. The existing [merge rules](#measured-pass-merging-r5)
decide which passes may share attachment operations. Compute, barriers, the
frame ledger and submission stay on the owner. Small groups use direct encoding.

Compilation prepares one reusable queue per requested CPU worker and reserves
one private list of encoder references per worker and flight slot. Each list
holds at most the frame draw limit. The owner joins every dispatched worker
even on a partial launch. It waits for the slot's command buffer before
recycling the lists. Discarding a compiled graph leaves earlier submissions
alone. Device teardown drains workers and submitted frames before freeing the
pools. Other backends return `Unsupported` for worker schedules. So does Metal on
Apple's paravirtual device, which hosted macOS CI runners expose: every command
buffer recorded through its parallel render encoders failed with an internal or
invalid-resource error and left later submissions hung. Retry compilation
with zero workers if the experiment is unsupported or lacks resources.

On a Metal host with tests and shaders enabled, run the following from the
build directory. The first invocation includes the forced ordering and delayed
completion checks. The second rotates the schedules and prints the timed
samples after six warmups. Keep Metal validation off for timings.

```sh
modules/graphics/rhi/ludus_rhi_render_tests '[recording]'
LUDUS_R15_BENCHMARK=1 modules/graphics/rhi/ludus_rhi_render_tests '[recording]'
```

The 96 × 64 painter fixture draws a scene and two blended overlay layers,
then samples the stored attachment. It compares every RGBA8 byte and each
dependency against serial execution. The first two-worker run gates the
producer until its consumer finishes recording. The timed runs use the same
cuts with the gate open. Readback waits outside the CPU execution timer.
See the [schedule comparison](../architecture/rhi-gdi.md#schedule-comparison-for-r15)
for the limits of a single-queue measurement.

### Apple M5 trial

On 19 December 2026 the macOS 26.6 Development build (Metal 25G72, LLVM
23.1.3) ran the portable raster profile with GPU timing and two frame slots.
The fixture used a single queue and one command buffer per frame. Each frame
cleared and drew two indexed scene packets, loaded and blended two layers
of 1, 16, 64, 128 or 240 draws each, then sampled the result in one serial
composite draw. The first three logical passes shared one physical pass.
With two workers the owner cut that pass in half, in packet order. The
threshold was two draws per worker. The compact variant additionally copied
the resolved pipeline and binding-set pointers into disjoint packet ranges
before dispatch. No schedule needed a scan to reconstruct command state.

The table gives median / nearest-rank p95 CPU time in microseconds, including
authoring, compilation and execution through submission. Each cell contains
64 timed frames. Every frame matched the serial pixels and dependency report.
The host was under heavy concurrent load. These numbers describe that run
and cannot establish a frame budget for a World or an isolated machine.

| Draws | Serial | One worker | Two workers | Two, compact inputs |
| ---: | ---: | ---: | ---: | ---: |
| 5 | 161 / 1049 | 458 / 5691 | 526 / 9147 | 742 / 11543 |
| 35 | 263 / 2218 | 764 / 7443 | 1154 / 13891 | 876 / 5981 |
| 131 | 349 / 763 | 611 / 9873 | 573 / 9585 | 506 / 8655 |
| 259 | 597 / 5186 | 2206 / 11875 | 2332 / 18110 | 1607 / 12739 |
| 483 | 1281 / 5504 | 2827 / 14376 | 2842 / 15795 | 2585 / 28501 |

The breakdown below gives independent p95 times in microseconds. Recording
spans the first physical pass including setup, dispatch, join and owner
bookkeeping. Setup includes the optional copy. Queue delay runs from the
owner's dispatch timestamp to the worker's start. Submit measures the Metal
commit call. Readback includes waiting for completion and the verification
copy. GPU time comes from the RHI frame timer. The columns overlap.

| Draws | Schedule | Plan | Record | Setup | Copy | Queue delay | Encode | Join | Submit | GPU | Readback |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 5 | Serial | 103 | 72 | – | – | – | – | – | 167 | 45 | 26648 |
| 5 | One | 310 | 5503 | 61 | – | 3752 | 53 | 5420 | 28 | 46 | 24309 |
| 5 | Two | 41 | 7703 | 331 | – | 3945 / 4030 | 54 / 73 | 7337 | 39 | 46 | 30565 |
| 5 | Compact | 277 | 11019 | 122 | 0.3 | 3813 / 8165 | 569 / 31 | 10948 | 180 | 129 | 30875 |
| 483 | Serial | 3883 | 1744 | – | – | – | – | – | 16 | 812 | 38332 |
| 483 | One | 3373 | 10131 | 266 | – | 3437 | 1987 | 9714 | 43 | 799 | 49212 |
| 483 | Two | 2193 | 13382 | 575 | – | 9784 / 7743 | 749 / 754 | 13156 | 41 | 776 | 30700 |
| 483 | Compact | 3314 | 26505 | 517 | 7.9 | 7114 / 11542 | 2053 / 1145 | 24267 | 63 | 770 | 33084 |

The 483-draw plan occupied 152,976 bytes serially and 153,072 with
workers. The two workers retained 32,768 bytes of encoder references across
the slots. The compact input ranges used 64 to 7,712 additional bytes of
test scratch. The rotating run peaked at 4,555,738 host bytes and 98,628
resource bytes in the RHI ledger. Those high-water marks include pools kept
across schedules and exclude driver-private allocations, thread stacks and
test scratch. No cache-miss counters were collected. The compact variant's
CPU tail improved over ordinary workers at some intermediate sizes and
regressed at both ends. The cause remains unresolved.

For the two-worker 483-draw schedule, encoding overlapped in 34 of 64
frames. The second worker finished last in 50 frames. The last finisher
differed from the longest encoder in 27. In iteration 53 the first worker
finished 128 µs after join began. The second started at 1,615 µs and
finished at 1,740 µs. Halving its duration with starts fixed moves readiness
to 1,677 µs, still limited by the second worker. This fixed-schedule estimate
excludes GPU execution and owner wakeup. The untimed test delays each
worker in turn and checks both completions before submission.

No measured size repaid the handoff at median or p95. Keep serial recording
for this profile. The results do not justify dynamic scheduling or a new
command-state index. The independent Metal SDK raster check runs
`raster_consumer --metal-recording` with a 16-layer graph and compares the
stored RGBA8 attachment using public readback tickets.

## Measured pass merging (R5)

`CompileOrderedGraph(device, graph, report, GraphCompileOptions{true, true})`
opts into consecutive raster-pass merging. The first option controls culling,
independently of merging. The existing `bool reference` overload preserves its
R3/R4 behavior: culling is disabled in reference mode and merging stays disabled.
Use `{true, false}` to compare the same live workload without merging, or
`{false, false}` to inspect every legal authored pass. Validation, owner-thread
use, frozen import revisions, retry, failure and completion contracts remain
those of [ordered graphs](#ordered-raster-graphs-r3).

The current rule requires consecutive authored, live raster passes with the same
physical color/depth attachment. Both must Store color. The earlier pass must
Store depth, and the later pass must Load both attachments, with matching
depth-read-only mode, viewport and scissor. A group targeting a single-sample
offscreen attachment can end with an authored depth Discard. The physical pass
uses the first load and the final depth store, and a later depth Load requires
the graph to initialize depth again. Read
use lists must match field by field, including order, physical resource, version,
range and visibility; only the validated color output version may advance.
Different pipelines/bindings/draw packets remain legal and execute in authored
order. Compute, declared side effects, a culled gap, intermediate clears or
discards, and changed read scopes or rectangles prevent merging. No barrier executes inside a group:
its identical external read scope is synchronized before its first pass. The
last store happens at group end. Every logical pass still updates the registry's
color/depth/version ledger and retains its packets through R2 completion.

This adapts ordinary attachment ordering from Khronos's
[Vulkan Specification, Fragment Operations](https://docs.vulkan.org/spec/latest/chapters/fragops.html)
and the W3C/GPUWeb [resource usage rules](https://www.w3.org/TR/webgpu/#resource-usages).
Thanks to their authors for specifying the ordering and usage-scope constraints.
It adds no subpasses, attachment feedback, query scope, aliasing or queue overlap.
Vulkan/Metal/WebGPU reduce render-pass/encoder starts. WebGL2 also avoids repeated
framebuffer setup and intermediate flipped sampling blits; final sampling still
uses the established texture-origin conversion.

`GraphReport` separates authored/live passes from `RasterPasses`, `ComputePasses`,
`MergedPasses` and `DrawCount`. `RasterGroup` maps each live raster pass to its first
authored group member; `GRAPH_EXTERNAL_INDEX` denotes compute/culled entries. Dependencies, names,
setup locations and logical lifetimes remain intact. Counts describe a successful
plan, excluding the facade's acquisition clear, final barriers, driver-internal
commands and presentation. A failed compile publishes no group/cost estimates.

`PlanStorageBytes` reports the graph control record and its owned payload capacities,
including unused reserved capacity; shared table-page slack and compile scratch
are accounted by `GetStorageUsage` instead. `BufferBytes` and `TextureBytes` sum all imported logical payloads,
including unused imports, initialized mip levels and private 32-bit attachment
depth. They exclude surface storage, native padding, staging, other graphs,
retired resources and unused pool objects. These values are not physical backing
or memory high-water measurements. Compilation and grouping use bounded storage;
no additional engine heap allocation occurs for grouping. Driver/browser
allocation counts remain unavailable in the current harness.

### Paired native measurements

Build the native test target with the pinned toolchain and shader tools, then run:

```bash
python scripts/benchmark-rhi \
  --executable out/build/<preset>/modules/graphics/rhi/ludus_rhi_render_tests \
  --backend metal --device '<actual GPU, OS and driver>' \
  --output out/rhi-benchmark --runs 3
```

Use `--backend vulkan` on the native Vulkan host. Record actual device identity;
software Vulkan evidence must be labelled as such. The harness compares one
binary with merging on/off, alternates which mode runs first, warms 16 pairs per
workload and records 128 pairs for each of 1/8/16/31 layers. Every completed RGBA
image must match before a result is accepted; independent red/blue pixels verify
painter order and reject identically empty results. It writes raw sample logs and JSON
with p50/p95/p99 CPU distributions, executable hash, revision, dirty state, host,
pass/draw counts and logical memory. It requires a complete sample set and fails
on an image or execution failure. Timing thresholds are not CI correctness gates.

The shared SDK fixture draws a textured/instanced scene, painter-ordered overlays
with differing hues/alpha and immutable binding snapshots, then samples the attachment into the
surface. Setup CPU time includes authoring/compile; execute CPU time includes
preflight/acquire/encode/submit. The subsequent full-image readback forces real
completion outside those timers. Its host wait duration is neither GPU duration
nor input-to-display latency. The original R5 harness leaves GPU timestamps,
presentation latency and physical backing unavailable (`null`), never zero.
[R7 measurement](#gpu-measurement-and-qualification-r7) adds optional device-clock
intervals and scoped native API allocation observations.

Initial evidence, 2026-10-11: base `f9cc7c8` plus this R5 implementation, pinned
Clang 18.1.8, Development/RelWithDebInfo, no PCH, Apple M5 (8 GPU cores), Metal 4,
macOS 26.6 (25G72), headless 96x64. Three runs passed 3,072 measured submissions
and every paired full-image comparison. Generated results live in
`out/r5-painter-measurements/report.json` and `run-*.log` in the task worktree.

| Layers | Raster scopes off/on | Median execute CPU off/on (µs, range across three runs) | p95 execute CPU off/on (µs, range) |
| --- | --- | --- | --- |
| 1 | 2 / 2 | 23.9–25.9 / 23.7–26.0 | 27.5–94.7 / 28.1–82.2 |
| 8 | 9 / 2 | 47.4–65.9 / 22.2–31.5 | 51.1–107.6 / 26.1–91.0 |
| 16 | 17 / 2 | 85.0–105.6 / 27.6–33.0 | 95.6–208.2 / 35.0–54.2 |
| 31 | 32 / 2 | 209.2–272.0 / 42.0–58.8 | 245.0–405.6 / 52.8–89.2 |

Setup medians remained approximately 2.4–2.9, 6.3–8.8, 13.0–15.3 and 32.0–42.8 µs
across the corresponding paired workloads. Both modes used 82,704 bytes of fixed
plan-slot storage, 308 logical buffer bytes and 49,168 color/depth bytes; neither
mode changed draw count or frame buffering. Host load produced visible tail variability. The single-layer control had no
consistent benefit. **Decision: adopt only as an explicit opt-in** for compatible
pass-heavy workloads. These tiny headless scenes establish an explainable CPU
benefit, not a universal renderer/GPU/latency budget. Measure the target consumer
before enabling it. Parallel recording, async queues, bindless services and native
heap aliasing remain deferred pending their own workloads and evidence.

Unit regressions cover boundary mismatches, retained detached packets, versioned
attachments, undefined discarded roots, skipped acquisition/retry and GPU-gated
retirement. Native tests compare complete merged/unmerged images at all four
sizes; the installed browser consumer compares `merge`/`merge-reference` on forced
WebGPU/WebGL2 and tests Auto fallback. Existing fullscreen, raster, multipass,
compute/CPU, upload/readback, resize and loss suites remain acceptance regressions;
those cases have no new speedup claim. Physical/hosted browser, Vulkan/Wayland and
presentation qualification are separate from software Chromium and headless Metal.

### Final depth discard: physical Vulkan qualification

On 2026-12-03 UTC, the final-depth-discard section of
[`raster_render_tests.cpp`](../../modules/graphics/rhi/tests/raster_render_tests.cpp)
passed on a physical Intel UHD 620 (WHL GT2, PCI `8086:3ea0`), Ubuntu 26.04.1,
Clang/LLD 23.1.4. The headless target was 96 × 64 RGBA8. Each driver profile ran
three repetitions of 144 paired merged/unmerged frames: 432 complete-image
comparisons per profile, including 48 warmup pairs and 384 timed pairs. Every
comparison passed, including the independent foreground/background probes.
The four draws used three raster scopes without merging and two with merging,
including the final composite. Available per-pass GPU timings matched those
physical scope counts and the logical member counts.

| Process-selected Intel driver | Median GPU frame duration, unmerged (µs) | Merged (µs) |
| --- | --- | --- |
| Installed Mesa 26.0.8-1ubuntu0.3 | 132.08–132.29 | 122.50–122.75 |
| Staged Mesa 26.2.4-1ubuntu1~26.04.1 | 144.25–144.42 | 128.08–128.33 |

Ranges contain the medians of the three runs, with 128 measured samples per
mode per run. These are device-clock frame intervals, separate from the logged
CPU setup, encoding and completion waits. The tiny fixture does not establish a
general performance gain or tile-memory traffic reduction. Attachment-traffic
counters were unavailable. Driver selection was process-scoped; the system
driver configuration was unchanged.

Supplemental checks on the same physical device rejected a later depth load
after the discarded frame with `InvalidDescription`, with merging both disabled
and enabled. Preserved-depth controls were admitted in both modes. A side effect
between otherwise compatible raster passes retained two separate scopes through
execution and GPU timing readback. The four canonical `[merge]` contract cases
also passed (567 assertions), covering boundary mismatches, versioned attachment
chains and retained submission lifetimes.

Representative merged/unmerged raw readbacks were byte-identical, including
between the two driver profiles. A private fault variant disabled depth testing
only for the merged overlay draw; its full-image comparison failed on both
drivers with 3,696 differing pixels. The unmerged control remained byte-identical
to the clean frame. Both original positive test targets passed again afterward.
No production implementation or canonical fixture predicate was changed.

The tests used the verified relocated Development SDK from
`40ca2b52eda1079a96084bc134375f604eb1063f` and fixture snapshot
`c750d9f66769efa7abe341c774f9e7de35d7b4aa`. RHI, Platform, Foundation and the
shared frame/shader fixture sources are unchanged between those revisions.
This is additional physical Vulkan evidence for the bounded single-color,
single-sample trial. It does not qualify renderer integration, other backends,
presentation, or the combined develop batch. The existing tile-device evidence
and separate renderer integration scope remain recorded in
[#1318](https://github.com/The-Ludus-Project/Ludus/issues/1318).


## Scalable resource and plan storage (R6)

Set `DeviceDescription.Storage` before `CreateDevice`. The ready
`DeviceInfo.Profile.Storage` copies those maxima and byte budgets; changing the
original description cannot change an active device. Counts must be nonzero and
below `UINT32_MAX`, and both byte budgets must be nonzero. These are admission
ceilings, not eager reservations or promises that every combination fits memory.
Query enabled raster limits as well as the copied storage profile.

```cpp
rhi::DeviceDescription description;
description.Storage.ResourcesPerKind = 128;
description.Storage.ResourcesPerGraph = 160;
description.Storage.PassesPerGraph = 64;
description.Storage.DrawsPerPlan = 1536;
description.Storage.DrawsPerFrame = 2048;
```

The registry and Vulkan/Metal/WebGPU/WebGL resource tables grow in stable pages.
Batch and graph payloads grow during setup, and compilation allocates its scratch
and full diagnostics before execution. Frame admission prepares completion
records before acquiring the target. Vulkan also prepares its configured
`RasterPassStates` metadata cache before a frame; the default retains the
historical 192 format/load/store/depth combinations. Other backends encode that
state directly. Execution cannot grow engine storage.
Whole-batch/graph frame-limit rejection happens before native draw work and
preserves the plan for retry or discard. General limits do not enlarge the
fullscreen compatibility facade or fixed upload/readback staging rings. Optional
RT0 records now use the same stable-page host accounting with independent
`StorageLimits::RayResourcesPerKind`; `RayInstances` requests the static TLAS
instance ceiling reported by `RayCapabilities::MaxInstances`. Instance identity
representation/device bounds and per-resource ray byte budgets remain enforced.
Ray allocation telemetry retains `GetRayAllocation`/`GetRayResourceStats`;
structure/buffer/scratch bytes stay in those categories rather than general
`ResourceBytes`. See [renderer L5.1](../architecture/renderer-systems.md#l51-budgeted-scene-capacity).

`GetStorageUsage` copies current and peak accounting without allocating or
waiting. `HostBytes` includes registry/backend metadata, optional retained CPU texture copies, owned packet/use/report
arrays, compiler scratch, index shadows, page slack and overlapping allocations
while growing. `ResourceBytes` counts logical buffer bytes and initialized texture
mip extents, including private 32-bit depth for attachments. RGBA16F color counts
eight bytes per texel. Pending creation, detached dependencies and submitted uses
retain the charge until physical retirement. These counters exclude allocator
headers, native driver padding/metadata, facade targets and transfer staging; they
are not physical or resident GPU-memory measurements (R7).

Resource/plan operations report `CapacityExceeded` for capacity/budget pressure
and `OutOfMemory` for allocation failure. Direct frame admission reports
`DeviceStatus::Failed` when metadata preparation cannot fit/allocate, before
acquiring the target; the ready device remains available for retry. Startup
reports failure if a new host budget is below already committed metadata. Failed creation preserves caller outputs and refunds logical
resource reservations. Setup can retain successfully allocated spare capacity
when a later allocation fails; that capacity stays charged and reusable. Stable
metadata pages are retained across shutdown/restart so late browser callback
addresses remain valid. A new device cannot choose a host budget below those
committed pages. Peaks describe the process storage epoch, rather than resetting
on each device. Shutdown/loss still releases native objects and invalidates old
handles, plans and completion tokens.

`GraphReport` keeps bounded copied prefixes for compatibility; `PassCount`,
`ResourceCount` and `DependencyCount` cover the complete plan. After a compile attempt, call `GetGraphPassDiagnostic`,
`GetGraphResourceDiagnostic` and `GetGraphDependency` with authored/indexed
positions. Queries copy into caller-owned output, allocate nothing, and remain
valid until graph mutation, discard or consumed execution. Missing diagnostics,
invalid indices or stale handles preserve output.

The [public SDK fixture](../../tests/sdk_consumer/r6.cpp) creates at least 72
objects of every supported general resource kind, executes 405 prepared draws
across 40 graph passes, and submits a separate 1,100-draw batch. Browser tests
compare complete graph/direct images on forced WebGPU, forced WebGL 2 and both
Auto paths. The native target `ludus_rhi_r6_consumer` exercises the same public API.
Reference-backend tests additionally cover all nine kinds at 80 objects each,
retained slot reuse, pending byte pressure, allocation rollback, checked host
arithmetic, high-index WAR hazards and more than 512 diagnostic dependencies.
These fixtures prove capacity/correctness; hardware performance remains R7.


## GPU measurement and qualification (R7)

`measurement.h` adds optional frame probes, scoped allocation/retirement snapshots
and selected-adapter observations. The public declarations own the API contract.
Enable `DeviceDescription::EnableGpuTiming` before startup, then arm between frames:

```cpp
#include <ludus/graphics/rhi/measurement.h>

// device/surface were created with EnableGpuTiming = true.
const auto armed = ArmGpuTiming(device);
if (armed == RasterStatus::Ready)
{
    // Submit an ordinary frame, command batch, or ordered graph.
    // Later, on the owner thread, poll without waiting:
    GpuTiming sample;
    if (GetGpuTiming(device, sample) == RasterStatus::Ready &&
        sample.State == GpuTimingState::Available)
    {
        const auto elapsedNanoseconds = sample.DurationNanoseconds;
        // Record elapsedNanoseconds alongside a separate CPU sample.
    }
}
```

There is one optional probe per session, independent of general resource/plan
capacity. A skipped acquire keeps it armed; a recording frame also remains armed
until submission. An armed/pending sample cannot be overwritten. Terminal samples
persist until re-armed; destroying the device cancels them. Native teardown uses
the existing drain before releasing query storage. WebGPU map callbacks carry a
non-reused generation, so late callbacks after loss/destruction cannot publish into
a new probe. Timing-disabled sessions issue no timing commands.

The observed interval encloses the acquired frame's clear, graph pass transitions,
raster and compute commands. It is an elapsed device-clock interval, including GPU
stalls; WebGL can include idle gaps while the CPU feeds commands. It excludes the
later readback and display journey and does not measure GPU busy-cycle totals.
CPU acquire/encode/submit, queue completion, GPU elapsed time and presentation
completion remain separate observations. No result correlates device and CPU clock
epochs or substitutes CPU elapsed time when a GPU result is unavailable.

| Backend | Timing implementation | Precision and unavailable results |
| --- | --- | --- |
| Metal | Retained command buffer; `GPUStartTime`/`GPUEndTime` after successful completion | API exposes seconds, but no precision guarantee; tick/valid-bit observations remain unknown. Invalid timestamps and command errors produce explicit terminal states. |
| Vulkan | Two timestamps enclosing the graphics command buffer, nonblocking availability polling | Queue `timestampValidBits` and device `timestampPeriod` are reported. Modular rollover is allowed only when the independent CPU elapsed bound is shorter than one counter period; ambiguous wraps are disjoint. A CPU bound validates the counter, never supplies the GPU duration. |
| WebGPU | Optional `timestamp-query`, requested only when supported and opted in; two empty compute marker passes and asynchronous resolve/readback | Four valid indices work around the pinned emdawn bridge's handling of absent indices. Indices 0/3 enclose every frame encoder. Privacy quantization/accuracy is unknown; a genuine quantized zero remains available. Unsupported timing does not fabricate a duration. |
| WebGL2 | Optional `EXT_disjoint_timer_query_webgl2` elapsed query | Query availability is polled after returning to the event loop. `GPU_DISJOINT_EXT`, unsafe JavaScript integer results and context loss invalidate the result. Counter bits are reported; tick/precision are unknown. |

Thanks to Apple for [command-buffer timing](https://developer.apple.com/documentation/metal/mtlcommandbuffer/gpustarttime)
and [resource allocation sizes](https://developer.apple.com/documentation/metal/mtlresource/allocatedsize),
Khronos for [Vulkan timestamp queries](https://docs.vulkan.org/spec/latest/chapters/queries.html)
and the [WebGL timer-query extension, revision 4](https://registry.khronos.org/webgl/extensions/EXT_disjoint_timer_query_webgl2/),
and W3C/GPUWeb for [pass timestamps and query resolution](https://www.w3.org/TR/webgpu/).
The implementation adapts their lifecycle and availability contracts; it does not
copy their sample code or assume common CPU/GPU epochs.

### Memory observations and reporting cost

`GetStorageUsage` retains R6's host/logical high-water counters.
`GetAllocationTelemetry` counts general raster/compute buffer and texture logical
bytes through deferred retirement. Its resource API bytes use Metal `allocatedSize`
or Vulkan VMA allocation spans, including private depth and retained texture-upload
backing. Detached resources remain charged until dependencies and GPU completion
permit physical release. Views/bindings do not double-count shared backing.

Vulkan also reports actual `vkAllocateMemory` block bytes in the raster allocator,
including pool slack, transfer rings and ray allocations sharing that allocator.
That broader scope is explicitly separate from general resource binding spans;
it excludes the facade and swapchain. Thanks to AMD GPUOpen for
[Vulkan Memory Allocator statistics](https://gpuopen-librariesandsdks.github.io/VulkanMemoryAllocator/html/statistics.html),
which distinguish block bytes from allocation bytes. Metal has no corresponding
allocator-block observation. WebGPU/WebGL texture backing is opaque, so complete
resource API byte totals are unavailable on those backends. No partial sum becomes
a complete total. Physical residency remains unavailable everywhere; API allocations,
VMA block bytes and unified-memory allocations must never be relabelled as physical
VRAM/residency. General scope excludes facade/surface storage, transfer rings and
ray objects; use the broader Vulkan block field or the existing ray contract for
those separately identified scopes.

Peaks of API spans and allocator blocks are **observed peaks at query calls**;
intervening allocation spikes can be missed. Sample at meaningful setup, submission,
retirement and resize boundaries. The R6 logical/host peaks are continuously tracked
by their owning counters. Reporting traverses current resource records and, on
Vulkan, VMA statistics; it waits for no GPU and allocates no engine storage, but is
not a constant-time hot-path operation. Timing setup/polling and extra marker/resolve
commands also cost work. The paired harness records arm and poll/report CPU cost and
runs the same workload with instrumentation disabled to expose that cost.

### Named qualification records

```bash
python scripts/benchmark-rhi \
  --executable out/build/<preset>/modules/graphics/rhi/ludus_rhi_render_tests \
  --backend metal --device '<GPU, OS and driver label>' --gpu-timing \
  --qualification-name '<stable hardware-host-workload name>' \
  --output out/rhi-qualification --runs 3
```

The runner preserves raw logs and writes a versioned `report.json` with the actual
selected-adapter observation, caller's host label, host OS, relevant enabled profile
(raster/compute/ordered graph and resource/draw maxima), source revision/dirty state,
executable hash, capture time, 96x64 workload, shader-enabled binary, warmup and
sample identities. Each 1/8/16/31-layer merged/unmerged workload has CPU and available
GPU p50/p95/p99 distributions, explicit GPU state counts, precision observations,
logical/API/allocator memory scopes and sampled peaks. It rejects missing/duplicate
samples, nonfinite values and a duration attached to an unavailable result. Timing
thresholds are evidence, not correctness gates. Every paired complete image and
independent painter-order pixel must pass first. Controls use the same executable,
adapter and workload with timing disabled; their results are retained separately.

A record observes physical GPU identity only when the selected backend identifies
hardware and reports its name. Software or privacy-hidden identities remain open.
Physical residency, input-to-display observations and unexecuted host/surface
journeys stay `null`/`open`. Local localhost software-browser coverage does not
qualify a deployed hosted-browser journey or a physical browser GPU. A destroy/
restart test does not qualify actual hardware loss/recovery.

Initial R7 evidence, 2026-10-12, base `5014834` plus this implementation (dirty tree
recorded): Clang 18.1.8, Development/RelWithDebInfo, no PCH, Apple M5, macOS 26.6
(25G72), headless 96x64. The named `apple-m5-metal-headless-r7` record passed three
runs: 3,072 instrumented samples plus 3,072 control samples, with every paired full
image correct. Resource logical bytes were 98,628; resource API allocation bytes
and observed peak were 197,044. Physical residency, allocator block sizes and display
latency remained unavailable. Raw evidence lives in the task worktree's ignored
`out/r7-qualification/`; the checked-in evidence is this summary and reproducible
fixture/runner.

| Layers | GPU median off/on (µs, range across three runs) | GPU p95 off/on (µs, range) |
| --- | --- | --- |
| 1 | 25.38–52.88 / 25.25–53.96 | 26.00–68.83 / 26.00–69.75 |
| 8 | 66.54–67.75 / 25.04–25.25 | 69.25–73.38 / 25.75–26.62 |
| 16 | 128.38–349.54 / 25.12–27.88 | 367.75–415.46 / 25.75–29.12 |
| 31 | 473.12–544.79 / 28.25–31.00 | 503.46–885.00 / 28.79–36.38 |

Here off/on means **pass merging**, with timing enabled in both modes. Median probe
arm cost was 41–83 ns and combined poll/memory-report cost 375–792 ns; these are CPU
observations on this workload, not universal overhead guarantees. Variability in
unmerged runs is retained rather than filtered out.

| Named journey | Current evidence |
| --- | --- |
| `apple-m5-metal-headless-r7` | Paired physical GPU measurements and scoped memory above; enabled raster/compute/ordered graph, 64 resources per kind and 1024 frame draws. |
| `apple-m5-cocoa-r7` | Real WindowServer/Metal test: zero-size skip, 160→80→96 pixel target resize, acquired dimensions, completed timing, pending teardown, stale owner and device restart. Display latency and hardware-loss recovery remain open. |
| `chromium-140-software-local-r7` | Installed SDK, pinned Emscripten 4.0.23/emdawn and Chromium 140.0.7339.186: WebGPU/WebGL multipass pixels/timing, unsupported optional feature, delayed map callback after device loss, plus R1–R6 conformance. Physical GPU/hosted deployment remain open. |
| `vulkan-physical-wayland-r7` | Open: requires a named physical Vulkan GPU, driver and compositor/session, resize/loss journeys and measurement records. CI software Vulkan correctness is separate. |
| `hosted-browser-physical-r7` | Open: requires a deployed origin, actual browser/OS/GPU observation, canvas resize/device-loss/recovery and CPU/GPU distributions. Privacy-hidden identity/residency/display observations remain open. |

R7's measurement API and qualification workflow are implemented. Physical Vulkan/
Wayland and deployed physical-browser qualification remain explicit acceptance
work; the initial Metal and software-browser results do not close those gates.

### Resource slot lookup during Editor scene replacement

This profile measures the portable RHI registry's search for the first reusable
slot after the removal of a redundant retirement collection. The baseline is
`c6c69b18b`. Its slot lookup, retirement collector and Metal resource creation
code match `develop` at `9b3fefea6`. A free-slot queue would need to preserve
completion-gated reuse and stale-handle rejection.
[Issue #1361](https://github.com/The-Ludus-Project/Ludus/issues/1361) ·
[PR #1348](https://github.com/The-Ludus-Project/Ludus/pull/1348) ·
[Registry lifetime rules](../architecture/rhi-gdi.md#identity-and-physical-lifetime)

The Editor's `RenderGraphPreview` rendered the cooked World through the
prebuilt default raster graph at 640 × 480 on a headless Metal device. Each
replacement changed a mesh item's transform and advanced the content revision.
The previous revision remained drawable until the new one presented. The timing
window began after scene decoding and World extraction and ended on the new
drawable frame.
It summed monotonic elapsed time spent inside the owner-thread preview ticks,
excluding the waits between ticks and including work the thread did in its
calls to Metal. These are CPU-side durations. Per-kind occupancy counts owned
records, including records retained after their public handles were released.

The probe timed the free-slot scan up to the first reusable record or the end
of allocated storage. Host page growth and backend table growth were outside
this interval. Retirement covers RHI collection, including completion polling
and native destruction. The Metal creation interval excludes texture data
copies and mutable uploads, which were timed separately. Metal
`newBufferWithBytes` allocates and copies in one call, so its cost has a combined
row. The renderer's scene-build interval and the total preview tick interval
contain their child measurements.

Measured on an Apple M5 with an 8-core Apple GPU and 16 GiB of unified memory,
macOS 26.6 (25G72), and a Clang 23.1.3 Development / RelWithDebInfo build.
Each run measured 12 replacements after two warmups. Other local work was
active, so wall-time tails include host scheduling delays. The empty timer
pair averaged 24.4 ns for Sponza and 34.2 ns for Bistro over 4,096 iterations.
The table reports raw timings. The nearest-rank p95 is the largest of the 12
observations.

- Intel Sponza with curtains had 32 meshes, 32 render items and 5,744,384 triangles.
- PBRT Bistro had 136 meshes, 136 render items and 2,838,960 triangles.

| Total CPU-side time per replacement in ms (minimum / p50 / p95) | Intel Sponza with curtains | PBRT Bistro |
| --- | --- | --- |
| Slot lookup | 0.118 / 0.315 / 1.807 | 10.222 / 33.205 / 62.068 |
| Retirement collection | 94.580 / 174.589 / 353.077 | 2,250.517 / 3,114.323 / 4,247.529 |
| Native resource creation | 3.512 / 23.512 / 55.504 | 75.339 / 151.643 / 297.892 |
| Metal buffer creation and initial copy | 2.012 / 8.516 / 19.438 | 13.013 / 36.139 / 76.408 |
| Inline texture uploads | 0.256 / 0.355 / 3.299 | 1.892 / 7.315 / 28.926 |
| Mutable uploads | 0.000 / 0.000 / 0.000 | 0.000 / 0.000 / 0.000 |
| Renderer scene build | 3,325.731 / 5,327.890 / 8,839.485 | 5,385.586 / 6,724.366 / 9,361.849 |
| Owner-thread preview ticks | 3,564.153 / 5,806.538 / 9,586.340 | 5,789.767 / 7,423.427 / 10,143.509 |

Occupied slots before replacement and at the peak of each measured replacement.
The configured raster limit was 4,096 slots per kind.

| Pool | Intel Sponza with curtains | PBRT Bistro |
| --- | --- | --- |
| Buffers | 108 → 147 | 420 → 563 |
| Textures | 98 → 134 | 326 → 466 |
| Texture views | 233 → 466 | 961 → 1,922 |
| Samplers | 66 → 130 | 274 → 546 |
| Shader modules | 30 → 30 | 30 → 30 |
| Binding layouts | 10 → 10 | 10 → 10 |
| Binding sets | 36 → 70 | 140 → 278 |
| Raster pipelines | 65 → 65 | 65 → 65 |

Sponza made 406 lookups per replacement. They accounted for a median of 0.006%
of scene-build time and a maximum of 0.037%. Bistro made 1,654 lookups per
replacement, with a median share of 0.517% and a maximum of 0.725%. These
measurements support keeping the existing scan at the observed occupancies on
the Metal Editor raster path. The raw samples and temporary probe are in the
task worktree under `out/slot-profile/`.


## Mutable transfers and mip initialization (R8)

Include `ludus/graphics/rhi/lifetime.h`. The ready portable raster profile
supports existing-buffer updates for every enabled buffer role, and 2D
`Rgba8Unorm` texture updates, GPU copies and readbacks on Vulkan, Metal, WebGPU
and WebGL 2. Other transfer formats return `Unsupported`; R9 extends texture
formats/types/views. `FormatCapabilities::Uses.CopySource` and `CopyDestination`
report the enabled RGBA8Unorm transfer profile and can be required at startup. Allocation descriptions, sizes, formats and roles stay fixed.
Every call uses the device/context owner between frames.

### Mutate, complete and release

`RequestBufferUpdate(device, buffer, offset, bytes, size, ticket)` copies caller
bytes before returning. Offset and size must be multiples of four, nonzero,
and within the original buffer allocation and configured transfer limit.
Index-buffer CPU validation copies change with accepted updates, so later draw
validation checks the updated indices. A pending destination returns `NotReady`
without publishing a ticket. Only `Pending` with a newly owned ticket accepts a
mutation; preflight failures preserve the output and destination.

The conservative mutation rule rejects `InvalidState` while a binding/view,
retained batch, graph, ray input or transfer holds a destination lease, or a
submitted frame's actual GPU completion is outstanding. Release those owners
and poll completion before retrying. Even disjoint byte/mip rectangles share
this whole-resource rule. Retained records and host-visible memory are never
rewritten beneath accepted work. Transfer commands use the existing ordered
queue; no separate transfer queue or automatic resource renaming is promised.
Accepted writes advance the R3 content revision after successful completion.
Graphs import the resulting revision once the transfer has completed and its
ticket is released; retained graphs reject external mutation.

`TransferTicket` owns notification, staging and destination/source leases.
`GetStatus` or `PollLifetime` polls without waiting. The destination stays
`Pending` until actual completion; a terminal transfer failure makes it failed
rather than exposing uncertain contents. Release the ticket after completion
before mutating again. `Release` can cancel notification early, but accepted
GPU writes still execute. Destroying public handles also leaves physical backing
retained until completion. Cancellation is not rollback.

### Write an idle buffer without a ticket

`WriteIdleBuffer(device, buffer, writes)` replaces any number of byte runs in one
call and returns with the buffer `Ready`. It is not limited by `TransferBytes`,
and its cost follows the written bytes. Use it with a small ring of copies: draw
one copy while the GPU still reads another, and write a copy that nothing uses.

The rules above still apply. A buffer that a lease or a submitted frame holds
returns `InvalidState`, and one with an unfinished mutation returns `NotReady`.
Try another copy, or create one. A buffer from `RequestUpload` returns
`Unsupported` where only the GPU can write its memory. None of these change the
buffer. After any other failure its contents are unspecified, so replace it.

On Metal and Vulkan the bytes go straight to the memory that `CreateBuffer`
mapped. WebGPU and WebGL order the write before later commands. D3D12 queues a
copy from staging, so a second write waits until the first has finished.

### Texture rectangles and rows

`TextureRegion{mip, x, y, width, height}` selects a nonempty top-oriented rectangle
within one allocated mip. `RequestTextureUpdate` consumes exactly
`rowPitch * height` bytes, with four-byte row alignment and at least `width * 4`
bytes per row. Padding is ignored. The service packs texels into owned,
256-byte-aligned staging rows on every backend; both caller bytes and internal
packed bytes must fit the configured slice. Checked arithmetic rejects
out-of-range coordinates, mip indices, pitches and overflow before native work.
CPU-retained texture content remains immutable; updates/copy destinations with
`RetainCpuContent` return `Unsupported` so ray/reference shading cannot see a
stale shadow. Partial updates preserve the remaining initialized texels.

`RequestTextureCopy` copies equal-sized rectangles of distinct `Rgba8Unorm`
textures entirely on the GPU. Source mips must be initialized. Same-texture
copies reject, including disjoint rectangles; no overlapping-copy semantics are
inferred. It retains the source and consumes an upload-direction request slot,
but does not stream its pixels through caller memory.

`RequestTextureReadback` shares `ReadbackTicket`, `GetStatus`, `CopyReadback`
and `Release` with buffer readback. The source mip must be initialized and the
caller pitch must meet the same row rules. Call between frames on the ready
owner thread with a null ticket. An accepted request returns Pending and publishes
an owned ticket; poll its status and release it once, including on cancellation.
Once Ready, copy-out returns
`rowPitch * height` bytes in top-oriented row order and zeroes row padding.
Pending, undersized output and failures preserve caller bytes. Native mappings
are never exposed. WebGL reads the sampled backing's logical row order and
maintains its flipped render backing when an attachment is mutated, preserving
later `Load` passes.

### Incremental initialized mip residency

Set `TextureDescription::DeferredInitialization = true` and pass an empty
upload to allocate undefined `Rgba8Unorm` sampled mips. Attachments and copied
CPU content cannot use this option. Each undefined mip requires a complete-mip
update/copy: rectangle patches cannot prove that the remaining texels exist.
Only successful GPU completion marks that mip initialized. Initialized mips may
subsequently accept partial updates and readbacks.

`GetTextureResidency` returns allocated mip count, an initialized-mip bit mask
and logical initialized texel bytes. These are content-validity observations,
not physical residency, sparse allocation or an eviction policy. All backing is
charged to the R6 resource budget at creation, including undefined mips.
The initial sampled view spans the complete allocation and rejects until every
mip is initialized. This makes R8b's incremental initialization usable safely
with R8b. R9a's partial sampled views can now expose initialized mips before the
remaining mips are defined. R3 hazards remain conservative whole-resource hazards.

For example, an 8-by-4 texture with three mips begins with mask `0` and no
initialized bytes. Complete mip uploads publish masks `1`, `3`, then `7`, with
128, 160 and 168 logical bytes respectively. A full-resource sampled view is
legal only after mask `7` and transfer completion.

### Staging budgets and qualification

`DeviceDescription::Storage.TransferSlices` configures 1–4 requests per direction.
`TransferBytes` configures a four-byte-aligned 256–262144-byte staging slice;
invalid configuration rejects startup. Defaults preserve R2's four 256 KiB
slices. `GetLifetimeCapabilities` reports the configured values. Upload creation,
mutations and texture copies share upload-direction slots; buffer/texture
readbacks share readback slots. Completed owned tickets and cancelled unfinished
work retain their slots. Backends allocate slices lazily, bounded by twice
`TransferSlices * TransferBytes` per session; the existing fixed CPU packing/
copy-out scratch is separate. Transfer staging remains separate from R6's logical
resource budget. R7 Vulkan allocator-block telemetry includes its allocator
staging; general resource allocation telemetry keeps its documented scope.

Metal retains shared staging until command-buffer completion. Vulkan retains
mapped slices, command buffers and fences, flushes uploads, invalidates readback
and applies whole-resource transfer/host/shader dependencies. WebGPU waits for
validation, queue progress and read mapping independently; late callbacks keep
cells occupied across restart. WebGL uses fenced pixel-pack/unpack buffers and
zero-timeout polls. A post-command GL error closes the session before unsafe
reuse. Native teardown may wait; requests and polls do not issue blocking GPU
waits. Driver calls can still incur host cost.

[R8 implementation, PR 219](https://github.com/The-Ludus-Project/Ludus/pull/219), starts from
merged R7 revision `6828502`. The R8 reference tests cover output preservation, checked ranges/pitches,
initialized sampling, copied source bytes, retained bindings/batches/graphs,
unfinished frame ordinals, copy-source destruction, cancellation, pressure,
terminal failure and loss/restart. The native and installed-SDK `r8.cpp` journey
uses two 4 KiB slices, updates uniform/vertex data, incrementally initializes
three mips, copies a rectangle after which its source is destroyed, checks
padded buffer/texture round trips, and renders/readbacks the resulting four-color
image. Browser conformance compares complete images on forced WebGPU, forced
WebGL 2, Auto and authored fallback. Pinned CI additionally runs Vulkan validation,
sanitizers, browser validation, static analysis and public SDK documentation.
The browser harness also rejects an injected invalid texture copy and proves
that delayed completion after device destruction cannot publish old work.
Software Chromium acceptance does not establish physical-browser performance;
R7's open hardware/host qualification gates remain open.


## Texture types, formats and views (R9)

R9a adds original-format sampled color views and uploaded `Rgba16Float` mip
chains. R9b adds `D2Array` and `Cube`; R9c adds `D3` volumes and optional
`Bc1RgbaUnorm`/`Bc3RgbaUnorm` encoded textures. These operations use the existing
RHI identities, R2 retention and R3 whole-allocation GDI hazards. They do not
introduce bindless descriptors, finer synchronization or sparse backing.

### Creation and packing

`TextureDescription.Dimension` selects `D2`, `D2Array`, `Cube` or `D3`.
`DepthOrLayers` is one for D2, an immutable layer count for D2Array, exactly six
for Cube, or the base depth for D3. Cube faces must be square and upload in
**+X, -X, +Y, -Y, +Z, -Z** order. Volume depth halves at each mip, clamped to one;
array layers and cube faces never shrink. Attachments and retained CPU content
remain D2; deferred initialization and mutable R8 transfers remain RGBA8 D2.

Uploads contain every mip in ascending order. Each mip contains all of its
layers/faces/depth slices in ascending order. For an uncompressed format a
slice occupies `RowPitch * mipHeight` bytes. For BC it occupies
`RowPitch * ceil(mipHeight / 4)` encoded bytes. BC1 uses eight bytes per 4-by-4
block; BC3 and the R18 BC5 profile use sixteen. Pitches must cover `ceil(mipWidth / 4)` blocks and be
multiples of the block byte count. Base BC width/height must be multiples of four
unless `HasUnalignedBlockExtents` is enabled (native Vulkan/Metal profiles);
small tail mips and unaligned native base edges still occupy complete blocks. There is no compression,
format conversion, mip generation or implicit padding insertion.

Mips must be tightly concatenated; supplied offsets and the exact total byte
length are validated before backend work. Uncompressed pitches are four-byte
aligned (binary16 RGBA pitches are eight-byte aligned). HDR bytes are original
IEEE binary16 channel encodings. Creation consumes/copies all caller bytes and
metadata before returning; `Pending` owns asynchronous validation/upload work.
The complete borrowed blob, including row padding, retains the existing
`RasterCapabilities.MaxTextureUploadBytes` limit; the logical allocation separately
consumes `StorageLimits.ResourceBytes`. This is independent of buffer allocation size
and of the R8 transfer-ring slice size.
Logical allocation bytes include every slice and rounded-up compressed block,
and independently consume `StorageLimits.ResourceBytes`. The dimension/layer
maxima do not reserve memory or remove these byte limits. Required mip counts
are bounded by the selected dimension's largest enabled spatial extent; array
layer and cube face counts never add mip levels.

### Views and bindings

The legacy `CreateTextureView(device, texture, output)` selects the allocation's
full dimension and range. The overload taking `TextureViewDescription` selects
mip and layer ranges; zero counts mean the remaining range. Shader LOD zero
refers to `BaseMip`, and shader array layer zero refers to `BaseLayer`. An
array/cube may expose a single layer as D2. Cube views select all six faces;
D3 views select mips, with no layer/depth-slice reinterpretation. Formats cannot
be reinterpreted. `TextureAspect::Color` is enabled; Depth/Stencil explicitly
use the separately enabled [R10 private-aspect sampling profile](#attachment-extensions-r10).

Only selected sampled mips must be initialized. Thus a deferred RGBA8 texture
with only mip two initialized can expose `{ .BaseMip = 2, .MipCount = 1 }`;
the legacy full view still rejects. Attachments retain the existing clear/store
rules. A view retains its allocation after the public texture owner is destroyed.
All views, bindings, batches, graphs and submitted uses still exclude mutable
transfers on that whole allocation, even for disjoint ranges. GDI recognizes all
new sampled binding kinds and checks initialized views before executing reads.

`RasterBindingKind::Texture2DArray`, `TextureCube` and `Texture3D` must match the
view dimension. A mismatch rejects binding creation before native work. The
offline shader helper reflects each target independently and checks the emitted
WGSL and combined GLSL ES sampler dimension. Metal also verifies its native
pipeline reflection. Descriptor arrays and compute-stage texture bindings
remain outside this profile. `SamplerDescription.W` selects volume-depth
addressing; mip filtering must be enabled to sample LODs beyond level zero.

### Enabled backend matrix

| Operation | Vulkan | Metal | WebGPU | WebGL 2 |
| --- | --- | --- | --- | --- |
| Normalized D2/array/cube/volume upload and sampling | Queried | Enabled | Device limits | Context limits |
| Original RGBA16F upload and sampling | Queried | Enabled | Enabled | Enabled |
| Original-format mip/layer color views | Native views | Native views | Native views | Budgeted sampled copies |
| BC1/BC3/BC5_UNORM D2/array/cube upload and sampling | Enabled BC feature + format queries | Device BC support | Enabled `texture-compression-bc` | Unsupported |
| BC volumes, cube arrays, format reinterpretation | Unsupported | Unsupported | Unsupported | Unsupported |
| HDR partial view without float color attachment support | Queried | Enabled | Enabled | Unsupported |

`FormatCapabilities.MaxArrayLayers`, `MaxCubeDimension`, `MaxDimension3D` and
`PartialViews` describe enabled operations, not raw hardware potential. Array
layers and volume extents use independently enabled backend limits; mip chains
remain bounded at sixteen. R18 removes the historical 4096 sampled 2D/cube ceiling. Vulkan
queries combined image usage/type/creation flags; browser limits come from the
enabled device/context. Compression is independently optional. Required and
preferred format entries may specify `Dimension`, `MinDepthOrLayers` and
`PartialViews`; startup reports unmet constraints before Ready.

WebGL 2 has no native texture views. A partial sampled view owns a GPU copy of
its range, rebased to mip/layer zero. Its logical bytes consume `ResourceBytes`
while retained, and destruction follows the usual completion gate. Full views
share the backing. Float snapshot copies require the enabled float color-buffer
extension. These copies preserve sampled texel order without introducing an
attachment flip. API allocation/residency remains unknown on the browser paths;
logical copy bytes are not a physical-residency claim.

The public `tests/sdk_consumer/r9.cpp` journey validates rendered readbacks for
partial initialized mips, array layers, all six cube directions, volume slices
and tail mips, binary16 HDR values, and BC1/BC3/BC5 where enabled. It destroys texture
owners before drawing to exercise retained views. The same fixture is built
natively and through the installed browser SDK; browser QA runs forced WebGPU,
forced WebGL 2, Auto and Auto fallback. Reference regressions cover malformed
slice/block packing, range bounds, typed binding mismatches, CPU view-relative
mips and conservative mutation exclusion. Physical host qualification remains R7b.

## Reference-scene texture profiles (R18)

R18a adds `RasterFormat::Bc5RgUnorm` for original BC5_UNORM blocks, including
ATI2 DDS payloads prepared by a caller. It uses the R9 D2/array/cube upload,
partial-view, typed-binding, graph-retention and completion contracts. Each
4-by-4 block occupies sixteen bytes, with independent red and green endpoint
palettes and index bits. Native sampling returns `(R,G,0,1)` in normalized
linear space. Normal reconstruction belongs to the caller. Signed BC5, BC
volumes, compressed attachments, retained CPU texels and mutable compressed
transfers remain unsupported; no decoder, compressor or automatic conversion
is introduced. Format capability queries explicitly reject the WebGL profile
and devices without enabled BC compression. `HasUnalignedBlockExtents` reports
native base-edge support, and `RequiresUnalignedBlockExtents` admits that
requirement before Ready. This covers prepared ATI2 payloads whose base sizes
are not divisible by four. The pinned WebGPU profile requires block-aligned
compressed base dimensions and returns `Unsupported` for unaligned bases;
callers supply a separately authored supported texture. The RHI does not pad
or resize it silently.

R18b publishes enabled texture width/height limits instead of clamping general
raster to 4096. Vulkan intersects native image/type/usage format limits with the
device limit. Metal uses the existing startup-selected Mac2/Apple4-or-later
16384 guarantee. WebGPU requests the adapter's reported 2D maximum before
creating its device, then publishes the resulting **device** limit; the adapter
alone is not an enabled profile. WebGL uses its sampled context limit, with separate
cube limits and attachment limits intersected with depth-renderbuffer/viewport
bounds. Existing required/preferred `Raster.MinTextureDimension2D` and
`Formats[].MinDimension2D` admission checks apply before Ready. Required misses
fail with requested/available diagnostics; preferred misses retain the enabled
profile and report the first unmet preference. A per-format/use limit may be
lower than `Raster.MaxTextureDimension2D`; callers must check both.

R18c separates allocation size (`Raster.MaxBufferSize`), complete creation-upload
bytes (`Raster.MaxTextureUploadBytes`) and bound compute range
(`Compute.MaxStorageRange`). Vulkan uses its Vulkan 1.1 maintenance3 allocation
limit and storage-range properties; Metal uses `maxBufferLength`; WebGPU requests
adapter buffer/storage maxima before creation and publishes enabled **device**
limits. WebGL has no queryable buffer-size maximum, so its implemented ceiling
is the signed 32-bit byte envelope. Successful admission does not reserve memory:
logical allocations separately consume `StorageLimits.ResourceBytes` and may
fail with `CapacityExceeded` or `OutOfMemory`, preserving outputs and ownership.
A complete 8240-by-8200 RGBA8 blob requires both an upload limit and remaining
resource budget large enough for its roughly 258 MiB payload; width alone does
not establish support. There is no implicit resizing or conversion.

Compute layouts have twenty slots (`RASTER_COMPUTE_BINDING_COUNT`). The last four
accept sampled color textures and read-only storage buffers without dynamic
offsets. Graphics layouts, dynamic offsets
and shader-name tables use the first sixteen (`RASTER_BINDING_COUNT`). `Interface.MaxBindings` and
`Binding.MaxBindings` report the enabled entry/index envelope. Independently
check `Binding.MaxUniformBuffersPerStage`, `MaxSampledTexturesPerStage`,
`MaxSamplersPerStage`, `Compute.MaxStorageBindings` and
`Binding.MaxDescriptorsPerSet`, `MaxUniformBuffersPerSet` and `MaxSamplersPerSet`.
Vulkan set-wide uniform/sampler limits additionally constrain mixed-stage layouts.
Texture array elements count as descriptors;
visibility in both raster stages counts in each. Dynamic-offset limits remain
separate. Layout admission rejects excessive per-stage counts before backend
allocation, even when total entries fit. Required/preferred requests use
`Raster.MinTextureUploadBytes`, `MinUniformBindings`, `MinTextureBindings`,
`MinSamplerBindings`, `MinUniformBindingsPerSet`, `MinSamplerBindingsPerSet`,
and `Compute.MinStorageBindings` alongside existing
`MinBufferSize`, `MinBindings` and `MinStorageRange`. Required misses fail
before Ready; preferred misses report requested/available diagnostics without
changing the enabled profile.

Array layers and volume dimensions are independently queried for Vulkan image
format/type/usage, enabled WebGPU device limits, and WebGL context limits. Metal
uses the selected Mac2/Apple4-or-later guarantee of 2048 layers and 2048 volume
texels per axis. Formats may expose lower or zero limits; compressed volumes
remain unsupported. `Formats[].Dimension` and `MinDepthOrLayers` admit each
requested profile before Ready. Initialized mip chains remain bounded at sixteen.
R8 streaming still uses its separately configured bounded slices and supported
formats/operations. R18c does not enable new compute, descriptor kinds, indirect
commands or ray operations.

The offline raw-texel cooker accepts dimensions through 32768. Its default
complete-chain budget remains 64 MiB; an authored `max_upload_bytes` integer
can explicitly select a budget through 512 MiB. The cooker checks the entire
padded footprint before processing texels. This offline envelope is not a
runtime device guarantee; callers still negotiate and budget the upload.

The extended `tests/sdk_consumer/r9.cpp` fixture checks independent BC5 channel
palettes in both interpolation modes, encoded index ordering, blue/alpha,
small tail mips, array layers, a cube face and unaligned native base edges, then reads back the rendered
pixels. It retains views after texture-owner destruction. Its patterned image
uses 8240 texels when admitted, otherwise the actual lower enabled width, and
up to 2049 admitted rows. Explicit row padding keeps its complete upload above
64 MiB on lower dimension profiles; a 2048-limit WebGL regression checks this
path and its pixels. It samples array layer 256 when enabled (otherwise the highest admitted
layer of a reported 256-layer array) and a 512-deep volume mip chain when
enabled, otherwise a reported lower volume depth. A WebGL browser regression
reports a 256-texel volume limit and verifies the admitted mip chain and pixels. These prepared textures exercise the old ceilings
without loading a reference scene. Unit tests cover copied
required/preferred requests, unsupported BC5, enabled 8192/16384 limits,
malformed mip/slice/pitch lengths, native rollback and resource-byte budgets.
The `tests/sdk_consumer/r18c.cpp` installed-SDK fixture allocates a 67109120-byte
storage buffer, binds a 16777472-byte range, and reads its far-end authored value
in a compute graph with five storage and four uniform descriptors. GPU output
readback must equal 20. Native Metal/Vulkan and real Chromium WebGPU exercise
this producer/consumer path; WebGL explicitly lacks compute and separately
qualifies the R9 textures. Exact-limit/over-limit and per-stage admission tests
cover unpublished handles, resource-budget rollback and preferred diagnostics.
These correctness fixtures do not complete R7b/R7c physical reference-scene
qualification.

Thanks to Microsoft, [Block Compression (Direct3D 10), BC5](https://learn.microsoft.com/en-us/windows/win32/direct3d10/d3d10-graphics-programming-guide-resources-block-compression),
for the two-channel block contract; Apple, [Metal Feature Set Tables](https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf),
for the selected-family dimension guarantee; and W3C's
[WebGPU device required limits](https://www.w3.org/TR/webgpu/#dom-gpudevicedescriptor-requiredlimits),
for the adapter-to-enabled-device distinction; and Khronos Group,
[Vulkan maintenance3 allocation limits](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceMaintenance3Properties.html),
for the enabled allocation bound. The milestone ownership and
remaining binding/compute/ray/resource work live in the
[canonical RHI/GDI assignment](../architecture/rhi-gdi.md#follow-up-milestones-r6r18).

### Test the BC5 fallback on Vulkan

On Linux, use a BC5-capable Vulkan adapter and the Khronos Profiles and
Validation layers. Build `ludus_rhi_r9_consumer` in the engine tree and
`ludus_sdk_r9_consumer` from `tests/sdk_consumer/raster`
against the installed Linux SDK from the same revision. Run each executable
twice on the same adapter. Keep the Profiles layer closest to the driver so
the Validation layer sees its reported capabilities. Use a clean shell without
other Vulkan layer overrides.

From the repository root, in Bash:

```bash
(
  set -eo pipefail
  vulkaninfo --summary 2>&1 | tee out/bc5-vulkan-adapter.log
  for consumer in \
    out/build/linux-clang-development/modules/graphics/rhi/ludus_rhi_r9_consumer \
    out/r11-raster-sdk/ludus_sdk_r9_consumer
  do
    log="out/${consumer##*/}-bc5"
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
      "$consumer" 2>&1 | tee "$log-enabled.log"
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation:VK_LAYER_KHRONOS_profiles \
      VK_KHRONOS_PROFILES_PROFILE_EMULATION=false \
      VK_KHRONOS_PROFILES_EMULATE_PORTABILITY=false \
      VK_KHRONOS_PROFILES_EXCLUDE_FORMATS=VK_FORMAT_BC5_UNORM_BLOCK \
      "$consumer" 2>&1 | tee "$log-hidden.log"
    grep -F 'R18 BC5 enabled true;' "$log-enabled.log"
    grep -F 'R18 BC5 enabled false;' "$log-hidden.log"
    if grep -E 'Validation Error|VUID-' "$log-enabled.log" "$log-hidden.log"; then
      exit 1
    fi
  done
)
```

The example uses the installed consumer location from Linux CI. Substitute its
build path if different. Check that both logs name the same adapter, and record
its driver and layer versions. Zero exit status confirms the pixel checks. The
hidden-format run also requires a valid BC5 upload to return `Unsupported`
without publishing a texture, before exercising the caller-authored RGBA8
fallback. The layer changes format queries for these test processes. Real
device and presentation evidence belongs in the
[R7 qualification records](#named-qualification-records).

Disable the Profiles layer's separate portability emulation for this format-only
experiment. Its default can advertise `VK_KHR_portability_subset`, adding a
device-extension requirement unrelated to BC5. Keep the Validation layer enabled
in both runs.

Both consumers also submit the same single BC5 block with a zero-width
description. Record this status matrix with the paired pixel results:

| Upload description | BC5 exposed | BC5 hidden |
| --- | --- | --- |
| Valid 4×4 block | `Ready` or `Pending`, with an owned texture handle | `Unsupported`, no texture handle; authored RGBA8 fallback passes |
| Width zero, otherwise the same block | `InvalidDescription`, no texture handle | `InvalidDescription`, no texture handle |

Each run logs the zero-width rejection and the valid single-block result.
The admitted temporary texture is logically destroyed through the ordinary
completion-gated retirement path.

The paired run adapts Sascha Willems's
[device simulation example](https://www.saschawillems.de/blog/2017/08/19/the-vulkan-device-simulation-layer/#using-the-device-simulation-layer)
using the
[Khronos Profiles layer](https://github.com/KhronosGroup/Vulkan-Profiles/blob/main/layer/TUTORIAL.md#technical-details).

## Attachment extensions (R10)

R10a adds up to four offscreen color attachments, private depth sampling and
independent stencil allocation/testing/sampling capabilities. R10b adds
capability-enabled four-sample color attachments with pass-end color resolves.
R10c adds writable views of individual attachment mips and array/cube layers,
with initialization tracked separately for color, depth and stencil. R13's finer
hazard tracking remains planned: synchronization and mutation exclusion still
cover the complete allocation, even for disjoint views or aspects.

### Allocate and select attachments

`TextureDescription.Attachment` allocates undefined color and a private depth
image. `Stencil=true` selects a private depth/stencil image. Each allocation's
dimensions, mip count, layers, sample count and stencil choice are immutable.
Color attachments remain RGBA8 linear/sRGB or enabled RGBA16F; R8/RG8, compressed
formats and volumes are sampled-only profiles. Single-sample attachments permit
enabled mip chains, arrays and cubes. Four-sample allocations require D2, one
mip and one layer; direct sampling and R8 transfers reject them.

Create a `TextureViewDescription` with `Attachment=true`, dimension D2 and
exactly one selected mip/layer. This view retains its color allocation and the
corresponding private depth/stencil subresource. It can be created before a
clear, but cannot enter a sampled binding set. A regular color view or
`Aspect=Depth/Stencil` selects a sampled view instead. Depth/stencil sampling
requires a single-sample allocation and D2 view of one layer; shader mips are
relative to `BaseMip`. There is no public format reinterpretation, standalone
depth allocation or depth/stencil resolve in this profile.

`FormatCapabilities` publishes `AttachmentViews`, `MaxAttachmentMipLevels`,
`MaxAttachmentLayers`, `MaxAttachmentCubeDimension`, `DepthSampled`,
`StencilAttachment`, `StencilSampled` and the enabled `SampleCounts` mask.
`RasterInterfaceCapabilities.MaxColorAttachments` describes the pass count.
Format requirements can independently require attachment views, depth sampling,
stencil allocation or stencil sampling; existing dimension/mip/layer/sample
constraints apply to attachment uses too. Required misses reject before Ready;
preferred misses report their exact diagnostic without silently changing a pass.

| R10 operation | Vulkan | Metal | WebGPU | WebGL 2 |
| --- | --- | --- | --- | --- |
| Multiple offscreen RGBA color attachments | Queried, up to four | Four | Four | Context limits, up to four |
| Writable mip/array/cube-face views | Queried native views | Native views | Native views | D2 mip zero only; larger allocations reject |
| Private depth loads | Queried sampled depth | Enabled | Enabled | Unsupported |
| Stencil allocation and per-face operations | Queried depth/stencil | Enabled | Enabled | Enabled |
| Private stencil integer loads | Queried sampled stencil | Enabled | Enabled | Unsupported |
| Four samples and color resolve | Combined color/depth/stencil query | Device sample-count support | Enabled for admitted colors | Per-format color/depth sample query |
| Surface MSAA/MRT, depth/stencil resolves, sampled MSAA | Unsupported | Unsupported | Unsupported | Unsupported |

WebGL's authored alternative uses single-sample D2 attachments and the enabled
stencil test; shaders can use authored color data when private aspect sampling
is unavailable. The SDK fixture explicitly selects these alternatives. Browser
software-GPU correctness is separate from R7's open physical-host qualification.

### Pass and pipeline compatibility

The legacy `RasterPassDescription.Color` path remains one D2 mip-zero,
single-sample color/private-depth pair or the acquired surface. For an explicit
offscreen pass, set `Colors` to borrowed `RasterColorAttachment` entries and
`ColorCount` to their count; `Color` must be null. `BeginRasterPass` consumes the
entries before returning; `AddGraphPass` copies them and retains the views.
Every source has the same selected extent and sample count. The first color
view supplies private depth/stencil. Sources and resolve destinations must be
distinct allocations under the conservative hazard contract.

Each color entry has its own Clear/Load/Discard and Store/Discard. The selected
subresource is initialized only by Clear, or Load of already-defined contents,
followed by Store. Clear covers the full selected subresource, independently of
viewport/scissor. Draw coverage does not repair undefined initialization. Depth
and stencil have independent load/store controls; their read-only modes require
Load and reject depth-writing or nonzero stencil-write-mask pipelines.

An optional `Resolve` selects a single-sample writable view with matching format
and selected extent. The source must have four samples and Clear or defined
Load. Resolve initializes the destination color before the source store, so
source `Store=Discard` is valid. It does not initialize destination depth/stencil.
R8 transfers remain single-sample RGBA8 D2 operations, and update the same selected
mip initialization ledger after actual completion.

`RasterPipelineDescription.ColorFormats` is the copied offscreen format sequence;
empty retains the legacy `Target` compatibility. Explicit pipelines specify the
matching `SampleCount` and private `Stencil` choice. Stencil front/back faces
have independent comparison/fail/depth-fail/pass operations and shared eight-bit
read/write masks and reference. Disabled depth preserves private depth even when
stencil testing is active. Unsupported combinations and mismatched pass/pipeline
formats, counts, samples or stencil choices reject before an accepted draw.

`TextureDepth2D` reflects `Texture2D<float>` and uses unfiltered scalar loads;
`TextureStencil2D` reflects `Texture2D<uint>` and uses unsigned loads. These
bindings reject color views, each other's aspect and writable attachment views.
The shader tool checks the emitted WGSL scalar type and GLSL sampler dimension;
unfiltered GLSL loads carry an explicit no-sampler sentinel. Comparison samplers,
depth filtering and compute-stage texture access are outside the profile.

### Alpha-to-coverage for offscreen cutouts

Set `RasterPipelineDescription.ShouldUseAlphaToCoverage` for an explicit
four-sample offscreen pass. Check the chosen formats' `SampleCounts` and use a
blendable RGBA format at slot zero. Use a fragment shader with an RGBA output at
location zero. Leave sample-mask output and forced early depth/stencil tests
disabled. Keep color writes enabled and blending disabled. One coverage mask
gates writes to every attachment and the enabled depth/stencil operations.
The backend chooses intermediate sample masks, so compare the resolved image
without assuming exact sample positions. Resolve into a matching single-sample
attachment. The fragment's alpha is still stored in covered samples. Over a
transparent clear, if a fragment writes alpha `a` to a fraction `f` of the samples,
resolved alpha is approximately `f × a` after format rounding. This is the
coverage-weighted opacity described by Glassner. A consumer that needs an opaque
image should use resolved RGB and write its own output alpha. A consumer that
needs the resolved coverage fraction can write `1` to a separate channel in covered samples and
resolve that channel over zero. [Andrew Glassner, *Interpreting Alpha*, §6](https://jcgt.org/published/0004/02/03/paper.pdf#page=12)

For cutouts, use the material's alpha cutoff and an edge transition sized by
the screen-space derivatives of sampled alpha. This leaves opaque interiors at
full coverage and limits partial coverage to the silhouette, following
[Ben Golus, *Anti-aliased Alpha Test: The Esoteric Alpha To Coverage*, “Fixing the Solution”](https://bgolus.medium.com/anti-aliased-alpha-test-the-esoteric-alpha-to-coverage-8b177335ae4f).
For single-sample targets, select a pipeline with alpha-to-coverage disabled
and a shader that discards fragments below the authored cutoff. Direct3D 12's
current single-sample profile uses that alternative. Built-in renderer and
Editor passes still use their existing alpha-test shaders.

### GDI declarations, retention and evidence

Import each attachment allocation once. Declare each color source's new version
as `ColorWrite`, or `ColorReadWrite` when its color load is Load; declare every
resolve destination as a separate `ColorWrite`. Private depth/stencil operations
belong to the first color allocation's version. Sampled declarations cover the
source allocation, and the compiler verifies the actual retained view's selected
initialized mips/layers/aspect. Missing attachment/resolve declarations, feedback,
undefined loads and reads of uninitialized siblings reject during compilation.
Whole-allocation export/readback roots still require every color subresource to
be defined. `RasterTextureState` reports whole-allocation color/depth/stencil
validity; its revision also protects partial initialization changes.

Advanced attachment passes preserve their boundaries; optional R5 merging does
not move resolves or stencil load/store effects. Plans retain their attachment
views even after the caller destroys view and texture owners. Native objects,
including cached Vulkan framebuffers, retire after actual completion. Logical
resource bytes include all mips/layers, enabled samples and private depth/stencil;
WebGL's separate render/sample color backing is also charged. API allocation and
physical residency remain separate R7 measurements.

The installed SDK's `tests/sdk_consumer/r10.cpp` journey compares direct and GDI
pixels for two color outputs, MSAA resolves with discarded sources, selected
array/cube-face mips, depth/stencil loads, stencil comparison accept/reject, and
detached attachment owners. It checks zero, partial and full sample coverage
and the stored alpha against a transparent clear, with an otherwise identical
disabled pipeline through both paths.
It performs twenty-one RGBA8 readbacks per backend, with explicit fallback
cases for unavailable profiles. Native
tests add malformed range/sample/resolve, typed-binding, undefined-sibling,
declaration and completion-retention checks. Existing resize/loss suites continue
to exercise the shared device/frame/resource lifecycle.


## Scalable bindings and optional bindless (R11)

R11a adds completion-gated descriptor arenas and packet-local dynamic buffer offsets.
R11b adds reflected, fully populated fixed arrays of sampled color `Texture2D`
descriptors and an independently requested non-uniform indexing profile. The
[architecture milestone](../architecture/rhi-gdi.md#follow-up-milestones-r6r17)
owns the assignment; the API comments own its detailed caller contracts.

| Operation | Vulkan | Metal | WebGPU | WebGL 2 |
| --- | --- | --- | --- | --- |
| Dynamic uniform offsets | Enabled up to negotiated limits | Enabled | Enabled up to negotiated limits | Enabled via uniform range binding |
| Dynamic compute storage offsets | Enabled up to negotiated limits | Enabled | Enabled up to negotiated limits | Unsupported with compute |
| Fixed color texture descriptor arrays | Enabled up to configured/native limits | Enabled within 31 texture registers; array ranges cannot overlap | Unsupported | Unsupported |
| Dynamically uniform array selection | Enabled only with the actual device feature | Enabled | Unsupported | Unsupported |
| Non-uniform fixed array selection | Explicit request, Vulkan 1.2 and enabled sampled-image indexing feature | Explicit request and verified native lowering | Unsupported | Unsupported |
| Fixed color array/cube/volume descriptor arrays | Enabled within sampled-image limits | Enabled within texture register limits | Unsupported | Unsupported |
| Fixed sampler descriptor arrays, constant selection | Enabled within sampler limits | Enabled within sampler register limits | Unsupported | Unsupported |
| Fixed uniform/compute-storage descriptor arrays, constant selection | Enabled within each buffer limit; no dynamic offsets | Unsupported | Unsupported | Unsupported |
| Unsized sampled color descriptor arrays | Explicit independent request; Vulkan 1.2 runtime and variable-count features | Unsupported | Unsupported | Unsupported |
| Logical partially populated arrays | Explicit layout flag; retained element-zero fallback fills holes | Same fallback contract | Unsupported | Unsupported |
| Publish replacement after prior binding/submission | Immutable snapshot publication | Immutable snapshot publication | Publish after asynchronous replacement reaches Ready | Immutable snapshot publication |

### R11c table allocation and publication

`RasterBinding::IsRuntimeSized` admits an unsized sampled color shader array.
Request `DeviceDescription::Required.HasRuntimeTextureArrays` or its preferred
counterpart independently of `BindlessTextureIndexing`. Vulkan enables both
`runtimeDescriptorArray` and `descriptorBindingVariableDescriptorCount` only
when requested and available. The table occupies `RUNTIME_BINDING_ARRAY_SLOT`
(binding 15); `RUNTIME_BINDING_LENGTH_SLOT` (14) is reserved for RHI-owned length
metadata. Other consumer bindings remain available. The layout `Count` is the
allocation ceiling; `CreateRuntimeBindingSet` chooses a positive actual length
up to that ceiling. Fixed bindings retain their original lengths. Native layout
support and variable-count limits are checked before layout publication.

Cook with `NATIVE_BINDING_ARRAYS RUNTIME_BINDING_ARRAYS` and include the installed
`runtime_bindings.slang`. Declare the unsized texture array at the reserved table
slot, and use `BoundRuntimeBindingIndex(index)` before indexing. Per-invocation
indices additionally need the existing `NonUniformResourceIndex` annotation and
independent indexing capability. The helper clamps against an immutable uint4
length buffer belonging to the bound snapshot. The emitted SPIR-V verifier checks
the exact unsigned-vector layout, byte offset and first-component load; ordinary
caller uniforms cannot substitute for the owned length. Unbounded access, wrong
control layouts and unknown pointer paths reject. Generated shader `Count` is
one, the verified minimum safe allocation. A single artifact can therefore grow
or shrink between any positive admitted lengths without compilation or CPU
readback. Hand-authored fixed bounds still impose their declared minimum.

Do not supply the length entry in `CreateBindingSet` or
`CreateRuntimeBindingSet`. RHI creates and initializes its immutable uniform
buffer during snapshot preparation and retains it with that snapshot. It
consumes one buffer record, one uniform descriptor, and its checked host/resource
bytes. Descriptor budgets charge the actual allocated table length, including
fallback holes, plus this control descriptor and ordinary bindings. Replacements
need overlap capacity until previous work completes. The owned control buffer
has no public resource identity to import into GDI; its immutable read and
lifetime follow the retained binding snapshot. All consumer resources still
require ordinary graph declarations.

Runtime arrays require an authored fixed-array/scalar alternative on Metal and
browser targets; no toolchain pins change. The existing texture-indexing limits
remain independent of runtime allocation support.

`RasterBinding::HasPartialBinding` allows omitted array entries. Element zero
must be supplied and is copied into every hole as a retained fallback. Therefore
even a shader branch accessing a logical hole has a valid descriptor. Host
`GetBindingIndex` rejects holes; non-uniform reachability declarations enumerate
populated elements. GDI continues to require all physical resources, including
fallbacks. This is logical partial population, not sparse descriptor allocation:
the full allocated length consumes native and engine descriptor budgets. Native
`PARTIALLY_BOUND` is not enabled or claimed.

`PublishBindingSetUpdate(device, current, replacement)` publishes a separately
prepared Ready snapshot with the exact same layout. Call it on the owner thread,
including after an earlier draw in an open frame; prepare replacements before
beginning the frame. Publication performs no allocation, collection or native
descriptor mutation. Success consumes `replacement`, invalidates the old public
identity and its host index tokens, and makes subsequent work use the replacement.
Previously retained graphs, batches and submissions keep the old snapshot and
all its resources through completion. Failed or pending publication preserves
both handles. This supports safe updates after earlier binds/submissions through
snapshot replacement; it does not mutate a recorded command's descriptors or
promise Vulkan's native `UPDATE_AFTER_BIND` most-recent-before-submit semantics.
No native mutable-descriptor feature is inferred from this API.

Fixed sampler and buffer descriptor arrays use constant selection verified in
the emitted target. Buffer arrays exclude dynamic offsets. Vulkan accepts
uniform buffers and the existing compute storage kinds; storage textures and
R12b raster storage remain scalar bindings. Metal supports fixed sampler and sampled
color descriptor arrays, with separate nonoverlapping sampler/texture register
ranges; buffer descriptor arrays remain explicitly unsupported.

Inspect `DeviceInfo::Profile.Binding`. Array count never implies non-uniform
selection. Set `DeviceDescription::Required.BindlessTextureIndexing` when the
workload cannot run without it, or `Preferred.BindlessTextureIndexing` when an
authored scalar/constant-array alternative exists. A missing required feature
rejects device admission; an unavailable preference is reported in
`UnmetPreferences`. Foreign Vulkan devices cannot enable new features and do not
infer indexing from adapter support. Portable scalar binding remains available.

### Budgets, immutable snapshots and offsets

`StorageLimits::BindingDescriptors` limits populated descriptors across live,
pending, detached and submitted snapshots. `DescriptorsPerSet` configures the
per-snapshot bound, clamped by the backend. Descriptor payloads use budgeted Ludus
storage during creation; command encoding neither grows metadata nor creates
new sets. `ResourcesPerKind` still limits snapshot records, and `HostBytes` and
`ResourceBytes` retain their distinct metadata/backing scopes.

Vulkan shares pools among snapshots with identical descriptor-type counts,
including separate dynamic uniform/storage types. It frees sets only after
completion and destroys an empty arena. Pool reservations are amortized in
bounded groups, with checked sizing; allocation/creation failure rolls back the
unpublished snapshot and native reservation. Metal/WebGL retain bounded copied
binding payloads; WebGPU uses immutable bind groups. Replacing a snapshot creates
a new identity and retains the old backing through its last submitted use.

Declare `RasterBinding::HasDynamicOffset` for a buffer entry. Supply additional
bytes in `RasterDraw::BindingOffsets.Bytes[binding]` or
`ComputeDispatch::BindingOffsets`. Absent/static entries require zero. The RHI
checks alignment, addition overflow and `snapshot.Offset + dynamicOffset + Size`
against the complete buffer before any native work. Native dynamic offsets are
ordered by binding number, regardless of authored layout order. GDI declarations
must cover the effective range. Batches/graphs copy offsets, so later mutation of
caller packets cannot change retained work. Dynamic offsets do not authorize
mutation of retained or in-flight buffer contents; the R8 exclusion rules remain.

### Cook, declare and retain array access

Use the installed shader helper with the explicit native profile:

```cmake
ludus_compile_shader(TARGET app NAME material RASTER NATIVE_BINDING_ARRAYS
    SOURCE material.slang VERTEX VertexMain FRAGMENT FragmentMain)
```

The helper supplies the RHI-owned `raster_bindings.slang` include directory.
Declare a fixed color texture array with `LUDUS_SHADER_BINDING`, and bound a
runtime unsigned index before access, for example
`Images[NonUniformResourceIndex(min(index, 3U))]` for four elements. The cooker
reflects counts and derives Constant/Uniform/NonUniform access from emitted
SPIR-V. It admits constant in-range indices and verified unsigned min/clamp
bounds; unsized arrays additionally require the explicit R11c allocation bound
described above. Unknown pointer/access paths and unbounded indices reject.
Metal uses the existing pinned SPIRV-Cross MSL 2.4 lowering for this
profile, with independently checked emitted registers/counts and runtime Metal
pipeline reflection. Direct Slang Metal lowering does not admit the pinned
`NonUniformResourceIndex` operation. Pins are unchanged. This helper profile
requires the pinned translator and an authored browser alternative.

`CreateBindingSet` requires exactly one entry for every `(Binding, ArrayElement)`
unless `HasPartialBinding` supplies the R11c fallback contract above. Duplicates,
wrong views and out-of-range elements reject. The immutable
snapshot is the exhaustive reachable-resource table. Every resource stays
retained, including array entries whose branches are inactive. Obtain a borrowed
`RasterBindingIndex` with `GetBindingIndex`, and resolve it against that exact
snapshot with `GetBindingArrayElement`. Destruction/replacement invalidates host
index resolution; numerical shader indices are not transferable ownership.

For NonUniform arrays, `RasterDraw::ReachableBindings` must declare each populated
array element exactly once using tokens from the bound snapshot. Missing, duplicate,
stale or foreign declarations reject before encoding. GDI additionally requires
sampled use declarations for every reachable physical texture, and retains the
whole table through completion. Hazards remain conservative for complete
allocations until R13. The verified shader bound prevents descriptor-table
escape; resource lifetime is never inferred from whichever branch happened to
execute on one frame. Hand-authored shader artifacts must independently verify
the documented bounds and supply `HasVerifiedArrayBounds`.

### Correctness and measurement evidence

`ludus_rhi_r11_consumer` and the installed `ludus_sdk_r11_consumer` compare static
snapshots, dynamic offsets, GDI execution and constant/non-uniform native arrays
against the same independently checked color stripes. GPU compute readback verifies
a dynamic storage write at byte 256 with an untouched prefix/suffix. The native fixture destroys
array texture/view owners before drawing and the snapshot before readback;
retained backing must still produce the expected pixels. Optional non-uniform
execution is reported unavailable when a Vulkan device cannot enable it.
The source fixture enables its native array cases when the pinned translator is
configured (`LUDUS_R11_NATIVE_ARRAYS`); the installed native SDK fixture requires
that translator and always qualifies the array profile. `r11.html` exercises dynamic
offset pixels, rejected misalignment and exact GDI ranges on forced WebGPU/WebGL 2;
WebGPU also checks the dynamic storage write. Registry tests cover creation rollback, descriptor
pressure across delayed completion, stale indices, retained array elements,
72-descriptor payloads, copied compute offsets and incorrect graph ranges.
Reflection regressions cover fixed/runtime counts, target registers, indexing
modes and unsafe bounds.

The scalar, compute and constant-index array programs are LUSL (`r11.lusl`,
`r11compute.lusl`, `r11_constant.lusl` and `r11_wider.lusl`); the fixture binds
them through their generated `<NAME>_slots.h` constants. The non-uniform,
runtime-sized, constant-buffer and storage-buffer arrays stay Slang (`r11.slang`,
`r11buffers.slang`, `r11storage.slang`), because LUSL binding arrays hold sampled
textures and samplers indexed by constants
([retained list](../../config/lusl_migration.json)).

The native fixture reports CPU creation time for 32 static snapshots versus one
reused dynamic snapshot, alongside populated descriptors and actual Vulkan pool
reservations. R7 `AllocationTelemetry` adds `BindingDescriptors`,
`RetiringBindingDescriptors`, `DescriptorArenaPools` and
`ReservedArenaDescriptors`. Descriptor counts are not driver bytes or physical
residency; driver descriptor allocation bytes remain unavailable. Query
`GetStorageUsage` for budgeted metadata bytes. These observations compare the
chosen binding workload, not GPU duration, display latency or universal speedup.
Named physical GPU qualification remains an R7b gate; optional bindless never
becomes the default merely because it is implemented.

R11a/R11b implementation is recorded in [PR #239](https://github.com/The-Ludus-Project/Ludus/pull/239).
At code revision `3dace88df9db11a0126fae3d7e2ae7241e5bf01b`, the
[Linux Development and SDK gate](https://github.com/The-Ludus-Project/Ludus/actions/runs/38376845936/job/115228342822)
passed source and installed R11 Vulkan execution under validation layers with no
validation errors. Both constant and optional non-uniform arrays ran. The installed
fixture reported 1,412,602 ns to create 32 static snapshots versus 41,968 ns for one
dynamic snapshot, 33 populated descriptors and 3 native pools reserving 48 slots.
Host metadata grew by 165,656 bytes for the static snapshots (including cold
page/pool growth), then 24 bytes for the additional dynamic snapshot. This is one
software-driver observation, not a repeated benchmark or physical-GPU qualification.
The [macOS native gate](https://github.com/The-Ludus-Project/Ludus/actions/runs/38376845936/job/115227742875)
passed its installed Metal shader/consumer step, and the
[packaged browser gate](https://github.com/The-Ludus-Project/Ludus/actions/runs/38376846022/job/115234164137)
passed the installed SDK's forced WebGPU/WebGL 2 pixel and dynamic-offset journeys.
Pinned formatting, native/browser analysis, Linux/macOS sanitizers and API
coverage gates also passed for that code revision.

Thanks to Khronos Group, *Vulkan Specification*,
[vkCmdBindDescriptorSets](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdBindDescriptorSets.html),
and *Vulkan Guide*, [Descriptor Arrays](https://docs.vulkan.org/guide/latest/descriptor_arrays.html),
for dynamic-offset ordering and independently enabled indexing/lifetime rules;
and to the Slang and SPIRV-Cross teams for the target reflection/native lowering.

## Expanded indirect draws and dispatches (R12a)

R12a extends the R4 indexed indirect path with GPU-written offsets, non-indexed
commands, a bounded number of commands per draw packet and indirect compute
dispatch. Every command is read on the GPU; nothing is read back to the CPU on the
rendering path. The [architecture milestone](../architecture/rhi-gdi.md#follow-up-milestones-r6r17)
owns the assignment, and the API comments in `compute.h`, `raster.h`, `graph.h`
and `profile.h` own the caller contracts.

| Command | Argument record | Selected by |
| --- | --- | --- |
| Indexed draw | `IndexedIndirectArguments` (20 bytes) | `RasterDraw::Indirect` with `Indices` |
| Non-indexed draw | `DrawIndirectArguments` (16 bytes) | `RasterDraw::Indirect` without `Indices` |
| Dispatch | `DispatchIndirectArguments` (12 bytes) | `ComputeDispatch::Indirect` |

### Negotiate the profile

Read `DeviceProfile::Indirect` after Ready. It is zero unless
`DeviceFeatures::IndirectRendering` is enabled, so WebGL 2 reports nothing and
keeps its authored CPU/direct alternative. Its fields describe what the engine
validates and lowers:

- `ArgumentAlignment` is four bytes on every backend. Command offsets and
  nonzero strides must be multiples of it.
- `MaxCommandsPerDraw` bounds `RasterDraw::IndirectCount` (64 on every backend).
- `HasNonIndexedDraws` admits packets without an index buffer.
- `HasDrawOffsets` means GPU-written `FirstIndex`, `BaseVertex` and `FirstVertex`
  are honored. Without it they must be zero.
- `HasFirstInstance` means a GPU-written nonzero `FirstInstance` is honored.
  Without it the kernel must write zero.
- `HasIndirectDispatch` admits `ComputeDispatch::Indirect`.

| Backend | Non-indexed | Offsets | First instance | Dispatch |
| --- | --- | --- | --- | --- |
| Vulkan | Yes | Yes | When the created device enabled `drawIndirectFirstInstance` (imported devices report none) | Yes |
| Metal | Yes | Apple3+/Mac2 GPU families | Apple3+/Mac2 GPU families | Yes |
| WebGPU | Yes | Yes | When the adapter exposes `indirect-first-instance`, which the device then requests | Yes |
| Direct3D 12 | Yes | Yes | Yes | Yes |
| WebGL 2 | No | No | No | No |

A non-indexed packet on a profile without `HasNonIndexedDraws`, or an indirect
dispatch without `HasIndirectDispatch`, returns `Unsupported` before native work.

### Author draws and dispatches

Set `RasterDraw::Indirect` to a ready `StorageIndirect` buffer. Leave `Indices`
null, with zero `IndexOffset` and `IndexCount`, to select non-indexed commands.
`IndirectCount` (default one) issues that many consecutive commands in order,
`IndirectStride` bytes apart. A zero stride means the argument size. Commands
after the first are ordered single-command calls: this is not native multi-draw,
and no GPU-provided draw count is read. Native multi-draw and count buffers are
R12c. Direct packets keep one command with zero stride and offset.

The CPU-side counts of the packet remain conservative bounds. Every GPU command
must satisfy them:

- `FirstIndex + IndexCount <= RasterDraw::IndexCount`, counted from the packet's
  `IndexOffset`.
- Every index plus `BaseVertex`, and `FirstVertex + VertexCount`, stays within
  `RasterDraw::VertexCount`.
- `FirstInstance + InstanceCount <= RasterDraw::InstanceCount`.

A zero vertex, index or instance count culls that command. Offsets apply to
vertex-stream fetches on every backend. Shader-visible vertex and instance index
built-ins include them on Vulkan, Metal and WebGPU, but Direct3D 12's
`SV_InstanceID` excludes `StartInstanceLocation`, so portable shaders must not rely
on those built-ins with nonzero offsets.

Set `ComputeDispatch::Indirect` and `IndirectOffset` to read
`DispatchIndirectArguments` on the GPU. `Groups` then holds the per-axis maxima the
GPU counts must respect, still validated against `GetComputeCapabilities`. A zero
count on any axis dispatches nothing. Native compute pipelines reject indirect
dispatch.

Validation precedes native work and returns `InvalidDescription` for any of:

- a non-`StorageIndirect` buffer or a misaligned offset or stride;
- a stride smaller than the argument record;
- a zero count, or more commands than `MaxCommandsPerDraw`;
- a command span that overflows or extends past the buffer;
- an offset, count or stride on a packet without `Indirect`.

### Declare in ordered graphs

Declare `GraphAccessMode::Indirect` for the whole span a packet reads,
`(IndirectCount - 1) * stride + argument size` bytes from `IndirectOffset`. One
use per pass and resource can cover several packets. An indirect dispatch declares
exactly its twelve bytes in the compute pass. A compute pass may declare
`Indirect` only for its own indirect dispatch. A missing or short declaration
fails compilation with `InvalidDescription` and an `ErrorPass`. A kernel that
writes the arguments declares `StorageReadWrite` of a new version, and the
consumer's `Indirect` read of that version yields a read-after-write dependency.
Vulkan lowers it to a `DRAW_INDIRECT` / `INDIRECT_COMMAND_READ` barrier, which also
covers `vkCmdDispatchIndirect`. Direct3D 12 transitions to
`INDIRECT_ARGUMENT`. Metal and WebGPU rely on tracked resources and pass
boundaries.

### Evidence

The portable conformance case `Portable R12a indirect commands honor offsets,
counts, strides and dispatch arguments` (`ludus_rhi_render_tests` and the Windows
`ludus_rhi_d3d12_tests`) cooks `tests/sdk_consumer/shaders/indirect_commands.lusl`
for every native target. One kernel writes every command; nothing is read back
before use:

- an indexed command with nonzero `FirstIndex`, `BaseVertex` and `FirstInstance`;
- a zero-instance command 40 bytes later, consumed through `IndirectCount = 2`, with
  a red full-image command placed where a wrong 20-byte stride would read;
- a non-indexed command with nonzero `FirstVertex` and `FirstInstance`;
- a three-group dispatch and an empty dispatch.

The complete image must equal the direct-draw oracle, green left half and blue
right half, and the dispatch marks are read back. Reference tests (`[indirect]` in
`ludus_rhi_lifecycle_tests`) cover the profile and its WebGL absence, non-indexed
admission, count, stride, alignment and span-overflow rejection, disabled-feature
`Unsupported` results, graph span declarations and producer-to-command hazards.

The installed-SDK fixture `tests/sdk_consumer/indirect.cpp` runs the same commands
through the public API with the shared shader. Natively it is the CTests
`ludus_sdk_indirect_consumer` and `ludus_sdk_indirect_zero_first_instance_consumer`.
The second forces the layout for a profile without `HasFirstInstance`: the kernel
writes zero `FirstInstance` values, each packet's instance slice starts at its
color, and the non-indexed draw runs first so that a wrong stride or an executed
zero-instance command still covers the right half. In the browser,
`indirect-browser-test.mjs` (the `raster` suite in
`tests/sdk_consumer/browser-suites.json`) runs four scenarios in Chromium on
SwiftShader:

| Scenario | Checks |
| --- | --- |
| `webgpu` | Fixed profile (4-byte alignment, 64 commands, non-indexed, offsets, dispatch); `indirect-first-instance` requested exactly when the adapter offers it; image and dispatch marks |
| `webgpu-no-first-instance` | The adapter hides the feature: `HasFirstInstance` is false, the device does not request it, and the zero-`FirstInstance` layout matches the oracle |
| `webgl2` | Empty profile, `Unsupported` for a `StorageIndirect` buffer, a required `IndirectRendering` rejected at `CreateDevice`, and the authored direct variant matches the oracle |
| `auto-fallback` | Without `navigator.gpu`, Auto selects WebGL 2 and draws the direct variant |

The report records whether the software adapter offered `indirect-first-instance`,
so nonzero browser `FirstInstance` coverage is explicit rather than assumed.
Metal runs locally. Vulkan, Direct3D 12 and browser results come from their CI
lanes, and physical-GPU qualification remains R7b. Visibility and compaction
algorithms that produce commands remain renderer policy.

## Raster-stage storage buffers and textures (R12b)

R12b admits target-reflected storage in raster stages and write-only storage
textures in fragment and compute stages. Every write is an explicit ordered-graph
declaration; the [architecture milestone](../architecture/rhi-gdi.md#follow-up-milestones-r6r17)
owns the assignment and the API comments in `raster.h`, `graph.h` and `profile.h`
own the caller contracts.

| Binding | Stages | Graph use |
| --- | --- | --- |
| `StorageRead` | Vertex, Fragment, Both or Compute | `StorageRead` with the binding's stages |
| `StorageReadWrite` | Fragment or Compute (never vertex) | `StorageReadWrite` writing the next buffer version |
| `StorageTexture2D` | Fragment or Compute | `StorageTextureWrite` writing the next texture version |

### Negotiate, allocate and bind

Read `DeviceProfile::RasterStorage` after Ready. Its per-stage counts
(`MaxVertexStorageBuffers`, `MaxFragmentStorageBuffers`,
`MaxFragmentStorageTextures`, `MaxComputeStorageTextures`) and
`HasFragmentStorageWrites` are independent of `Compute.MaxStorageBindings`; a
layout exceeding any of them returns `Unsupported` before native creation.
`FormatCapabilities::Uses::Storage` is true only for `Rgba8Unorm` and
`Rgba16Float`, and only when a storage-texture stage is enabled. A profile
requirement or preference on `Uses.Storage` reports `ProfileRequirement::Storage`
when it is unavailable.

Create a storage texture with `TextureDescription::IsStorage`: D2, one mip, one
sample, one of the two formats and complete upload bytes. Attachments, deferred
initialization and retained CPU content reject, because a write-only shader keeps
every texel it does not write. Create its writable view with
`TextureViewDescription::IsStorage`; that view binds only at `StorageTexture2D`
entries whose reflected `RasterBinding::StorageFormat` equals the allocation's
format. Create an ordinary view of the same allocation for later sampling. Sampled
bindings reject storage views and storage bindings reject sampled views.

| Backend | Vertex storage reads | Fragment storage writes | Storage textures |
| --- | --- | --- | --- |
| Vulkan | Enabled with compute storage | When the created device enabled `fragmentStoresAndAtomics` (imported devices report none) | Fragment with fragment stores; compute always, both formats requiring `STORAGE_IMAGE` |
| Metal | Enabled | Enabled | Compute; fragment on Apple3+/Mac2 GPU families |
| WebGPU | Enabled (read-only storage in vertex shaders) | Enabled | Write-only, within `maxStorageTexturesPerShaderStage` |
| Direct3D 12 | Enabled (structured SRVs) | Enabled (UAVs in pixel shaders) | Typed UAV stores; first qualified by the Windows lane |
| WebGL 2 | Unsupported | Unsupported | Unsupported |

WebGL 2 reports every R12b count as zero, `Uses.Storage` as false, and rejects
storage layouts and storage allocations with `Unsupported`. Shaders cooked with
`RASTER_STORAGE` produce no GLSL ES artifact. Keep an authored alternative, such as
sampled textures written by an attachment pass, and select it from the reported
profile; the engine does not emulate storage writes.

### Cook shaders

Pass `RASTER RASTER_STORAGE` to `ludus_compile_shader` for raster stages that read
storage in the vertex stage, write storage buffers in the fragment stage or write
storage textures in the fragment stage. Compute stages admit storage textures
without an extra option. Declare storage textures write-only with an explicit
format:

```slang
[format("rgba8")] LUDUS_SHADER_BINDING(2)
WTexture2D<float4> Image LUDUS_SHADER_STORAGE_REGISTER(2);
```

`rgba8` reflects `Rgba8Unorm` and `rgba16f` reflects `Rgba16Float`; other formats,
read/write storage textures, arrays and non-`float4` texels reject. Each target is
reflected independently. WGSL must emit
`texture_storage_2d<format, write>` at the reflected binding. Slang numbers Metal
write textures itself, so the cooker reads the authored slot from a reflection-only
SPIR-V pass and rebinds the emitted MSL argument to that binding number. DXIL
reflects storage textures as typed UAVs. Vertex storage stays read-only on every
target.

### Declare, order and retain

Raster passes declare `StorageRead` with the reading stages, `StorageReadWrite`
with `RasterVisibility::Fragment`, and `StorageTextureWrite` with
`RasterVisibility::Fragment`; compute passes use `RasterVisibility::Compute`.
Reserve the written version with `NextGraphVersion`. A storage texture write reads
the defined preceding version and writes the next one in place, so it produces
RAW, WAR and WAW dependencies like a storage buffer write. A texture cannot be an
attachment of the pass that writes it as storage. Passes with storage writes are
never merged. Direct and retained draws have no declared versions and reject sets
with writable storage bindings (`InvalidDescription`); read-only fragment storage
keeps its existing direct path.

Backend lowering keeps conservative whole-resource synchronization. Vulkan
transitions storage textures to `GENERAL` before each write and back to the
declared final sampled use; buffer barriers use the union of the raster and
compute shader stages. Direct3D 12 uses `UNORDERED_ACCESS` with UAV barriers
between consecutive writes. Metal and WebGPU rely on their tracked resources and
encoder boundaries. Graphs finish in the imported final use, so
`RasterTextureState::Use` never reports the internal `StorageFragment` or
`StorageCompute` states. Storage writes advance buffer and texture revisions and
invalidate earlier frozen plans like compute writes.

### Evidence

The portable conformance case `Portable raster storage buffers and textures
follow declared graph writes` (`ludus_rhi_render_pixels` and the Windows
`ludus_rhi_d3d12_tests`) cooks `tests/shaders/raster_storage.slang` for every
native target. It reads positions from vertex storage, writes a coverage buffer and
an RGBA8 storage texture from fragments, writes a second storage texture from
compute, samples the fragment-written texture in a later pass and reads back every
result. It also checks that direct draws reject the writable set. Reference-backend
tests (`[raster-storage]` in `ludus_rhi_lifecycle_tests`) cover stage, access and
format admission, capability gates and the WebGL fallback, texture/view/binding
contracts, RAW/WAW reports, merge exclusion and rejection of misdeclared writes.
`scripts/python/test_raster_shaders.py` covers the reflection rules. Metal is
exercised locally; Vulkan, Direct3D 12 and WebGPU pixel results come from their CI
lanes. Physical-GPU qualification remains R7b.

## Asynchronous compute queue (R15b)

R15b runs ordinary compute passes of an ordered graph on a second queue. The
same authored pass list also compiles as the serial, single-queue control, so a
candidate can always be compared with it. The contract and its evidence
requirements are in the [schedule comparison for R15](../architecture/rhi-gdi.md#schedule-comparison-for-r15).
Metal implements the queue. Vulkan, Direct3D 12, WebGPU and WebGL 2 report it as
unavailable (follow-ups [#3846](https://github.com/The-Ludus-Project/Ludus/issues/3846)
and [#3847](https://github.com/The-Ludus-Project/Ludus/issues/3847)). WebGPU
exposes one queue per device, so it has no candidate.

### Request the queue and assign passes

Request `DeviceFeatures::HasAsyncComputeQueue` through `Required` or
`Preferred` at device creation. A Required request fails with Unsupported when
the backend cannot create the queue. `GetDeviceInfo` reports whether it was
enabled, and `DeviceProfile::Queues` reports the direct and asynchronous queues
(`QueueInfo`: family, index, graphics/compute/transfer capability) and their
`QueueTopology`. Vulkan also fills the adapter fields there: family count,
queues in the direct family, whether a compute-only family exists, and
exclusive sharing. That records the topology a device could expose even though
the Vulkan session creates only the direct queue.

Assign a pass with `GraphPassDescription::Queue = GraphQueue::AsyncCompute`.
Only ordinary compute dispatches may select it; `AddGraphPass` rejects raster
passes, native compute adapters and unknown values with InvalidDescription.
Choose the schedule per compile with `GraphCompileOptions::Schedule`:

- `GraphQueueSchedule::Serial` (the default) runs every pass on the direct queue
  in authored order, whatever its `Queue`. It is the control.
- `GraphQueueSchedule::Asynchronous` runs passes on their authored queues. It
  requires the enabled capability; otherwise compilation returns Unsupported
  and preserves setup.

An asynchronous schedule with nonzero `RecordingWorkers` also returns
Unsupported. [Metal worker recording (R15a)](#metal-worker-recording-r15a)
is qualified on one queue, and combining it with queue overlap is a separate
trial.

### Waits, ownership and completion

The compiler adds a native wait for each cross-queue dependency (RAW, WAR or
WAW). A pass waits at most once, on the latest pass of the other queue that it
depends on, including through culled passes. A wait that an earlier wait of the
same queue already covers is not encoded. The asynchronous queue first waits
for the direct queue's work submitted before the graph. At the end, the direct
queue waits for the asynchronous queue's final signal. This completion join
means the frame's `SubmissionToken` completes only after both queues.

`GraphReport` records `Schedule`, `AsyncComputePasses`, `QueueWaitCount`,
`EncodedQueueWaits`, `HasCompletionJoin` and `DirectQueueKindSwitches`, the
number of adjacent direct-queue passes that switch between compute and raster
work. `GetGraphQueueWait` returns each cross-queue dependency: its dependency
index, the signaling and waiting passes and queues, and whether its wait is
encoded or covered by an earlier one. Each `GraphPassDiagnostic` names the queue
that runs the pass. Each `GraphResourceDiagnostic` names its first and last
queue and counts its queue handoffs. Resources return to the direct queue's
ordering at the join.

Backing retained by an executed graph stays leased until the joined token
completes. A completed asynchronous queue alone does not release it. Discarding
a compiled graph before execution submits no queue work and releases its leases.
Hazards are still whole-buffer: there is no range-aware candidate yet, so
disjoint ranges of one buffer on two queues are ordered like overlapping ones.

On Metal, the asynchronous queue is a second `MTLCommandQueue` of the same
device (`QueueTopology::SeparateQueue`, no ownership transfer). Each queue has
one `MTLSharedEvent`. A graph splits the frame command buffer and encodes the
signals and waits between passes. A frame holds up to eight asynchronous graphs.
Pass timestamps are reported as disjoint for such a frame, since passes on two
queues share no single timeline. Queue priority is not used and does not imply
preemption.

### Evidence

`queue_domain_tests.cpp` (`[r15b]` in `ludus_rhi_lifecycle_tests`) covers the
following without a GPU:

- the planner's wait selection and its rejection of malformed dependencies;
- capability and enum rejection, and the serial control on a device without
  the queue;
- the reference backend's encoded queue program and join;
- a fault when the program cannot start;
- an independent retirement ledger after Elmas, Tasiran and Qadeer's VYRD
  (PLDI '05), checked against a synthetic premature-reuse trace.

`queue_domain_metal_tests.cpp` (`[r15b]` in `ludus_rhi_render_tests`, CTest
`ludus_rhi_render_pixels`) runs on the session's queues and skips with
`[capability-unavailable:async-compute-queue]` elsewhere. Kernels come from
`tests/shaders/queue_domains.lusl`. The cases are:

- **Order.** Five passes alternate queues across RAW, WAR and WAW dependencies.
  Their bytes match the serial control.
- **Footprints.** A direct write and an asynchronous read touch disjoint or
  overlapping ranges of one buffer. This follows Balasundaram and Kennedy's
  access summaries, [*A Technique for Summarizing Data Access and Its Use in
  Parallelism Enhancing Transformations*](https://doi.org/10.1145/73141.74822)
  (PLDI '89, pp. 41–53). Both cases keep the whole-resource RAW wait and match
  the control.
- **Completion orders.** Holding either queue's command buffer runs each
  completion order: the producer finishes while a dependent consumer is still in
  flight, a delayed producer blocks a dependent consumer, and independent uses
  finish in the opposite order. Public handles are destroyed while the work is
  in flight. The ledger and `RetiringApiBytes` agree at every observation, and
  the backing is released only after the joined token completes.
- **Cancellation.** A graph discarded before execution submits no queue program
  and releases its backing.
- **Timing.** Two 64-thread spin dispatches, with a raster clear between them,
  run serially and asynchronously. The test checks byte parity and the
  direct-queue switch counts, and prints CPU encode and tail times, each queue's
  GPU interval from its command buffer, their overlap and the joined span.

On an Apple M5 (Metal 25G72, macOS 26.6), seven timing runs gave the same result.
Each queue's dispatch took about 11 ms, the joined span was 22–36 ms and the
measured overlap was 0 ns. Peak API backing was 526,464 bytes for both
schedules. Direct-queue kind switches fell from 2 to 1. So the M5 serialized the
two queues for this workload, and the candidate shows no speedup; it is a
correctness profile, not a performance claim. No workload has triggered
overlapping host submission with transfers, so that trial was not run.

## Acceleration-structure builds and graph reads (R16a/R17a)

R16a/R17a admit the immutable native ray scenes of the
[RT0 profile](../architecture/renderer-systems.md#l6-implemented-scope-rt0-and-rt1)
into ordered graphs. A compute pass that binds a scene declares the read, the
graph reports the scene's build as its external producer, and the import keeps the
scene and its geometry alive until the GPU finishes with them. The
[architecture milestone](../architecture/rhi-gdi.md#follow-up-milestones-r6r17)
owns the assignment; the API comments in `ray.h`, `raster.h` and `graph.h` own the
caller contracts.

### Negotiate and build

Request `DeviceFeatures::RayQueries` (preferred or required) and `Compute`, then
read `GetRayCapabilities`. It returns `Unsupported` unless both `StaticTriangles`
and `InlineQueries` are true. Metal needs `supportsRaytracing`; Vulkan negotiates
acceleration structures, ray queries and buffer device addresses. WebGPU, WebGL 2
and Direct3D 12 report the profile unavailable. Without it,
`ImportGraphRayScene`, ray creation and binding layouts with a `RayScene` entry
return `Unsupported` before any handle is resolved. Unsupported backends keep an
authored raster or software-traversal alternative; nothing selects one implicitly.

`CreateRayGeometry` and `CreateRayScene` build asynchronously and return `Pending`.
A scene over a `Pending` BLAS returns `NotReady` and publishes nothing. While a
build is `Pending`, `GetRayResourceStats::BuildScratchBytes` includes its scratch;
the scratch is released when the build becomes `Ready`. A failed build reports its
status and is never imported as an empty structure.

### Import and declare

`ImportGraphRayScene` imports a `Ready` scene. It returns `NotReady` for a
`Pending` build and leaves the graph unchanged, so setup can retry after
`GetStatus` reports `Ready`. A duplicate import returns `InvalidDescription`.
Scenes are immutable inputs: `NextGraphVersion` and `AddGraphRoot` reject their
version.

Every `RayScene` binding of a compute dispatch needs a
`GraphAccessMode::AccelerationStructureRead` use of that scene in the same pass,
with zero `Offset` and `Size` and `RasterVisibility::Compute`. Compilation fails
with `InvalidDescription`:

- at the pass (`ErrorPass`) when a bound scene is undeclared;
- at the resource (`ErrorResource`) for a scene read in a raster pass, a nonzero
  range, another visibility, another access mode on a scene, or a scene read of a
  buffer.

`AccelerationStructureBuild` appears only in reports. `AddGraphPass` rejects it as
an authored use, because builds are RHI operations in this profile. The first pass
that reads each scene receives one external `ReadAfterWrite` dependency from
`AccelerationStructureBuild` to `AccelerationStructureRead`. Later readers of the
same scene have no mutual dependency.

Cook query kernels with `ludus_compile_shader(... NATIVE_RAY_QUERIES COMPUTE ...)`.
Keep each `RayQuery` in a `[noinline]` function with by-value parameters, like the
renderer's `TraceNative`; the Metal build rejects a query inlined into the kernel
body. The fixed `SubmitRayQueries` batches keep their own program, cooked with
`ludus_compile_ray_queries`.

### Synchronize and retain

Import requires a completed build, so no graph pass can race it. On Vulkan the
build command buffer ends with an `ACCELERATION_STRUCTURE_BUILD` to
`COMPUTE_SHADER` barrier (`ACCELERATION_STRUCTURE_WRITE` to
`ACCELERATION_STRUCTURE_READ`) on the single queue. That barrier orders the build
before every later submission. On Metal a scene is `Ready` only after its build
command buffer has completed. Graph passes therefore encode no additional barrier
for scene reads.

The import retains the exact scene incarnation and, through it, each BLAS after
their public handles are destroyed. `DiscardOrderedGraph` releases them. Execution
retains them in the frame until the frame's GPU completion, then collection
retires them. `GetRayResourceStats::DetachedBytes` reports retained bytes whose
public handles are gone.

### Scope

This profile admits immutable scenes and compute-stage inline queries. RHI-owned
refits and compaction are [R16b](#acceleration-structure-refit-and-compaction-r16b).
Graph-owned builds and acceleration-structure copies remain planned.
Procedural and motion inputs are R16c. Dedicated ray pipelines and function tables
in graphs are R17b. Other query stages are R17c.

### Evidence

`Ordered graphs read declared native scenes in compute ray queries`
(`ludus_rhi_ray_tests`) cooks `tests/shaders/graph_ray_query.slang`. It builds one
triangle BLAS and a two-instance TLAS with a translated second instance, then
reads it in an ordered compute pass after the public scene, geometry and binding
handles are destroyed. Four rays cover a hit on each instance, a miss between them,
and a miss whose interval ends before the triangle. The test checks the hit flag,
instance and primitive IDs, and the distance, then that the retained resources
retire after completion. The reference-backend `[ray][graph]` cases in
`ludus_rhi_lifecycle_tests` cover unsupported-target admission, `Pending`/`Failed`
build and import rollback, scratch release, duplicate and immutable versions,
missing and malformed declarations, the build dependency, and retention through
discard and execution.

Metal runs locally. The Linux CI adapter (llvmpipe) lacks the profile and skips the
native case, so Vulkan hit/miss evidence requires a ray-capable host. Physical-GPU
qualification remains R7b.

## Acceleration-structure refit and compaction (R16b)

R16b adds refits of geometry and scenes and compacted copies of geometry to the
[R16a static profile](#acceleration-structure-builds-and-graph-reads-r16ar17a).
Each operation publishes a new incarnation and leaves its source unchanged. Scenes,
batches and graph imports that already use the source keep using it, so a refit
never replaces a structure that accepted GPU work is reading. The
[architecture milestone](../architecture/rhi-gdi.md#follow-up-milestones-r6r17)
owns the assignment; the API comments in `ray.h` own the caller contracts.

### Negotiate and opt in

`RayCapabilities::Updates` and `RayCapabilities::CanCompact` report the operations.
Metal and Vulkan enable both with the static profile. Direct3D 12, WebGPU and
WebGL 2 report them unavailable, and the R16b calls return `Unsupported`.

Opt in when you create the source:

- `RayGeometryDescription::ShouldAllowUpdate` builds a refittable BLAS.
- `RayGeometryDescription::ShouldAllowCompaction` records the compacted size.
- `RaySceneDescription::ShouldAllowUpdate` builds a refittable TLAS.

Requesting an option that the device lacks returns `Unsupported`. Native builders
can trade trace quality or resident bytes for refit support, so enable it only on
structures that change.

### Refit geometry

`UpdateRayGeometry(device, source, description, output)` refits a `Ready`,
update-enabled source with new positions. It validates positions like
`CreateRayGeometry`, and it requires the same topology as the source:

- equal `VertexCount` and `IndexCount`;
- the same index values in the same order;
- the same `OpaqueTriangleCount`, `ShouldAllowUpdate` and `ShouldAllowCompaction`.

A topology change returns `InvalidDescription` and publishes nothing; create a new
geometry with `CreateRayGeometry` instead. Texture coordinates may change. The
result keeps the source's options, so refits can chain.

A refit is a different BLAS. Create a scene with `CreateRayScene` to trace it.

### Refit a scene

`UpdateRayScene(device, source, description, output)` refits a `Ready`,
update-enabled scene. The description must have the same `Count` and
`ShouldAllowUpdate`. Each instance must name the same geometry incarnation and
the same `AlphaMasked` choice. Transforms, masks, opacity values, cutoffs, UV
transforms, alpha tables and filtering may change. Any other change returns
`InvalidDescription`; rebuild with `CreateRayScene`, which is also required after
a geometry refit or compaction.

Vulkan permits more instance changes in an update. Metal does not document which
instance changes a refit accepts, so Ludus admits only the set that both backends
support.

### Compact geometry

`CompactRayGeometry(device, {source, byteBudget}, output)` copies a `Ready`,
compaction-enabled BLAS into a structure of its native compacted size. The build
records that size when it runs, so compaction does not wait for the GPU. A size
above `byteBudget` returns `CapacityExceeded`. The compacted copy:

- keeps the source triangle identities and opacity ranges;
- owns no vertex or index inputs, so it reports fewer resident bytes;
- cannot be refit or compacted again (`InvalidState`).

### Sources and retirement

Every operation checks its source the same way:

| Source | Result |
| --- | --- |
| Destroyed, stale or from another device | `InvalidHandle` |
| Build still `Pending` | `NotReady` |
| Build `Failed` | `Failed` |
| Created without the option | `InvalidState` |

A pending refit or copy retains its exact source until the native work completes,
even when it fails. Once it completes, the source is released. Destroy the source
after compacting it: it retires when the copy and every scene, batch and graph
frame that uses it complete. `GetRayResourceStats` reports the retained bytes in
`DetachedBytes` until then. Refit scratch appears in `BuildScratchBytes` while the
refit is `Pending`. After device loss every operation returns `DeviceLost`. Handles
from the lost session never resolve in a replacement session.

### Synchronize

Refits and copies are RHI operations, like builds. Graphs import their `Ready`
results through `ImportGraphRayScene`, which reports the operation as the scene's
external producer, as for an R16a build.

- **Metal** refits out of place into a new structure, with refit scratch. A build
  with compaction enabled writes its compacted size in the same encoder.
  `copyAndCompactAccelerationStructure` makes the copy.
- **Vulkan** runs an update-mode build from the source with update scratch. A
  compaction-enabled build writes an `ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR`
  query after its build barrier. `vkCmdCopyAccelerationStructureKHR` makes the
  compacting copy. Refits and copies begin with a barrier from
  `ACCELERATION_STRUCTURE_BUILD` writes to `ACCELERATION_STRUCTURE_BUILD` reads.
  They end with the R16a build-to-compute barrier.

### Evidence

`R16b refits and compacted copies trace like rebuilt structures`
(`ludus_rhi_ray_tests`) runs 144 rays over an 8 by 8 quad grid. It refits the grid
to bent positions and compares the result with a rebuild from the same positions.
It refits the scene with a moved instance and compares the result with a rebuilt
scene. It compacts the flat grid and compares the result with the source trace. The
comparisons check hit flags, primitive and instance IDs, and distance and
barycentrics within 1e-5. The test also checks:

- the source still traces its own positions after the refit;
- native topology-change rejection;
- fewer resident bytes after compaction;
- retirement of the destroyed source once the copy completes.

The reference-backend `[ray][update]` cases in `ludus_rhi_lifecycle_tests` cover:

- unsupported targets and sources without the options;
- pending, failed and stale sources, and compaction budgets;
- each topology change for geometry and scenes;
- retention of refit, compaction and graph-imported sources until completion;
- release after a failed operation;
- device loss, and old identities in a replacement session.

Metal ran this evidence on Apple GPU family 9. The Linux CI adapter lacks the ray
profile, so Vulkan refit and compaction parity stays open until a ray-capable
Vulkan host runs `ludus_rhi_ray_tests`.

## Procedural bounds and triangle motion (R16c/R17c)

Read `GetRayCapabilities` before creating geometry or a matching compute
layout. On Metal devices with Apple GPU family 9 or higher, the RHI exposes
`ProceduralIntersections` and `Motion` as separate capabilities. Vulkan,
Direct3D 12, WebGPU and WebGL 2 return `Unsupported` when asked for either
extended geometry, scene or compute binding. A consumer can explicitly select
its static triangle route on a device that exposes RT0.

- `CreateProceduralRayGeometry` copies finite, strictly ordered geometry-space
  AABBs. Supply a conservative box for each custom primitive. The shader sees
  candidates in geometry space and decides whether and where to commit them.
  Its primitive ID is the box's zero-based index. Keep shape records in a
  declared storage buffer. A procedural scene can include opaque static
  triangles alongside boxes.
- `CreateMotionRayGeometry` copies one index list and two or three packed XYZ
  position keys at equally spaced times from 0 through 1. Vertices interpolate
  linearly per segment at the shader-supplied shutter time. The motion compute
  kernel takes a Metal acceleration structure with the `primitive_motion` tag
  and uses the time-aware `intersector`. It can trace ordinary static triangles
  in the same scene. Instance transforms are static.
- Set `RaySceneDescription::Profile` and use the same `RayProfile` on the
  compute shader declaration and its `RayScene` layout entry. Native reflection
  checks the acceleration-structure binding and the buffer interface. The
  authored profile additionally checks that the shader, layout and bound scene
  agree. The fixed RT0 batch API and dedicated ray pipeline use the static
  profile. Extended scenes use an ordered compute pass with
  `AccelerationStructureRead` and their own ray and result records.

Provide a positive peak byte budget on each build. Use `MaxProceduralBounds`,
`MaxMotionKeyframes`, and `MaxBufferBytes` for admission. `GetRayAllocation`
reports the resident input and structure bytes and the required build scratch
for the returned incarnation. The graph imports only a Ready scene and retains
it and its BLAS dependencies through submission completion. To change bounds or
keys, build a new BLAS and scene. Previously accepted snapshots keep their exact
versions. The extended profiles use opaque, unpartitioned triangles and immutable
builds.

The [ray traversal fixture](https://github.com/The-Ludus-Project/Ludus/tree/develop/tests/sdk_consumer/ray_traversal)
runs through the in-tree RHI tests and from a project configured against the
installed SDK. It packages Metal Shading Language source and checks the
compiled pipeline's reflection via the ordinary RHI compute path. The
procedural scene contains two analytic spheres in one bound and a static
triangle. It compares the closest hit with a double-precision quadratic,
including a bound-only candidate, near-hit rejection, and offsets of one
millimeter on either side of tangency. The exactly tangent fixture ray counts
as a hit. The mixed query splits the original interval just before, at, and
just after known sphere and triangle hits. The lower interval owns the split
point. The upper interval starts at the next representable distance. The
Metal shader tests a one-step wider native interval and checks the original
bounds before committing candidate triangles. Closest-hit and visibility each
compare with the unsplit query.

The oriented-bound comparison uses three long, open cylinders in crossed and
nearly parallel orientations at a 4096-meter offset. The world-AABB and
instance-transformed bounds use the same intersection kernel and rays.
The binary64 oracle checks distance, primitive identity and world-space
normal, including grazing rays and nonuniform scale. The fixture reports
procedural candidate calls and resident bytes, plus p95 for 20 warm samples
of graph setup through completed readback and the GPU pass when timestamps
are available. The normal tolerance is 2e-4 per component.

The motion scene compares distance and barycentrics with independent
double-precision frozen triangles, including a twisting triangle, a translating
two-segment triangle, and a static control. It tests the key boundary, scene
replacement, graph retention and capability rejection. The distance tolerance
is 0.1 mm and the barycentric tolerance is 1e-5.

The selected fixture uses closed-form intersections. Numerical implicit
fields, thin-sheet consumers and temporal-split performance trials have
separate triggers in [issue #1246](https://github.com/The-Ludus-Project/Ludus/issues/1246).
Metal exposes candidate visits to the procedural kernel and allocation sizes to
the host. The fixture has no native triangle traversal node-count query.


## Raster world coordinate grid

`ViewDescription::WorldGrid` opts a raster view into an adaptive world grid. Set
`IsVisible`, the positive `FocusDistance` in world units, and the drawable `Width`
and `Height` in pixels. Perspective views use the XZ ground plane. Orthographic
views choose XY, XZ or YZ from the camera's dominant forward direction. The grid
includes red X, green Y and blue Z axes. `BuildWorldGridLines` exposes the same
bounded layout for a UI that has no GPU scene yet.

`DrawView`, `RasterViewport` and conventional `Submit` draw one instanced guide
batch after opaque geometry and before screen overlays. Conventional and reverse-Z
depth tests use the scene's comparison direction with depth writes disabled.
The guide does not consume scene mesh/item slots, change scene bounds or source-ID
reports, enter shadow caster views, or appear in reference/path tracing captures.
The draw count includes its batch. Grid buffers belong to the immutable prepared
view and retire through ordinary RHI retention; pending or failed preparation
preserves the caller's previous view. Grid scratch and per-view ownership records
are charged to the renderer host budget, and GPU buffers/pipelines consume ordinary
RHI storage budgets. The ribbon grid needs no new shader recipe.

### Analytic grid

`Renderer::InitializeGrid` opts into the analytic grid after `Initialize` is Ready,
with the cooked `renderer_grid` stages: twelve vertex locations (the flat program's
position and instance streams, with the instance fields reused) and no bindings.
A visible grid then draws one world-space quad on the grid plane, whose fragment
stage measures each pixel's distance to the nearest minor, major and axis line
(`BuildWorldGridPlane` supplies the plane, spacing, colours and fade distances).
Coverage is computed in pixels, so lines keep their width at any zoom, are
antialiased without a resolve, and fade out where neighbouring lines would be
closer than ten pixels. A radial fade replaces the abrupt edge of the ribbon
grid. Only the coordinate axis off the plane stays a ribbon. The pipelines
blend premultiplied coverage and keep the ribbon grid's depth convention, so the
draw count of a grid view is two instead of one.

The ribbon grid remains the fallback: without `InitializeGrid`, with a flat
program that binds uniforms or visibility inputs, or when the grid shaders fail,
views keep their 165 ribbons. While the shaders are pending `PrepareView` returns
Pending for grid views. The editor opts in when it starts a viewport generation,
as `PreviewShaderProgram::Grid`.

To measure the pass cost on the host's device, run
`LUDUS_RENDERER_BENCHMARK=1 ludus_renderer_render_tests "[grid]"`. It prints
`GRIDBENCH,<variant>,<size>,<frames>,<ns>` lines for the same 1080p frame with no
grid, with ribbons and with the analytic plane, each including clear and readback;
subtract `none` for the pass cost. Set `LUDUS_GRID_IMAGE=<prefix>` to also write
both images as PPM files.

Measured on the software Vulkan device (lavapipe, 8 cores, 1080p, 40 frames, eleven
runs), a frame with the grid hidden took 0.11 ms, with ribbons 0.12 ms and
with the analytic plane 0.17 ms, including clear and readback. The analytic
pass therefore costs about 0.06 ms more than the ribbons on a software rasteriser,
which shades every covered pixel on the CPU. A hardware GPU has not been measured
yet; run the benchmark there before changing the default.

The editor enables this option on its camera publications, including project
render graphs. Games keep the default disabled option. Custom render-graph shaders
still control their own vertex/fragment behavior; attachment discard/load and
multi-pass depth behavior remain the graph's authored contract.

## Native texture sharing

`native_interop.h` provides a Qt-independent, same-device, same-queue color-read
bridge on Metal and Vulkan. It admits an existing native context for headless
RHI rendering and publishes a leased GPU texture for an external sampler.
The bridge performs no CPU pixel readback, image upload, staging copy or silent
backend fallback. GPU readback in the SDK fixture is solely its final pixel oracle.

The initial profile is one initialized `Rgba8Unorm`, D2, single-mip/layer,
single-sample color attachment. Export its resolved single-sample destination
when producing with MSAA. Depth/stencil, HDR, arrays, cubes, volumes, foreign
writes, different queues and cross-device external memory/semaphore imports are
outside this profile and return `Unsupported`. Formats and numeric RGBA values
are unchanged; the consumer must choose compatible alpha and display-encoding
rules. The editor's first tone-mapped preview is opaque.

### Admit the actual compositor context

`NativeInstance`, `NativePhysicalDevice`, `NativeLogicalDevice` and
`NativeCommandQueue` are distinct borrowed roles. Explicit constructors wrap the
matching native objects; `GetObject()` performs the conversion at the framework
boundary. `NativeMetalTexture` and `NativeVulkanImage` similarly distinguish image
objects/bits. These types add no ownership and cannot be interchanged implicitly.

Use `CreateNativeDevice` with `NativeDeviceDescription`, rather than creating a
second device on the same physical GPU. Both the logical device and command queue
must match the consumer. Vulkan also carries the instance, physical device and
created queue family/index; Metal requires the command queue's device to be the
provided device. Vulkan admission requires an instance and physical device at
least Vulkan 1.1 and does not infer enabled features from adapter support: BC
compression and Vulkan native ray queries are disabled for an admitted context.
The existing single-session limit remains; this bridge does not complete R14's
independent multi-device/surface milestone.

The source owner supplies `Retain`/`Release` callbacks. A successful retain
promises the native objects remain valid until release, including loss and
shutdown cleanup. RHI owns its allocations, command pools and fences, and never
destroys the foreign Vulkan instance/device. Metal references are strongly held.
Callbacks run on the owner thread, must not reenter RHI, and release exactly once
after successful retain. A rejected request preserves output handles. Structural
native-profile rejection occurs before retaining the source; failures found during
backend/capability negotiation balance a successful retain with release. Native handles must be valid objects
with accurate provenance; arbitrary pointer values cannot be safely probed.

All RHI work and foreign queue access must be serialized on the RHI owner thread.
`GetNativeInteropCapabilities` reports the enabled profile and R6
`ResourcesPerKind` bound for each native lease kind. Native lease tables and
backend bookkeeping use the existing host allocation budget. The bridge pins
existing texture allocations rather than allocating copied presentation images.

### Produce, borrow, submit and retire

1. Pin the context with `AcquireNativeDevice`, and compare the consumer's actual
   native context with `GetNativeDeviceInfo`. Registry ID/UUID describe the
   adapter; agreement on the adapter alone does not establish image compatibility.
2. Render the image through ordinary direct/GDI commands and retain its accepted
   `SubmissionToken`. `AcquireNativeTextureRead` requires that token to match the
   texture's most recent accepted RHI use. The producer may still be in flight.
3. Acquire the read before the foreign command buffer is enqueued or submitted.
   Vulkan records a memory/layout barrier that makes producer writes visible to
   every supported shader stage on the shared queue;
   Metal uses tracked texture hazards and an ordered command-buffer publication.
   The descriptor carries the exact native image, extent, original format, RHI
   incarnation/state revision and Vulkan shader-read-only layout. Copying a
   descriptor or handle adds no ownership.
4. Wrap and sample the image on that same context. Do not write the image, change
   its ownership/layout, or enqueue new foreign reads after requesting release.
   RHI attachment/resolve writers and mutable transfers reject while any native
   read is live. A replacement texture can render while an old incarnation is held.
5. After every consumer has actually submitted its reads, request
   `ReleaseNativeTextureRead`. Recording completion is insufficient. A GPU marker
   follows foreign queue work. `Pending` retains the handle/backing; query
   `GetStatus`, destroy foreign wrappers, and repeat release after completion.
   The descriptor getter rejects once release starts. Multiple readers each hold
   their own lease and completion obligation. `DrainNativeTextureRead` is an
   explicit blocking maintenance/teardown operation, never a presentation path.
6. Destroy every foreign borrower of an exported context, then
   `ReleaseNativeDevice`. The original owner of an admitted context remains
   independent of this exported lease. Release rejects while its image reads live.

`DestroyDevice`/`Shutdown` immediately invalidate ordinary RHI handles and callback
tokens. With native leases held, the bridge conservatively retains the old
session's native allocations/device until all consumers complete and pins release.
Owned presentation targets are detached at logical shutdown, so ordinary Platform
window/view lifetime does not extend through that image retirement. Borrowed headless
Vulkan pools/targets remain pinned until final retirement; admission and cleanup
never drain the foreign device's unrelated queues. Maintenance waits cover only
accepted RHI frame, texture-upload and transfer fences.
`GetNativeDeviceInfo` then reports `Retiring`; no new reads may be acquired and
new sessions reject while retirement remains pending. Texture/device backing
therefore survives renderer destruction, resize/replacement and cancellation.
GPU loss is terminal: stop new native use and retire leases; the source lifetime
handshake still applies. Do not delete the foreign device behind an outstanding
source retain.

### Qt integration boundary

The editor adapter embeds a native `QQuickWindow` in its World splitter and
admits the device/queue actually returned by Qt. Its basic render loop serializes
all engine and Qt submissions on the GUI owner thread. Texture wrappers remain
read-only and retain RHI leases through consumer submission/completion.
Qt-specific code belongs in the editor adapter. Qt's
[Metal texture import](https://doc.qt.io/qt-6/qnativeinterface-qsgmetaltexture.html)
and [Vulkan texture import](https://doc.qt.io/qt-6/qnativeinterface-qsgvulkantexture.html)
wrap original native images on the scene-graph render thread without owning them.
They do not perform the RHI lifetime/synchronization protocol above.

For `QQuickWidget`, admit the device actually returned by its
[renderer interface](https://doc.qt.io/qt-6/qsgrendererinterface.html).
[Qt 6.4.3's widget implementation](https://github.com/qt/qtdeclarative/blob/v6.4.3/src/quickwidgets/qquickwidget.cpp)
selects its top-level backing-store device and overwrites a separately supplied
`QQuickGraphicsDevice`. Multiple preview widgets in that top-level window can
share one RHI session only when every native identity matches. Moving between
top-level windows or recreating the scene graph requires controlled retirement
before the source device disappears and re-admission of the new context.

Metal's native device/queue queries and image wrapper are available within the
editor's Qt 6.4 minimum. The documented Vulkan graphics queue family/index queries
require Qt 6.6; the Qt adapter must report `Unsupported` on older Qt Vulkan builds
rather than guess a created queue or include private Qt headers. The editor then
uses its own headless device and CPU readback instead (see
[the editor workspace guide](editor-workspace.md)). Native Vulkan
consumers with known valid queue provenance do not depend on Qt.

Produce/acquire at
[`beforeFrameBegin`](https://doc.qt.io/qt-6/qquickwindow.html#beforeFrameBegin),
before Qt enqueues its consumer frame. Seal a frame's foreign reads at
[`afterFrameEnd`](https://doc.qt.io/qt-6/qquickwindow.html#afterFrameEnd), which
follows submission. `afterRendering` describes recording and is insufficient.
Use direct connections on the owner/render thread; `QQuickWidget`'s render loop
is not threaded. The adapter must coordinate scene-graph invalidation, native
source cleanup and widget destruction with the source retain/release contract.

### Validation

`ludus_rhi_native_interop_consumer` and its relocated installed-SDK counterpart
create a separately owned native device, admit that exact context into RHI,
produce an oriented four-color image, and sample its original native texture
through independent Metal/Vulkan GPU commands. The Vulkan fixture additionally
requires timeline semaphores (Vulkan 1.2) to keep foreign queue work blocked until
after RHI admission and logical shutdown return; the bridge itself retains its
Vulkan 1.1 minimum. They destroy ordinary texture and
device owners before verifying all sixteen consumer pixels, then prove balanced
source release after consumer completion. The fixture includes no RHI-private
headers. Unit tests cover mismatched logical device/queue, preserved outputs,
source retention failure, multiple readers, graph/direct/transfer write exclusion,
replacement, stale identities, GPU-loss status and deferred shutdown. Browser
backends explicitly reject native sharing. Native CI additionally runs the Vulkan
journey under validation layers; hardware/workload qualification remains R7 evidence.

Thanks to The Qt Company for the native interface and QQuickWidget contracts,
and to Khronos for
[Vulkan synchronization and fence ordering](https://docs.vulkan.org/spec/latest/chapters/synchronization.html).
The adopted bridge uses one serialized shared queue; generalized external memory
and cross-queue synchronization are separate future profiles.

### Compute reads of raster attachments

Compute-only layouts may bind one non-array `Texture2D` color view or
`TextureDepth2D` depth view at each declared slot. These are unfiltered loads;
compute samplers, other texture dimensions, stencil and texture arrays remain
outside this profile. Slang uses `Texture2D<float4>` for color and
`Texture2D<float>` for depth. Reflection must match the exact view kind.

Declare the physical image version as `GraphAccessMode::Sampled` with
`RasterVisibility::Compute`, and use `RasterTextureUse::SampledCompute` when that
is the imported image's final consumer. The ordered graph checks the selected
aspect's initialization, keeps its raster writer live, orders attachment writes
before compute loads, and retains the views and backing through completion.
Color initialization alone does not permit a depth load after depth Discard.
See [raster first hits](render-graph-scene-shaders.md#raster-first-hits-and-secondary-rays)
for the renderer-owned visibility/depth integration.
