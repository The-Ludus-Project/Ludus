# Ludus smoke application

The native and browser executables share Application start/tick/shutdown and a
small bounded simulation. Private drivers choose their rendering and scheduling.
Native diagnostics startup, logging and profiling capture remain in main.cpp.
Native Vulkan command recording is unchanged; rendering failures now stop the
smoke loop and return a failure code instead of logging forever.

The web presets build out/build/<preset>/apps/smoke/index.html, index.js and
index.wasm. Serve over localhost or HTTPS; file:// is not the supported path.
The browser driver polls async RHI and pipeline readiness from RAF callbacks.
It draws once the runner reports Ready. While stopping, the owner loop keeps
pumping retirement and accepts no new frames. Stop is idempotent, and a failed
or lost attempt keeps its diagnostics through shutdown. Restart begins a fresh
generation and clears those diagnostics once the previous attempt has retired.

Click the canvas, then use WASD/arrows to move the triangle. Click or drag to
reposition it; input uses the Platform snapshot and CSS pointer coordinates.
Each callback reads one timestamp and samples an application-owned
[FrameClock](../wiki/guides/time.md#keep-frame-stalls-visible); visible animation
and movement accept at most 100 ms of it, reporting the excess as discarded.
Hidden canvases and Platform's queued input reset (hide or blur) drop the
baseline, so a returning page never replays hidden time. Hidden canvases freeze
simulation and skip rendering; held input clears through Platform.
The triangle stays inside the canvas through a square viewport on any aspect/DPR.
The renderer owns its shader, uniform, and pipeline handles through the public
fullscreen rendering API.

The shell provides loading, missing-WebGPU, failure and device-loss messages,
Restart/Stop and user-initiated fullscreen. Rendering diagnostics stay in the
console. Fullscreen permission/availability errors appear separately so frame
status updates cannot erase them. Status text changes only when its message
changes, avoiding repeated live-region announcements.

The production index build is web-only and contains no controlled provider.
A separate smoke-test.js/node target links the explicit test DOM/GPU provider and
runs the same Application/renderer sources. CI publishes only index.* artifacts.
Native Catch2 tests verify shared timing, hidden/blurred input and pointer mapping.
Build a self-contained Release ZIP with `./scripts/package-web`; see
[browser packaging](../development/web-packaging.md) for clean extraction and itch.io settings.
Hardware acceptance remains tracked in [the browser smoke evidence](../development/webgpu-w6-evidence.md).

## Qualify shutdown

On a machine with a native display and working graphics backend, run a
one-frame attempt and check its console trace offline.

```sh
mkdir -p out/smoke-qualification
(cd out/smoke-qualification &&
  ../build/linux-clang-development/apps/smoke/ludus_smoke --qualify-lifecycle > native.log 2>&1)
python3 apps/smoke/tests/check_lifecycle_trace.py out/smoke-qualification/native.log --backend vulkan
```

Use `metal` or `d3d12` with the corresponding native build. The packaged browser
qualification applies the same checker to actual WebGPU and WebGL 2 runs and
retains the trace in its results. Each record names the attempt, adapter,
boundary, and completion evidence. The checker requires renderer retirement
before RHI stop begins, and RHI retirement before window teardown begins. It
reports the first out-of-order boundary and marks missing evidence inconclusive.

On native, the renderer owns no GPU handles. RHI runs its backend shutdown path,
including Vulkan's device wait, Metal's submitted command-buffer waits, or
Direct3D 12's queue-fence drain. On browser, the renderer releases its RHI
handles. WebGPU teardown invalidates callbacks and destroys the device, while
WebGL 2 detaches its loss callback and releases the context. These browser
boundaries establish application ownership release. Submitted work remains
subject to the backend's GPU lifetime rules. If a render failure leaves a frame
open, the renderer relinquishes its handles to RHI for the shutdown sweep.

The controlled WebAssembly smoke fixture holds renderer retirement pending
across owner-loop polls and checks that the window and device stay live until
the gate opens. It replays a reordered trace and a trace missing an event to
check the failure and inconclusive verdicts.
