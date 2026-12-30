# Runtime UI validation

This record covers the retained UI, portable rendering and text adapters, and
the U2 input and accessibility fixture. See the [architecture](ui.md) for
contracts and feature scope.

## CPU measurement

A host microbenchmark submits 16, 128 and 1024 solid buttons, resolves a 1280 x
1536 logical viewport, then routes focus-next, activation, pointer-down and
pointer-up. It warms up 100 iterations and records 2000 samples. Clang 18.1.3,
C++23, Development core (`-O2`, assertions enabled), ordinary Linux host under
concurrent build load; no target hardware or total-frame claim.

| Elements | Median | p95 |
| --- | --- | --- |
| 16 | 1.73 us | 2.35 us |
| 128 | 13.53 us | 16.23 us |
| 1024 | 110.00 us | 135.53 us |

The source is `modules/ui/tests/benchmark.cpp`. Reproduce against an installed
Development SDK (paths below are local build outputs, not committed presets):

```sh
out/host-tools/bin/clang++ -std=c++23 -O2 \
  -I out/install/linux-clang-development/include \
  modules/ui/tests/benchmark.cpp \
  out/install/linux-clang-development/lib/libludus_ui.a \
  out/install/linux-clang-development/lib/libludus_foundation_containers.a \
  out/install/linux-clang-development/lib/libludus_foundation_base.a \
  -ldl -pthread -o /tmp/ludus-ui-benchmark
/tmp/ludus-ui-benchmark
```

These figures
measure CPU resolution plus four events, not font shaping, GPU composition,
script execution or platform input. Workload contains no text, image or modal
controls. Do not extrapolate to AAA screens.

The separate allocation regression verifies zero new/delete calls across 1000
64-element document/event iterations after initialization. It also injects
failure at each initialization allocation and verifies successful retry.
Sanitizer builds run the ordinary behavior tests; replacement allocators are
kept in a separate non-sanitized test executable.

## Verification record

Local verification with the pinned toolchains:

- Warning-clean Development engine build and web Development build, including
  browser smoke apps and the installed Ui archive/header.
- Full Development CTest: 49 tests, zero failures; two live Wayland tests skipped
  because there is no compositor. Debug Ui behavior/allocation tests passed.
- Ui ASan/UBSan behavior tests passed, including LeakSanitizer. The host sandbox
  prohibits ptrace and Unix-socket IPC, so these and the existing IPC tests ran
  outside it. No physical GPU/runtime-native window acceptance is claimed.
- Project formatting and foundational include checks passed. Full clang-tidy
  analysis found one swappable test-helper parameter pair; after using a typed
  parent index, the affected translation unit passed re-analysis. All other
  translation units passed the full analysis run.
- Installed native SDK consumer compiled, linked and ran. Native and web
  consumer configure checks accepted Ui, tolerated an unknown optional
  component and rejected an unknown required component with a precise message.
- Sandbox native build and all four CTests passed. Its repaired local setup
  exposed selectable configure/build/test presets and configured native and
  both web profiles. Web Development rendered matching HUD pixels on WebGPU
  and WebGL 2 at 960 x 540 (1x) and 390 x 844 (2x); screenshots were inspected.

The PR checks supply full Debug/sanitizer, optional-editor, PCH, build-budget
and packaged Release browser validation on CI. Browser screenshots exercise
Chromium SwiftShader; software GPU checks do not establish physical GPU/mobile
behavior or interactive frame-rate performance.

## U1 render adapter

