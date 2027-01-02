# Windows and Direct3D 12 backend

Ludus runs on Windows through a Win32 Platform backend and a Direct3D 12 RHI
backend. This page owns that port: the decision, the contracts of the slices
that exist, the [port record](../development/platform-porting.md#reusable-record-format)
and the staged plan. The MSVC build has a runnable World player, installed
runtime SDK and native editor authoring viewport. The
[Windows lane](../development/continuous-integration.md#windows-direct3d-12-lane)
runs Ninja and Visual Studio 2022/MSBuild checks alongside the historical
Clang/WARP lane. Hosted WARP coverage and remaining physical GPU and desktop
qualification are tracked in [D7](#d7-qualify-the-windows-profiles).


## Decision

Windows renders with **Direct3D 12**, not Vulkan. Direct3D 12 is the platform's
native, always-installed graphics API; it needs no loader or ICD on the player's
machine, PIX and the debug layer are its first-class tools, and the
[graphics debugging plan](graphics-debugging.md) already names PIX and DRED as
the Windows capture and crash-analysis path. Vulkan on Windows would duplicate
the Linux backend without removing the need for D3D12-specific integration.

The backend follows the existing RHI shape: one private backend translation unit
(`modules/graphics/rhi/src/rhi_d3d12.cpp`) implements `internal/backend.h` and
the resource hooks, and the public API gains only `Backend::Direct3D12` and
`BackendAvailability::HasDirect3D12`. Native Auto selects it on Windows, as it
selects Vulkan on Linux and Metal on macOS. No COM, Win32 or D3D12 type appears
in a public header; Win32 handles cross the Platform/RHI boundary as borrowed
`void*` in `NativeWindowInfo`.

The historical Clang build uses the toolchain that the
[Windows threading lane](threading.md#milestones) qualifies: pinned Clang 23
with the Microsoft STL, dynamic CRT and Windows SDK. Targeting the MSVC ABI
identifies the ABI used by the Clang build. The D0 source build uses Microsoft's
`cl.exe`.

The target Windows toolchain is a pinned **MSVC `cl.exe` toolset**, Microsoft
linker, Microsoft STL, dynamic CRT and Windows SDK. D0 must choose and record
exact versions after C++23 compatibility tests; no MSVC version is qualified by
this plan alone. Keep LLVM 23 for repository formatting/static analysis and
existing non-Windows compiler profiles. Windows Clang may remain an optional
portability check after MSVC acceptance, with its own evidence and SDK identity.

Shaders continue through pinned Slang/DXC to DXIL regardless of C++ compiler or
build generator ([DXIL artifacts](#dxil-artifacts)). The D1/D2 closure adds no
third-party runtime dependency; later runtime/editor dependencies require their
own audit and packaging. COM objects remain owned by `UniquePtr<T, ComRelease>`,
a private release protocol over the Ludus owner.

## Port record

| Field | Value |
| --- | --- |
| Target | Windows x86_64, little endian, 64-bit pointers. See the [Agility runtime](#directx-12-agility-runtime) for the Windows loader requirement. D7 must revalidate the minimum OS against the full runtime/editor dependency set. |
| Host and tools | Current: Windows host, LLVM 23.1.3, CMake/Ninja/Conan. Target: pinned MSVC toolset/SDK, Ninja and MSBuild; exact new pins and setup delivered in D0 |
| Target SDK | Current: Windows 10/11 SDK supplied by the build image, Microsoft STL and dynamic CRT. D0 pins the SDK and matching dependency/CRT configuration for MSVC |
| Runtime graphics | Direct3D 12 at feature level 11_0 or higher on a hardware adapter, otherwise WARP |
| Unsupported variants | 32-bit x86, ARM64 and ARM64EC; UWP/GDK |
| Dependency pins | Windows x64 executables use the DirectX 12 Agility SDK 1.620.1; build-time Slang 2026.1.2 (Windows x86_64) and DXC 1.9.2609 in `config/shader_toolchain.json`; Catch2 for tests through the existing Windows Conan profile |
| Validation | Existing Clang D1/D2 lane: `.github/workflows/windows-direct3d12.yml` on `windows-2022` (WARP; no GPU). MSVC, MSBuild and physical-GPU acceptance pending |
| Owner and branch | D1: `codex/windows-direct3d12-rhi` (merged); D2: `codex/windows-d3d12-dxil-draw`; D3a: `codex/windows-integration-d3a`; D3b: `codex/windows-integration-d3b`; D4a: `codex/windows-d4a` |
| Last audited base | Plan/toolchain audit: `develop` at `94bc3e3c` (2026-10-26); historical D1/D2 runtime evidence remains at the commits recorded below |

## Developer workflow contract (planned)

CMake owns targets, dependencies, compiler options, shader recipes and generated
files for every supported environment. Generate `.sln`/`.vcxproj` into ignored
build directories; maintain project structure in CMake, not the generated
projects. Use separate build/cache/output directories for Ninja and MSBuild.
No second handwritten MSBuild project graph is required.

| Environment | Configuration and execution | Acceptance |
| --- | --- | --- |
| VS Code | Shared CMake presets, CMake Tools, Ninja, MSVC | Configure/build/test/debug the engine checkout and an external SDK project; navigation and Problems diagnostics match the selected configuration |
| Visual Studio | CMake Visual Studio generator, generated solution/projects, MSBuild, MSVC | Generate/open/build/test/debug; switch configurations; rebuild shaders and regenerate after CMake changes |
| CLI / other source editors | Same documented CMake configure/build/test presets, Ninja, MSVC | Build and launch without an IDE or Ludus editor; report missing tools with actionable setup diagnostics |
| Ludus editor | Shared project setup and CMake presets; Ninja/MSVC by default | Build/play/reload and resolve configuration-specific artifacts through the CMake File API; support a project's admitted MSBuild preset too |
| Windows CI | MSVC/Ninja main validation plus MSBuild workflow coverage | Validate each admitted closure as it grows, including generated shaders, tests and installed consumers; D7 records full profile qualification |

Both build generators must use the same pinned MSVC toolset, SDK, CRT policy
and matching dependency binaries. Pin tool inputs in the existing configuration
owners and preserve local machine paths in ignored user settings. Do not assume
Clang-produced SDKs or game DLLs are interchangeable with MSVC artifacts;
validate their compatibility through the existing SDK/game ABI checks.

Visual Studio is a multi-configuration generator. D0 must map Ludus Debug,
Development, Profile and Release flavors consistently to configurations,
assertions, flags, dependency variants, PDBs, generated shaders, output paths
and install/export metadata. Audit `CMAKE_BUILD_TYPE` assumptions and fixed
artifact paths; build, CTest and install must select the intended configuration.
The same checks apply to SDK project setup and repair. The D0 source build
exposes Debug, Development, Profile and Release in one Visual Studio solution.
Development and Profile share the optimization, debug information and
dependency ABI of `RelWithDebInfo`. Profile disables assertions and keeps
CPU-trace instrumentation enabled. Release uses Release build settings and
dependencies, disables assertions and compiles out CPU-trace instrumentation.
Default logging starts at Trace, Debug, Info and Warning in flavor order.
Each configuration has its own policy headers, shader outputs and binaries.
Existing solutions explicitly configured for one Ludus flavor still use
that flavor's CMake configuration.

Embedded shader/script editing and external source editors share the owning
compiler/runtime validation and publication operations. Cover includes, source
locations, Unicode/spaced paths, file replacement on save and concurrent edits.
Report conflicts without overwriting unsaved document edits. Engine C++ changes
use the selected CMake build; shader/script edits use only their supported reload
contracts. Failed or stale candidates must not replace the last accepted
runtime state or drawable viewport.

See the existing [project setup](../development/project-sdk-workflow.md),
[live game editing](../development/project-live-reload.md) and
[shader authoring](../development/render-graph-authoring.md) owners for shared
contracts. Windows support must extend those workflows rather than duplicate
their project model or introduce a separate compiler pipeline per editor.

## Win32 Platform backend

`WindowManager` selects the Win32 backend (`LUDUS_PLATFORM_WIN32`) on Windows.
`Initialize` registers one window class and asks for per-monitor DPI awareness
(version 2); a manifest or an earlier call that already fixed the process DPI
mode wins, and initialization is repeatable.

Create, pump and destroy a window on one thread: Win32 delivers a window's
messages only to its creating thread. `HandleEvent` from another thread returns
false and destroying a window off its thread is a contract violation.
`HandleEvent` drains the whole thread queue, so it also dispatches messages for
that thread's other windows; a `WM_QUIT` is left for the application's loop.

Titles are copied from valid UTF-8 of at most 4096 bytes. The requested width
and height are logical units (96 DPI) from 1 through 16384, scaled by the
window's monitor DPI, matching Cocoa's logical points. `NativeWindowInfo`
reports `WindowSystem::Win32`, the borrowed `Win32WindowOrNull` HWND, client-area
pixels and `Scale` as DPI over 96. Minimizing publishes a zero extent and
`WindowVisibility::Minimized`; a hidden window reports `Occluded`. Win32 has no
portable occlusion signal, so a covered window still reports `Visible`. Closing
the window (`WM_CLOSE`) destroys it, clears the handle and extent, reports
`Occluded`, and makes `HandleEvent` return false. Keyboard sinks are retained
but not yet fed; physical keys, text input and the Win32 key map are a later
slice.

Platform's hosted window channel uses POSIX sockets and Mach ports and stays
unavailable on Windows; system entropy also reports unavailable until an audited
Windows source is added.

## Direct3D 12 backend (D1)

D1 starts a device and clears and presents frames through the ordinary RHI
lifecycle (`Start`, `SetFrameTarget`, `BeginFrameStatus`, `EndFrameStatus`,
`Shutdown`) and the legacy synchronous entry points.

- **Adapter selection.** DXGI enumerates adapters by high-performance
  preference, skips software adapters and creates the device on the first
  hardware adapter that supports feature level 11_0. If none does, the backend
  uses WARP, so GPU-less hosts and CI run the same code path.
  `GetMeasurementAdapter` reports the adapter name, vendor and device IDs, and
  whether it is the software adapter.
- **Windows.** `Start` accepts a headless window or a live Win32 window owned by
  the calling thread. Hosted windows report `InvalidWindow`.
- **Frames.** One direct queue, one fence and two frame slots, each with its own
  command allocator; `BeginFrameStatus` waits only for the slot it reuses. A
  Win32 window gets a two-buffer flip-discard swap chain in BGRA8 that DXGI
  stretches to the client area; Alt+Enter fullscreen is disabled. Headless
  sessions clear an offscreen BGRA8 texture. A changed frame target resizes the
  swap chain or texture after draining the queue. Presentation waits for
  vertical blank.
- **Skipped frames.** A zero-size target, or a minimized or hidden window,
  returns `Skipped` without acquiring a buffer.
- **Failure.** A removed, reset or hung device, or a fence wait longer than
  10 seconds, fails the session with `DeviceLost`. Other command, resize or
  `Present` failures report `RenderingUnavailable`. The facade then shuts the
  backend down.
- **Debugging.** Debug and Development builds try to enable the Direct3D 12 debug
  layer and the DXGI debug factory. The app-local SDK includes the matching
  Direct3D 12 debug layer. The DXGI debug factory uses the Windows *Graphics Tools*
  optional feature. The backend can continue when either is unavailable.
- **Limits.** `MaxFrameDimension2D` is 16384 and the uniform limit is the 64 KiB
  constant-buffer view, clamped by the facade to 16384 bytes.

## Fullscreen compatibility draw (D2)

D2 implements the fullscreen resource API of `render.h` (`CreateShader`,
`CreateUniform`, `CreatePipeline`, `UpdateUniform`, `DrawFullscreen` and the
matching `Destroy` calls) on Direct3D 12, through the legacy facade and the
explicit device path alike.

- **Shaders.** `ShaderDescription::Dxil` carries a signed DXIL container and
  `DxilEntry` its entry name. The facade accepts a Direct3D 12 shader only when
  the bytes start with a `DXBC` header whose recorded size matches, and the entry
  is a valid name; otherwise `InvalidDescription`. The backend then reads the
  container's part table: the `DXIL` program must be of the requested stage, and
  the pipeline state validation part (`PSV0`, runtime info version 3 or later)
  must name the same entry and stage, or creation reports `Failed`. The reader
  (`src/dxil_container.cpp`) is portable and unit-tested on every host. The
  bytecode is copied, so the description is borrowed only for the call.
- **Root signature.** One root signature per device holds a single root constant
  buffer view at register `b0`, space 0, visible to every stage, with the hull,
  domain and geometry stages denied. There are no descriptor tables, samplers or
  input layout.
- **Uniforms.** Each uniform owns one persistently mapped upload-heap buffer per
  frame slot, rounded up to the 256-byte root CBV alignment. `UpdateUniform`
  snapshots the bytes on the CPU; `DrawFullscreen` copies them into the open
  slot's buffer, which that slot's fence wait has already released, so a frame in
  flight never sees a later update.
- **Pipelines.** A graphics pipeline state object targets the BGRA8 surface with
  blending off, culling off, depth clip on and no depth-stencil target: the
  fullscreen draw neither tests nor writes depth on any backend, and Metal's
  depth attachment belongs to its raster pass rather than this contract.
  Shaders can be destroyed once a pipeline exists. Destroying a pipeline or a
  uniform drains the queue first, because a submitted frame may still use it.
- **Draw.** `DrawFullscreen` binds the root signature, pipeline and the slot's
  uniform address, sets a viewport and scissor covering the acquired target and
  issues one 3-vertex triangle list draw. Pixel origins are top-left, matching
  the Vulkan and Metal pixel tests.

D3a adds resources and D3b adds the raster drawing/pass implementation described
below. D4a adds the transfer/lifetime implementation and offscreen-only frames
(`ShouldPresentToSurface = false`). D4b adds portable compute and indexed indirect
draws through the ordered graph. GPU timing/pass scopes, native interop, ray
queries and spatial upscaling remain unavailable. The Windows SDK ships the RHI
closure. The renderer, editor and game host are later milestones.

### Raster resources and bindings (D3a)

The private `raster_d3d12.cpp` owner shares D1's device, direct queue and fence.
The resource-only D3a slice exposed zero draws, color attachments and vertex
stride. D3b extends that implementation as described below; this does not complete
the MSVC baseline in D0.

- **Buffers.** Vertex, index and uniform buffers use default heaps populated by
  owned staging copies on the direct queue. Creation snapshots complete initial
  bytes before returning `Ready` for subsequent same-queue use; D4a tickets
  separately expose GPU completion. Native padding is zeroed and rounded to
  the 256-byte CBV alignment. Uniform slices retain their
  logical byte bounds; descriptor sizes round up within that backing. D4b adds
  storage roles to this same allocation and retirement path.
- **Textures.** Original-format sampled RGBA8/sRGB, R8, RG8, RGBA16F and BC1/3/5
  allocations support complete mip chains in D2, arrays, cubes and volumes when
  `CheckFeatureSupport` admits the native format/dimension. Native copyable
  footprints determine aligned row/slice placement; caller padding is preserved
  in the borrowed upload contract, without conversion. Creation returns `Pending`;
  `GetStatus` or ordinary frame collection publishes `Ready` after the queue fence.
  Compressed base extents must be block-aligned. Staging bytes consume the
  resource budget in addition to logical texture bytes
  and are released at completion. D3a did not implement attachments; D3b adds
  them below. D4a adds deferred initialization and general RGBA8 transfers.
- **Views and samplers.** Color SRVs select bounded mip/layer ranges, retaining
  the source allocation. D2 views of an array/cube layer report `Unsupported`
  because a D3D12 array SRV cannot be bound as a scalar Texture2D. Depth/stencil
  sampled views remain unavailable; D3b adds writable color views. Samplers
  implement nearest/linear texel and mip filtering and clamp/repeat addressing; no comparison or anisotropy.
- **Bindings.** Scalar uniform, sampled-color and sampler layouts create a root
  signature with one table per binding at the same native register in space zero.
  Each device owner has one shader-visible CBV/SRV/UAV heap, sized by
  `StorageLimits::BindingDescriptors`, and one shader-visible sampler heap. An
  immutable set writes its resource descriptors once into slots of the shared
  heap; sampler entries point at their sampler record's descriptor. Binding a set
  therefore selects tables without switching heaps, which Microsoft warns can
  stall the GPU on some hardware. A set's slots return to the heap when the
  registry retires the set after its last accepted use. Live sampler records are
  limited to 2048 (`D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE`); a larger
  `ResourcesPerKind` reports `CapacityExceeded` for the excess samplers. The
  shared registry budgets every descriptor and retains layout/resources through
  snapshot retirement. Dynamic offsets, descriptor arrays, runtime arrays and
  partial binding remain explicitly unavailable. Set creation is transactional; a
  rejected set allocates no heap slots.
  See the [descriptor heap review](#descriptor-heap-review) for the remaining
  root-signature work.
- **Lifetime.** Texture upload backing and its allocator/list remain owned until
  the exact creation fence completes, including logical destruction while pending.
  Submission bookkeeping reserves a configured completion cell before encoding and
  maps accepted ordinals to the existing queue fence. Reset drains the queue before
  physical destruction. A failed signal retains submitted creation backing until a successful drain or
  original-fence completion; a timeout keeps that backing across device restart.
- **Shaders.** Raster DXIL is reflected independently at build time, including
  native registers, uniform member offsets and vertex inputs. Native creation
  checks stage/entry and the complete PSV0 resource table against the copied scalar
  layout: a shader resource without a layout entry, wrong spaces, ranges, categories
  and dimensions reject. Layout entries the stage does not read are accepted (D6c):
  the renderer's deferred and clustered ABIs bind every slot while each stage reads
  a subset. Bytecode is copied into budgeted storage; D3b consumes it in pipelines.

The Windows lane builds `d3d12_resource_tests.cpp` beside D1/D2: partial-profile
admission, descriptor/resource exhaustion and reuse, retained snapshots, padded
mip/array/cube/volume creation across native formats, pending-upload destruction
and restart, and real raster DXIL interface rejection. Portable PSV reader tests
and resource-only facade admission run with the common lifecycle suite on every
host. The Clang/WARP run at `172002e4` passed the Win32, common lifecycle and
Direct3D 12 suites in [PR #617](https://github.com/The-Ludus-Project/Ludus/pull/617),
[run 40359506345](https://github.com/The-Ludus-Project/Ludus/actions/runs/40359506345).
The separate MSVC primitive probe passed too; it does not establish compilation
of this RHI with `cl.exe`. Cross-compilation checks Windows syntax/backend closure;
production MSVC and physical-adapter execution remain necessary for the full port. These resource tests do not establish rendered image
correctness; D3b owns shared raster/image conformance.

### Descriptor heap review

Fabian Giesen's
[2018 thread on Direct3D 12 root signatures](https://x.com/rygorous/status/962473993109258240)
recommends writing a static material's descriptors ahead of time into
descriptor tables, keeping per-draw data in root parameters, and using a
descriptor ring with `CopyDescriptors` only for data more dynamic than that.
Microsoft's [Descriptor Heaps Overview](https://learn.microsoft.com/windows/win32/direct3d12/descriptor-heaps-overview#switching-heaps)
adds that switching heaps can stall the GPU on some hardware.

Ludus already wrote each immutable set's descriptors once, at creation, but gave
every set its own shader-visible heaps, so consecutive draws with different sets
switched heaps. Sets now share one CBV/SRV/UAV heap and one sampler heap per
device owner, as described under [Bindings](#raster-resources-and-bindings-d3a).

Two parts remain, tracked in
[#3023](https://github.com/The-Ludus-Project/Ludus/issues/3023). First, the root
signature still uses one table per binding instead of one table per update
group. Second, Direct3D 12 still lacks R11a dynamic uniform offsets, which would
map to root constant buffer views. Without them, per-draw values need a separate
set per draw. Decide on these when a physical Direct3D 12 adapter can measure
root-table calls per draw, CPU submission time and GPU time for a representative
World. WARP cannot show this cost.

### Raster pipelines and passes (D3b)

D3b implements indexed triangle lists through the existing explicit-device API.
`PortableRaster` and the common ordered raster graph become available. D4b
extends the graph with compute and indirect draws. D4a extends lifetime transfers below. Native MSVC,
physical Windows GPU execution and full-engine qualification remain separate
acceptance work. The implementation is on `codex/windows-integration-d3b`.

- **Pipelines and inputs.** A dedicated private pipeline/pass owner consumes
  D3a's copied DXIL and root signatures. Vertex attributes use the native ISG1
  signature's semantic name/index for the reflected input register, rather than
  guessing names from attribute locations. Two streams support per-vertex or
  divisor-one per-instance float2/3/4 data, with 16/32-bit mesh indices. Pipelines
  retain the facade's shader/layout dependencies until submission retirement.
- **Raster state.** Culling is disabled. Depth uses canonical [0,1], explicit
  Less/LessEqual/Greater/GreaterEqual/Always comparisons and independent writes.
  Blend uses premultiplied alpha in the attachment's linear domain. Front/back
  stencil operations, masks and reference implement the shared eight-bit contract;
  native counter-clockwise front faces preserve canonical clip-space orientation.
- **Attachments.** Single-sample RGBA8, sRGB and supported RGBA16F allocations
  have private depth (D32F), or depth/stencil (D32F/S8). Writable views select one
  mip and layer, including array/cube attachments. Up to four color targets use
  independent load/store contracts. Surface depth is budgeted, retained across
  passes, and replaced after draining the queue on an extent change. The private
  depth is a typeless resource (`R32_TYPELESS`, or `R32G8X24_TYPELESS` with stencil),
  so a depth-aspect view samples it as `R32_FLOAT` and `DepthSampled` is advertised.
  It follows the texture's transitions: depth writes in attachment passes, shader
  reads elsewhere. MSAA, resolves and sampled stencil are not advertised.
- **Passes and barriers.** Clears initialize the complete selected attachment,
  independently of viewport/scissor. Draw rectangles use top-left physical
  pixels; empty scissors issue no draw. Discard invalidates facade contents;
  native bits may remain. Whole-allocation transitions order attachment writes
  before vertex/fragment sampling on the existing direct queue. Creation uploads
  enter the same tracked sampled state. CPU attachment descriptors are immutable;
  binding heaps and resources retire through the shared submission fence ledger.
- **Conformance.** `portable_raster_conformance_tests.cpp` is compiled unchanged
  into the Windows suite and Vulkan/Metal pixel suite. Complete images cover
  sampling origin, sRGB decoding, premultiplied blending, conventional/reverse
  depth, rectangles, both index widths, a 40-frame burst, detached dependencies,
  resize/restore, two-instance advancement, render-to-sample RGBA8/sRGB/HDR,
  selected mips, MRT and front-face stencil across
  load/store pass boundaries. A graph surface-clear regression also exercises
  preflight before frame acquisition, when the actual surface extent is unavailable.
  Color conversion permits one UNORM byte; binary
  MRT/stencil images are exact. The portable ISG1 reader also has malformed-input
  and failure-output preservation tests in the common lifecycle suite.

Clang/WARP validation passed for `c239b3d9` in
[PR #620](https://github.com/The-Ludus-Project/Ludus/pull/620),
[run 40369593745](https://github.com/The-Ludus-Project/Ludus/actions/runs/40369593745):
Win32 (38 assertions, 5 cases), common lifecycle (10724 assertions, 177 cases)
and D3D12 (3172 assertions, 19 cases), including the shared complete images and
debug-queue corruption/error checks. The separate D0 MSVC primitive probe also
passed; it does not establish an MSVC build of this RHI. Locally, Clang 23 builds
the Windows closure warning-clean, and the common lifecycle and shared Metal
conformance suites pass under ASan/UBSan (669 assertions in the shared suite).
Physical Windows GPU evidence remains pending.

### Transfers, readback and lifetime (D4a)

The private `transfer_d3d12.cpp` owner implements the existing
[upload/readback](../development/fullscreen-rendering.md#upload-and-readback-rings)
and [mutable-transfer](../development/fullscreen-rendering.md#mutable-transfers-and-mip-initialization-r8)
contracts on D1's direct queue and fence. No public native handles or second
submission ledger are introduced. The implementation branch is
`codex/windows-d4a`. Clang/WARP validation passed at `5b56bea2` in
[PR #622](https://github.com/The-Ludus-Project/Ludus/pull/622),
[run 40375496878](https://github.com/The-Ludus-Project/Ludus/actions/runs/40375496878):
Win32, common lifecycle and Direct3D 12 suites all passed. The local shared Metal
render suite passed 2,543 assertions across thirteen cases, including 409
assertions in the four transfer cases. These runs do not qualify physical
Windows hardware or the production MSVC toolchain.

- **Buffer copies.** Initial ticket uploads, bounded updates and asynchronous
  readbacks use upload/default/readback heaps. Default buffers use D3D12's
  documented buffer promotion/decay across ordered command-list executions.
  Ordinary initial creation also retains staging and native destination backing
  through completion, even after immediate public destruction. Staging consumes
  the resource budget in addition to the logical allocation.
- **Texture copies.** RGBA8Unorm D2, single-sample textures support deferred mip
  initialization, full or partial updates, copies between distinct allocations
  and asynchronous region readback. Other transfer formats/shapes remain
  `Unsupported`. Whole-resource barriers restore a read source's previous state;
  successful destinations finish in the tracked vertex/fragment sampled state.
  Native rows are 256-byte aligned, with zero-offset placed footprints; public
  readback strips native padding and zeroes caller row padding. No conversion or
  mip generation occurs.
- **Completion and cancellation.** Each configured upload/readback slice owns
  its staging, allocator, list, fence and source/destination COM references.
  Polling never waits or maps unfinished work. Mapping failure preserves caller
  output through the common scratch-copy contract. Releasing a pending ticket
  cancels notification while retaining the slice and source leases until its
  exact fence completes. A failed signal or shutdown timeout retains native
  backing until original-fence completion, device removal or a successful drain;
  restart cannot reuse an unfinished slice. Shutdown invalidates ticket identities.
- **Offscreen frames.** `ShouldPresentToSurface = false` selects an offscreen
  BGRA8 frame target, skips swap-chain acquisition/presentation and ignores
  Win32 visibility/minimization. The same frame-slot fence and resource retirement
  rules apply. Owned raster attachments remain required for offscreen raster
  passes; zero target extents still skip work. A later presented target resumes
  the existing swap chain.
- **Tests.** `portable_transfer_conformance_tests.cpp` runs unchanged on D3D12,
  Vulkan and Metal: upload snapshots, buffer updates/readback, source destruction,
  failed-output preservation, deferred mip/rectangle copies, row orientation and
  padding, slice reuse, offscreen frames, raster attachment readback and restart.
  The Windows-specific queue-gating regression forces pending work to prove
  cancellation cannot recycle either transfer direction early, checks reuse
  after completion and inspects debug-layer errors/corruption.

### Compute and ordered graphs (D4b)

- **Admission.** The Direct3D 12 adapter must expose shader model 6.0 and the
  backend must create the indexed indirect command signature before enabling the
  compute profile. Applications can require `Compute` and
  `OrderedRasterGraph` during device creation. Local groups are bounded to 256
  invocations, with a maximum of 64 on the Z axis. The dispatch limit is 65,535
  groups per axis. Native compute pipeline creation is synchronous.
- **Bindings.** Compute layouts support scalar uniform buffers, unfiltered
  `Texture2D` color views, and structured SRV/UAV buffers in register space zero.
  Use the generated compute reflection for the layout. A storage binding's
  reflected `MinSize` supplies the native element stride: a multiple of four
  bytes up to DXIL's 2,048-byte structured stride limit. A larger record sets
  `RasterBinding::IsByteAddressed`; its shader declares `ByteAddressBuffer` or
  `RWByteAddressBuffer`, and the backend binds a raw R32 typeless view counted
  in 32-bit words. A structured shader resource never matches a byte-addressed
  binding, nor a raw one a structured binding.
  Use a 256-byte-aligned offset and a range that contains a whole number of
  elements (records, for a byte-addressed binding). Storage buffers can also serve as vertex or indexed indirect inputs
  when created with the corresponding role. A fragment stage may read a
  structured buffer through the same `StorageRead` binding (D6c); raster draws
  transition it to a shader-readable state before binding the set, as the
  ordered graph does before a dispatch. R12b also admits vertex-stage structured
  reads, pixel-shader structured writes (UAVs) and write-only typed UAV storage
  textures in pixel and compute shaders; see the
  [R12b raster-storage profile](../development/fullscreen-rendering.md#raster-stage-storage-buffers-and-textures-r12b).
  Compute reads sampled depth through an R32_FLOAT view. Descriptor arrays,
  dynamic offsets, stencil loads and acceleration structure bindings remain
  outside the Direct3D 12 compute profile.
- **Ordering and lifetime.** The shared graph compiler validates versions and
  packet uses before acquiring a frame. The direct command list orders dispatch
  and raster work with UAV barriers between dependent writes and state
  transitions when a compute-written buffer is read as an SRV, vertex stream,
  or indirect command. The shared submission ledger retains detached
  pipelines, descriptors, and resources through the frame fence. Uploads,
  updates, and asynchronous readbacks use the same queue in separate command
  lists, with buffer decay to common state at each execution boundary.
- **Conformance.** The shared ordered-compute fixture runs on Direct3D 12,
  Vulkan, and Metal. It uploads a counter at a nonzero storage offset, advances
  it in two dispatches, reads it through an SRV to generate vertices and an
  indexed indirect command, then compares buffer bytes and the complete
  offscreen image after asynchronous readback. The Windows test also checks
  the debug queue when available.

### DXIL artifacts

`ludus_compile_shader` compiles DXIL **only when CMake runs on a Windows host
and targets Windows**: it runs Slang's `dxil` target, which has the pinned DXC
(`dxcompiler.dll`) compile shader model 6.0. Ludus's Windows toolchain
requires the matching validator DLL (`dxil.dll`) and signed output for retail
Direct3D 12. [Upstream DXC](https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.9.2609)
also publishes Linux builds. Ludus currently supports offline DXIL production
on Windows hosts. Linux and macOS native builds use their own shader targets,
and cross-compiled Windows configurations stop with a setup error.
The helper supports fullscreen shaders, scalar `RASTER` vertex/fragment stages
and scalar `COMPUTE` stages. Pass `COMPUTE` with the Slang entry name and use
the generated `Compute()` description. Stage headers carry target-specific
bindings, uniform members, and vertex inputs or compute workgroup dimensions.
The Direct3D 12 backend compares the entry, register kinds, and compute workgroup
dimensions against the DXIL container before creating a pipeline.

The RT1 trace recipes set `dxil_out_of_line`. For these kernels the driver
asks Slang for HLSL and reflection, then passes the transformed HLSL to the
same pinned DXC. Large helpers would otherwise be duplicated at each call.
Shader model 6.0 rejects vector and struct arguments at these call boundaries.
The driver groups consecutive fields of the same scalar type into arrays
and preserves input, output and update directions through local casts.
No additional descriptors or shared memory are involved. The generated
`.compute.hlsl` and the two commands in the manifest are available for inspection.

`config/shader_toolchain.json` pins the Slang Windows archive and the DXC
release archive by SHA-256, plus the two DLLs themselves. On the Windows host:

```bash
python scripts/shader-probe bootstrap
cmake ... -DLUDUS_SLANG_COMPILER=out/shader-tools/slang/bin/slangc.exe \
  -DLUDUS_DXC_DIRECTORY=out/shader-tools/dxc
```

The build driver (`cmake/shaders/compile_shader.py --dxil`) checks the DLL
hashes, defines `LUDUS_DXIL=1`, reflects the uniform independently (one
constant buffer at `b0`, space 0, at most 16384 bytes), rejects a container
whose hash is zero or a constant bypass value, and writes a header with
4-byte-aligned `Dxil` arrays and `DxilEntry` names. Slang passes
`SV_VulkanVertexID` to HLSL unchanged, so shaders spell the fullscreen vertex
index `LUDUS_SHADER_VERTEX_ID` from the RHI's `raster_bindings.slang`, which
selects `SV_VertexID` for DXIL. DXC is licensed under NCSA and MIT terms;
`dxil.dll` is covered by Microsoft's DirectX Shader Compiler license. The
[Windows runtime SDK](../development/project-sdk-workflow.md#windows-runtime-sdk)
uses Slang and DXC as prerequisites for offline shader compilation. Games
consume cooked DXIL at runtime. The separate
[Windows shader-worker install](../development/render-graph-authoring.md#windows-worker)
includes the two DLLs and their license texts for authoring and reload.

## DirectX 12 Agility runtime

The Windows graphics tests, the World player, and executables configured with the
installed SDK's `ludus_apply_app_policy` use Microsoft's DirectX 12 Agility SDK
automatically. CMake downloads and verifies the pinned x64 NuGet package when
configuring the Windows tests, runtime preset, or Visual Studio SDK. The installed Ludus SDK includes that runtime,
so building a consumer from a relocated SDK uses the same version offline.

The build exports the SDK version and relative path from each executable and
stages the matching DLLs in its `D3D12/` subdirectory. Windows uses its system
core when that core is newer. The Agility loader requires Windows 10 version 1909
with the applicable servicing update or a later supported Windows release.
Direct3D feature support still depends on the adapter and driver.
See [Microsoft's Agility SDK setup guide](https://devblogs.microsoft.com/directx/gettingstarted-dx12agility/).

For a custom CMake executable that skips `ludus_apply_app_policy`, call
`ludus_enable_d3d12_agility(your_executable)` after creating the target. When
distributing the application, keep `D3D12/D3D12Core.dll` and
`D3D12/LICENSE.txt` beside the executable in that layout. The matching
`d3d12SDKLayers.dll` is for development builds. If a deployment reports an
invalid Direct3D redistributable, restore the `D3D12` folder from the same build.

### Packaged WARP for tests

Windows test builds also download Microsoft's pinned Direct3D WARP package
(`Microsoft.Direct3D.WARP` 1.0.23) and stage `d3d10warp.dll` in a `WARP/`
subdirectory beside each test executable that calls
`ludus_attach_d3d12_warp`. Before it creates a device, the Direct3D 12 backend
loads `WARP\d3d10warp.dll` by full path when that file exists, so WARP devices
use the packaged build instead of the copy that ships with Windows. Executables
without the directory, including every shipped application, keep the system
WARP.

The render-graph DXIL suites (`ludus_render_graph_dxil_tests`) and the terrain
GPU suite (`ludus_graphics_terrain_gpu_tests`) use it. The WARP
in the hosted Windows Server 2022 image hung or drew Atmosphere-lit opaque
pixels black once the Atmosphere resolve shader grew to about 140 KB of DXIL.
1.0.23 removed that WARP's control flow nesting limit of 64, draws them, and
runs the deferred suites about eight times faster, which keeps the Windows
Ninja job inside its hour. With `LUDUS_TEST_REQUIRE_WARP` set, the DXIL suite checks
that the process loaded the staged DLL. If it reports the system copy, rebuild
the test target to restore its `WARP` folder.

Two depth-precision cases miss their tolerances on 1.0.23: the near
directional doorway and the reverse-Z far-receiver rebuild. They run on the
system WARP in `ludus_render_graph_dxil_system_warp_tests`, which loads the
main suite's cooked default graph. CMake places the two executables in separate
output directories, so only the packaged suite finds the staged DLL beside it,
including when an incremental build retains the DLL from an earlier build. See
[Microsoft's WARP package notes](https://aka.ms/direct3dwarp) for the loading
rules.

Keep shader code that those two cases reach shallow. In batch 52973530094, three
nested branches added to the shadow comparison made the near directional case
lose its light's shadow map on the system WARP, with 430 failed checks and no
debug-layer message. Selecting the results instead of branching fixed it. The
packaged WARP drew both versions correctly apart from the doorway edge above.

## Build and test

### MSVC source presets

In an x64 Visual Studio 2022 developer shell with MSVC 14.44 and Windows SDK
10.0.26100.0, put the pinned CMake and Ninja on `PATH`. Set
`LUDUS_WINDOWS_DEPENDENCIES` to the directory containing the Conan CMakeDeps
outputs for Catch2. Use the Windows MSVC Conan profile with Debug,
RelWithDebInfo, and Release dependencies. Bootstrap Slang and DXC with
`python scripts/shader-probe bootstrap`.

The `windows-msvc-debug`, `windows-msvc-development`,
`windows-msvc-profile`, and `windows-msvc-release` presets each configure a
Ninja tree and have matching build and test presets.

```powershell
$targets = @('ludus_foundation_base_tests', 'ludus_platform_win32_tests', 'ludus_rhi_d3d12_tests', 'ludus_rhi_lifecycle_tests')
$suite = '^ludus_(foundation_base|platform_win32|rhi_d3d12|rhi_lifecycle)_tests$'
$env:LUDUS_TEST_REQUIRE_WARP = '1'

cmake --preset windows-msvc-development
cmake --build --preset windows-msvc-development --target @targets
ctest --preset windows-msvc-development --tests-regex $suite

cmake --preset windows-msvc-visual-studio
cmake --build --preset windows-msvc-visual-studio-profile --target @targets ludus_windows_sdk
ctest --preset windows-msvc-visual-studio-profile --tests-regex $suite
cmake --install out/build/windows-msvc-visual-studio --config Profile --prefix C:/SDKs/Ludus/Profile
```

The Visual Studio configure preset produces one solution with all four
configurations. Its build and test preset suffixes are `debug`, `development`,
`profile`, and `release`. For external projects, use the
[Windows MSVC project setup and repair commands](../development/project-sdk-workflow.md#windows-msvc-projects).

### Backend tests

The following tests cover the existing Win32 and D3D12 closure.

The Windows configure builds the threading closure plus Identity, Math, Logging,
Input, Platform and the RHI (top-level `CMakeLists.txt`). The
[Windows Direct3D 12 lane](../development/continuous-integration.md#windows-direct3d-12-lane)
builds them warning-clean and runs:

- `ludus_platform_win32_tests`: window creation, DPI-scaled extent, minimize and
  restore, close, invalid requests and destruction.
- `ludus_rhi_d3d12_tests`: startup policy, headless clear and pixel readback,
  repeated target resizes across both frame slots, explicit limits, legacy
  restart while recording, and a Win32 swap chain that resizes with its window
  and skips minimized frames. With the shader tools configured (`LUDUS_TEST_DXIL`)
  it also lowers `tests/sdk_consumer/shaders/diagnostic.lusl` with the closure's
  `luslc`, compiles it and its retained Slang original to DXIL, requires
  identical pixels from the two, and checks entry/stage rejection, the fullscreen image pixel by pixel across
  resizes, a 40-frame burst over both frame slots, a 16384-byte uniform, restart
  with a recorded but unsubmitted draw, and drawing into a Win32 swap chain.
  The D4b case exercises required compute, dependent dispatch, indexed indirect
  raster, and public readback in the same journey.
- `ludus_rhi_lifecycle_tests`: the backend-independent facade suite, including
  the DXIL container reader on synthetic containers.

Contributors without a Windows host can compile the closure with the pinned
Clang and the mingw-w64 headers, which carry `d3d12.h` and `dxgi1_6.h`. This
checks syntax and the backend symbol closure only; the MSVC STL, the Windows SDK,
DXIL compilation and execution are qualified by the CI lane. The configure needs
a CMake toolchain file that sets these values (the engine refuses a configure
without `CMAKE_TOOLCHAIN_FILE`), with llvm-ar/llvm-ranlib and `-fuse-ld=lld`.

```bash
brew install mingw-w64
cmake -S . -B out/build/windows-mingw-check -G Ninja \
  -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
  -DCMAKE_CXX_COMPILER="$(brew --prefix llvm@23)/bin/clang++" \
  -DCMAKE_CXX_COMPILER_TARGET=x86_64-w64-mingw32 \
  -DCMAKE_SYSROOT="$(brew --prefix mingw-w64)/toolchain-x86_64" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLUDUS_BUILD_FLAVOR=Development \
  -DLUDUS_BUILD_TESTS=OFF -DLUDUS_WARNINGS_AS_ERRORS=ON -DLUDUS_ENABLE_CCACHE=OFF
cmake --build out/build/windows-mingw-check --target ludus_platform ludus_graphics_rhi
```

## Milestones

| Milestone | Scope | Exit evidence |
| --- | --- | --- |
| D1 (WARP verified) | Windows closure for Platform and RHI; Win32 windows; Direct3D 12 device, swap chain, clear, present, resize and readback | Windows lane passed on PR The-Ludus-Project/Ludus#573 ([run 40043576093](https://github.com/The-Ludus-Project/Ludus/actions/runs/40043576093)), merged as `7167c8a2`; presented frames on a hardware adapter still to be recorded here |
| D2 (WARP verified) | DXIL shader artifacts from the Slang toolchain (pinned DXC), `ShaderDescription` DXIL fields, root signatures, and the fullscreen compatibility draw | Fullscreen pixel tests passed on the WARP lane for PR The-Ludus-Project/Ludus#586 ([run 40102938249](https://github.com/The-Ludus-Project/Ludus/actions/runs/40102938249), `002969cf`); hardware-adapter run still to be recorded here |
| D0 (next; MSVC baseline) | Pin MSVC/SDK/CRT/dependencies; enable `cl.exe`, Ninja and generated Visual Studio/MSBuild projects; reconcile compiler policy and presets | D1/D2 and Foundation tests pass on MSVC; both generators configure/build/test; physical-GPU clear/fullscreen evidence recorded |
| D3a (Clang/WARP verified) | Raster resources, bindings and DXIL interfaces | Windows resource/binding, bounded failure, pending upload retirement and DXIL suites passed for PR #617 at `172002e4` ([run 40359506345](https://github.com/The-Ludus-Project/Ludus/actions/runs/40359506345)); production MSVC and hardware evidence remain pending |
| D3b (Clang/WARP verified) | Portable raster pipelines/passes, attachments, depth/stencil/blend and transitions | Shared raster images and debug-queue checks passed for PR #620 at `c239b3d9` ([run 40369593745](https://github.com/The-Ludus-Project/Ludus/actions/runs/40369593745)); production MSVC and physical-GPU evidence pending |
| D4a (Clang/WARP verified) | Transfers, readback and lifetime | Windows transfer/lifetime, offscreen, cancellation, failure preservation and raster suites passed at `5b56bea2` ([run 40375496878](https://github.com/The-Ludus-Project/Ludus/actions/runs/40375496878)); production MSVC and physical-GPU evidence pending |
| D4b (Clang/MSVC WARP verified) | Compute and ordered render graphs | Required compute admission and the shared mixed compute/raster/transfer journey passed at `9858bdb4` ([run 41951508494](https://github.com/The-Ludus-Project/Ludus/actions/runs/41951508494)) |
| D5a | Windows host services and Foundation validation | Native input, entropy, files/persistence/watch tests; diagnostics and Foundation runtime evidence |
| D5b | GPU measurement and debugging | Timestamp/pass-scope tests; PIX capture/markers and DRED failure diagnostics documented |
| D6a | Renderer, content and playable runtime | Shared authored project renders, accepts input, loads/saves and shuts down on a physical Windows GPU |
| D6b (Development MSVC WARP verified) | Installed SDK, projects and IDE journeys | Clean installed consumer; VS Code/Ninja and Visual Studio/MSBuild configure/build/test/debug; setup repair journeys. Runtime SDK consumers and IDE journeys passed at `29ea91b6` ([run 42164873456](https://github.com/The-Ludus-Project/Ludus/actions/runs/42164873456)); other runtime SDK flavors and interactive IDE sessions pending |
| D6c (standalone workflows verified) | Shader/script authoring, worker and live reload | Embedded/external edit-save-compile-reload; diagnostics, conflicts and failed replacement tests. The named-pipe shader worker emits signed DXIL, GameHost loads, reloads and retires DLLs whose PDBs match under socket supervision, and Behavior builds with MSVC; their suites run in the MSVC Ninja lane, as do the RG2/RG3, RG4 pool and default-graph pixel suites on Direct3D 12. The producer-to-renderer DXIL reload and relocated Behavior SDK player/debugger passed with MSVC at `72e97c7e` ([Windows run 42882047481](https://github.com/The-Ludus-Project/Ludus/actions/runs/42882047481)). The editor live-play tooling and embedded editors belong to D6d |
| D6d (Development MSVC WARP verified) | Interactive Windows editor and hosted viewport | Current project World/camera, navigation/edit/resize; GPU producer/consumer ownership and pending/failure publication tests. Passed at `93a6053da` in [run 42921153750](https://github.com/The-Ludus-Project/Ludus/actions/runs/42921153750) |
| D7 | Profile qualification and continuous validation | All required coverage rows verified at one candidate commit; hardware, lifecycle, performance and both build workflows recorded |
| D8 | Release packaging and distribution | Clean-machine install/launch, upgrades/data preservation, dependency/license inventory and matching symbols |

D1 and D2 remain historical completed slices under Clang/WARP, not MSVC exit
evidence. D0 precedes all new Windows implementation. D3a -> D3b -> D4a -> D4b
is the graphics dependency chain; D5a can progress after D0 alongside graphics.
D5b requires the submission/pass foundation from D4. D6a requires D4b and D5a;
D6b and D6c build on D6a, and D6d integrates them with hosted presentation.
D6a establishes a runnable sample for its recorded scope; D7 establishes the
qualified profile and D8 the distributable artifact under the shared
[admission gates](../development/platform-porting.md#admission-gates). Shared
code must retain Linux/macOS/browser regression coverage throughout.

### D0: establish MSVC and both build generators

- Declare the x86_64 baseline's required runtime/editor/renderer profiles,
  physical-GPU support matrix and minimum OS/dependency requirements. Assign
  subsystem owners and distinguish required functionality from optional
  feature-parity extensions before selecting implementation scope.
- Audit C++23 language/library support, compiler detection, intrinsics, alignment,
  calling conventions, assertions/debug breaks and export boundaries. Keep the
  exception-free engine and test-only exception boundary, strict language mode,
  warnings-as-errors, source policy and build-time budgets. Add equivalent MSVC
  warning controls; accepting `cl.exe` must not silently remove warning coverage.
- Pin the tested toolset, Windows SDK and CRT/dependency variants, including
  Conan profiles and Qt/Slang host-tool compatibility where applicable. Reconcile
  [ADR 0025](../decisions/0025-llvm-toolchain-pin.md), contributor rules, setup,
  SDK identity and Behavior compiler admission in the implementation change;
  retain LLVM formatting/tidy and other platforms' compiler profiles.
- Add selectable configure/build/test presets and Windows setup/repair for
  Ninja/MSVC and Visual Studio/MSBuild. Make flavor/configuration, generated
  shader dependencies and File API artifact resolution work for both. Validate
  a single-file edit and shader/include edit trigger the correct incremental
  rebuild. Discover developer tools without requiring one particular IDE.
- Port/re-run the existing Foundation, Win32, lifecycle and DXIL fullscreen tests
  under MSVC on WARP and physical hardware. Existing Clang checks remain until
  equivalent MSVC coverage is established. Later milestones extend both build
  workflows; the current limited module closure must not be advertised as a
  complete installed SDK.

#### D0 primitive portability probe

The first implementation slice removes LLVM overflow builtins from
FoundationBase's public checked-integer helpers. They check the representable
bounds before evaluating arithmetic, retaining constexpr evaluation, noexcept,
output preservation and operand/output aliasing. No `<limits>` or other new
standard-library facility enters the public header. The
[numeric boundary owner](primitive-types.md#final-boundary-contracts) records
the shared contract and test coverage.

`tests/build_contract/primitive_portability` is an isolated CMake project. It
builds the production type representation checks, checked-integer and byte-order
tests, plus a compiler abstraction test. It does not configure the engine or
export an SDK. The Windows workflow adds a separate native `cl.exe` job using
the MSVC 14.44 candidate, SDK 10.0.26100.0 and dynamic CRT, with MSVC-built Catch2
from the locked recipe. It exercises Ninja Debug/RelWithDebInfo builds and both
configurations in one generated Visual Studio 2022 solution. Candidate compiler,
toolset and SDK identities and CTest logs are uploaded as
`windows-msvc-primitive-probe`.

The probe's host CMake is separately pinned to 3.31.10 in
`config/tool_versions.json` (`windows_msvc_probe.cmake`). The common managed
3.29.6 build cannot select the explicit 14.44 minor version of v143; the newer
generator recognizes it. This leaves the existing platform tool pins unchanged
while the D0 toolchain audit continues.

The candidate uses `/std:c++23preview`, `/permissive-`, `/Zc:preprocessor`,
`/Zc:__cplusplus`, `/W4` and `/WX`. CMake's default mapping of C++23 to
`/std:c++latest` would also admit later draft features, so only this isolated
probe overrides that mapping. Microsoft's
[/std reference](https://learn.microsoft.com/en-us/cpp/build/reference/std-specify-language-standard-version)
describes the C++23-specific preview mode. This is compatibility evidence for
the tested primitives, not full C++23 conformance or an engine toolset pin.

To reproduce on Windows, enter an x64 Visual Studio 2022 developer command
prompt selecting toolset 14.44 and SDK 10.0.26100.0. Install the probe's CMake
and the managed Ninja/Conan pins from `config/tool_versions.json`, export
`third_party/catch2`, and install
the locked `catch2/3.4.0` with
`config/conan/profiles/windows-msvc-probe-x86_64` for host and build. Generate
`CMakeDeps` into one dependency directory for Debug and RelWithDebInfo. Configure
the probe with `-DCMAKE_PREFIX_PATH=<dependency-directory>`, then build and run
CTest with `--config`/`-C` selecting the intended configuration. Use separate
build trees for Ninja and Visual Studio; pass `-A x64`, the selected full
toolset version with `-T`, and `-DCMAKE_SYSTEM_VERSION=10.0.26100.0` for Visual
Studio. The workflow contains the complete commands.

#### D0 Win32 and RHI source build

The Windows source build accepts the x64 MSVC 14.44 toolset and uses the dynamic
CRT, with the debug CRT in Debug. Production targets disable C++ exception
handling and Catch2 test executables enable it. Windows CI uses the
[MSVC source presets](#msvc-source-presets) to test Debug, Development, Profile,
and Release under Ninja and in one Visual Studio solution. This source build
covers the existing Windows module list and produces an SDK for each Visual
Studio configuration.

After building all four flavors, the Windows lane resolves the D3D12 test
executable through the CMake File API, compares it with CTest's command for the
selected build, and launches it on WARP. The resolver uses the exact
configuration name in the Visual Studio solution. Ninja selects Debug,
RelWithDebInfo, or Release in the corresponding flavor's separate build tree.
The installed SDK project check also launches each Ninja flavor with
`ludus project run`.

#### Install and use a Windows SDK from the solution

Build the `ludus_windows_sdk` target and install to a separate prefix for
each configuration. The install checks the prefix before writing files and
rejects an SDK from another flavor. The SDK contains the Windows Foundation,
Input, Platform and Direct3D 12 RHI libraries and the offline DXIL shader
helper. Debug, Development and Profile embed debug information in the static
libraries by default so consumers can link from a relocated prefix.

```powershell
$build = 'out/build/windows-msvc-visual-studio'
foreach ($configuration in @('Debug', 'Development', 'Profile', 'Release')) {
    cmake --build $build --config $configuration --target ludus_windows_sdk
    if ($LASTEXITCODE -ne 0) { throw "SDK build failed for $configuration" }
    cmake --install $build --config $configuration --prefix "out/install/windows-msvc/$configuration"
    if ($LASTEXITCODE -ne 0) { throw "SDK install failed for $configuration" }
}
```

In an external CMake project, point `CMAKE_PREFIX_PATH` at the selected SDK
prefix and use `find_package(Ludus CONFIG REQUIRED COMPONENTS Platform GraphicsRhi)`.
Select the SDK's configuration with `CMAKE_BUILD_TYPE` for Ninja or
`CMAKE_CONFIGURATION_TYPES` for Visual Studio. Development and Profile also
accept `RelWithDebInfo` as the consumer configuration. Use the matching x64
MSVC toolset and dynamic CRT, with the debug CRT for Debug. The Windows CI
consumer relocates each prefix, builds signed DXIL with the installed helper
and draws a frame in a Win32 window on WARP. This acceptance uses the
test-enabled build so the WARP selection switch is available. The Windows lane
also runs the smoke test during [project setup and repair](../development/project-sdk-workflow.md#windows-msvc-projects)
against each installed SDK.

For each installed flavor, the Windows lane also checks incremental builds
of the external smoke project with Ninja and MSBuild. A C++ edit must rebuild
the smoke object and relink without regenerating DXIL. An edit to the
transitive Slang include must regenerate the changed fragment DXIL and
embedded header, then rebuild and relink the consumer. The smoke test runs
on WARP before and after each edit, and an unchanged build must leave the
outputs untouched.

Physical-GPU qualification remains pending.

### D3 and D4: complete the portable graphics contract

D3a implements buffers, textures, views, samplers, descriptor heaps, binding
layouts/sets, truthful format/capability queries and raster DXIL reflection.
Establish submission fences and descriptor/resource retirement before general
use. D3b adds vertex/index input, pipelines, depth/stencil/blending, render
attachments/passes and transitions for the declared renderer profiles. Share
conformance fixtures with Vulkan/Metal, reject unsupported descriptions and
record image tolerances and debug-layer results.

D4a adds staged buffer/texture upload/update, asynchronous readback, completion
polling and shutdown/cancellation, including `ShouldPresentToSurface = false`.
Test multiple frames in flight, output preservation on failure and resource
reuse after completion. D4b adds compute DXIL/pipelines, storage bindings,
dispatch, barriers and ordered graph execution. Test compute-to-raster,
raster-to-readback and mixed transfer paths through ordinary public contracts.
Only advertise a required profile after its suite passes; keep unavailable
hooks explicitly `Unsupported`.

### D5: close Windows platform and diagnostics gaps

D5a delivers Win32 key mapping/delivery, focus-loss recovery, system entropy,
filesystem mounts/reads/writes, durable publication and required watch behavior.
Audit the existing Windows async filesystem implementation before replacing
anything. Verify Unicode/spaced paths, permissions, interrupted saves, corrupt
packs, cancellation and bounded failures. Revalidate FoundationBase diagnostics,
memory/alignment/allocation failure, containers, time/threading, logging and
profiling under MSVC; prior Clang evidence remains separately identified.

The Win32 backend delivers physical scan-code transitions to the attached
keyboard sink, including repeats and extended modifier and keypad keys.
Focus loss and close cancel held state. Focus entry samples held keys with an
unambiguous physical mapping for the reducer's suppressed baseline. Keys that
share a virtual key, such as the two Enter keys, resume from physical key
messages. Platform entropy uses the system-preferred
Windows CNG provider. FoundationFilesystem uses pinned Windows handles and the
existing bounded async queue. The [filesystem contract](filesystem.md#f5-persistence-and-cooked-file-hints)
covers Windows atomic replacement, the cooperative lock and parent-flush
reporting. The [MSVC CI matrix](../development/continuous-integration.md)
records runtime evidence separately from the Clang lane.

D5b implements nonblocking GPU frame and physical-pass durations, optional PIX
command-list events, external PIX GPU capture and DRED logging on device removal.
The Windows suite exercises fence-gated timing, raster and compute scopes, and
forced device removal. Follow the [Windows PIX and DRED workflow](graphics-debugging.md#pix-and-dred-on-windows)
to collect a hardware capture and diagnostic artifacts and to verify rendering
with optional tooling absent.

### D6: deliver runtime and developer workflows

- **D6a (runtime):** expand the top-level Windows module closure in dependency
  order, admitting the renderer/graph, content/resources, World/camera, text/UI
  and game host. Audit gameplay/physics, audio, networking and behavior/scripting
  separately; verify portable code and implement necessary OS boundaries for
  each required profile. Use the same cooked authored sample and inputs as other
  platforms; do not invent lights or substitute a fixed demonstration scene.

  The `windows-msvc-runtime` source preset builds the shared World player, core
  Content and Resources, Renderer, text shaping and atlas, localization, UI,
  and standalone static GameHost. The [World example](../examples/world-demo.md#windows-direct3d-12)
  runs the same packed authored room with the same camera and input as the
  other native backends. The Content tests cover UTF-8 names, new-file and
  revision conflicts, bounded reads and readers retained across replacement.
  Static GameHost has a bounded Create/Update/Quiesce/Destroy test.

  The preset also builds the portable gameplay, fluid, network wire and
  audio processing modules. The World sample has no network transport, scripted
  behavior, device audio playback, font overlay or fluid gameplay. Windows
  audio device/worker qualification, Luau admission and authored render-graph
  package DXIL remain open. The scene cooker and `ludus-cook` run on Windows through
  Win32 file operations (`native_files_windows.cpp`). Their golden, saved-level,
  best-effort import and importer suites run in the MSVC Ninja runtime lane. D6c adds dynamic
  GameHost loading; supervisor transport is tracked under D6c and D6d. The Windows
  Ninja CI test uses WARP. D6a physical-GPU exit evidence remains pending.

- **D6b (SDK/IDEs):** install/export the SDK and shader helpers, then build an
  external project in VS Code/Ninja and a generated Visual Studio/MSBuild
  solution. Exercise selectable presets, code navigation, diagnostics,
  breakpoint/step debugging, launch, test, install and configuration switching.
  Cover fresh clones, missing presets, moved tools/SDKs and repeated explicit
  repair; preserve custom settings and keep project loading read-only.

  The `windows-msvc-runtime-sdk` preset installs the D6a runtime closure as a
  relocatable Development SDK. It bundles FreeType and HarfBuzz and the renderer
  shader recipes; the [project guide](../development/project-sdk-workflow.md#windows-runtime-sdk)
  gives the install steps. The Windows workflow's Runtime SDK lane moves the
  prefix and builds an external consumer with Ninja and MSBuild. The consumer
  compiles a built-in recipe to DXIL, prepares the renderer and a mesh on WARP
  and loads Text. A CLI project linking the runtime modules is then repaired and
  run with both generators.

  Template version 7 projects make the game the Visual Studio startup project,
  carry a portable VS Code `cppvsdbg` launch configuration and install the game
  with its Agility runtime. Repair routes VS Code's C/C++ navigation through CMake
  Tools unless the user chose another provider. The MSBuild lane exercises the
  [IDE journeys](../development/project-sdk-workflow.md#vs-code-and-visual-studio-on-windows)
  on the relocated Debug and Development SDKs with both generators. It covers
  the File API code model, the solution's startup project and debugger directory,
  `cdb` source breakpoints, step out/over and locals, MSVC diagnostic locations,
  install, launch and configuration switching. The D0 setup journeys still cover
  fresh clones, missing and stale presets, moved SDKs and tools, repeated repair
  and custom settings.

  Debug, Profile and Release runtime SDKs remain open, as do interactive IDE
  sessions on a developer machine. The runtime SDK now includes shader file
  delivery (`Ludus::ShaderDevelopment`, D6c). It omits the POSIX-only development
  diagnostic session. It now includes the scene cooker (`SceneCook`), whose
  Python-number emulation uses the portable FoundationBase `Int128` and whose
  file operations have a Win32 implementation.
- **D6c (authoring):** port the shader worker's process/IPC/deployment and
  Slang/DXC dependencies, file watching, game DLL loading/reload, process-tree
  cleanup and matching symbol validation. Qualify script compilation/runtime,
  supported reload and exposed debugging features. From embedded shader/script
  editors and external editors, test successful edits, syntax/interface errors,
  include changes, replacement-on-save, concurrent edits, worker timeout/crash,
  cancellation and stale responses. Share diagnostics and publication paths;
  failed replacements preserve accepted state and the last drawable viewport.

  The first slice ports the shader worker. `ludus-shader-worker` serves a private
  local named pipe on Windows. Only the starting user may connect, remote clients
  are refused, and an occupied name is rejected. Its client polls one overlapped
  operation at a time. `Target::Dxil` compiles through the pinned DXC, as the offline
  DXIL build does, and rejects unsigned containers. The build verifies DXC against
  its pin, deploys it and Slang beside the worker, and adds their hashes to the
  worker identity. `--stop-with-parent` waits on the launching process, so a killed
  owner cannot leave a compile running. The
  [Windows worker guide](../development/render-graph-authoring.md#windows-worker)
  covers setup and limits. In the MSVC Ninja runtime lane,
  `ludus_shader_compiler_tests` covers DXIL compilation, include edits, and syntax
  and missing-entry diagnostics. `ludus_shader_worker_protocol` adds endpoint
  rejection, client cancellation and stale identities, malformed frames, duplicate
  endpoints, stop during a compile, owner exit and worker exit.

  The second slice loads gameplay DLLs. GameHost opens each generation with
  `LoadLibraryExW`, restricted to the module's directory and the system
  directories, and the entry is the DLL's only export. `HostSession` reloads, rejects
  and retires generations on Windows, and closing the last reference unmaps a
  generation and releases its file. `play_windows.py` accepts a DLL only with the
  PDB whose GUID and age its CodeView record names. The
  [live-editing guide](../development/project-live-reload.md#windows-dlls-and-pdbs)
  covers the rules and limits. The MSVC Ninja lane runs the loader, reload,
  protocol and timing suites. It also runs `ludus_game_host_windows_symbols` on the
  linked fixture PDBs.

  The third slice adds the supervisor connection. A Windows host speaks the play
  protocol over an inherited loopback stream socket, which is what Python's
  `socketpair()` returns there. The session protocol suite runs over such a pair, and
  `ludus_game_host_windows_supervisor` drives a real host process through load,
  reload, rejection, Stop, supervisor close and host kill.

  The Luau slice admits Windows x86_64 Behavior builds with MSVC 19.44, the D0
  toolset (`config/behavior_profiles.json`). The paired `luau-compile` and
  `luau-analyze` host tools build with `cl`. The MSVC runtime lane cooks the
  provider fixtures and runs the production-provider, safety, allocator-contract,
  acceptance, cooker, profile and evidence suites. The
  [S6 audit](behavior-s6.md#nonlocal-jump-and-resource-audit) records how MSVC's
  `longjmp` unwinding fits the exception-free jump region.

  The Windows [runtime SDK can include Behavior](../development/project-sdk-workflow.md#windows-runtime-sdk).
  Its relocated consumer builds the scripted sample with the installed cooker
  and paired Luau tools. The Windows lane exercises the static player and
  drives real breakpoints, stepping, stale stop rejection and resume through a
  GameHost process over the inherited socket. It also rejects a broken script
  build, then reloads an edited DLL and checks that the new script preserves
  existing state. Both DLLs are checked against their matching PDBs.
  The [relocated SDK job](https://github.com/The-Ludus-Project/Ludus/actions/runs/42882047481/job/130060872642)
  passed this journey at `72e97c7e`. D6d owns editor live-play handle inheritance, process jobs and generation leases.

  The tools-only worker install (`LUDUS_SHADER_WORKER_ONLY`) now runs on Windows. The Ninja lane
  installs it and checks it with `tools/shader-worker/verify_install.py`, which
  includes a signed DXIL compile through the installed worker. Runtime render-graph
  packages can now carry DXIL stages (`ShaderTarget::Dxil`), and Renderer passes
  their bytes to the Direct3D 12 shader description. Graph manifests may list the
  `dxil` profile: stages compile through the pinned DXC with `--dxc-path`, and
  `ludus_render_graph_dxil_tests` builds and cooks rg2 fixtures for it in the
  Windows lane. Renderer now prepares render graphs on Direct3D 12; the same test
  draws the rg2 `surface` graph on WARP and checks its pixels across instance and
  camera edits. `Ludus::ShaderDevelopment` builds on Windows too: the same test
  reloads an edited DXIL generation through the file watcher, keeping the drawable
  frame across a truncated publication. The portable RG2/RG3 pixel suite and the
  RG4 pool suite now run in that executable too, on fixtures cooked for `dxil`
  alone. On Direct3D 12 this covers cooked draws, offscreen color and depth exports
  read through depth views, bound uniforms, LUSL callbacks and composite stages,
  masked coverage, runtime activation and independent entry points. The
  default-graph suite (`render_graph_default_render_tests.cpp`, with its
  atmosphere cases in `render_graph_atmosphere_render_tests.cpp`) runs there as
  well: the clustered deferred default graph against its clustered-forward
  control with and without the depth prepass, the forward-lit template, bilinear
  upscaling, deferred mesh area lights and directional/mesh-light shadows. Its
  deferred lighting resolve reads the mesh-light words and LTC table as structured
  SRVs from the fragment stage, which the Direct3D 12 layout now admits for
  `StorageRead` (writes stay in compute); the DXIL profile in `compile_raster.py`
  and `ludus_compile_shader` accept the same fragment storage reads. The default
  graph's manifest lists `dxil` on Windows, so the installed template cooks for
  Direct3D 12. MetalFX cases skip through the capability query. The first
  Windows run of these fixtures reached the 260-character path limit in the
  clustered `ZPrepass` cook, and again when the 35-character
  `DeferredSurfaceChartGBufferFragment` program joined it. The graph build now
  names each stage directory by its job index and target (`12-dxil`), so program
  IDs no longer lengthen staged paths, and reports a path at that limit with the repair
  ([authoring guide](../development/render-graph-authoring.md#windows-worker)).
  DXIL validation accepts layout entries a stage does not read, while every
  resource the stage reads must match its layout entry. Texture uploads may
  return `Pending`; the upscaling tests create the texture before copying
  its handle into the readiness poll.
  The follow-up fixes for MSVC warnings, unread DXIL binding slots and pending
  texture uploads passed the default-graph suite on WARP at `889c5df2`
  ([PR #1122](https://github.com/The-Ludus-Project/Ludus/pull/1122),
  [Windows run 42864978110](https://github.com/The-Ludus-Project/Ludus/actions/runs/42864978110)).
  The `ludus_shader_reload_gpu` journey compiles signed DXIL through the Windows
  worker and publishes it to the running Direct3D 12 renderer. A syntax error
  leaves the published generation intact. A valid edit changes the presented
  pixels, and a truncated replacement preserves the last drawable frame.
  The [MSVC Ninja runtime step](https://github.com/The-Ludus-Project/Ludus/actions/runs/42882047481/job/130060872339)
  passed all 36 tests at `72e97c7e`, including this journey and the default
  render graph suite on WARP.
- **D6d (editor):** port Qt host integration and hosted-window transport plus
  D3D12 native interop/shared presentation with explicit handle ownership,
  adapter identity, producer/consumer synchronization and teardown fencing.
  Validate DPI/display changes, focus, dialogs, paths and process cleanup.
  The viewport must render the selected project's current World/camera and
  respond to navigation, authored edits and resize. Test pending, failure and
  successful publication while retaining the last drawable view until Ready.
  CPU readback is diagnostic evidence, not interactive GPU presentation
  acceptance; optional path tracing cannot be required for raster navigation.

  The authoring viewport uses Qt Quick's Direct3D 12 device and direct queue on
  the GUI thread. RHI checks queue provenance, retains the native context, and
  transitions each leased RGBA8 output for fragment sampling on that queue.
  After Qt submits, a queue fence retires the read lease and its transition
  commands. The editor can keep a drawable generation during a pending or
  failed graph replacement. The Windows viewport regression exercises World
  extraction, navigation, edits, resize and graph publication through Qt.
  See [Windows editor setup](../development/editor-workspace.md#windows-authoring-viewport)
  for the build and test commands.

  The editor builds RT1 GPU compute kernels for DXIL. The raw linear AOV tests
  compare GPU captures with the CPU oracle independently of raster authoring,
  hosted Play and the optional native query path.

  Hosted Play uses an owner-only local named pipe with a session token and
  authenticated peer process. The game exports committed RGBA8 resources, and
  the editor duplicates their NT handles before acknowledging the generation.
  The producer selects the editor's adapter LUID. A three-image ring transfers
  ownership only after the writing or sampling queue's local fence completes.
  Shared textures start and decay to COMMON, and no frame crosses through CPU
  memory. The Windows adapter owns game and build processes in kill-on-close
  jobs, assigns each suspended process before it runs, and confirms cleanup
  from the job's active process count. Inherited lease guards keep generations
  available until their last owner exits.

  The Windows workflow's on-demand editor lane passed at `93a6053da` with
  MSVC 14.44, Qt 6.8.3 and WARP on Windows Server 2022
  ([run 42921153750](https://github.com/The-Ludus-Project/Ludus/actions/runs/42921153750)).
  Its seven CTests cover the Win32 channel, Direct3D 12 RHI, staged GameHost
  supervision, World authoring and graph publication, 1.5-scale authoring,
  startup-sound lifecycle and hosted World Play. The Play journey exercises
  physical-key forwarding, resize, Stop and crash recovery. Eight Python
  regressions cover both adapters, job/descendant cleanup, supervisor death,
  inherited guards, Agility publication and tuning saves. Physical GPU,
  mixed-monitor DPI and native file dialogs still need desktop evidence for D7.

### D7: qualify the Windows profiles

The [Windows batch lane](../development/continuous-integration.md#windows-direct3d-12-lane)
checks the selected candidate with MSVC/Ninja on WARP. The source runtime suite
covers the playable World, RHI lifecycle and recovery, renderer pixels, content
and cooking, gameplay and fluid, text, localization, UI, offline audio, bounded
network formats, the shader worker, GameHost DLL supervision and Luau.
The batch also exercises the installed worker, the Visual Studio source
solution and relocated runtime SDK consumers with Ninja and MSBuild. The
editor has required ordinary and MSVC AddressSanitizer batch lanes. Each runs
the four core editor shards, both
graph-authoring shards, code/content/layout/geometry suites, the native
Direct3D 12 viewport at normal and fractional DPI, and hosted Play. Every
declared CTest case must run and pass. The
[SDK flavor mapping](../development/project-sdk-workflow.md#windows-runtime-sdk)
defines the configurations and dependencies for each installed consumer.

The `windows-msvc-asan` configure, build and test presets enable MSVC's
AddressSanitizer on the Foundation, Win32, RHI and source runtime closure. The Windows batch lane
requires a clean control process and a fatal heap-buffer-overflow finding from
the instrumented control. It also tests output limits, timeouts and descendant
cleanup through Windows Job objects. MSVC's UBSan and TSan requests produce a
configuration error. The admitted ASan scope keeps the engine's exception policy
and uses embedded debug information with incremental linking and `/RTC`
disabled. Catch2's uninstrumented STL boundary shares disabled container
annotations with its instrumented callers.

#### Hosted evidence

Candidate `f0366e3473fcf1d93a031d5425a629b8ae747964` passed the complete
MSVC/Ninja runtime, MSBuild source/SDK/IDE journeys, Clang/WARP and all four
relocated runtime SDK flavor jobs in
[Windows run 42907754849](https://github.com/The-Ludus-Project/Ludus/actions/runs/42907754849).
Candidate `67545696` additionally passed the MSVC AddressSanitizer job in
[run 42912155947](https://github.com/The-Ludus-Project/Ludus/actions/runs/42912155947).
The combined D6d/D7 candidate requires its own complete run before these
observations can establish a shared profile result.

The expanded candidate `a37618b6c976079308c692c53d2dd5b9900fde7a` passed all 64
required runtime CTests on WARP in
[Windows run 42934446164](https://github.com/The-Ludus-Project/Ludus/actions/runs/42934446164).
The runtime artifact records Windows Server 2022 Datacenter `10.0.20348.5773`,
MSVC `19.44.35229.0`, Windows SDK `10.0.26100.0` and CMake `3.31.10`.
The same run passed the installed shader worker, Clang/WARP, MSBuild source
and SDK journeys, all four relocated runtime SDK flavor jobs, and all 76
source runtime AddressSanitizer CTests, including the fatal control. Both
editor lanes passed native channel ownership, World authoring at normal and
fractional DPI, startup sound and hosted Play. The full editor suites still
had failures and timeouts; this run does not qualify the broader editor.

Candidate `536669c4f6015de0074866317d16ff9699cbaed5` repeated the runtime,
installed worker, generator and four SDK flavor passes, including runtime
AddressSanitizer, in
[Windows run 42942190460](https://github.com/The-Ludus-Project/Ludus/actions/runs/42942190460).
Native editor presentation and hosted Play passed again. The ordinary editor
passed 13 of 19 required CTest entries and the instrumented editor passed
14 of 19. Those failures leave the hosted editor gate open.

Both editor lanes at `9d78c1745` passed 16 of 19 entries in
[Windows run 42946350689](https://github.com/The-Ludus-Project/Ludus/actions/runs/42946350689).
The Windows project profile and shared-reader atomic save cases passed. The
remaining failures were in the core editor and graph configuration shards,
including an invalid free reported while a failed test assertion unwound
through a Qt modal callback.

Candidate `004c40468212d5565a93e0fde5752e1fdf467344` passed all eight
runtime and SDK jobs, including runtime AddressSanitizer, and 18 of 19 entries
in each editor lane in
[Windows run 42949222351](https://github.com/The-Ludus-Project/Ludus/actions/runs/42949222351).
The remaining core shard failed three fixture cases: launching an external
editor, moving a watched graph package, and running the native hosted-frame
journey with the GPU viewport disabled. The dedicated native Play journey
passed in both lanes, and the instrumented run reported no sanitizer finding.

After those fixture fixes and the merge with develop, both editor suites
at `a731df54a` passed all 19 entries in
[Windows run 42953291760](https://github.com/The-Ludus-Project/Ludus/actions/runs/42953291760).
The instrumented suite reported no sanitizer finding. The jobs' separate
RHI preflight failed to compile two fixtures after the borrowed-view API
change. The repair at `bec7c3a72` passed Clang/WARP and both complete
editor jobs, including their ownership preflights, in the
[replacement matrix](https://github.com/The-Ludus-Project/Ludus/actions/runs/42954832638).
That candidate also passed 65 source runtime CTests, 77 runtime
AddressSanitizer CTests, MSBuild, and the Debug and Profile relocated SDKs.
The Release SDK job stopped at the Agility package download. The Development
SDK built the relocated scripted game but stopped on a stale configuration
name in its test driver. The driver correction is included in
[Windows run 42957077450](https://github.com/The-Ludus-Project/Ludus/actions/runs/42957077450).

Candidate `2aece68e0a64d6d3d1578f9b639b4ab6064d6e3f` passed all ten hosted
jobs in [Windows run 43108245034](https://github.com/The-Ludus-Project/Ludus/actions/runs/43108245034).
The run recorded 65 source runtime CTests, 77 runtime AddressSanitizer CTests,
and 19 CTests in each editor lane, including hosted Play. Both editor ownership
preflights passed, along with Clang/WARP, MSBuild, the installed shader worker
and all four relocated SDK flavors. The runtime artifact records Windows Server
2022 Datacenter `10.0.20348.5773`, MSVC `19.44.35229.0`, Windows SDK
`10.0.26100.0` and CMake `3.31.10`.

#### Candidate hardware requirements

The baseline raster profile requires an x64 Direct3D 12 device at feature level
11_0 or higher, shader model 6.0, and successful admission of the portable raster,
compute, indirect and ordered-graph capabilities. Format and resource limits
come from the device's reported RHI profile. The editor additionally requires
the D6d shared-device and cross-process presentation contracts on the selected
adapter. A model name alone cannot establish those driver capabilities.

The runtime loader floor is Windows 10 version 1909 with revision 1350 or later,
or Windows 10 2004/20H2 with revision 789 or later, or a later Windows release.
Qt 6.8's x64 Windows floor is version 1809, so Agility supplies the stricter
loader requirement. These dependency floors guide the hardware test matrix.
The currently exercised Windows host is the hosted Windows Server 2022 WARP
lane. Physical adapter models and a minimum supported desktop OS need accepted
device results before the support matrix can be published.
See [Microsoft's Agility setup](https://devblogs.microsoft.com/directx/gettingstarted-dx12agility/)
and [Qt 6.8 supported platforms](https://doc.qt.io/qt-6.8/supported-platforms.html).

#### Physical runtime evidence

Run the same source runtime suite in an interactive x64 Windows session on
each adapter under consideration. Start in a clean checkout of the candidate
with the pinned x64 MSVC and SDK. Prepare the
[runtime dependencies](../examples/world-demo.md#windows-direct3d-12) and shader tools, then run:

```powershell
python scripts/script-provider bootstrap
python scripts/script-provider cook
Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, PNPDeviceID
$candidate = git rev-parse HEAD
$adapter = Read-Host 'Exact name of the physical adapter'
$driver = Read-Host 'DriverVersion for that adapter'
python tests/build_contract/windows_qualification.py --candidate $candidate `
  --adapter hardware --adapter-name "$adapter" --driver "$driver" `
  --output out/windows-qualification/runtime-hardware
```

Use a fresh output directory for each run. The script disables software fallback
in the test runtime, verifies that the packed World actually presented on the
named adapter, and matches that name and driver to a single PCI device in the
Windows inventory. Select the intended high-performance GPU in Windows before
running on a multi-GPU host. Archive `runtime.json`, `inventory.json` and
`ctest.xml` with the candidate's batch run. The runtime suite covers restarts,
minimize/restore, resize, injected device removal and recreation, resource
exhaustion and timing query behavior.

The same runner accepts `--performance` on a named physical adapter. It reuses
the existing World simulation/presentation and ordered-graph workloads, retaining
warmups, repeated CPU/GPU measurements, traces, exact adapter identity and
logical/API allocation peaks under `performance/`. The ordinary WARP suite
runs the ordered-graph image oracle once as
`ludus_rhi_windows_profile_smoke`.

Direct3D 12 API allocation telemetry includes adapter-specific padding for committed
buffers and textures, private depth, retained texture uploads and deferred resource
retirement. It excludes facade/surface resources, descriptor heaps and transfer
rings. Physical residency and allocator-block bytes remain unavailable. The Windows
diagnostics suite checks padding, depth, upload completion and retained backing.
Native shader and pipeline creation is currently synchronous, and pass timing
reports GPU durations without CPU-clock calibration. The asynchronous native
preparation fixtures apply to Metal and Vulkan; editor graph preparation uses its
own worker and publication path.

After calibrating limits on the intended device and workload, add
`--performance-limits <limits.json>`. This JSON file has integer `schema` 1
and a `scenarios` object with an entry for every measured scenario. Each entry
maps exact metric names from `performance/report.json` to positive finite
upper bounds in the metric's recorded units. The checker applies each bound
to the largest measured repetition. Every ordered-graph GPU workload requires
a `gpu_duration_p95_ns` and `peak_api_bytes_maximum` limit, and all samples
must expose API allocation accounting. Missing metrics, unavailable accounting
and exceeded limits fail the run. `runtime.json` distinguishes collected
performance reports from passed limits.

#### Interactive desktop and IDE evidence

Use the same checkout and adapter as the physical runtime run. Follow the
[Windows editor setup](../development/editor-workspace.md#windows-authoring-viewport)
and open the authored World project on the Windows desktop with normal GPU
selection. Record the display layout and scale factors, IDE versions, project
profile and whether the session is local or remote.

- Open the World, move its camera, edit a visible object and resize the
  viewport. Exercise a pending and a rejected graph replacement, checking
  that the last drawable view remains until an accepted replacement presents.
- Move the editor between displays at different scales, and resize it on
  each. Open and cancel a native file dialog, then select a project in the
  dialog. Verify that input focus returns to the editor after each dialog.
- Start hosted Play, send input after focusing the game, resize the hosted
  view and switch focus back to authoring. Exercise Stop and a game-process
  crash. Check that authoring resumes and the owned process tree exits.
- Follow the [Windows IDE journeys](../development/project-sdk-workflow.md#vs-code-and-visual-studio-on-windows)
  in Visual Studio and VS Code. Launch the Debug game from each IDE and
  attach to a running GameHost. Verify a source breakpoint, stepping, locals
  and the call stack with the matching executable and module PDBs. Record the
  loaded symbol paths and the source locations.

Record the outcome and any failure for each step alongside the runtime
artifacts. Automated WARP and debugger-engine tests cover related regression
paths; the desktop record establishes which interactive checks passed.

#### Qualification record

D7 remains open. WARP is the software regression lane. The acceptance record
must name the exact Windows edition, build and update revision, adapter model,
PCI device and driver for each hardware result, along with the toolchain,
profile and immutable candidate. Agree on the physical adapter classes and
minimum supported Windows release before accepting a support matrix. Use the
same candidate for every required row and link each result and implementation
PR from the subsystem table.

| Evidence still required | Owning boundary | What to record |
| --- | --- | --- |
| Hosted matrix on the final qualification candidate | Windows CI, runtime SDK and editor | Repeat the [passing hosted matrix](#hosted-evidence) on the commit used for physical qualification |
| Physical runtime and minimum OS | Win32, Direct3D 12, World and SDK | Successful run per declared adapter/driver and minimum OS, with exact runtime and dependency versions |
| Desktop authoring and hosted Play | D6d editor and GameHost | Selected World and camera, edit/resize and pending/failure recovery, DPI/display transitions, focus, dialogs, cross-process frame delivery and cleanup |
| Resource and performance budgets | Renderer and runtime | Repeatable workload, declared frame time and memory limits, measured CPU/GPU time and allocation peaks per device |
| External GPU capture | D5b graphics debugging | [Standalone packed World demo replay](graphics-debugging.md#pix-and-dred-on-windows) with rendered output, queue and pass names on the same hardware candidate |
| IDE debugger and symbols | Windows project setup and GameHost | Visual Studio and VS Code launch/attach, breakpoint and stack resolution, matching PDBs |
| Sanitizers | Build, runtime and editor tooling | MSVC AddressSanitizer runs Foundation, Win32, RHI, Renderer, content, text, worker, GameHost and Behavior tests with a fatal heap-overflow control, plus the complete Windows editor suite in its own job. Retain its logs alongside the candidate's results. |

Record unsupported features separately from required profiles. The offline
audio and wire-format suites cover those scoped modules. Native audio device
work and full transport/reconnect journeys need evidence before a profile
promises them. Installed Behavior is exercised in the optional Development SDK
journey, alongside the baseline runtime SDK coverage.
Only the [batch and promotion process](../development/continuous-integration.md#integrate-changes-and-promote-a-validated-batch)
advances `main`.

### D8: distribute the qualified profiles

D8 produces Release SDK/game/editor packages as scoped, with redistributable
runtime/Qt dependencies, manifests, assets, shader artifacts, licenses and
matching symbols. Validate clean-machine installation and launch, update/data
preservation, uninstall and failure diagnostics; validate signing for the
chosen distribution channel. Ship canonical Markdown and checked HTML together
for offline use through the existing documentation packaging workflow.

D8 tooling now provides explicit portable Release SDK/game/staged-Editor ZIPs,
loader/dependency/license validation, final-image/PDB identity matching, offline
documentation, an MSVC Release install helper and candidate-only CI. The
[Windows distribution guide](../development/game-packaging-publishing.md#windows-portable-release-distributions-d8)
owns commands and limitations. D7 hardware qualification, a complete D6d Editor
payload, clean-machine launch/upgrade/uninstall and public signing acceptance
remain separate gates.

### Optional feature parity

Track DXR/ray queries, wider native interop and Windows spatial-upscaling
providers as separately scoped extensions with their own capability, shader,
lifetime and physical-device suites. Editor presentation interop is required
by D6d; optional interop extensions cannot substitute for it. An extension is
mandatory when an admitted renderer/project profile promises it. Keep unsupported
features explicit and do not call the baseline port full feature parity while
these rows remain pending.

The [traversal capabilities](renderer-systems.md#traversal-capability-and-backend-boundary)
have separate acceptance criteria.

- **Compute traversal.** [#3242](https://github.com/The-Ludus-Project/Ludus/issues/3242)
  admits `ComputeBvh` and `TriangleLoop` on the `dxil` profile. Ordered passes
  read World triangles, BVH nodes, materials, visibility and depth and share
  persistent structured buffers. The WARP runtime lane checks the nested-blocks
  room. The Reference lane runs the hybrid shadow fixtures and compares raw
  RT1 captures to the CPU oracle. Its production cases reuse a device and
  pipelines while starting a fresh capture for each test. Run this lane with
  `gh workflow run windows-direct3d12.yml --ref <branch> -f reference_only=true`.
  Track physical-adapter qualification
  separately in [#4730](https://github.com/The-Ludus-Project/Ludus/issues/4730).
- **Inline ray queries.** [#3243](https://github.com/The-Ludus-Project/Ludus/issues/3243)
  builds on compute traversal and requires a physical DXR tier 1.1 adapter.
  The shader controls traversal without a dedicated ray pipeline.
- **Dedicated ray pipelines.** [#3250](https://github.com/The-Ludus-Project/Ludus/issues/3250)
  and [#3251](https://github.com/The-Ludus-Project/Ludus/issues/3251) cover
  the same optional Windows capability. Both proposals reuse the acceleration
  structures from the inline-query work and add a DXR state object and shader
  tables. Revisit this path when a Windows project requires dedicated stages
  or a shipped template shows a measured advantage over inline queries at
  matched output. Qualify it separately on physical hardware.

## Subsystem coverage

| Subsystem / required profile | Owner | Status | Blocker / next action | PR | Evidence / commit |
| --- | --- | --- | --- | --- | --- |
| FoundationBase / target ABI | threading T3; D0 pending | verified (Clang only) | Revalidate with MSVC in D0 | threading T3 | [threading evidence](../development/threading-evidence.md#platform-completion-t3) |
| Toolchain / build configuration (Clang) | D1, D2 | verified (WARP) | Retain historical scope; MSVC migration tracked separately | PR #573; PR #586 | Windows lane, PR #573 (`7167c8a2`) |
| MSVC / Ninja / MSBuild / configuration mapping | D0, D6b, D7 | hosted source and four relocated SDK flavors passed | Repeat on the qualification candidate; interactive IDE checks | [PR #1136](https://github.com/The-Ludus-Project/Ludus/pull/1136) | `536669c4f`, [Windows matrix](https://github.com/The-Ludus-Project/Ludus/actions/runs/42942190460) |
| Memory / containers / diagnostics | D5a | MSVC suites enabled | Verify allocation, alignment and terminal diagnostic behavior across configurations | [PR #999](https://github.com/The-Ludus-Project/Ludus/pull/999) | [Windows matrix](https://github.com/The-Ludus-Project/Ludus/pull/999/checks) |
| Time / threading | threading T3; D5a | Clang verified, MSVC suites enabled | Revalidate startup, allocation and profiling paths under MSVC | [PR #999](https://github.com/The-Ludus-Project/Ludus/pull/999) | [Clang threading evidence](../development/threading-evidence.md#platform-completion-t3), [Windows matrix](https://github.com/The-Ludus-Project/Ludus/pull/999/checks) |
| Logging / profiling | D5a | MSVC suites enabled | Validate log allocation failure, recorder and export tests | [PR #999](https://github.com/The-Ludus-Project/Ludus/pull/999) | [Windows matrix](https://github.com/The-Ludus-Project/Ludus/pull/999/checks) |
| Filesystem / persistence / watches | D5a | Windows implementation and tests | Validate retained native revisions, process interruption and bounded watcher behavior | [PR #999](https://github.com/The-Ludus-Project/Ludus/pull/999) | [Windows matrix](https://github.com/The-Ludus-Project/Ludus/pull/999/checks) |
| Platform / host (Win32 windows) | D1; D0 pending | verified (Clang/WARP) | Revalidate in D0; hosted channel in D6d | PR #573 | Windows lane, PR #573 (`7167c8a2`) |
| Input / system entropy | D5a | Win32 implementation and tests | Validate key delivery, focus recovery and the system entropy adapter | [PR #999](https://github.com/The-Ludus-Project/Ludus/pull/999) | [Windows matrix](https://github.com/The-Ludus-Project/Ludus/pull/999/checks) |
| RHI / graphics (clear/present) | D1; D0 pending | verified (Clang/WARP) | MSVC and hardware-adapter evidence in D0 | PR #573 | Windows lane, PR #573 (`7167c8a2`) |
| RHI / graphics (DXIL/fullscreen) | D2; D0 pending | verified (Clang/WARP) | MSVC and hardware-adapter evidence in D0 | PR #586 | [Windows lane](https://github.com/The-Ludus-Project/Ludus/actions/runs/40102938249) |
| RHI / raster resources and bindings | D3a | verified (Clang/WARP) | Production MSVC baseline and hardware evidence still pending | PR #617 | `172002e4`, [Windows lane](https://github.com/The-Ludus-Project/Ludus/actions/runs/40359506345) |
| RHI / raster rendering | D3b | verified (Clang/WARP) | Production MSVC and physical-GPU evidence pending | PR #620 | `c239b3d9`, [Windows lane](https://github.com/The-Ludus-Project/Ludus/actions/runs/40369593745) |
| RHI / transfers and lifetime | D4a | verified (Clang/WARP) | Production MSVC baseline and physical-GPU evidence still pending | PR #622 | `5b56bea2`, [Windows lane](https://github.com/The-Ludus-Project/Ludus/actions/runs/40375496878) |
| RHI / compute and ordered mixed graph | D4b | verified (Clang/MSVC WARP) | D7 physical-GPU qualification | PR #992 | `9858bdb4`, [Windows CI](https://github.com/The-Ludus-Project/Ludus/actions/runs/41951508494) |
| GPU timing / PIX / DRED | frame/pass duration, external GPU capture, DRED logs | implemented | D5b | PIX replay and physical adapter evidence pending | Windows RHI `[d5b]` and `[ordered-compute]` conformance |
| Renderer / graph | D6a, D6c | World raster preset; DXIL graph packages; RG2/RG3, RG4 pool and default-graph pixel suites on WARP | Physical GPU qualification in D7 | pending | Packed World and renderer pixel tests; `ludus_render_graph_dxil_tests` in the MSVC Ninja lane |
| Text / localization / UI | D6a | Source targets in runtime preset | Validate MSVC shaping, atlas, localization and UI tests | pending | Windows runtime CI targets |
| Content / resources | D6a | Packed room loader, Content saves, scene cooker and `ludus-cook` | Run the cooker suites on a physical Windows host | pending | Packed/loose replay and bounded publication tests; cooker goldens and saved-level suites in the MSVC Ninja lane |
| Runtime / game host | D6a, D6c, D6d | Static host, DLL load and reload, PDB checks, socket supervision and editor hosted Play | Lifecycle qualification in D7 | [PR #1021](https://github.com/The-Ludus-Project/Ludus/pull/1021), PR #1135 | MSVC Ninja lifecycle suites and [Windows editor acceptance](https://github.com/The-Ludus-Project/Ludus/actions/runs/42926682167) |
| Behavior / scripting | D6c | MSVC 19.44 x86_64 provider, relocated SDK, player and debugger verified | Embedded authoring with D6d | [PR #1031](https://github.com/The-Ludus-Project/Ludus/pull/1031) | `ludus_behavior_*` suites in the MSVC Ninja lane |
| Gameplay / physics | unassigned | unreviewed | D6a required-profile audit | pending | none |
| Audio | unassigned | unreviewed | D6a playback/device/failure evidence for required profiles | pending | none |
| Networking | unassigned | unreviewed | D6a transport/reconnect evidence for required profiles | pending | none |
| SDK / project setup / VS Code / Visual Studio | D0, D6b, D7 | Four runtime SDK flavor checks configured; IDE journeys in CI | Same-candidate SDK matrix results and interactive IDE sessions | [PR #1016](https://github.com/The-Ludus-Project/Ludus/pull/1016) | `29ea91b6`, [Windows lanes](https://github.com/The-Ludus-Project/Ludus/actions/runs/42164873456) |
| Embedded/external shader/script authoring | D6c | Named-pipe DXIL worker and producer-to-renderer reload verified | Embedded editors with D6d | [PR #1018](https://github.com/The-Ludus-Project/Ludus/pull/1018) | `ludus_shader_compiler_tests`, `ludus_shader_worker_protocol` in the MSVC Ninja lane |
| Editor / hosted viewport | D6d, D7 | native Direct3D 12 authoring and hosted Play passed on WARP | Complete both broad editor lanes and record physical desktop evidence | [PR #1135](https://github.com/The-Ludus-Project/Ludus/pull/1135), [PR #1136](https://github.com/The-Ludus-Project/Ludus/pull/1136) | `9d78c1745`, [Windows editor run](https://github.com/The-Ludus-Project/Ludus/actions/runs/42946350689) |
| Compute ray traversal / RT1 | [#3242](https://github.com/The-Ludus-Project/Ludus/issues/3242) | DXIL compute | Physical qualification in [#4730](https://github.com/The-Ludus-Project/Ludus/issues/4730) | [#4731](https://github.com/The-Ludus-Project/Ludus/pull/4731) | [GPU coverage ledger](../development/gpu-coverage-ledger.md) |
| DXR / interop extensions / upscaling | [optional feature parity](#optional-feature-parity) | pending | Separate profiles and hardware acceptance. | pending | none |
| Qualification / CI / documentation | D7 | Complete hosted matrix passed | Collect the [same-candidate qualification record](#qualification-record) | [PR #1136](https://github.com/The-Ludus-Project/Ludus/pull/1136), [PR #1163](https://github.com/The-Ludus-Project/Ludus/pull/1163) | [Hosted evidence](#hosted-evidence); physical results pending |
| Packaging / distribution | D8 | Portable Release tooling and candidate CI implemented | D7, clean-machine/Editor journeys and public signing acceptance pending | pending | Archive/PDB regressions; Windows Release distribution workflow |

## References

- Microsoft, [Creating a basic Direct3D 12 component](https://learn.microsoft.com/windows/win32/direct3d12/creating-a-basic-direct3d-12-component)
  and [Synchronization and multi-engine](https://learn.microsoft.com/windows/win32/direct3d12/user-mode-heap-synchronization):
  the queue, fence and per-frame command allocator sequence.
- Microsoft, [ID3D12CommandAllocator::Reset](https://learn.microsoft.com/windows/win32/api/d3d12/nf-d3d12-id3d12commandallocator-reset):
  allocators are reset only after their GPU work completes.
- Microsoft, [DXGI flip model](https://learn.microsoft.com/windows/win32/direct3ddxgi/dxgi-flip-model):
  flip-discard swap chains and buffer resize rules.
- Microsoft, [Windows Advanced Rasterization Platform (WARP) guide](https://learn.microsoft.com/windows/win32/direct3darticles/directx-warp):
  the software adapter used on GPU-less hosts.
- Microsoft, [Using a root signature](https://learn.microsoft.com/windows/win32/direct3d12/using-a-root-signature)
  and [Using descriptors directly in the root signature](https://learn.microsoft.com/windows/win32/direct3d12/using-descriptors-directly-in-the-root-signature):
  the single root constant buffer view of the fullscreen pipeline.
- Microsoft and the DirectX Shader Compiler contributors, `DxilContainer.h` and
  `DxilPipelineStateValidation.h` in [DirectXShaderCompiler](https://github.com/microsoft/DirectXShaderCompiler):
  the container, program header and PSV0 layouts read by `dxil_container.cpp`.
- The Slang team, [Supported Compilation Targets](https://docs.shader-slang.org/en/latest/external/slang/docs/user-guide/09-targets.html):
  DXIL generation through DXC.
- Microsoft, [Managing application state](https://learn.microsoft.com/windows/win32/learnwin32/managing-application-state-)
  and [WM_DPICHANGED](https://learn.microsoft.com/windows/win32/hidpi/wm-dpichanged):
  per-window state and DPI-change resizing in the Win32 backend.
- Thanks to Kitware, [Visual Studio generator](https://cmake.org/cmake/help/v3.29/generator/Visual%20Studio%2017%202022.html),
  [CMake build-system model](https://cmake.org/cmake/help/v3.29/manual/cmake.1.html#introduction-to-cmake-buildsystems)
  and [configuration types](https://cmake.org/cmake/help/v3.29/variable/CMAKE_CONFIGURATION_TYPES.html):
  the planned shared CMake graph, generated MSBuild projects and explicit
  multi-configuration acceptance follow these contracts.
