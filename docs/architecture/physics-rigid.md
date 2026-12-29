# Physics rigid module

`Ludus::PhysicsRigid` (`modules/physics/rigid/`) holds the first six slices
of physics gate P2 in the [physics systems architecture](physics-systems.md#delivery-gates),
tracked as P2.1 to P2.6; P2.7 adds the Wasm consumer, the Box3D comparison and
the [usage guide](../wiki/guides/rigid-bodies.md). A rigid world owns exactly one
[collision world](physics-collision.md#geometry-store-and-collision-world) and
adds static, kinematic and dynamic bodies to it. Bodies have mass frames, a
fixed tick with substeps, ordered force, impulse and kinematic-target commands,
interpolation poses and plain-value state export. Each tick also generates the
bodies' [contacts](#contacts), matches them to the previous tick's, and
[solves](#contact-solver) them with a warm-started soft-constraint solver with
friction and restitution: bodies rest, stack, slide and bounce. Opted-in fast
bodies are [swept](#continuous-collision) against static geometry, including
their rotation, so they cannot pass through thin walls. Same-build
[checkpoints](#checkpoints-and-replay) restore a world exactly, so a run can be
continued, replayed and reduced from any captured tick. Physics P3 adds
sensor occupancy, joints and opt-in sleeping.

The module depends on FoundationBase, FoundationContainers, FoundationIdentity,
FoundationMath and PhysicsCollision. It contains no third-party physics code,
and the installed SDK exports it as a component. Its sources build for native
and Emscripten targets like PhysicsCollision, and installed SDK consumers step
it headlessly on both (see [native and browser replay](#native-and-browser-replay)).
An optional test-only target [compares it with Box3D](#comparison-with-box3d).

Public headers:

| Header | Contents |
| --- | --- |
| `<ludus/physics/rigid/status.h>` | `Status`, `ToRigidStatus` and the velocity and command envelopes |
| `<ludus/physics/rigid/mass_properties.h>` | `InertiaTensor`, `MassProperties`, `BodyLocalPose`, `MassPart`, `PrincipalMassFrame` and the mass functions |
| `<ludus/physics/rigid/body.h>` | `BodyHandle`, `MotionType`, `MassSource`, body and collider descriptions, `BodyState` and `BodyMassInfo` |
| `<ludus/physics/rigid/commands.h>` | `CommandKey`, force, impulse and kinematic-target commands, and `CommandResult` |
| `<ludus/physics/rigid/contacts.h>` | `ContactTable`, `ContactRetirement`, `ContactDiagnostics`, `ContactPointState` and `ContactExportResult` |
| `<ludus/physics/rigid/continuous.h>` | `ContinuousRoute`, `SweepOutcome`, `ContinuousSettings`, `SweepState`, `SweepExportResult` and `ContinuousDiagnostics`; `ContinuousMode` is in `body.h` |
| `<ludus/physics/rigid/solver.h>` | `ContactResponse`, `SurfaceMaterial`, `ContactSolverSettings`, `SolverDiagnostics` and the solver limits |
| `<ludus/physics/rigid/sensors.h>` | Directed sensor occupancy and tick event snapshots |
| `<ludus/physics/rigid/joints.h>` | Joint handles, frames, limits, motors, break thresholds and snapshots |
| `<ludus/physics/rigid/sleep.h>` | Sleep settings, component state and wake diagnostics |
| `<ludus/physics/rigid/rigid_world.h>` | `RigidWorldSettings`, `WorldPhase`, `StepResult`, diagnostics and `RigidWorld` |
| `<ludus/physics/rigid/checkpoint.h>` | `RigidWorldCheckpoint` and `RIGID_SOLVER_REVISION` |

The Doxygen comments beside each declaration are the API contract. This page
explains the model, its limits and how to use it.

## Stepping a world headlessly

The task guide [Simulate rigid bodies](../wiki/guides/rigid-bodies.md) is the
canonical usage walkthrough: linking the installed SDK natively and for Wasm,
creating a world and bodies, stepping and reading state, when a command takes
effect, handling a failed step, checkpoints, and the installed samples. This
page holds the contracts and evidence behind it.

## Mass properties

Mass is in kilograms and inertia in kilogram square meters about the center of
mass (COM). `TryComputeShapeMassProperties` integrates a solid convex shape of
uniform density in its own space:

| Shape | Method |
| --- | --- |
| Sphere | `m = 4/3 pi r^3 rho`, `I = 2/5 m r^2` |
| Box | `m = 8 a b c rho` for half extents, `Ixx = m (b^2 + c^2) / 3` |
| Capsule | Cylinder plus two hemispheres; each cap moved by the parallel-axis theorem from its COM at `3r/8` |
| Hull | Incremental convex hull triangulation of the cooked points, then exact tetrahedron integrals in `float64` |

A cooked `ConvexHull` stores points, not faces. The hull integrator therefore
triangulates the points with the incremental algorithm, removing the faces each
new point sees and coning the horizon to it. Points within a scale-relative
tolerance of the current hull are dropped, which leaves the solid unchanged.
It then sums signed tetrahedra from an interior point to each outward face:
volume, first moment, and the covariance `V / 20 * (sum v v^T + s s^T)`. The
triangulation lives in fixed stack scratch for `MAX_CONVEX_HULL_POINTS` points
and allocates nothing. A rounding failure that would break the closed surface
reports `DegenerateShape` rather than a wrong volume.

`TryComposeMassProperties` combines up to `MAX_MASS_PARTS` parts posed in a
body frame. It rotates each part's tensor (`R I R^T`) and moves it with the
parallel-axis theorem (`m (|d|^2 E - d d^T)`). Parts are **additive**:
overlapping parts count their shared volume twice. When colliders overlap,
author a separate mass proxy and pass it as explicit mass properties.

`TryValidateMassProperties` admits a mass in
[`MIN_MASS_KILOGRAMS`, `MAX_MASS_KILOGRAMS`], a COM inside the coordinate
envelope and a symmetric tensor whose principal moments are positive, satisfy
the triangle inequality (each at most the sum of the other two) and stay above
`MIN_INERTIA_CONDITION_RATIO` of the largest. It rejects nonfinite values,
indefinite tensors, unrealizable moments and ill-conditioned rods.
`TryComputePrincipalMassFrame` diagonalizes the tensor with cyclic Jacobi
rotations and returns `BodyFromCenterOfMass`: the COM and the right-handed
principal axes, kept separate from the authored body frame.

## Bodies

| Motion type | Behavior in this slice |
| --- | --- |
| `Static` | Never integrated; moves only by `TryTeleportBody` |
| `Kinematic` | Follows its velocity or a tick-addressed target; infinite mass, no force response; its COM is its body origin |
| `Dynamic` | Positive mass and inertia; integrates gravity, forces and impulses |

`TryCreateBody` is synchronous. It validates the whole description, computes
the mass frame, checks body and collider capacity, creates every collider in
the owned collision world and only then publishes the body. Any failure creates
nothing. Each `BodyColliderDescription` places a stored shape in the body
frame, with participation, filter, binding, density and an opaque `Material`
identifier. A dynamic body takes
its mass from `MassSource::Colliders` (every non-sensor collider with
`ShouldContributeMass`) or from validated `MassSource::Explicit` properties, which
also allows a body with no colliders. Triangle meshes are never mass sources:
`InvalidMassProperties`.

Attached colliders follow their body: after every tick and teleport, each
collider's world pose is `body pose * collider local pose`. Destroying a body
destroys its colliders. `TryGetBodyColliders` lists them;
`TryAcquireCollisionReadView` opens a protected read phase for queries on
other threads.

## Clock, integration and interpolation

One world has a fixed `TickSeconds` (default 1/60 s) and `SubstepCount`
(default 4). `Step` advances one tick, not a frame delta; the game owns
accumulation, catch-up and pause. Both settings change results and belong to
replay configuration.

Each substep of length `h` integrates every dynamic body's COM state:

1. `v += h (g * GravityScale + F / m)`.
2. In the principal frame, `w += h I^-1 tau`, then the gyroscopic term: solve
   `I (w2 - w1) + h wm x (I wm) = 0`, `wm = (w1 + w2) / 2`, by Newton's method.
3. `x += h v`, and the orientation turns by the exact rotation of `w` over `h`.

The gyroscopic solve follows the Newton formulation in Erin Catto's
[Numerical Methods](https://box2d.org/files/ErinCatto_NumericalMethods_GDC2015.pdf)
(GDC 2015) but iterates the implicit midpoint form instead of one
backward-Euler step. The implicit midpoint rule preserves the torque-free
invariants, kinetic energy and |L|; the backward-Euler step lost 31% of a fast
asymmetric top's energy in 10 s. Body poses are recovered from the COM state
through `BodyFromCenterOfMass`, so an asymmetric compound rotates about its COM,
not its visual origin.

Kinematic bodies move with their velocity. A `KinematicTargetCommand` for tick
T sets the constant linear velocity and the shortest-arc angular velocity that
reach the target during T, then places the body exactly on the target. From
tick T + 1 the body rests there unless a new target or `TrySetBodyVelocity`
moves it. A target of half a turn or more per tick takes the shorter way round;
keep explicit turns as angular velocities.

Each body keeps its previous and current published pose.
`TryGetInterpolatedPose` blends them linearly in position and by normalized
shortest-arc blend in orientation. Creation and `TryTeleportBody` set both
poses equal, which resets interpolation. A teleport is discontinuous: it is not
a fast kinematic move or a sweep, keeps velocities, and does not test initial
overlap in this slice.

## Commands

Commands carry a `CommandKey`: target tick, producer ID and producer-local
sequence. The world keeps pending commands sorted by key and applies one tick's
commands in that order, never in arrival order. Admission happens on the owner
thread and is allowed during a collision read phase.

| Command | Effect |
| --- | --- |
| `TryEnqueueForce` | Force and torque, plus `(p - COM) x F` for an application point, held through every substep of the tick, then cleared after success |
| `TryEnqueueImpulse` | `dv = J / m` and `dw = I_world^-1 (angular + (p - COM) x J)`, applied once at the start of the tick |
| `TrySetKinematicTarget` | Body-frame target pose for the tick, as above |

`CommandFrame::Body` vectors and points are converted at the body's pose when
the tick applies them. Admission fails without admitting anything for a closed
tick (`PastTick`), a stale handle, the wrong motion type, nonfinite or
out-of-envelope values, a duplicate key (`DuplicateCommand`) or a full table.
An admitted command is not proof that its body survives: after a successful
tick, `GetCommandResults` lists each applied command by key with `Applied`,
`BodyDestroyed` or `Superseded` (an earlier kinematic target for the same body
and tick).

## Contacts

A world initialized with `MaxContactPairs` and `MaxContactPoints` generates
contacts every tick. Both default to zero, which turns contact generation
off: `Step` then runs no detection.

```cpp
world.TryInitialize(store,
                    {
                        .MaxBodies = 64,
                        .MaxColliders = 64,
                        .MaxPendingCommands = 256,
                        .MaxContactPairs = 256,
                        .MaxContactPoints = 1024,
                        .Solver = { .Response = rigid::ContactResponse::DetectOnly },
                    });
// ... create bodies ...
const rigid::StepResult step = world.Step();
if (step.Result == rigid::Status::CapacityExceeded)
{
    // step.ExhaustedTable and step.RequiredCount say which table was too small and by how much.
}
StaticArray<rigid::ContactPointState, 1024> points{};
rigid::ContactExportResult exported;
world.TryExportContacts(BorrowedView<rigid::ContactPointState>(points.GetData(), points.GetSize()), exported);
```

### Which pairs make contacts

Contact geometry comes from the collision module's
[contact generation](physics-collision.md#contact-generation). The rigid world
decides which pairs to ask about:

1. Every enabled, solid collider of a **dynamic** body asks the collider
   hierarchy for its candidates: enabled, solid colliders whose filter and its
   own accept each other and whose bounds, widened by `ContactOffsetMeters`,
   overlap its own.
2. A candidate on the same body is skipped.
3. Two dynamic colliders find each other from both sides; the one with the
   lower collider slot reports the pair.
4. If a [joint](#joints-and-tick-boundary-commands) suppresses the body pair,
   skip contact generation for all its collider pairs. Each skipped candidate
   counts once in `JointSuppressedPairCount` and consumes no contact capacity.

Static against static, static against kinematic and kinematic against
kinematic pairs therefore produce no solid contacts, and are never tested.
Sensors are not solid and make no contacts. A pair of two triangle meshes is
counted in `UnsupportedPairCount` and skipped. In every pair the *first*
collider is the one with the lower slot, and normals point from it toward the
second.

### Detection before anything changes

`Step` generates contacts in its `Detect` phase, before it applies a single
command. Detection reads the poses the previous tick published and writes only
scratch tables. It previews joint creation and removal commands due this tick
to decide which pairs to test. The same filter applies to static sweeps.
Other commands leave the starting poses unchanged.

It does change what a capacity failure costs. Every pair is found, generated
and counted even after a table is full, so the required count is exact. If the
tick's contacts do not fit:

- `Step` returns `CapacityExceeded` with `Phase` `Idle`, the `ExhaustedTable`
  (`Pairs` is checked before `Points`) and its `RequiredCount`.
- The tick does not advance. No pose or velocity has changed, the tick's
  commands are still pending, and forces are still held.
- The contacts of the last completed tick are still published, and the cache
  they form is intact.

Reduce the load or [grow the enabled tables](../wiki/guides/rigid-bodies.md#retry-a-tick-without-replacing-handles)
with `TryGrowContactCapacity` and retry. The same tick runs with its commands
applied once. Both contact generations and solver scratch reserve space before
the new limits take effect. A failed allocation may retain private storage,
but preserves the admitted limits, body handles and published state.

| Capacity | Limit | Reserved |
| --- | --- | --- |
| `MaxContactPairs` | `MAX_RIGID_WORLD_CONTACT_PAIRS` (2^22) | Two generations of pair records |
| `MaxContactPoints` | `MAX_RIGID_WORLD_CONTACT_POINTS` (2^24) | Two generations of point records and of patch records |
| `ContactOffsetMeters` | `collision::MAX_CONTACT_OFFSET_METERS` (1 m) | Nothing; the default is two centimeters |

A pair holds at most `collision::MAX_CONTACT_PAIR_POINTS` (32) points in
`collision::MAX_CONTACT_PAIR_PATCHES` (8) patches of at most
`collision::MAX_CONTACT_PATCH_POINTS` (4). The candidate scratch holds one
handle per collider slot, so it cannot overflow.

### Persistent contacts

A solver starts each tick from the impulses of the last one, which is only
sound while a contact point is still the same point. Each point is therefore
identified, and its record carries a `PersistedTickCount` and the solver's
cached normal and friction impulses.

A point's identity is the pair of collider incarnations (slot and generation),
their shapes, the mesh triangle, and the two
[contact features](physics-collision.md#from-a-normal-to-contact-points). Pair
records are kept sorted by their two collider slots and joined with the
previous tick's in one pass; points are matched by comparing those values in
full. No hash takes part, so a hash collision cannot stand for equality.

A cached point is carried over only while everything it depended on still
agrees. Otherwise it retires, under exactly one `ContactRetirement` reason,
the first that applies:

| Reason | When |
| --- | --- |
| `Separated` | The pair has no contacts now: it moved apart, or a collider was destroyed, disabled or filtered out. A new collider in a reused slot is a new pair |
| `GeometryChanged` | A collider of the pair uses a different shape |
| `MaterialChanged` | A collider's `Material` changed (`TrySetColliderMaterial`) |
| `SettingsChanged` | The world's contact settings changed |
| `Teleported` | A body of the pair was teleported, even to the same pose |
| `FeatureChanged` | The pair still touches, but no current point has this point's triangle and features |
| `NormalChanged` | A current point has the same features, but its patch normal turned by more than `collision::CONTACT_PATCH_NORMAL_COSINE` (five degrees) |

Shapes and contact settings cannot change after creation in this slice, so
`GeometryChanged` and `SettingsChanged` are checked but not yet reachable.
Colliders with different materials are different colliders, so a patch never
mixes materials. Changing a material's friction value, rather than a collider's
material identifier, does not retire the cache: the solver
[clamps](#warm-starting) the cached friction impulse to the new bound.

### Diagnostics and export

`GetContactDiagnostics` describes the last detection, including one whose
`Step` failed on capacity:

| Field | Meaning |
| --- | --- |
| `JointSuppressedPairCount` | Distinct candidate collider pairs skipped by joints |
| `CandidatePairCount`, `TestedPairCount`, `UnsupportedPairCount` | Bounds candidates, pairs sent to contact generation, and mesh-mesh pairs skipped |
| `PairCount`, `PatchCount`, `PointCount` | What the tick's contacts are, or would have been |
| `GeneratedPointCount` | Points before reduction |
| `TriangleTestCount`, `ApproximatePatchCount`, `DiscardedPatchCount` | Mesh work, patches whose penetration search stopped at a bound, and patches beyond the pair limit |
| `PersistedPointCount`, `NewPointCount` | Cache hits, and points with no usable cached point |
| `RetiredPointCounts`, `GetRetiredPointCount(reason)` | Cached points not carried over, by reason |
| `PairHighWater`, `PointHighWater` | Largest counts of any detection since initialization |
| `ExhaustedTable`, `RequiredCount` | The table the last detection exhausted, and what it needed |

Every current point is persisted or new, and every cached point was persisted
or retired. A detection that failed on capacity matched nothing, so its cache
counts are zero.

`TryExportContacts` writes one plain-value `ContactPointState` per point of the
last completed tick: both bodies and colliders, the patch index and normal,
position, separation, features, triangle, `PersistedTickCount`,
`IsApproximate`, the pair's mixed material, and the solver's impulses (see
[impulses in the export](#impulses-in-the-export)). Points come in pair order,
then patch, then point. A buffer that is too small still reports `PointCount`.
The contacts are those detected at the start of that tick, from the poses the
tick before published. `ContactExportResult::TickSeconds` is that tick's
duration.

## Contact solver

A world whose `Solver.Response` is `ContactResponse::Solve` (the default)
responds to its contacts. Solving needs two more reserved tables, which are
zero exactly when contacts are not solved:

```cpp
world.TryInitialize(store,
                    {
                        .MaxBodies = 64,
                        .MaxColliders = 64,
                        .MaxPendingCommands = 256,
                        .MaxContactPairs = 256,
                        .MaxContactPoints = 1024,
                        .MaxSolverRows = 1024 * rigid::CONTACT_POINT_ROW_COUNT,
                        .MaxIslands = 64,
                        .MaxSurfaceMaterials = 8,
                    });
world.TrySetSurfaceMaterial(ice, { .Friction = 0.05 });
world.TrySetMaterialPairOverride(rubber, asphalt, { .Friction = 1.1, .Restitution = 0.3 });
```

`ContactResponse::DetectOnly` keeps generation, matching and export but lets
bodies pass through each other, for contact research and for the contact tests.

### Soft Step

The solver is the warm-started sequential-impulse solver with soft
constraints, substeps and relaxation that Erin Catto's
[Solver2D](https://box2d.org/posts/2024/02/solver2d/) names Soft Step. Each
tick:

1. **Prepare** every contact point once: anchors from both centers of mass,
   effective masses of its normal row and two friction rows, the mixed
   material, the friction basis, the approach speed for restitution, and the
   [warm-start](#warm-starting) impulses.
2. For each of `SubstepCount` substeps of length `h`:
   1. integrate velocities (gravity, forces, torque, gyroscopic term);
   2. warm start: apply every point's accumulated impulses;
   3. solve with the soft position bias for `IterationCount` passes, with
      [extra contact passes for coupled impacts](#coupled-impacts).
   4. integrate poses;
   5. relax `RelaxIterationCount` times without the bias.
3. Apply restitution once, then store the impulses and publish.

Rows hold fixed anchors for the tick; the current separation of a point is
recomputed from both bodies' motion since the tick began. Each manifold solves
its normal rows first, so the friction rows are bounded by this pass's normal
impulses.

| Row | Bound | Target |
| --- | --- | --- |
| Normal | accumulated impulse `>= 0` | separating contacts (`s > 0`) may close at `s / h`; penetrating ones are pushed out softly, at most `MaxCorrectionSpeedMetersPerSecond` |
| Friction (two per point) | the friction vector lies on the disk of radius `mu * normal impulse` | zero tangential relative velocity, no bias |

### Tuning in hertz

Stiffness is a frequency and a damping ratio, converted relative to the
substep: with `omega = 2 pi f`, the bias rate is `omega / (2 zeta + h omega)`
and the mass and impulse scales follow from `h omega (2 zeta + h omega)`. The
effective frequency is `min(ContactHertz, 0.25 / h)`, doubled for contacts
against a static or kinematic body; `SolverDiagnostics` reports both.

| Setting | Default | Meaning |
| --- | --- | --- |
| `ContactHertz` | 30 Hz | Contact stiffness |
| `ContactDampingRatio` | 10 | Strongly overdamped: push out without bouncing |
| `MaxCorrectionSpeedMetersPerSecond` | 3 m/s | Fastest push-out |
| `AllowedPenetrationMeters` | 0 m | Depth held rigidly without push-out |
| `RestitutionThresholdMetersPerSecond` | 1 m/s | Slower approaches never bounce |
| `IterationCount`, `RelaxIterationCount` | 1, 1 | Regular passes per substep |
| `RestitutionIterationCount` | 8 | Restitution passes per tick, stopping early once one applies nothing |

A soft contact under steady load rests slightly inside: about `L g / omega^2`
deep, where `L` is the load relative to the row's effective mass. A cube on a
floor rests 0.07 mm deep; a column of cubes compresses at every interface (see
[evidence](#evidence)). A nonzero `AllowedPenetrationMeters` holds penetration
up to that depth rigidly; within it a soft row without bias would sag under a
steady load. The default is zero because a stack whose interfaces cross that
boundary rocks.

### Friction and materials

Friction is one Coulomb coefficient for sticking and sliding. The first
friction row of a patch follows the patch's sliding direction once it slides
faster than 1 mm/s; slower patches use a fixed orthonormal basis of the normal
(Duff and colleagues, 2017). The two rows have different effective masses, so
a fixed basis would turn the clamped friction vector away from the motion: an
incline test measured friction about 9% weaker than declared before the
alignment.

Materials are identifiers on colliders (`BodyColliderDescription::Material`).
`TrySetSurfaceMaterial` gives an identifier its friction and restitution; an
identifier without an entry uses `Solver.DefaultMaterial` (friction 0.6,
restitution 0). A pair mixes to the geometric mean of the frictions, so an
authored zero-friction surface stays slippery, and the larger restitution.
`TrySetMaterialPairOverride` replaces the mix for one pair in either order,
and `TryGetMixedMaterial` reports what the solver will use. Both tables are
sorted, reserved at initialization and changed only on the owner thread.

### Warm starting

A point warm starts only from a cached point that
[persisted](#persistent-contacts). The cached friction impulse is a world
vector: it is projected onto the current friction basis, which drops any part
along the current normal, and clamped to `mu * cached normal impulse` with the
current material. `SolverDiagnostics::ClampedWarmStartCount` counts the
clamps, for example after a lower friction is set.

### Coupled impacts

When two balls strike a third together, the second contact changes the middle
ball's velocity after the first contact has already solved. Integrating poses
at that point can leave one side too deep. The next warm start reapplies the
impact impulses, and once the bodies separate with zero accumulated impulse,
relaxation cannot pull them back together.

At preparation, a manifold counts as an incoming impact if no point has a
warm-start impulse and at least one point is closing fast enough to reach
contact within this tick at its initial normal speed. Several corners of one
patch count once. Two or more such manifolds in one island bring its biased
contact solve to at least `MIN_IMPACT_SOLVE_PASSES` (4) in each substep of
that tick. Extra passes run after warm starting and before regular iterations,
in the same manifold order. Joint, relaxation and restitution counts stay
unchanged. This is a bounded estimate of which impacts interact, with no
guarantee of exact symmetry for arbitrary stacks or mass ratios.

`SolverDiagnostics::ExtraImpactPassCount` sums these extra passes over islands
and substeps. One qualifying island at the defaults adds 12 passes over the
tick. Four or more configured iterations already cover the minimum.

### Restitution

After the substeps, a point bounces when its normal approach speed at
preparation exceeded `RestitutionThresholdMetersPerSecond` and it pushed during
the tick. The target separating speed is `e` times the approach speed.
Restitution only pushes: a point already separating faster keeps its velocity.
Resting contacts never bounce on their own corrections.

Restitution runs up to `RestitutionIterationCount` passes (8 by default) and
stops once a pass applies nothing, so a single impact costs one pass. One
sequential pass is not enough for simultaneous impacts: the first contact
bounces against a neighbour that has not bounced yet. Two balls striking a
resting middle ball at once then left as (-1.05, -0.47, +1.53) m/s with 46% of
their energy, mirrored by creation order. Repeated passes meet every target
together. Each shrinks the remaining error about fourfold in that three-ball
line, and eight leave (-2.0, 0.00003, +2.0) m/s with 99.996% of the energy.

### Islands, rows and capacity

Islands are the dynamic bodies connected through contacts; static and
kinematic bodies do not connect them, and every dynamic body is in exactly one
island, singletons included. Islands are numbered by their smallest body slot
and manifolds are solved island by island, in pair order within an island.
Each contact point needs `CONTACT_POINT_ROW_COUNT` (3) rows.

Rows and islands are counted in the `Detect` phase from the tick's contacts,
after pairs and points and before any command is applied. Exhaustion behaves
exactly like [contact exhaustion](#detection-before-anything-changes): `Step`
returns `CapacityExceeded` with `ExhaustedTable` `Rows` or `Islands` and the
`RequiredCount`; the tick, poses, velocities, pending commands, held forces and
the published contacts and solver diagnostics are unchanged.

| Capacity | Limit |
| --- | --- |
| `MaxSolverRows` | `MAX_RIGID_WORLD_SOLVER_ROWS` (2^26) |
| `MaxIslands` | `MAX_RIGID_WORLD_BODIES` (2^20) |
| `MaxSurfaceMaterials` | `MAX_SURFACE_MATERIALS` (2^16) |
| `MaxMaterialPairOverrides` | `MAX_MATERIAL_PAIR_OVERRIDES` (2^16) |

### Impulses in the export

Every `ContactPointState` reports what the second body received; the first
received the opposite. A positive normal impulse pushes the bodies apart.

| Field | Meaning |
| --- | --- |
| `NormalImpulse`, `TangentImpulseWorld` | Net impulse applied during the tick, N s: every application counts once, including each substep's warm start, the solve and relaxation corrections and restitution |
| `CachedNormalImpulse`, `CachedTangentImpulseWorld` | The accumulated impulse of the last substep, which the next tick warm starts from; never sum these |
| `Friction`, `Restitution` | The pair's mixed material when the contact was detected, also under `DetectOnly`; when solved, it bounded the point |

Dividing an applied impulse by `TickSeconds` gives the mean force over the
tick: summed over a resting cube's corners it is the cube's weight. How four
coplanar supports share a load is not determined for a rigid body; their sum
and moment are. Each point's applied friction stays within `Friction` times
its applied normal impulse.

### Solver diagnostics

`GetSolverDiagnostics` describes the last solved tick: substep duration,
effective stiffness, island, manifold, point and row counts, warm-started,
clamped and restitution points, and high-water marks of rows and islands. It
also reports **residuals**: after the last relaxation pass and before
restitution, each row's projected impulse correction under the relaxation
pass's own math and current bounds, evaluated without applying it. Maximum and
root mean square are reported separately for normal and friction rows, with
`SeparatingNormalRowCount` (normal rows at zero) and
`SaturatedFrictionRowCount` (friction rows on the Coulomb bound). A saturated
row with a zero residual is feasibly saturated; a nonzero residual is a
correction the row still asks for.

A private, opt-in trace for tests and the P5 benchmark
(`src/internal/rigid_world_solver.h`, never installed) records the serial
manifold order, island membership, which endpoints each manifold writes, and
the rows at a chosen substep and pass, into caller storage. Attaching it changes
neither tick hashes nor allocations. The per-manifold kernels are separate from
the serial phase drivers, so a benchmark can run them in another order.

## Continuous collision

Discrete collision is the default: contacts are found at tick boundaries, so a
body that moves further than its size plus the contact offset in one tick can
pass through a thin wall. A dynamic body created with
`BodyDescription::Continuous = ContinuousMode::AgainstStatic` is swept instead:

```cpp
world.TryInitialize(store, { /* ... */ .MaxContinuousBodies = 8 });
world.TryCreateBody(
    {
        .LinearVelocityWorld = {80.0, 0.0, 0.0},
        .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&bulletCollider, 1),
        .Continuous = rigid::ContinuousMode::AgainstStatic,
    },
    bullet);
// After each Step:
rigid::SweepState sweep;
rigid::SweepExportResult exported;
world.TryExportSweeps(BorrowedView<rigid::SweepState>(&sweep, 1), exported);
// sweep.Outcome, sweep.StopSeconds, sweep.HitCollider, sweep.HitNormalWorld, ...
```

### Capability matrix

| Moving body | Obstacle | Behavior |
| --- | --- | --- |
| Dynamic, `AgainstStatic` | Static convex or triangle-mesh collider | Swept, linear and angular motion |
| Dynamic, `AgainstStatic` | Kinematic or dynamic collider | Not swept; counted in `SkippedMovingCount`, left to discrete contacts |
| Dynamic, `AgainstMoving` | Any | `TryCreateBody` returns `Unsupported` |
| Static or kinematic with a continuous mode | Any | `Unsupported` |
| Continuous body with a triangle-mesh collider | Any | `Unsupported` |
| Any body, `Discrete` | Any | Discrete contacts only |

`MaxContinuousBodies` reserves the live continuous bodies;
creating one more returns `CapacityExceeded`, and destroying one frees its
slot. Sensors are not solid and are never obstacles.

### Sweeping the integrated motion

After the substeps and restitution, each continuous body is swept along the
motion the integrator actually produced. Within substep `k` its center of mass
moved at the constant velocity `v_k` and turned at the constant angular
velocity `w_k`, so any of its points moved at most `|v_k| + |w_k| R`, where `R`
is the largest distance from the center of mass to its solid colliders. The
sweep is conservative advancement (Mirtich, 1996): measure the distance `d` to
every static obstacle with `CollisionReadView::MeasureSeparation` at the
current time, then advance while no point can move further than
`d - TargetSeparationMeters`. Every pass measures every candidate, so the
earliest contact wins whatever order the obstacles are found in.

| Outcome | When | The body |
| --- | --- | --- |
| `Miss` | The sweep reached the end of the tick | Keeps its integrated pose |
| `Hit` | An obstacle came within the target gap plus a quarter of it | Placed at that time's pose |
| `BudgetStop` | `PassBudget` passes were spent | Placed at the last time proven clear |

A stopped body keeps its velocities. The gap it stops at (`TargetSeparationMeters`,
5 mm by default) is inside the contact offset, so the next tick's
contacts find the obstacle and the solver resolves the impact, with
restitution if the materials have it. Every outcome is conservative: the body
never passes the first contact. A query failure, which leaves the sweep unable
to prove where the body may stop, faults the step with
`FaultReason::ContinuousQueryFailed`.

What the body already touches at the start of the tick (`InitialOverlapCount`)
is left to the discrete contacts while it stays that close, so a body resting on
or sliding along a floor is not frozen by its own sweep. Touching means within
the gap a `Hit` can stop at, the target gap plus a quarter of it: with a
narrower band, a tumbling body that a sweep stopped would be stopped again at
the start of every later tick. Against a mesh the rule applies to each triangle,
so a body sliding on a floor is still swept against a wall of the same mesh.

A floor is often several meshes, such as one per voxel or terrain chunk, and the
body does not touch the next one yet. The sweep therefore passes the poses of
the rest of the tick to `MeasureSeparation`, which leaves out mesh triangles
that the motion stays on one side of. Four limits follow:

- A body may end the tick up to the target gap deep in such a triangle's plane.
  The next tick's contacts push it out.
- A body that turns more than one radian in a substep is swept against every
  triangle, so a small, fast-rolling ball can still stop for a tick at a seam
  between two meshes. A mesh that such a body touches is left to discrete
  contacts as a whole.
- The rule reads mesh triangles only. Neighbouring convex colliders, such as a
  row of static boxes, can still stop a sliding body at their seams.
- A convex collider or triangle that the body touches at the start of the tick
  is left to discrete contacts for all of the body. The far end of a long body
  can swing through the triangle that its near end stands on.

### Sweep export and diagnostics

`TryExportSweeps` writes one `SweepState` per continuous body of the last
completed tick, in body slot order: the route, the outcome, `StopSeconds` and
`TickFraction`, the passes spent, the static candidates measured, initial
overlaps and skipped moving colliders, the reach, the colliders, normal and
position of a hit, the separation at the stop, and the start and stop poses.
`GetContinuousDiagnostics` sums the tick's outcomes, passes and measurements.

| Setting | Default | Meaning |
| --- | --- | --- |
| `MaxContinuousBodies` | 0 | Live continuous bodies, in [0, `MAX_RIGID_WORLD_BODIES`] |
| `Continuous.PassBudget` | 32 | Passes per body per tick, in [1, `MAX_CONTINUOUS_PASS_BUDGET`] (1024) |
| `Continuous.TargetSeparationMeters` | 0.005 | Stop gap, in (0, `MAX_CONTINUOUS_TARGET_SEPARATION_METERS`] (0.1 m); keep it below the contact offset |

## Sensors and tick events

Enable sensor occupancy with `MaxSensorPairs` in the rigid World settings.
Give a convex collider sensor participation and clear solid participation.
Query participation is independent. At each successful tick, the World checks
enabled colliders with symmetric simulation filtering, excludes colliders on
the same body and measures signed narrowphase separation at the final poses.
Each sensor reports its own directed pairs. Touching at zero separation leaves
the pair outside the occupancy set.

After `Step`, read current occupancy with `GetSensorOverlaps` and deferred
`Begin`, optional `Stay` and `End` records with `GetSensorEvents`.
The reads report available counts and copy a whole requested snapshot when
the buffer fits. End events retain the prior collider incarnations and game
bindings. Checkpoints capture the last published occupancy and event batch
along with the rest of the World, so replay emits identical transitions.

The World reserves two event slots for every admitted pair slot. If the
final occupancy exceeds capacity, the World enters `Faulted` with
`SensorCapacityExceeded` and the required pair count. The failed tick does
not advance the completed tick or replace the last sensor batch. Restore a
checkpoint to continue, or create a World with enough capacity for the scene.
The event buffer is independent of optional contact export. The native SDK
consumer runs the same fixed-tick crossing with contact export off, complete,
and limited to one contact point, comparing sensor records and same-build
tick hashes. A second crossing exceeds the required pair budget and verifies
that the previously accepted event and occupancy records remain readable.

## Joints and tick-boundary commands

Set `MaxJoints` to reserve slots for pending and active joints. Each slot
includes its scalar rows, up to `MAX_ROWS_PER_JOINT`, and a diagnostic record.
The contact row budget and `SolverDiagnostics::IslandCount` still describe
contacts. Joint rows participate in the same serial biased solve and relaxation
passes, in joint-slot order. The solver uses bounded work even for redundant
loops. Inspect residuals and saturation when deciding whether a step size,
iteration count and mass ratio suit a mechanism.

Queue `JointCreateCommand` with `TryEnqueueCreateJoint`. Its handle is reserved
on admission and takes effect at `CommandKey::TargetTick`. Queue removal with
`TryEnqueueDestroyJoint`, using a key ordered after creation. Joint, force,
impulse and kinematic commands share the key space. Removal at tick T means
the joint applies no impulse in T. Destroying an endpoint retires the joint at
the next commit. A stale or foreign handle cannot affect a subsequent
incarnation. Use a replacement at a command boundary to change a joint's
authored parameters.

Connected bodies collide by default. Set
`JointDescription::ShouldCollideConnected = false` when overlapping shapes
at an anchor would push the links apart. Any active joint with this setting
suppresses solid contacts between its two bodies, regardless of endpoint
order. Other neighbors, sensor events and joints anchored to the world are
unaffected. The filter reserves one key per joint slot at initialization.

On activation, cached points retire as `ContactRetirement::Separated`.
Removing the last suppressing joint allows fresh contacts in the removal
tick. A break takes effect on the next tick. Neither case reuses the old
contact impulses. Checkpoints preserve the setting for pending and active
joints. Solver revision 4 includes it in the replay hash.

Describe each attachment with a `BodyLocalPose`. The second endpoint can be
the fixed world frame, with a null body handle and `IsSecondWorld`. At least
one endpoint must be dynamic.

| Kind | Constrained motion |
| --- | --- |
| Distance | Fixed separation between anchors. Zero separation locks the three translations at the anchors. |
| Ball | Coincident anchors with free rotation. |
| Fixed | Coincident anchors and coincident frame orientations. |
| Hinge | Coincident anchors and aligned +X axes. Signed twist from the first frame to the second has a principal angle in radians. |
| Slider | Coincident orientations and locked transverse position. The signed free coordinate is the second anchor's displacement along the first frame's +X, in meters. |

For a hinge or slider, an optional range bounds the free coordinate. A motor
targets signed free-axis speed. It can spend at most `MaximumEffort` times the
substep duration in impulse each substep. Effort is torque in N·m for a hinge
and force in N for a slider. A hard limit can oppose the motor. A distance
joint with nonzero rest length uses the first frame's +X if both anchors
coincide. A hinge reports a singular axis and omits its free-axis row when the
twist is undefined at a half-turn swing. The remaining rows still run.

`TryExportJoints` reads the last completed tick in slot order. A small buffer
gets an explicit incomplete prefix. A break threshold compares the largest
absolute row impulse divided by the substep duration with the configured
linear or angular threshold. A broken joint emits one `HasBroken` record,
then retires before the next tick solves. A snapshot reports end poses,
maximum constrained position and angle error, row velocity residuals, sampled
reaction and motor saturation. Record the tick and completion flag when
comparing snapshots.

## Sleeping and wake diagnostics

Enable `Sleep.IsEnabled` to reserve a component and diagnostic entry per body
slot. Dynamic bodies are grouped by solved contact and active joint
connectivity for that tick. A static or kinematic endpoint can support a
component without joining distinct dynamic components. A component sleeps
only after each member stays below both the COM speed and angular speed
thresholds for the dwell duration. Bodies using continuous collision and
components subject to gravity without fixed support stay awake. Sleeping
clears residual velocities, skips integration and solving and keeps colliders
available to contacts, queries and sensors.

An accepted force or impulse, explicit velocity, teleport, moving kinematic
endpoint, motor, joint change or solved contact change can wake the connected
component before simulation. `BodyState::IsSleeping` reports the current state.
`TryExportSleep` reports a bounded last-tick snapshot containing the lowest-slot
member's identity, quiet time and sleep/wake transition of each dynamic body.
Its component describes sleep connectivity. Contact solver islands have a
separate scope.

### Stepping the P3 qualification scenarios

The native SDK consumer loop in `tests/sdk_consumer/rigid_p3.cpp` runs fixed-tick scenes for attachment and release,
load paths, hinge loops, oscillation stability, and transient connectivity.
The P3 evidence lines return the tick and units needed to compare paused
snapshots. Read only after an accepted `Step` and use the exact same snapshot
tick when reopening a checkpoint. The fixture supplies `RigidWorldSettings::TickSeconds` in the
[fixed simulation phase](frame-update.md#simulation-phase-contract) and reads interpolated
poses in the presentation phase. Pause and single step advance the planned
simulation tick only. Replay hashes cover the accepted physics ticks.

For the load path, pause at ticks 119, 239, and 240. Use one normal impulse
scale across the three snapshots. Sum each interface's points once, since each
point already aggregates the substeps. Keep impulses in N·s. To display mean
force in N, divide by that snapshot's `TickSeconds`. Walk the recorded pairs
from the selected support, and mark missing points in a truncated prefix.
The second stack remains a separate component. At tick 240 the upper
interface disappears.

For the transient connection, step the six-tick trace and inspect the edge
table. Its two persistent edges link bodies 0–1 and 2–3. The bridge 1–2 joins
them at tick 1 and is unchanged at tick 2. Tick 3 is deliberately absent and
connectivity is unknown there. Tick 4 is the first accepted snapshot that
proves separation. The fixture restores that tick's checkpoint and measures
reopening and exporting it. This table uses the exported joint edges and independent
components over those edges.

The hinge stability fixture compares 60 Hz and 120 Hz steps against a
240 Hz control, with unloaded, 10:1 and 40:1 mass cases. For the equal-work
40:1 comparison, changing damping at eight iterations left anchor drift above
the 25 mm budget. The separately qualified 40:1 configuration uses 40 Hz
joint frequency, 16 solve and relaxation iterations per substep, and the
default damping. The four-bar uses a bounded 24 N·m motor and reports both
anchor closure and contact residuals even when an obstacle stalls the link.

## Phases and failures

```text
Idle -> Detect -> Commit -> Simulate -> Publish -> Idle
           \-> Idle (contact, row or island capacity)   \-> Faulted
```

Callers observe `Uninitialized`, `Idle` or `Faulted`; the other phases exist
during `Step`. The rows of the
[failure table](physics-systems.md#world-phases-commands-and-failure-contracts)
that apply without contacts behave as follows:

| Result class | Behavior |
| --- | --- |
| Invalid input, handle or phase; unsupported capability | No mutation, output unchanged, the failing field named by the status |
| Initialization or admission capacity or allocation failure | `TryInitialize` installs nothing; a full body, collider, lease or command table creates or admits nothing |
| `Step` preflight failure | `InvalidPhase` (uninitialized, or a collision read view active) or `Faulted`: the tick does not advance, commands stay pending, published state is unchanged |
| Contact, row or island capacity exhausted after detection | `CapacityExceeded` with the exhausted table and its required count: the tick does not advance; no pose, velocity or cached contact changes; commands stay pending and forces stay held |
| Successful step | The tick advances exactly once, forces are consumed, the epoch advances and results are published |
| Nonfinite state or a COM outside the coordinate envelope after advancement begins | `Faulted`: state may be partially advanced, no tick or results are published, and every later mutation, command and step is rejected with `Faulted`. Velocities are checked after each substep's solve, before a nonfinite impulse reaches a pose |

A faulted world still answers `TryGetBodyState`, `TryExportBodyStates` and
`GetDiagnostics`, which reports the `FaultReason` and the first faulted body.
Restore a [checkpoint](#checkpoints-and-replay) captured before the fault, which
returns the world to `Idle` at the captured tick, or destroy and rebuild it. The architecture's
capacity row says that commands already committed for the tick stay applied.
This world detects and counts rows and islands
[before it commits](#detection-before-anything-changes), so at exhaustion
nothing has been committed and the commands simply stay pending. Incomplete
event output arrives with events.

Every table is reserved at initialization from `RigidWorldSettings`: body slots,
collider attachments, pending commands, results, two generations of contact
pairs, patches and points, the candidate scratch, the solver's body, manifold,
point and island tables, the material tables, and each continuous body's substep
motion, sweep record and candidate scratch. Joint slots include bounded rows and
published records. Sleep and sensor tables are reserved when enabled. Body creation, command
admission, `Step` with its contact detection, export, teleport, checkpoint
capture and restore, and the state hash never allocate; the allocation tests
replace the global allocator to fail every initialization allocation in turn and
to prove that an active tick performs none.

## Checkpoints and replay

A `RigidWorldCheckpoint` captures everything a later tick reads, so that a
restored world continues exactly as the original did. This is the
[exact same-build continuation](physics-systems.md#performance-debugging-and-acceptance)
of the architecture, not a save file: a checkpoint holds this process's handles
and this build's record layouts.

```cpp
RigidWorldCheckpoint checkpoint;
if (checkpoint.TryReserve(world) != Status::Success) { /* allocation failed */ }
// Between ticks: no allocation.
checkpoint.TryCapture(world);
// ... step on, or fault ...
checkpoint.TryRestore(world); // the world is Idle at checkpoint.GetTick()
```

`TryReserve` is the only checkpoint call that allocates. Its reservation
covers the world's capacities at that time. After contact growth, an older
checkpoint can still restore without shrinking the world. It rejects a new
capture with `CapacityExceeded` if the published contacts no longer fit,
preserving its previous capture and shape leases. A capture holds:

- the bodies with their mass frames, integration state, kinematic targets and
  teleport history, and their collider attachments;
- the collision world's colliders, hierarchy and free lists, through a
  [`collision::CollisionWorldCheckpoint`](physics-collision.md#checkpoints);
- the pending commands, the last results and the pending-command high-water
  mark;
- the published contacts with their cached normal and friction impulses, the
  contact settings revision and the contact tick;
- the surface materials and pair overrides;
- the continuous bodies' last sweeps;
- the sensor occupancy and event batch, joint reservations, cached joint impulses
  and published joint records, and body sleep state and diagnostics;
- the contact, solver and continuous diagnostics, the epoch and the next tick.

Solver scratch (rows, islands and manifolds) is rebuilt every tick from the
published contacts, and is not captured. A capture is permitted while the world
is `Idle`. A restore is permitted while it is `Idle` or `Faulted`, so a faulted
world can return to its last complete checkpoint. Both refuse with
`InvalidPhase` while a collision read view is active, and restore only into the
world the checkpoint was reserved for. The checkpoint keeps a lease on every
captured collider's shape, so a shape released after the capture stays alive
until the checkpoint lets it go. Restoring advances the epoch past both the
current and the captured one, so a read view or epoch taken earlier is never
mistaken for a current one.

### Replay record

`RigidWorld::ComputeStateHash` hashes the named fields every later tick reads:
the next tick, each live body's slot, generation, motion, center-of-mass state,
velocities, poses and target state, the pending commands, the published
contacts with their cached impulses, materials, sensor occupancy and events,
joint reservations and row caches, and body sleep state. Floating-point values
enter by their bits; handles enter as slots and generations, never as the
process-local owner token, so two worlds built and driven the same way hash
alike. A same-build replay records the world settings,
`RIGID_SOLVER_REVISION`, the ordered commands of every tick, and the tick
hashes. Results are comparable only at the same solver revision, which
advances whenever a change can alter a tick for the same inputs.

`ludus_physics_rigid_tests` checks, on one scene with a stack, a pushed slab,
a bouncing ball, a kinematic platform and a continuous bullet:

- Continuation from a checkpoint reproduces every tick hash of the
  uninterrupted run, and so does a faulted world restored from its last
  checkpoint.
- A known divergence, one changed impulse after the checkpoint, is located at
  its tick, with the implicated body's velocity mismatch. Delta debugging
  (Zeller and Hildebrandt) then reduces the 125-command suffix to the two
  commands that still reproduce the same tick and mismatch, in 84 replays.
  Keeping a prerequisite group up front (Lee et al.), every command on the
  implicated body up to the divergent tick, gives the same two commands in two
  replays. A wrong group, the slab's pushes, fails the oracle. Print the reduced
  ordered commands with:

  ```bash
  out/build/macos-clang-debug/modules/physics/rigid/ludus_physics_rigid_tests "[reduction]" -s
  ```

- Generated command sequences (Klein, Flatt and Findler) over two bodies and a
  four-command queue, from seeds 2031, 7 and 1193, match an independent model
  of open ticks, admitted keys and queue length. They reach duplicate, past-tick
  and full-queue rejections and a recovery, and a checkpoint taken with admitted
  work pending reproduces the result keys and hashes of the rest of the
  sequence.

### Checkpoint spacing and retention

The spacing trial records a 240-tick run with a checkpoint every 20 ticks and
locates a divergence injected at tick 225. Each replay start verifies the
restored state hash against the capture before replaying. Measured on macOS
arm64 in a debug build:

| Start | Replay ticks to tick 225 | Replay ticks to tick 130 |
| --- | --- | --- |
| Initial state | 240 (629 ms) | 130 |
| Even spacing, 4 checkpoints at ticks 0, 60, 120, 180 | 60 (178 ms) | 10 |
| Recent-dense, 4 checkpoints at ticks 0, 160, 200, 220 | 20 | 130 |
| Even spacing with the nearest checkpoint missing | 120 | |

One capture of this scene holds 13,156 bytes, takes about 78 us and restores
in about 29 us. Every start finds the same first divergent tick. A missing
checkpoint falls back to the earlier complete one at a longer distance. Dense
recent checkpoints (Boothe) shorten recent requests but make a request just
older than the dense part replay from the initial state. Even spacing (Netzer
and Weaver) stays the policy until a debugging workload shows a repeatable
benefit for recent requests within its older-request budget.

### Capacity and diagnostics inventory

Every table is reserved at initialization, and exhausting one fails before
any state changes:

| Table | Reserved by | When it is full |
| --- | --- | --- |
| Body slots | `MaxBodies` | `TryCreateBody` returns `CapacityExceeded` and creates nothing |
| Collider attachments | `MaxColliders` | `TryCreateBody` returns `CapacityExceeded` and creates nothing |
| Pending commands and results | `MaxPendingCommands` | The command is refused with `CapacityExceeded`; admitted commands stay pending |
| Contact pairs, points (and patches) | `MaxContactPairs`, `MaxContactPoints` | `Step` returns `CapacityExceeded` with `ContactTable::Pairs` or `Points` and the required count; nothing changes |
| Solver rows and islands | `MaxSolverRows`, `MaxIslands` | `Step` returns `CapacityExceeded` with `ContactTable::Rows` or `Islands` and the required count; nothing changes |
| Contact and sweep candidate scratch | `MaxColliders` | Cannot overflow: it holds one handle per collider slot |
| Surface materials and pair overrides | `MaxSurfaceMaterials`, `MaxMaterialPairOverrides` | `TrySetSurfaceMaterial` or `TrySetMaterialPairOverride` returns `CapacityExceeded` |
| Continuous bodies, their motion and sweeps | `MaxContinuousBodies` | `TryCreateBody` returns `CapacityExceeded` for one more continuous body |
| Joint slots and rows | `MaxJoints` | `TryEnqueueCreateJoint` returns `CapacityExceeded` without reserving an incarnation |
| Sensor pairs and events | `MaxSensorPairs` | Pair overflow faults the tick without publishing a new batch |
| Sleep component and diagnostic records | `MaxBodies` when enabled | One entry per body slot |
| Checkpoint storage | `TryReserve` | Reserved for the world's capacities; capture and restore cannot run out |

A preflight refusal
(an uninitialized world or an active read view) and a capacity exhaustion after
detection both leave the tick, poses, velocities, published contacts and
pending commands as they were. The same-tick test checks both on one world,
then removes the load and checks that the tick's kinematic target lands once,
its force acts once, and nothing is applied again on the following tick. A
structural change made before the step, creating a body, stays applied
throughout: this world [detects before it commits](#detection-before-anything-changes),
so nothing of the tick was committed.

High-water marks: `RigidWorldDiagnostics::PendingCommandHighWater`,
`ContactDiagnostics::PairHighWater` and `PointHighWater`, and
`SolverDiagnostics::RowHighWater` and `IslandHighWater`, which include ticks
that failed. Incomplete output is explicit: `StepResult::ExhaustedTable` and
`RequiredCount`, `IsComplete` on every export, and `SweepOutcome::BudgetStop`
for a continuous body stopped by its pass budget. Faults name a `FaultReason`
and the first faulted body. A dense pile of 40 overlapping cubes on a floor
reports 1,402 candidates, 701 tested pairs and 2,801 points in one detection,
within the admitted pair and point limits; with 16 pairs admitted it fails with
`ContactTable::Pairs`, the required count and an unchanged state hash.

## Native and browser replay

`tests/sdk_consumer/rigid_replay.cpp` is one authored scene with a recorded
input sequence: a floor, an exactly aligned stack of three 1 m cubes, a ball
dropped from 2 m with restitution 0.5, and a sphere falling from 20 m that
takes a 10 N s sideways impulse at tick 0. The stack's top cube takes a
300 N s push at tick 100. The native SDK consumer and the Wasm consumer
(`tests/sdk_consumer/rigid_web`) both run it, and each run checks it against
independent answers:

- The ball's first contact is within two ticks of the free-flight time.
- The ball's rebound apex is below `e` times the drop.
- The stack is at rest by tick 90, under 1 cm/s and within 5 mm of its
  resting heights.
- The impulse appears first in the state exported after its target tick's
  step, for targets 0 and 5, at `J / m`, with gravity's `-g t` unchanged to
  1e-9.
- A world admitting one contact pair rejects the stack's three with
  `ContactTable::Pairs`.

Each run prints `rigid-replay` lines: samples every 15 ticks, the impulse
timing, the rejection and a summary with the state hash and the stepping cost.
`scripts/python/rigid_replay_compare.py` pairs two runs' samples tick by tick
and reports unavailable samples. All bodies must agree within 1e-9 m in
position and 1e-9 m/s in velocity per component. The report separates the
stack from the two spheres so a change in contact behavior is easy to see.

Before solver revision 5, rounding the world-space areas of two equal faces
could switch the clipping reference and reverse the solve order (#2687).
Revision 5 keeps the first face when both alignment and area tie, as described
in [contact generation](physics-collision.md#from-a-normal-to-contact-points).
In a Linux x86-64 Debug replay with fused multiply-add enabled in the SDK
consumer, the maximum stack differences against Wasm over all 180 ticks
were 7.59e-18 m and 8.41e-17 m/s. The feature order and signed separations
matched at every tick.
This comparison allows different state hashes across builds.

The original measurements below cover the replay on macOS arm64.

| Run | Build | Size | Stepping cost per tick |
| --- | --- | --- | --- |
| Chrome 156 on macOS arm64 | `-O2`, `-sENVIRONMENT=web` | 449,137 B `.wasm`, 68,770 B `.js` | 51 us |
| Node 22.16 | `-O2`, `-sASSERTIONS=1`, as in CI | 453,857 B `.wasm`, 84,148 B `.js` | 244 us |
| Native, macOS arm64 | Debug SDK | | 302 us |

The runnable example of the [usage guide](../wiki/guides/rigid-bodies.md#check-a-prediction-with-the-runnable-example)
runs in the same consumers. It checks two falling spheres against expected
samples that `scripts/python/generate_rigid_example.py` computes in closed form
from the frozen fixture `tests/sdk_consumer/rigid_example.json`, and the
`ludus_rigid_example_expected_samples` test keeps that table current. Its
native, Node and Chrome samples are byte-identical. Two controls show what a
mismatch looks like: a mismatched fixture version, and spheres released one
tick late.

The sizes cover the rigid corpus, the analytic fixtures and the replay scene
together. Chrome and Node produce the same state hash. The batch's browser job
builds the Wasm consumer from the installed web SDK and runs it in Node.

## Comparison with Box3D

`tests/physics_comparison` is an optional, test-only project. It builds
against an installed SDK and fetches Box3D at commit
`336263320469e5e9febfe18697ab562488f7e97a`, the P0 probe's pin. It is serial,
scalar and single precision. It is never installed and nothing depends on it.
It describes each scene once in Ludus units and converts gravity, tick,
substeps, contact stiffness, damping, push-out speed, restitution threshold,
friction, restitution and density to both engines. It compares the converted
settings before any parity statement. Both engines mix friction by geometric
mean and restitution by maximum. The analytic answer stays the oracle;
agreement with Box3D is behavioral evidence.

```bash
cmake -S tests/physics_comparison -B out/build/physics-comparison -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<installed SDK>
cmake --build out/build/physics-comparison
out/build/physics-comparison/ludus_physics_comparison [--samples]
```

Set `FETCHCONTENT_SOURCE_DIR_BOX3D` to a checkout of the pinned commit to
build offline. Measured on macOS arm64, Release:

- **Drop and rebound:** a 0.25 m ball from a 2 m center height, `e = 0.5`. The
  report splits the shared tick axis into pre-contact, impact and recovery
  windows, with paired samples and residuals for the impact window, or every
  window with `--samples`.
  - Both engines touch down at tick 36.
  - The apexes are 0.414 m (Ludus) and 0.418 m (Box3D), against an analytic
    0.4375 m without discrete sinking.
  - Pre-contact residuals are 1.3e-6 m and 7.2e-6 m/s, Box3D's float32.
  - The largest residual is the second impact in recovery: 2.0 m/s at tick
    89, where the two engines' second bounce lands a tick apart.
  - Ludus's free flight matches `v = -g t` to 1.2e-14.
- **Controls:**
  - A matched trace (Box3D against itself) has no residual.
  - A Box3D trace generated from a drop 5 cm higher, which moves its own impact
    one tick later, is located at the impact tick 36. The impact window's
    residual is 9.0 m/s against a full-run RMS of 1.0 m/s.
- **Inclined rest** (the P2.5 friction fixture, `mu = 0.6`, threshold
  30.96 degrees), with thresholds declared before the run (rest under 5 mm and
  1 cm/s over one second; slide at least half the analytic displacement):
  - At 25.96 degrees, both engines rest. Ludus moves 1.4e-6 m and Box3D 0.
  - At 35.96 degrees, both slide: 0.753 m and 0.785 m against an analytic
    lower bound of 0.498 m from rest.
  - A control run with Box3D's friction at 0.3 reports `parity=withheld
    unmatched=friction`.

**Batch CI decision.** Fetching and configuring took 10 s, building Box3D and
the comparison 28 s with eight jobs, and the run under a second, on top of an
installed SDK. The cost is small, but the comparison gates nothing beyond the
analytic checks the SDK consumers already run in every batch, and it would add
a third-party network fetch to each batch. It therefore does not run in batch
CI. Run it, and record its output in the pull request, when
`RIGID_SOLVER_REVISION` changes or a workload qualification (P5) needs
behavioral evidence.

## Precision and units

Units are meters, seconds, kilograms and radians; Y is up. Body COM positions,
velocities, orientations and the mass frame are stored and integrated in
`float64`, and published poses use `collision::RigidPose` with a `float32`
orientation. The [precision rule](physics-systems.md#units-precision-and-simulation-clock)
starts solver data in `float32`; this serial baseline keeps motion state in
`float64` so that substeps do not round through `float32`, and a narrower solver
representation is a measured later change. `MAX_LINEAR_SPEED_METERS_PER_SECOND`,
`MAX_ANGULAR_SPEED_RADIANS_PER_SECOND` and `MAX_COMMAND_COMPONENT` bound
admitted values; simulated speeds are not clamped.

## Evidence

`ludus_physics_rigid_tests` checks against analytic answers:

- Free fall matches the discrete semi-implicit Euler closed form to 1e-12 and
  the continuous answer within the method's first-order error.
- An off-center impulse on a 1 x 2 x 3 m box gives `dv = J / m` and
  `w = (r x J) / I` exactly.
- An asymmetric two-sphere compound has its COM at the composed position and
  rotates about it, with the body origin on the analytic circle.
- A box rotated 45 degrees maps angular momentum to the inverse of the rotated
  tensor, and the principal frame recovers the box's moments and axes.
- Hulls of a box, the unit corner tetrahedron and an octahedron match their
  closed forms; interior, duplicate and coplanar points change nothing.
- A fast asymmetric top spinning at 20 rad/s about its intermediate axis flips
  (the tennis racket effect), with relative drift over 10 s at 60 Hz and four
  substeps of 1.2e-12 in kinetic energy, 5.8e-13 in |L| and 2.0% in the
  direction of L, measured on macOS arm64.
- Kinematic targets take the shortest arc and land exactly; teleports reset
  interpolation.

The contact suite checks:

- **Pair rule:** static and kinematic bodies overlapping each other make no
  contacts and are never tested; a dynamic body contacts each of them; two
  dynamic bodies make one pair; colliders of one body, sensors, disabled
  colliders and rejected categories make none.
- **All-pairs oracle:** 72 seeded bodies of mixed motion types, one or two
  turned colliders each, with mixed filters, sensors and disabled colliders.
  The test applies the pair rule to every pair of colliders and asks contact
  generation directly; the world's exported contacts equal the oracle's, value
  for value, over three ticks with a third of the bodies teleported between
  them.
- **Resting patch:** a cube sunk one centimeter into a floor, as a box and as
  a triangle mesh, keeps its four corners with the floor normal and the
  analytic depth, and all four persist on the following ticks.
- **Mesh seams:** a capsule lying on a flat floor of one-meter cells slides
  diagonally for 240 ticks across cell edges and diagonals. Every normal stays
  the floor's normal, every depth stays one centimeter, and each tick has
  exactly its two ends. The same floor cooked with
  `InternalEdgePolicy::KeepAll` is the control: it reports sideways normals.
- **Capacity:** three cubes on a floor exceed two pairs, then ten points.
  `Step` names the table and the required count, and the tick, every pose and
  velocity, the pending impulse and the published contacts are unchanged,
  twice in a row. After one cube is removed the tick runs, the impulse applies
  once and the first cube's cached points are still matched.
- **Cache:** reuse on rest, and retirement by teleport of either body,
  separation and return, destruction with slot reuse, a material change,
  corners sliding off a floor's edge (`FeatureChanged` for those two, the
  other two persist) and a sphere passing another (`NormalChanged`).

The solver suite, `rigid_solver_tests.cpp`, checks:

- **Rest:** a cube dropped 10 cm onto a floor at 4 and 8 substeps rests within
  1 mm/s, its corners' summed normal impulse equals `m g T` within 0.1%, the
  net friction impulse is zero, and the cache holds a substep's share.
- **Incline:** with `mu = 0.5`, a 2 x 0.5 x 2 m block stays put 5 degrees
  below `atan(mu)`; 8 degrees above it accelerates at `g (sin - mu cos)`
  within 2% (measured 1.526 against 1.525 m/s^2), with every friction row on
  its bound and the tick's friction impulse equal to `mu` times the normal
  impulse; without friction it accelerates at `g sin` within 1%. Lowering the
  friction of a resting block clamps all four cached impulses and it slides.
- **Stack:** five cubes at 4 and 8 substeps move less than 0.1 mm per tick
  over the fifth second, stay within 1 mm of their column, and the floor
  carries the stack's weight within 1%.
- **Stress:** a cube 100 times heavier than the cube under it, and a column
  of twelve cubes, settle at 8 substeps, or at 4 substeps with 4 iterations.
  These 10 s measurements on macOS arm64 predate the coupled impact passes.

  | Case | Settings | Deepest contact | Top drift | Late top speed |
  | --- | --- | --- | --- | --- |
  | Mass ratio 100 | 4 substeps, 1 iteration (default) | 3.2 cm | 11.6 cm sideways | 0.28 m/s, still sliding |
  | Mass ratio 100 | 8 substeps, 1 iteration | 2.8 cm | 0.8 cm | below 1e-7 m/s |
  | Mass ratio 100 | 4 substeps, 4 iterations | 2.8 cm | 1.8 cm | below 1e-10 m/s |
  | Twelve cubes | 4 substeps, 1 iteration (default) | 6.2 mm | 4.7 cm | 7 cm/s, rocking |
  | Twelve cubes | 8 substeps, 1 iteration | 6.2 mm | 1.2 cm | 5 mm/s |
  | Twelve cubes | 4 substeps, 4 iterations | 6.1 mm | 0.4 cm | 2 mm/s |

  On Linux x86-64, only the two one-iteration column cases changed when
  coupled impact passes were added. The table compares the final tick at
  10 s before and after the change. Drift is the larger absolute horizontal
  coordinate of the top cube. Each run added 48 island passes over 600 ticks.
  All three mass-ratio runs and the four-iteration column were unchanged.

  | Twelve cubes | Deepest contact (mm) | Top drift (mm) | Top speed (mm/s) |
  | --- | --- | --- | --- |
  | 4 substeps, 1 iteration | 6.245 → 6.080 | 35.96 → 2.66 | 0.499 → 2.892 |
  | 8 substeps, 1 iteration | 6.180 → 6.146 | 10.71 → 6.51 | 1.003 → 0.544 |

  The column is 3.7 cm shorter than its rigid height: eleven soft interfaces
  each rest `L g / omega^2` deep.
- **Restitution:** a ball with `e = 0.5` dropped 2 m rebounds at half its
  impact speed, within a tick of gravity; one approaching below the threshold
  never bounces.
- **Materials and settings:** mixing, overrides in either order, capacity and
  every validation failure; the export reports the current mix with and
  without solving, including an override set between ticks; a stiffness above
  a quarter of the substep rate is clamped.
- **Capacity:** rows and then islands too small for two resting cubes report
  the table and count twice in a row with nothing changed, including the
  published impulses; after one cube is removed the tick runs once with its
  pending force.
- **Fault and replay:** a nonfinite cached impulse faults the world with
  `NonFiniteState`. Two runs of a scene with a stack, a sphere, a turned cube
  and repeated impulses produce identical tick hashes over 120 ticks, with and
  without the private trace, and identical contact identities and order.
- **Trace:** a sliding block and a separate two-cube stack form two islands in
  slot order; the block's friction rows are on their bound; a short buffer
  reports an incomplete trace.

The continuous suite, `rigid_continuous_tests.cpp`, checks:

- **Thin wall:** a 0.1 m ball at 80 m/s toward a 2 cm wall stops 5 to 6.25 mm
  before it at the analytic time, while the discrete control passes through;
  the following ticks never reach the wall's far side.
- **Repeated impacts:** a ball at 90 m/s between two walls 2 m apart, with
  restitution 1, stays between them for 120 ticks, stopped and turned back at
  every wall.
- **Initial overlap:** a ball sunk 1 cm into a box or mesh floor and sliding at
  30 m/s is a `Miss` with one initial overlap, not frozen.
- **Landing while turning:** a capsule that falls and tumbles onto a box or mesh
  floor at 15 spin and speed combinations is never stopped at the start of a
  tick, so no sweep holds it in the air.
- **Wall of a touched mesh:** a ball that slides along a mesh floor at 20, 60 and
  90 m/s stops at a wall of the same mesh.
- **Angular contact:** a capsule of half height 1 m spinning 1.2 rad per tick
  passes a post between two clear endpoint poses. The sweep stops it between
  the analytic times its axis comes within the hit threshold and within the
  target gap of the post, and an independent segment distance at the stop pose
  keeps the target gap. The discrete control turns the full 1.2 rad; a post
  just beyond the tip is a `Miss`.
- **Grazing the tip:** the tip passing within half the target gap stops (a hit
  after 9 passes), three target gaps clear is a `Miss` proven in 16 passes, and
  a budget of three passes stops conservatively in both.
- **Search boundary:** with the analytic contact exactly on a substep boundary,
  and a thousandth of the tick before and after it, the sweep reports the same
  post within its bracket; a budget of two passes stops before contact instead
  of missing, and a post beyond the tip clears.
- **Earliest obstacle:** of two posts, the earlier contact stops the sweep in
  either creation order, within its analytic bracket.
- **Budget:** budgets of one and two passes report `BudgetStop` at a fraction
  short of contact, with the body really there.
- **Mesh seams:** a box and a ball slide from one coplanar mesh onto the next
  without losing speed, and a wall beyond the seam still stops them.
- **Capability matrix and settings:** every unsupported mode, the capacity and
  its release, a kinematic wall skipped and counted, and settings validation.

### Analytic qualification fixtures

`tests/sdk_consumer/rigid_qualification.cpp` runs the P2.5 fixtures
headlessly through the installed SDK. Each one prints one evidence line,
`rigid-qualification <fixture> <settings> <measurements> result=pass`, and a
failed check names its declared tolerance and fails the consumer. Measurements
are from macOS arm64 unless marked otherwise.

| Fixture | Independent answer | Declared tolerance | Result |
| --- | --- | --- | --- |
| Support load of a resting stack (Baraff 1989) | Each interface of a frictionless 4000/2000/1000 kg stack carries the weight above it; lifting the top box clears its interface | 0.5% | Linux x86-64 loads within 2e-9 at 4 and 8 substeps, within 2.5e-8 after the lift and exactly zero above, 0.62 mm penetration |
| Cached curved contact (Baraff 1990) | A frictionless ball sliding at 2 m/s keeps its weight, speed and one persisting contact; teleported clear, it falls freely and returns without a cache | 0.5% load, 1e-9 m/s speed, exact free fall | Load 4e-16, speed and free fall exact, contact persisted 89 ticks, cache retired and not warm-started on return |
| Friction threshold (Baraff 1991) | `mu = sqrt(0.4 x 0.9) = 0.6`: sticks 4 degrees below `atan(mu)`, slides at `g (sin - mu cos)` 6 degrees above, `g sin` without friction | 2 mm drift, 2% sliding, 1% frictionless | Drift 12 um at most; sliding 1.195434 against 1.195431 m/s^2; frictionless exact; the same with the incline turned 37 degrees about gravity |
| Redundant supports (Baraff 1994) | A slab on four frictionless points: total force and moment balance, centered and off-center loads | 0.5% | Force 1e-10, moment 6e-6, every impulse compressive, in both creation orders and at 1 and 4 iterations |
| Bounce sequence (Mirtich and Canny 1995) | Free flight and rebound at `e = 0.5` | Rebound within `g T` of `e` times impact; no apex gain | Rebounds exactly `e` times the sampled impact; apexes 0.45 and 0.09-0.10 m against 0.5 and 0.125, because discrete collision lets the ball sink up to 8.5 cm on impact; a 0.6 m/s landing never bounces |
| Asymmetric spin | Torque-free invariants of a box spun about its intermediate axis | 1e-9 energy and \|L\|, 5% direction of L | 1.2e-12, 5.8e-13, 2.0%; the spin flips |
| Presentation replay | Interpolated reads at 144 and 30 Hz between ticks | Identical hashes | Identical over 120 ticks |
| Complementarity oracle (Enzenhoefer et al. 2019) | Dense statics of a slab on two frictionless line supports; a third, nearly dependent support | 1% per support; 0.5% totals | Supports within 0.3%; with the redundant support, totals 4e-10, moment 1e-5, complementary, residual 2e-7 N s |
| Stick-slip under changing load (Larionov et al. 2024) | Piecewise Coulomb: stick, slide when the load drops, slow to rest when it returns | 1 mm stick, 2% slide and stop, two ticks | 1.346686 against 1.346675 and -1.153368 against -1.153325 m/s^2; stops at tick 190 against 190.06; no onset delay |
| Simultaneous impacts (Zhou et al. 2025) | Momentum, symmetry and energy of two balls striking a resting one at once | Momentum 1e-9, no energy gain, 1% symmetry | Linux x86-64 elastic asymmetry below 3.1e-5 m/s. At 2 m/s and zero restitution, default asymmetry fell from 0.104596 to 0.001568 m/s in both creation orders, below the 0.02 m/s limit. At 8 substeps it was 0.001180 m/s and at 4 iterations 0.001568 m/s |
| Oblique frictional impact (Bender et al. 2012) | Kinetic energy computed from the mass frame and exported state | No gain beyond 1e-3 | Energy falls 91%, 91% and 78% in the centered, oblique and spinning cases; the centered frictionless rebound is exactly `e v`; an overlapping start gains 0.085 J from push-out |
| Yaw torque on two pads (Ding and Schroeder 2020) | Static yaw limit `mu W r` from the pad geometry | 1e-4 rad held, 1% moment, 1e-3 W net force | Held to 1e-5 rad at 80% of the limit with friction's moment exact; turns at 130%; the same yawed 23 degrees |
| Normal and friction coupling (Kaufman et al. 2008) | Two-pad statics of an off-center push, with friction's depth in the lever | 1% per pad; 1 mm hold | Loads within 0.002%, the friction force equals and opposes the push, the same yawed 23 degrees; frictionless and centered controls agree |
| Transient angular contact (Snyder et al. 1993) | A capsule spinning a fifth of a turn per tick past a post that both endpoint poses clear: first contact from the axis-to-center distance | Stop within the analytic bracket to 1e-9 of the tick; kept gap 0.1% | Conservative advancement (static route) hits at 0.38988 of the tick, inside 0.38899-0.39031, keeping 5.4 mm; the discrete control turns through the post; a post beyond the tip is a miss; a one-pass budget stops at 0.275; `AgainstMoving` is refused as unsupported |
| Contact on a search boundary (Chen et al. 2024) | The analytic contact placed on the boundary between the second and third substeps, and 1e-3 of the tick before and after it | Same hit, bracketed to 1e-9; never a miss | All three hit the post inside their brackets; a two-pass budget stops before contact rather than missing; a post 15 mm beyond the tip is a miss |

The command and world suites cover every applicable failure row, and
`ludus_physics_rigid_allocation_tests` covers allocation injection and the
zero-allocation tick, with contact detection, matching, solving, material
changes, the private trace, a continuous body's sweep and export inside it.

## Limits of this slice

Continuous collision against moving bodies, rolling or spinning friction,
anisotropic friction, surface velocity, per-body damping, shape replacement
and momentum-preserving mass changes remain outside this slice. The solver is serial. Tall stacks and
large mass ratios need more substeps or iterations than the defaults (see the
stress measurements). Contact candidates use poses widened by the contact
offset, not velocities; fast bodies opt in to continuous collision. A sweep
stops a body before the obstacle but leaves the rest of the tick's motion
unused. Checkpoints restore only into the world they were reserved for, in the
same build and process. The
first-order splitting of velocity and orientation updates bounds how well the
direction of angular momentum is kept; the scene above records it.

## Attribution

- Mass-frame clarity and parallel-axis composition follow Eric Lengyel's
  chapter 14 of *Game Engine Gems 1*, as recorded in the
  [Gems review](physics-systems-gems-review.md).
- The hull triangulation is the incremental algorithm of Mark de Berg, Otfried
  Cheong, Marc van Kreveld and Mark Overmars, *Computational Geometry:
  Algorithms and Applications*, third edition, Springer, 2008, chapter 11.
- Tetrahedron second moments: Fabio Tonon,
  [Explicit Exact Formulas for the 3-D Tetrahedron Inertia Tensor in Terms of its Vertex Coordinates](https://doi.org/10.3844/jmssp.2005.8.11),
  *Journal of Mathematics and Statistics* 1(1), 2005, pages 8-11.
- Feature-keyed persistent contacts: Ádám Moravánszky and Pierre Terdiman,
  *Fast Contact Reduction for Dynamics Simulation*, *Game Programming Gems 4*,
  Charles River Media, 2004, section 3.5, pages 253-263, as recorded in the
  [Gems review](physics-systems-gems-review.md#fast-contact-reduction-for-dynamics-simulation).
  Ludus compares full identities instead of a feature hash.
- Coherence only while the contact geometry persists: David Baraff,
  [Curved Surfaces and Coherence for Non-Penetrating Rigid Body Simulation](https://www.cs.cmu.edu/~baraff/papers/sig90.pdf),
  *Computer Graphics* (SIGGRAPH '90) 24(4), 1990, pages 19-28.
- The Soft Step solver structure and soft-constraint coefficients: Erin Catto,
  [Solver2D](https://box2d.org/posts/2024/02/solver2d/), 2024, and
  [Soft Constraints](https://box2d.org/files/ErinCatto_SoftConstraints_GDC2011.pdf),
  Game Developers Conference 2011. Ludus adopts the structure and conversion,
  not the code or tuning, and adds two friction rows on the Coulomb disk,
  velocity-aligned friction, rigid rows within an allowed penetration and
  push-only restitution.
- Conservative advancement: Brian Mirtich, *Impulse-based Dynamic Simulation
  of Rigid Body Systems*, PhD thesis, University of California, Berkeley, 1996,
  chapter 2. Ludus advances along the integrator's own substep motion with a
  bound of `|v| + |w| R` and stops at the last time proven clear when the pass
  budget runs out.
- Contact found over a time interval rather than at samples: John M. Snyder,
  Adam R. Woodbury, Kurt Fleischer, Bena Currin and Alan H. Barr,
  [Interval Methods for Multi-Point Collisions Between Time-Dependent Curved Surfaces](https://www.microsoft.com/en-us/research/wp-content/uploads/2017/01/p321-snyder.pdf),
  SIGGRAPH '93, pages 321-334; first contact checked against interval
  boundaries: Xuwen Chen et al.,
  [A Time-Dependent Inclusion-Based Method for Continuous Collision Detection between Parametric Surfaces](https://xw-c.github.io/publications/siga24TDIF.pdf),
  SIGGRAPH Asia 2024. Both inform the installed-SDK angular fixtures.
- Earliest contact across all candidates along the in-between motion: Stéphane
  Redon, Abderrahmane Kheddar and Sabine Coquillart,
  [Fast Continuous Collision Detection between Rigid Bodies](https://doi.org/10.1111/1467-8659.t01-1-00587),
  *Computer Graphics Forum* (Eurographics 2002) 21(3), sections 3-5.
- The friction basis of a normal: Tom Duff, James Burgess, Per Christensen,
  Christophe Hery, Andrew Kensler, Max Liani and Ryusuke Villemin,
  [Building an Orthonormal Basis, Revisited](https://jcgt.org/published/0006/01/01/),
  *Journal of Computer Graphics Techniques* 6(1), 2017.
- The comparison engine: Erin Catto and the Box3D contributors,
  [Box3D](https://github.com/erincatto/box3d), MIT license. The drop report's
  overview with paired detail follows Ben Shneiderman,
  [The Eyes Have It](https://www.cs.umd.edu/~ben/papers/Shneiderman1996eyes.pdf),
  IEEE Symposium on Visual Languages, 1996, and the windowed residuals of
  Louis et al.,
  [Visual Exploration and Analysis of Simulation and Testing Data in Motor Engineering](https://demo.pro2future.at/img/veedaz.pdf),
  figures 5-8. The incline comparison's declared intended use follows Robert
  G. Sargent,
  [Verification and Validation of Simulation Models](https://ics-websites.science.uu.nl/docs/vakken/msosi/VerificationValidationSargent.pdf),
  sections 1-2.
- Simplifying a failing input under a repeatable check: Andreas Zeller and
  Ralf Hildebrandt,
  [Simplifying and Isolating Failure-Inducing Input](https://www.cs.purdue.edu/homes/xyzhang/fall07/Papers/delta-debugging.pdf),
  *IEEE Transactions on Software Engineering* 28(2), 2002, pages 183-200.
  Ludus reduces a command suffix replayed from one checkpoint.
- Keeping known prerequisites during reduction: Kyu Hyung Lee, Yunhui Zheng,
  Nick Sumner and Xiangyu Zhang,
  [Toward Generating Reducible Replay Logs](https://kyuhlee.github.io/publications/pldi11.pdf),
  PLDI 2011, pages 246-257, sections 6-7.
- Checkpoint spacing against reconstruction time: Robert H. B. Netzer and
  Mark H. Weaver, *Optimal Tracing and Incremental Reexecution for Debugging
  Long-Running Programs*, PLDI 1994, pages 313-325, section 3; and recent-dense
  retention: Bob Boothe, *Efficient Algorithms for Bidirectional Debugging*,
  PLDI 2000, pages 299-310, section 5.1.
- Generated stateful command sequences: Casey Klein, Matthew Flatt and Robert
  Bruce Findler,
  [Random Testing for Higher-Order, Stateful Programs](https://users.cs.northwestern.edu/~robby/publications/papers/oopsla2010-kff.pdf),
  OOPSLA 2010, sections 1-2.
- The two capacity failure contracts as routine contracts: George Fairbanks,
  [Better Code Reviews With Design by Contract](https://www.georgefairbanks.com/ieee-software-v36-n6-nov-2019-better-code-reviews-with-design-by-contract),
  *IEEE Software* 36(6), 2019; Bertrand Meyer, *Applying Design by Contract*,
  *IEEE Computer* 25(10), 1992.
- The implicit gyroscopic Newton solve: Erin Catto,
  [Numerical Methods](https://box2d.org/files/ErinCatto_NumericalMethods_GDC2015.pdf),
  Game Developers Conference 2015.
