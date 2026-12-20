# GPU coverage ledger

This page records the latest GPU evidence for each backend and capability, and
the rule that GPU qualification issues follow. An issue closes against the pairs
it proved. A pair that needs hardware the project does not have stays visible
here as a gap row with its own follow-up issue, instead of holding the issue in
**In Validation**.

## Accept GPU work per backend and capability

Write GPU acceptance as backend × capability pairs, for example *Vulkan ×
inline ray queries on a physical adapter*. A backend is Metal, Vulkan, D3D12 or
WebGPU or WebGL 2. A capability is one of the [identifiers below](#capabilities).

- **Prove each pair on the adapter kind it needs.** Software adapters
  (llvmpipe, lavapipe, WARP, SwiftShader) and Apple's paravirtual device prove
  portability and correctness, not physical hardware. A software row never
  satisfies a physical acceptance step.
- **Record the evidence.** Add or update the pair's row in the [ledger](#ledger)
  with the device, driver, OS, source, commit, date and a link to the log or
  issue comment. For a ctest run, generate the row with
  [the extraction script](#generate-rows-from-a-ctest-log).
- **When the hardware is unavailable,** close the issue against the proven pairs.
  Add a gap row for each unproven pair, open a follow-up issue for it and link
  that issue from the gap row and the closed issue. Do not leave the original
  issue in **In Validation** waiting for a device. A gap row whose hardware
  becomes available is ordinary validation work for its follow-up.
- **When the hardware is available,** run it. A missing run is not a hardware
  gap.

The [reference path tracing rule](../../AGENTS.md#cpu-and-gpu-reference-path-tracing-hard-rule)
is unchanged: a reference feature still needs both the CPU oracle and the GPU
reference path tracer, with parity evidence. The ledger records which backends
and adapters ran that GPU path.

## Capabilities

`config/gpu_capabilities.json` owns the identifiers and the CTest tests whose
passing run proves each one. Keep this table in the same order; a unit test
checks it.

| Capability | Gate |
| --- | --- |
| `portable-raster` | `DeviceCapabilities::PortableRaster`: the runtime raster profile renders and reads back |
| `upload-ring-accounting` | Native SDK upload lifetime, padding, backing and readback checks pass |
| `rgba16float-color-attachment` | `DeviceProfile::Formats[Rgba16Float].Uses.ColorAttachment` |
| `inline-ray-queries` | `rhi::GetRayCapabilities` returns Ready (`RayCapabilities::InlineQueries`, `DeviceCapabilities::RayQueries`) |
| `ray-pipelines` | `RayCapabilities::RayPipelines` |
| `procedural-intersections` | `RayCapabilities::ProceduralIntersections` |
| `ray-motion` | `RayCapabilities::Motion` |
| `compute-storage` | Compute storage pipelines are admitted (reference compute traversal returns Ready) |
| `timestamp-queries` | `rhi::ArmGpuPassTimings` returns Ready |
| `presentation-feedback` | Surface submission identity, backend display timestamp and refresh interval, or explicit Unavailable on browser surfaces |
| `raster-pass-statistics` | Per-pass vertex and fragment invocations and precise passing samples match the [layered triangle fixture](../architecture/profiling-final.md#physical-raster-counts) |
| `surface-presentation` | A native surface presents to a window system |
| `device-loss-recovery` | The device recovers from an actual GPU hardware loss (reset or removal), not an injected one |
| `gpu-fault-diagnostics` | A controlled physical GPU fault reports the available native fault evidence before teardown |
| `gpu-annotations` | External capture inspection shows resource names and the backend's supported nested execution labels; qualification states the inspected resource kinds and capture route |
| `dual-driver-selection` | Explicit Vulkan device creation selects each of two drivers exposing one physical GPU |
| `detached-gpu-replay` | The native viewer reopens a verified bundle outside the producer tree and reproduces a checked output on the named capture route |

## Skip a test on a missing capability

A test that skips, or leaves part of its check undone, because the device lacks
a capability starts its message with the capability tag:

```cpp
SKIP("[capability-unavailable:inline-ray-queries] Native ray queries unavailable");
```

An SDK consumer that exits with its skip code logs the same form before it
returns:

```cpp
LUDUS_LOG_INFO(LOG_STORAGE, "[capability-unavailable:inline-ray-queries] Native ray queries unavailable on this adapter");
```

Put the tag first. Catch2 wraps messages longer than its console width, and a
tag at the start stays on one line. Name a declared capability; add a new one to
`config/gpu_capabilities.json` and the table above in the same change. Skips for
a missing adapter, a build option or a device limit (for example a buffer range)
are not capability gaps and keep their own wording.

`scripts/python/test_gpu_coverage.py` rejects a tag that names an undeclared
capability, and a ray-query skip in a test source without the tag.

CTest reports a Catch2 test as Skipped through `SKIP_RETURN_CODE 4`, the code
Catch2 returns when every selected test case skipped. Upstream Catch2 3.4.0 also
exited with the number of failed assertions, so a case with exactly four
failures was reported as Skipped. The pinned recipe in
`third_party/catch2/conanfile.py` exits with 42 for any failure, as Catch2
3.7.1 does; `ludus_test_diagnostics_failures` checks both exit codes.

## Generate rows from a ctest log

`scripts/python/gpu_coverage.py` reads a ctest log and a JSON record of the
device that ran it:

```bash
python3 scripts/python/gpu_coverage.py --log ctest.log --device device.json
python3 scripts/python/gpu_coverage.py --log ctest.log --device device.json --format json
```

The log can be `ctest -V` or plain ctest output, raw or as a GitHub Actions job
log. The device record has every field of a ledger row:

```json
{
  "backend": "Vulkan",
  "adapter": "physical",
  "device": "Intel(R) UHD Graphics 620 (WHL GT2)",
  "driver": "Mesa 26.0.8-1ubuntu0.3",
  "os": "Ubuntu 26.04.1",
  "source": "device-lane",
  "commit": "<full commit>",
  "date": "2026-12-06",
  "evidence": "<link to the run>"
}
```

`adapter` is `physical`, `software` or `paravirtual`. `source` is `hosted-ci`,
`device-lane`, `manual` or `contributor`. For each capability the script writes:

- **Passed** when a mapped test passed without reporting the capability
  unavailable.
- **Gap** when a test reported the capability unavailable.
- **Failed** when a mapped test failed.
- **Inconsistent** when one test proved the capability and another on the same
  device reported it unavailable.

Skipped tests that name no capability are listed as unclassified and never count
as evidence. A capability tag inside a passing test is still a gap: a Catch2
executable can pass while its ray-query cases skip. The JSON output also warns
when the log names an adapter (`Vulkan adapter: …`) that the device record does
not. Logs recorded before the tag existed are read through the script's
`LEGACY_MESSAGES`. The script exits with 1 for a failed or inconsistent row and
2 for invalid input.

## Standalone benchmark evidence

These runs exercise the named capabilities through wgpu directly. They
do not qualify Ludus RHI admission or timing APIs.

| Backend | Capability | Adapter | Driver and OS | Commit | Date | Evidence |
| --- | --- | --- | --- | --- | --- | --- |
| Metal | `compute-storage` | Physical Apple M5 | Metal 25G72, macOS 26.6 | `634670294` | 2026-12-13 | [Rough-pair CPU/GPU parity and quadrature](benchmark-scenes.md#probabilistic-connections-on-the-rough-pair) |
| Metal | `timestamp-queries` | Physical Apple M5 | Metal 25G72, macOS 26.6 | `634670294` | 2026-12-13 | [Rough-pair connection timings](benchmark-scenes.md#probabilistic-connections-on-the-rough-pair) |

## Ledger

One row per backend, capability and adapter kind, with the latest evidence.
A row for a specific capture route or workload names it in the Device cell. Gap rows link the issue that tracks the
missing evidence.

| Backend | Capability | Status | Adapter | Device | Driver | OS | Source | Commit | Date | Evidence | Follow-up |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Metal | `portable-raster` | Passed | physical | Apple M5, RG4b raster pass merging (`rg2/merge` pair and `rg2/merge_split` sampled-read control) | Metal (25G72) | macOS 26.6 | manual | `3ca856e20` | 2026-12-19 | [#1252 RG4b acceptance](render-graph-authoring.md#rg4b-acceptance-evidence): Direct, serial and merged exports byte-identical in the renderer GPU suite, the World preview and the packaged SDK app at 1920×1080 and across resized reloads with a frame in flight | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5, RG4b raster pass merging | Metal (25G72) | macOS 26.6 | manual | `3ca856e20` | 2026-12-19 | [#1252 RG4b acceptance](render-graph-authoring.md#rg4b-acceptance-evidence): one timed raster operation merged against two serial; paired GPU gain p50 76.9–92.5 µs per 1080p frame over six runs; the split control within 3.5 µs | |
| Vulkan | `portable-raster` | Gap | physical | RG4b raster pass merging pending a physical Vulkan adapter | — | — | manual | `3ca856e20` | 2026-12-19 | [#1252 RG4b acceptance](render-graph-authoring.md#rg4b-acceptance-evidence) | [#3869](https://github.com/The-Ludus-Project/Ludus/issues/3869) |
| Vulkan | `timestamp-queries` | Gap | physical | RG4b raster pass merging pending a physical Vulkan adapter | — | — | manual | `3ca856e20` | 2026-12-19 | [#1252 RG4b acceptance](render-graph-authoring.md#rg4b-acceptance-evidence) | [#3869](https://github.com/The-Ludus-Project/Ludus/issues/3869) |
| D3D12 | `portable-raster` | Gap | physical | RG4b raster pass merging pending a physical D3D12 adapter | — | — | manual | `3ca856e20` | 2026-12-19 | [#1252 RG4b acceptance](render-graph-authoring.md#rg4b-acceptance-evidence) | [#3869](https://github.com/The-Ludus-Project/Ludus/issues/3869) |
| D3D12 | `timestamp-queries` | Gap | physical | RG4b raster pass merging pending a physical D3D12 adapter | — | — | manual | `3ca856e20` | 2026-12-19 | [#1252 RG4b acceptance](render-graph-authoring.md#rg4b-acceptance-evidence) | [#3869](https://github.com/The-Ludus-Project/Ludus/issues/3869) |
| WebGPU | `portable-raster` | Gap | physical | RG4b raster pass merging pending a physical WebGPU adapter | — | — | manual | `3ca856e20` | 2026-12-19 | [#1252 RG4b acceptance](render-graph-authoring.md#rg4b-acceptance-evidence) | [#3869](https://github.com/The-Ludus-Project/Ludus/issues/3869) |
| WebGPU | `timestamp-queries` | Gap | physical | RG4b raster pass merging pending a physical WebGPU adapter | — | — | manual | `3ca856e20` | 2026-12-19 | [#1252 RG4b acceptance](render-graph-authoring.md#rg4b-acceptance-evidence) | [#3869](https://github.com/The-Ludus-Project/Ludus/issues/3869) |
| Metal | `surface-presentation` | Passed | physical | Apple M5, Editor frame interval during viewport-device graph and RT1 captures | Metal (25G72) | macOS 26.6 | manual | `eb224cba8` | 2026-12-19 | [#3214 Editor frame interval](../architecture/render-graph-frame-capture.md#editor-frame-interval-during-captures): graph capture drag maximum 1669 ms with estimated bands and 112 ms with measured bands, bit-identical pixels, +8.8% capture time; RT1 display refresh 43–86 ms on the GUI thread | [#3829](https://github.com/The-Ludus-Project/Ludus/issues/3829), [#3830](https://github.com/The-Ludus-Project/Ludus/issues/3830) |
| Vulkan | `surface-presentation` | Gap | physical | Editor frame interval during viewport-device captures pending a physical Vulkan adapter with a display | — | — | manual | `eb224cba8` | 2026-12-19 | [#3214 Editor frame interval](../architecture/render-graph-frame-capture.md#editor-frame-interval-during-captures) | [#3831](https://github.com/The-Ludus-Project/Ludus/issues/3831) |
| D3D12 | `surface-presentation` | Gap | physical | Editor frame interval during viewport-device captures pending a physical Direct3D 12 adapter | — | — | manual | `eb224cba8` | 2026-12-19 | [#3214 Editor frame interval](../architecture/render-graph-frame-capture.md#editor-frame-interval-during-captures) | [#3831](https://github.com/The-Ludus-Project/Ludus/issues/3831) |
| Metal | `compute-storage` | Passed | physical | Apple M5, RT1 row bands | Metal (25G72) | macOS 26.6 | manual | `2a8000517` | 2026-12-19 | [#3256 RT1 row bands](../architecture/renderer-systems.md#gpu-compute-reference), bitwise raw AOVs across 1, 3 and 11 bands, last-band failure and retry, installed GPU sample |  |
| Metal | `timestamp-queries` | Passed | physical | Apple M5, RT1 row bands | Metal (25G72) | macOS 26.6 | manual | `2a8000517` | 2026-12-19 | [#3256 RT1 row bands](../architecture/renderer-systems.md#gpu-compute-reference), 720 of 720 automatic dispatches timed, maximum 150.242 ms |  |
| Vulkan | `compute-storage` | Gap | physical | RT1 row bands pending a physical Vulkan adapter | — | — | manual | `2a8000517` | 2026-12-19 | [#3256 RT1 row bands](../architecture/renderer-systems.md#gpu-compute-reference) | [#3845](https://github.com/The-Ludus-Project/Ludus/issues/3845) |
| Vulkan | `timestamp-queries` | Gap | physical | RT1 row bands pending a physical Vulkan adapter | — | — | manual | `2a8000517` | 2026-12-19 | [#3256 RT1 row bands](../architecture/renderer-systems.md#gpu-compute-reference) | [#3845](https://github.com/The-Ludus-Project/Ludus/issues/3845) |
| D3D12 | `compute-storage` | Gap | physical | RT1 row bands pending a physical D3D12 adapter | — | — | manual | `2a8000517` | 2026-12-19 | [#3256 RT1 row bands](../architecture/renderer-systems.md#gpu-compute-reference) | [#3845](https://github.com/The-Ludus-Project/Ludus/issues/3845) |
| D3D12 | `timestamp-queries` | Gap | physical | RT1 row bands pending a physical D3D12 adapter | — | — | manual | `2a8000517` | 2026-12-19 | [#3256 RT1 row bands](../architecture/renderer-systems.md#gpu-compute-reference) | [#3845](https://github.com/The-Ludus-Project/Ludus/issues/3845) |
| WebGPU | `compute-storage` | Gap | physical | RT1 row bands pending an admitted WebGPU RT1 route | — | — | manual | `2a8000517` | 2026-12-19 | [#3256 RT1 row bands](../architecture/renderer-systems.md#gpu-compute-reference) | [#3845](https://github.com/The-Ludus-Project/Ludus/issues/3845) |
| WebGPU | `timestamp-queries` | Gap | physical | RT1 row bands pending an admitted WebGPU RT1 route | — | — | manual | `2a8000517` | 2026-12-19 | [#3256 RT1 row bands](../architecture/renderer-systems.md#gpu-compute-reference) | [#3845](https://github.com/The-Ludus-Project/Ludus/issues/3845) |
| Vulkan | `compute-storage` | Passed | physical | Intel UHD Graphics 620 (8086:3ea0), Light Transformer FP32 query graph and editor sparse encoder budget recovery | Mesa 26.2.4-1ubuntu1~26.04.1 | Ubuntu 26.04, Linux 7.0.0-48 | manual | `860480632` | 2026-12-19 | [#2773 bounded query](render-graph-authoring.md#encode-a-trained-scene-and-use-the-light-transformer-template): all 9 Light Transformer renderer cases, including the decoder oracle, cooperative FP32 control and LUSL parity, plus 356 editor render-graph cases, with no i915 reset; one query about 130 ms of GPU time | [#3815](https://github.com/The-Ludus-Project/Ludus/issues/3815) |
| Metal | `portable-raster` | Passed | physical | Apple M5, R15a single-queue painter graph | Metal (25G72) | macOS 26.6 | manual | `698e75f34` | 2026-12-19 | [#1242 ordered Metal recording](fullscreen-rendering.md#apple-m5-trial), validation, delayed slot wrap, partial launch, simulated loss and 1,280 timed pixel and dependency comparisons | |
| Metal | `portable-raster` | Passed | physical | Apple M5, fixed pixel grid | Metal (25G72) | macOS 26.6 | manual | `eb224cba8` | 2026-12-19 | [#2788 fixed raster target, ordered dither and integer presentation](render-graph-authoring.md#present-a-fixed-pixel-grid-on-macos), 48 exact RGB comparisons across World preview and the installed SDK | |
| Metal | `portable-raster` | Passed | physical | Apple M5, shared atmospheric environment | Metal (25G72) | macOS 26.6 | manual | `3dddb4ea0` | 2026-12-18 | [#3569 shared atmospheric environment](../architecture/renderer-systems.md#shared-atmospheric-environment), reuse and invalidation counters; lookups within 0.35% of the evaluator at noon, dusk, twilight, 3 km and overcast | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5, shared atmospheric environment | Metal (25G72) | macOS 26.6 | manual | `3dddb4ea0` | 2026-12-18 | [#3569 shared atmospheric environment](../architecture/renderer-systems.md#shared-atmospheric-environment), 32.8 µs median rebuild, no steady draws | |
| Vulkan | `portable-raster` | Gap | physical | Shared atmospheric environment pending a physical Vulkan adapter | — | — | manual | `3dddb4ea0` | 2026-12-18 | [#3569 shared atmospheric environment](../architecture/renderer-systems.md#shared-atmospheric-environment) | [#3804](https://github.com/The-Ludus-Project/Ludus/issues/3804) |
| D3D12 | `portable-raster` | Gap | physical | Shared atmospheric environment pending a physical Direct3D 12 adapter | — | — | manual | `3dddb4ea0` | 2026-12-18 | [#3569 shared atmospheric environment](../architecture/renderer-systems.md#shared-atmospheric-environment) | [#3804](https://github.com/The-Ludus-Project/Ludus/issues/3804) |
| WebGPU | `portable-raster` | Gap | physical | Shared atmospheric environment pending a physical WebGPU run | — | — | manual | `3dddb4ea0` | 2026-12-18 | [#3569 shared atmospheric environment](../architecture/renderer-systems.md#shared-atmospheric-environment) | [#3804](https://github.com/The-Ludus-Project/Ludus/issues/3804) |
| Metal | `portable-raster` | Passed | physical | Apple M5, Rendering Workspace | Metal (25G72) | macOS 26.6 | manual | `dde71379e` | 2026-12-18 | [#3749 World readback and Cocoa presentation through shader failure and recovery](https://github.com/The-Ludus-Project/Ludus/issues/3749#issuecomment-7855880154) | |
| Metal | `portable-raster` | Passed | physical | Apple M5, World Demo live graph reload | Metal (25G72) | macOS 26.6 | manual | `714e70379` | 2026-12-19 | [#2813 World frames during worker reload and rejection](https://github.com/The-Ludus-Project/Ludus/issues/2813#issuecomment-7871035029) | |
| Vulkan | `portable-raster` | Gap | physical | World Demo live graph reload pending a physical Vulkan run | — | — | manual | `714e70379` | 2026-12-19 | [#2813 World Demo live graph reload](../examples/world-demo.md#live-graph-reload) | [#3822](https://github.com/The-Ludus-Project/Ludus/issues/3822) |
| D3D12 | `portable-raster` | Gap | physical | World Demo live graph reload pending a physical D3D12 run | — | — | manual | `714e70379` | 2026-12-19 | [#2813 World Demo live graph reload](../examples/world-demo.md#live-graph-reload) | [#3822](https://github.com/The-Ludus-Project/Ludus/issues/3822) |
| Metal | `portable-raster` | Passed | physical | Apple M5, Material Authoring (RW5) | Metal (25G72) | macOS 26.6 | manual | `codex/3753-rw5-material-compare` | 2026-12-19 | [#3753 coated-diffuse isolated comparison, slot/shared edits, undo/redo, persistence and Material Authoring layout (14/14 cases, 1901 assertions)](https://github.com/The-Ludus-Project/Ludus/issues/3753) | |
| Vulkan | `portable-raster` | Gap | physical | Material Authoring (RW5) pending a physical Vulkan adapter | — | — | manual | `codex/3753-rw5-material-compare` | 2026-12-19 | [#3753 edit a coated-diffuse material](editor-workspace.md#edit-a-coated-diffuse-material-from-world) | [#3834](https://github.com/The-Ludus-Project/Ludus/issues/3834) |
| D3D12 | `portable-raster` | Gap | physical | Material Authoring (RW5) pending a physical Direct3D 12 adapter | — | — | manual | `codex/3753-rw5-material-compare` | 2026-12-19 | [#3753 edit a coated-diffuse material](editor-workspace.md#edit-a-coated-diffuse-material-from-world) | [#3834](https://github.com/The-Ludus-Project/Ludus/issues/3834) |
| Vulkan | `portable-raster` | Passed | physical | Intel UHD Graphics 620 (WHL GT2), rendering layouts | Mesa 26.2.4, Vulkan 1.4.354 | Ubuntu 26.04.1 LTS | manual | `2b58cee78` | 2026-12-19 | [#3752 six layout switches keep the World host, presented generation and new frames during a dirty draft](https://github.com/The-Ludus-Project/Ludus/issues/3752#issuecomment-7864826564) | |
| Metal | `portable-raster` | Gap | physical | Rendering layouts pending a physical Metal run | — | — | manual | `2b58cee78` | 2026-12-19 | [#3752 rendering layouts](editor-workspace.md#rendering-layouts) | [#3816](https://github.com/The-Ludus-Project/Ludus/issues/3816) |
| D3D12 | `portable-raster` | Gap | physical | Rendering layouts pending a physical Direct3D 12 adapter | — | — | manual | `2b58cee78` | 2026-12-19 | [#3752 rendering layouts](editor-workspace.md#rendering-layouts) | [#3816](https://github.com/The-Ludus-Project/Ludus/issues/3816) |
| Metal | `compute-storage` | Passed | physical | Apple M5, RT1 disjoint absorber | Metal (25G72) | macOS 26.6 | manual | `9bc143291` | 2026-12-17 | [#3718 CPU and Metal transmission across a vacuum gap](https://github.com/The-Ludus-Project/Ludus/issues/3718#issuecomment-7822963929) | |
| Metal | `compute-storage` | Passed | physical | Apple M5, authored ray decisions | Metal (25G72) | macOS 26.6 | manual | `2894d9be9` | 2026-12-17 | [#3696 four-mesh estimator, TriangleLoop](render-graph-authoring.md#capture-ray-paths-for-inspection), proposal masses 1, 0.5 and 0 with byte-identical replay | |
| Vulkan | `compute-storage` | Gap | physical | Authored ray decisions pending a physical Vulkan adapter | — | — | manual | `2894d9be9` | 2026-12-17 | [#3696 four-mesh estimator, TriangleLoop](render-graph-authoring.md#capture-ray-paths-for-inspection) | [#3710](https://github.com/The-Ludus-Project/Ludus/issues/3710) |
| Metal | `inline-ray-queries` | Passed | physical | Apple M5, authored ray decisions | Metal (25G72) | macOS 26.6 | manual | `2894d9be9` | 2026-12-17 | [#3696 four-mesh estimator, native traversal](render-graph-authoring.md#capture-ray-paths-for-inspection), proposal masses 1, 0.5 and 0 with byte-identical replay | |
| Vulkan | `inline-ray-queries` | Gap | physical | Authored ray decisions pending a physical Vulkan adapter | — | — | manual | `2894d9be9` | 2026-12-17 | [#3696 four-mesh estimator, native traversal](render-graph-authoring.md#capture-ray-paths-for-inspection) | [#3710](https://github.com/The-Ludus-Project/Ludus/issues/3710) |
| Metal | `compute-storage` | Passed | physical | Apple M5, Glass Chandelier and direct control | Metal (25G72) | macOS 26.6 | manual | `a8965e618` | 2026-12-15 | [Editor and reference checks](benchmark-scenes.md#chandelier-capture-checks), CPU and Metal frame channel means within 0.053% at 64 spp | |
| Metal | `compute-storage` | Passed | physical | Apple M5, Flower depth-64 filament path | Metal (25G72) | macOS 26.6 | manual | `985ca0de3` | 2026-12-15 | [Selected path replay](benchmark-scenes.md#check-the-flower-viewport-and-filament-path), linear red 2883.636 CPU and 2884.339 Metal at (31, 33), no image convergence claim | |
| Metal | `compute-storage` | Passed | physical | Apple M5, RT1 rough glass slab | Metal (25G72) | macOS 26.6 | manual | `704da5dcf` | 2026-12-14 | [Raw CPU and Metal slab comparison](../architecture/renderer-systems.md#rough-solid-glass) | [#1952](https://github.com/The-Ludus-Project/Ludus/issues/1952) |
| Metal | `timestamp-queries` | Passed | physical | Apple M5, first-room energy replay | Metal (25G72) | macOS 26.6 | manual | `9def10d46` SDK, package `76affcd8b` | 2026-12-13 | [Three complete timing holds per accepted run](runtime-profiling.md#live-first-room-replay-on-apple-m5) | |
| Metal | `presentation-feedback` | Passed | physical | Apple M5, fixed 60 Hz | Metal (25G72) | macOS 26.6 | manual | `bda4c7075` | 2026-12-12 | [Display timestamps, refresh and GPU load](high-resolution-time-evidence.md#display-observations) | |
| Vulkan | `presentation-feedback` | Gap | physical | EXT and GOOGLE timing | — | — | manual | — | 2026-12-11 | [#3016](https://github.com/The-Ludus-Project/Ludus/issues/3016) | [#3196](https://github.com/The-Ludus-Project/Ludus/issues/3196) |
| D3D12 | `presentation-feedback` | Gap | physical | Flip-model frame statistics | — | — | manual | — | 2026-12-11 | [#3016](https://github.com/The-Ludus-Project/Ludus/issues/3016) | [#3197](https://github.com/The-Ludus-Project/Ludus/issues/3197) |
| WebGPU | `presentation-feedback` | Passed | physical | Intel UHD Graphics 620 (8086:3ea0) | Chrome 159.0.8154.58, Mesa 26.2.4 | Ubuntu 26.04.1, headless | manual | `ffe5aa3d8` | 2026-12-13 | [WebGPU submission and surface log](high-resolution-time-evidence.md#webgpu-presentation-feedback) | |
| WebGL 2 | `presentation-feedback` | Passed | physical | Intel UHD Graphics 620 (8086:3ea0) | Chrome 159.0.8154.58, ANGLE Vulkan 1.4.354, Mesa 26.2.4 | Ubuntu 26.04.1, headless | manual | `ffe5aa3d8` | 2026-12-13 | [Submission identity and unavailable timing](high-resolution-time-evidence.md#webgl-2-presentation-feedback) | |
| Vulkan | `dual-driver-selection` | Gap | physical | One GPU exposed by two Vulkan implementations | Two drivers required | Linux | manual | — | 2026-12-11 | [#2989](https://github.com/The-Ludus-Project/Ludus/issues/2989) | [#3181](https://github.com/The-Ludus-Project/Ludus/issues/3181) |
| D3D12 | `raster-pass-statistics` | Passed | software | WARP, layered triangles (debug layer unavailable) | WARP (version not recorded) | Windows Server 2022 | hosted-ci | `53f389b63` | 2026-12-12 | [MSBuild D3D12 suite](https://github.com/The-Ludus-Project/Ludus/actions/runs/48943636724/job/150534367608) | |
| Vulkan | `raster-pass-statistics` | Passed | software | lavapipe (llvmpipe LLVM 20.1.2, 256 bits), layered triangles with validation layers | Mesa 25.2.8-0ubuntu0.24.04.5 | Ubuntu 24.04.5 LTS | hosted-ci | `51b7d8102` | 2026-12-12 | [RHI raster suite](https://github.com/The-Ludus-Project/Ludus/actions/runs/48949723069/job/150555186244#step:27:2398) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5, stage-boundary raster timings with statistics requested and disabled | Metal (25G72) | macOS 26.6 | manual | `fa1e7f09f` | 2026-12-18 | [#3202 layered triangles, Perfetto and hair-bust pairs](https://github.com/The-Ludus-Project/Ludus/issues/3202#issuecomment-7852235727) | |
| Metal | `raster-pass-statistics` | Gap | physical | Apple M5 lists only `GPUTimestamp`. Vertex invocations, fragment invocations and passing samples are unavailable | Metal (25G72) | macOS 26.6 | manual | `fa1e7f09f` | 2026-12-18 | [Metal counter inventory](https://github.com/The-Ludus-Project/Ludus/issues/3202#issuecomment-7852235727) | [#3772](https://github.com/The-Ludus-Project/Ludus/issues/3772) |
| Vulkan | `raster-pass-statistics` | Gap | physical | Physical adapter run pending | — | Linux | manual | — | 2026-12-11 | [#2918 coverage fixture](../architecture/profiling-final.md#physical-raster-counts) | [#3200](https://github.com/The-Ludus-Project/Ludus/issues/3200) |
| D3D12 | `raster-pass-statistics` | Gap | physical | Physical adapter run pending | — | Windows | manual | — | 2026-12-11 | [#2918 coverage fixture](../architecture/profiling-final.md#physical-raster-counts) | [#3201](https://github.com/The-Ludus-Project/Ludus/issues/3201) |
| Metal | `compute-storage` | Passed | physical | Apple M5, RT1 receiver | Metal (25G72) | macOS 26.6 | manual | `792fc671a` | 2026-12-13 | [#2437 advisory bias trial](../architecture/renderer-systems.md#advisory-rt1-receiver-bias-trial) | |
| Metal | `compute-storage` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `792fc671a` | 2026-12-13 | [SDK skin input study](../architecture/renderer-systems.md#separating-skin-reflectance-and-diffusion) |  |
| Metal | `compute-storage` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `97ef0b2` | 2026-12-11 | [Oblique skin CPU/GPU capture](../architecture/renderer-systems.md#oblique-narrow-spot-reflection-study) | |
| Metal | `compute-storage` | Passed | physical | Apple M5 (skin retessellation) | Metal (25G72) | macOS 26.6 | manual | `ad598c9e8` | 2026-12-11 | [RT1 Editor and installed-SDK skin captures](../architecture/renderer-systems.md#surface-area-integration-under-retessellation) | |
| Metal | `compute-storage` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `a2b610c4b` | 2026-12-11 | [#1302 LUSL structured luminaire World and SDK captures](https://github.com/The-Ludus-Project/Ludus/issues/1302#issuecomment-7613678501) | |
| Metal | `inline-ray-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `b1c54a794` | 2026-12-12 | [#2119 initial proposal and world-cell replay](../architecture/renderer-sampling.md#initial-candidate-proposal-qualification) | |
| Metal | `inline-ray-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `e1e967155` | 2026-12-11 | [#2116 relocated SDK and continuation proposal qualification](../architecture/renderer-sampling.md#continuation-proposal-qualification) | |
| Metal | `inline-ray-queries` | Passed | physical | Apple M5 (uniform and mixed ray storage) | Metal (25G72) | macOS 26.6 | manual | `6904f98c5` | 2026-12-11 | [#2998 SDK readback and emitted kernels](../modules/tooling/shader-language.md#ray-storage-comparison) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `b1c54a794` | 2026-12-12 | [#2119 equal-time initial proposal benchmark](../architecture/renderer-sampling.md#initial-candidate-proposal-qualification) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `e1e967155` | 2026-12-11 | [#2116 primary and MIS kernel benchmark](../architecture/renderer-sampling.md#continuation-proposal-qualification) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `7a7af4be8` | 2026-12-14 | [#3555 terrain and woodland timings collected, frame p95 missed](https://github.com/The-Ludus-Project/Ludus/issues/3555#issuecomment-7720252325) | |
| Metal | `portable-raster` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `7a4e9a0d1` | 2026-12-14 | [#3555 per-view sky direction table, two matched poses and 24 GPU tests](https://github.com/The-Ludus-Project/Ludus/issues/3555#issuecomment-7714029462) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `7a4e9a0d1` | 2026-12-14 | [#3555 whole-frame and visibility timings collected, p95 budget missed](https://github.com/The-Ludus-Project/Ludus/issues/3555#issuecomment-7714029462) | |
| Metal | `portable-raster` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `a5e4fbf20` | 2026-12-14 | [#3555 matched clear-air readbacks and 24 GPU tests](https://github.com/The-Ludus-Project/Ludus/issues/3555#issuecomment-7713053313) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `a5e4fbf20` | 2026-12-14 | [#3555 subsystem sweep and frame timings, p95 budget missed](https://github.com/The-Ludus-Project/Ludus/issues/3555#issuecomment-7713053313) | |
| Metal | `portable-raster` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `eba0a5f95` | 2026-12-14 | [#3555 filtered atmosphere readbacks and renderer tests](https://github.com/The-Ludus-Project/Ludus/issues/3555#issuecomment-7710419804) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `eba0a5f95` | 2026-12-14 | [#3555 frame timings collected, p95 budget missed](https://github.com/The-Ludus-Project/Ludus/issues/3555#issuecomment-7710419804) | |
| Metal | `portable-raster` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `fc2e62b58` | 2026-12-14 | [#3553 Lagazuoi sky fallback readbacks and atmosphere tests](https://github.com/The-Ludus-Project/Ludus/issues/3553#issuecomment-7707533816) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `fc2e62b58` | 2026-12-14 | [#3553 Lagazuoi full-resolution sky fallback timings](https://github.com/The-Ludus-Project/Ludus/issues/3553#issuecomment-7707533816) | |
| Metal | `portable-raster` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `98154eb7c` | 2026-12-14 | [#3549 full-resolution Lagazuoi readback and atmosphere tests](https://github.com/The-Ludus-Project/Ludus/issues/3549#issuecomment-7706319764) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `98154eb7c` | 2026-12-14 | [#3549 Lagazuoi frame and deferred pass timings](https://github.com/The-Ludus-Project/Ludus/issues/3549#issuecomment-7706319764) | |
| Metal | `portable-raster` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `65e082f50` | 2026-12-12 | [#2885 point-light floor replay in Editor, Play and installed SDK](render-graph-authoring.md#point-light-floor-replay-on-metal) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `65e082f50` | 2026-12-12 | [#2885 cold and warm shadow frame timings](render-graph-authoring.md#point-light-floor-replay-on-metal) | |
| Metal | `portable-raster` | Passed | physical | Apple M5 (transparent draw selection) | Metal (25G72) | macOS 26.6 | manual | `f8e8b8a17` | 2026-12-12 | [#2980 World preview and relocated SDK composite](render-graph-authoring.md#select-and-order-draw-items) | |
| Metal | `portable-raster` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `90afe4dfb` | 2026-12-10 | [#2851 hosted Play and relocated World Release](https://github.com/The-Ludus-Project/Ludus/issues/2851#issuecomment-7599891978) | |
| Metal | `portable-raster` | Passed | physical | Apple M5, prefiltered debug stroke readback and installed SDK | Metal (25G72) | macOS 26.6 | manual | `2d8c07b7a` (trial) | 2026-12-11 | [Stroke qualification](../architecture/renderer-systems.md#prefiltered-debug-stroke-qualification) | |
| Metal | `timestamp-queries` | Passed | physical | Apple M5, installed SDK overlay timing | Metal (25G72) | macOS 26.6 | manual | `2d8c07b7a` (trial) | 2026-12-11 | [Stroke qualification](../architecture/renderer-systems.md#prefiltered-debug-stroke-qualification) | |
| Metal | `surface-presentation` | Passed | physical | iPhone 16 Pro, packaged M5 route | Metal (24B156) | iOS 27.2.1 | manual | `34319ae56` + #3594 instrumentation | 2026-12-15 | [#1234 actual drawable presentations](https://github.com/The-Ludus-Project/Ludus/pull/3594) | [Cold launches](https://github.com/The-Ludus-Project/Ludus/pull/3599) |
| Metal | `surface-presentation` | Passed | physical | M4, iPad Pro 11-inch, packaged M5 route | Metal (24B156) | iPadOS 27.2.1 | manual | `34319ae56` + #3594 instrumentation | 2026-12-15 | [#1234 actual drawable presentations](https://github.com/The-Ludus-Project/Ludus/pull/3594) and [rotation, touch and resume](https://github.com/The-Ludus-Project/Ludus/issues/1234#issuecomment-7750722149) | [Cold launches](https://github.com/The-Ludus-Project/Ludus/pull/3599) |
| Metal | `surface-presentation` | Passed | physical | Apple M5, Raster doorway fade at 2× | Metal (25G72) | macOS 26.6 | manual | `c9c3f7140` | 2026-12-12 | [#2829 relocated player and drawable pixels](https://github.com/The-Ludus-Project/Ludus/issues/2829#issuecomment-7662238090) | |
| Metal | `portable-raster` | Passed | physical | Apple M5, Raster doorway fade at 2× | Metal (25G72) | macOS 26.6 | manual | `c9c3f7140` | 2026-12-12 | [#2829 retained exports and lease retirement](https://github.com/The-Ludus-Project/Ludus/issues/2829#issuecomment-7662238090) | |
| Metal | `surface-presentation` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `90afe4dfb` | 2026-12-10 | [#2851 hosted Play and relocated World Release](https://github.com/The-Ludus-Project/Ludus/issues/2851#issuecomment-7599891978) | |
| Metal | `compute-storage` | Passed | physical | Apple M5 | Metal (25G72) | macOS 26.6 | manual | `8a2a819aa` | 2026-12-11 | [Paired finite-slab reference skin](../architecture/renderer-systems.md#metal-finite-slab-validation) | |
| Metal | `compute-storage` | Passed | physical | Apple M5, 9,232-byte native graph record shared by ordered compute passes (`native_edge_table`) | Metal (25G72) | macOS 26.6 | manual | `44bae703b` | 2026-12-13 | [#2222 oversized native record](https://github.com/The-Ludus-Project/Ludus/pull/3355) | |
| Vulkan | `compute-storage` | Gap | physical | Skin input study pending | — | — | manual | `792fc671a` | 2026-12-13 | [SDK skin input study](../architecture/renderer-systems.md#separating-skin-reflectance-and-diffusion) | [#3368](https://github.com/The-Ludus-Project/Ludus/issues/3368) |
| Vulkan | `compute-storage` | Passed | software | llvmpipe (LLVM 20.1.2, 256 bits) (#2491 Editor replay) | Mesa 25.2.8-0ubuntu0.24.04.5 (LLVM 20.1.2) | Ubuntu 24.04.5 LTS | hosted-ci | `1fd03a5f0` | 2026-12-11 | [#2491 Editor replay](https://github.com/The-Ludus-Project/Ludus/actions/runs/48765080306/job/149918766156) | |
| Vulkan | `compute-storage` | Passed | software | llvmpipe (LLVM 20.1.2, 256 bits), analytic Lambertian radiance from the named Editor and relocated SDK exports, with paired CPU and GPU reference captures | Mesa 25.2.8-0ubuntu0.24.04.5 | Ubuntu 24.04.5 LTS | hosted-ci | `1e96b3d9d` | 2026-12-11 | [#2570 radiance captures](https://github.com/The-Ludus-Project/Ludus/actions/runs/48913583336/artifacts/16590648384) | |
| Vulkan | `compute-storage` | Gap | physical | Oblique skin fixture pending on a physical adapter | — | — | manual | `97ef0b2` | 2026-12-11 | [Oblique skin CPU/GPU capture](../architecture/renderer-systems.md#oblique-narrow-spot-reflection-study) | [#3132](https://github.com/The-Ludus-Project/Ludus/issues/3132) |
| Vulkan | `inline-ray-queries` | Gap | software | llvmpipe (LLVM 20.1.2, 256 bits) | Mesa 25.2.8-0ubuntu0.24.04.5 | Ubuntu 24.04.5 LTS | hosted-ci | `e57c923b9` | 2026-12-05 | [Development and SDK](https://github.com/The-Ludus-Project/Ludus/actions/runs/47503377465/job/145627062410) | [#2997](https://github.com/The-Ludus-Project/Ludus/issues/2997) |
| Vulkan | `inline-ray-queries` | Gap | physical | None available; Intel UHD Graphics 620 has no ray queries | — | — | manual | `e57c923b9` | 2026-12-05 | [#1385 remaining steps](https://github.com/The-Ludus-Project/Ludus/issues/1385#issuecomment-7447950643) | [#2997](https://github.com/The-Ludus-Project/Ludus/issues/2997) |
| Metal | `inline-ray-queries` | Gap | physical | Apple M5, Khronos anisotropy World and installed SDK capture pending device access | — | macOS (pending) | manual | — | 2026-12-11 | [#3134 workload](https://github.com/The-Ludus-Project/Ludus/issues/3134) | [#3134](https://github.com/The-Ludus-Project/Ludus/issues/3134) |
| Vulkan | `inline-ray-queries` | Gap | physical | Intel UHD Graphics 620, Khronos anisotropy World and installed SDK workload requires an inline-ray-capable adapter | Mesa 26.2.4-1ubuntu1~26.04.1 | Ubuntu 26.04.1 LTS | manual | — | 2026-12-11 | [#3135 workload](https://github.com/The-Ludus-Project/Ludus/issues/3135) | [#3135](https://github.com/The-Ludus-Project/Ludus/issues/3135) |
| Vulkan | `inline-ray-queries` | Gap | physical | Intel UHD Graphics 620; ReSTIR DI initial proposal and world-cell installed SDK replay requires an inline-ray-capable adapter | — | Linux (pending) | manual | `a32613e56` | 2026-12-12 | [#2119 Metal-only acceptance](https://github.com/The-Ludus-Project/Ludus/issues/2119#issuecomment-7651025081) | [#3319](https://github.com/The-Ludus-Project/Ludus/issues/3319) |
| Vulkan | `timestamp-queries` | Gap | physical | ReSTIR DI equal-time initial proposal benchmark pending the inline-ray workload above | — | Linux (pending) | manual | `a32613e56` | 2026-12-12 | [#2119 Metal-only acceptance](https://github.com/The-Ludus-Project/Ludus/issues/2119#issuecomment-7651025081) | [#3319](https://github.com/The-Ludus-Project/Ludus/issues/3319) |
| Vulkan | `compute-storage` | Passed | software | llvmpipe (LLVM 21.1.8), Khronos anisotropy World and installed SDK (`ComputeBvh`), paired RT1 transport and PDF | Mesa 26.0.8-1ubuntu0.3 | Ubuntu 26.04.1 LTS | manual | `604a04832` | 2026-12-11 | [#1397 compute qualification](https://github.com/The-Ludus-Project/Ludus/issues/1397#issuecomment-7613778796) | |
| Vulkan | `compute-storage` | Passed | physical | Intel UHD Graphics 620 (WHL GT2, 8086:3ea0), Khronos anisotropy World and installed SDK (`ComputeBvh`), paired RT1 transport and PDF | Mesa 26.2.4-1ubuntu1~26.04.1 | Ubuntu 26.04.1 LTS | manual | `604a04832` | 2026-12-11 | [#1397 physical compute qualification](https://github.com/The-Ludus-Project/Ludus/issues/1397#issuecomment-7613913534) | |
| Vulkan | `portable-raster` | Passed | physical | Intel UHD Graphics 620 (WHL GT2), Crossing Sheets ordered fragment storage | Mesa 26.2.4-1ubuntu1~26.04.1 | Ubuntu 26.04.1 LTS | manual | `8086d422f` | 2026-12-13 | [Trial results](benchmark-scenes.md#vulkan-results-on-intel-uhd-graphics-620) | |
| Vulkan | `rgba16float-color-attachment` | Passed | physical | Intel UHD Graphics 620 (WHL GT2), Crossing Sheets blend and four-sample resolve | Mesa 26.2.4-1ubuntu1~26.04.1 | Ubuntu 26.04.1 LTS | manual | `8086d422f` | 2026-12-13 | [Trial results](benchmark-scenes.md#vulkan-results-on-intel-uhd-graphics-620) | |
| Vulkan | `timestamp-queries` | Passed | physical | Intel UHD Graphics 620 (WHL GT2), Crossing Sheets pass and frame timings | Mesa 26.2.4-1ubuntu1~26.04.1 | Ubuntu 26.04.1 LTS | manual | `8086d422f` | 2026-12-13 | [Trial results](benchmark-scenes.md#vulkan-results-on-intel-uhd-graphics-620) | |
| Vulkan | `portable-raster` | Passed | physical | Intel UHD Graphics 620 (WHL GT2, 8086:3ea0) | Mesa 26.0.8-1ubuntu0.3 | Ubuntu 26.04.1, Wayland | manual | `4dee942b7` | 2026-12-02 | [#1236 R7c Sponza check](https://github.com/The-Ludus-Project/Ludus/issues/1236#issuecomment-7345559260) | |
| Vulkan | `portable-raster` | Passed | physical | Intel UHD Graphics 620 (WHL GT2, 8086:3ea0), packaged World Spawn dust and Painter readback | Mesa 26.0.8-1ubuntu0.3 | Ubuntu 26.04.1, Wayland | manual | `c5f3e25ae` + #1427 | 2026-12-11 | [World demo Spawn dust evidence](../examples/world-demo.md#native-vulkan-evidence) | |
| Vulkan | `compute-storage` | Passed | physical | Intel UHD Graphics 620 (WHL GT2); prepared emitter SDK selector | Mesa 26.0.8-1ubuntu0.3 | Ubuntu 26.04.1 LTS | manual | `83e10965c` | 2026-12-11 | [#2118 installed SDK selector](https://github.com/The-Ludus-Project/Ludus/issues/2118#issuecomment-7614253932) |  |
| Vulkan | `compute-storage` | Passed | software | lavapipe (llvmpipe, LLVM 21.1.8); prepared emitter SDK selector | Mesa 26.0.8-1ubuntu0.3 (LLVM 21.1.8) | Ubuntu 26.04.1 LTS | manual | `83e10965c` | 2026-12-11 | [#2118 installed SDK selector](https://github.com/The-Ludus-Project/Ludus/issues/2118#issuecomment-7614253932) |  |
| Vulkan | `timestamp-queries` | Passed | physical | Intel UHD Graphics 620 (8086:3ea0) | Mesa 26.2.4-1ubuntu1~26.04.1 | Ubuntu 26.04.1 LTS | manual | `0a37f6f39` | 2026-12-13 | [#3122 frame and pass timestamps](https://github.com/The-Ludus-Project/Ludus/issues/3122) | |
| Vulkan | `surface-presentation` | Passed | physical | Intel UHD Graphics 620 | Mesa 26.0.8 | Ubuntu, Wayland | manual | `b25e4e62a` | 2026-12-02 | [#1236 Wayland presentation and recovery control](https://github.com/The-Ludus-Project/Ludus/issues/1236#issuecomment-7347259951) | |
| Vulkan | `surface-presentation` | Passed | physical | Qualcomm Adreno 740, Galaxy Z Flip5 (SM-F731N), packaged M5 route | Vulkan 1.3.128, driver version 2150252545 | Android 17 | manual | `34319ae56` + #3594 instrumentation | 2026-12-15 | [#1234 SurfaceFlinger presentation and focus recovery](https://github.com/The-Ludus-Project/Ludus/pull/3594) | [Display pacing and cold launches](https://github.com/The-Ludus-Project/Ludus/pull/3599) |
| Vulkan | `surface-presentation` | Passed | physical | Qualcomm Adreno 740, Galaxy Z Flip5 (SM-F731N), M3 portrait and landscape | Vulkan 1.3.128, driver version 2150252545 | Android 17 (F731NKSU6HZIJ) | manual | `6d4683590` | 2026-12-11 | [#3189 oriented M3 presentation and touch](https://github.com/The-Ludus-Project/Ludus/pull/3189) | |
| Metal | `gpu-fault-diagnostics` | Gap | physical | Apple silicon, dedicated fault host pending | — | — | manual | — | 2026-12-11 | [#2926 workflow](../architecture/graphics-debugging.md#device-loss-diagnostics-on-metal-and-vulkan) | [#3193](https://github.com/The-Ludus-Project/Ludus/issues/3193) |
| Vulkan | `gpu-fault-diagnostics` | Passed | physical | Intel UHD Graphics 620 (WHL GT2), core transfer markers | Mesa 26.2.4 | Ubuntu 26.04.1 LTS | manual | `f54060017` | 2026-12-16 | [Physical loss, Editor message and World timing](https://github.com/The-Ludus-Project/Ludus/issues/3194#issuecomment-7790046250), approximate pass 310, GPU preview transport | |
| Vulkan | `device-loss-recovery` | Passed | physical | Intel UHD Graphics 620 (WHL GT2) | Mesa 26.2.4 | Ubuntu 26.04.1, GNOME 50.1 Wayland | manual | `f54060017` | 2026-12-16 | [i915 reset, retained Editor image, rejected stale handles and fresh Wayland present](https://github.com/The-Ludus-Project/Ludus/issues/3194#issuecomment-7790046250) | |
| Vulkan | `compute-storage` | Gap | physical | Finite-slab skin fixture pending | — | — | manual | `8a2a819aa` | 2026-12-11 | [Paired finite-slab reference skin](../architecture/renderer-systems.md#metal-finite-slab-validation) | [#3150](https://github.com/The-Ludus-Project/Ludus/issues/3150) |
| D3D12 | `portable-raster` | Passed | software | WARP | WARP (version not recorded) | Windows (GitHub-hosted) | hosted-ci | `e57c923b9` | 2026-12-05 | [Windows Direct3D 12 bring-up](https://github.com/The-Ludus-Project/Ludus/actions/runs/47503377465/job/145627008604) | |
| D3D12 | `portable-raster` | Gap | physical | None available | — | — | manual | `e57c923b9` | 2026-12-05 | [#1273 remaining steps](https://github.com/The-Ludus-Project/Ludus/issues/1273#issuecomment-7447948414) | [#1273](https://github.com/The-Ludus-Project/Ludus/issues/1273) |
| D3D12 | `surface-presentation` | Gap | physical | None available | — | — | manual | `e57c923b9` | 2026-12-05 | [#1301](https://github.com/The-Ludus-Project/Ludus/issues/1301#issuecomment-7447941284) smoke evidence | [#1273](https://github.com/The-Ludus-Project/Ludus/issues/1273#issuecomment-7686750278) |
| D3D12 | `compute-storage` | Gap | physical | Skin input study pending | — | — | manual | `792fc671a` | 2026-12-13 | [SDK skin input study](../architecture/renderer-systems.md#separating-skin-reflectance-and-diffusion) | [#3368](https://github.com/The-Ludus-Project/Ludus/issues/3368) |
| D3D12 | `compute-storage` | Gap | physical | Finite-slab skin fixture pending | — | — | manual | `8a2a819aa` | 2026-12-11 | [Paired finite-slab reference skin](../architecture/renderer-systems.md#metal-finite-slab-validation) | [#3150](https://github.com/The-Ludus-Project/Ludus/issues/3150) |
| D3D12 | `compute-storage` | Passed | software | WARP, 9,232-byte native graph record through writable and read-only raw views (`native_edge_table`) | WARP (version not recorded) | Windows (GitHub-hosted) | hosted-ci | `c1531d9b4` | 2026-12-13 | [Windows Direct3D 12 Ninja job](https://github.com/The-Ludus-Project/Ludus/actions/runs/49083073857/job/150982333142) | |
| D3D12 | `compute-storage` | Gap | physical | Byte-address native record (`native_edge_table`, Sample UTD Editor and installed SDK) pending a physical adapter | — | Windows (pending) | manual | `44bae703b` | 2026-12-13 | [#2222 oversized native record](https://github.com/The-Ludus-Project/Ludus/pull/3355) | [#3353](https://github.com/The-Ludus-Project/Ludus/issues/3353) |
| WebGPU | `surface-presentation` | Passed | physical | Intel UHD Graphics 620 (Intel gen-9, `isFallbackAdapter=false`) | Chromium 140.0.7339.186, Mesa | Ubuntu, Wayland | manual | `4dee942b7` | 2026-12-02 | [#1236 hosted physical-browser check](https://github.com/The-Ludus-Project/Ludus/issues/1236#issuecomment-7346681541) | |
| WebGPU | `surface-presentation` | Passed | software | SwiftShader | SwiftShader (version not recorded) | Ubuntu 24.04 (GitHub-hosted) | hosted-ci | `e57c923b9` | 2026-12-05 | [Packaged browser tests (software GPU)](https://github.com/The-Ludus-Project/Ludus/actions/runs/47503377465/job/145634676581) | |
| Vulkan | `compute-storage` | Passed | physical | Intel UHD Graphics 620 (WHL GT2), fixed-hit fiber integrals | Mesa 26.0.8 | Ubuntu 26.04.1 | manual | `4fe3367b0` | 2026-12-11 | [#3143 native fiber parity](https://github.com/The-Ludus-Project/Ludus/pull/3143) | |
| Vulkan | `compute-storage` | Passed | physical | Intel UHD Graphics 620 (WHL GT2), compact strand traversal and reference capture | Mesa 26.0.8 | Ubuntu 26.04.1 | manual | `e5225cf6e` | 2026-12-11 | [#3174 paired strand capture](https://github.com/The-Ludus-Project/Ludus/pull/3174), [full-lock timing](benchmark-scenes.md#build-and-trace-the-compact-curved-strand-hierarchy) | |
| WebGPU | `compute-storage` | Gap | physical | Skin input study pending | — | — | manual | `792fc671a` | 2026-12-13 | [SDK skin input study](../architecture/renderer-systems.md#separating-skin-reflectance-and-diffusion) | [#3368](https://github.com/The-Ludus-Project/Ludus/issues/3368) |
| WebGPU | `compute-storage` | Passed | software | SwiftShader | SwiftShader (version not recorded) | Ubuntu 24.04 (GitHub-hosted) | hosted-ci | `e57c923b9` | 2026-12-05 | [Packaged browser tests (software GPU)](https://github.com/The-Ludus-Project/Ludus/actions/runs/47503377465/job/145634676581) | |
| WebGPU | `compute-storage` | Gap | physical | Not yet run | — | — | manual | `e57c923b9` | 2026-12-05 | [#1298 remaining steps](https://github.com/The-Ludus-Project/Ludus/issues/1298#issuecomment-7447948767) | [#1298](https://github.com/The-Ludus-Project/Ludus/issues/1298), [#3150](https://github.com/The-Ludus-Project/Ludus/issues/3150) |
| WebGPU | `compute-storage` | Passed | physical | Intel UHD Graphics 620 (gen-9, `isFallbackAdapter=false`) | Chromium 140.0.7339.186, Mesa | Ubuntu 26.04.1, Wayland | manual | `3829f0016` | 2026-12-12 | [Editor shared World edit and Compute replay](https://github.com/The-Ludus-Project/Ludus/pull/3186#validation) · [Installed-SDK fixture](render-graph-authoring.md#choose-a-browser-raster-fallback) | |
| WebGL 2 | `portable-raster` | Passed | physical | Intel UHD Graphics 620 (8086:3ea0) | Chromium 140.0.7339.186, ANGLE Vulkan 1.4.335, Mesa | Ubuntu 26.04.1, Wayland | manual | `3829f0016` | 2026-12-12 | [Editor shared World edit and Linear8 replay](https://github.com/The-Ludus-Project/Ludus/pull/3186#validation) · [Installed-SDK fixture](render-graph-authoring.md#choose-a-browser-raster-fallback) | |
| Metal | `portable-raster` | Passed | physical | Apple M5, T2 static terrain GPU suite and installed-SDK consumer | Metal (25G72) | macOS 26.6 | manual | `fb24b16e6` | 2026-12-13 | [#3351 validation](https://github.com/The-Ludus-Project/Ludus/pull/3351) | |
| Metal | `portable-raster` | Passed | physical | Apple M5, T2 motion precision (`TerrainStaticRenderer`, saved World viewport, and independently launched installed-SDK consumer) | Metal (25G72) | macOS 26.6 | manual | `6b5016f17` + #3444 | 2026-12-16 | [T2 motion-precision evidence](../modules/graphics/terrain.md#t2-motion-precision-evidence) | |
| Metal | `portable-raster` | Passed | physical | Apple M5, T3 stitched terrain and opening sweep | Metal (25G72) | macOS 26.6 | manual | `8c8262063` | 2026-12-13 | [#3534 validation](https://github.com/The-Ludus-Project/Ludus/pull/3534) | |
| Metal | `portable-raster` | Passed | physical | Apple M5, T4 seam-crossing terrain stroke on the native World viewport (Debug) | Metal (25G72) | macOS 26.6 | manual | `8e7ff67d8` + #1201 | 2026-12-16 | [Measure a seam-crossing stroke](../architecture/terrain.md#measure-a-seam-crossing-stroke) | Latency only; no frame-time budget is claimed. |
| Metal | `portable-raster` | Passed | physical | Apple M5, Lagazuoi World, Play and packaged Release SDK | Metal (25G72) | macOS 26.6 | manual | `68ad8b0f2` | 2026-12-15 | [Lagazuoi results](../modules/graphics/terrain.md#lagazuoi-results) | Pixel parity passed. One of three runs exceeded the added raster allowance. Keep opt-in. |
| Vulkan | `portable-raster` | Passed | software | lavapipe, T2 static terrain GPU suite (#3076, before `Poll` staging) | Mesa 25.2.8-0ubuntu0.24.04.5 | Ubuntu 24.04.5 LTS | hosted-ci | `4baf83ad6` | 2026-12-09 | [ASan and UBSan (1/4)](https://github.com/The-Ludus-Project/Ludus/actions/runs/48402807006/job/148657489729) | |
| WebGPU | `portable-raster` | Passed | software | SwiftShader, T2 static terrain installed-SDK consumer | Chromium 140.0.7339.186, SwiftShader | Ubuntu 24.04 (GitHub-hosted) | hosted-ci | `ffe5aa3d8` | 2026-12-13 | [Packaged browser tests (software GPU)](https://github.com/The-Ludus-Project/Ludus/actions/runs/49125048983/job/151122339877) | |
| WebGL 2 | `portable-raster` | Passed | software | SwiftShader, T2 static terrain installed-SDK consumer (forced and Auto without WebGPU) | Chromium 140.0.7339.186, ANGLE SwiftShader | Ubuntu 24.04 (GitHub-hosted) | hosted-ci | `ffe5aa3d8` | 2026-12-13 | [Packaged browser tests (software GPU)](https://github.com/The-Ludus-Project/Ludus/actions/runs/49125048983/job/151122339877) | |
| Vulkan | `portable-raster` | Passed | physical | Intel(R) UHD Graphics 620 (WHL GT2, 8086:3ea0), T2 static terrain GPU suite and installed-SDK consumer | Mesa 26.2.4-1ubuntu1~26.04.1 | Ubuntu 26.04.1 LTS | manual | `4cfa3f59a` | 2026-12-16 | [#3629 physical Vulkan run](https://github.com/The-Ludus-Project/Ludus/issues/3629#issuecomment-7785819066) | |
| WebGPU | `portable-raster` | Passed | physical | Apple M5 (`metal-3`, `isFallbackAdapter=false`), T2 static terrain installed-SDK consumer | Chromium 156.0.8078.129, Dawn Metal | macOS 26.6 | manual | `ad4876c0f` | 2026-12-16 | [#3446 physical browser run](https://github.com/The-Ludus-Project/Ludus/issues/3446#issuecomment-7780867666) | |
| WebGL 2 | `portable-raster` | Passed | physical | Apple M5, T2 static terrain installed-SDK consumer | Chromium 156.0.8078.129, ANGLE Metal | macOS 26.6 | manual | `ad4876c0f` | 2026-12-16 | [#3446 physical browser run](https://github.com/The-Ludus-Project/Ludus/issues/3446#issuecomment-7780867666) | |
| D3D12 | `portable-raster` | Gap | software | WARP, T2 static terrain; no Windows job runs the suite | — | Windows | hosted-ci | `137cfa552` | 2026-12-13 | [#1199 remaining pairs](https://github.com/The-Ludus-Project/Ludus/issues/1199#issuecomment-7667459336) | [#3447](https://github.com/The-Ludus-Project/Ludus/issues/3447) |
| D3D12 | `portable-raster` | Gap | physical | T2 static terrain; no physical adapter available | — | Windows | manual | `137cfa552` | 2026-12-13 | [#1199 remaining pairs](https://github.com/The-Ludus-Project/Ludus/issues/1199#issuecomment-7667459336) | [#3447](https://github.com/The-Ludus-Project/Ludus/issues/3447), [#1273](https://github.com/The-Ludus-Project/Ludus/issues/1273) |
| WebGL 2 | `rgba16float-color-attachment` | Passed | physical | Intel UHD Graphics 620 (8086:3ea0) | Chromium 140.0.7339.186, ANGLE Vulkan 1.4.335, Mesa | Ubuntu 26.04.1, Wayland | manual | `2d8c07b7a` + #2223 | 2026-12-11 | [HDR attachment control and portable fallback](render-graph-authoring.md#choose-a-browser-raster-fallback) | |
| Metal | `gpu-annotations` | Passed | physical | Apple M5; textures and nested scopes inspected in Xcode 27.2 | Metal (driver version not recorded) | macOS 26.6 | manual | `81886bd7d` | 2026-11-22 | [#1255 Xcode inspection](https://github.com/The-Ludus-Project/Ludus/issues/1255#issuecomment-7086807915) | |
| Vulkan | `gpu-annotations` | Passed | physical | Intel UHD Graphics 620 (WHL GT2); headless, Wayland disabled; buffers, color/depth textures and nested scopes in RenderDoc 1.47 | Mesa 26.0.8-1ubuntu0.3 | Ubuntu 26.04.1 | manual | `6a8ee3979` | 2026-11-22 | [#1255 Linux validation](https://github.com/The-Ludus-Project/Ludus/issues/1255#issuecomment-7586598324); [later G3 replay evidence](https://github.com/The-Ludus-Project/Ludus/issues/1258#issuecomment-7263074200) | |
| Vulkan | `gpu-annotations` | Gap | physical | Intel UHD Graphics 620 (WHL GT2); Wayland-enabled build; RenderDoc 1.47 rejects the surface extension | Mesa 26.0.8-1ubuntu0.3 | Ubuntu 26.04.1 | manual | `6a8ee3979` | 2026-11-22 | [#1255 capture-route limit](https://github.com/The-Ludus-Project/Ludus/issues/1255#issuecomment-7586598324) | [#3100](https://github.com/The-Ludus-Project/Ludus/issues/3100) |
| D3D12 | `gpu-annotations` | Gap | physical | No physical Windows adapter available for this validation; capture/replay inspection pending | — | Windows (not run) | manual | `6a8ee3979` | 2026-12-10 | [#1255 coverage reconciliation](https://github.com/The-Ludus-Project/Ludus/issues/1255#issuecomment-7586598324) | [#2192](https://github.com/The-Ludus-Project/Ludus/issues/2192) |
| WebGPU | `gpu-annotations` | Gap | physical | Intel UHD Graphics 620 / Apple M5 available; browser annotation inspection pending | — | Browser (not run) | manual | `6a8ee3979` | 2026-12-10 | [#1255 coverage reconciliation](https://github.com/The-Ludus-Project/Ludus/issues/1255#issuecomment-7586598324) | [#2194](https://github.com/The-Ludus-Project/Ludus/issues/2194) |
| Metal | `gpu-annotations` | Passed | physical | Apple M5, G3 Default and ZPrepass render pipeline states in Xcode 27.2 (27B52) | Metal (25G72) | macOS 26.6 | manual | `36eaad947` | 2026-12-11 | [G0 program labels in Xcode](../architecture/graphics-debugging.md#g0-pipeline-name-qualification-with-the-g3-fixture) | |
| Vulkan | `gpu-annotations` | Passed | physical | Intel UHD Graphics 620 (WHL GT2), headless G3 bound pipeline names in RenderDoc 1.47 and matching images with debug utilities disabled | Mesa 26.2.4-1ubuntu1~26.04.1 | Ubuntu 26.04.1 | manual | `ffe5aa3d8` | 2026-12-13 | [G0 pipeline names and control](../architecture/graphics-debugging.md#g0-pipeline-name-qualification-with-the-g3-fixture) · [#3178](https://github.com/The-Ludus-Project/Ludus/issues/3178) | |
| Metal | `gpu-annotations` | Passed | physical | Apple M5, Xcode 27.3 (27C47) showed TLAS `RayQuery/Scene` and BLAS `RayQuery/Geometry` at frame 1 dispatch 14 | Metal 373.7 | macOS 26.6 (25G72) | manual | `92f9fe487` | 2026-12-19 | [#3249 replay and control](../architecture/graphics-debugging.md#inspect-ray-geometry-and-scene-names) | |
| Vulkan | `gpu-annotations` | Gap | physical | RenderDoc BLAS, TLAS and storage buffer inspection needs inline ray queries, unavailable on the Intel UHD Graphics 620 | — | Linux (pending) | manual | `92f9fe487` | 2026-12-19 | [#3249 ray query fixture](../architecture/graphics-debugging.md#inspect-ray-geometry-and-scene-names) | [#3821](https://github.com/The-Ludus-Project/Ludus/issues/3821) |
| D3D12 | `gpu-annotations` | Gap | physical | Pipeline-state and root-signature names in PIX, physical Windows adapter pending | — | Windows (pending) | manual | `d0150e1c4` | 2026-12-11 | [Merged naming implementation](https://github.com/The-Ludus-Project/Ludus/pull/3162) | [#1273](https://github.com/The-Ludus-Project/Ludus/issues/1273) |
| Metal | `detached-gpu-replay` | Passed | physical | Apple M5; Cocoa selected-World Editor in Xcode 27.2 | Metal (25G72) | macOS 26.6 | manual | `5da6f21e6` | 2026-12-04 | [#1260 Editor attachment and shader-revision replay](https://github.com/The-Ludus-Project/Ludus/issues/1260#issuecomment-7418056910) | |
| Metal | `detached-gpu-replay` | Passed | physical | Apple M5; installed SDK compute in Xcode 27.2 | Metal (25G72) | macOS 26.6 | manual | `a2b610c4b` | 2026-12-10 | [#1260 SDK replay and generated Metal stepping](https://github.com/The-Ludus-Project/Ludus/issues/1260#issuecomment-7599213551) | |
| Vulkan | `detached-gpu-replay` | Passed | physical | Intel UHD Graphics 620; headless installed SDK in RenderDoc 1.47 | Mesa 26.2.4 | Ubuntu | manual | `5c80ee72a` | 2026-12-02 | [#1260 SDK resolve, texture, shader-revision and debugger checks](https://github.com/The-Ludus-Project/Ludus/issues/1260#issuecomment-7365616941) | |
| Vulkan | `detached-gpu-replay` | Gap | physical | Intel UHD Graphics 620; selected-World Editor route pending runner and agent device access | — | Linux | manual | `e57c923b9` | 2026-12-10 | [#1260 backend scope](https://github.com/The-Ludus-Project/Ludus/issues/1260#issuecomment-7599213551) | [#3117](https://github.com/The-Ludus-Project/Ludus/issues/3117) |
| D3D12 | `detached-gpu-replay` | Gap | physical | No physical Windows adapter available; installed SDK and Editor or hosted PIX replay pending | — | Windows | manual | `e57c923b9` | 2026-12-10 | [#1260 backend scope](https://github.com/The-Ludus-Project/Ludus/issues/1260#issuecomment-7599213551) | [#3116](https://github.com/The-Ludus-Project/Ludus/issues/3116) |
| Vulkan | `surface-presentation` | Passed | physical | Intel UHD Graphics 620 (WHL GT2); native World signed charts | Mesa ANV | Ubuntu, Wayland | manual | `60477ea9b` | 2026-12-02 | [#2759 native seam replay](https://github.com/The-Ludus-Project/Ludus/pull/2759), [fixed-camera panel measurements](../architecture/renderer-systems.md#native-viewport-comparison) | |
| Metal | `surface-presentation` | Passed | physical | Apple M5, World viewport at 1×, 1.5× and 2× | Metal (25G72) | macOS 26.6, Cocoa | manual | `693b044b3` | 2026-12-13 | [#1497 density measurements](runtime-profiling.md#world-viewport-density), [earlier signed charts](https://github.com/The-Ludus-Project/Ludus/issues/1378#issuecomment-7415201395) | |
| D3D12 | `surface-presentation` | Gap | physical | No physical Windows adapter available; native World signed charts | — | Windows (pending) | manual | `e57c923b9` | 2026-12-11 | [Windows Editor WARP scope](editor-workspace.md#windows-authoring-viewport) | [#3124](https://github.com/The-Ludus-Project/Ludus/issues/3124) |
| Vulkan | `upload-ring-accounting` | Passed | physical | Intel(R) UHD Graphics 620 (WHL GT2) | Mesa 26.0.8-1ubuntu0.3 | Ubuntu 26.04.1 LTS | manual | `d1a6dbf71` | 2026-12-11 | [#1295 installed SDK readback](https://github.com/The-Ludus-Project/Ludus/issues/1295#issuecomment-7614820401) |  |
| Metal | `upload-ring-accounting` | Passed | physical | Apple M5; installed SDK raster consumer, also under Metal API and GPU validation | Metal (25G72) | macOS 26.6 | manual | `eb224cba8` | 2026-12-19 | [#3157 installed SDK readback](https://github.com/The-Ludus-Project/Ludus/issues/3157#issuecomment-7871023610) |  |
| D3D12 | `upload-ring-accounting` | Gap | physical | Hardware run pending | — | Windows | manual | `d1a6dbf71` | 2026-12-11 | [#1295 native scope](https://github.com/The-Ludus-Project/Ludus/issues/1295#issuecomment-7614820401) | [#3156](https://github.com/The-Ludus-Project/Ludus/issues/3156) |
| Metal | `portable-raster` | Passed | physical | Apple M5, RGBA8 visibility and installed SDK label replay. Instance 253 wrote alpha 254, all 6144 labels and triangles matched, and 255 renderables produced no PNGs | Metal (25G72) | macOS 26.6 | manual | `396b9fce4` | 2026-12-19 | [#3238 Metal checks](https://github.com/The-Ludus-Project/Ludus/pull/3837) | |
| Metal | `compute-storage` | Passed | physical | Apple M5, opaque material resolve shaded instance 253 without failed pixels. After rejecting 255 renderables the next frame matched all 24576 bytes | Metal (25G72) | macOS 26.6 | manual | `396b9fce4` | 2026-12-19 | [#3238 Metal checks](https://github.com/The-Ludus-Project/Ludus/pull/3837) | |
| Metal | `compute-storage` | Passed | physical | Apple M5; LUSL wave-3 render-graph template parity (`[lusl-parity]`, 4288 assertions) and the visibility-identity check, including a package cooked from Sample `df90dc2` | Metal (25G72) | macOS 26.6 | manual | `9500d4a05` | 2026-12-13 | [#1737 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/1737#issuecomment-7668435012) | |
| Vulkan | `compute-storage` | Gap | physical | LUSL wave-3 render-graph template parity (`[lusl-parity]`); Lavapipe batch runs skip native-query sections | — | Linux | manual | `ccd0a79d7` | 2026-12-12 | [#1737 coverage gap](https://github.com/The-Ludus-Project/Ludus/issues/1737#issuecomment-7647841714) | [#3292](https://github.com/The-Ludus-Project/Ludus/issues/3292) |
| D3D12 | `compute-storage` | Gap | physical | LUSL wave-3 render-graph template parity (`[lusl-parity]`); no Windows job builds these cases | — | Windows | manual | `ccd0a79d7` | 2026-12-12 | [#1737 coverage gap](https://github.com/The-Ludus-Project/Ludus/issues/1737#issuecomment-7647841714) | [#3293](https://github.com/The-Ludus-Project/Ludus/issues/3293) |
| Metal | `compute-storage` | Passed | physical | Apple M5; render-graph query providers (`Loop` slot default and `Bvh` option choice) against `TriangleLoop` and `ComputeBvh` controls, 0 different and 0 failure pixels, run twice | Metal (25G72) | macOS 26.6 | manual | `691cc1006` | 2026-12-17 | [Query provider test](render-graph-authoring.md#bind-triangle-query-providers) | |
| Vulkan | `compute-storage` | Gap | physical | Render-graph query providers; Lavapipe batch runs cover software Vulkan only | — | Linux | manual | `691cc1006` | 2026-12-17 | [#3683](https://github.com/The-Ludus-Project/Ludus/issues/3683) | [#3703](https://github.com/The-Ludus-Project/Ludus/issues/3703) |
| D3D12 | `compute-storage` | Gap | physical | Render-graph query providers; no Windows job builds these cases | — | Windows | manual | `691cc1006` | 2026-12-17 | [#3683](https://github.com/The-Ludus-Project/Ludus/issues/3683) | [#3703](https://github.com/The-Ludus-Project/Ludus/issues/3703) |
| Metal | `compute-storage` | Passed | physical | Apple M5; smooth copper mirror r_p / r_s amplitude ratio and phase, CPU oracle and GPU within 2e-5 per pixel | Metal (25G72) | macOS 26.6 | manual | `abd53e04c` | 2026-12-12 | [#2953 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2953#issuecomment-7655840189) | |
| Metal | `compute-storage` | Passed | physical | Apple M5; polarization-frame singularity sweep (`wave_polarization_sweep_gpu_tests`), CPU oracle and GPU | Metal (25G72) | macOS 26.6 | manual | `f3e4586ce` | 2026-12-13 | [#2954 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2954#issuecomment-7675904434) | |
| Metal | `compute-storage` | Passed | physical | Apple M5; measured copper index spectrum in visible-spectrum polarimetric captures, CPU oracle and GPU within 2e-5 (smooth) and 1e-4 (rough) per pixel | Metal (25G72) | macOS 26.6 | manual | `9e083868e` | 2026-12-13 | [#2955 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2955#issuecomment-7679920452) | |
| Vulkan | `compute-storage` | Gap | physical | Polarimetric conductor wave tracing (#2953 smooth mirror, #2954 frame sweep, #2955 measured spectra) pending a physical adapter | — | Linux (pending) | manual | `9e083868e` | 2026-12-13 | [#2955 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2955#issuecomment-7679920452) | [#3445](https://github.com/The-Ludus-Project/Ludus/issues/3445) |
| D3D12 | `compute-storage` | Gap | physical | Polarimetric conductor wave tracing (#2953, #2954, #2955) pending a physical adapter | — | Windows (pending) | manual | `9e083868e` | 2026-12-13 | [#2955 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2955#issuecomment-7679920452) | [#3445](https://github.com/The-Ludus-Project/Ludus/issues/3445) |
| WebGPU | `compute-storage` | Gap | physical | Polarimetric conductor wave tracing (#2953, #2954, #2955); `ludus_renderer_render_tests` has no browser build, so no harness yet | — | — | manual | `9e083868e` | 2026-12-13 | [#2955 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2955#issuecomment-7679920452) | [#3445](https://github.com/The-Ludus-Project/Ludus/issues/3445) |
| Metal | `compute-storage` | Passed | physical | Apple M5; birefringent plate between polarizers, CPU oracle and GPU within 5e-5 of the Jones polariscope (monochromatic) and 1e-4 parity (visible spectrum) | Metal (25G72) | macOS 26.6 | manual | `0edb03541` | 2026-12-13 | [#2960 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2960#issuecomment-7682339408) | |
| Vulkan | `compute-storage` | Gap | physical | Birefringent plate in polarimetric wave tracing (#2960) pending a physical adapter | — | Linux (pending) | manual | `0edb03541` | 2026-12-13 | [#2960 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2960#issuecomment-7682339408) | [#3445](https://github.com/The-Ludus-Project/Ludus/issues/3445) |
| D3D12 | `compute-storage` | Gap | physical | Birefringent plate in polarimetric wave tracing (#2960) pending a physical adapter | — | Windows (pending) | manual | `0edb03541` | 2026-12-13 | [#2960 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2960#issuecomment-7682339408) | [#3445](https://github.com/The-Ludus-Project/Ludus/issues/3445) |
| WebGPU | `compute-storage` | Gap | physical | Birefringent plate in polarimetric wave tracing (#2960); `ludus_renderer_render_tests` has no browser build, so no harness yet | — | — | manual | `0edb03541` | 2026-12-13 | [#2960 Metal evidence](https://github.com/The-Ludus-Project/Ludus/issues/2960#issuecomment-7682339408) | [#3445](https://github.com/The-Ludus-Project/Ludus/issues/3445) |
| Metal | `compute-storage` | Passed | physical | Apple M5, scene query v2 Bvh and Loop configurations | Metal (25G72) | macOS 26.6 | manual | `9b3ca67ed` | 2026-12-17 | [Scene query v2 raw records against the float64 full scan](render-graph-authoring.md#query-scenes-through-interface-v2), 43 cases each | |
| Metal | `inline-ray-queries` | Passed | physical | Apple M5, scene query v2 Native configuration (v2 queries traverse the compute BVH) | Metal (25G72) | macOS 26.6 | manual | `9b3ca67ed` | 2026-12-17 | [Scene query v2 raw records against the float64 full scan](render-graph-authoring.md#query-scenes-through-interface-v2) | [#3707](https://github.com/The-Ludus-Project/Ludus/issues/3707) |
| Vulkan | `compute-storage` | Gap | physical | Scene query v2 parity pending | — | — | manual | `9b3ca67ed` | 2026-12-17 | [Scene query v2 raw records against the float64 full scan](render-graph-authoring.md#query-scenes-through-interface-v2) | [#3706](https://github.com/The-Ludus-Project/Ludus/issues/3706) |
| D3D12 | `compute-storage` | Gap | physical | Scene query v2 parity pending | — | — | manual | `9b3ca67ed` | 2026-12-17 | [Scene query v2 raw records against the float64 full scan](render-graph-authoring.md#query-scenes-through-interface-v2) | [#3706](https://github.com/The-Ludus-Project/Ludus/issues/3706) |
| WebGPU | `compute-storage` | Gap | physical | Scene query v2 parity pending | — | — | manual | `9b3ca67ed` | 2026-12-17 | [Scene query v2 raw records against the float64 full scan](render-graph-authoring.md#query-scenes-through-interface-v2) | [#3706](https://github.com/The-Ludus-Project/Ludus/issues/3706) |

### GPU annotation capture routes

`gpu-annotations` requires manual capture/viewer evidence. Generic raster tests
and successful builds do not prove it, so no CTest pattern automatically awards
this capability. Record the inspected resource kinds and capture route as well as the backend
and adapter:
headless capture does not qualify a window-system route. These rows supplement
the runtime-capability rows above without replacing newer raster evidence.

The Linux G0 row records the historical 2026-11-22 run posted on 2026-12-10;
its original local capture/log/screenshot files are no longer at their recorded
worktree path. The linked comment preserves the observed checks and this
retention limit; it does not supply downloadable artifacts or a rerun of current
`develop`. Later headless G3 evidence has its own source revision and scope in
the linked completion comment and canonical
[measured replay record](../architecture/graphics-debugging.md#g3-measured-headless-replay-evidence).

The Wayland row is a tool/capture-route compatibility gap, and the WebGPU row is
available-hardware validation work; neither is a missing-hardware exemption.
WebGL 2 retains the G0 name bookkeeping contract without native resource labels;
[#2194](https://github.com/The-Ludus-Project/Ludus/issues/2194) owns browser-tool
qualification and its explicit naming limits. The G0 program-label follow-up
records pipeline and shader inspection separately from the resource and scope
evidence above. See [qualification with the G3 fixture](../architecture/graphics-debugging.md#g0-pipeline-name-qualification-with-the-g3-fixture).

### Detached GPU replay

Record the producing route, native viewer, checked output and bound artifact
identity. When inspecting shaders, state which source the viewer displays and
which instructions or variables it can inspect. This capability requires manual
native viewer evidence, so no CTest pattern awards it automatically.

The Metal Editor row links both the native attachment comparison and the fresh
Editor rerun. The Xcode attachment exports and stepped SDK compute shader are
from separate captures. For Vulkan, the headless SDK result covers RenderDoc on
the physical Intel adapter. Selected-World Editor replay needs the Linux fixture
in [#3117](https://github.com/The-Ludus-Project/Ludus/issues/3117); agent device
access is tracked by [#2970](https://github.com/The-Ludus-Project/Ludus/issues/2970).
Physical Windows DXIL and PIX qualification is tracked by
[#3116](https://github.com/The-Ludus-Project/Ludus/issues/3116).

### Native World signed chart presentation

These rows record the native Editor Lit replay for the opt-in signed RGBA16Float
charts evaluated in [#1363](https://github.com/The-Ludus-Project/Ludus/issues/1363).
They supplement the general presentation rows above. The WebGPU editor profile
has no native bake worker. The cooked World and installed SDK consumption
path has its own deliverable in [#2851](https://github.com/The-Ludus-Project/Ludus/issues/2851).

The original Vulkan panel capture and CSV were local to the validation worktree.
The linked renderer record preserves the measured values.

## Issues checked against the rule

The linked issues carry the evidence and scope for each decision.

| Issue | Waits only on unavailable hardware? | Decision |
| --- | --- | --- |
| [#3214](https://github.com/The-Ludus-Project/Ludus/issues/3214) Editor frame interval during captures | Yes: physical Vulkan and Direct3D 12 runs with a display | Closed against Metal × `surface-presentation` (Apple M5), with measured capture bands adopted. Vulkan and Direct3D 12 are gap rows tracked in [#3831](https://github.com/The-Ludus-Project/Ludus/issues/3831); the remaining Metal misses are [#3829](https://github.com/The-Ludus-Project/Ludus/issues/3829) and [#3830](https://github.com/The-Ludus-Project/Ludus/issues/3830). |
| [#3752](https://github.com/The-Ludus-Project/Ludus/issues/3752) Rendering layouts (RW4) | Yes: physical Metal and Direct3D 12 runs | Closed against Vulkan × `portable-raster` (Intel UHD 620): every layout switch keeps the World host and the presented generation, and new frames arrive during a dirty draft. [#3816](https://github.com/The-Ludus-Project/Ludus/issues/3816) owns the Metal and Direct3D 12 runs. |
| [#3753](https://github.com/The-Ludus-Project/Ludus/issues/3753) Material comparison (RW5) | Yes: physical Vulkan and Direct3D 12 runs | Proven on Metal × `portable-raster` (Apple M5): 14/14 `[rw5],[coating],[rw4]` cases passed (1901 assertions). [#3834](https://github.com/The-Ludus-Project/Ludus/issues/3834) owns the Vulkan and Direct3D 12 runs. |
| [#1397](https://github.com/The-Ludus-Project/Ludus/issues/1397) scalar glTF anisotropy | Native inline-ray variants need adapter access | Physical and software Vulkan passed the World and installed SDK sweeps using `ComputeBvh`. The Metal inline-ray workload is tracked in [#3134](https://github.com/The-Ludus-Project/Ludus/issues/3134) and the Vulkan inline-ray workload in [#3135](https://github.com/The-Ludus-Project/Ludus/issues/3135). |
| [#1385](https://github.com/The-Ludus-Project/Ludus/issues/1385) LUSL ray storage | Yes: a Vulkan adapter with inline ray queries | Closed against Metal × `inline-ray-queries` (Apple M5). The [mixed control-flow variant](../modules/tooling/shader-language.md#ray-storage-comparison) also passed on Metal. [#2997](https://github.com/The-Ludus-Project/Ludus/issues/2997) covers both variants on Vulkan. |
| [#1236](https://github.com/The-Ludus-Project/Ludus/issues/1236) RHI R7 | No | Vulkan raster and presentation, and WebGPU presentation, are proven on physical Intel UHD 620. [The physical Vulkan reset](https://github.com/The-Ludus-Project/Ludus/issues/3194#issuecomment-7790046250) also verified device-loss recovery and a fresh Wayland present. |
| [#1273](https://github.com/The-Ludus-Project/Ludus/issues/1273) Windows D7 | Yes: a Windows x64 host with a physical D3D12 adapter | D3D12 is proven on WARP only. |
| [#1301](https://github.com/The-Ludus-Project/Ludus/issues/1301) Lifecycle smoke | Yes: Windows hardware for graphical D3D12 smoke | Metal, native Vulkan and both browser backends have passing traces. [#1273](https://github.com/The-Ludus-Project/Ludus/issues/1273#issuecomment-7686750278) owns the physical D3D12 smoke trace. |
| [#1275](https://github.com/The-Ludus-Project/Ludus/issues/1275) Browser W8 | No | WebGPU × `surface-presentation` is proven on physical Intel UHD 620 through #1236. The remaining work is the hosted run of the W8 Release ZIP, which available hardware can do. No gap row. |
| [#1298](https://github.com/The-Ludus-Project/Ludus/issues/1298) Randomness parity | No | Physical WebGPU adapters are available (Intel UHD 620, Apple M5 in a browser). The dispatch-partition control is also still to be written. The gap row records the missing physical run. |
| [#1219](https://github.com/The-Ludus-Project/Ludus/issues/1219) U1 UI rendering and text | Yes for agents: the only physical Vulkan device is the maintainer's Intel UHD 620, whose [#2970](https://github.com/The-Ludus-Project/Ludus/issues/2970) device lane is not yet set up | Closed against hosted Metal (Apple Paravirtual device), lavapipe Vulkan, and SwiftShader WebGPU and WebGL 2 for the gutter geometry and phase sweeps. Vulkan × `portable-raster` already has a physical Passed row, but its UiText run predates both. The rerun moved to [#3048](https://github.com/The-Ludus-Project/Ludus/issues/3048). No gap row. |
| [#1255](https://github.com/The-Ludus-Project/Ludus/issues/1255) G0 resource names and nested GPU scopes (checked 2026-12-10) | No: Wayland capture compatibility and browser inspection also remain | Already completed/Done against physical Metal/Xcode and headless Vulkan/RenderDoc inspection. The annotation capture-route rows record the proven coverage and remaining gaps: [#3100](https://github.com/The-Ludus-Project/Ludus/issues/3100), [#2192](https://github.com/The-Ludus-Project/Ludus/issues/2192) and [#2194](https://github.com/The-Ludus-Project/Ludus/issues/2194). |
| [#1365](https://github.com/The-Ludus-Project/Ludus/issues/1365) Raster GGX trial (checked 2026-12-13) | No | Physical Apple M5 Metal supplied both frame and pass timings. The hosted Apple Paravirtual adapter passed the pixel checks and had no pass timestamps. One blinded review found mixed preferences across lighting conditions. Intel UHD 620 Vulkan returned both timestamps in three runs. The trial exceeded the [frame budget](../architecture/renderer-systems.md#raster-ggx-compensation-trial) in each run. See [#3122](https://github.com/The-Ludus-Project/Ludus/issues/3122). |
| [#1260](https://github.com/The-Ludus-Project/Ludus/issues/1260) G5 detached SDK capture (checked 2026-12-10) | No: independent review and Metal debugger qualification remain | Physical Metal/Xcode and headless Vulkan/RenderDoc replay have passing rows. [#3116](https://github.com/The-Ludus-Project/Ludus/issues/3116) and [#3117](https://github.com/The-Ludus-Project/Ludus/issues/3117) own the D3D12 and Vulkan Editor gaps. |
| [#1737](https://github.com/The-Ludus-Project/Ludus/issues/1737) LUSL wave-3 render-graph templates (checked 2026-12-12) | No: promotion of the wave-3 merge to `main` also remains | Physical Metal (Apple M5) passed every `[lusl-parity]` section and the visibility-identity check. No physical Vulkan or D3D12 adapter is available to agents, and batch CI does not run these cases on either backend with a physical adapter: [#3292](https://github.com/The-Ludus-Project/Ludus/issues/3292) and [#3293](https://github.com/The-Ludus-Project/Ludus/issues/3293) own the gaps. |
| [#2119](https://github.com/The-Ludus-Project/Ludus/issues/2119) ReSTIR DI initial candidate proposals (checked 2026-12-12) | Yes: a Vulkan adapter with inline ray queries | Closed against physical Apple M5 Metal for the installed-SDK replay and equal-time benchmark. The Vulkan run moved to [#3319](https://github.com/The-Ludus-Project/Ludus/issues/3319). |
| [#1199](https://github.com/The-Ludus-Project/Ludus/issues/1199) Terrain T2 static adapter (checked 2026-12-16) | No: promotion of [#3351](https://github.com/The-Ludus-Project/Ludus/pull/3351) to `main` also remains | Physical Metal (Apple M5), lavapipe Vulkan and SwiftShader WebGPU and WebGL 2 passed the indexed draws against the CPU oracles. [#3446](https://github.com/The-Ludus-Project/Ludus/issues/3446) passed physical WebGPU and WebGL 2 on the Apple M5 in Chromium. The [physical Vulkan run](https://github.com/The-Ludus-Project/Ludus/issues/3629#issuecomment-7785819066) on the Intel UHD Graphics 620 passed all four GPU cases without skips and all five installed-SDK cases with zero mismatches. D3D12, on WARP and on a physical adapter, moved to [#3447](https://github.com/The-Ludus-Project/Ludus/issues/3447). The motion-precision study moved to [#3444](https://github.com/The-Ludus-Project/Ludus/issues/3444). |
| [#2953](https://github.com/The-Ludus-Project/Ludus/issues/2953), [#2954](https://github.com/The-Ludus-Project/Ludus/issues/2954), [#2955](https://github.com/The-Ludus-Project/Ludus/issues/2955) polarimetric conductor wave tracing (checked 2026-12-13) | No: promotion of each merge to `main` also remains, and the batch has not yet completed the software Vulkan and D3D12 runs | Physical Apple M5 Metal passed each issue's CPU/GPU parity cases. No physical Vulkan or D3D12 adapter is available to agents, and the cases have no browser harness. [#3445](https://github.com/The-Ludus-Project/Ludus/issues/3445) owns the physical Vulkan, D3D12 and WebGPU runs. Each issue closes against Metal once a green batch promotes it. |
| [#2960](https://github.com/The-Ludus-Project/Ludus/issues/2960) birefringent plate in polarimetric wave tracing (checked 2026-12-13) | No: promotion of PR #3370 (`0edb03541`) to `main` also remains | Physical Apple M5 Metal passed the plate's CPU/GPU Jones polariscope and visible-spectrum cases. No physical Vulkan or D3D12 adapter is available to agents, and the case has no browser harness. [#3445](https://github.com/The-Ludus-Project/Ludus/issues/3445) owns the physical Vulkan, D3D12 and WebGPU runs. The issue closes against Metal once a green batch promotes it. |
| [#3444](https://github.com/The-Ludus-Project/Ludus/issues/3444) Terrain T2 motion precision (checked 2026-12-16) | No: batch validation on lavapipe Vulkan and SwiftShader WebGPU/WebGL 2 runs after merge to `develop` | Physical Apple M5 Metal passed the CPU control, `TerrainStaticRenderer` 6-pass GPU suite, saved World viewport test, and independently launched installed-SDK consumer (`0.0069 px` shared-edge and `0.000 px` small-mesh raster step error, `0` gaps, `0` held). On [physical Vulkan](https://github.com/The-Ludus-Project/Ludus/issues/3629#issuecomment-7785819066), the Intel UHD Graphics 620 passed the six renderer passes and both installed-SDK motion cases. That run excluded the saved World viewport. Batch CI covers lavapipe Vulkan and SwiftShader WebGPU and WebGL 2. [#3447](https://github.com/The-Ludus-Project/Ludus/issues/3447) tracks D3D12. |
| [#3683](https://github.com/The-Ludus-Project/Ludus/issues/3683) typed LUSL query providers (checked 2026-12-17) | Yes for agents: physical Vulkan and D3D12 adapters | Physical Apple M5 Metal passed both provider choices against their engine-traversal controls with byte-identical images. No physical Vulkan or D3D12 adapter is available to agents, and WebGPU is outside the ray-graph compute profile. [#3703](https://github.com/The-Ludus-Project/Ludus/issues/3703) owns the Vulkan and D3D12 runs. |
| [#3699](https://github.com/The-Ludus-Project/Ludus/issues/3699) Bounded rendering experiments from Capture images (checked 2026-12-17) | No: batch validation on Linux lavapipe Vulkan runs after merge to `develop` | Physical Apple Silicon Metal (`compute-storage`, `portable-raster`) passed the 6-row `TriangleLoop` vs `ComputeBvh` sweep across three camera poses, live-World edit isolation, cancellation, single-row repeat with changed-input detection, independent stochastic repeat uncertainty, canvas edit path with Properties hidden, and existing graph comparison regressions (`373` + `255` assertions). Physical Vulkan and D3D12 native Editor experiment runs remain unavailable on this host; browser WebGPU/WebGL 2 has no project render-graph viewport capture. No RT1 reference transport changes were introduced. |
| [#3698](https://github.com/The-Ludus-Project/Ludus/issues/3698) Replay one raw input through two reconstruction routes (checked 2026-12-18) | No: batch validation on Linux lavapipe Vulkan runs after merge to `develop` | Physical Apple M5 Metal (`compute-storage`, `portable-raster`, OIDN 2.5.1) passed `ludus_renderer_render_tests '[denoising]'` (`27,842` assertions including `LinearDenoiser` HDR/source-integrity/cost isolation) and `ludus_editor_tests '[reconstruction]'` (`281` assertions across 6 cases: frozen live capture replay through Raw and OIDN RT HDR, unchanged SHA-256 verification, synchronized keyboard pixel picking, extent/space/unavailable rejection, temporal history cut/resize resets, offline `.lurecon.json` save/reopen and clean-project canvas Denoise edits with Properties hidden). OIDN GPU execution is currently admitted on Apple silicon Metal only; Linux Vulkan, Windows D3D12 and browser builds explicitly report OIDN unavailable while preserving raw and temporal reconstruction comparisons. No RT1 reference transport changes were introduced. |

The [physical GPU suite lane](runtime-profiling.md#physical-gpu-suites) runs this
script on each run's CTest logs and device record and publishes the rows in its
`ledger.md` artifact and job summary. Copy a run's rows here when they change a
pair's latest evidence.
