# Drift game engine integration

Status: Engine boundary for the M0/M1 slice, October 3, 2026. This document
records the public engine boundary for a ripple-controlled boat game. It adds no
runtime code and does not require a new engine gameplay subsystem.

The game lives in the separate [Ludus-Sandbox repository](https://github.com/Alegruz/Ludus-Sandbox).
Its `docs/RIPPLE_GAME_DESIGN.md`, `docs/RIPPLE_GAME_ARCHITECTURE.md`, and
`docs/RIPPLE_GAME_MILESTONES.md` own mechanics, physics, content, and delivery.
Sandbox implements the first boat/ripple trial. Its
`docs/RIPPLE_GAME_IMPLEMENTATION.md` records the actual SDK, rendered browser
evidence and remaining physical-device acceptance. Rocks and docking are the
next gameplay milestone.

## Existing public rendering is the initial path

Use [public fullscreen rendering](../development/fullscreen-rendering.md),
[ADR 0011](../decisions/0011-public-fullscreen-rendering.md), and the
[SDK handoff](../development/fullscreen-rendering-handoff.md). The current public
API exposes opaque shaders/uniform/pipeline handles, one uniform binding, and
one fullscreen triangle draw per frame. Uniform data is bounded to 16384 bytes;
resource readiness, resize, synchronization, and shutdown remain engine-owned.

Sandbox can draw water, rings, boat, circular rocks, and dock analytically in one
fragment pass. The M1 upload block is 432 bytes: original ocean data, boat/game
state and sixteen contiguous vec4 ripple records. Slang uses individually named
ripple fields to accommodate the current WebGL 2 reflection subset. The CPU
array has the same layout. Per-target reflection, SPIR-V validation and real
WebGPU/WebGL 2 software rendering pass; these results do not establish a general
shader-array guarantee. No texture/sprite API, multiple draws, compute water simulation,
or GPU-to-CPU wave readback is required for the first playable version.

The separately pinned [Slang toolchain](../decisions/0010-shader-toolchain-feasibility.md)
and `ludus_compile_shader` produce game-owned SPIR-V/WGSL artifacts and generated
GLSL ES for the existing WebGL 2 fallback at build time.
Game source and generated artifact integration stay in Sandbox. Keep private
probe headers and native/WebGPU handles out of its includes. Validate any larger
uniform block independently; the earlier diagnostic layout is not a universal
packing guarantee.

## Repository ownership

| Requirement | Owner and action |
| --- | --- |
| Ripple contact/impulse, water drag, collision, docking, retry | Sandbox simulation |
| Boat/ring/hazard/dock appearance and ocean palette | Sandbox shader/render snapshot |
| Fixed gameplay ticks, input action queue, camera fit, levels | Sandbox session and game data |
| Generic pointer events and cancellation | Existing Ludus Platform/Input facilities; extend only for a reproduced gap |
| Mouse/touch placement semantics and DOM/HUD focus | Sandbox action mapping and web shell |
| Shader generation, public GPU upload/draw/lifecycle | Existing Ludus tooling/RHI |
| Installed SDK dependency closure and consumer build failures | Ludus packaging when independently reproduced |
| Optional native module reload and editor services | Existing GameHost work, with a separate Sandbox adapter |

The subsequent [CPU fluid field](fluid-field.md) supplies reusable grid
simulation through `Ludus::PhysicsFluid`. Sandbox retains authored wind modes,
splash lifetimes, rock-to-mask conversion, boat response and shader extraction.
This extends the original boundary with a generic numerical module; do not add
engine Boat, Ripple, Dock, or game-specific current APIs.
Use bounded game records for one boat and small rock/ripple pools. The
[game world proposal](game-world.md) supplies ownership/update guidance; the jam
slice need not wait for generic entity storage, jobs, or a complete ECS.

## Coordinate and input acceptance

The game uses world meters with positive Y up; engine fragment coordinates use a
top-left origin. Sandbox owns the conversion and a camera that fits the complete
level at different aspect ratios. Use the actual acquired frame extent and the
canvas CSS rectangle consistently so touch/click and visible rings agree under
DPR and resize. Resizing changes presentation, not world collision geometry.

Audit the public pointer event path for primary touch identity, exactly-once
down edges, cancellation, blur, and visibility behavior before claiming mobile
support. Pointer position fields alone do not prove these contracts. An engine
fix should preserve generic event behavior; the game's cooldown and placement
rules remain outside Platform. Real mobile browser/GPU acceptance is separate
from software-rendered browser and native headless evidence.

## GameHost coordination

Native GameHost integration remains an optional later adapter. The browser
trial uses the existing statically linked application and DOM input bridge; it
does not require a parallel module loader or certify native pointer services.

The inspected [project SDK design](project-sdk-workflow.md) establishes external
game ownership and installed SDK consumption. The host design uses a
versioned game function table, a separate play process, explicit checkpoints,
and static gameplay linkage for shipping. Browser dynamic Wasm reload is deferred.
Do not create a parallel loader or infer complete ocean rendering/pointer service
support from a demo host's ability to present a frame.

Sandbox's pure simulation should support a future host adapter without making
the jam game depend on it. Verify the actual ABI and host service capacity before
adopting the host. A later shader/uniform service must define generation ownership,
staging restrictions, GPU retirement, and invalidation across reload. Game
checkpoints encode owned state explicitly and exclude pointers, padding, GPU
handles, and callbacks. An incompatible game schema requests migration/restart;
an engine ABI change rebuilds/restarts the host.

## Engine work admission and verification

No engine implementation change is requested by this document alone. Reproduce
an SDK, pointer, or rendering limitation with a small external consumer before
opening a new engine slice. Sandbox's existing validation note records a historic
Threads dependency workaround; check the selected SDK/current package config
before treating it as an unfixed current issue.

Prioritize a real running ocean baseline, then one steerable boat, then a rock
and dock. Keep optional host/editor integration independent. Reuse existing
shader, RHI, lifecycle, SDK consumer, header, sanitizer, format, and tidy gates
for any engine change. Gameplay tests belong in Sandbox. Record actual rendering,
device, packaging, and touch evidence without converting compilation or historical
chat progress into acceptance.

## Filter cosmetic ripples by pixel footprint

Thanks to **Huw Bowles, Daniel Zimmermann, Chino Noris and Beibei Wang**,
*Crest: Novel Ocean Rendering Techniques in an Open Source Framework*,
SIGGRAPH 2017, slides 29–30 and 44, for tying wave frequencies and normal detail
to sampling resolution. Drift's top-down fullscreen shader reconstructs the
solver's slope and adds three cosmetic sinusoidal terms. The shader already
computes metres per pixel from the view height and acquired target height. At
a 100 m view height, 360 framebuffer rows and the minimum 3 m wave-scale setting,
the finest cosmetic term has about one pixel per wavelength. Its vertical phase
step exceeds the Nyquist limit, so the shader can sample the term as a false
lower frequency. The calculation establishes a sampling risk. The visibility
of that artifact still depends on the scene and display.
[SIGGRAPH course slides](https://www.advances.realtimerendering.com/s2017/Ocean_SIGGRAPH17_Final.pptx) ·
[Sandbox shader at the reviewed revision](https://github.com/Alegruz/Ludus-Sandbox/blob/09f3d0b35781ab37f5eed247b176e88d4d73132b/shaders/ocean.slang#L265-L288)

For a sinusoid over an unwarped square pixel, the exact box average multiplies
its amplitude by `sinc(phaseStepX / 2) * sinc(phaseStepY / 2)`, with `sinc(x)`
defined as `sin(x)/x` and continuous at zero. Averaging 32 × 32 equal-area
subpixel samples agreed with this formula to within 0.0002 RMS in normalized
mode amplitude over the sampled phases at 360, 720 and 1080 rows with the 3 m
setting. Box averaging alone leaves residual energy above Nyquist. A prototype
can compare it with a smooth frequency cutoff before treating either as an
image-quality improvement. The measured scalar check excludes advection and
the final nonlinear shading.

Validate an app-owned filter against a supersampled image of the cosmetic
terms. Use a fixed-time size sweep and an animated run with the minimum wave
scale on the packaged WebGPU and WebGL 2 app. Keep the unfiltered shader as the
control. Check that the filter reduces aliasing where the wave is undersampled
and retains the resolved detail at larger frame sizes. Scope the change to the
cosmetic slope contribution. Solver heights, transported foam and boat response
come from the CPU field and need to agree across presentation resolutions.

## River Mouth cross-stroke foam

Keep the authored Drift material. In the patch just right of the boat, the
transported ink has no directional response as the light turns. A single
mean-path approximation reduced image and temporal error, but missed **34%**
of the reference's grazing-light shape signal. The experiment leaves
[PhysicsFluid](fluid-field.md), the water surface and the game shader unchanged.

### Reproduce the comparison

Use the [reviewed Ludus-Sandbox revision](https://github.com/Alegruz/Ludus-Sandbox/tree/09f3d0b35781ab37f5eed247b176e88d4d73132b)
and a Development SDK. From Ludus, set `GAME` to that checkout and `SDK` to
the installed prefix. This standalone capture uses the game's own CPU
simulation and upload builder. The file is a sequence of little-endian
`OceanUniforms` uploads specific to that revision. Run on a little-endian
POSIX host with the SDK compiler and Python 3.10 or later.

```bash
mkdir -p out
clang++ -std=c++23 -O2 -ffp-contract=off -fno-exceptions -Wall -Wextra -Werror \
  -DLUDUS_SANDBOX_WITH_SDK -DLUDUS_BUILD_DEVELOPMENT=1 \
  -I"$GAME/src" -isystem "$SDK/include" tools/drift-foam/capture.cpp \
  "$GAME"/src/game/*.cpp "$GAME"/src/ocean/ocean_clock.cpp \
  "$GAME"/src/ocean/ocean_settings.cpp "$GAME"/src/ocean/ocean_uniforms.cpp \
  -L"$SDK/lib" -lludus_physics_fluid -lludus_foundation_math \
  -lludus_foundation_containers -lludus_foundation_memory -lludus_foundation_base \
  -o out/capture
out/capture > out/river.bin
python3 scripts/python/benchmark_drift_foam.py out/river.bin
```

Start River Mouth with sea strength and cosmetic waves at zero. After 300
ticks, stroke from (−3, −54) to (3, −54) m. Save ticks 301–420 at 60 Hz
with the follow camera at each committed pose. Its Y moves from −41.465 to
−38.238 m. All three evaluations share the same decoded samples in the
32 × 40 pixel crop starting at (348, 246) of the 640 × 360 frame. The
installed SDK and a second capture built with the checkout's `field.cpp`
gave identical bytes (SHA-256
`293e354baff3e1b1f2a4d516b4bdf7a61a26d5f5cb960e88b12295bf4ff6bd73`).

The host evaluates the [water blend](https://github.com/Alegruz/Ludus-Sandbox/blob/09f3d0b35781ab37f5eed247b176e88d4d73132b/shaders/ocean.slang#L260-L314)
in scene-linear luminance before river markings, vignette and gameplay
overlays. It uses the packed heights, quadratic slopes and foam, bilinear
displacement, pigment and paper grain. Host precision can differ from shader
hash arithmetic. Foam amount is 0.35 with RGB (0.953, 0.933, 0.863).
Transported coverage is the increase in the saturated 0.94-weighted blend
after adding the noisy smoothstep of the field (0.015 to 0.45).
Removing it preserves the ordinary water, including painted accents.

### What the optical control measures

Thanks to Ruizeng Li, Xinyang Liu, Runze Wang, Pengfei Shen, Ligang Liu and
Beibei Wang for the idea of aggregating scattering in the liquid channels
where films meet. See the [EGSR 2025 project abstract for *Bidirectional
Plateau-Border Scattering Distribution Function for Realistic and Efficient
Foam Rendering*](https://wangningbei.github.io/2025/BPSDF.html).
This test uses an idealized channel model. It does not reproduce the
authors' neural model or establish physical accuracy for real foam.

- Condition on a channel hit with equal probability of three tangent axes
  60° apart. For a circular channel of radius 0.5 mm, integrate straight
  throughput `D = exp(−1.3 L)` over uniform impact parameter `b`, with
  `L = 2 sqrt(r² − b²) / sin(angle to axis)` in mm. Diffuse incidence uses
  a cosine-weighted hemisphere. The grazing backlight starts along +X at
  12° elevation and turns once over the replay. Compare unit incident power
  locally, without cast shadows or a change to the underlying water light.
- The candidate substitutes the mean normal chord `πr/2` and RMS sine
  across axes (also across incidence for diffuse). It needs one exponential.
  Both optical models split the surviving scattered energy equally between
  hemispheres. For grain-modulated ink luminance `A`, reflection is
  `S = A(1 − D)/2` and transmission is `D + S`. The covered view receives
  `S + D × water` with the oblique beam outside the view. The ink control
  contributes `A` and blocks the background. Its R/T pair is an effective
  blend comparison. The game supplies no physical scattering function.
- Freeze tick 331. Inside a 14-pixel radius set the input to 0, 0.15 or
  0.45 with zero outside. Compare mean covered R/T separately from mean
  crop coverage. Boundary contrast is the mean signed inside-minus-outside
  luminance across horizontal and vertical crossings. Shape is the standard
  deviation of covered return divided by local ink luminance, with coverage
  held at unity. Score the centered per-pixel difference against the
  integrated response so an offset cannot mimic shape.

| Field and light | Coverage | R/T, integrated | R/T, candidate | Boundary, ink / integrated / candidate |
| --- | ---: | --- | --- | --- |
| Clean, either | 0 | 0 / 1 | 0 / 1 | No boundary |
| Sparse, diffuse | 0.03061 | 0.31381 / 0.63006 | 0.31778 / 0.62538 | 0.04113 / 0.00645 / 0.00656 |
| Sparse, grazing | 0.03061 | 0.33430 / 0.60590 | 0.33522 / 0.60482 | 0.04113 / 0.00735 / 0.00728 |
| Continuous, diffuse | 0.13360 | 0.31381 / 0.63006 | 0.31778 / 0.62538 | 0.18931 / 0.03796 / 0.03848 |
| Continuous, grazing | 0.13360 | 0.33430 / 0.60590 | 0.33522 / 0.60482 | 0.18931 / 0.04191 / 0.04158 |

Clean output matched ordinary water exactly. Ink R/T was 0.91790 / 0 on
covered pixels. Diffuse shape was zero throughout. Both grazing patches
gave 0 for ink, 0.01352 integrated and 0.00899 for the candidate. Doubling
quadrature order from 16 to 32 changed static straight throughput by at most
0.000228 and moving pixel luminance by at most 0.00000489.

### Moving wake and decision

Mean coverage was 0.02141 and peak coverage 0.10711. Spatial error is RMS
of the scene-linear residual against integration. Temporal error is RMS of
its first difference at fixed screen pixels over 119 frame pairs, including
the same camera and fluid motion in each evaluation.

| CPU patch | Spatial RMS | Temporal RMS | Frame CPU p95 | Material wall p95 | Peak traced scratch |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ink | 0.014789 | 0.00081734 | 52.34 ms | 26.96 ms | 176 B |
| Candidate | 0.00004327 | 0.00000921 | 53.15 ms | 61.54 ms | 176 B |

These are CPython 3.12 measurements on a heavily loaded arm64 Mac. Frame
CPU time combines shared reconstruction and each material pass. Material
wall time includes scheduling delays. The passes alternate order. Neither
time includes simulation, reference integration, presentation or GPU work.
Each uses the same 16,336 B input and a 10,240 B luminance destination with
zero extra resident tables or history. Scratch is peak Python allocation
during one warm material pass on the continuous control, excluding shared
samples and output. The offline capture occupies 1,960,320 B.

This trial required each mean R/T error within 0.02, centered shape error
within 20% of nonzero reference variation and both wake errors below ink.
The grazing shape error was 0.00458 against a 0.00270 allowance. Averaging
axes loses the response when light aligns with a channel. Keep the effect
out of engine and World material controls. Revisit if a directional
approximation passes this comparison, then verify the same cooked material
in World and a relocated Drift SDK app and time the actual game frames.
