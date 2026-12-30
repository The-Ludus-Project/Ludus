# Graphics debugging architecture and implementation plan

Status: implementation contract, 2026-10-20. Native local-editor P0/P1 recording
and local P2 pass-duration counters are implemented: CPU/GPU/Both controls,
the Record Profiling shortcut (Ctrl+Alt+F9), frame timing and shared pass scopes.
G0 resource names and nested GPU scopes, the G1 capture request owner and the G2
Metal capture adapter are implemented, and P2 hosted recording returns a hosted
game's own pass durations to the editor. G2 is qualified in Xcode on macOS.
P3 remains planned. G3 adds the Linux/Vulkan RenderDoc adapter and a default-graph
replay fixture, with opaque and masked Default/ZPrepass pairs verified in a headless build.
G4 adds editor capture controls for the editor scene viewport, the editor
compositor and a game playing in the World viewport, which captures its own frame
over the hosted-window channel, with a standalone launch of the World as the
fallback, and handoff notes that find a capture finding again after its bundles move.
G6 extends the RenderDoc adapter to [Windows/D3D12](#renderdoc-on-windows-and-direct3d-12),
with Windows replay qualification pending.

Shader and renderer developers should be able to run the selected project in
Ludus, capture the GPU work responsible for its image, and inspect that capture
in an external graphics debugger. Ludus supplies meaningful names, correct
capture boundaries, process selection and reproducible artifacts. External tools
own resource inspection, pixel history, shader stepping and hardware analysis.
The editor also starts and stops CPU, GPU or combined Perfetto recordings so
developers can investigate frame costs without launching a vendor capture tool.

## Existing owners and baseline

The [RHI contract](rhi-gdi.md) owns device, command, resource and completion
lifetime; the [public rendering guide](../development/fullscreen-rendering.md)
records implemented rendering profiles. Native backends are Vulkan on Linux and
Metal on macOS and Direct3D 12 on Windows. Browsers use WebGPU or WebGL 2.
Windows supports external PIX GPU capture with optional Ludus command-list
events. Mobile capture remains a separate platform qualification.

The [reconciled profiling architecture](profiling-final.md) owns CPU traces,
counters and the [GPU timing data contract](profiling-final.md#basic-gpu-timing-for-perfetto).
This design owns external graphics-debugger integration and the editor recording
workflow. GPU annotation must work without CPU trace
recording or timestamp queries; a CPU scope around a draw does not measure GPU
execution time. Existing reference-image capture is a rendering product, not an
external debugger capture.

The [developer tools design](developer-tools.md) owns external process launching
and local tool preferences. The [editor GUI systems contract](editor-gui-systems.md)
owns hosted producer/consumer images and viewport publication. Capture adapters
must preserve those owners rather than introduce another resource registry,
process supervisor or viewport publication transaction.

Graph pass descriptions carry authored diagnostic names, and G0 adds buffer
and texture names and nested GPU scopes ([delivered contract](#delivered-g0-names-and-nested-scopes)).
G1 adds the capture request owner ([delivered contract](#delivered-g1-capture-session-contract)),
and G2 its Metal adapter ([delivered adapter](#delivered-g2-metal-adapter)).
Naming the remaining object kinds and editor capture
controls remain work in this plan. Finding an
installed tool or a single existing Metal label does not establish support.
The RHI already exposes an optional single-sample, nonblocking frame-duration
probe, and viewport Stats already consumes it. Those durations are device-local;
they are exported as Perfetto GPU samples by the native local-editor recording
session. Recording and Stats share the existing sampler owner.

## Decisions and initial scope

- Implement backend-neutral GPU object names and command scopes first. Carry
  authored pass identity through graph compilation and pass merging.
- Deliver Metal capture on macOS and RenderDoc capture on Linux/Vulkan first.
  They share request/status semantics but retain distinct native adapters.
- Separate capture enablement at process startup from a later capture request.
  Missing injection or capture configuration can require restarting the target.
- Keep frame capture, timing traces and GPU crash dumps separate capabilities.
  No universal capture-file format or universal begin/end API is assumed.
- Deliver basic Perfetto GPU duration counters and CPU/GPU/Both editor recording
  independently of vendor-tool installation. Add timed pass scopes and calibrated
  GPU execution lanes incrementally; coarse timing must remain honestly labeled.
- Keep tool installation optional. Opening projects, running doctor and normal
  builds must not install debuggers, elevate privileges or launch viewers.
- Preserve rendering when tooling is unavailable or capture fails. Capture does
  not change the selected backend or enable a different renderer silently.

The first external-debugger release covers a single submitted raster frame, including its uploads
and compute work where supported by the selected backend. Shader source display
is a qualification target; original Slang source stepping, ray-tracing debugging,
multi-frame traces and hosted shared-image replay are separately qualified.

## Responsibility boundaries

| Owner | Responsibility |
| --- | --- |
| GraphicsRhi | Resource names; command/queue scopes; native frame boundaries; private capture hooks tied to the live device session. |
| GraphicsRenderer | Meaningful pass, view, material and shader identities; graph-to-executed-work correspondence. |
| Graphics capture service | Bounded requests, session identity, state transitions, adapter selection and artifact metadata; no draw/resource lifetime ownership. |
| Tooling and editor launch services | Tool discovery, startup environment/injection, target process selection, local preferences and opening a completed artifact. |
| Existing editor/game transport | Versioned capture requests and replies to the rendering process; no native GPU handles crossing IPC. |
| FoundationProfiling | CPU trace recording, transport-neutral measurement records, correlation metadata and Perfetto export; RHI retains native GPU query ownership. |
| Editor profiling controller | Recording mode/target, start/stop coordination, bounded finalization, summaries and Perfetto export; reuses existing tracer and GPU sampler owners. |

Implement the capture service initially as a narrow responsibility beside the
RHI session, with private platform translation units. Do not create a new module
or general diagnostics framework just for dispatch. Expose only the minimal
Ludus-owned request/capability/status vocabulary needed by SDK consumers. Native
handles, RenderDoc/PIX headers, Objective-C objects and loader details remain
private. Confirm dependency direction before implementation; FoundationBase and
FoundationProfiling must not acquire a graphics or tool-installation dependency.

All engine operations use explicit status results and `noexcept` where
applicable. Public declarations require meaningful Doxygen contracts. Use
existing bounded text/views, containers, checked numeric conversions and process
facilities; no STL container, formatting or exception-based convenience layer.

## Shared GPU names and scopes

### Naming and identity

Name devices/queues, command buffers, buffers, images/views, shaders and
pipelines where the backend supports it. Names identify an engine role and a
stable diagnostic ID; native addresses are not persistent identity. Examples
include `World/MainView/Opaque`, `Material/<identity>/BaseColor` and
`Frame/<sequence>/Upload`. Avoid constructing per-draw strings by default.

Reuse existing graph pass-name ownership and bounds. Introduce a single owner
for any additional bounded diagnostic text type, with documented byte encoding,
termination and overflow behavior. Copy borrowed names before their storage can
expire. Reject invalid text at the public boundary; when native display limits
require shortening, retain the distinguishing ID and report shortening outside
the recording hot path. Renaming must not alter resource identity or lifetime.

Renderer identity generation happens at resource creation, graph preparation or
an explicit rename. Recording reuses prepared names, performs no engine heap
allocation and does no file I/O. Measure enabled/disabled overhead on the same
workload; native tool overhead is additional and must not be described as free.

### Delivered G0 names and nested scopes

`ludus/graphics/rhi/gpu_scope.h` owns the annotation text: valid UTF-8, no
embedded zero, at most 127 bytes plus the terminator. `SetDebugName` copies a
buffer, texture, ray geometry or ray scene name into the RHI resource record
and applies it through the Metal `label`, a `VK_EXT_debug_utils` object name,
Direct3D 12 `SetName` or the WebGPU label where supported. A texture's private
depth backing adds `/Depth` to a nonempty name. WebGL 2 and borrowed Vulkan
devices record the name without a native label. Renaming happens between
frames and never changes identity, retention or lifetime. Destroying the
resource discards the name, so a recycled slot starts unnamed.
`GetDebugName` returns the recorded copy.

Name a bottom-level acceleration structure (BLAS) through `RayGeometryHandle`
and a top-level structure (TLAS) through `RaySceneHandle`. A pending build
already accepts a name. Empty text clears it. The owner thread can read names
inside a frame. Devices without ray queries return `Unsupported`.
`UpdateRayGeometry`, `UpdateRayScene` and `CompactRayGeometry` copy the source
name when they publish a new handle. Renaming either handle leaves the other
unchanged. To distinguish versions in a capture, rename the result before
submitting the next frame.

Dynamic diffuse lighting uses `DynamicDiffuse/Geometry` and
`DynamicDiffuse/Scene`. The editor GPU preview and native reference queries
use the same suffixes under `GpuPreview` and `Reference`, respectively.

The renderer names its prepared graph textures `RenderGraph/Resource/<index>`
after the plan resource index, and its viewport targets `Viewport/SceneColor`
and `Viewport/Image`. Native frame command buffers are `Ludus/Frame`, and the
owned Vulkan queue is `Ludus/Queue`.

Cooked graphs carry the compiled manifest program ID with each shader stage.
Built-in renderer shaders carry their recipe name. A raster pipeline defaults
to its fragment program's name, or to the vertex program's when the fragment
is unnamed. Compute pipelines default to the compute program's name. Callers can
supply an explicit `DebugName` for a pipeline. An inline ray query program uses
its shader description's name, and a Metal ray pipeline with linked stages
uses the compute pipeline path. Earlier graph packages remain readable and
supply no authored program label.

The RHI validates the name with `GpuDebugName` rules and returns
`InvalidDescription` before creating native objects or joining an existing
pipeline when the name is invalid. Names stay outside pipeline and shader
sharing keys. A shared native pipeline retains the creating request's label,
including an empty label when that request supplied no name and the shaders
were unnamed. Later requests cannot rename it. Shared shaders keep the label
given at shader creation. A Direct3D 12 root signature keeps the first
non-empty name of a pipeline that uses it.

| Backend | Program and acceleration structure names |
| --- | --- |
| Metal | Render and compute pipeline descriptors, shader functions and linked ray functions. Each BLAS and TLAS carries its own `label`. |
| Vulkan | Pipelines, shader modules and acceleration structures use `VK_EXT_debug_utils`. Each structure and its storage buffer share a name. Builds and queries still work when the extension is disabled or missing. |
| Direct3D 12 | Pipeline states and root signatures through `SetName`. DXIL bytecode has no independent native shader object. Applying `SetName` to BLAS and TLAS buffers requires [#3243](https://github.com/The-Ludus-Project/Ludus/issues/3243). |
| WebGPU | Render and compute pipeline and shader module descriptor labels. |
| WebGL 2 | Rendering continues without native pipeline or shader labels. |

`BeginGpuScope` admits up to eight nested scopes on the owner thread, so a view
region contains its graph and physical-pass regions. A deeper scope returns
CapacityExceeded and rendering continues. Timed physical operations stay with
the outermost scope, so Stats and Perfetto keep the `Viewport/Scene` breakdown.
Inside a merged raster group, each authored logical pass gets an untimed label
within the physical region, which keeps the leading member's name. Culled
passes get neither label nor timing. Submission ends every region still open,
and a later `EndGpuScope` returns InvalidState. A `GpuScope` from an earlier
frame never ends a newer frame's region. A draw failure that faults the session
discards the frame's commands, including their open regions and labels.

To inspect the names, capture a frame with Xcode's Metal debugger. The command
buffer contains the nested viewport, graph and pass groups, and the textures
carry their names. On Linux, capture with RenderDoc. Use the
[RGP recipe](#external-radeon-gpu-profiling) for Radeon user events.

### Scope placement and pairing

Record frame, graph, physical pass, logical pass, upload and dispatch scopes at
the command-recording sites that execute the work. Include queue and frame
identity for correlation. Keep physical pass groups and authored logical pass
names distinguishable after merging; culled passes belong in graph diagnostics,
not as fictitious GPU execution. Backend encoder constraints determine legal
nesting and may require several native regions for one logical operation.

Pair begin/end on the same recording context and owner thread. Do not span
coroutine suspension, command-buffer reset, submission or device shutdown with
an RAII scope. Early failures must unwind the recorded scope stack. Bound nesting
and diagnose mismatches without corrupting commands or changing rendering.

| Backend | Native mapping |
| --- | --- |
| Vulkan | Optional `VK_EXT_debug_utils`; object names, command labels and queue labels through loaded extension entry points. Missing extension support disables annotations only. |
| Metal | Object `label` properties and legal command-buffer/encoder debug groups or signposts. Labels do not extend borrowed resource lifetime. |
| WebGPU | Object labels and encoder/pass debug groups where available through the pinned port. |
| WebGL 2 | Capability-checked annotation facilities or tool-side metadata. Never require a desktop GL extension. |
| D3D12 | Device, direct-queue and frame command-list names. The optional WinPixEventRuntime adds a frame region and the existing named physical pass regions to the frame command list. |

Name/scope capability is independent of debugger presence, capture ability,
timestamps and validation. Annotation enablement must not require recording a
CPU trace. Validation layers and shader validation have separate controls and
their overhead must be recorded in capture metadata.

## Capture request and lifetime contract

Capabilities are queried for a particular process, device session, backend and
tool activity. Distinguish installed tooling, runtime attachment/enablement,
frame capture, explicit-region capture, timing, offscreen workloads and viewer
availability. An installed viewer does not imply a capturable live session.

Each request has a monotonically changing session generation and request ID,
an explicit rendering target, capture kind, bounded destination and frame
selection. The initial policy admits one active capture per process and rejects
competing tools/requests with Busy; do not compose capture layers without a
separately tested combination. Metadata records the native capture scope when a
device-wide capture includes more work than the selected view.

| State | Meaning and permitted next transition |
| --- | --- |
| Idle | No request owns the capture adapter; admit or reject a request. |
| Armed | Validated and waiting for an eligible frame; move to Capturing, Cancelled or Failed. |
| Capturing | Native capture has started; complete recording, or perform adapter cleanup after cancellation/failure. |
| Finalizing | Native stop was issued; verify completion and collect artifacts before releasing request ownership. |
| Complete | Capture artifact and its manifest are usable; opening the viewer is a separate operation. |
| Failed or Cancelled | Terminal outcome with a reason and any explicitly identified partial artifact; never report a previous capture as this request's success. |

Execute native transitions on the thread owning the RHI session. Marshal UI/IPC
requests to that owner rather than calling vendor APIs from arbitrary threads.
Invalidate stale replies/callbacks using session and request identity. Shutdown
must stop or abandon a capture using the adapter's documented cleanup before
releasing the native objects it borrows. The adapter must not stop a capture
owned by an external user/tool session.

An eligible frame has an acquired drawable/offscreen target and reaches the
normal recording/submission path. Hidden, zero-size, skipped or unready frames
do not consume an armed request. Apply a bounded deadline so a permanently
hidden target cannot remain armed indefinitely. Report which frame was actually
captured, separately from the frame displayed when the request was made.

Start before creating/recording the commands to include; stop after their
submission at the adapter's required boundary. Metal requires command buffers
to be created and committed inside the capture interval. Capture-specific
draining, if required by a tool, is explicit and recorded; do not add a normal
per-frame GPU wait or synchronous timestamp readback.

Errors distinguish UnsupportedBackend, ToolUnavailable, RestartRequired,
Busy, InvalidTarget, InvalidDestination, DeadlineExceeded, DeviceLost and
NativeCaptureFailed, with native details in bounded diagnostics. G1 declares
them, with a few more, as `GraphicsCaptureError`. Failed/cancelled
captures preserve the last drawable viewport and do not publish a pending or
failed replacement view.

Write into a fresh request-owned output directory under ignored `out/` by
default. Never overwrite captures or unrelated files. Publish a manifest only
after the adapter's completion condition and artifact verification; a directory
entry alone is insufficient. If the vendor format has no semantic completion
query, document the native stop/file checks used and retain viewer-open acceptance
as a separate qualification gate. Preserve the capture if manifest export fails,
and report that outcome explicitly.

The versioned manifest records engine revision/build profile, tool/runtime
identity, OS/GPU/driver, process role, backend, device session, requested/actual
frame IDs, world/view identity, renderer profile, shader artifact hashes,
validation/debug/optimization settings and relative artifact locations. Copy
only the relevant launch settings; do not serialize credentials or the process
environment wholesale. Packaging and deletion are explicit user actions.

### Delivered G1 capture session contract

`ludus/graphics/rhi/graphics_capture.h` declares the request vocabulary, and a
narrow owner beside the RHI session implements it. Only one request can be active
in a process. It runs on the RHI owner thread and is driven by the facade's real frame
boundaries, so every backend and the editor share one state machine.

- `GetGraphicsCaptureCapabilities` reports the session's adapter. It returns
  the tool, whether it is attached, whether a restart is required, whether an
  external capture is active, offscreen support, and the first reason a capture
  is unavailable. It never searches for installed tools.
- `RequestGraphicsCapture` arms a capture between frames. The caller passes an
  existing directory and a deadline of at most ten minutes. It returns
  UnsupportedBackend without an adapter, ToolUnavailable, RestartRequired, or
  Busy for a competing request or an external capture. It returns
  InvalidDestination for a missing or unwritable directory, or when the
  request's manifest name is already taken. The destination is checked when
  the request is made, and nothing is written then. The caller chooses a fresh
  directory under the ignored `out/` tree; the editor does this in G4.
- `CancelGraphicsCapture` and `GetGraphicsCaptureReport` take a
  `GraphicsCaptureIdentity` (device-session generation and process request
  sequence). A stale identity returns StaleIdentity and leaves the output
  unchanged. Terminal reports stay readable after the device is destroyed.

The facade starts an armed capture before backend acquisition, so the frame's
command buffers are created inside the native interval. If acquisition skips the
frame, the adapter discards the empty capture and the request stays armed.
Zero-size targets never start one. The report counts skipped frames, and it
records the session frame sequence of the requested and captured frames. After
submission, the adapter stops the capture and the request is Finalizing. A frame
that fails to submit gives FrameFailed. A tool that cannot capture offscreen
frames fails the request with InvalidTarget, rather than waiting silently.

The deadline is checked at frame start and on every poll. It applies to an armed
request that never sees an eligible frame and to a tool that never finishes.
Every cleanup path (a skipped frame, a failure, cancellation, the deadline,
device loss, and destroying the device) goes through the adapter's synchronous
`Abandon`. It runs before the backend releases the native objects the capture
borrows. Device loss reports DeviceLost and other session ends report
SessionEnded. An artifact that the adapter has already verified no longer
needs the device, so its manifest is still published.

`GetGraphicsCaptureReport` polls the adapter and publishes the manifest, so
file I/O stays out of frame recording. The adapter names its artifact
`ludus-capture-<session>-<request>.<extension>` and verifies it. The owner then
publishes `<stem>.manifest.json` atomically, without replacing an existing
entry. The manifest records the session and request, the build flavor,
backend, tool and version, GPU adapter name, vendor, device and driver, the
requested, captured and skipped frames, and the artifact name. Version 2 adds
`shaderSource`: the shader source the artifact lets a viewer show, as the
adapter reports it. Version 3 adds the request's target (G4): `targetRole`,
`targetName`, `producerIdentity`, `surfaceGeneration` and `world`. Version 4
adds `hostedGeneration` and `hostedSequence`: the hosted surface generation and
Present sequence of the captured frame, zero outside a hosted window. If publication
fails, the request reports ManifestFailed, keeps the artifact and claims no
manifest. A cancelled request never gets a manifest. A partial artifact named
by the adapter's cleanup is reported as preserved.

The adapter interface and its frame hooks are private:
`src/internal/graphics_capture.h`. Metal registers the G2 adapter. Linux/Vulkan
and Windows/D3D12 register the shared RenderDoc adapter. Other backends return
UnsupportedBackend. The `[graphics-capture]` cases in `ludus_rhi_lifecycle_tests`
cover the lifecycle with a controlled adapter that writes real files. They
drive the real device frame and session path. Engine revision, world/view,
renderer profile, shader hashes and validation settings belong to the
renderer, editor and shader artifact owners, and enter the manifest in G4/G5.

## Initial native adapters

### Metal on macOS

Use `MTLCaptureManager` and `MTLCaptureDescriptor` to capture the selected device
or queue to `MTLCaptureDestinationGPUTraceDocument`, after checking destination
support. Save a `.gputrace` and open it in Xcode only on request. Use the
Objective-C status/`NSError` path; do not translate Apple's Swift exception
examples into C++ exceptions.

Enable programmatic capture through the development app's `MetalCaptureEnabled`
property, or `MTL_CAPTURE_ENABLED=1` on macOS 14 and later. Supply startup
configuration before Metal initialization. Keep final distribution enablement
an explicit build choice. A process already being captured is Busy; do not stop
another capture. Check the complete create/commit interval for uploads, render
and compute command buffers, including work without a presentation call.

File capture does not require an open Xcode GUI. Xcode provides the supported
interactive inspection workflow; feature availability depends on the installed
Xcode/macOS/GPU combination. New Apple command-line capture/debugging tools may
be exposed later after availability checks, without replacing this adapter.

#### Delivered G2 Metal adapter

Every Metal device session registers the adapter
(`src/graphics_capture_metal.mm`), so `GetGraphicsCaptureCapabilities` reports
the Metal tool. Apple inserts its capture layer only when the process starts
with `MTL_CAPTURE_ENABLED=1` in its environment, or with the app's
`MetalCaptureEnabled` Info.plist property. Without it, capabilities report
`IsRestartRequired`, a request returns RestartRequired and nothing is written.
The repair is a relaunch with the variable set; Ludus never sets it for you,
because Metal reads it before any Ludus code runs. An Xcode capture already
running in the process is reported as an external capture and makes requests
Busy. Ludus never stops it.

A request captures the whole `MTLDevice` from before the frame's command
buffers are created until after they are committed. The trace therefore holds
every queue the process uses on that device during the frame, including other
device owners that share it. Uploads and other work committed between frames
are outside the capture. Offscreen-only frames can be captured. A zero-size
target never starts a capture. If an acquisition is skipped after the capture
started, for example on a hidden window, the adapter stops it, deletes the
empty trace it created and keeps the request armed.

The artifact is `ludus-capture-<session>-<request>.gputrace`, a bundle
directory in the request's destination. The adapter refuses to start when that
name exists. `stopCapture` is synchronous: it returns after the captured
command buffers have finished and the trace is written. This capture-specific
drain happens inside `EndFrame` of the captured frame. The first trace in a
process can take several seconds: 6–11 s were measured in a standalone probe
on an M-series Mac, and under half a second in the RHI tests. Later traces take
tens to hundreds of milliseconds. Apple documents no completion query for a
trace document, so the adapter treats a stopped capture manager and a
nonempty bundle directory as verified and reports synchronously. Opening the
trace in Xcode remains the acceptance check.

Every Metal library in the RHI is compiled at runtime from generated MSL, and
the trace records that source. The manifest's `shaderSource` says so. Xcode
shows the generated MSL. Slang keeps `#line` directives in it unless the shader
build disabled them, so each generated block names its authored LUSL or Slang
file and line, such as `#line 45 "diagnostic.lusl"` before `FragmentMain`. The
trace does not embed the authored file, so Xcode shows the MSL rather than the
LUSL text. Shader stepping is unqualified. The tool version names the Metal
framework and macOS versions.

`ludus_rhi_metal_tests` checks the restart requirement. A second CTest entry,
`ludus_rhi_metal_capture_tests`, runs its `[graphics-capture]` cases with
`MTL_CAPTURE_ENABLED=1`. Those cases capture two offscreen frames and check the
report, manifest and trace contents. A frame holds either the legacy fullscreen
draw or raster passes, so one capture checks the drawn MSL source and the other
the named texture and pass. The hosted Apple Paravirtual Metal adapter can
produce a bundle containing only a library store, index and metadata. The RHI
tests verify publication and the request lifecycle for that bundle. Use a
physical Metal adapter to qualify recorded commands, labels and shader source.
The tests also check that a skipped
zero-size frame keeps the request armed and that destroying the device ends an
armed request without writing a file. With `LUDUS_TEST_COCOA=1` they also check
that a hidden window's skipped acquisition discards its empty trace.

To capture from an application built against the installed SDK, build and
install the `macos-clang-development` SDK. Then configure
`tests/sdk_consumer/metal_capture` as a separate CMake project. Pass the
installed prefix, the pinned compiler, the preset's macOS SDK flags, and the
pinned Slang compiler and SPIRV-Cross. `ludus_compile_shader` needs those two
to build the fixture's LUSL shader. From the repository root:

```bash
./scripts/install-sdk macos-clang-development
out/host-tools/venv/bin/cmake -S tests/sdk_consumer/metal_capture \
  -B out/build/metal-capture-consumer -G Ninja \
  -DCMAKE_MAKE_PROGRAM="$PWD/out/host-tools/venv/bin/ninja" \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development" \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
out/host-tools/venv/bin/cmake --build out/build/metal-capture-consumer
out/host-tools/venv/bin/ctest --test-dir out/build/metal-capture-consumer -V
```

The fixture captures two frames inside a
`Fixture/View` scope. The first draws the LUSL diagnostic shader. The second
clears a texture named `Fixture/OffscreenColor` in a `Fixture/OffscreenPass`
scope. Its `verify.py` runs it without capture enabled and expects the restart
report. It then runs it with `MTL_CAPTURE_ENABLED=1` into a fresh directory
under the consumer build's `artifacts/` folder. It checks both manifests and
that the traces record the frame, scope and texture names and the generated
MSL. It prints an `open -a Xcode` command for each trace.

To qualify the traces, open each in Xcode and replay it. Each has one
`Ludus/Frame` command buffer with a `Fixture/View` group. In the first, the
group is a debug group inside the frame's render encoder and contains the draw.
A compatibility draw records into the encoder that `BeginFrame` opened before
any scope, so the Metal backend mirrors the open scopes as encoder debug groups
before such a draw. Select the draw, open its bound pipeline state and check
the fragment function's generated MSL and its `#line` directives. In the
second, `Fixture/View` contains the `Fixture/OffscreenPass` encoder, whose
color attachment is `Fixture/OffscreenColor` and whose depth attachment is
`Fixture/OffscreenColor/Depth`. A texture's private depth backing is labelled
with its name plus `/Depth` on every backend. Record the Xcode, macOS and GPU
versions with the result. Editor controls for capture belong to G4.

The first trace also shows the command buffer's own `Fixture/View` group after
the frame encoder, with no commands in it: Metal places a command-buffer group
around encoders created after its push, and the frame encoder already existed.
The encoder's group is the one that contains the draw.

Qualification record: on 2026-11-27, traces from the installed SDK opened and
replayed in Xcode 27.2 (27B52) on macOS 26.6 (25G72) with an Apple M5. The first
showed the draw inside `Fixture/View` with `VertexMain`/`FragmentMain`, the
generated MSL with `#line` directives naming `diagnostic.lusl` (lines 18, 27 and
45 match the authored file), and the diagnostic image. The second showed
`Fixture/View` > `Fixture/OffscreenPass` with `Fixture/OffscreenColor` and
`Fixture/OffscreenColor/Depth` attachments. The evidence is recorded on
[issue 1257](https://github.com/The-Ludus-Project/Ludus/issues/1257).

### RenderDoc on Linux and Vulkan

Launch the intended rendering executable under the selected RenderDoc capture
environment before Vulkan initialization. Detect its already loaded runtime and
negotiate `RENDERDOC_GetAPI` once, early and on the owning thread. Pin the
reviewed application header/API minimum in the integration; record the actual
runtime version. Do not assume loading a library into an already initialized
Vulkan process retroactively intercepts its device.

Use `StartFrameCapture`/`EndFrameCapture` for explicit RHI frame intervals,
including offscreen frames. Supply the documented Vulkan device-pointer form
and relevant window, rather than assuming every native handle can be cast to
the application's generic device pointer. Use the API's capture result/path
queries to identify the new `.rdc`; never scan for the newest unrelated file.

The editor/CLI launcher owns injection and viewer launch. The runtime adapter
owns only capture control and borrowed API pointers. Missing runtime attachment
returns RestartRequired with the external-launch remedy. Negotiate only calls
available in the selected API version; capture/replay of extensions, ray queries
and shared external memory requires explicit feature qualification.

### Delivered G3 RenderDoc contract and replay

The Linux/Vulkan backend registers `graphics_capture_renderdoc.cpp`. Before Vulkan
initialization it detects an **already loaded** `librenderdoc.so` with
`RTLD_NOLOAD` and negotiates application API **1.4.0** once per process. The reviewed
MIT application header is pinned to RenderDoc **1.36** in `config/renderdoc.json`,
with its SHA-256 checked at configure time. It stays private to the RHI and is
neither linked into applications nor installed as an SDK dependency.

A normal launch without attachment still renders; capabilities identify RenderDoc
and report RestartRequired. Relaunch the actual rendering executable under
RenderDoc before creating Vulkan instances. An incompatible application API also
requires a relaunch under a compatible runtime. The adapter never injects a tool,
launches a viewer, changes capture options, or stops an external capture.

Explicit capture brackets the existing G1 frame hooks. RenderDoc receives the
**Vulkan instance dispatch-table pointer**, obtained with its documented helper,
and a wildcard window; the manifest records that target scope. Concurrent work
outside the selected view may be included. This is not an isolated view/queue
boundary, and multi-device capture/replay requires separate qualification.
Uploads before the interval are initial resource state, rather than captured
commands. A zero-size target never starts capture. A skipped acquisition discards
the owned capture and re-arms the request; cancellation and teardown discard only
captures this adapter started.

Each request exclusively creates `<stem>.renderdoc` inside the trusted destination.
This bundle prevents RenderDoc's generated filenames from overwriting prior files.
RenderDoc writes its `.rdc` inside the bundle; the artifact in the G1 manifest names
the bundle. EndFrameCapture is synchronous and can wait for GPU completion and
file I/O. Success requires its success result, a stopped capture, exactly one new
capture-list entry since start, a path within this request's bundle, and a nonempty
regular `.rdc`. No newest-file search or previous capture can establish success.
The previous tool path template is restored after stop/discard/start failure.
Failed finalization preserves the request bundle for inspection. Discard removes
only its own empty bundle. The request's normal manifest publication remains
atomic and never replaces an existing manifest.

`toolVersion` reports the **actual negotiated application API version**, labelled
as such. RenderDoc exposes no application API call for its product version; record
the capturing/replaying product build separately with acceptance evidence.
`shaderSource` records SPIR-V availability and limits: authored source/stepping
needs matching shader debug information. Ray tracing, hosted external memory,
other Vulkan extensions, Android and other drivers require their own
capture/replay qualification. Runtime attachment alone proves none of these.

The `[renderdoc]` lifecycle cases use the production adapter with a controlled API
table to exercise negotiation, external ownership, exact artifact selection,
skipped frames, failed stop and output preservation. The small
`ludus_renderdoc_capture_tests` target uses the real Vulkan backend and the existing
clustered-deferred packages. Without a capture destination it verifies Default /
ZPrepass opaque and masked image parity, known depth winners, and preservation of the
accepted drawable scene after a rejected material update, using both LUSL and retained Slang recipes. The headless G3 recipe below uses the official Linux
capture layer. The tested official 1.36 and 1.47 binaries reject the Wayland
surface extension at instance creation. For G0 with Wayland enabled, use the
[separate capture build and replay procedure](#wayland-vulkan-annotation-capture).

To retain both opaque and cutout-containing matched pairs:

```sh
out/host-tools/venv/bin/cmake --preset linux-clang-development \
  -DLUDUS_PLATFORM_ENABLE_WAYLAND=OFF -DLUDUS_WARNINGS_AS_ERRORS=ON
out/host-tools/venv/bin/cmake --build --preset linux-clang-development \
  --target ludus_renderdoc_capture_tests
mkdir -p out/captures/g3
LUDUS_RENDERDOC_CAPTURE_DIRECTORY="$PWD/out/captures/g3" \
  renderdoccmd capture --wait-for-exit \
  out/build/linux-clang-development/modules/graphics/renderer/ludus_renderdoc_capture_tests
```

Register the selected RenderDoc build's Vulkan layer using its supported installer
before launching. Each run requires a fresh destination: the fixture refuses
existing Default/ZPrepass/DefaultCutout/ZPrepassCutout directories (and their Slang-prefixed equivalents). It records `fixture.json` with
the cooked generation identity, configuration, mask flag, 96×64 target, reverse-Z
convention and Depth32Float format, copies `package.lurgrt`, and writes raw
`final.rgba8` images. The opaque pair draws a larger triangle at depth 0.25 and two
overlapping triangles at 0.5 and 0.75. At row 32, columns 30, 40 and 56 must contain
0.25, 0.75 and 0.75 respectively; pixel (0,0) stays at clear depth 0. Both opaque
final images must match byte for byte. Source arrays and camera are identical;
only the cooked graph changes.

The DefaultCutout and ZPrepassCutout pair uses the same inputs with the nearest material alpha-masked:
its two-texel map is transparent on the left and solid on the right, cutoff 0.5. Column 40 must now contain
the middle surface's depth 0.5; column 56 remains at 0.75. The nearest triangle has vertex alpha 0.5,
so the solid texel passes at the inclusive cutoff; a separate live update raises the cutoff to 0.75 and verifies
that the middle triangle then wins at both samples. Both final images must agree byte for byte.
The masked prepass uses the existing shadow coverage stage with color writes disabled; the opaque void-depth
interface stays unchanged. See [the material/prepass contract](../development/render-graph-authoring.md#default-clustered-deferred-lighting).
Slang-prefixed captures repeat each case using the retained shader originals, and their images must match LUSL.
These are renderer fixtures, not selected-World editor or hosted-game acceptance (G4 / #1259).

Open the `.rdc` inside each `.renderdoc` bundle in the matching RenderDoc viewer.
Follow actual draw events and depth attachment resource uses, including work inside
shared physical scopes: ZPrepass has depth-only geometry and a fullscreen depth
transfer feeding the G-buffer; Default has neither prepass-specific operation.
A marker alone is insufficient. Inspect the known depth samples and compare the
replayed final images as well as the fixture readbacks. Retain both bundles, cooked
package identities and replay inspection together for G4 and G5 / #1260 reuse.

#### Inspect ray geometry and scene names

On a device with inline ray queries, build `ludus_rhi_ray_tests`. The ordered
graph case retains both structures after their public handles are destroyed.
It dispatches four rays and checks the two hits and two misses. Set
`LUDUS_RAY_CAPTURE_DIRECTORY` to a fresh, existing directory for a capture.
For example, on macOS with the development preset configured, run

```sh
out/host-tools/venv/bin/cmake --build --preset macos-clang-development --target ludus_rhi_ray_tests
mkdir -p out/captures/ray
MTL_CAPTURE_ENABLED=1 LUDUS_RAY_CAPTURE_DIRECTORY="$PWD/out/captures/ray" \
  out/build/macos-clang-development/modules/graphics/rhi/ludus_rhi_ray_tests 'Ordered graphs read declared native scenes*'
```

Open the resulting `.gputrace` in Xcode. For Vulkan, launch the same test
under RenderDoc with the capture directory set and open the resulting
`.rdc`. Inspect the query dispatch for the `RayQuery/Scene` TLAS and its
instanced `RayQuery/Geometry` BLAS. On Vulkan check both storage buffers too.
Record viewer, adapter, driver, OS and observed names in the
[GPU coverage ledger](../development/gpu-coverage-ledger.md). Run the test
again without capture to compare the traversal results.

On 2026-12-19, revision `92f9fe487` passed all eight native ray tests
on an Apple M5 with Metal 373.7 and macOS 26.6 (25G72). The captured case
passed all 59 assertions. In Xcode 27.3 (27C47), replaying frame 1 and
selecting dispatch 14 under `Ludus/Frame` → `graph ray query` showed
`RayQuery/Scene` as the instance acceleration structure and
`RayQuery/Geometry` as the primitive acceleration structure. API call 10
bound the scene at buffer index 0. Call 11 declared read access to the
geometry. The [unlabelled control](https://github.com/The-Ludus-Project/Ludus/pull/3824#issuecomment-7871816401)
produced the same traversal results.

The [Vulkan inspection](https://github.com/The-Ludus-Project/Ludus/issues/3821)
requires a physical adapter with inline queries.

#### G0 pipeline-name qualification with the G3 fixture

Build the same fixture on macOS and enable Metal capture before process startup.

```sh
out/host-tools/venv/bin/cmake --preset macos-clang-development -DLUDUS_WARNINGS_AS_ERRORS=ON
out/host-tools/venv/bin/cmake --build --preset macos-clang-development \
  --target ludus_metal_pipeline_capture_tests
mkdir -p out/captures/g0-metal
MTL_CAPTURE_ENABLED=1 LUDUS_METAL_CAPTURE_DIRECTORY="$PWD/out/captures/g0-metal" \
  out/build/macos-clang-development/modules/graphics/renderer/ludus_metal_pipeline_capture_tests
```

Open the Default and ZPrepass `.gputrace` files in Xcode. Select actual
G-buffer and lighting draws under `Deferred/Material` and `Deferred/Lighting`,
then compare their bound Render Pipeline State labels with the program IDs in
`fixture.json`. In ZPrepass also inspect the geometry prepass and fullscreen
depth transfer. On Linux, the replay helper checks the same bound pipeline
objects against the cooked IDs recorded by the fixture. Keep the captures and
record the debugger and OS versions with the observed labels.

On 2026-12-11, all eight fixture captures passed on an Apple M5 with macOS 26.6
(25G72), using implementation revision `36eaad947`. Xcode 27.2 (27B52) replayed
both opaque captures on the same adapter. Selecting the binding event in the
GPU Debug Navigator displayed the matching object under **Render Pipeline State**.
Event numbers are local to the named capture. Xcode appends an instance suffix
to the program name in the viewer.

| Capture | Event | Bound manifest program |
| --- | --- | --- |
| Default | 2777 | `DeferredOpaqueGBufferFragment` |
| Default | 2848 | `DeferredLighting` |
| ZPrepass | 9 | `Depth` |
| ZPrepass | 2848 | `DeferredDepthCopyFragment` |
| ZPrepass | 2864 | `DeferredOpaqueGBufferFragment` |
| ZPrepass | 2935 | `DeferredLighting` |

The same fixture also passed with Metal capture disabled.

On 2026-12-13, [headless Vulkan replay](https://github.com/The-Ludus-Project/Ludus/issues/3178)
passed on a physical Intel UHD Graphics 620 (WHL GT2), Mesa 26.2.4-1ubuntu1~26.04.1,
Ubuntu 26.04.1, RenderDoc 1.47 and Clang 23.1.4. Revision `ffe5aa3d8` ran
with Wayland disabled. The [replay helper](#g3-measured-headless-replay-evidence)
checked the bound pipeline against the cooked program IDs at each draw in
all eight LUSL and Slang captures. Each replay matched the fixture readback.
The table lists representative events from the LUSL captures.

| Capture | Event | Bound manifest program |
| --- | --- | --- |
| Default | 2534 | `DeferredOpaqueGBufferFragment` |
| Default | 2569 | `DeferredLighting` |
| ZPrepass | 24 | `Depth` |
| ZPrepass | 2559 | `DeferredDepthCopyFragment` |
| ZPrepassCutout | 40 | `ForwardShadowFragment` |
| ZPrepassCutout | 2709 | `DeferredGBufferFragment` |

A temporary control build omitted the `VK_EXT_debug_utils` request and
rejected instance creation if any extension was enabled or debug labels
were active. All eight final images and cooked packages matched the named
run byte for byte. The original build also passed without RenderDoc attached.
The [Wayland annotation fixture](#wayland-vulkan-annotation-capture) has separate evidence. Windows PIX inspection is pending in
the [physical D3D12 qualification](https://github.com/The-Ludus-Project/Ludus/issues/1273).
The [browser graphics debugging qualification](https://github.com/The-Ludus-Project/Ludus/issues/2194)
covers WebGPU viewer inspection.

#### Wayland Vulkan annotation capture

For [#3100](https://github.com/The-Ludus-Project/Ludus/issues/3100), use the
**Wayland capture-only build** of RenderDoc 1.47 to launch Ludus and the
**official Linux 1.47 viewer over XWayland** to replay. The official capture
layer still fails Vulkan startup with `VK_ERROR_EXTENSION_NOT_PRESENT` (-7)
when Ludus requests `VK_KHR_wayland_surface`. Selecting an X11 viewer alone
cannot fix the capture layer. Upstream marks the
[Wayland build option](https://github.com/baldurk/renderdoc/blob/b0e1370309f7d7bf986a73830446ca39d9b8c1fd/CMakeLists.txt)
experimental and unsupported. This recipe qualifies the tested standalone
Ludus workflow only. It does not cover native Wayland viewer windows, hosted
or Editor capture, the G3 shader fixture, or other device and driver pairs.

Run from the Ludus root on a live Wayland desktop with XWayland. Start with
the pinned Linux tools, Conan dependencies and shader tools from `./init.sh`.
Use the Wayland client development headers, scanner and protocols, Xlib and
Xlib-XCB headers (`libx11-xcb-dev` on Ubuntu), pkg-config and GNU ld.bfd.
The measured build used CMake 3.29.6, Ninja and Clang 23.1.4. Set `tools` and
`toolchain` to the installed paths if staged separately.

```sh
tools="$PWD/out"
toolchain="$PWD/out/conan/linux-clang-development/conan_toolchain.cmake"
export PATH="$tools/host-tools/venv/bin:/usr/lib/llvm-23/bin:$PATH"
build=out/build/linux-clang-development
cmake -S . -B "$build" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
  -DCMAKE_CXX_COMPILER=clang++-23 -DCMAKE_C_COMPILER=clang-23 \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLUDUS_BUILD_FLAVOR=Development \
  -DLUDUS_WARNINGS_AS_ERRORS=ON -DLUDUS_BUILD_EDITOR=OFF \
  -DLUDUS_PLATFORM_ENABLE_WAYLAND=ON -DLUDUS_BUILD_TESTS=ON \
  -DLUDUS_BUILD_SHADER_WORKER=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DLUDUS_SLANG_ROOT="$tools/shader-tools/slang" \
  -DLUDUS_SLANG_COMPILER="$tools/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$tools/shader-tools/spirv-cross/bin/spirv-cross" \
  -DLUDUS_SPIRV_VALIDATOR="$tools/shader-tools/spirv-tools/usr/bin/spirv-val"
cmake --build "$build" --target ludus_rhi_render_tests -j2

git clone --depth 1 --branch v1.47 https://github.com/baldurk/renderdoc.git out/rdoc
cmake -S out/rdoc -B out/rd-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang-23 -DCMAKE_CXX_COMPILER=clang++-23 \
  -DCMAKE_CXX_FLAGS_RELEASE="-O0 -DNDEBUG" -DCMAKE_C_FLAGS_RELEASE="-O0 -DNDEBUG" \
  -DCMAKE_SHARED_LINKER_FLAGS="-fuse-ld=bfd" -DENABLE_XCB=OFF \
  -DENABLE_QRENDERDOC=OFF -DENABLE_PYRENDERDOC=OFF \
  -DENABLE_GL=OFF -DENABLE_GLES=OFF -DENABLE_EGL=OFF \
  -DENABLE_UNSUPPORTED_EXPERIMENTAL_POSSIBLY_BROKEN_WAYLAND=ON
cmake --build out/rd-build --target renderdoccmd -j3
out/rd-build/bin/renderdoccmd version
```

Check for `Wayland (CAPTURE ONLY)` and revision
`b0e1370309f7d7bf986a73830446ca39d9b8c1fd`. Extract the
[official viewer](https://renderdoc.org/stable/1.47/renderdoc_1.47.tar.gz)
under `out/`. Keep the compositor's runtime directory, display and X authority.
Use a fresh capture directory and isolate the layer registration from other
RenderDoc installations. The ICD path selects the tested Intel adapter.

```sh
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/intel_icd.json
fixture="$PWD/$build/modules/graphics/rhi/ludus_rhi_render_tests"
captures=$(mktemp -d "$PWD/out/g0.XXXXXX")
(
  export HOME="$PWD/out/wayland-home"
  export XDG_DATA_HOME="$HOME/.local/share" XDG_CONFIG_HOME="$HOME/.config" XDG_CACHE_HOME="$HOME/.cache"
  mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME"
  rd="$PWD/out/rd-build/bin/renderdoccmd"
  "$rd" vulkanlayer --register --user
  unset LUDUS_RENDERDOC_CAPTURE_DIRECTORY
  "$fixture" '[gpu-annotations]' &&
    LUDUS_RENDERDOC_CAPTURE_DIRECTORY="$captures" "$rd" capture --wait-for-exit "$fixture" '[gpu-annotations]'
)
QT_QPA_PLATFORM=xcb LUDUS_RENDERDOC_CAPTURE_DIRECTORY="$captures" \
  out/renderdoc_1.47/bin/qrenderdoc --python modules/graphics/rhi/tests/verify_wayland_annotations.py
cat "$captures/wayland-replay.json"
```

Check the fixture's own Catch2 result even if the launcher exits successfully.
The viewer may prompt for analytics preferences on first launch. To replay the
[retained captures, manifests and report](https://github.com/The-Ludus-Project/Ludus/tree/d66d40b356fae235ef169e1572f8edf6b693a0d7/captures/3100),
point `captures` at a writable copy of that directory and run just the viewer
command. The verifier rewrites the report and exits nonzero on failure.

On 2026-12-27, Ludus `3d74fad5cdeb7c8849ac1e58177ec302c4cd8289` passed on
Intel UHD Graphics 620 (WHL GT2, 8086:3ea0), Mesa 26.2.4-1ubuntu1~26.04.1,
Vulkan 1.4.354, Ubuntu 26.04.1 x86-64. The detached run passed 134 assertions
and the attached run passed 159. All five replays had one submission each.

| Frame | Work | Presents | Balanced label pairs | Draw events |
| --- | --- | --- | --- | --- |
| 1 | Unmerged, presented | 1 | 11 | 33–230 |
| 2 | Merged, presented | 1 | 12 | 34–134 |
| 3 | Unmerged, offscreen | 0 | 10 | 31–207 |
| 4 | Merged, offscreen | 0 | 11 | 32–110 |
| 5 | Culled, presented | 1 | 5 | 33–83 |

At frame 2 event 34, inspect `Viewport/Scene` → `Graph/G0Capture` → physical
`painter overlay` → logical `painter overlay`. The one physical region contains
eight logical regions. The draws bind `G0/OffscreenColor` and its `/Depth`
backing. Resources include `G0/UniformBuffer` and `G0/InputTexture`. Frame 5
retains the scene, UI and composite but omits `unobserved color`. Submission
closed the deliberately open view scope and a subsequent `EndGpuScope`
returned `InvalidState`. The four 96×64 painter images matched byte for byte
in replay, as did the two presented painter swapchain images. Both native
runs also compared merged and unmerged texture readbacks for each mode.

The viewer logged possible missing fence references and a multisample replay
limitation. All inspected attachments were single-sample. This result makes
no synchronization-validation or multisample claim.

#### G3 measured headless replay evidence

On 2026-11-29, the fixture captured and replayed with RenderDoc **1.47**
(`b0e1370309f7d7bf986a73830446ca39d9b8c1fd`, negotiated application API **1.7.0**),
Ubuntu 26.04.1, Clang 23.1.4, Intel UHD Graphics 620 (WHL GT2), Mesa
26.0.8-1ubuntu0.3. Wayland was disabled as above. All eight `.rdc` files opened
through the real replay API. Each contained exactly **one vkQueueSubmit and zero
vkQueuePresentKHR** calls. No multi-device, ray-tracing, hosted external-memory, Wayland or
installed-SDK capture qualification is implied.

The checked-in replay helper repeats the inspection and fails on a missing draw,
incorrect attachment use, depth sample, replay/readback mismatch, or pair/language image mismatch:

```sh
LUDUS_RENDERDOC_CAPTURE_DIRECTORY="$PWD/out/captures/g3" \
  qrenderdoc --python modules/graphics/renderer/tests/verify_renderdoc_captures.py
```

It writes `replay-verification.json` and `replayed.rgba8` alongside the captures.
Keep that report, all eight bundles, original/readback images, `fixture.json`,
`package.lurgrt` and its resource-name sidecar together. The sidecar's
`runtime_sha256` must match the exact cooked package. Source-generation identity
must agree within each pair; package hashes distinguish the selected plans and shader payloads.
The LUSL Default and ZPrepass packages have SHA-256
`744a2a250cfb72c7c043718a14eb084b90f317eff634527d85d5c4bc2bed14d9` and
`0358c5372ccc49e7215118fe6cc869743d4a96bcd6a747045e0ab745732d4f93`, respectively.
They are unchanged from the initial G3 evidence: masked depth reuses the required shadow coverage stage,
so no shader recipe or package-layout migration is needed.

Representative **capture-local** event/resource IDs from this run:

| Capture | Actual draw events and depth use |
| --- | --- |
| Default | G-buffer 2341, 2349, 2357 writes depth 375; resolve 2376 exports depth 128. Neither prepass-specific operation exists. |
| ZPrepass | Prepass geometry 20, 28, 36 writes depth 557; transfer 2366 samples it (`PS_Resource`) and writes depth 805 (`DepthStencilTarget`); G-buffer 2388, 2396, 2404 uses that destination; resolve 2423 exports depth 557. |
| DefaultCutout | G-buffer 2453, 2461, 2469 writes depth 2107; resolve 2488 exports depth 1860. Neither prepass-specific operation exists. |
| ZPrepassCutout | Prepass geometry 20, 28, 36 writes depth 2390; transfer 2478 samples it (`PS_Resource`) and writes depth 2638 (`DepthStencilTarget`); G-buffer 2500, 2508, 2516 uses that destination; resolve 2535 exports depth 2390. |

The transfer and G-buffer work are nested beneath `Main/raster/draw`, with
`Deferred/PrepassDepth` and `Deferred/Material` scopes. The root geometry-prepass
scope is `Main/raster/prepass`; named resources include `RenderGraph/Resource/0`
and paired depth labels. All inspected depth attachments were D32. Opaque samples
at (30,32), (40,32), (56,32), (0,0) were 0.25, 0.75, 0.75, 0; masked samples were
0.25, 0.5, 0.75, 0 in both configurations and both shader languages, within absolute 1e-6.
Thus the masked geometry draw preserves the hole before the fullscreen transfer, and the G-buffer
loads the same accepted depth. Marker names alone are not the evidence.

All replayed RGBA8 bytes matched their native readbacks. Both opaque pairs have image SHA-256
`6f14c7d05d822bbf94e2042995f0010bc4e4fd23ba6c07870e9c4b0e289dbe34`;
both masked pairs have `ea0f1b287262a75567fa50a28a37c41855dd3bee9fc445246e695a0f2baa01c0`.
Capture SHA-256 values:

| Capture | SHA-256 |
| --- | --- |
| Default | `4a8fa1c3f028e3ecc95ed5d9eac2f06ccc7b0cb603d9588532ee5ef7cf443987` |
| ZPrepass | `85de14bd9fec85e0dc576d3f0a0620719e6b01811ecdd10f2ea575bce4d23325` |
| DefaultCutout | `1e283cbbee252b6403cd386491b5b5e7ca27875edb79f2a73248023dc00eb59d` |
| ZPrepassCutout | `c677923cce4fa4a2a5dbf43915ce33ebc9bf48fc26b961e2186dda961d0e6cc4` |
| SlangDefault | `c24ddf54b63c0f585797f82d84c706b477c6f178040f802eb226e99152820685` |
| SlangZPrepass | `fdee4080bcac7a120cb061eedf26d23129bb516cc6f90ed6e45d3f8adc44f284` |
| SlangDefaultCutout | `cae58c68677f3b2e3b60beaa9ebcb9734484fa4e79260e2a0d9903eb28986124` |
| SlangZPrepassCutout | `25b8c1b566eeed174ee98dd055291fc50d22a130503d6466753bce2a043fc33d` |

This completes the cutout-containing matched replay evidence requested by
[#1258](https://github.com/The-Ludus-Project/Ludus/issues/1258), using the masked-depth path in
[#2561](https://github.com/The-Ludus-Project/Ludus/issues/2561). The fixture's emissive materials also
produce real mesh-light shadow work, retained in the replay but outside the prepass comparison.
This fixture does not exercise [G4 selected-World capture](#g4-capture-review-on-macos)
or G5 installed-SDK capture.

### PIX and DRED on Windows

D5b uses the external PIX launcher and viewer. For a capture, use a windowed
D3D12 executable and select **Launch For GPU Capture** in PIX before the
executable creates its D3D12 device. Select the process that records the GPU
work. Capture a submitted frame with the GPU Capture button and save it to a
fresh local path under `out/`. To qualify the artifact, open it in PIX and
check the rendered output, the queue, the recorded operations and the
`Ludus/Frame` region with its authored pass names. External capture of
standalone presented frames is the D5b workflow. The in-application request
service and qualification of offscreen and hosted replay are later work.
[Microsoft PIX capture instructions](https://learn.microsoft.com/en-us/windows/pix/get-started/take-captures)

Microsoft documents child-process GPU capture when PIX manages the launch.
For a Windows hosted Play investigation, begin with a replay of the standalone
player for the same World, camera and renderer. Then launch the Editor through
PIX and check whether PIX can capture the GameHost producer and replay its
shared-target work on the test adapter. Record which executable and process
produced each capture and identify a game draw absent from the Editor
compositor's command stream. If PIX cannot capture the producer or replay its
work, record the failure and use the standalone capture to inspect that draw.
Qualify the hosted path separately
under [G4](https://github.com/The-Ludus-Project/Ludus/issues/1259).
[Microsoft PIX 1711.28 release notes](https://devblogs.microsoft.com/pix/pix-1711-28/) ·
[Current child-process workflow](https://learn.microsoft.com/en-us/windows/pix/get-started/take-captures#capture-applications-with-launchers-or-multiple-processes)

For the [D7 physical Windows qualification](windows-direct3d12.md#qualification-record),
use the [packed World demo](../examples/world-demo.md#windows-direct3d-12) on
the same candidate as the other hardware checks. Save a standalone GPU capture
that replays and exposes the expected output, queue and pass names. For a
residency investigation, take a separate
PIX Timing Capture of the same optimized workload and record the available
local and non-local memory usage and budgets with the frame-time intervals.
The RHI allocation ledger reports API-accounted bytes. PIX's memory counters
have their own scope, so record the counters used and compare changes in the
same workload when investigating paging or allocation pressure. For example,
PIX 1803.25 added pipeline states, command allocators and descriptor heaps to
the Timing Capture GPU memory view, while the
[ledger](windows-direct3d12.md#physical-runtime-evidence) counts
committed buffers and textures, depth and retained uploads, and excludes
descriptor heaps.
[Microsoft PIX 1803.25 release notes](https://devblogs.microsoft.com/pix/pix-1803-25/)
[Microsoft PIX Timing Captures](https://learn.microsoft.com/en-us/windows/pix/timing-captures/timing-captures-overview)

To see the regions, place a trusted, architecture-matched
`WinPixEventRuntime.dll` beside the executable before launch. The Windows
adapter uses the documented command-list ABI and requires both the begin and
end exports. The marker runtime alone cannot inject the GPU capturer. The
application runs and collects GPU durations when PIX, the marker DLL, or the
Graphics Tools debug layer is absent. With the marker DLL absent, an external
capture can still show D3D12 API calls. Normal builds and SDK installations
have no PIX dependency.
[WinPixEventRuntime installation and ABI](https://devblogs.microsoft.com/pix/winpixeventruntime/)

The existing `EnableGpuTiming` request enables optional frame and pass probes.
Each measures bottom-of-pipe intervals on the direct queue. The frame sample
covers the acquired frame's clear, transitions and commands through the final
target transition. Named physical pass samples bracket raster pass encoding or
one compute dispatch and carry the logical pass count. The backend resolves
64-bit ticks into private readback storage and polls the submission fence
before mapping. Skipped frames keep both probes armed. A probe cannot be
rearmed while pending, and a full pass batch drops only the excess samples.
A failed frequency query or readback yields Failed. A changed frequency or
invalid interval yields Disjoint. The reported tick size comes from the queue
frequency. Samples have no CPU-clock alignment and exclude presentation.
A failed shutdown drain retains unfinished query storage. A new session can
render and retry the affected probe after completion or device removal.

Debug and Development force DRED auto-breadcrumbs and page-fault tracking
before device creation when the runtime exposes the settings interface.
Profile and Release use the system's DRED settings. On detected device
removal, Ludus logs the native HRESULT and collects the available DRED reports
before device teardown. Logs include a bounded prefix of command-list progress,
the first uncompleted operation, the fault address and matching live and
recently freed allocation records. An unavailable report includes its HRESULT.
Enable an ordinary console, debugger or file log sink to retain the output.
Preserve that log alongside the matching executable and shader artifacts, then
recreate the device to resume rendering.
[Microsoft's DRED guide](https://learn.microsoft.com/windows/win32/direct3d12/use-dred)

For a controlled removal, run the existing Windows RHI test executable with the
`[d5b]` filter. The fixture calls the native removal API after submitting a
frame and verifies that the pending measurement is invalidated and a new
device can render. Windows CI retains its console report in the CTest log.
A forced removal can have an empty page-fault report. Record physical adapter,
driver, OS, build configuration and PIX/runtime versions alongside any
hardware capture and removal artifacts.

### Device-loss diagnostics on Metal and Vulkan

Debug and Development enable GPU fault diagnostics by default. Configure a
matched control build with `-DLUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS=OFF` to measure
the cost. Profile and Release keep their ordinary command-buffer creation and
device features.

Enable a console or file log before reproducing the issue. Keep the log,
backend, adapter, OS, driver build, Ludus revision, World and graph package
with the matching shader artifacts. The RHI collects the available evidence
before tearing down the failed device. The Editor includes a captured pass
name in its rendering failure message when available. After correcting the
fault or changing the driver, recreate the logical device to resume rendering
if the physical adapter is still usable.

- **Metal.** Command buffers request encoder execution status. The report logs
  up to 16 encoder labels and their states (Completed, Affected, Pending,
  Faulted or Unknown), including unlabeled encoders. On a longer list, the
  report reserves a slot for a named Faulted encoder beyond the prefix. A named
  Faulted encoder supplies the Editor message. Metal can omit encoder details,
  and a label describes the physical encoder, which may cover multiple graph
  nodes. [Apple's command-buffer debugging guide](https://developer.apple.com/documentation/metal/command-buffer-debugging)
- **Vulkan.** When both `VK_EXT_device_fault` and its `deviceFault` feature are
  available at owned-device creation, the RHI queries the native fault
  description, up to 16 address records and up to 16 vendor records. The
  extension reports fault data without graph labels. Driver-specific binaries
  are omitted. [Khronos device-fault query](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetDeviceFaultInfoEXT.html)
- **Vulkan marker fallback.** A core Vulkan transfer writes an index before
  each recorded physical raster or compute pass. Consecutive passes with the
  same label share one of 64 label entries per frame. Each pass keeps its own
  index. If another label would exceed the table, marker writes stop and the
  log flags truncation. The transfer works without `VK_AMD_buffer_marker` and
  uses the Vulkan 1.1 device contract. It uses host-visible coherent storage
  and adds ordering between passes, which can change their timing. The log
  reports the last observed
  marker as approximate. Vulkan leaves mapped memory contents undefined
  after device loss. A surviving index can name earlier or unrelated work,
  and a missing index gives no attribution. [Khronos lost-device rules](https://docs.vulkan.org/spec/latest/chapters/devsandqueues.html#devsandqueues-lost-device)

Run actual fault or timeout validation on a dedicated machine outside CI.
Use the same World, graph, resolution, driver and build flavor for both timing
runs. Compare warmed, completed GPU frame durations. The host-side Metal
formatter and the Vulkan return-code injection exercise diagnostic and
recovery paths without an actual GPU reset. Track native fault qualification
in the [GPU coverage ledger](../development/gpu-coverage-ledger.md#ledger).

#### Qualify Metal encoder diagnostics

For a controlled run, first render a known-good World in the Editor. Save
the presented generation and a deep copy of the preview image. Submit the
replacement once. Before destroying the device, compare the native
`Faulted` encoder label with `GetGpuFaultPass` and the Editor status. A
`Completed` or `Affected` label alone cannot identify the faulting pass.
Check that the original generation and pixels survive the failure and that
the image survives detach. Recreate the logical device in the same process,
check that its fault report is empty and render the good World again.

Record the native error separately from the RHI status. Metal device removal
maps to `DeviceLost`. Other command-buffer errors, including a timeout, end
the session with `RenderingUnavailable`. A successful restart after a timeout
establishes logical device recovery. Physical removal or reset needs separate
evidence.

For a repeatable timing control, use the
[doorway replay](../development/render-graph-authoring.md#doorway-replay-on-metal)
with `LUDUS_MEASURE_DIRECTIONAL_REPLAY=1`. In each process select the final
64 `cascade,0` rows, where the camera and light stay fixed and near cascades
are enabled. Drop the first four of those frames and use field 13 (one-based)
for completed GPU nanoseconds. Interleave builds, compare the pixel captures
and report the sample count, median and percentiles for each setting.

In the [Apple M5 run](https://github.com/The-Ludus-Project/Ludus/issues/3193#issuecomment-7967685876),
the kernel recorded a GPU restart. Metal discarded the command buffer as a
recovery victim. The RHI logged 15 of 136 encoder records, all `Completed`,
and found no named `Faulted` encoder in the remaining records. Neither the
unlabeled encoder nor `Main/raster/draw` identified the cause. The Editor
kept the first 96 × 64 image through detach and a new logical device
reproduced it. A separate synthetic control put a named `Faulted` encoder
last among 136 records. The RHI logged `World/Lighting` in slot 16 and the
Editor message helper included the name.

## Editor, hosted game and SDK workflow

Offer explicit target roles: editor scene viewport, hosted game producer and
editor UI/compositor. Show backend, selected tool and capability before arming.
Route a hosted-game request over the existing versioned transport to the game;
the editor's capture of a sampled shared texture cannot reveal the producer's
draws. Include producer frame sequence and surface generation in correlation
metadata. Do not imply one process capture includes the other process's work.

Qualify hosted external-memory capture and replay independently on each native
backend. A tool limitation must have a visible reason and a standalone launch
of the same project/world/renderer as the fallback. Retain shared-image
producer/consumer fencing and leases while capturing. Resize, project switch,
process exit and device loss must cancel or finish requests without releasing a
surface still used by the other process.

The editor exposes launch with capture support, capture next frame, cancel,
capture status, reveal artifacts and open in viewer. Persist tool paths and
machine choices only in local ignored settings. Reuse existing process argv,
environment and working-directory handling; never assemble a shell command from
project data. Explicit invalid preferences fail instead of selecting another
tool. SDK applications use the same request contract. The installed CLI can
export and verify a completed capture from either producer.

### Export and verify a detached capture

The installed CLI can launch a capture-aware SDK executable with one request.
The executable accepts `--capture-next-frame <directory>` after its own
arguments, calls the RHI capture API, and exits after publishing one completed
manifest or reporting a failure. `--tool metal` enables Metal capture before
device creation. `--tool external` keeps the launch environment as supplied
by the caller, for example when the process is already launched under a
debugger. Use explicit executable and argument paths.

```sh
ludus capture run --tool metal out/capture-request ./build/my-capture-aware-app
```

Wait for the capture report to reach `Complete` and pass its published
`.manifest.json` to the host tooling. The output directory must be new and its
parent must exist. Use a location under the project's ignored `out/` tree.

```sh
ludus capture pack out/captures/ludus-capture-1-1.manifest.json out/frame-bundle
ludus --json capture verify out/frame-bundle
```

Move the whole export directory to another machine or SDK installation. Verify
it there, then open the returned `viewerArtifact` in a supported version of Xcode
or RenderDoc. The verifier reads only the detached directory. It checks the
original manifest, the native capture tree, the producer receipt when included,
and every declared attachment before reporting the viewer path. Source mapping is
reported as unavailable when the bundle has no matching producer-recorded source
or debug file. Viewer replay, authored source display, executable stepping and
local values each require direct qualification on that viewer.

SDK producers can pass `--evidence <producer.json>` to bind the exact shader and
input files to the frame. The version 1 `ludus-graphics-capture-evidence` receipt
records `capture.manifestSha256` (original manifest bytes) and
`capture.artifactSha256` (native inventory encoded as sorted compact UTF-8 JSON
with a final newline). The host module `ludus_tools.graphics_capture.capture_binding`
computes the pair after native completion. The receipt adds `producer.role` and
`producer.revision`, a `files` list with `kind`, relative `path` and lowercase
`sha256`, and a `shaders` list with `program`, `stage`, `entry` and the matching
`artifact`, `debug`, and `source` paths. Use explicit `null` for unavailable debug
files or source. Record actual published artifact hashes on the producer path and
retain matching source or symbols during capture. Resolving current source from a
logical program ID after a reload can select the wrong revision. A wrong receipt,
missing attachment, or different file digest fails verification.

The export copies the native capture and exactly the declared attachments. Inspect
`bundle.json` and the `evidence` inventory before sending an export outside the
project. A native capture can carry resource pixels, shader text or paths inside
its own format. The Ludus inventory does not interpret or redact those bytes.
Omitting the receipt omits its attachments. Native capture bytes stay identical.
Metal trace aliases are retained when they name a regular file beside the alias.
The bundle inventory records the alias target and charges only the stored payload
bytes. Evidence attachments still require regular files.

The installed Metal SDK consumer stages its executable in a separate working
directory and uses the capture report to match generated Metal shader bytes and
the authored LUSL digest to the completed shader trace. Its test removes the
staged process and original native trace before verifying the export. The shader
bundle includes SDK identity and the wall time of two separate process launches
with matching frame sequences, including capture and a capture-free control.
These measurements include startup and native finalization. They do not measure
the GPU cost of ordinary frames or the isolated compiler debug-information cost.

### Hand off a capture finding

A handoff note cites one finding, the exact capture bundle it was made from and
one viewer event or labeled pass, so a reviewer can find that capture again in
another directory and a fresh session. Write it from a verified bundle:

```sh
ludus capture note out/crate-b handoff.json \
  --finding "The Viewport/Scene pass draws the crate without its emissive patch." \
  --pass Viewport/Scene
ludus capture resolve handoff.json /path/to/moved/bundles
```

In a source checkout, run these as `python3 -m ludus_tools capture ...` from
`scripts/python`; `--json` goes before `capture`.

The note (`ludus-capture-handoff`, version 1) records the bundle `id`, a hash of
the native manifest and artifact, beside the manifest fields that tell captures
apart: target role (`targetRole`) and name (`targetName`), World (`world`),
producer process (`producerIdentity`), surface generation (`surfaceGeneration`,
the device session or surface the capture selected), hosted generation (`hostedGeneration`, the hosted
surface the game presented into) and Present sequence (`hostedSequence`),
session, request, captured frame (`capturedFrame`), backend and tool. Use
`--event N` instead of `--pass` to cite a viewer event. `resolve` searches at
most four directory levels and 256 bundles under the directory, without
following links, and reports one of:

- **resolved** (exit 0): the verified bundle with the cited id and its native
  viewer artifact. Copies of that bundle resolve to the shallowest one and are
  listed. A note whose recorded fields disagree with the bundle is refused
  (exit 1).
- **missing** (exit 1): no bundle has the cited id. Bundles with the same World
  and target name are never resolved.
- **unverifiable** (exit 1): the cited bundle is present but its files changed.

Every result lists the bundles with the same World and target name as
`lookalikes`. Each one's `differs` names the fields whose values differ from the
cited capture, and the text output prints those fields beside the cited values.
Session and request count from one in each process, so two games often share
them; a field in neither list is equal and cannot tell the captures apart. In
`--json` output, `bundle` and `viewerArtifact` are relative to the searched
directory; the text output prints the full artifact path.

The lookup key is the bundle id. A process identifier alone is not unique: an
operating system reuses process numbers across restarts. Xcode and RenderDoc
show the native artifact's name, not the Ludus id, so open the artifact from the
path `resolve` prints. A viewer event number or pass name is the note author's
citation; the resolver checks the capture, not the event inside the native
trace. `test_capture_handoff.py` takes two hosted captures with the same World
and target name across a producer replacement, writes a fixture-owned note for
the second, moves the bundles and resolves the note in a fresh process. It also
covers a missing capture listed beside its lookalike with only its differing
fields, a changed capture, copies and a note whose fields were edited.

### Review the clustered-deferred exposure and texture fixture

Configure and build `tests/sdk_consumer/masked_prepass` as a standalone installed
SDK consumer with the [native SDK flags above](#delivered-g2-metal-adapter).
Its ordinary CTest checks Default/ZPrepass parity. For the opt-in capture trial,
pass the configured consumer build directory, the installed SDK's
`share/Ludus/LudusSdkManifest.json`, and a fresh export directory to the runner.

```sh
python tests/sdk_consumer/masked_prepass/verify_exposure.py \
  out/build/masked-consumer "$SDK/share/Ludus/LudusSdkManifest.json" out/exposure-review
ludus capture lookup out/exposure-review/index.json --camera center
ludus capture lookup out/exposure-review/index.json --exposure 1
ludus capture still-inspect out/exposure-review out/exposure-review/exposure.ppm
ludus capture compare out/exposure-review center-low center-high output.json \
  --sample 40 32 --reproduce --note out/exposure-review/investigation.json \
  --report out/exposure-review/review.html
```

The fixture stages the executable before launching it and removes the producer
directory before offline review. The two authored Default graph copies use the
same Reinhard curve and differ only in exposure. The index binds one frozen
fixture scene and graph family to four outputs. The capture bundle records the
actual native frame, cooked graph, the configured native program artifacts,
camera, mask bytes and their version, and the display output. Restore an omitted
index combination by restoring its bundle and original output reference.

The P6 RGB still embeds a small reference to the exact output and capture. If
its comment is stripped, supply `--sidecar out/exposure-review/exposure.still.json`
to `still-inspect`. The extent, encoding and RGB samples must still agree with
the recorded output. A swapped reference fails. Keep the reference and still in
the evidence directory beside the immutable capture exports.

The report compares the selected green channel in scene-linear units after
exposure and before display encoding. The fixture recovers those values from
the 8-bit readback by inverting the recorded transform. The deciding control is
a separately recorded tone-map bypass frame. Native replay is needed to inspect
the actual G-buffer and depth attachment at the captured resolve. The report
uses a fixed range of four times the recorded tolerance (±0.1 here). A manual
`--range` is displayed in scene-linear units, and omitting it restores the
recorded shared range. Reversing the pair reverses the sign. White marks zero,
striped colour marks clipping, and grey checkerboard marks unavailable samples.

To create a fresh capture of the recorded configuration from a clean consumer
build against the same SDK, run the same fixture with a fresh output path and
`--reproduce-from out/exposure-review/center-high`. The runner checks the saved
SDK, camera, exposure, fixture, graph and shader identities before comparing the
recaptured numeric sample. Missing recipe inputs leave the claim unresolved.

**When does the sample distinguish exposure from an emissive edit?**
Static review of the [offline check](../../scripts/python/ludus_tools/capture_evidence.py)
shows that it tests each output against its bypass value times exposure.
The [fixture](../../tests/sdk_consumer/masked_prepass/verify_exposure.py)
requires black at (0, 0) in both frames. A note pointing there can satisfy
both equations because zero times either exposure is zero, even when
`--sample` points to the green patch. Such a match gives no evidence that
exposure caused the patch to brighten.

For the investigation in [#1260](https://github.com/The-Ludus-Project/Ludus/issues/1260), use the same pixel in the two recipes,
the note and the command. At (40, 32) in the center view, the expected green signal before
display rises from 0.5 to 1 as exposure goes from 1 to 2. Require the bypass
values to agree within the recorded tolerance (0.025), each output to
match its prediction within that tolerance, and the predicted and observed
changes to have the same sign and exceed twice the tolerance in magnitude.
Reversing the pair should reverse the sign. A dark or saturated sample,
unchanged exposure, a changed bypass outside tolerance or mismatched
coordinates leaves the explanation unresolved. Use the
[emissive edit](#distinguish-an-emissive-edit-from-an-exposure-edit) as a
control. A repeat at the same exposure can still establish repeatability.

On Linux, pass the RenderDoc launcher with repeated `--launcher=...` arguments,
or start the standalone producer under the existing [G3 launch setup](#delivered-g3-renderdoc-contract-and-replay).
Use the same scope and attachment inspection model as G3 for off-tree replay:

```sh
LUDUS_RENDERDOC_CAPTURE_DIRECTORY="$PWD/out/exposure-review" \
  qrenderdoc --python tests/sdk_consumer/masked_prepass/verify_exposure_replay.py
```

Run this command from the checkout root. RenderDoc 1.47's embedded Python
does not inherit `PYTHONPATH`, add the startup script's directory or define
`__file__`. The replay helper handles that startup environment and writes
failures to the command's error log before exiting. For helpers staged outside
the checkout, set `LUDUS_G5_HELPER_DIRECTORY` to their directory and install the
host tooling package into that same directory; keep `verify_exposure.py` beside
`verify_exposure_replay.py`. The evidence directory itself needs no producer
checkout or build outputs.

`renderdoc-replay.json` records actual draw events, the EmissionCoverage slot
and depth samples, the resolve's read of EmissionCoverage and the matching
display export. The texture trials retain both native frames with the updated
mask or unchanged control. `resource-updates.json` records frame identities,
attachment bytes, native alias counts, repeated native payload hashes and
process wall time. The report and index can be reviewed with the debugger
closed. Viewer source stepping and
reviewer tasks still require separate observations.

`disclosure.json` inventories synthetic markers in the native bytes and the
declared attachments. The fixture keeps a copy of the exact native trace with
the producer receipt omitted. A missing raw byte match inside a proprietary
trace leaves that marker unverified. For the internal project handoff and the
minimal external reproducer, record what the reviewer expects to be visible
before opening each export. Inspect the actual native viewer and record source
visibility, resource pixels, and replay independently for both exports.

### Distinguish an emissive edit from an exposure edit

Start with an ordinary, configured and built masked-prepass SDK consumer.
Run the material trial before using that build for the shader revision trial.

```sh
python tests/sdk_consumer/masked_prepass/verify_capture_edits.py material \
  out/build/masked-consumer "$SDK/share/Ludus/LudusSdkManifest.json" out/material-trial
```

Give the reviewer only `out/material-trial/review`. Compare `baseline` with
`capture-a` and `capture-b` at (40, 32) in the 96 × 64 display export. The
two intervention names are randomized. Identify the earliest changed input
for each brighter patch and verify that both restored captures match baseline.
Record the observed values, time, assistance and any unavailable intermediate
before opening the producer's `producer-results.json` answer key. Run
`verify_capture_edits.py check-material PATH/TO/review` to repeat the numeric
diagnosis from the relocated evidence alone.

Each bundle includes the saved material values, graph, a separate tone-map
bypass readback and the native frame. On Linux, use the replay command above
with `LUDUS_RENDERDOC_CAPTURE_DIRECTORY` set to the relocated `review` directory
and `LUDUS_RENDERDOC_CAPTURE_TRIAL=material`. It checks the patch and background
in EmissionCoverage and depth, the resolve shader and its bound exposure
(`deferredView.Options.z`), and the full display readback.

### Reopen a captured shader revision after a helper edit

Use a dedicated masked-prepass build. The runner configures and rebuilds it
twice, leaving the second helper at the same authored path in the build.
The staged binary executes each revision before the detached checks begin.

```sh
python tests/sdk_consumer/masked_prepass/verify_capture_edits.py revisions \
  out/build/masked-consumer "$SDK/share/Ludus/LudusSdkManifest.json" out/revision-trial
```

Relocate `out/revision-trial` and run
`verify_capture_edits.py check-revisions PATH/TO/revision-trial`. Open the native artifacts named in
`revisions.json` relative to their respective `first` and `second` bundles.
Inspect the Deferred/Lighting draw at (40, 32). The first helper routes the
green patch to red and the second routes it to blue. Both retain the program,
entry and authored source path. The report binds the checked pixels to the
captured frame, graph generation, artifact, authored text and package source
map. It includes the diagnostics from substituting the newer map into a copy
of the first bundle and from removing the matching map. On Metal the fixture
also checks for the exact generated shader in the native trace. Record viewer
source display, executable stepping and replay separately. For Linux replay,
set `LUDUS_RENDERDOC_CAPTURE_TRIAL=revisions` and point the same replay command
at the relocated revision trial. To return this dedicated build to the ordinary
graph, configure it with `-DLUDUS_SDK_CAPTURE_LIGHTING_SOURCE=` and rebuild.

### Delivered G4 editor capture controls

The first G4 slice covers the editor's own viewport. **Tools > Capture GPU
Frame** and the Profiling window's **Frame capture** group share one
`GraphicsCaptureController` (`apps/editor/src/graphics_capture_controller.cpp`)
on the GUI thread, which also owns the viewport device. The
[user workflow](../development/editor-workspace.md#capture-a-gpu-frame-for-xcode-or-renderdoc)
describes the controls.

- **Targets.** Each target has a role, a producer identity and a generation.
  **Editor scene viewport** is the editor's process ID and the viewport's device
  serial, which grows with every admitted device. A game playing in the World
  viewport is listed with its process ID as a separate, unavailable target whose
  reason names the standalone fallback. Each target shows its backend, tool and
  `GetGraphicsCaptureCapabilities` result before arming, and an unavailable one
  names its repair, such as the `MTL_CAPTURE_ENABLED=1` relaunch.
- **Selection.** A selection is kept by role, producer and generation. When the
  listed target of that role has another producer or generation, or is gone,
  Capture is refused with the old and new identities, and nothing is written.
  A selection never moves to another process or device session. Until the user
  picks a target, the panel follows the current editor viewport, so the
  capability row always shows the device that would be captured. The list
  refreshes when the viewport admits a device, and a pick selects the entry as
  it is listed at that moment, so a list shown while a World was still opening
  never selects the earlier generation.
- **Requests.** Capture makes a fresh `out/captures/<uuid>/` directory in the
  project and passes the target to `RequestGraphicsCapture` as
  `GraphicsCaptureRequest::Target`. A request made while the device has a frame
  open waits for the frame boundary, up to about two seconds. A device replaced
  before admission fails the request. A hosted or standalone game's request is
  captured on the game's device, so the viewport's device stopping, as Play does
  for a standalone window, leaves it pending. After admission the controller polls
  `GetGraphicsCaptureReport`, which carries the target. Its status shows the
  requested and captured frames, skipped frames and the artifact path, or the
  error, its repair and any preserved partial artifact.
- **Manifest.** Version 3 (now 4) records `targetRole`, `targetName`, `producerIdentity`,
  `surfaceGeneration` and the edited `world` path. The RHI rejects target text
  that is unterminated, not UTF-8 or holds a control character.
- **Results.** **Open in Viewer** opens the artifact with its registered
  application: the `.gputrace` bundle, or the one `.rdc` in a `.renderdoc`
  bundle. **Reveal Capture** shows the directory. A failed or cancelled request
  keeps the previous completed result. An empty request directory is removed.
- **Publication.** Capture does not touch viewport publication, so a failed or
  cancelled request keeps the last drawable view.
- **Exclusion.** A Perfetto recording and a capture exclude one another, each
  with its reason.

`ludus_editor_tests` covers target listing, refusal without writing, replaced
and missing targets and the profiling exclusion. On macOS,
`ludus_editor_graphics_capture` runs the `[.graphics-capture]` case with
`MTL_CAPTURE_ENABLED=1`. It captures a real offscreen viewport, checks the
manifest's target, cancels an armed request, and then replaces the device to
check that the old selection is refused and a fresh one captures the new
generation.

The second slice is the game's side of a hosted-game capture, described in
[Hosted capture](editor-gui-systems.md#hosted-capture). The editor asks over the
hosted-window channel; `rhi::HostedGraphicsCapture` in the game arms the capture
on the game's own device, writes into the editor's request directory and reports
progress. The captured frame's hosted generation and Present sequence reach the
report and the manifest. The World-demo game, the built-in first-person player
that Play in the viewport runs, and the RHI test producer attach the bridge. On macOS, `ludus_rhi_hosted_surface_tests` captures the test
producer through Metal's capture layer and matches the captured Present
sequence with the frames the consumer received.

The third slice routes the editor's controls to the game. Play gives the game
the project's capture root, and Metal's capture layer when **Enable GPU capture
in Play** is on. The Frame capture group lists the game by process and Play
session from its answer to a Query, and sends Capture and Cancel over the
channel. A capture pending for a game that quits or is replaced ends with the
reason and is never redirected. See [Hosted capture](editor-gui-systems.md#hosted-capture)
and the [user workflow](../development/editor-workspace.md#capture-the-game-playing-in-the-viewport).

Built-in Play in the viewport runs the first-person player, which answers the
editor's requests through the same bridge and names itself "First-person
player". It records the World it plays, as the prepared snapshot's
project-relative `source`, in its hosted and standalone manifests.

The hidden macOS editor case `[.play-hosted-capture]` runs the G4 acceptance
steps through the real editor and Play path, choosing each target in the Frame
capture list as an author does:

1. It captures the World viewport while it moves the camera, resizes the window
   and moves the spawn, then checks that the viewport presents the edited World.
2. It plays in the viewport and captures the player. The manifest must name the
   player's process, the World and the Present sequence the editor received. It
   then captures the editor compositor as the control.
3. It stops Play with the player still selected. Capture is refused because the
   player is no longer running, and nothing is written.
4. It plays again. Capture refuses the earlier selection because its player was
   replaced, and a fresh selection captures the new player.
5. It stops Play while a capture of the player is pending. The capture either
   completes for that player or ends with a reason, and the last result stays.
6. It captures in a standalone window and checks the standalone manifest.

After each step that stops a device or a game, the World viewport must present
again. Run the case on screen, with Metal capture enabled in the editor, on a
copy of a project: it writes the copy's `ludus.start.json` and captures into its
`out/captures/`. `LUDUS_PLAY_CAPTURE_OUTPUT` is optional and saves each step's
manifest fields and status as JSON:

```sh
cd out/build/macos-clang-development
MTL_CAPTURE_ENABLED=1 QT_QPA_PLATFORM=cocoa LUDUS_LUSLC=$PWD/tools/luslc/luslc \
LUDUS_PLAY_CAPTURE_PROJECT=/path/to/project-copy \
LUDUS_PLAY_CAPTURE_WORLD=<Starting World, relative to the project> \
LUDUS_PLAY_CAPTURE_SPAWN=<First Person Player key> \
LUDUS_PLAY_CAPTURE_OUTPUT=/path/to/record.json \
./apps/editor/ludus_editor_tests '[.play-hosted-capture]'
```

The fourth slice captures the editor compositor: one Qt Quick frame of the
editor window, which samples the viewport's and a hosted game's images but not
the game's draws. Qt Quick runs its basic render loop on the GUI thread, which
also owns the viewport's device, and renders on that same native device.
`rhi::RequestExternalFrameCapture` arms a capture of the next *external frame*.
The caller brackets that frame with `rhi::BeginExternalCaptureFrame` before the
external renderer creates its command buffers and `rhi::EndExternalCaptureFrame`
after it commits them. The device's own frames neither start, skip nor end such a
request; a viewport frame drawn inside the bracket is part of the capture. The
manifest's `captureScope` is `external frame on the device`, and the requested and
captured frames count external frames. The shared-device viewport brackets every
Qt frame from `QQuickWindow::beforeFrameBegin` and `afterFrameEnd` through
`RenderPreview::BeginCompositorFrame`/`EndCompositorFrame`, and schedules a Qt
frame while a compositor capture is armed. **Editor compositor** is listed beside
the editor viewport with the same process and device session, and is unavailable,
with the reason, when the viewport is drawn by readback rather than by Qt on the
GPU. `ludus_rhi_lifecycle_tests` covers the external bracket with the controlled
adapter; `ludus_rhi_metal_capture_tests` captures a Metal command buffer submitted
outside the RHI on the session's queue; and the editor's hidden
`[.graphics-capture]` case captures a bracketed frame from the editor's controls.

The fifth slice is the standalone fallback, for a game in the viewport that cannot
be captured or replayed there. **Capture in Standalone Window** in the Frame
capture group creates a request directory under `out/captures/` and plays the
project's starting World in its own window, never in the viewport. The Play
launch adds `--capture-next-frame <directory>` after the first-person player's
own arguments and starts it with `MTL_CAPTURE_ENABLED=1` (`capture_next_frame`
in the tool request, accepted only for `play_world` without a hosted window).
This is the request contract of capture-aware SDK applications. The player
arms the capture once the World first presents, so the captured frame is the
frame after the first playable one, and names the target Standalone with its
process identifier and "First-person player". It exits once the capture
finishes, successfully only when the manifest is published. The editor reads
the manifest, or, when the Play job ends without one, reports the failure and
points to the player's log in Output. Cancel stops the Play job. A launch Play
refuses, such as one without a Play start, ends the capture with Play's reason.
`test_editor_tool.py` checks the player's arguments and environment and the
request validation; the editor's `[standalone]` case drives the request, a
published manifest, a launch without a capture, a refusal and cancellation.

The sixth slice adds [handoff notes](#hand-off-a-capture-finding) that find one
capture finding again after its bundles move, without resolving to another capture
with the same name.

#### G4 capture review on macOS

To inspect a game's draws, capture the hosted player. In the
[G4 acceptance run](https://github.com/The-Ludus-Project/Ludus/issues/1259#issuecomment-7449677554)
on 2026-12-05 (Metal, Apple M5), Xcode showed the terrain draw under
`Main/raster/draw` in the player's trace. The compositor trace showed one Qt
draw sampling the player's image. The viewport presented the edited World
after navigation, resize and a spawn edit. When the selected player stopped
or another player replaced it, the editor refused capture and asked the
author to select a target again.

An independent reviewer agent received only the note, the relocated bundles
and the documentation. Both player traces had the same filename and pass.
`ludus capture resolve` used the bundle ID to find the cited player and frame.
With that bundle removed, it returned `missing` even though the other trace
was still present. The reviewer could verify the frame's identity but flagged
an unverified claim about pass order in the note.

[Issue #1259 closed after promotion](https://github.com/The-Ludus-Project/Ludus/issues/1259#issuecomment-7586573324)
of the fixes in [#2942](https://github.com/The-Ludus-Project/Ludus/pull/2942).
Other backends and installed-SDK replay require their own evidence.

### Compare a missing draw with a rejected mask

For [#3854](https://github.com/The-Ludus-Project/Ludus/issues/3854), the
[missing-mesh investigation](../development/editor-workspace.md#diagnose-a-missing-mesh-in-a-vulkan-capture)
uses two edits to the same scene. The red panel and green backing have
different index counts. A green pixel alone cannot tell you which edit was
made.

On a Mac with a display, build the Development Editor with native preview,
`ludus_editor_tests`, `ludus_first_person_player` and `luslc`. From the source root,
run the following command with a fresh output directory. Leave the mouse
and keyboard idle during Play.

```sh
build="$PWD/out/build/macos-clang-development"
LUDUS_LUSLC="$build/tools/luslc/luslc" python3 apps/editor/tests/capture_missing_mesh.py \
  "$build/apps/editor/ludus_editor_tests" out/mesh-comparison
```

The runner imports a glTF into disposable copies of the first-Play World.
It keeps the floor, sun and unrotated entrance spawn, fixes the viewport
widget and uses Play's finite projection. It captures the selected World,
then requests the player's own frame through the hosted channel. If hosted
replay fails, record the viewer error and repeat with `--standalone` and
another output directory. The separate window can have a different extent.
Compare the three controls within one route.

Give the reviewer only `review/`. Keep the projects, original manifests and
`key.json` with the operator. Before reading the key, the reviewer should:

1. Verify each bundle with `ludus capture verify`. Record its ID, World,
   target role, producer identity and captured frame. For hosted Play, record
   the generation and Present sequence too.
2. Open a copy of the returned trace in Xcode. Inspect `Main/raster/draw` →
   `Deferred/Material`. Find the triangle by its indices and input positions,
   even if it changes draw order. Check its clip positions, viewport, scissor,
   cull mode, sampled alpha and mask threshold. Inspect all draws before
   reporting an omission.
3. Record the center depth after material rendering and color after lighting.
   Classify each frame and cite the draw or explain its absence. Compare with
   the key only after recording all answers. Reject a comparison if the
   projection, extent, lighting or graph changed between controls.

#### Metal observations

On 2026-12-23 the Development run used a physical Apple M5, macOS 26.6
(25G72), Metal 373.7 and Xcode 27.3 (27C47). The focused test linked
Editor and player build inputs from `104343cee8835a1c0c78d01f513c6b762380ad91`.
The Editor default and Play raster packages shared graph generation
`3d08fe9b8e74149fec820a8979bde7ed2fa3b19078b235b6b746228d3a22547b`.

The foreground is a single instance with UInt32 indices `0, 1, 2`.
Its mesh positions are `(-0.8, 0.9, -2)`, `(0.8, 0.9, -2)` and
`(0, 2.4, -2)` in metres with an identity placement. The green quad at
Z = −4 and the floor each have six indices. Both authored panel materials
use glTF `MASK` with alpha 0.5. At the low threshold the
[cooker](https://github.com/The-Ludus-Project/Ludus/blob/104343cee8835a1c0c78d01f513c6b762380ad91/modules/content/scene_cook/src/importers/best_effort_import.cpp#L721)
can prove every texel survives and selects opaque coverage. Raising the
threshold enables the discard path. In that draw the red texel's alpha
128/255 is below 0.75. The panel then contributes neither depth nor color.

The eye was at (0, 1.6, 0) looking down −Z with a 45° vertical field of
view, near 0.05 m and far 10,000 m. The directional sun kept intensity 3
and rotation (−50°, 30°, 0°). The 64 bytes of mesh-to-clip rows for the
backing matched across all six frames and matched the panel whenever
present. Multiplying those rows by the positions from the 80-byte vertex
stream gives clip coordinates (rounded)
`(−1.30971, −1.68995, 0.04999025, 2)`,
`(1.30971, −1.68995, 0.04999025, 2)` and
`(0, 1.93137, 0.04999025, 2)`. The triangle covers the center of the
1280 × 868 viewport. Metal sets culling to `None` for these draws.

The table pairs each shuffled directory with its verified bundle ID prefix.
All six version 4 manifests name `panel.world.json` with zero skipped frames.
Editor surface generation was 1. The hosted frames came from the first-person
player. Draws list index counts in submission order in `Deferred/Material`.

| Directory | Bundle ID prefix | Producer | PID | Frame | Hosted generation / sequence | Draws | Blind finding |
| --- | --- | --- | ---: | ---: | --- | --- | --- |
| `53386bb0` | `78b39f7db93b` | EditorViewport | 40745 | 3 | — | 6, 3, 6 | Visible |
| `4459bfe7` | `575808e677d4` | HostedProducer | 40982 | 4 | 2 / 4 | 6, 3, 6 | Visible |
| `0034b095` | `f0f85c5c36f0` | EditorViewport | 41110 | 3 | — | 6, 6, 3 | Discarded |
| `ed5366fe` | `3f51c606c3d5` | HostedProducer | 41416 | 6 | 2 / 6 | 6, 6, 3 | Discarded |
| `4a5ef561` | `3c472362943b` | EditorViewport | 40038 | 3 | — | 6, 6 | Omitted |
| `d3a8305b` | `8802d84f5074` | HostedProducer | 40523 | 6 | 2 / 6 | 6, 6 | Omitted |

For the measurements, local instrumentation recorded indexed calls and
bound bytes, then used Metal blits to read pixel (640, 434) from stored
attachments in the same command buffer. The runner leaves these extra
copies out. Inspect the corresponding attachments in Xcode to repeat the
comparison. Both producers gave the following results.

| Control | Authored cutoff | Shader mask | Reverse-Z depth after material | RGBA8 after lighting |
| --- | ---: | --- | ---: | --- |
| Visible | 0.25 | Off | 0.024995126 | 248, 77, 77, 255 |
| Discarded | 0.75 | On | 0.012495062 | 77, 248, 77, 255 |
| Omitted | — | No panel draw | 0.012495062 | 77, 248, 77, 255 |

A separate agent with only the anonymous bundles identified all six
producers, frames and causes before seeing the key. It inspected the
manifests, Metal draw records, buffers, shader and textures statically.
The two missing cases are indistinguishable at the sample. Only the omitted
case lacks the submission. The trace alone cannot say why a producer left
a mesh out. Inspect the selected World and extraction to answer that.

An earlier rehearsal also covered standalone Play. Xcode replayed a
detached copy of hosted frame 4 (PID 20445, directory `6c9dac12`).
Under `Main/raster/draw` → `Deferred/Material`, calls 31 and 53 drew
six indices each. Calls 71–74 showed no culling, solid fill and full
viewport and scissor. Call 75 drew one indexed triangle. That rehearsal
used a 1356 × 934 viewport and automatic Editor clipping planes, so it
establishes hosted replay only. The fixed comparison above uses separate
traces. Raw traces and manifests stay with the operator. See the separate [Vulkan selected-World evidence](#physical-vulkan-editor-evidence).
This run makes no D3D12 or WebGPU claim.

### Pair an Editor World capture with the staged SDK graph

Build `ludus_editor_tests` with native preview support. The runner imports a
single emissive patch into a temporary World and submits the **verified SDK
runtime package** through the selected World's viewport. It reads the green
emission from the SDK World. Pass `--emission 0.75` to require the brighter
material. Use a fresh destination for each run.

On macOS, capture one verified SDK bundle with Metal. The runner checks for
the exact generated MSL payload in the native trace.

```sh
python tests/sdk_consumer/masked_prepass/verify_editor_viewport.py \
  out/build/macos-clang-development/apps/editor/ludus_editor_tests \
  out/exposure-review/center-high out/editor-exposure
ludus capture verify out/editor-exposure/bundle
```

#### Linux selected-World capture and detached replay

Use the [headless Vulkan capture route](#delivered-g3-renderdoc-contract-and-replay).
Build both the SDK and the Editor with `LUDUS_PLATFORM_ENABLE_WAYLAND=OFF`.
The Editor uses Qt offscreen readback. The stock RenderDoc viewer runs over
XWayland on the tested Wayland desktop. This check excludes swapchain
presentation, hosted Play and the [Wayland capture layer](#wayland-vulkan-annotation-capture).

Start with the pinned compiler, dependencies, shader tools, Qt and a matching
[installed SDK](../development/project-sdk-workflow.md). Register RenderDoc's
Vulkan layer for the capture process. These commands use Bash, an SDK prefix
in `SDK`, and the official RenderDoc 1.47 distribution under `out/`. Replace
the Intel ICD path when testing another GPU.

```bash
export PATH="$PWD/out/host-tools/venv/bin:$PATH"
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/intel_icd.json
rd="$PWD/out/renderdoc_1.47/bin"
tools="$PWD/out/shader-tools"
fixture="$PWD/tests/sdk_consumer/masked_prepass"
build="$PWD/out/build/linux-clang-development"
consumer="$PWD/out/build/masked-consumer"
manifest="$SDK/share/Ludus/LudusSdkManifest.json"
shaders=(-DLUDUS_SLANG_COMPILER="$tools/slang/bin/slangc"
         -DLUDUS_SPIRV_VALIDATOR="$tools/spirv-tools/usr/bin/spirv-val"
         -DLUDUS_SPIRV_CROSS="$tools/spirv-cross/bin/spirv-cross")
cmake --preset linux-clang-development -DLUDUS_BUILD_EDITOR=ON \
  -DLUDUS_EDITOR_RENDER_PREVIEW=ON -DLUDUS_WARNINGS_AS_ERRORS=ON \
  -DLUDUS_PLATFORM_ENABLE_WAYLAND=OFF -DLUDUS_SLANG_ROOT="$tools/slang" "${shaders[@]}"
cmake --build "$build" --target ludus_editor_tests
cmake -G Ninja -S "$fixture" -B "$consumer" -DCMAKE_CXX_COMPILER=clang++-23 \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_PREFIX_PATH="$SDK" "${shaders[@]}"
cmake --build "$consumer"
ctest --test-dir "$consumer" --output-on-failure
```

Capture the ordinary graph before running the revision trial, which changes
the consumer build. Use fresh SDK bundles that include the resolve layout.
The material runner randomizes the intervention names and includes two restores.

```bash
launch=(--launcher="$rd/renderdoccmd" --launcher=capture --launcher=--wait-for-exit)
python3 "$fixture/verify_exposure.py" "$consumer" "$manifest" out/exposure "${launch[@]}"
python3 "$fixture/verify_capture_edits.py" material "$consumer" "$manifest" out/material "${launch[@]}"
python3 "$fixture/verify_capture_edits.py" revisions "$consumer" "$manifest" out/revisions "${launch[@]}"
mkdir out/editor-captures
for trial in exposure material revisions; do
  inputs="out/$trial"
  if [ "$trial" = material ]; then inputs="$inputs/review"; fi
  python3 "$fixture/verify_editor_viewport.py" "$build/apps/editor/ludus_editor_tests" \
    "$inputs" "out/editor-captures/$trial" --trial "$trial" "${launch[@]}" || exit 1
done
```

Move the Editor evidence away from the build. Each bundle includes the
World and imported glTF, runtime and resource map, resolve artifact and
source map, SDK sample, viewport still and native capture. Replay needs the
[same helpers and host tooling](#review-the-clustered-deferred-exposure-and-texture-fixture)
plus `verify_editor_viewport.py`. No SDK bundle or project tree is needed.

```bash
mv out/editor-captures out/detached
for trial in exposure material revisions; do
  QT_QPA_PLATFORM=xcb LUDUS_G5_HELPER_DIRECTORY="$fixture" \
    LUDUS_RENDERDOC_CAPTURE_DIRECTORY="$PWD/out/detached/$trial" \
    LUDUS_RENDERDOC_CAPTURE_TRIAL="editor-$trial" \
    "$rd/qrenderdoc" --python "$fixture/verify_exposure_replay.py" || exit 1
  test -s "out/detached/$trial/renderdoc-replay.json" || exit 1
done
```

The manifest binds the Editor PID, viewport device generation, World path
and captured Ludus frame to the trace. The test resubmits the accepted
camera after arming and checks the submitted runtime digest. The P6 still
comes from a stable neighbouring frame. Replay compares the captured display
export with that still, then checks the centre patch against the SDK sample
within two 8-bit channel values. Camera, geometry and extent differ between
the two producers.

Inspect `renderdoc-replay.json` for material and resolve events, attachment
samples, the actual `deferredView.Options.z` exposure, and the hash of the
SPIR-V bound at the resolve draw. The SDK retains authored LUSL alongside
the lowered Slang input for the default resolve. Both edited helpers use
the same Slang path. RenderDoc's embedded source file count and executable
stepping are separate observations.

#### Physical Vulkan Editor evidence

On 2026-12-29, all nine captures from
[the tested fixture](https://github.com/The-Ludus-Project/Ludus/commit/84108c1d3d8efb5c65bc6816478ad960e9896fda)
replayed after relocation on Intel UHD Graphics 620 (WHL GT2, 8086:3ea0),
Mesa ANV 26.2.4-1ubuntu1~26.04.1, Ubuntu 26.04.1 LTS and Qt 6.10.2.
The official Linux RenderDoc 1.47 build
`b0e1370309f7d7bf986a73830446ca39d9b8c1fd` captured offscreen and replayed
over XWayland using the commands above. The local Development build used
Clang/LLD 23.1.4, CMake 3.29.6 and `-DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O0 -g0 -DNDEBUG"`.
The installed SDK was built at `7873a13fb6cc2d3b0430999cf3c677999eeacbfb`.
The final Editor build included the fixture fix on top of `aa5212123`, the
revision embedded at configure time. The fixture disables automatic live
builds so a delayed build of the default document cannot replace the SDK graph.

Each process captured Ludus frame 2 of `patch.world.json` on viewport
surface generation 1. At (225, 304) in the 450 × 608 export, event 31
wrote the green emission and reverse-Z depth 0.00005884951679. Event 53
sampled those attachments, exported matching D32 depth and resolved the
colour. At (0, 0) emission, depth and display remained zero. Every RGB byte
matched the corresponding still. Both restores matched the full baseline.
The [replay records](../development/evidence/vulkan-editor-3117.json)
give the producer PIDs, SDK and Editor capture IDs, executed shader hashes,
graph generations, resource IDs, latencies and bundle sizes. Latency runs
from the capture request until the controller finishes and includes native
trace finalization. It does not measure GPU frame time.

| Trial | Green emission | Bound exposure | Display RGB | Request ms |
| --- | ---: | ---: | --- | ---: |
| Centre low | 0.5 | 1 | 0, 156, 0 | 200 |
| Centre high | 0.5 | 2 | 0, 188, 0 | 225 |
| Baseline | 0.5 | 1 | 0, 156, 0 | 240 |
| Capture A | 0.5 | 2 | 0, 188, 0 | 270 |
| Restore 1 | 0.5 | 1 | 0, 156, 0 | 443 |
| Capture B | 0.75 | 1 | 0, 175, 0 | 222 |
| Restore 2 | 0.5 | 1 | 0, 156, 0 | 216 |
| First helper | 0.5 | 1 | 156, 0, 0 | 243 |
| Second helper | 0.5 | 1 | 0, 0, 156 | 229 |

| First helper, `color.grb` | Second helper, `color.rbg` |
| --- | --- |
| ![Red patch in the selected World](../development/evidence/vulkan-editor-3117-first.png) | ![Blue patch in the same view](../development/evidence/vulkan-editor-3117-second.png) |

Both helpers kept the path `main_shaders/lighting.slang` and the same
`DeferredLighting` program. The executed fragment hashes started with
`209765dcd172` and `03951803deed`. A control repacked the first trace with
the second shader, source, map and expected shader hash. Bundle integrity
passed, then replay rejected the bound module. RenderDoc reflection reported
zero embedded source files for all nine draws. Authored text is available
in the bundles. Native source display and executable stepping remain
unverified. This automated check leaves independent diagnosis to
[#1260](https://github.com/The-Ludus-Project/Ludus/issues/1260).

## Shader artifacts and performance interpretation

Keep generated MSL/SPIR-V/WGSL, entry points, source/include identity, compiler
versions/options, reflection and hashes with the existing shader artifact owner.
Capture manifests reference that identity instead of creating a competing shader
cache. Preserve required source/debug sidecars for the lifetime of a saved
capture, with explicit packaging and pruning behavior.

Shader-debug mode preserves source/debug information and uses the appropriate
optimization policy; performance mode retains representative optimization and
useful names/symbols. Record the mode and any unavailable source mapping.
Generated MSL display does not prove original Slang stepping. Verify vertex,
fragment and compute source visibility, then qualify stepping separately.
On Windows, match the DXIL and shader debug information to the captured shader
revision and reopen the capture away from the build tree. Record which source
PIX displays and which statements it can step through. The executable and game
DLL PDBs serve the host debugger. Shader source inspection needs debug
information from the shader build. The
[G5 DXIL qualification](https://github.com/The-Ludus-Project/Ludus/issues/1260)
tracks authored LUSL source mapping for the Editor and installed-SDK player.
[Microsoft PIX shader PDB resolution](https://devblogs.microsoft.com/pix/using-automatic-shader-pdb-resolution-in-pix/)

For a render graph, use `ludus render-graph build --shader-debug` with a separate
build output directory. Each `stage.json` records the requested debug-information
level and optimization setting. The Slang CLI and native worker use standard
debug information for that request and retain the same default optimization
level as the ordinary build. The request participates in the artifact cache
identity. Use the published stage digest and matching files when building the
producer receipt. A debug-information request does not guarantee the target
emitted symbols or that the viewer can step authored LUSL. [Slang command-line options](https://docs.shader-slang.org/en/stable/external/slang/docs/command-line-slangc-reference.html)

#### Qualify the SDK shader debug fixture

Build `tests/sdk_consumer/shader_debug` as a standalone project against the
installed SDK. Run `qualify.py` with the pinned `ludus-shader-worker`, the built
fixture executable and a fresh output directory. On Windows x64 pass
`--target dxil --dxc-dump PATH_TO_DXC_EXE`, where the compiler executable is
beside the pinned `dxcompiler.dll` and `dxil.dll`. On macOS pass
`--target metal --metal-capture` to retain three detached native captures.

All three builds use the same worker and default optimization policy. The SDK
fixture stages its executable separately and verifies two GPU invocations
produce 5 and 13 for inputs 3 and 5. The fixture source has a live input, an
unused local, and two authored call sites of one helper. The report records the
emitted listing, debug chunks, statement and source-text evidence separately
from viewer observations. The Windows check requires a signed executable DXIL
container for every variant, an embedded ILDB only in the debug variant and an
authored file and executable statement location in the debug listing.

In Xcode or PIX, select both invocations in the matching capture. Record source
text visibility, the live and eliminated local values, and whether the selected
statement was executed or skipped. Inspect the listing for an explicit branch
and the two call sites before interpreting a stepping result. Record an intact
branch or an indistinguishable inline context as a qualification limit. Repeat
from the Editor or hosted producer when its capture path is available. The SDK
executable takes a precompiled artifact and does not link the shader worker.

### Preserve Vulkan validation evidence separately from replay

On an admitted Linux/Vulkan profile build `tests/sdk_consumer/shader_debug`
against the staged SDK. Run `qualify.py` under the G3 launch setup with
`--target spirv --spirv-dis PATH_TO_SPIRV_DIS --renderdoc-capture`. Then launch
the diagnostic trial from a separate shell session with the ordinary
debug-off variant directory as its capture input:

```sh
python tests/sdk_consumer/shader_debug/validate_vulkan.py \
  "$WORKER" "$PRODUCER" out/shader-debug/off out/vulkan-validation \
  --vulkaninfo "$VULKANINFO"
```

The trial requests GPU-assisted validation for separate child processes. The
valid shader uses a bound two-word range. The diagnostic shader attempts one
third-word write through that range while the same owned buffer has four words
of backing storage. The report retains separate valid and diagnostic logs,
the `vulkaninfo` loader, device and layer inventory, the instrumentation
settings, and both shader digests. The capture manifest supplies its adapter,
driver and original native frame identity. `--disabled` records a disabled
control. An unavailable layer or missing expected diagnostic stays explicit.
The exporter binds this evidence to the original ordinary trace. Open that
trace separately to verify replay and source provenance without validation
instrumentation. [Khronos GPU-assisted validation configuration](https://github.com/KhronosGroup/Vulkan-ValidationLayers/blob/main/docs/gpu_validation.md)

Frame debuggers can perturb scheduling and replay workloads. Reproduce an image
defect there; validate performance conclusions on representative optimized runs
with appropriate timing/profiling tools. Shared names connect those workflows
without conflating their data or completion conditions.

## Perfetto recording in the editor

Provide a small Profiling tool window and a Record/Stop action available from
the Tools menu and shared command catalogue. This is capture control plus a
summary; detailed timelines remain in Perfetto. The
[profiling architecture](profiling-final.md#basic-gpu-timing-for-perfetto) owns
sample semantics, clocks, buffering and export. It is independent of the vendor
capture state machine above and works without RenderDoc or Xcode running.

| Control | Contract |
| --- | --- |
| Mode | CPU, GPU or Both; show effective build/device capability and reasons for unavailable choices. Freeze selection during recording/finalization. |
| Target | Editor process, editor scene viewport or hosted game producer, with explicit process/device scope. Start with the local editor and its scene viewport. |
| Record and Stop | One shared action whose label, enabled state and checked state agree in menu, toolbar, tool window and shortcut. Stop ends admission and starts bounded finalization. |
| Automatic stop | Optional duration or submitted-frame limit, with a finite configured memory budget. Skipped viewport frames do not count as submitted GPU frames. |
| Status | Idle, Arming, Recording, Finalizing, Complete, Cancelled or Failed; elapsed recording time, requested/effective sources, sample coverage and export errors. |
| Summary | Available GPU sample count and clearly scoped frame-duration statistics; CPU trace health. Missing/pending timings are unavailable, never zero. |
| Result | Save/reveal the trace, open in Perfetto explicitly, and retain the previous successful result if another recording fails. |

Ctrl+Alt+F9 is the shared Record/Stop action in the native editor command
catalogue, in every keymap profile (F9 itself toggles a breakpoint when a code
editor has focus; the resolution was decided 2026-11-03, see the code-editor
decision log). Its native key label appears in the existing Keyboard Shortcuts
UI. Future shortcut overrides follow the editor's shortcut policy. The shortcut uses the last
configured mode and target
and never starts a second recording while Arming or Finalizing. Opening the tool
window exposes configuration before the first recording. Menu access remains
available on Macs whose function keys require Fn, and typing/IME/viewport input
behavior must pass the existing interaction acceptance.

CPU means instrumented thread scopes in the target process, not statistical CPU
sampling or a viewport-only filter. GPU means the selected device/queue workload,
not all graphics work on the machine. Both combines those sources in one trace
with frame IDs and the declared clock relationship. Do not label the editor
compositor or a command-buffer total as time for one scene pass.

CPU-only recording does not request new GPU timing samples. GPU-only recording
does not enable ordinary CPU scope collection; it retains only GPU data and the
minimal frame/session metadata needed to interpret it. Existing viewport Stats
can independently request timing, but one sampler fans completed results to its
consumers. Hiding Stats must not stop an active recording, and opening Stats must
not steal its pending probe. Repeated polls of a terminal result emit it once.

Arming checks every requested source and reserves buffers before collection.
Both fails explicitly if either requested source is unavailable, with an action
to choose a supported mode; it never silently produces a CPU-only trace. A
disabled profiling build reports the build remedy without rebuilding/restarting
automatically. Existing active application/CLI recording returns Busy rather
than being stopped or having its unexported data overwritten.

Stopping closes the recorded interval and disarms new probes. Resolve already
submitted samples without waiting on the GPU in the UI thread, under a bounded
finalization deadline; record any unresolved samples as incomplete. CPU
`EndCapture` joins event writers, so schedule lifecycle/export through one
serialized coordinator without promising an instant UI-thread call. Preserve
the frozen CPU/GPU export snapshot until the write succeeds or the user discards
it; a new recording must not erase it after an export failure. Heavy serialization
and file I/O run outside UI painting and frame recording. Save into ignored local
output and make file/viewer errors recoverable without losing World edits.

Hosted recording uses the producer's profiler and versioned transport with
session/request IDs. Start/stop acknowledgements report effective frame/time
boundaries; an editor recording cannot stand in for game CPU/GPU work. Initially
export a separate trace per process with shared session/frame identity. Combine
process traces on one time axis only after explicit clock-offset/error validation
and unique process/track identities; identical synthetic process IDs or nearby
timestamps are not evidence of alignment. Report disconnect and partial results.
The delivered GPU path, its identities and its disconnect behavior are specified
in [Hosted recording](editor-gui-systems.md#hosted-recording).

Vendor capture and Perfetto recording initially exclude one another per target
with a clear Busy reason. Simultaneous operation is a later qualified option
whose additional instrumentation is recorded in the manifest. The ordinary
Perfetto workflow does not depend on the vendor capture adapter milestones.

The delivered local-editor workflow and current limits are in
[Recording CPU and GPU profiling](../development/editor-workspace.md#recording-cpu-and-gpu-profiling).
The first delivery uses fixed storage/time limits and a new destination per
recording. Local physical-pass timing reuses those controls, and Metal and
Vulkan devices with a validated clock calibration add calibrated execution lanes.
Source/process expansion and configurable limits remain separate work.

### Inspect hardware overdraw counts

In a **GPU** or **Both** recording, search Perfetto for the raster pass name.
The `VertexInvocations`, `FragmentInvocations` and `PassingSamples` counter
tracks share the duration track's scope identity and ordinal. Select **GPU
sample identity** at submission time or a calibrated raster slice to see all
three values together. An unavailable value has no counter point. A measured
zero has a point at zero. Hosted games send the same measurements.

Compare a fixed camera and resolution with depth testing enabled and disabled.
A reduction in passing samples with little change in fragment invocations can
indicate work that failed depth after shading. Helper lanes, alpha discard,
stencil and multisampling can also separate these numbers. They cannot tell
which draw or pixel was expensive or how many fragments hardware rejected
early. Inspect the draw in a native capture before attributing a change.

See [backend support and the coverage fixture](profiling-final.md#physical-raster-counts)
and [the hair overlap comparison](../development/benchmark-scenes.md#measure-raster-hair-on-the-character-bust).

## Mac developer setup

Install a compatible full [Xcode distribution](https://developer.apple.com/xcode/)
for interactive Metal inspection. Open it once and complete its requested setup
and components. The standalone Command Line Tools package does not include the
Xcode Metal debugger UI. CMake/Ninja and Ludus's pinned compiler policy remain
the build workflow; using Xcode to inspect captures does not require migrating
the engine to an Xcode project or replacing the reference LLVM toolchain.

Inspect the currently selected tools with `xcode-select -p`. To check a specific
Xcode without changing the machine-wide selection, use a per-command developer
directory, adjusting the path to the installed app:

```bash
DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer xcodebuild -version
```

Tool discovery should report missing Xcode/components and a remedy, without
automatically downloading them or changing `xcode-select`. Launch the process
with `MTL_CAPTURE_ENABLED=1`, request a capture through the
[G2 Metal adapter](#delivered-g2-metal-adapter) and explicitly open the
generated `.gputrace` in Xcode. In the editor, use **Tools > Capture GPU Frame**
([workflow](../development/editor-workspace.md#capture-a-gpu-frame-for-xcode-or-renderdoc));
Xcode's external executable capture workflow also works.
Use RenderDoc for Linux/Vulkan or Windows/D3D12. PIX GPU capture also requires
Windows/D3D12.

## Phased implementation and acceptance

P0/P1 and P2 physical-pass counters are implemented for the native editor, for
its own viewport and for a game playing in it ([hosted recording](editor-gui-systems.md#hosted-recording)).
G0 buffer/texture names and nested scopes, the G1 capture session contract and
the G2 Metal adapter are implemented, and G2 is qualified in Xcode. The G3
RenderDoc adapter is implemented; its qualification and remaining acceptance gap
are recorded in the [G3 contract](#delivered-g3-renderdoc-contract-and-replay). Implement changes in isolated reviewable branches targeting
`develop`, following [CI qualification](../development/continuous-integration.md).
Acceptance into `develop` is distinct from full batch/platform qualification.

The Perfetto track below can ship alongside GPU annotations and native capture
adapters. It does not wait for G2/G3 or for a full pass-timing implementation.

| Phase | Deliverable and dependency | Exit gate |
| --- | --- | --- |
| P0 Editor CPU recording | Shared profiling controller, tool window, CPU mode, Record/Stop action and its Ctrl+Alt+F9 shortcut; reuse the current CPU tracer/exporter. | Menu/toolbar/shortcut share availability; bounded capture exports and opens in Perfetto; Busy, disabled build and export-retry behavior preserve data and editor responsiveness. |
| P1 Coarse GPU Perfetto recording | GPU and Both modes; shared viewport probe ownership, typed frame-duration samples, coverage and single-trace export. Reuse existing RHI measurement support; no vendor debugger prerequisite. | Metal and Vulkan recordings show validated duration counters and CPU scope filtering; delayed/skipped/disjoint samples, Stats on/off, cancellation and finalization produce honest coverage without GPU waits. |
| P2 Pass durations and hosted recording | Local Metal/Vulkan bounded native queries and shared physical-pass scopes implemented; hosted games record their own named passes through `HostedGpuRecorder` and the hosted-window channel. Hosted CPU scopes remain later work. | Named pass counters survive pass merging, query pressure and restart; unsupported precision remains explicit; hosted traces identify their producer and preserve image leases. |
| P3 Correlated GPU execution lanes | Backend CPU/GPU clock mapping with uncertainty, queue tracks and submission correlation. Metal per-batch calibration, Vulkan calibrated timestamps and overlap lanes implemented. | Actual GPU slices align within the stated measured error, nest legally in Perfetto, preserve overlap on separate queues and degrade to duration-only data if calibration fails. |

| Phase | Deliverable and dependency | Exit gate |
| --- | --- | --- |
| G0 Shared GPU annotations | Implemented: owned RHI names, buffer/texture names, nested scopes and merged logical-pass labels. Scopes use Metal, optional Vulkan and optional D3D12 PIX regions; object names also reach WebGPU labels. Shader and pipeline labels carry program IDs or renderer recipe names. See [the delivered contract](#delivered-g0-names-and-nested-scopes). | Native captures show resource names, bound program labels and logical/physical pass names. Missing annotation support preserves rendering. |
| G1 Capture contract | Implemented: session/request ownership, bounded state machine, capabilities, destinations and manifest publication, with private adapter hooks; G2/G3 register their native adapters. Depends on G0 identities. | Production-path tests cover admission, skipped frames, deadlines, cancellation, stale replies, shutdown and output preservation. |
| G2 Metal capture | Implemented: programmatic device `.gputrace`, `MTL_CAPTURE_ENABLED` startup enablement, verified artifact and `shaderSource` manifest field, and the `tests/sdk_consumer/metal_capture` fixture. Qualified in Xcode 27.2 on macOS 26.6 (Apple M5), 2026-11-27. Depends on G1; first local platform adapter. | A real Mac capture opens in Xcode, contains the intended frame and exposes named resources/passes and recorded shader-source capability. |
| G3 RenderDoc capture | Implemented: Linux/Vulkan launch detection, application API 1.4.0 negotiation, explicit frame capture/discard and verified `.rdc` bundles; headless opaque and masked Default/ZPrepass replay pairs are verified. See [the delivered contract](#delivered-g3-renderdoc-contract-and-replay). Depends on G1. | A real `.rdc` replays in the tested RenderDoc version with named resources/passes, correct offscreen boundaries and explicit feature limits. |
| G4 Editor and hosted target control | [Editor controls](#delivered-g4-editor-capture-controls) cover the viewport, [hosted game](editor-gui-systems.md#hosted-capture), compositor and standalone fallback. The [macOS Metal review](#g4-capture-review-on-macos) verified producer identity, stale selection refusal and handoff after bundles moved. Depends on qualified G2/G3 adapters. | Selected-world viewport and hosted-game captures target the correct process through edits/navigation/resize; failed capture retains the last drawable view. |
| G5 Shader investigation and automation | Debug/performance shader artifacts, source mapping evidence, CLI/SDK controls and reproducible capture bundles. | Installed-SDK reproduction opens without the developer's original build tree; source-display/stepping claims and overhead have recorded evidence. |
| G6 Additional platform and vendor adapters | [RenderDoc on Windows/D3D12](#renderdoc-on-windows-and-direct3d-12), PIX/D3D12, Android, browser tooling, vendor profiling and crash diagnostics. Depends on each platform and feature qualification. | Each adapter has its own tested capability matrix, lifecycle tests, artifact/viewer acceptance and documented limitations. |

### G0 and G1 implementation slices

1. Inventory existing resource records, authored graph names, native command
   boundaries and browser APIs. Define name capacity/ownership and capability
   behavior in the RHI owner; add public comments with their declaration change.
2. Add native naming at creation/rename and nested scopes at real execution
   boundaries. Test merged/culled passes, early failure and resource destruction.
   Verify an external capture manually before extending naming granularity.
3. Add the minimal capture session/request owner with private adapter hooks.
   Exercise it through the real frame/session path, using a controlled adapter
   for deterministic failures; a test-only imitation of the state machine is
   insufficient. Keep tool discovery and file publication off recording paths.
4. Test Busy, external capture ownership, invalid destination, unavailable tool,
   no eligible frame, device loss, restart, stale generation and cancellation
   during finalization. Specify adapter cleanup before adding UI controls.

### Native adapter and editor evidence

For G2/G3, cover onscreen and offscreen frames, uploads and compute where
supported, minimized/zero-size windows, repeated capture, resize and native
capture failure. Inspect the resulting image, event hierarchy, buffers/textures
and shader source in the actual viewer. A nonempty file and passing mock tests
do not establish replay, source stepping or GPU correctness.

For G4, exercise the selected project's current World and camera during edit,
navigation, shader reload, resize and project replacement. Independently test
editor rendering and hosted producer rendering, including surface generation
retirement and process disconnect. Capture failure must preserve the last
drawable view and the existing Pending/Ready publication semantics.

Each implementation PR supplies focused tests, required formatting/source
policy/static analysis, relevant native/browser builds, sanitizer evidence and
installed-SDK acceptance. Record tool/runtime versions, GPU/driver, OS, shader
profile, capture scope and viewer result in the owning validation record when
qualification is performed. Mark unavailable hardware/tool checks pending;
never infer Windows, Android, browser or ray-tracing support from a Mac capture.

### RenderDoc on Windows and Direct3D 12

Launch the rendering executable from RenderDoc. Before D3D12 device creation,
Ludus looks up the already attached `renderdoc.dll` and negotiates application API
1.4.0 through the shared adapter. An ordinary launch reports `RestartRequired`
when asked to capture. The application and SDK need no RenderDoc DLL for normal
rendering.

The adapter passes the live `ID3D12Device` and the current surface's `HWND` for a
presented frame. For headless and offscreen work it passes the device and a
wildcard window. Start, stop and discard use the same target for that frame.
Capture starts before command recording and stops after submission and any
present. The manifest identifies the D3D12 scope and DXIL availability. The
[bundle rules](#delivered-g3-renderdoc-contract-and-replay) also apply on Windows.

To produce a repeatable pair for replay:

1. Build `ludus_rhi_d3d12_tests` using the repository's Windows D3D12 test preset.
   Put `WinPixEventRuntime.dll` beside the executable so Ludus can emit
   `Ludus/Frame` and nested pass labels.
2. Create a fresh output directory and launch the test executable from
   RenderDoc. Add `LUDUS_RENDERDOC_CAPTURE_DIRECTORY` with the absolute path to
   that directory in the launch environment. Pass
   `"D3D12 RenderDoc captures presented and offscreen frames"` as the command
   line. The same test runs without capture in ordinary Windows CI.
3. Open each bundle's `.rdc` in the matching RenderDoc viewer. In both captures,
   inspect `Ludus/Frame`, `RenderDoc/Named pass`, the `RenderDoc/Color` texture
   clear and the copy between `RenderDoc/Upload` and `RenderDoc/Readback`. Check
   that the presented capture contains the swap-chain present and that the
   offscreen capture contains only the submitted offscreen interval. For the
   offscreen capture, inspect the named render target instead of using any
   thumbnail derived from the last presented frame.

Windows replay qualification is pending. Record the Windows build, GPU, driver,
RenderDoc product version and replay results for both captures when it is run.
D3D12 DXR, shared-resource/hosted replay, multi-device replay and vendor
extensions also require separate evidence. The Windows build currently provides
D3D12 under the [Windows graphics decision](windows-direct3d12.md#decision).
Windows/Vulkan capture requires a Windows Vulkan backend. Linux/Vulkan still
requires separate replay evidence for ray queries, external memory and
extensions outside the [G3 evidence](#g3-measured-headless-replay-evidence).
Track the remaining work in [issue 2192](https://github.com/The-Ludus-Project/Ludus/issues/2192).

## Later adapters and decision gates

| Tool/activity | Planned integration boundary |
| --- | --- |
| PIX | D5b uses external GPU capture and optional command-list regions. Programmatic capture control and PIX Timing Capture have separate tool and qualification requirements. |
| Nsight Graphics | Start with external launch and standard annotations. Optional SDK control for graphics capture/GPU traces remains version-gated while the API is beta; initialize before the graphics context and keep external launch available. Use [top-down pass analysis](../development/runtime-profiling.md#find-what-limits-an-expensive-pass) to interpret its unit throughput. |
| Radeon tools | [External RGP profiling](#external-radeon-gpu-profiling) reuses Vulkan pass labels. Qualify the capture route for each driver, API and target. RMV memory traces and RRA ray-tracing captures have separate qualification. |
| Android APA and AGI | Qualify the Android backend, development packaging, device/layer setup, Vulkan/ATrace annotations and artifact retrieval. APA is recommended for system profiling; its experimental frame profiler is not a universal baseline. Retain tested RenderDoc/AGI recipes. |
| Browser tools | WebGPU Inspector for WebGPU and Spector.js for WebGL; optional development-only instrumentation before API creation. Qualify workers/iframes and the actual pinned Emscripten port. |
| Hardware-specific profiling | Arm Performance Studio, Snapdragon Profiler and Intel GPA initially use shared names plus documented supported-device workflows. |
| GPU crash analysis | Optional Aftermath, Radeon GPU Detective and deeper DRED analysis under crash-report ownership. Keep matching shader artifacts; do not label a crash dump as a frame capture. |

Before implementation, resolve any missing native capture API version, artifact
completion condition or hosted replay support with a small feasibility fixture.
Record the result in this design's relevant contract or the existing validation
owner. Do not weaken renderer synchronization, disable a supported backend or
add an SDK runtime dependency merely to make one debugger attach.

### External Radeon GPU profiling

Radeon GPU Profiler (RGP) shows hardware wavefront occupancy, barrier costs
and shader instruction timing where the capture contains that data. Ludus
already emits Vulkan command-buffer labels for executed physical passes when
`VK_EXT_debug_utils` is available. RGP can display those labels as user events.
Use the pass names to find the relevant GPU work. Collect representative
timings in a separate run with Ludus's native timing probes or Perfetto.

#### Linux Vulkan with Mesa RADV

Use a supported Radeon GPU and a Mesa RADV build that provides
[`MESA_VK_TRACE`](https://docs.mesa3d.org/envvars.html#mesa-vk-trace). AMD's
25.20-based and newer Linux packages default to RADV. AMD documents RADV's
driver-side capture separately from Radeon Developer Panel (RDP) capture.

Build the windowed [World reference game](../examples/world-demo.md#run-the-application)
with the Linux Development preset. From the Ludus checkout, ask RADV to capture
by frame number during a bounded run:

```bash
MESA_VK_TRACE=rgp MESA_VK_TRACE_FRAME=30 \
  out/build/linux-clang-development/apps/world_demo/ludus_world_demo --frames 120
```

Open the new `.rgp` file in `/tmp` in RGP. Under **Events**, check the user
event timeline for `Viewport/Scene`, `Viewport/Composite` and
`Viewport/Present`. Inspect the GPU events within those regions for occupancy
and stalls. If no profile is written, verify the app is presenting on RADV on
a supported Radeon adapter and that the installed Mesa version exposes this
capture mode. If the profile opens without pass names, record label visibility
separately from capture success. This recipe is source-checked and awaits
hardware qualification.

For an SDK game, apply the same environment to its standalone native Vulkan
executable and use a frame number after its draw loop starts presenting.
To profile the World reference game with editor-authored data, save the World,
then add `--level /path/to/saved.world.json` to the standalone command. For a
packaged run, use the sample's [`--level-pack` option](../examples/world-demo.md#windows-direct3d-12),
which also works on Linux. The native editor can render the World offscreen
without a Vulkan present, and Hosted Play can submit the scene from a separate
game producer. Each target needs its own capture evidence. Use the editor's
[Profiling controls](../development/editor-workspace.md#recording-cpu-and-gpu-profiling)
for local viewport durations.

#### Windows Direct3D 12

Use the [RDP GPU profiling workflow](https://gpuopen.com/manuals/rdp_manual/)
on a supported Radeon adapter and driver. Select the standalone D3D12 process that submits the frame. Confirm the
captured API and GPU in RGP. Assess marker visibility separately. AMD's
[native PIX3 marker path](https://gpuopen.com/manuals/rgp_manual/user_debug_markers/)
requires DirectX 12 Agility SDK version 721 or newer. The optional PIX runtime
described above supplies markers for PIX; RGP visibility for Ludus's Windows
runtime configuration still needs a hardware check.

#### Correlate one draw with RenderDoc

On a host that supports RenderDoc's RGP integration, copy the `.rdc` out of the
original Ludus bundle before generating a replay profile. RenderDoc embeds the
profile in the capture file, so use the original bundle for handoff and digest
verification. Open the copy with **Fastest** replay optimization, generate an
RGP profile, and select the same direct draw in both tools. Use the pass scope
and draw state to confirm the match because the event numbers differ. This
workflow follows Selley, Karlsson, Patel, Marselas and Purnomo's
[*The Art of Profiling*, GDC 2018, slides 51–58](https://gpuopen.com/download/gdc_2018_sponsored_the_art_of_profiling.pptx)
and the current [AMD interop instructions](https://gpuopen.com/manuals/rgp_manual/renderdoc_and_rgp_interop/).

Use a direct application profile to investigate barriers or queue overlap.
For frame-time comparisons, use the separate timing run described above.
RenderDoc replay changes submission behavior and runs Vulkan compute work on
the graphics queue. Record replay correlation separately from the direct
capture in [Radeon qualification](https://github.com/The-Ludus-Project/Ludus/issues/1486).

## References and attribution

Thanks to the following authors and organizations for the capture, annotation
and investigation contracts adapted above. Future implementation must retain
concise attribution beside the relevant native adapter and link back here.

- Khronos Group, [Vulkan Debug Utilities Extension](https://docs.vulkan.org/guide/latest/extensions/VK_EXT_debug_utils.html): object names and command/queue regions.
- Baldur Karlsson and RenderDoc contributors, [In-application API](https://renderdoc.org/docs/in_application_api.html) and [application API header](https://github.com/baldurk/renderdoc/blob/v1.x/renderdoc/api/app/renderdoc_app.h): runtime negotiation, explicit capture boundaries and capture enumeration.
- Apple, [Capturing a Metal workload programmatically](https://developer.apple.com/documentation/xcode/capturing-a-metal-workload-programmatically) and [MTLCaptureManager](https://developer.apple.com/documentation/metal/mtlcapturemanager): enablement, command-buffer intervals and trace destinations.
- Apple, [Metal developer tools](https://developer.apple.com/metal/tools/): Xcode/Metal inspection and platform tool roles.
- Microsoft PIX team, [Programmatic Capture](https://devblogs.microsoft.com/pix/programmatic-capture/): startup loading, GPU/timing separation and target-window selection.
- NVIDIA, [Nsight Graphics SDK User Guide](https://docs.nvidia.com/nsight-graphics/UserGuide/sdk.html): optional beta SDK and context initialization; [Nsight Aftermath](https://developer.nvidia.com/nsight-aftermath): GPU crash dumps.
- AMD GPUOpen, [Radeon GPU Profiler](https://gpuopen.com/rgp/), [Radeon Developer Panel manual](https://gpuopen.com/manuals/rdp_manual/) and [RGP User Debug Markers](https://gpuopen.com/manuals/rgp_manual/user_debug_markers/) document hardware analysis, driver requirements and marker compatibility.
- Mesa contributors, [Environment Variables](https://docs.mesa3d.org/envvars.html#mesa-vk-trace), document RADV capture selection, triggers and output.
- Android Developers, [AGI system profiling](https://developer.android.com/agi/sys-trace/system-profiler) and [APA Frame Profiler](https://developer.android.com/android-performance-analyzer/frame-profiler): system/frame distinction and current experimental scope.
- Brendan Duncan, [WebGPU Inspector](https://github.com/brendan-duncan/webgpu_inspector), and Babylon.js contributors, [Spector.js](https://spector.babylonjs.com/): browser API inspection and capture.
- Arm, [Performance Studio](https://developer.arm.com/tools-and-software/arm-performance-studio); Qualcomm, [Snapdragon Profiler](https://www.qualcomm.com/developer/software/snapdragon-profiler); Intel, [GPA](https://www.intel.com/content/www/us/en/developer/tools/graphics-performance-analyzers/overview.html): optional hardware-specific investigation.
- Microsoft, [Device Removed Extended Data](https://learn.microsoft.com/windows/win32/direct3d12/use-dred), and AMD, [Radeon GPU Detective](https://gpuopen.com/learn/rgd_1_0_tutorial/): later crash-analysis workflows.
