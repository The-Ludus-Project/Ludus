# Graphics RHI

Link `Ludus::GraphicsRhi`. Include `<ludus/graphics/rhi/rhi.h>` for lifecycle and
frames and `<ludus/graphics/rhi/render.h>` for the bounded fullscreen rendering
slice. The selected private backend is Vulkan on Linux, Metal on macOS,
[Direct3D 12 on Windows](../../architecture/windows-direct3d12.md), and WebGPU
or WebGL 2 on Emscripten. Browser Auto uses the pinned Emdawnwebgpu port before one eligible
WebGL 2 fallback. Public descriptions use engine types
and opaque handles; installed consumers need no backend or private headers.

Upgrading an SDK? [Check which BeginFrame calls changed](#migrate-synchronous-beginframe-and-endframe-calls),
[handle pending browser startup](#browser-startup-is-still-pending) or
[retry a skipped frame](#the-session-is-ready-but-the-frame-was-skipped).

The [public rendering guide](../../development/fullscreen-rendering.md)
describes resource ownership, asynchronous readiness, frame updates and errors,
including the [R3 ordered raster graph](../../development/fullscreen-rendering.md#ordered-raster-graphs-r3)
from `<ludus/graphics/rhi/graph.h>`. It shares the RHI resource/completion registry.
The [R4 compute profile](../../development/fullscreen-rendering.md#buffer-compute-and-indirect-rendering-r4)
adds buffer compute and indexed indirect draws on Vulkan, Metal and WebGPU,
with an explicitly authored CPU/direct variant for WebGL 2. The corresponding
Windows limits and admission rules are in the
[Direct3D 12 profile](../../architecture/windows-direct3d12.md#compute-and-ordered-graphs-d4b).
The [R5 measured pass-merging path](../../development/fullscreen-rendering.md#measured-pass-merging-r5)
adds explicit investigation controls, planned scope/cost reports and a paired
image/CPU measurement harness. Merging remains opt-in for compatible workloads.
The [Sandbox handoff](../../development/fullscreen-rendering-handoff.md)
contains SDK commands, shader artifacts and validation evidence.

Serialize calls on the main thread. `Start`/`GetStartup` establishes one session;
browser startup is asynchronous. Keep the Platform window/canvas alive through
`Shutdown`. Start is Busy until Shutdown, including failed/lost sessions. Shutdown
is idempotent and invalidates resource IDs and pending callbacks before releasing
backend state. Delayed callbacks never retain application memory or affect a new
session.

All backends accept `SetFrameTarget` between frames. Zero dimensions skip frame
acquisition. `GetFrameInfo` gives the actual acquired extent and attachment
encoding after a successful begin. In a browser, beginning a presented frame sets
the canvas width and height to its target, which clears the canvas. Platform sizes
a canvas it owns only before the first frame. Leave a canvas's dimensions alone after
that, so its last image stays visible until the frame for a new size draws. Resize retains
resources unless the native surface format changes, in which case the session fails
and requires restart.
Frame acquisition timeout/outdated surfaces skip; device loss and unrecoverable
surface/validation failures stop the session. Only end a frame that began Ready.

Native Vulkan uses two fenced command/uniform slots, a graphics/present queue
family, per-image presentation semaphores and maintenance1 presentation fences.
Wayland requires surface/swapchain maintenance1 for safe resize/shutdown; missing
support fails explicitly. Headless windows use an owned offscreen image for
native rendering tests. Building requires only the existing Conan Volk/headers;
running requires a Vulkan loader and usable device. Browser packaging propagates
the existing pinned `--use-port` through the SDK target.

Native Metal uses two command-buffer-fenced shared uniform slots, BGRA8Unorm
Cocoa drawables and private headless textures. Submitted command buffers retain
their resources when public handles are destroyed. Shutdown waits for submitted
work and restores the borrowed view's previous layer. GPU errors are observed at
frame boundaries on the main thread. Nil/hidden/zero-size drawables skip frames.
Runtime shader creation compiles MSL 2.3 and pipeline reflection enforces the
single read-only buffer-0 contract. No Metal types leak into public headers.

The existing smoke/probe private WGSL interop remains a test boundary. External
applications use the public rendering API and exported `ludus_compile_shader`.

For native compute kernels using the scene's software traversal and runtime buffer
lengths, `ludus_compile_shader(... COMPUTE Entry SOFTWARE_RAY_QUERIES)` uses the
same SPIR-V-to-Metal translation and structured-buffer validation as scene render
graphs. It requires the pinned SPIRV-Cross on Metal and the pinned SPIR-V validator
on Vulkan. It declares no TLAS/ray-query capability and emits no browser artifact.
The option excludes `NATIVE_RAY_QUERIES`, raster stages and Emscripten. This is a
build-time profile; devices still negotiate ordinary compute before execution.

Neither compiler tools nor probe headers are installed as engine dependencies.

## Native float64 shaders

Vulkan enables `VkPhysicalDeviceFeatures::shaderFloat64` when the selected
adapter advertises it. Direct3D 12 requires shader model 6.0 for the SDK's
DXIL and a successful `D3D12_FEATURE_D3D12_OPTIONS` query with
[`DoublePrecisionFloatShaderOps`](https://learn.microsoft.com/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options)
set. This covers both basic and extended doubles. Neither backend requires
64-bit integer support for [Complex64](../foundation/math.md#ownership-and-precision).

- Set `DeviceDescription::Required.HasShaderFloat64` to refuse unsupported
  devices with `DeviceStatus::Unsupported`. Set `Required.Compute` separately
  for compute workloads.
- To keep a portable program available, set `Preferred.HasShaderFloat64`
  and check `DeviceInfo::Enabled.HasShaderFloat64` after startup. The same
  feature is visible in `StartupInfo::Capabilities.HasShaderFloat64`.
  Metal, WebGPU and WebGL 2 report false. Select an explicitly authored
  `float32` or `Complex32` variant on these devices.
- For standalone reflected stages use, for example,
  `ludus_compile_shader(TARGET optics NAME field SOURCE field.lusl COMPUTE ComputeMain NATIVE_FLOAT64)`.
  The flag also works with `RASTER` and suppresses the browser outputs on
  Vulkan. Render graphs select the `spirv` or `dxil` profile directly.
  The flag changes which artifacts are built. The device still checks the
  actual binary, including shaders supplied outside CMake.

Before publishing a shader or queuing native preparation, the RHI checks
SPIR-V `OpCapability Float64` or the DXIL `SFI0` doubles and double-extension
bits. Missing or malformed DXIL feature data returns `InvalidDescription`.
If the device lacks the feature, `CreateRasterShader` (including compute)
and `CreateRayQueryProgram` return `RasterStatus::Unsupported`. Fullscreen
`CreateShader` returns `ResourceStatus::Failed`. The handle stays empty.
Select a supporting adapter or rebuild with an explicit lower-precision
variant. The engine never narrows the shader or dispatches a CPU substitute.

## Migrate synchronous BeginFrame and EndFrame calls

[PR #2086](https://github.com/The-Ludus-Project/Ludus/pull/2086) removed the
device-less synchronous calls. If the compiler says `BeginFrame` needs two
arguments, check the call site before adding handles.

| Call in your code | What to do |
| --- | --- |
| `Initialize(app)`, `ConnectWindow(window)`, `InitializeRendering()` | Call `Start(app, window)` once and check `GetStartup().State` on each tick. |
| `BeginFrame()`, `EndFrame()` | Use `BeginFrameStatus()` and `EndFrameStatus()` from `rhi.h`. Both return `FrameStatus`. |
| `BeginFrame(device, surface)`, `EndFrame(device)` | Keep these calls. They take a `DeviceHandle` and, for begin, a `SurfaceHandle`. They return `DeviceStatus` from [the explicit-device API](../../development/fullscreen-rendering.md#explicit-r0-device-ownership) in `device.h`. |
| `ShutdownRendering()`, `Shutdown()` | Call `Shutdown()` once before releasing the window or canvas. |

The [old installed-SDK check](https://github.com/The-Ludus-Project/Ludus/blob/4df70c9c922c8af274920c4a8ed0215c09dc5806/tests/sdk_consumer/main.cpp#L339)
was a compile-time probe. Replace
`static_assert(noexcept(ludus::graphics::rhi::Initialize({})));`
with the two checks below. Keep the existing `Start` and `GetStartup` checks.

```cpp
static_assert(noexcept(ludus::graphics::rhi::BeginFrameStatus()));
static_assert(noexcept(ludus::graphics::rhi::EndFrameStatus()));
```

### Browser startup is still pending

For a live session, call `rhi::Start(app, window)` on the main thread with the
Platform window's native info. Schedule the tick below for `StartStatus::Ready`
or `StartStatus::Pending`. While pending, return control to the browser so
callbacks can run. Poll on the next tick. `Busy` means a session is already in use or retiring. Do not start again
while waiting.

### The session is ready but the frame was skipped

Set `target.Width` and `target.Height` to the framebuffer size in pixels. A zero
width or height makes begin return `Skipped`. No frame opened. Keep resources
and retry on the next tick. Only a `Ready` begin permits one end.

```cpp
namespace rhi = ludus::graphics::rhi;

// Return true to schedule another tick, false to stop and inspect the failure.
bool Tick(const rhi::FrameTarget& target) noexcept
{
    const rhi::StartupState state = rhi::GetStartup().State;
    if (state == rhi::StartupState::Pending)
    {
        return true;
    }
    if (state != rhi::StartupState::Ready ||
        rhi::SetFrameTarget(target) != rhi::FrameStatus::Ready)
    {
        return false;
    }
    const rhi::FrameStatus begun = rhi::BeginFrameStatus();
    if (begun != rhi::FrameStatus::Ready)
    {
        return begun == rhi::FrameStatus::Skipped;
    }
    // The target clear is enough for this example. Record any draws here.
    const rhi::FrameStatus ended = rhi::EndFrameStatus();
    return ended == rhi::FrameStatus::Ready || ended == rhi::FrameStatus::Skipped;
}
```

A `Skipped` **end** already submitted the frame. Retry with a fresh begin.
On startup or tick failure, inspect `GetStartup().Error` before shutdown.
For `Failed` or `DeviceLost`, call `Shutdown()` before restarting and recreate
resources. See the [fullscreen rendering guide](../../development/fullscreen-rendering.md#compatibility-facade)
for shader readiness, drawing and teardown.

## Follow a Vulkan frame on Linux

Stephanie Hurlburt’s [*Beginners Guide to Vulkan* (2017)](https://www.khronos.org/blog/beginners-guide-to-vulkan)
collects introductions for programmers new to graphics APIs. Start with the
maintained [Khronos tutorial overview](https://docs.vulkan.org/tutorial/latest/01_Overview.html),
under **What it takes to draw a triangle**, to see how device and queue selection,
image acquisition, command recording, and presentation fit together. The tutorial
uses Vulkan 1.4, dynamic rendering, and Vulkan-Hpp. Ludus’s baseline uses Vulkan 1.1
render passes and checks explicit results through the C API.

- **Engine.** Start with the [World demo’s `Application`](../../../apps/world_demo/application.cpp).
  It creates a Platform window and calls `rhi::CreateDevice` with portable raster
  required. Follow `render` as it updates the frame target and calls the renderer
  to present. In the [Vulkan backend](../../../modules/graphics/rhi/src/rhi_vulkan.cpp),
  look for `vkAcquireNextImageKHR`, `vkQueueSubmit`, and `vkQueuePresentKHR`.
  [Native object relationships](../../architecture/rhi-gdi.md#reading-native-vulkan-object-relationships)
  explains what can be reused after a submission completes and what must wait for
  presentation.
- **Editor.** Open a room from the World demo and inspect it in the
  [World viewport](../../development/editor-workspace.md#world-renderer-and-camera-preview).
  **Play This World** builds and launches the game with the saved room. Hosted
  Play on Linux needs an X11 or Wayland display, `VK_KHR_external_memory_fd`, and a
  matching adapter and driver in both processes. If hosting is unavailable, the
  viewport explains why and offers **Play in a separate window**.
  [Configure Play](../../development/editor-workspace.md#s4-scene-authoring).
- **App.** Build the [World demo](../../examples/world-demo.md#run-the-application)
  and launch it from a Linux desktop. With the Khronos validation layer installed,
  run the command below, expect `Reference presented 3 frames`, and check the log
  for validation errors. The `ludus_rhi_render_pixels` test checks offscreen
  rendering and readback separately. For an installed SDK app, use
  [`Ludus::GraphicsRhi` and the public shader helper](../../development/fullscreen-rendering.md)
  and exercise the [Linux Release package](../../development/game-packaging-publishing.md#build-and-inspect-the-package)
  on a target with a Vulkan loader, usable driver, and display.

  ```bash
  VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
    out/build/linux-clang-development/apps/world_demo/ludus_world_demo --frames 3
  ```

## Verify Vulkan rendering and compute without a compositor

Sascha Willems's [*Headless Vulkan examples* (2017)](https://www.saschawillems.de/blog/2017/09/16/headless-vulkan-examples/)
use a bounded submit-and-readback run for both raster and compute. On Linux,
Ludus's headless RHI path likewise creates no Vulkan window surface or swapchain.
It still needs a Vulkan loader and a driver that exposes the requested features.
Mesa lavapipe can run the checks below as a software Vulkan device.

From the checkout root, use the Linux Development SDK, dependency prefix and
shell from [the installed-SDK setup](../../examples/cornell-box.md#manual-setup-and-command-line-workflow).
Install the Khronos Vulkan validation layer and prepare the pinned SPIRV-Cross
translator with `./scripts/bootstrap-spirv-cross` if needed. Build and run the
installed R11 consumer with both display environment variables unset.

```bash
cmake -S tests/sdk_consumer/raster -B out/r11-raster-sdk -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_PREFIX_PATH="$LUDUS_SDK_PREFIX" \
  -DLUDUS_SLANG_COMPILER="$LUDUS_SLANG_COMPILER" \
  -DLUDUS_SPIRV_VALIDATOR="$LUDUS_SPIRV_VALIDATOR" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
cmake --build out/r11-raster-sdk --target ludus_sdk_r11_consumer
env -u DISPLAY -u WAYLAND_DISPLAY VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
  ctest --test-dir out/r11-raster-sdk -R '^ludus_sdk_r11_consumer$' \
  --no-tests=error --verbose
```

Expect one passing test. Check the log for `Validation Error` and `VUID-` even
if CTest passes. The [consumer](../../../tests/sdk_consumer/r11.cpp) compares
offscreen color stripes and checks a compute storage write with untouched bytes
on both sides. It uses public texture and buffer readback tickets. Check loader,
driver and layer availability if device creation fails. See [R11 qualification](../../development/fullscreen-rendering.md#correctness-and-measurement-evidence)
for the optional array cases and their capability requirements.

In an app, submit the producer work, request a readback, poll the ticket until
Ready, copy the bytes, and release the ticket. See the [public readback API](../../../modules/graphics/rhi/include/ludus/graphics/rhi/lifetime.h)
for formats, row pitch and ticket ownership. The [Editor viewport](../../development/editor-workspace.md#world-renderer-and-camera-preview)
can fall back to GPU rendering with CPU pixel transfer into the Editor. Use the
[windowed check above](#follow-a-vulkan-frame-on-linux) to exercise presentation
and hosted Play separately.

## Raster color writes

`RasterPipelineDescription::ShouldWriteColor` defaults to true. Set it to false
for a depth-only draw: all color attachment write masks become zero, including
on WebGPU where a void fragment stage requires that state. Attachment clears,
loads and stores still follow the render pass description. The write policy
participates in pipeline request identity.

## Raster fill mode

`RasterPipelineDescription::FillMode` defaults to `RasterFillMode::Solid`.
`RasterFillMode::Lines` rasterizes only each triangle's three edges as one-pixel
lines, for wireframe diagnostics; indexed triangle lists remain the only
topology, so the same mesh buffers draw either way. Line width and anti-aliasing
are not configurable. Edge fragments are depth-tested and written like filled
ones.

Creation returns `Unsupported` unless `RasterCapabilities::HasLineFill`. Metal
(`setTriangleFillMode`, set per draw) and Direct3D 12 (`D3D12_FILL_MODE_WIREFRAME`)
always report it. Vulkan reports it when the device enabled `fillModeNonSolid`:
the RHI enables the feature on devices it creates whenever the adapter supports
it, and an admitted host device declares it through
`NativeDeviceDescription::HasFillModeNonSolid`. WebGPU and WebGL have no line
fill mode and never report it. The fill mode participates in pipeline request
identity.

## Vulkan diagnostics

Implementation files formatting VkResult use the private
`internal/vulkan_diagnostics.h` adapter. Ordinary diagnostics use `LUDUS_LOG_*`;
Foundation and public headers gain no Vulkan dependency from formatting.

### Configure Vulkan validation for one launch

Ludus's owned desktop Vulkan instance leaves layer activation to the Vulkan
loader. Launch the workload with `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`
to request the installed Khronos layer. Supply its options in a small
`vk_layer_settings.txt` file and point `VK_LAYER_SETTINGS_PATH` at its absolute
path. This lets each run select its own checks and keeps the file beside the
diagnostic log under `out/`. With the SDK's Vulkan Configurator 3, use a text
export to look up the settings and their dependencies for the installed layer.

For layers using the Vulkan Layer Settings library, a setting in the environment
overrides the same setting in the file, which in turn overrides an application
default supplied through `VK_EXT_layer_settings`. Check for inherited overrides
if an edit to the file has no effect. Start a fresh process after changing the
settings because the layer reads them when Vulkan creates the instance.
[Christophe Riccio, *Configuring Vulkan Layers*, March 2026, pp. 3–6, 10–12 and 17–23](https://www.lunarg.com/wp-content/uploads/2026/08/Configuring-Vulkan-Layers-2026-03c.pdf).

If the workload log is quiet, repeat the launch with `VK_LOADER_DEBUG=layer` and
confirm the Khronos validation layer was inserted. If it is missing, use
`vulkaninfo --summary` in the same environment to check layer discovery and
install the layer if needed. To confirm a particular check ran, use a workload
that produces its expected diagnostic, such as the
[SDK GPU-assisted validation fixture](../../architecture/graphics-debugging.md#preserve-vulkan-validation-evidence-separately-from-replay).
Record the executable, driver, layer version and settings with the log.

On Linux, start the Editor from the configured shell to inspect its Vulkan
calls. The hosted game renders in a child process. To collect diagnostics from
the game directly, launch the built executable from the terminal with the same
saved World and renderer settings. See the
[Editor, hosted game and SDK workflow](../../architecture/graphics-debugging.md#editor-hosted-game-and-sdk-workflow)
for the process boundaries.

### Check Vulkan API usage for performance advisories

Arm's [PerfDoc](https://github.com/ARM-software/perfdoc#perfdoc) moved to the
Khronos validation layer. Its [best-practices checks](https://github.com/KhronosGroup/Vulkan-ValidationLayers/blob/main/docs/best_practices.md)
flag Vulkan API usage worth investigating during development. The Arm checks
can flag attachment usage on desktop Vulkan. Quantify any proposed change on
the target GPU with validation disabled.

Install a Khronos validation layer that supports
[`validate_best_practices` and `validate_best_practices_arm`](https://github.com/KhronosGroup/Vulkan-ValidationLayers/blob/main/layers/vk_layer_settings.txt).
From the checkout root, run the [windowed World demo](#follow-a-vulkan-frame-on-linux)
with these per-launch settings.

```bash
mkdir -p out
cat > out/vulkan-best-practices-settings.txt <<'EOF'
khronos_validation.validate_best_practices = true
khronos_validation.validate_best_practices_arm = true
EOF
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
  VK_LAYER_SETTINGS_PATH="$PWD/out/vulkan-best-practices-settings.txt" \
  out/build/linux-clang-development/apps/world_demo/ludus_world_demo --frames 3 \
  > out/world-demo-vulkan-best-practices.log 2>&1
```

Confirm the run still presents three frames and inspect the log for validation
errors and best-practices message IDs. If the log is quiet, use the
[launch checks above](#configure-vulkan-validation-for-one-launch) and verify the
installed layer supports both settings. Keep the normal core and
synchronization checks for correctness. For an attachment load/store change,
use the
[RHI attachment lifetime trial](../../architecture/rhi-gdi.md#attachment-lifetime-and-pass-groups)
to compare output, GPU time and attachment traffic where available.

Apply the same launch settings to a standalone Linux SDK consumer to inspect
its own Vulkan calls. To investigate hosted Play, reproduce the saved workload
in the game process and compare with a separate-window run. The editor
[graphics debugging workflow](../../architecture/graphics-debugging.md#editor-hosted-game-and-sdk-workflow)
identifies the rendering process and capture boundary.

## Capability negotiation

`GetStartup().Capabilities` reports effective limits of the current fullscreen
API only while Ready. Adapter limits are clamped to the engine resource bounds;
no general graphics/compute features are implied. The snapshot becomes zero on
failure/loss/shutdown. `MaxFrameDimension2D` bounds requested frame dimensions;
surface negotiation and memory availability still determine actual acquisition.
`MaxUniformBufferSize` respects device limits and the engine's 16 KiB capacity.
`UniformBufferSizeAlignment` is the application's size granularity, not a native
offset alignment. Resource counts are per-kind capacities, not free-slot counts.

Use `Start(app, window, selection, DeviceRequirements{...})` to require minimum
frame dimensions or uniform bytes. Requirements are copied and checked before
Ready and application resource creation. Existing overloads require no extra
minima. Auto checks both backend attempts; forced selection never falls back.
WebGPU retains its default feature/limit request policy. A minimum checks the
enabled device, without elevating its limits to the adapter's maximum support.
`RequirementsUnsatisfied` identifies the first unmet requirement through
`UnmetRequirement`. Native builds accept only Auto and report
`BackendUnavailable` for forced browser policies. Busy does not alter a session.

The [profile negotiation guide](../../development/fullscreen-rendering.md#profile-format-and-limit-negotiation)
covers copied required/preferred raster/compute/format constraints, enabled
capability snapshots and per-attempt fallback diagnostics.

The [architecture implementation record](../../architecture/rhi-gdi.md#implementation-phases-and-acceptance)
records the bounded R0–R5 baseline and its evidence. Its
[remaining-work gates](../../architecture/rhi-gdi.md#remaining-work-and-decision-gates)
separate consumer extensions and qualification gaps from optional research.
