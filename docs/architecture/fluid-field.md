# CPU shallow-water field

Status: Ludus exercises the field through native tests, the installed SDK
consumer and the Wasm probe. Native Raster Play advances each authored
[Fluid Surface](../development/editor-workspace.md#author-a-fluid-surface)
at fixed World ticks before submitting its updated geometry. The planned World
Demo consumer advances it during [Motion](frame-update.md#simulation-phase-contract)
using the fixed tick duration.

`Ludus::PhysicsFluid` exports `<ludus/physics/fluid/field.h>` on native and
Emscripten targets. It extracts the reusable numerical core used by
[Ludus-Sandbox](https://github.com/Alegruz/Ludus-Sandbox), including conservative
height transport and a donor drainage limiter. The game owns authored sea modes,
splash envelopes, rock geometry, boat response, input mapping and rendering.

## Model and numerical choices

A centered rectangular basin has a constant flat bed, cell-centered elevation
and staggered face velocities. In continuous notation the model is
`du/dt + u·grad(u) = -g grad(h) - grad(p/rho) - damping*u`,
`dh/dt = -div((Depth+h)*u)`. This is depth-averaged shallow water.

Each substep midpoint-backtraces velocity, applies gravity and external pressure
on open faces, damps/clamps face velocity, transports the material map and foam,
and advances height using shared upwind depth fluxes. A cell's available water
above `MinimumDepth` limits its outgoing flux. Each shared face uses the donor's
scale once, so neighboring updates cancel and total volume is conserved to
roundoff. Height is never independently clipped. Closed faces carry zero normal
flow. Exact cell traversal rejects backtraces and stroke centerlines that cross
solids, including short corner intersections. Brush footprints affect nearby
open faces; the mask does not implement visibility shielding across a wall.

The substep policy is `0.3*min(dx,dy)/(MaxSpeed+sqrt(g*maxTotalDepth))`, recomputed
from the current height before each step. The speed cap bounds components;
using the smaller spacing with the 0.3 factor also bounds the two-axis transport
rate. This is a conservative engineering policy for this implementation, not a
proof of convergence for arbitrary forcing. Pressure and resolution admission
limits keep arithmetic finite; callers must handle `WorkLimit`.

Semi-Lagrangian velocity advection is dissipative and is not a conservative
momentum/shock solver. Foam and displacement are visual material diagnostics;
energy is a resting-depth reference diagnostic, not an exact invariant. The
model excludes variable bathymetry, wet/dry shores, deep-water dispersion,
overturning waves, moving-solid coupling, GPU solving and bitwise cross-platform
determinism. Gravity divergence is deliberately retained to change height.

## Public contracts and cost

All APIs are `noexcept` with explicit status. Initialization uses fallible Ludus
arrays and private storage; invalid configuration or allocation failure preserves
a previous field. Same-resolution initialization and all subsequent operations
reuse storage. Public views never expose ownership. Masks and pressure are
row-major cells; initial velocity uses `(Width+1)*Height` U faces and
`Width*(Height+1)` V faces. Any nonzero mask value is solid.

Reset and forcing validate whole inputs before mutation. Pressure remains held
until replaced, and its units are pressure divided by density (`m²/s²`). An empty
pressure view clears it. A stroke integrates a compact brush along its segment;
spacing controls quadrature error, while integrated strength depends on distance
rather than the number of pointer events. A rejected stroke applies no impulse.

`TryAdvance` accepts at most 0.25 s. On `WorkLimit`, `StepInfo` reports actual
partial progress; retry only the remaining duration. Invalid input preserves the
field and the output. `TryGetStepLimit` supports callers which update pressure
sources between substeps. Samples outside/inside solids preserve the output.
Configuration admission ranges live beside their checks in `field.cpp`.

Storage is O(cells + faces), roughly 113 bytes per cell, plus face-row padding.
Stepping, diagnostics and pressure validation are O(cells); stroke work is
bounded to 8192 brush samples and resolution is capped at 256 per axis.
Initialization/reset clears state. The field is single-owner, without internal
locks, callbacks or global simulation state.

## Validation

Native Catch2 coverage checks invalid-operation preservation, move ownership,
event-density forcing, opposite strokes, strong-pressure volume conservation and
positive total depth, solid basin isolation, a flat lake at rest, corner traversal,
all-solid masks and explicit partial advancement. The installed SDK consumer
links the exported target and exercises forcing, stepping, sampling and volume.
The web fluid probe executes that same corpus as Wasm under pinned SDK Node.

### Analytic closed basin

The shared SDK and Wasm corpus starts with zero velocity, no pressure, and a
cell-centered elevation
`h = A cos(πs/L)`, with `s` measured from the closed west or south wall.
The constant-depth linear limit gives wave speed `c = sqrt(gH)` and period
`T = 2L/c`. Projecting the evolving elevation onto the initial spatial mode
gives a signed amplitude. The test linearly interpolates four zero crossings,
then averages the two like-direction crossing intervals. First-crossing phase
is reported separately as the offset from `T/4`, in cycles. Amplitude loss is
measured at the returning crest near `T`. Summing cell elevations with cell-area
weights gives volume drift relative to the initialized basin at each step.
[Shared corpus source](../../tests/sdk_consumer/fluid.cpp)

The basin is 16 × 4 m with gravity 8 m/s² and an initial amplitude of 5 mm
(at most 0.5% of resting depth). The X mode runs at 1 and 4 m resting depth on
both 16 × 8 and 32 × 16 grids. The Y control runs on the finer grid at 1 m
depth, with 0.5 m X spacing and 0.25 m Y spacing. Steps are at most 6.25 ms
and land on analytic quarter-period checkpoints. The baseline also runs with
half the step and, separately, one quarter of the amplitude. Every advance must
take one solver substep.

The relative period and depth-ratio tolerances are 0.8%, and the first-crossing
phase tolerance is 0.004 cycles. The centered staggered spatial difference
alone shifts the coarsest tested fundamental period by about 0.16%. The
remaining allowance covers temporal error and finite-amplitude transport.
The undamped crest may change by up to 1.5%, and the integrated volume
may drift by up to 10⁻¹⁰ m³.

The energy check independently integrates `g h²/2` at cell centers and
`H u²/2`, `H v²/2` at their respective staggered faces, per unit density.
Interior samples have area `dx dy`. Wall faces have half that area and
zero normal velocity. The test samples directly at open face centers through
`TrySample`. At successive analytic quarters over two cycles, at least 95% of
the energy must alternate between kinetic and potential. It measures total
energy drift one cycle apart at the falling zero crossings, sampling within
one step of each crossing, and after exactly `2T` relative to the reset. The
undamped bound is 2% for both measures. The 0.08 s⁻¹ damping control must lose
energy at matched phase and lose at least 25% by `2T`.

The single-step force check uses the coarse basin with
`h(x,y) = 0.002x − 0.003y` and pressure divided by density `−g h`. A 6.25 ms
step must leave all elevations and interior velocities unchanged within
10⁻¹² m and 10⁻¹² m/s respectively. Releasing the same planar surface with zero
pressure must instead yield −0.0001 m/s in X and +0.00015 m/s in Y before wall
effects. The first failing sample identifies its component, units, cell and
expected value. In a local fault-injection control, swapping the force
denominators kept the balanced case at rest. The released check identified
the X component at cell (1, 1) and reported −0.0002 m/s against −0.0001 m/s.

| Case | Analytic period (s) | Native SDK period (s) | Wasm period (s) |
| --- | ---: | ---: | ---: |
| X, coarse, 1 m | 11.313709 | 11.331897 | 11.331897 |
| X, coarse, 4 m | 5.656854 | 5.665939 | 5.665939 |
| X, fine, 1 m | 11.313709 | 11.318258 | 11.318258 |
| X, fine, 4 m | 5.656854 | 5.659115 | 5.659115 |
| Y, fine, 1 m | 2.828427 | 2.832948 | 2.832948 |

Both platforms measured shallow/deep period ratios of 2.00000350 on the
coarse grid and 2.00000491 on the fine grid. Undamped first-crossing error
stayed below 0.00070 cycles, crest loss below 0.18%, and volume drift below 1.2 × 10⁻¹⁵ m³.
The pressure-balanced case had zero measured error. The released
velocity errors were below 6 × 10⁻²⁰ m/s.

| X, coarse, 1 m control | Energy drift at matched phase | Energy drift at 2T |
| --- | ---: | ---: |
| Baseline | −0.332% | −0.654% |
| Half timestep | −0.332% | −0.658% |
| Quarter amplitude | −0.083% | −0.159% |
| Explicit damping | −59.81% | −83.83% |

Halving the timestep changed the two-period drift by less than 0.004
percentage points. Reducing amplitude cut the drift by about fourfold at
the same grid and timestep. In this fixture the measured loss is more
sensitive to amplitude than timestep.

To rerun, build and run `ludus_sdk_consumer` against the installed native SDK
and build `ludus_web_fluid_probe` in the Emscripten tree. Run
`ctest --test-dir <web-build> -V -R '^ludus_web_fluid_corpus$'` to see the
individual phase, amplitude, volume, energy, and pressure measurements.

### Sandbox water view

Use the Sandbox revision linked below with an installed browser SDK. In a
disposable copy, return a `BorrowedView<const uint8>` from the render
uniform-upload lambda to match the current RHI API.

1. Load an open-water `LevelDefinition` with half extents (8, 4) m and default
   spawn, zero river speed, and no rocks. Select Ocean mode, pause automatic
   advancement, reset the presentation clock, and set sea strength to zero.
2. In `WaterField::Reset`, seed the 48 × 64 game grid with
   `0.08 cos(π(x + 0.5)/48)` m for column index `x`. Initialize the SDK field
   with the same game extents, gravity 8 m/s², zero damping, and resting depth
   1 m. Reset with the seeded cells and an empty solid mask. Repeat the same
   setup at 4 m depth. The larger crest makes the game render response easier
   to see.
3. Keep the normal water draw and advance exactly one 1/60 s Ocean-mode tick
   at a time with sea strength held at zero. Read the height channel of
   `DriftWaterSample` at the 48 column centers along the basin midline and
   project it onto the initial cosine. Interpolate the first zero crossing.
   Capture the presented canvas at launch and after 170 ticks for both depths.

In Chromium with WebGL 2 and SwiftShader, the mode crossed zero at 2.82857 s
for 1 m depth and 1.41331 s for 4 m depth, a time ratio of 2.0014. At tick
170 (2.83333 s), the projected height was −0.21 mm at 1 m depth and
−79.89 mm at 4 m depth. The shallow basin was nearly flat while the deep
basin had reversed its initial crest. The normal water-view captures
matched at reset and differed at the matched tick.

For a higher-contrast inspection capture, color the existing shader's
`surfaceAt(world).height` inside the basin. Map zero to neutral gray, +80 mm
to orange, and −80 mm to blue using linear interpolation. Keep the same
`BuildUniforms` upload and water sampling, then capture both depths at the same
ticks. This palette makes the reversed crest easy to see at the matched tick.

[Sandbox source at the qualification revision](https://github.com/Alegruz/Ludus-Sandbox/tree/09f3d0b35781ab37f5eed247b176e88d4d73132b)

See [the reference review](fluid-field-reference-review.md) for source scope and
which numerical decisions are Ludus adaptations.