Scope: the [UiRender contract](ui.md#u1-render-adapter) and the issue #1219
clip/hit qualification. UiText, atlas exhaustion and device loss are recorded in
[U1 text adapter](#u1-text-adapter); the glyph raster sweeps remain U1 work.

The qualification document has a gray decoration panel at logical (4, 4) with
size 30.25 x 20 that clips its children, so its right clip edge is 34.25. That
edge lands on the centre of physical pixel 68 at scale 2. Button A is the
panel's child at (20, 8) with size 20 x 10, so it overflows the clip. Button B
is a root sibling at (24, 12) with size 8 x 16, painted after A, overlapping A
inside the clip and extending below the panel. Button C is a 6 x 6 root button
anchored bottom-right. Paint produces four quads in three runs: panel (viewport
scissor), A (panel scissor), then B and C (viewport scissor). B's run therefore
follows a scissor change.

| Case | Scale | Physical extent | Logical viewport |
| --- | --- | --- | --- |
| 1 | 1 | 48 x 32 | 48 x 32 |
| 2 | 2 | 96 x 64 | 48 x 32 |
| 3 (resize) | 2 | 80 x 60 | 40 x 30 |

Each case checks the colour of every pixel against the snapped paint list
(one byte of tolerance, opaque fills) and routes a press at every pixel centre
through `Ui::Route`. The activated button must be the topmost snapped button at
that pixel. Six logical probes name the acceptance points: inside the clip, the
last pixel inside the half-open edge, the edge itself, the overflow outside the
clip, the sibling over A, and the sibling below the panel.

### Recorded results

UiRender draws no glyphs, so UiText's gutter-extended glyph quads do not change
these cases. Batch run
[47728468857](https://github.com/The-Ludus-Project/Ludus/actions/runs/47728468857),
which promoted that change, reproduced the three Metal hashes below on its
hosted Metal and lavapipe Vulkan devices (2026-12-07 UTC).

| Backend | Environment | Cases | Result |
| --- | --- | --- | --- |
| Metal (`Backend::Metal`) | Apple silicon Mac, installed Debug SDK, offscreen RGBA8 target | 1, 2, 3 | Every case: 4 quads in 3 runs, 0 colour, 0 hit and 0 probe mismatches (2026-11-19) |
| Vulkan (`Backend::Vulkan`) | Physical Intel UHD 620, Ubuntu 26.04.1, installed Development SDK, Mesa 26.0.8 and 26.2.4, offscreen RGBA8 | 1, 2, 3 | Every case: 4 quads in 3 runs, 0 colour, 0 hit and 0 probe mismatches (2026-12-03 UTC); promotion remains pending |
| WebGPU, WebGL 2 | Chromium 140.0.7339.186, SwiftShader, installed Development SDK | 1, 2, 3 | Both passed every colour, hit and probe check with byte-identical RGBA8 readbacks (2026-12-03 UTC) |

The Metal readback hashes (FNV-1a 64) were 15348001186566893997,
2367401795274365253 and 11905181414727121221 for cases 1-3. The browser suite
compares WebGPU and WebGL 2 with each other, not with these native values.

The physical Vulkan run reproduced all three recorded Metal hashes. It used
Clang/LLD 23.1.4 and a process-selected Intel ICD; the system driver was unchanged.
Both the installed Mesa 26.0.8 driver and the staged Mesa 26.2.4 driver passed the
same eight UI/text GPU cases, with byte-identical raw readbacks between profiles.
The three opaque UI frames also matched a separate logical-rectangle oracle byte
for byte. Matching Metal hashes alone do not establish byte identity with Metal.
The complete installed SDK was built from `40ca2b52eda1079a96084bc134375f604eb1063f`
and verified after relocation. The fixture sources were
`97fd0399ddbac3b21862b459466d09e4f93a8882`; the UI, UI-render, UI-text, GraphicsText
and CPU Text modules and both fixtures are unchanged between those revisions.
This run does not qualify later renderer ray-scene changes or the combined batch.

Mutation checks show the gates can fail. Treating a pixel-centre tie as
outside the left edge fails four CPU test cases. Removing the downward
correction of the float64 estimate fails only the exhaustive 1260-combination
property test. Shrinking every scissor by one pixel makes the Metal fixture
report 16 colour mismatches and a failed half-open edge probe in case 1.

A separate Vulkan fault variant shifted only the GPU append mapping by one
physical pixel in X, keeping the paint/hit oracles unchanged. Case 1 rejected it
with 88 colour mismatches and one failed probe. The unmodified fixtures passed
again after the fault controls; the production implementation was not changed.

### Translucent hard mask

The fourth UiRender case sends two overlapping, half-opacity quads through one
scissored overlay run. A following sibling uses a second, unscissored run.
The quads cross the integer-aligned, half-open clip so incorrect GPU scissoring
changes the frame. An independent reference composites the two quads in painter
order onto transparent pixels, applies a binary mask, then composites over the
same partially transparent background before drawing the sibling. The comparison
uses raw linear premultiplied RGBA8 with a tolerance of two bytes per channel.
The negative control applies a 50% mask to the group.

| Backend | Quads / runs | Binary-mask mismatches | Overlap pixels differing from the partial mask |
| --- | --- | --- | --- |
| Vulkan, Intel UHD 620, Mesa 26.0.8 | 3 / 2 | 0 | 60 |
| WebGPU, Chromium SwiftShader | 3 / 2 | 0 | 60 |
| WebGL 2, Chromium SwiftShader | 3 / 2 | 0 | 60 |

The browser runs retained identical raw hard-mask frames. This equivalence applies
to source-over draws in the same colour space with an integer binary rectangle.
The overlap test rules out the same substitution for the partial-opacity group.

The new controls and browser rows used release-pinned Emscripten 4.0.23 and the
Development SDK built from `da7aec687`, with the updated SDK consumer fixtures.
The Vulkan control used the native SDK built from the same revision with
Clang/LLD 23.1.4. Browser evidence uses a software GPU. Physical GPU evidence
covers the listed Vulkan GPU and the earlier Metal baseline. Mobile and
frame-time measurements remain outside the fixture.

## U1 text adapter

Scope: the [UiText contract](ui.md#u1-text-adapter) for issue #1219: labels on
Ui elements, shaping fixtures, atlas exhaustion, device loss and batching and
overdraw counters. The native fixture also checks display-scale raster sizing.
A one-texel filter control checks, on the three required backends, that glyph
quads keep the whole bilinear footprint at fractional positions. Horizontal-origin
and baseline-phase sweeps check that a run keeps its ink and moves with its
origin at fractional physical positions.

The fixture document has a gray panel at logical (4, 4), 40 x 20, that clips its
children, so its right clip edge is 44. Its child button (red, 24 x 10 at
(6, 6)) carries a white label, and its transparent child caption (38 x 7 at
(6, 17)) carries a yellow label that runs past the clip edge. A blue root button
at (20, 9), 6 x 18, is painted after both and covers part of each label. Labels
start one logical pixel in and seven down from their element's top-left, at an
8-logical-pixel raster size (16 physical pixels at scale 2).

Natively the labels are "Ok go" and "Ludus labels clip", shaped from the
packaged Noto Sans fixture through `LabelCache`; the browser draws three copied
CPU glyph fixtures (stems, a diagonal and a soft gradient block) through the
same `AppendUi` path. Each case renders offscreen into RGBA8 and checks every
pixel against an independent composite: snapped fills, then each label's glyphs
bilinearly sampled from the CPU atlas shadow under the element's snapped clip,
blended premultiplied in the linear target (two bytes of tolerance). The composite
samples every pixel centre within one texel of a glyph's bitmap, the whole
filter footprint that the drawn gutter-extended quads cover. Probes
require the clear colour past the clip edge, pure blue where the sibling covers
the button label, and logical presses at the label and button edges. Every
case expects three fills and three runs, one of which holds both labels' glyphs,
with at least one glyph culled by the clip.

The case numbers in this table identify the original clip and recovery cases.
The native fixture now includes additional scale steps before the resize.

| Case | Scale | Physical extent | Backends |
| --- | --- | --- | --- |
| 1 | 1 | 48 x 32 | all |
| 2 | 2 | 96 x 64 | all |
| 3 (resize) | 2 | 80 x 60 | all |
| 4 (atlas exhaustion) | 2 | 80 x 60 | native |
| 5 (device loss) | 2 | 80 x 60 | native |

Case 4 requests a caption of "MW" at 256 pixels, which cannot share the 256 x 256
atlas page even after compaction. `SetLabel` must return `CapacityExceeded` with
`LabelRepair::ReduceGlyphs`, leave the atlas revision unchanged, and the redrawn
frame must equal case 3 byte for byte. Case 5 destroys the device and every GPU
object, keeps the CPU labels, atlas shadow and the last checked frame, creates a
new device, initializes the overlay renderer, publishes the atlas again and
rebuilds the list. Font-system shape and rasterize counters must be unchanged, and
the frame must again equal case 3 byte for byte. This emulates device loss by
explicit destruction; it does not inject a driver loss.

### Recorded results

UiText draws each glyph over its atlas gutter since PR
[#2975](https://github.com/The-Ludus-Project/Ludus/pull/2975) (merge
`0fd571bf4`). The native fixture runs eight cases in order: scale 1, 1.5 and 2,
scale 1 again after the other raster sizes, case 3 (resize), case 4 (atlas
exhaustion), case 5 (device loss) and the filter footprint control.

| Backend | Environment | Cases | Result |
| --- | --- | --- | --- |
| Metal (`Backend::Metal`) | Apple silicon Mac, installed Development SDK built from the PR head `140b0d3c6`, offscreen RGBA8 | All 8 native | 0 pixel mismatches and 0 probe failures in every case (2026-12-06) |
| Metal (`Backend::Metal`) | Batch run [47728468857](https://github.com/The-Ludus-Project/Ludus/actions/runs/47728468857), hosted macOS 15 arm64 runner (Apple Paravirtual device), promoted candidate `684ac692d` | All 8 native | 0 pixel mismatches and 0 probe failures; counters and hashes equal the local Metal run (2026-12-07 UTC) |
| Vulkan (`Backend::Vulkan`) | Same batch run, hosted Ubuntu 24.04 runner, lavapipe (llvmpipe, LLVM 20.1.2) | All 8 native | 0 pixel mismatches and 0 probe failures in every case (2026-12-07 UTC) |
| WebGPU, WebGL 2 | Same batch run, packaged browser tests, Chromium 140.0.7339.186, SwiftShader | 1-3 and the filter control | Both passed every pixel and probe check with byte-identical baseline readbacks; the filter control passed (2026-12-07 UTC) |

Native batching and overdraw counters were identical on Metal and lavapipe
Vulkan (glyph quads exclude whitespace; shaded pixels count the pixel centres of
each gutter-extended quad inside its scissor):

| Case | Physical extent | Glyph quads | Culled glyphs | Shaded pixels | Atlas glyphs / texels | Metal FNV-1a 64 | Vulkan (lavapipe) FNV-1a 64 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 (scale 1) | 48 x 32 | 13 | 6 | 1755 | 16 / 790 | 5397492161047192469 | 11931306195001822443 |
| Scale 1.5 | 72 x 48 | 13 | 6 | 3578 | 32 / 2059 | 10242265886171486771 | 14541593098637884157 |
| 2 (scale 2) | 96 x 64 | 13 | 6 | 6066 | 48 / 3913 | 2975620214314641229 | 2491626123622287364 |
| Scale 1 again | 48 x 32 | 13 | 6 | 1755 | 48 / 3913 | 5397492161047192469 | 11931306195001822443 |
| 3 (resize) | 80 x 60 | 12 | 7 | 5635 | 48 / 3913 | 10256743703924371309 | 3668352113469888270 |
| 4 (atlas exhaustion) | 80 x 60 | 12 | 7 | 5635 | 49 / 38509 | 10256743703924371309 | 3668352113469888270 |
| 5 (device loss) | 80 x 60 | 12 | 7 | 5635 | 49 / 38509 | 10256743703924371309 | 3668352113469888270 |

Returning to scale 1 gave the first frame's hash, and cases 4 and 5 equalled
case 3 byte for byte on both backends. The Metal and Vulkan hashes differ, as they
did with tight quads; each frame passed the two-byte comparison with its CPU
composite, which does not establish byte-identical Metal/Vulkan output. Neither
run used a physical Vulkan device; the physical Intel UHD 620 rows below predate
the gutter change.

#### Earlier tight-quad results

The rows, counters and hashes below were recorded with tight glyph quads, before
UiText drew each glyph over its gutter. That change alters glyph pixels near
bitmap edges, shaded-pixel counts and readback hashes, so these values no longer
describe the current adapter.

| Backend | Environment | Cases | Result |
| --- | --- | --- | --- |
| Metal (`Backend::Metal`) | Apple silicon Mac, installed Debug SDK, offscreen RGBA8 target | 1-5 | Every case: 3 fills in 3 runs (1 with text), 0 pixel mismatches and 0 probe failures; cases 4 and 5 byte-identical to case 3 (2026-11-21) |
| Vulkan (`Backend::Vulkan`) | Physical Intel UHD 620, Ubuntu 26.04.1, installed Development SDK, Mesa 26.0.8 and 26.2.4, offscreen RGBA8 | 1-5 | Every case: 3 fills in 3 runs (1 with text), 0 pixel mismatches and 0 probe failures; cases 4 and 5 byte-identical to case 3 (2026-12-03 UTC); promotion remains pending |
| WebGPU, WebGL 2 | Chromium 140.0.7339.186, SwiftShader, installed Development SDK | 1-3 | Both passed every pixel and probe check with byte-identical readbacks and matching counters (2026-12-03 UTC) |

Native batching and overdraw counters on Metal (glyph quads exclude whitespace;
shaded pixels count each quad's pixel centres inside its scissor):

| Case | Glyph quads | Culled glyphs | Shaded pixels | Atlas glyphs / texels | FNV-1a 64 |
| --- | --- | --- | --- | --- | --- |
| 1 | 13 | 6 | 1492 | 16 / 790 | 7705542493525984148 |
| 2 | 13 | 6 | 5630 | 32 / 2644 | 8719415658617241530 |
| 3 | 12 | 7 | 5229 | 32 / 2644 | 6768249892437983138 |
| 4 | 12 | 7 | 5229 | 33 / 37240 | 6768249892437983138 |
| 5 | 12 | 7 | 5229 | 33 / 37240 | 6768249892437983138 |

The physical Vulkan run used the same SDK/fixture revisions recorded in
[U1 render adapter](#u1-render-adapter). Its fill, glyph, culling, run, shaded-pixel
and atlas counters matched the Metal table above. Its readback hashes were:

| Case | Vulkan FNV-1a 64 |
| --- | --- |
| 1 | 324718641730861979 |
| 2 | 5219864597363545790 |
| 3, 4, 5 | 3169152124386467254 |

These text hashes differ from the recorded Metal values. Each Vulkan frame
passed the declared two-byte comparison with its CPU coverage/compositing oracle;
that does not establish byte-identical Metal/Vulkan output. Matching raw Metal
frames were not available for attributing the hash difference. Atlas exhaustion
and explicit device recreation preserved the checked Vulkan frame byte for byte,
without reshaping or rerasterizing during the device rebuild.

In case 4 `SetLabel` returned `CapacityExceeded` with `ReduceGlyphs`; the
compaction attempt had placed six cells (the button's five and "M") when "W" ran
out of rows. The extra live cell and texels in cases 4 and 5 are the "M" the first
attempt cached; no label addresses it and the revision did not advance. The
scale-2 cases add 16 cells for the 16-pixel raster size and keep the 1x cells,
which the scale-change unit test reuses without rasterizing.

A mutation check shows the gates can fail: drawing glyphs without their
element's scissor fails one CPU test case and makes the Metal fixture report 18
pixel mismatches and a failed clip-edge probe in case 1. With this change the
UiRender fixture still reproduces its recorded Metal hashes, and the overlay
reuse fixture passes.

The Vulkan one-pixel GPU-mapping fault variant failed case 1 with 345 pixel
mismatches and one failed probe. All seven unmodified test targets then passed:
the two native fixtures (eight GPU cases) plus 71 canonical UI, adapter, atlas
and font unit cases containing 2,435 assertions. Those unit cases include Latin,
Hangul and Arabic shaping and warm atlas reuse.

### Display-scale raster sizing

On Intel Vulkan, the same 48 × 32 logical viewport and the same Noto Sans labels
were rendered through the installed SDK at 1×, 1.5×, 2× and 1× again. The fixture
verifies each quad addresses its glyph ID at the current physical raster size.
The button's half-open hit edges, label origin and baseline are tested in logical
units. Normalized pen advances agree within one 26.6 unit per shaped glyph, which
allows for independent rounding at the two sizes.

| Scale | Physical extent | Raster height | New raster calls | Atlas cells | New uploads |
| --- | --- | --- | --- | --- | --- |
| 1× | 48 × 32 | 8 px | 16 | 16 | 1 |
| 1.5× | 72 × 48 | 12 px | 16 | 32 | 1 |
| 2× | 96 × 64 | 16 px | 16 | 48 | 1 |
| 1× return | 48 × 32 | 8 px | 0 | 48 | 0 |

The return frame matched the first frame byte for byte. The maximum observed
normalized advance difference was 0.0261 logical pixels on the caption.
The same run passed the subsequent resize, exhaustion and device recreation
checks. Recreation uploaded the retained atlas once and kept the last frame.

### Fractional atlas filter footprint

A synthetic opaque R8 texel in the UiText atlas was drawn with the current tight
geometry and with a quad extended one pixel on each side, using matching UVs
into the cell's transparent gutter. The adjacent atlas cell was occupied. Each
backend agreed with the independent bilinear impulse reference within two
RGBA8 bytes per channel and had zero coverage wherever the reference was zero.

| Physical phase (X, Y) | Tight summed alpha bytes | Extended summed alpha bytes |
| --- | --- | --- |
| (0, 0) | 255 | 255 |
| (0.25, 0) | 191 | 255 |
| (0.5, 0) | 128 | 256 |
| (0.75, 0) | 191 | 255 |
| (0.25, 0.25) | 143 | 255 |

Vulkan, WebGPU and WebGL 2 produced these same sums in linear RGBA8. At quarter
phase the tight quad retained 191 and the extended quad recovered an additional
64 in the adjacent pixel. The slight excess at half phase comes from rounding
both half-coverage samples to 128. This shows how the tight quad can clip the
filter footprint.

UiText and GraphicsText `AppendText` now draw every glyph as the extended quad
(`text::ExtendIntoGutter`). The fixture therefore submits only the tight cell
through `AppendUi` and requires the extended column's sums; the tight column
remains a record of the earlier geometry. On the shipped path the five phases
summed to 255, 255, 256, 255 and 255 with zero pixel mismatches on Metal
(locally and in batch run
[47728468857](https://github.com/The-Ludus-Project/Ludus/actions/runs/47728468857))
and on lavapipe Vulkan, and the WebGPU and WebGL 2 control passed in the same
batch (2026-12-07 UTC).

### Shaped fractional origins and baseline phase

The installed-SDK UiText fixture (`tests/sdk_consumer/ui_phase_sweep.cpp`) draws a
six-glyph run, a capital stem, two narrow stems, flat-bottomed `E` and rounded
`O` and `o`, ten times in one frame. Each copy moves the run's whole pen origin
along one axis using ten tenth-pixel positions rounded to the nearest
sixteenth of a physical pixel. It moves right for the horizontal-origin sweep
and down for the baseline-phase sweep. The glyph quads, advances and raster size
stay fixed across phases. UiText maps each label's logical origin with the
surface scale. Each copy is
one label on one transparent element, in its own 48 x 22 physical-pixel cell of a
96 x 112 target. Each sweep runs at 8 physical pixels at scale 1, the
integer-scale control, and at 12 physical pixels at scale 1.5.

The run comes from two sources:

- **Fixture outlines**, on every backend: `IllEOo`-shaped boxes and elliptical
  rings in em units, rasterized for the atlas with 16 x 16 supersampling.
  The fixture rounds its 26.6 pen positions to the same sixteenth-pixel grid as
  the phases. This matches the raster coordinate precision measured on
  Chromium's software backends, so the renderer and the two-byte coverage
  comparison use the same physical positions. The reference samples the same
  analytic shapes on a 20 x 20 lattice per pixel.
- **Noto Sans `IllEOo`**, native only: shaped and rasterized through
  `LabelCache` with the shipped hinting. The reference is the same glyphs
  rasterized by the Text module at 240 pixels, 30 and 20 samples per pixel at the
  two sizes, placed at the shaped pen positions rounded to reference pixels
  (at most 1/60 pixel).

Both references use a sample lattice fixed to the run, so every phase reuses the
same outline samples and the reference moves by exactly the phase. Every pixel is
first checked against the CPU composite with the same two-byte tolerance as the
other cases. Each glyph's coverage is then separated from the readback by
removing its neighbours' modelled transmittance where their footprints overlap,
and measured over its footprint. A glyph's position is its coverage centroid on
the horizontal axis and, for baseline sweeps, the height of its lowest eighth of
ink, as in the [exploratory captures](#exploratory-captures).

| Measure | Definition | Gate |
| --- | --- | --- |
| Ink range | Largest change across phases of the run's separated ink | At most half an RGBA8 step on every inked pixel of a cell |
| Composite ink range | The same for the readback's summed alpha | Recorded |
| Movement error | Largest difference between the phase and a glyph's centroid move on the sweep axis | 0.05 px |
| Lower-contour error | Baseline sweeps: the same for each glyph's lower contour | Recorded |
| Drift | Largest change from phase 0 of adjacent glyph spacing (horizontal) or of `O` and `o` lower contours relative to `E` (baseline) | Recorded |
| Static offset | Largest phase-0 difference between a drawn glyph's position and its outline's | Recorded |

Bilinear filtering over a glyph's whole footprint conserves its ink, and its
centroid moves exactly with its origin, so only target encoding remains for the
gated measures. The composite range also includes the overlay blend of
overlapping footprints, whose overlap changes with phase. Drift, lower contours
and the static offset measure the filter's blur and the font's hinting; they
inform the 8-pixel raster decision.

#### Recorded sweep results

Batch run [47985530382](https://github.com/The-Ludus-Project/Ludus/actions/runs/47985530382)
ran the sweeps against develop candidate `177e9338e` with the sixteenth-pixel
fixture (2026-12-08 UTC). It passed all 16 native cases on Metal
(`Backend::Metal`, hosted macOS 15.8.2 arm64 runner, Apple Paravirtual device)
and on Vulkan (`Backend::Vulkan`, hosted Ubuntu 24.04.5 runner, lavapipe on
llvmpipe with LLVM 20.1.2). Chromium 140.0.7339.186 passed all eight UiText
cases, including the four fixture sweeps, on WebGPU and WebGL 2 with
SwiftShader. Each sweep had 60 glyph quads in one run, no culled glyphs and
zero pixel mismatches. That batch failed on unrelated reference-compute cases,
so the candidate was not promoted.

| Backend | Run | Size | Axis | Inked pixels per cell | Ink range (composite) | Movement error (px) | Lower-contour error (px) | Drift (px) | Static offset (px) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Metal | Fixture | 8 px | Horizontal | 143 | 0.058 (0.357) | 0.004 | - | 0.007 | 0.063 |
| Metal | Fixture | 8 px | Baseline | 163 | 0.061 (0.043) | 0.006 | 0.112 | 0.081 | 0.058 |
| Metal | Fixture | 12 px | Horizontal | 268 | 0.110 (0.110) | 0.005 | - | 0.008 | 0.058 |
| Metal | Fixture | 12 px | Baseline | 299 | 0.059 (0.071) | 0.005 | 0.061 | 0.072 | 0.041 |
| Metal | Noto Sans | 8 px | Horizontal | 147 | 0.109 (0.271) | 0.013 | - | 0.019 | 0.077 |
| Metal | Noto Sans | 8 px | Baseline | 162 | 0.034 (0.059) | 0.006 | 0.080 | 0.074 | 0.218 |
| Metal | Noto Sans | 12 px | Horizontal | 244 | 0.109 (0.129) | 0.004 | - | 0.006 | 0.038 |
| Metal | Noto Sans | 12 px | Baseline | 279 | 0.050 (0.047) | 0.003 | 0.071 | 0.083 | 0.119 |
| Vulkan | Fixture | 8 px | Horizontal | 143 | 0.068 (0.365) | 0.006 | - | 0.008 | 0.063 |
| Vulkan | Fixture | 8 px | Baseline | 163 | 0.179 (0.173) | 0.012 | 0.112 | 0.079 | 0.058 |
| Vulkan | Fixture | 12 px | Horizontal | 268 | 0.130 (0.090) | 0.005 | - | 0.008 | 0.057 |
| Vulkan | Fixture | 12 px | Baseline | 301 | 0.222 (0.208) | 0.005 | 0.061 | 0.068 | 0.041 |
| Vulkan | Noto Sans | 8 px | Horizontal | 147 | 0.148 (0.271) | 0.011 | - | 0.016 | 0.078 |
| Vulkan | Noto Sans | 8 px | Baseline | 163 | 0.169 (0.157) | 0.007 | 0.079 | 0.079 | 0.218 |
| Vulkan | Noto Sans | 12 px | Horizontal | 244 | 0.103 (0.114) | 0.004 | - | 0.007 | 0.038 |
| Vulkan | Noto Sans | 12 px | Baseline | 280 | 0.249 (0.231) | 0.004 | 0.070 | 0.081 | 0.119 |
| WebGPU, WebGL 2 | Fixture | 8 px | Horizontal | 143 | 0.054 (0.361) | 0.004 | - | 0.007 | 0.063 |
| WebGPU, WebGL 2 | Fixture | 8 px | Baseline | 163 | 0.069 (0.047) | 0.006 | 0.112 | 0.082 | 0.058 |
| WebGPU, WebGL 2 | Fixture | 12 px | Horizontal | 268 | 0.112 (0.086) | 0.006 | - | 0.009 | 0.057 |
| WebGPU, WebGL 2 | Fixture | 12 px | Baseline | 299 | 0.083 (0.094) | 0.003 | 0.060 | 0.072 | 0.041 |

Ink ranges are full-coverage pixel equivalents. The ink gates were 0.28 to 0.59
for these cells; the largest range, 0.249 for the 12-pixel Noto Sans baseline
sweep on lavapipe, is below its cell's 0.549 gate. The run's ink differed from
its outline's by 0.12 to 0.46 pixel equivalents for the fixture, whose atlas
bitmaps sample the outlines on a different lattice, and by 5.99 to 7.36 for Noto
Sans, whose 8 and 12 pixel bitmaps are hinted at those sizes; neither is gated.
The largest Noto Sans static offset, 0.218 px, is the hinted 8-pixel baseline
sweep. WebGPU and WebGL 2 gave identical measurements, and their 12-pixel sweep
readbacks were byte-identical. The browser harness records the measurements in
`report.json`.

An earlier local Metal run on an Apple silicon Mac, with the installed
Development SDK from `140b0d3c6` and the tenth-pixel fixture (2026-12-07), also
passed all 16 native cases with movement errors of at most 0.010 px. The
sixteenth-pixel phases match the raster coordinate precision measured on
Chromium's software backends.

None of these runs used a physical Vulkan device. The physical Intel UHD 620
UiText rows above predate the gutter geometry and the sweeps;
[#3048](https://github.com/The-Ludus-Project/Ludus/issues/3048) tracks the rerun.

#### 8-pixel raster decision

UiText keeps one atlas bitmap per glyph and raster size at 8 px, with no
per-phase rasterization (maintainer decision, 2026-12-07). Every backend
conserved ink across phases and moved glyph centroids with the origin to within
0.013 px. The rounded-to-flat baseline drift was 0.068 to 0.083 px. The
exploratory CPU per-phase control measured 0.144 px with a different procedure,
so the two are not directly comparable, but the control shows no gain.
Per-phase bitmaps would need up to ten times the atlas cells per raster size.

At 8 px the horizontal composite ink range exceeds the separated range because
neighbouring glyphs' footprints overlap and the overlay blend composites them:
separated per glyph, the same frames conserve ink within 0.1 pixel equivalents. A first fixture version measured positions in fixed
windows around each glyph, as the exploratory captures did, and found about
0.8 px of movement error. Separating each glyph's footprint and comparing its
move with the exact phase reduced it to the values above. The exploratory stem spacing errors below therefore include
neighbouring glyphs' filter tails.

A mutation check shows the gate can fail: rounding each label's physical origin
to a whole pixel, as a snapping adapter would, failed the first sweep with a
movement error of 0.5 px and zero pixel mismatches against the equally snapped
composite.

#### Exploratory captures

An exploratory installed-SDK capture drew Noto Sans `IllEOo` at 8 and 12
physical pixels, corresponding to a logical size of 8 px at 1× and 1.5×.
The installed native Text module supplied the shaped glyph IDs, 26.6 pen
positions and hinted R8 bitmaps. Vulkan, WebGPU and WebGL 2 drew those identical
inputs through UiText. Each panel moved the whole run from 0 through 0.9 physical
pixels in 0.1-pixel steps on one axis. Each run used both black-on-white and
white-on-black in linear RGBA8. Pen positions, baseline relative to the applied
phase and raster size were held fixed. The two polarities gave complementary
RGB within one byte in the tight-quad captures.

The reference rasterized the outlines separately with FreeType 2.14.2 at
64 times the target resolution with hinting disabled, then box-averaged to
physical pixels. Repeating at 32 times the resolution moved the phase-relative
position results by less than 0.001 pixels and integrated ink by less than
0.014 full-coverage pixels. Stem positions use coverage centroids over three
middle rows. The lower contour uses the position of the lowest eighth of glyph
ink. Comparing rounded `O` and `o` against flat-bottomed `E` and subtracting their
phase-zero offsets removes the static overshoot and hinting differences from the
drift measure. These residue measurements are diagnostics for this font and
sampling procedure. The experiment used no perceptual pass threshold.

| Physical text size | Quad geometry | Largest run ink range across phases (pixel equivalents) | Largest phase-relative stem spacing error (px) | Largest rounded-to-flat differential drift (px) |
| --- | --- | --- | --- | --- |
| 8 px | Tight | 2.522 | 0.885 | 0.375 |
| 8 px | One-texel gutter | 0.314 | 0.821 | 0.250 |
| 12 px | Tight | 10.086 | 0.555 | 0.336 |
| 12 px | One-texel gutter | 0.149 | 0.230 | 0.101 |

The table takes the largest result across Vulkan, WebGPU, WebGL 2 and the two
polarities. In the tight-quad captures, the browser backends differed by up to
116 bytes at 8 px and 128 bytes at 12 px at the half-pixel vertical phase.
At all other measured phases they differed by at most one byte. Extending the
geometry into the gutter brought the maximum difference to one byte at both
sizes. Each size used five live atlas cells and one upload for all phases
and both polarities. The 8 px cells occupied 256 texels and the 12 px cells
occupied 393. Gutter extension reused those same cells and uploads.

A separate CPU control re-rasterized the hinted grayscale outline at each
vertical phase. Its maximum differential drift was 0.144 px at 8 px and
0.102 px at 12 px. The captured GPU geometry variant and this CPU control
are experimental. They led UiText to adopt the one-texel gutter geometry. The
[fixture sweeps](#recorded-sweep-results) repeat both measurements on the
adapter as shipped.

The horizontal coverage procedure follows the subpixel sampling questions
studied by [John E. Warnock](https://doi.org/10.1145/800250.807508). The phase
step and both polarities follow Figure 7 and section 2.5 of
[Nicolas P. Rougier, *Higher Quality 2D Text Rendering*](https://jcgt.org/published/0002/01/04/).
The straight and rounded baseline comparison follows
[Roger D. Hersch, *Outline Phase Control for Character Rasterization*](https://infoscience.epfl.ch/entities/publication/80e26140-2a47-4b98-bf33-5c55359b3dc9).

Device loss is emulated by destroying the device. Browser baseline cases use
copied glyph fixtures, and the phase study copies the native shaped masks and
placements into the browser fixture. Browser runs use a software GPU. The
Intel Vulkan runs qualify that physical adapter for these cases. Text colour is
opaque and the glyph edges exercise translucent coverage blending.


## U2 modal input and accessibility

The installed-SDK Sandbox fixture starts on **Open crew message**. The control
order after opening is **Message**, **Cancel**, **Confirm**. **Keep editing**
is present and disabled by default. Instructions and grouping are readable
semantic content.

| Task | Starting focus | Ordinary keyboard path | Shortcut path |
| --- | --- | --- | --- |
| Open and cancel | Open crew message | Return, Tab, Return | Return, Escape |
| Open and confirm | Open crew message | Return, Tab, Tab, Return | Return, fresh Return |
| Return after opener removal | Message | F3, Tab, Return, focus lands on Return to game | F3, Escape |
| Commit an IME candidate before submitting | Message with a marked candidate | Return to commit, release, Tab, Tab, Return | Return to commit, release, fresh Return |

Counts include the initiating key and exclude releases. The first two tasks
take three and four ordinary actions, respectively, or two with shortcuts.
Reverse Tab reaches Confirm from Message in one move. Controller D-pad Down
moves from Message to Cancel and Right moves to Confirm. A activates, B
cancels. Page Up and Page Down, or controller shoulders, scroll the instructions.
Switch devices after opening to exercise ownership across devices.
F2 changes instruction grouping, F3 removes the opener while open and F4
enables Keep editing. Completion follows the pending state without moving
focus and remains visible until another result supersedes it.

The scripted suites exercise modal scope, disabled and hidden controls,
keyboard/controller handoff, narrow scrolling, opener removal, semantic
action routing and IME ownership over press, repeat and release. Text fixtures
verify a correction in mixed-direction logical text, deletion of an emoji
sequence as one grapheme and cancellation of composition. The Unicode suite
checks all 766 cases in the Unicode 17 extended grapheme conformance fixture.

On macOS 26.6 (25G72), Clang 23.1.3 built the installed Development SDK.
The Sandbox built against that installation, all five Sandbox CTests passed,
and the app presented 60 Metal frames. The in-process AppKit check exercised
the actual accessibility elements for name, role, disabled state, field
selection, native activation and restored focus. The Sandbox AppKit test
injected keyboard events into the native window and verified that a scripted
marked candidate was inserted once, with a fresh Return required to submit.
The controller handoff used scripted controls.

On 2026-12-12 the Sandbox built against an SDK from develop fda578dcc, which
includes the AppKit focus fix, and all five Sandbox CTests passed again.

On 2026-12-13, macOS 26.6 (25G72) ran the live keyboard and host IME journeys
on the installed-SDK Sandbox with a Canadian keyboard and the Korean 2-Set
input method. Keys were posted to the native window.

| Journey | Actions | Outcome and focus |
| --- | --- | --- |
| Open and cancel | Return, Tab, Return | Draft discarded; focus on Open crew message |
| Open and confirm | Return, Tab, Tab, Return | Sending, then Message sent; focus on Open crew message |
| Shortcut cancel | Return, Escape | Draft discarded; focus on Open crew message |
| Shortcut confirm from Message | Return, Return | Sending, then Message sent; focus on Open crew message |
| Opener removed | Return, F3, Tab, Return | Draft discarded; focus on Return to game |
| Korean 2-Set composition | Return, Control-Option-Space, ㅎㅏㄴㄱㅡㄹ, Return | Submitted once as `café by the dock; café near הנמל한글` |
| Edit the second occurrence | Return, Command-Left, Option-Right ×5, Option-Delete, `cove`, Return | First café intact; Message sent |
| Switch apps while open | Return, `x`, activate another app and return, `y` | Both characters reach Message |

No step required a pointer. Korean 2-Set composed each syllable through
replacement `insertText` calls and never set marked text, so Return submitted
immediately. The marked-candidate branch remains covered by the scripted
AppKit test; no live input method on this host produced marked text.

The run found two defects. The Message actions group label was drawn under
Keep editing; the Sandbox now places the group's buttons below the label.
When another application took key focus while the modal was open, `FocusLost`
cleared focus, so typing and Return did nothing after the window returned.
`FocusLost` now keeps the focused control and only ends held input and pointer
capture; the app-switch row above was rerun with that fix.

Live qualification records OS and input profile, focus sequence, outcome and
action count for the keyboard and host IME paths, together with pointer and
timing dependencies. Screen-reader sessions are not required; the in-process
AppKit checks cover the semantic tree. Physical-controller runs are tracked in
[#3254](https://github.com/The-Ludus-Project/Ludus/issues/3254) and player
sessions in [#3253](https://github.com/The-Ludus-Project/Ludus/issues/3253).

## U3 settings panel

The [authoring guide](ui.md#u3-authoring-and-live-settings) walks through the
same source used by the Editor and installed consumer. The native reference
run used macOS arm64, Clang 23.1.3, Development, Qt Widgets and an offscreen
Qt platform. The CPU raster probes compare opaque sRGB bytes exactly, away
from glyphs and outlines. They do not qualify a GPU adapter.

The three Ui test executables passed, including the AppKit projection and
allocation checks. The document cases bind a cooked French catalog, reject
unknown bindings, invalid syntax and missing locale data, and check capture
after replacement. The Editor settings test passed through the Qt dialog.
It cancelled a pending local swatch, repaired the shared focused swatch in
one undoable edit, checked the normal green fill and kept a malformed edit
off disk. The standard native consumer also opened the installed JSON.

In a fresh external Ludus-Sandbox checkout the optional
settings target consumed the installed example. Its CTest passed with a
temporary document and profile. The keyboard journey checked fresh default,
enable and republish, restart and reset, then another default launch.
Set `LUDUS_SETTINGS_CAPTURE` to a writable PNG path before running the
example test to retain the expanded 2× portrait frame.

| Check | Observed result |
| --- | --- |
| Save, reopen, reload | Changed text and glyph key, shared normal and local focused RGB survived. Group membership and actions 101 and 102 remained distinct. |
| Stationary pointer on 101 | Moving the owner gave a consumed release with action 0. Covering the owner with the other button gave a consumed release with action 101. Both fresh clicks selected 102. |
| Measured fit | At the short row threshold the expanded prompt stacked. A width-only breakpoint would keep the row. Both sweep directions across the translated threshold kept both commands reachable in order. The preferred gap returned at 3440 px. |
| Safe area and DPI | Portrait 390 × 844 with logical origin (12, 24), 1× and 2×, left the outer pixel untouched and rendered the saved normal fill (0, 110, 0). |
| Rejected candidate | Broken hierarchy, duplicate identity, wrong message association, a 120 px parent and a 480 px local minimum preserved the last inspectable layout and keyboard action. Correcting the candidate cleared the error. |

The settings test also expands both German group headings. On macOS the
original headings left both controls at their 128 px minimum. The longer
headings required 180 and 165 px. The measured row threshold rose from 541
to 630 px. The test checks each rendered label and its padding independently
of the layout. Expect different widths with a different host font.

To reproduce on Ubuntu 24.04, use the
[Sandbox settings workflow](https://github.com/Alegruz/Ludus-Sandbox/blob/codex/1221-settings/docs/UI.md#run-the-installed-example-on-ubuntu).
Check its pinned Ludus revision before comparing runs. The workflow builds
and relocates the Development SDK, then runs the same settings preset with
Qt Widgets offscreen. Compare the action IDs and resolved colors. Compare
the measured thresholds against the local font, without assuming that a
control always stays at its minimum.

### Swatch decision

Keep the RGB editor while testing a lightness control. The numerical test
uses [Alexei Boronine's HSLuv chroma boundary](https://www.hsluv.org/math/)
with the Python reference package 5.0.4. At saturation 100 and lightness
40, move hue from 0 to 127.715 degrees. Round encoded channels to the
nearest byte before computing [relative luminance and contrast](https://www.w3.org/TR/WCAG22/#dfn-contrast-ratio).
Compare with a scripted RGB adjustment along the same green boundary,
starting at full green, halving and then reducing the green channel. Require
lightness within one unit of 40, white text at least 4.5 and the harbor
focus outline at least 3 against the opaque fill.

| Candidate | Absolute lightness error | White text | Focus outline |
| --- | ---: | ---: | ---: |
| RGB (0, 255, 0) | 47.736 | 1.37 | 1.05 |
| RGB (0, 128, 0) | 6.228 | 5.14 | 3.92 |
| RGB (0, 112, 0) | 0.553 | 6.33 | 4.83 |
| HSLuv rounded to (0, 110, 0) | 0.166 | 6.50 | 4.96 |

These are three preselected RGB candidates and one computed HSLuv candidate.
They measure no human effort. The numerical benefit warrants testing the
control with authors before adding a new picker dependency. Opening or
cancelling the RGB picker must not write the source.

For a luminance-only simulation, replace each linear channel by the
relative luminance of its fill. The normal harbor fill and local reset
focus fill differ by less than 0.2 lightness units (27.54 versus 27.37).
Both pass white text contrast (10.20 and 10.27). A three-pixel outline
indicates focus and a dashed border indicates disabled state. A simulation
cannot tell us how a player identifies these states.

### Remaining observations

Use the same fixture for first use on a second qualified native SDK target.
Ask a new contributor to name the minimum edit, predict the inherited and
local fills and stretched edges, repair the parent and minimum conflicts
independently and verify both actions. Compare a plain contrast number with
the in-context warning and pending repair. Record time, attempts, wrong edits,
setup help and state identification with and without the outline. Ask about
lost swatch alternatives before deciding whether persistent side-by-side
previews are warranted. The
[observation sheet](https://github.com/Alegruz/Ludus-Sandbox/blob/codex/1221-settings/docs/SETTINGS_TRIAL.md)
provides isolated trial files and an optional HSLuv measurement tool.
Participant observations and a live comparison of the two methods remain
open. See [#1221](https://github.com/The-Ludus-Project/Ludus/issues/1221)
for the latest results on each platform.

## U4 virtualized lists and update scaling

Scope: the [U4 contract](ui.md#u4-virtualized-lists-and-update-scaling) for
issue [#1222](https://github.com/The-Ludus-Project/Ludus/issues/1222).

### Host CPU and memory benchmark

The original four cache keys below mixed five different heights. A hit could
return a 28 px height for a 68 px row even though the row offsets were correct.
Treat those timings as historical. The trial fixture now distinguishes height
in its template key, and the U4 regression checks the emitted height of every
row while scrolling through the menu.

With corrected keys on Linux x86-64, Clang 23.1.4 Development, the same benchmark
measured 64.22 / 124.08 µs median / p95 for the full menu and 2.14 / 3.38 µs for
the virtualized menu. The repeated workload used 20 of 32 cache entries, with
16,420 hits, 20 misses and no evictions. Retained memory was 87,496 bytes.
The no-op update measured 0.03 / 0.03 µs and the unique replay 1.42 / 1.66 µs.

#### Original measurement

Measured on Apple silicon macOS arm64, Clang 23.1.3, C++23, Development
(`RelWithDebInfo`, `-O2`, assertions and warnings-as-errors enabled), running
`modules/ui/tests/virtual_list_benchmark.cpp` over the same 1,024-row
variable-height menu (8 named sections, 480 × 360 logical viewport, 4 px row gap,
100 warmup iterations, 2,000 samples). Host timings do not establish target
hardware or GPU frame-rate budgets.

| Workload | Median | p95 | Notes |
| --- | ---: | ---: | --- |
| Full 1,024-row `Context` + 4 events | 53.54 us | 1510.88 us | `Element[1024]` input alone is 122,880 B (before `Context` double-buffering) |
| Virtualized 1,024-row `VirtualList` + `Context` + 4 events | 1.54 us | 1.83 us | 32-slot pool, 32-entry shared cache; 16,436 hits, 4 misses, 0 evictions, 4 evaluations |
| No-op `VirtualList::Update` | 0.04 us | 0.04 us | Skipped when data/layout are clean and no animation is active |
| Unique 1,024-row scroll replay (2 full passes) | 1.25 us | 1.38 us | 270 hits, 2,038 misses, 2,006 evictions, 2,038 evaluations; cache stayed at 32/32 |

Separate retained-memory breakdown reported by `VirtualList::GetMemoryReport()`
for the 1,024-row menu:

| Category | Repeated workload | Unique workload |
| --- | ---: | ---: |
| Shared template-layout cache (`MaxSharedCacheEntries = 32`) | 1,792 B (4/32 entries) | 1,792 B (32/32 entries) |
| Per-row state (descriptors, section IDs, `float64` Fenwick tree, ID hash table) | 73,736 B | 73,736 B |
| Recycled visible slot pool & double-buffered transitions (`MaxVisibleSlots = 32`) | 10,240 B | 10,240 B |
| Section metadata & copied labels (`MaxSections = 8`) | 1,728 B | 1,728 B |
| **Total retained** | **87,496 B** | **87,496 B** |

Under the wheel conversion trace (`viewportHeightCss = 360`), `120` px, `7.5`
lines (`7.5 × 16 = 120` px) and `1.0` page (`360` px) mapped exactly to
`0 -> 120`, `120 -> 240` and `240 -> 600` logical pixels without clamping.

Earlier in the same session, an initial run of the same benchmark before the
`RowHeightUpdate` refactor reported `39.62 us` median / `134.46 us` p95 for the
full 1,024-row `Context` baseline and `1.58 us` median / `1.88 us` p95 for the
virtualized path; the second run's 1,510.88 us full-resolve p95 reflects host
scheduling jitter on the larger array, whereas the virtualized path stayed
within 1.83–1.88 us.

### Automated checks

All five targeted macOS CTest suites passed (2026-12-25):

- `ludus_ui_tests`: 22 cases / 595 assertions — validates atomic item/section
  failure rollback, variable-height Fenwick anchoring across edits above the
  current section/focused row, `Context` integration and `Context::GetRevision()`,
  selective cache sharing vs full resolve (matching vs mismatched widths, font
  and content revision invalidation, single parent width change), delayed redraws
  spanning transition endpoints and recycled slots, reduced-motion instant
  landing, wheel delta conversion/clamping/burst/pause/reversal, opt-in section
  slowdown and bypass speed, opt-in compact overview identity preservation, and
  repeated-vs-unique cache bounds.
- `ludus_ui_allocation_tests`: zero `new`/`delete` calls across 500 hot-path
  `VirtualList` iterations and retryable `OutOfMemory` recovery at all 12
  initialization allocations.
- `ludus_ui_cocoa_accessibility_tests`: passed.
- `ludus_ui_render_tests`: passed.
- `ludus_ui_text_tests`: includes the Noto Sans repeated-vs-unique
  `LabelCache` test over a 96-row virtualized menu with a 12-slot pool; confirmed
  `repeatedCache.GetAtlas().GlyphCount()` and `OccupiedTexels()` stay strictly
  below the unique workload across two full scroll replays while preserving
  focus on the original action ID.

### Run the U4 scrolling trials

[Issue #4160](https://github.com/The-Ludus-Project/Ludus/issues/4160) tracks live input and
player evidence. Both hosts use the benchmark's 1,024 variable-height rows, eight
sections and 480 × 360 viewport. Each run starts at the same section for its task.
The controls select the physical device, condition and task. The number beside
**Finish** identifies the frame drawn by the application.

![Browser trial with the first row of Display highlighted and a frame number below the viewport](../assets/ui/scroll-trials.png)

After [native editor setup](../development/building.md) or
[browser toolchain setup](../development/web-packaging.md), build the desired host
explicitly. The native fixture uses the editor's Qt dependency. Neither fixture is
part of the default build. From the repository root on Linux, run the native host
in a writable results directory.

```bash
cmake --preset linux-clang-development -DLUDUS_BUILD_EDITOR=ON -DLUDUS_EDITOR_RENDER_PREVIEW=OFF
cmake --build out/build/linux-clang-development --target ludus_ui_scroll_trials
mkdir -p out/trials
(cd out/trials && ../build/linux-clang-development/tools/ui-scroll-trials/ludus_ui_scroll_trials)
```

For the browser, serve the generated files locally and open
[the trial page](http://127.0.0.1:8416/). The browser downloads one CSV per run.

```bash
cmake --preset web-emscripten-development -DLUDUS_BUILD_WEB_PROBES=ON -DLUDUS_LUSLC="$(./scripts/bootstrap-luslc)"
cmake --build out/build/web-emscripten-development --target ludus_ui_scroll_trials
python3 -m http.server 8416 --bind 127.0.0.1 --directory out/build/web-emscripten-development/tools/ui-scroll-trials
```

#### Record device traces first

1. Note the build, OS, device, browser or Qt version and scrolling settings.
   Select **Trace** and the actual input device. Press **Start**, scroll quickly
   in one direction over the list, pause for a second, then reverse. Let the view
   settle and choose **Finish and save**. Repeat for wheel and precision trackpad
   on both hosts. Confirm the hardware separately. A device label or trusted event
   alone cannot establish physical input.
2. Keep the filenames. Copy the downloaded CSVs to the results directory and run
   `python3 tools/ui-scroll-trials/report.py out/trials/*.csv`. Inspect the individual
   events around each reversal before interpreting a player's overshoot.
   Keep raw sessions local and report anonymous summaries by device and host.
3. Each input (`kind=0`) has a source timestamp in milliseconds, raw vertical delta,
   unit, converted displacement, offsets before and after application, and the
   next frame number. Several inputs may share a frame (`kind=1`). Compare the
   last input with that frame's offset in **Trace**. Use `elapsed_ms` for the
   shared application clock. Source event clocks have their own origins.
   Frame numbers identify Qt paint or browser animation callbacks, without
   measuring compositor latency or proving physical scanout. For presentation
   evidence, match the displayed counter to a recording of the trial window.

| Host | Raw unit codes | Conversion to positive-down logical pixels |
| --- | --- | --- |
| Browser | 0 pixels, 1 lines, 2 pages | Actual Platform `WheelY` in CSS pixels, with factors 1, 16 and canvas height respectively |
| Native Qt | 0 pixel delta, 3 angle delta in eighths of a degree | Negate pixel delta, otherwise use 60 logical pixels per 120 angle units, matching editor canvas pan scaling |

Native Platform has no browser-style wheel stream. Report the Qt adapter separately.
For automated checks only, pass `--replay` to the native executable or run
`node tools/web-browser-tests/scroll_trials.mjs` with the local server and
[Playwright dependencies](../development/tools/web-browser-tests.md) ready.
These synthesize events. The browser check covers equivalent pixel, line and page
displacements, clamping near the top, slowdown and overview entry and exit.

#### Compare the kinetic conditions

Keep the device, settings and host fixed for each player's comparisons. In every
kinetic condition a wheel input adds an impulse equal to converted displacement
times the list's default friction. A reversal cancels residual velocity.
`StepKineticScroll` advances the list at input and redraw times. This tests the
list's kinetic policy with the same input adapter in each condition. Record any
host momentum delivered as additional inputs.

- Have each player align **Graphics / 1** at the top from Display and from HUD
  (tasks 0 and 1), let motion settle, then finish. Compare **Baseline** with
  **Slowdown** in both directions. Alternate condition order between players.
- Include long baseline traversals to **Privacy / 1** and **Controls / 1**
  (tasks 2 and 3). Ask whether players lost their place. Only if disorientation
  recurs, repeat those tasks with **Overview** and compare against baseline.
- Report completed and missed targets, maximum distance past each target,
  final absolute error, observed correction gestures and start-to-finish time.
  Count corrections from observation. Input direction changes can include
  momentum and do not identify distinct gestures. Check slowdown steps and
  overview frames to confirm each aid engaged. Record retained list bytes
  and median and p95 list update time alongside the observations. Browser
  clock precision can round short updates to zero. Keep both aids off by
  default unless the comparison shows a benefit.

### Live evidence

The [session record](https://github.com/The-Ludus-Project/Ludus/issues/4160#issuecomment-8179951190)
tracks device results and player comparisons separately from the automated
replays. The first native traces used Qt 6.10.2 on Wayland. All 285 nonzero
touchpad inputs and 459 wheel inputs matched the conversion rules. The longest
pause before reversal was 605 ms for the touchpad and 796 ms for the wheel.
The 459 wheel inputs landed in 388 different draws. Each draw agreed with
the last event assigned to it.

The browser reported pixel mode for all 55 nonzero touchpad inputs and 125
wheel inputs. Platform preserved the fractional touchpad deltas. The longest
pause into reversal measured 567.9 ms on the touchpad and 247.4 ms on the
wheel. A wheel step moved 120 CSS pixels in this browser session and 60
logical pixels in the native fixture. Keep the two hosts separate in comparisons.

Those traces predate the cache key correction. They establish input and offset
behavior only. Use the corrected layout for all player comparisons.
