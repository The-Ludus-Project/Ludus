# CPU shallow-water field

Status: Ludus exercises the field through native tests, the installed SDK
consumer and the Wasm probe. Native Raster Play advances each authored
[Fluid Surface](../development/editor-workspace.md#author-a-fluid-surface)
at fixed World ticks before submitting its updated geometry. The
[World Demo](../examples/world-demo.md#room-water) advances one field per room
during [Motion](frame-update.md#simulation-phase-contract) by the fixed tick
duration, before Gameplay reads it. When the per-tick work bound runs out, the
tick faults rather than completing.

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

## Fixed inlet and outlet faces

The field starts closed. After `TryReset`, pass a borrowed list to
`TrySetBoundaryFaces`. The field copies the entries. Omitted faces close,
an empty list closes the basin and reset clears the prescription. On the west
and east edges, the index is a row increasing in +Y. On the south and north
edges, it is a column increasing in +X. Each face must touch fluid and appear
once at most. A solid neighbor returns `SolidCell`. Invalid views, sides,
indices, duplicates and out-of-range or nonfinite inputs return
`InvalidArgument`. Rejection preserves the previous boundary and velocities.

For a stationary face with outward normal **n**, the requested discharge per
metre of edge is `q = ExteriorDepth × NormalVelocity` (m²/s). The reference
depth is in [`MinimumDepth`, `17 × Depth`] metres and the signed velocity
is in [`−MaxSpeed`, `MaxSpeed`] m/s. Negative supplies water and positive
removes it. The normal points toward −X, +X, −Y or +Y on west, east, south or
north respectively. For example, prescribe −0.5 m/s on each west face and
+0.5 m/s on each east face at 1 m depth. Set interior U to 0.5 m/s, V to zero
and damping to zero for a steady flat channel. `TrySetVelocity` preserves
the boundary prescription.

The inlet imposes the signed normal velocity on the staggered face before
backtracing, including the first substep. Its advective momentum flux per unit
density and edge length is `q × NormalVelocity × n`. The boundary prescribes
no tangential impulse or hydrostatic head. An outlet uses local donor depth
to cap discharge at `depth × MaxSpeed`. It then shares the donor's drainage
factor with all interior and exterior exits. The published outlet velocity is
realized discharge divided by pre-step local depth, oriented along the normal.
The existing semi-Lagrangian interior still dissipates momentum. This prototype
adapts the relative normal flow idea from Stomakhin and Selle,
[Fluxed Animated Boundary Method, §§4.1–4.4](https://alexey.stomakhin.com/research/siggraph2017_fab.pdf),
to fixed grid faces.

For each completed substep, multiply discharge by edge length (`dy` on west
and east, `dx` on south and north) and elapsed seconds. `StepInfo` sums
positive volume magnitudes in m³ separately for each direction, before and
after limiting. Inflow is supplied in full. Check the change in
`Diagnostics::IntegratedHeight` against `RealizedInflow − RealizedOutflow`,
including on `WorkLimit`. Boundary storage is proportional to the perimeter.
Duplicate checking compares pairs at setup. Each substep visits the configured
faces a constant number of times.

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

Storage is O(cells + faces), roughly 113 bytes per cell, plus face-row
padding and one boundary record per perimeter face.
Stepping, diagnostics and pressure validation are O(cells); stroke work is
bounded to 8192 brush samples and resolution is capped at 256 per axis.
Initialization/reset clears state. The field is single-owner, without internal
locks, callbacks or global simulation state.

### Settling

A stepping field costs the same whether waves are large or have died down. A
caller can set `SettleSpeed` and `SettleHeight` to let calm water stop. Both
default to zero, which never settles. After each substep the field checks that
every face speed and elevation is within its threshold and that foam is below
one step of an 8-bit display. After `SETTLE_SECONDS` (0.5 s) of unbroken calm
it settles:

- Velocity and foam become zero. Elevation stays, so volume is unchanged.
- Displacement stays and stops decaying. It decays over minutes, so waiting for
  it would keep still water running.
- `IsActive` returns false, and `TryAdvance` passes time without substeps.

Every stroke restarts the calm period, so repeated weak strokes accumulate
instead of being cleared one by one. Nonzero held pressure or boundary flow
prevents settling. The thresholds measure elevation from the resting surface: a
basin raised by an inflow stays active. The check runs after each completed
substep, so an advance split by `WorkLimit` settles on the same substep as an
uninterrupted one. Settling changes simulation results; treat its thresholds as
replay metadata.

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
individual phase, amplitude, volume, energy, pressure, boundary exchange and channel measurements.

### Straight channel and River Mouth

The shared SDK and Wasm corpus checks a closed idle field, a rejected
replacement, partial advancement on a rectangular grid and two outlets
draining one corner. With 1 mm available over 0.5 m², the outlets requested
0.009375 m³ and removed 0.0005 m³, reaching 0.5 m minimum depth.

In a 16 × 4 m channel with 1 m depth, gravity 4 m/s² and the steady west-to-east
flow above, a single foam marker with decay disabled must travel 2 m in 4 s
within 1 cm. The surface must stay flat within 10⁻¹² m. A separate run starts
with a 5 mm Gaussian elevation at x = 0, standard deviation 0.85 m, and adds
`sqrt(gH) × elevation / H` to U at face centers for a right-going pulse.
At x = 4 m, the incident and return peaks are expected near 1.60 and 5.87 s.
The test takes the largest absolute elevation in (0, 4] and (4, 8] s,
before a second wall return. It requires at least half the initial amplitude
at incidence, a return at most 1.8 times incidence and depths in [0.98, 1.02] m.
The return bound allows the linear fixed-discharge ratio
`(c + U) / (c − U) = 5/3` plus numerical error. A fixed outlet can reflect a
substantial wave. The volume tolerance is 10⁻¹⁰ m³.

| Grid | Step (ms) | Travel (m) | Incident / return (mm) | Pulse depth range (m) | Native / Wasm pulse step (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 32 × 8 | 12.5 | 1.999976 | 3.920 / 3.823 | 0.999980–1.008598 | 0.83 / 0.65 |
| 32 × 8 | 6.25 | 1.999973 | 3.900 / 3.824 | 0.999983–1.008544 | 0.45 / 0.50 |
| 64 × 16 | 12.5 | 2.000000 | 4.444 / 4.925 | 0.999977–1.010592 | 2.43 / 2.57 |
| 64 × 16 | 6.25 | 2.000000 | 4.414 / 4.931 | 0.999988–1.010486 | 2.23 / 2.13 |

Both builds agreed at the precision shown. The 4 s and 8 s runs exchanged
8 and 16 m³ in each direction, respectively. Maximum absolute volume residual
was below 3.5 × 10⁻¹⁶ m³. Halving the timestep changed the reflected peak by
less than 0.007 mm. Halving grid spacing increased it by about 1.1 mm.
The last column gives the median of three runs, each averaging wall time
inside `TryAdvance` per pulse step on a busy arm64 Mac
with concurrent builds (Clang 23 Development and Emscripten 4.0.23 Release
under Node). Rerun on an idle target before budgeting frame time.

#### Drift comparison

Keep the authored current as the game default. In a disposable copy of the
[River Mouth course](https://github.com/Alegruz/Ludus-Sandbox/tree/09f3d0b35781ab37f5eed247b176e88d4d73132b),
the prototype carried a stroke downstream but lost the calm dock approach.

- Run `RippleGame::Tick` at 60 Hz with zero sea strength. Keep the 48 × 64
  rock mask, default damping and 4 m depth. In the baseline, add
  `RiverCurrent` to the closed field once. In the prototype, at each column
  center take the authored Y speed at spawn latitude, seed open V faces with
  that speed and impose its negative on the south edge and positive on the
  north. Suppress the extra mean in boat samples, flow upload and shader.
- In each mode, compare a horizontal stroke from (−3, −54) to (3, −54) m
  to a synchronized unstirred field. Weight cell-center Y by squared curl
  difference. From ticks 1 to 120 the centroid moved +0.013 m in the baseline
  and +2.461 m with boundary transport.
- Record the 65 world-space strokes and actual tick indices from the baseline
  `SailCourse` pilot in `tests/ripple_tests.cpp`. Replay those exact inputs
  before the corresponding prototype ticks. At tick 2910, the baseline
  arrived at (9.14, 56.65) m. The prototype was still playing at (17.38, 27.24) m.
  Water velocity along Y at the dock center was −0.50 and +2.46 m/s respectively,
  including perturbations. Retry restored both boats to (0, −60) m at tick zero.

The same replay ran from an extracted Sandbox `web-release` ZIP in Chromium
140 on WebGPU and forced WebGL 2 with software rendering. Pause the frame
clock, select zero waves and reset before each run. Feed the recorded strokes
through `BeginStroke`, `MoveStroke` and `EndStroke`, advancing the live game
by the recorded tick gaps. Both backends reproduced the terminal states and
positions within 2 cm and passed Retry. These checks used a local build of
the required SDK components and the macOS SPIR-V validator (SPIRV-Tools
2026.4). They cover the experiment on software adapters only.

The fixed outlet draws water through the rescue area, whereas the game tapers
its current there. The measured transport gain alone does not justify migrating
Drift or adding editor controls. A different pilot might still dock.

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
