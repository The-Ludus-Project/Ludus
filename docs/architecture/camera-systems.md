# Camera systems architecture

Status: Proposed design, originally recorded on October 5, 2026 against
repository HEAD `144a708`, and reconciled with `216083e` on October 6, 2026.
C0, C1 and C2 have initial runtime implementations, described under
[C0 runtime and usage](#c0-runtime-and-usage),
[C1 runtime and usage](#c1-runtime-and-usage) and
[C2 runtime and usage](#c2-runtime-and-usage). C4 implements the prepared rail
and cinematic track adapter. C3 adds [composition and presentation effects](#c3-runtime-and-usage).
C2 also includes optional [target-visibility scoring](#target-visibility-and-scored-recovery).
C5 remains proposed, including camera effects and renderer temporal history.
C6 adds the [physical camera model](#physical-camera-model). C7 to C9 propose the
remaining [camera authoring tiers](#camera-authoring-tiers): camera support gear,
a cinematography grammar of shot resources and context-aware direction.
The [World Demo](../examples/world-demo.md) drives one `CameraDirector` in
[presentation](frame-update.md#presentation-and-rendering) after interpolating the
player and before extracting the render view. It passes the tick driver's
bounded `FrameSample.Elapsed` in seconds once per callback. The native first-person
player advances its control view after input and before walking motion.

Build a small camera system around one owner per output view, immutable rig
definitions, explicit mutable state, and a fixed sequence of ordinary functions.
The game chooses shots and supplies target snapshots; the camera evaluates a
pose and lens; the renderer constructs backend-independent render views and owns
their temporal history. This supports 2D and 3D without making a camera editor,
general behavior graph, physics engine, or ECS framework prerequisites.

Read [ownership and dependencies](#ownership-and-dependencies) for the module
boundaries, [the evaluation pipeline](#the-evaluation-pipeline) for frame behavior,
and [implementation phases and acceptance](#implementation-phases-and-acceptance)
for delivery scope. The [reference review](camera-systems-gems-review.md) explains
the source-driven revisions.

## Initial decisions before the Gems review

This baseline was recorded before searching `references/game-dev-gems-toc.md`
or reading its camera chapters. The final contracts below incorporate the
[article review](camera-systems-gems-review.md); historical code is not treated
as a modern engine API.

| Initial decision | Reason |
| --- | --- |
| One `CameraDirector` per logical output view | Explicit control ownership for players, editor viewports, spectators, and split screen |
| Immutable `CameraRigDefinition`, mutable `CameraRigState`, output `CameraSample` | Separate authoring, history, and consumed values; permit transactional edits and capture |
| Game-owned selection policy, reusable evaluation functions | Keep gameplay priorities, input mapping, and entity lookup above camera mathematics |
| Fixed stages for placement, framing, damping, transition, constraints, effects, and publication | Small readable implementation with stable debug checkpoints |
| Two rig endpoints during a blend; capture the current nominal sample when interrupted | Bounded transition work and pose continuity without recursive blend trees |
| Follow, orbit, fixed, orthographic and rail recipes built from shared stages | Genre coverage without a subclass for every shot |
| Explicit simulation aim distinct from presentation framing | Camera shake, smoothing and rendering cadence must not silently alter shooting or movement |
| Frame presentation against the same interpolated targets used for drawing | Avoid jitter from mixing fixed-tick targets with variable-frame camera history |
| Exponential damping and optional analytic critical springs | Named time parameters and bounded arithmetic; avoid unstable Euler integration |
| Collision after transitions with immediate inward correction and damped safe recovery | Blends and smoothing must not move a valid endpoint through geometry |
| Bounded query adapter supplied by the game | Camera does not need to own or depend on a particular physics world |
| Effects isolated from nominal camera state | Prevent shake from accumulating into follow, damping, or transition history |
| Pose in float64 world coordinates, orientation and lens in checked float32 | Match FoundationMath origin-relative conversion and finite-value contracts |
| Reverse-Z projection and renderer-owned unjittered and jittered matrices | Respect existing math conventions and isolate temporal anti-aliasing from gameplay |
| Reserved storage, owner-thread updates, explicit status and graceful fallback | Comply with no-exception rules; optimize the common small number of cameras |
| Optional bounded capture of every stage and query result | Make selection, lag, collision and invalid histories explainable in a debugger |

## Repository constraints

- Follow [AGENTS.md](../../AGENTS.md),
  [the steering rules](../../.kiro/steering/coding-standards.md), and
  [ADR 0003](../decisions/0003-standard-library-usage-policy.md): no engine
  exceptions, explicit statuses, `noexcept`, Ludus type aliases and narrow public
  headers. Numeric transcendental helpers belong in FoundationMath implementation
  files, where `<cmath>` is permitted.
- Document new public declarations with Doxygen contracts beside the declarations.
  Carry concise thanks and verified reference comments into the affected
  implementation files, identifying the author, exact work, section/pages, adopted
  idea and significant departures. The [reference review](camera-systems-gems-review.md)
  supplies the consulted sources; it supplements those comments.
- [FoundationMath](../modules/foundation/math.md) fixes right-handed
  coordinates, +Y up, camera forward -Z, column vectors, radians, reverse-Z
  `[0, 1]` depth and top-left physical framebuffer pixels.
- [Frame updates](frame-update.md) already separate fixed gameplay ticks from
  interpolated presentation. Camera code must not write presentation values back
  into the world.
- [world_demo](../examples/world-demo.md) already extracts an authored 2D
  camera center, full vertical extent and minimum visible width into a value
  frame. Preserve that behavior as the first integration consumer.
- [GameplayWorld](../modules/gameplay/world.md) supplies checked entity
  identity and typed pools. Target lookup and shot requests stay in the game;
  camera evaluators receive borrowed values for the duration of one call.
- The [current RHI](../modules/graphics/rhi.md) provides a bounded
  rendering slice. General scene rendering, depth attachments, temporal history
  and the broader [RHI and GDI proposal](rhi-gdi.md) are separate work.
- [Curves and surfaces](curves-surfaces.md) has implemented Math kernels but
  defers prepared paths and transported frames. [Addressed randomness](randomness.md)
  is available in FoundationMath. Prepared geometry and the memory/resource
  proposals remain optional; camera baseline implementation uses current
  containers and math.

## Ownership and dependencies

The reusable target is `Ludus::GameplayCamera` under
`modules/gameplay/camera/`. It depends on FoundationBase, FoundationMath and,
since the C1 director reserves its override slots, FoundationContainers.
The planned subsystem owns camera evaluation, rig state, bounded transitions,
constraints and cosmetic impulses. It does not import GameplayWorld, Input,
Platform, RHI, Audio, an editor, or a physics backend. Games adapt those services
into input values and a small query interface. The separate
`Ludus::GameplayCameraPhysics` target adapts a PhysicsCollision read view to that
interface; it is the only module that links both.

The game session owns a director for each logical output, the shot requests,
entity bindings, and the camera clock policy. The renderer owns viewport layout,
projection construction, visibility, GPU data, effects requiring scene textures,
and history images. Camera target components, if useful, are ordinary plain
state in game-owned pools. Cameras need not be entities or inherit an entity
base class. A director's lifetime can exceed that of the player it follows.

```mermaid
flowchart LR
    World[Completed world state] --> Snapshot[Presentation target snapshot]
    Input[Game control and shot requests] --> Director[Per output CameraDirector]
    Definitions[Validated rig definitions] --> Director
    Snapshot --> Director
    Director --> Rigs[Placement framing and damping]
    Rigs --> Blend[Transition]
    Queries[Read only scene query adapter] --> Safety[Constraints and visibility]
    Blend --> Safety
    Safety --> Effects[Cosmetic effects and final safety]
    Effects --> Sample[CameraSample value]
    Sample --> Renderer[RenderView construction]
    Renderer --> Frame[RenderFrame and RHI]
```

One owner thread advances each director. Initial integration runs on the current
main thread. A later job may evaluate a disjoint director against immutable
snapshots, then publish its result; no job may retain a component pointer or call
the current RHI. Keep the serial implementation as the reference path.

Use `RenderView` as the renderer's unit of view extraction. Gameplay samples,
shadow cameras, cubemap faces, reflections and future portal views can all feed
that unit. Only gameplay or editor outputs require a director. Light and reflection
views never enter shot selection, follow damping or camera shake. Derived views
carry their own clip/culling configuration and explicit parent/dependency identity.
Graph dependencies determine execution order when the proposed GDI is implemented.

Keep the initial implementation small: one public value/status header, one
director/evaluation header, and implementation files for directing, rig evaluation
and constraints. Effects and rails get separate files when implemented. Private
state/query helpers stay in `src/internal/`; the game's binding adapter and the
renderer view adapter stay with those consumers. No public header instantiates
an engine-wide catalog of recipe templates.

## The data model

These names describe intended contracts, not already installed APIs. Start with
plain inspectable records and non-template functions. Add opaque implementation
storage only where private owning buffers require it.

| Record | Contents and ownership |
| --- | --- |
| `CameraRigDefinition` | Immutable recipe and typed placement, framing, damping, lens, collision and effect parameters; stable authored identity and revision |
| `CameraTargetSample` | Position, unit orientation, bounded velocity, framing radius, explicit up direction, stable binding identity and discontinuity revision; resolved by the game |
| `CameraUpdateContext` | Output identity, tick pair and render alpha, presentation sequence, clock delta, viewport aspect, normalized controls and borrowed target samples |
| `CameraRigState` | Follow position/velocity, orbit coordinates, quaternion history and activation state; one instance per evaluated rig and output |
| `CameraDirectorState` | Current selection, at most two live endpoints, blend progress, safe base pose, constraint recovery, impulse slots and reset revisions |
| `CameraSample` | Final rigid pose, validated lens, output identity, frame/tick metadata, discontinuity revision and quality flags; no callbacks or borrowed storage |
| `RenderView` | Renderer-owned relative origin, matrices, frustum, actual viewport, GPU packing, history identity and scene packets |

Represent world position with `Vector3d`/`float64`; orientation with a checked
unit `Quaternion`; lens and bounded local offsets with `float32`. A camera is a
rigid pose without scale or shear. Attached cameras use the game-resolved rigid
socket pose; reject an invalid scaled/sheared attachment or require the adapter
to supply an explicitly orthonormalized result. Do not silently extract a rotation
from arbitrary affine data. A 2D camera uses the same pose/lens vocabulary with
an orthographic recipe and explicit plane policy.

Keep desired, damped, blended, constrained base, and final effected samples
distinct. Store the minimum state required by their owners. A collision correction
updates constraint recovery, not the rig's desired follow/orbit history. Shake
never feeds damping or future transition endpoints. These distinctions avoid
obstacle sticking and accumulating cosmetic drift.

Projection is tagged `PerspectiveFinite`, `PerspectiveInfinite` or
`OrthographicFinite`. Perspective stores total vertical FOV in radians;
orthographic stores full visible vertical span in world units. The evaluated
aspect comes from the positive drawable viewport extent, after letterboxing and
split-screen layout. Near/far policy is explicit, with an infinite mode rather
than an infinity sentinel. Focus distance is optional metadata for a future
renderer effect; it is not the orbit radius or collision radius. The
[physical camera model](#physical-camera-model) defines it with the other
optical values.

No entity handle, surface pointer, native physics object or GPU handle enters
`CameraSample`. The game validates full world/slot/generation identities while
resolving bindings and maps them to stable camera binding keys. Never cache a
pointer into a component pool across structural mutation. Shared definitions
remain retained until all evaluators finish; captures copy required values and
record content revisions.

## Shot selection and control ownership

The game translates gameplay into `SetBaseRig`, `AcquireOverride`,
`ReleaseOverride`, `RequestCut`, and `AddImpulse` operations. These are a small
bounded control surface, not a global event bus. An override token includes the
director owner, slot and generation. Releasing a stale or foreign token returns
an error. World replacement and request-owner destruction revoke related tokens.
Generation exhaustion retires a slot; identities never wrap silently.

Selection scans the reserved request records in stable order. Explicit overrides
win over the base; priority wins among eligible overrides; retain the incumbent
for equal priority, then use acquisition sequence for a new tie. A request must
name an allowed transition and a valid definition/binding. Repeated requests for
the same resolved selection do not restart its blend. A cancelled cutscene
releases its token and reveals the still-current base mode, such as aiming.

Game-owned camera zones and optional shot-quality selectors add enter/exit
hysteresis and minimum dwell time. They must not defer explicit player control,
an emergency valid fallback, or a required cut. Automatic selection must improve
by a named score margin before replacing the incumbent. Initially use authored
requests; implement score-based automatic selection only for a demonstrated game
need. Scan a few records before building an index or evaluating every inactive rig.

Keep gameplay policy outside the director: lock-on eligibility, dialogue staging,
vehicle possession, side switching and camera zones belong to the game. A zone
adapter publishes a resolved parameter overlay at the frame boundary; the camera
does not search entities for volumes. Apply documented channel ownership so two
zones cannot silently fight over a lens or aim target.

## Simulation aim and presentation timing

`ControlView` is game-owned authoritative aim/heading state. Fixed ticks consume
normalized control input and produce movement, aiming and firing from that state.
The presentation camera derives its desired orientation from it, then applies
framing, lag, collision and cosmetic motion. Default movement uses the control
yaw projected onto the game's explicit movement plane. A near-vertical view uses
the retained valid heading; normalizing a zero projected direction is an error.

Perspective camera-based targeting uses the lens and heading defined by the
game's control contract. An over-shoulder weapon may trace from that control view
to acquire an aim point and then trace from the muzzle to that point, respecting
near cover. Both traces run in the authoritative tick, with their own filters.
Rendering cannot decide the hit. Games wanting recoil or automatic camera
rotation to affect aim apply those changes to `ControlView` explicitly in ticks.

Mouse deltas are displacement, not speed: apply sensitivity once without
multiplying by frame duration. Stick input is angular speed and is integrated
with its declared tick/presentation duration. UI consumption, cancellation, focus
loss and pause use the existing input bridge. Catch-up ticks must not replay one
mouse displacement. A latency-oriented visual look preview is optional and must
reconcile the accepted control delta without consuming it twice; it does not
change authoritative shots.

Each presentation callback first completes ticks, then extracts the target
poses using the same previous/current values and alpha as scene draws. Evaluate
the camera once against those targets and publish it into `RenderFrame`. Do not
interpolate an already interpolated target again or add a second tick of delay
by interpolating a frame-updated camera as though it were simulation state.

Presentation damping uses finite, nonnegative, bounded seconds. Game-follow time
may use scaled game time; debug fly cameras use unscaled presentation time;
cutscene time comes from the sequence. Select the policy explicitly. Pause
freezes gameplay follow, effects and blends while allowing debug motion; pause
entry reconciles the target sample to the exact inspected tick. A zero delta
advances no history or impulses. It may still solve constraints and rebuild
projection for changed targets, edits or drawable extent.

Browser suspension clears clock debt. Resume re-primes time-sensitive history
without advancing through hidden seconds. A long hitch clamps camera elapsed
time to the selected profile's bound and reports discarded time. Analytic damping
does not justify a giant collision movement or a multi-second cosmetic leap.
Inactive outputs freeze; reactivation primes them or explicitly restores a
retained state, never silently integrates all time spent inactive.

## The evaluation pipeline

Use ordinary named calls in one implementation, with trace checkpoints between
them. A recipe picks a small operation for each stage; it cannot reorder hard
constraints or install arbitrary per-frame callbacks. Resolve and validate all
required inputs before publishing a new frame value.

| Order | Stage | Contract |
| --- | --- | --- |
| 1 | Resolve control and inputs | Apply boundary changes, select the shot, validate binding/definition revisions and prime resets |
| 2 | Evaluate placement | Compute a desired pivot and eye from fixed, follow, orbit, socket, free-flight or prepared rail parameters |
| 3 | Evaluate framing | Compute a desired orientation/lens from aim, target bounds, viewport and authored composition |
| 4 | Advance damping | Advance each active endpoint's nominal histories using the declared clock |
| 5 | Resolve transition and prepare effects | Produce one nominal pose/lens; sample bounded effect offsets and final lens for guard sizing |
| 6 | Solve constraints | Bound/constrain position and prevent penetration; optional visibility policy evaluates bounded candidates |
| 7 | Recompose aim | Recompute orientation once at the corrected eye; no unconstrained position change or iterative feedback loop |
| 8 | Compose effects | Apply prepared bob, recoil presentation and shake to the safe base |
| 9 | Validate final safety | Check positional effects and final lens guard, reduce effects if necessary, validate all numeric fields |
| 10 | Publish sample | Commit a complete result and trace; renderer constructs its view separately |

No smoothing stage runs after the final safety solve: a smooth lerp between two
safe positions can cross a wall. Framing's lens adjustment and the prepared effect
lens happen before the constraint probe is sized. Effect offsets are sampled from
absolute age once, with comfort scales applied before sizing; composition happens
after the base solve. Final re-aim changes orientation only; the eye-centered
spherical guard described below covers every near-plane orientation. Later
oriented probes must instead be revalidated after re-aim.

One endpoint may compute an undamped desired shot for initialization or debug
display, but advances its mutable state at most once per update sequence. Calling
evaluation again for another consumer must reuse the published value. Preview
and hypothetical candidate evaluations use independent temporary state. This
prevents split screen, captures, or debugging from inadvertently doubling time.

## Rig recipes and composition

Build only recipes with actual consumers. The reusable pieces are placement,
framing and constraints; the user edits a short typed definition rather than a
large inheritance tree.

| Recipe | Placement and framing |
| --- | --- |
| Fixed | Authored rigid pose and lens; optional target aiming |
| Orthographic follow | Target plus planar offset, dead zone, look-ahead and optional 2D bounds |
| Orbit or third person | Pivot/socket offset, independent control yaw/pitch, shoulder offset and desired arm length |
| First person | Rigid eye/socket plus control orientation; default zero look lag and restrained cosmetic effects |
| Free flight | Explicit local movement and look control; useful for debug/editor/spectator views |
| Rail | Prepared path plus explicit time or distance, separate orientation/look-at and lens tracks |
| Target group | Bounded target list and extents; optional dolly/zoom under distance/FOV limits |

Third-person placement separates target pivot, shoulder offset, desired arm
length and lens. Choose a rigid up frame; unrestricted space flight uses unit
quaternion orientation, while world-up orbit uses unwrapped yaw and bounded
pitch. Auto-recentering runs only after the configured inactivity delay and is
disabled during explicit orbit/aim control. Wrapped angular differences use a
named shortest-arc rule with deterministic behavior at exactly half a turn.

Framing parameters are normalized viewport coordinates, with a top-left origin
and positive Y down, matching framebuffer mapping. Authors choose composition
point, dead zone, soft zone, maximum follow lag, target radius and look-ahead
seconds. Dead zones prevent needless response; soft zones progressively increase
correction; hard screen limits may bypass nominal damping. Any hard screen
promise can be infeasible under physical collision, so final quality reports
which target/limit was lost. Physical safety takes precedence.

For symmetric perspective, validate a conservative group fit in the trial camera
basis. With relative target center `(x, y, z)` and enclosing radius `r`, require
`d >= z + r + (abs(y) + r) / tan(verticalFov / 2)` and
`d >= z + r + (abs(x) + r) / tan(horizontalFov / 2)` for a centered group; include safe
margins, the near plane, and off-center composition allowances. This conservative
box bound works because forward is -Z and the eye is at local +Z distance `d`.
Re-evaluate bounds if the basis changes. Orthographic fit solves the required
vertical span from both axes and aspect. Honor dolly/FOV limits and return
`FramingLimited` if the group cannot fit. A zero-radius single target is valid.

The group fit keeps no history. Each `CameraFramingTarget` has a `Priority` and a
`Weight` in [0, 1], and the view follows these rules:

1. **Fit the group.** Place the weighted mean of the centers at the composition
   point. Retreat by the least distance that fits every target, then widen the
   lens by the least amount, each within its authored limit.
2. **Frame by priority.** If the group still does not fit, move the eye across
   the image by the least distance that brings each priority above zero inside
   the safe rectangle, lowest first and highest last. A target of the highest
   priority that fits alone within the limits therefore stays in frame until
   collision moves the eye.
   Priority zero, the default, only asks for the composition point.
3. **Ease targets.** The game eases the weight. Between zero and one the framed
   sphere moves from the highest-priority target to the target itself, its share
   of the mean grows, and its priority takes hold gradually. Zero equals leaving
   the target out.
4. **Hold depths in front of the eye.** A target that passes the near plane counts
   as if it touched it, so its direction on the screen does not invert.

Every requirement is linear in the retreat and in the lens factor, so the fit
solves each one directly and takes the largest. The result is a continuous
function of the targets, weights and limits. This is why it needs no history: two
equal inputs give equal views at any frame rate, and the view cannot alternate
between two solutions. Changing a priority is not eased, so change it at a cut
or at weight zero. One case is conservative: when a target is much nearer than
the group center, the lens may stop slightly short of an angle that would fit.

Look-ahead uses a supplied or explicitly filtered velocity with displacement
and time limits. Reset it on teleports and target identity changes. Disable or
reduce it for noisy animation sockets; do not estimate it by dividing a position
delta by a zero or clamped-away time interval. Unsupported targets fail binding
resolution rather than being replaced by the world origin.

2D recipes declare their world plane and orientation policy, such as XY for a
side view or XZ for a top view. They use planar placement, orthographic framing
and footprint confinement; 3D boom sweeps and visibility search run only when
the selected recipe requests them. Shared directing, timing, transitions, effects,
tracing and renderer publication apply to both dimensionalities.

For 2D rectangular confinement, reduce the world bounds by half the rotated
viewport footprint before clamping the center. A viewport larger than the
region requires an authored zoom-in/letterbox/center policy and a quality flag.
Arbitrary polygon confinement is a later cook/query service, not a per-frame
point-in-polygon clamp that ignores the camera footprint. Pixel snapping, when
requested for pixel art, is a final renderer mapping using actual drawable
pixels and zoom; it must not quantize nominal follow history. `TryPlaceSprite` in
the [sprite adapter](renderer-systems.md#atlas-backed-sprites) is that mapping: it
rounds the projected pivot and leaves the camera and actor positions fractional.

## Damping and continuity

Provide two small checked numerical kernels in FoundationMath when camera work
needs them. Exponential damping uses a half-life `h` in seconds and interpolation
weight `a = 1 - exp(-ln(2) * dt / h)`. Evaluate small weights through an accurate
`expm1` path. `h = 0` means explicit snap; `dt = 0` means no advancement; negative
or nonfinite inputs fail. Position uses vector interpolation; orientation uses
`SlerpShortest` with that weight and unit-input validation. Do not smooth Euler
components for unrestricted orientation.

For critical position/arm-length smoothing, preserve velocity and use the analytic
constant-target step. With displacement `e = x - target`, angular frequency
`omega > 0`, `c = v + omega * e`, and `b = exp(-omega * dt)`:

<!-- Thanks to Thomas Lowe, "Critically Damped Ease-In/Ease-Out Smoothing",
Game Programming Gems 4, section 1.10, printed pages 95-101, for the analytic
position/velocity step and response-time convention; and Ryan Juckett,
"Damped Springs", https://www.ryanjuckett.com/damped-springs/, for the analytic
cross-check. Ludus uses accurate exponentials, checked ranges and explicit snap
semantics rather than Lowe's historical rational approximation. Reading details:
camera-systems-gems-review.md#critically-damped-ease-in-ease-out-smoothing. -->

```text
eNext = (e + c * dt) * b
vNext = (v - omega * c * dt) * b
xNext = target + eNext
```

Author `SmoothTimeSeconds > 0`, converting to `omega = 2 / SmoothTimeSeconds`;
this parameter is a response/lag convention, not a deadline at which the target
is reached. A zero smooth time snaps and clears velocity. Cache step coefficients
within an update for channels sharing frequency and delta. Validate magnitudes
so products remain finite. Start with accurate exponentials; historical
polynomial/rational approximations require modern accuracy and performance data.

These are exact steps for a held target in real arithmetic. Changing target
sampling, hard clamps, speed limits and finite precision break exact subdivision
equivalence. Compare the same continuous target trajectory at different rates
within documented tolerances. Critical damping removes oscillatory modes but
does not prevent every crossing of the target with arbitrary initial velocity.
Never advertise a universal no-overshoot or bit-exact replay guarantee.

Keep damping on a few intentional channels. Default orbit look has zero or very
small lag; follow translation/arm recovery may be slower. Stacking target
filtering, follow springs, aim damping, transition damping and final smoothing
creates avoidable latency. Trace each contribution and set maximum lag/response
limits per game. Speed/acceleration caps are explicit nonlinear policies, and
hard safety can bypass them.

A critical spring that steps toward a sampled moving target trails it. At a
constant target velocity `v`, the steady lag is `v * SmoothTimeSeconds`. Some
games want this lag; when a follow must stay on its framing point, feed the
target's supplied velocity forward under the look-ahead rules above. Do not
shorten the smooth time for this, because that also makes arrival and target
changes sharper. An acceleration cap bounds the response to a sudden target
change, but a camera that tracks exactly must then overshoot a target that
stops abruptly. Shape the inputs first, for example by rate-limiting player
control or filtering the target separately, before adding stop-detection
logic to the follow.

<!-- Thanks to John Giors, "The Full Spectrum Warrior Camera System", GDC 2004,
sections 4.2-4.7, pages 3-5, for separating target points from smoothing,
deriving moving-target lag, compensating it with the target velocity, and
shaping inputs instead of the controller to avoid overshoot. Ludus keeps its
analytic critical spring rather than the paper's acceleration-limited
proportional controller. rig_tests.cpp "Moving-target damping keeps bounded lag
at every rate" checks the lag relation. -->

## Transitions and cuts

A normal blend updates outgoing and incoming rigs, then blends their samples.
Use a normalized elapsed time and a named monotonic easing curve. Linear position
plus shortest-path quaternion interpolation is the baseline. Between two level
views that differ in heading and pitch, that arc rolls the horizon mid-blend, so
world-up rigs select the keep-horizon orientation policy: heading about world up
by its shortest turn, with pitch and roll interpolated separately. A target-centered
orbit blend is an optional named policy for a shared valid pivot; it interpolates
radius and orientation around that pivot, handles near-zero radii explicitly,
and still passes through the final collision solver.

Blend compatible lens magnification in log projection scale, where perspective
scale is `cot(verticalFov / 2)` and orthographic scale is inverse vertical span.
Validate the reconstructed lens. Clip profiles remain fixed within a blend;
changing finite/infinite depth policy, projection kind or clip profile requires
an explicit cut or separately implemented image transition. Never interpolate
projection matrices. A dissolve renders two views and composites them under
renderer-owned lifetimes and budgets; it is a different feature from a pose blend.

If selection changes during a blend, capture the currently published **constrained
base pose and lens before effects**, replace the outgoing endpoint with that
frozen sample, and blend toward the newly primed incoming rig. At most two live
rigs are evaluated; recursive nested blend trees are unnecessary. Seeding a
compatible incoming follow state from the current base can prevent activation
jumps. A dormant state is re-primed against current targets before activation.

This gives pose continuity at interruption when new hard constraints permit it.
It does not guarantee velocity continuity or a globally collision-free orbit.
If cinematic quality requires matching velocity/acceleration, add an explicit
bounded trajectory transition with derivatives and final safety checks. Do not
complicate every gameplay blend to promise C2 continuity.

A cut primes all relevant histories at the destination, clears previous-frame
camera motion and increments a discontinuity revision. Definition edits, target
rebinding, teleports and restored replay state use named reset policies:

| Change | Required behavior |
| --- | --- |
| Target teleport | Either preserve a declared relative offset or snap to the new target; reset velocity/look-ahead and request renderer history rejection |
| Target destroyed or world replaced | Invalidate binding immediately and select a validated game fallback; revoke owned overrides and stale query state |
| Compatible parameter edit | Publish at a boundary; keep compatible state and apply a declared blend or immediate edit policy |
| Recipe/projection/space change | Prime new state and mark a discontinuity; never reinterpret old state bytes |
| Origin-relative render change | Preserve float64 world camera history; renderer reconciles coordinates or rejects its own history |
| Camera capacity/identity exhaustion | Return explicit failure without changing the accepted selection |

Editing a live value requires validation before publication. Invalid edits preserve
the previous definition and identify the field/constraint to the author. Persistent
text uses stable authored names/IDs, explicit unit-bearing fields, schema version
and optional extensions; it never stores runtime tokens or mutable smoothing
state. Do not require the proposed reflection/serialization system just to load
a small rig file.

## Physical collision and target visibility

The query adapter offers checked overlap and sphere-sweep operations plus optional
visibility segments. Inputs carry an immutable scene revision, coordinate origin,
filter, shape, and movement segment. Results distinguish `Clear`, `Hit`,
`StartedOverlapping`, `Unavailable` and invalid input. Hits report earliest safe
fraction, normal and stable blocker identity. An incomplete/truncated query is
not a clear result. Bound returned hits, query work and iteration count in both
the camera and adapter; the physics backend may need its own resource policy.

Camera filters exclude explicitly identified followed bodies and selected
nonblocking materials. Do not assume all objects sharing the player's tag should
be ignored. Prefer the game's existing spatial acceleration structure and cooked
collision data. Dedicated simplified camera blockers are an optional content
layer with revision/coverage validation; their maintenance is a level-design
decision. Avoid using a single arbitrary ray/triangle normal to infer global
inside/outside state for an open or nonmanifold scene.

Protect the near plane, not just the eye point. For symmetric perspective with
near distance `n`, aspect `A` and half-height `hy = n * tan(verticalFov / 2)`, an
eye-centered sphere of radius at least
`sqrt(n*n + hy*hy + (A*hy)*(A*hy)) + margin` encloses the near rectangle in any
orientation. Use the greater of that radius and the authored camera body radius.
This conservative baseline may be restrictive in tight rooms. An oriented
near-plane box/convex probe is a later adapter capability, with rotation-aware
sweeps and overlap checks. Orthographic probes must use their actual span and
clip distance, or a declared different 2D constraint policy.

The baseline third-person constraint pass is bounded and ordered:

1. Validate the starting anchor/shape and desired endpoint against the scene.
   A boom sweep from the target anchor to the desired eye limits arm length.
   Starting overlap needs a separate policy; a sweep is not depenetration.
2. Shorten immediately when the available safe distance shrinks. Recover outward
   with damping only up to the freshly queried safe distance, using a margin and
   hysteresis to avoid repeated contact/release chatter. Keep desired arm length.
3. Sweep from the last safe base eye to the proposed recovered eye to detect a
   side wall crossed by orbit motion or a transition. Initially stop at the safe
   fraction. Optional wall sliding uses a fixed small iteration count and records
   residual motion; it never loops until an arbitrary scene becomes clear.
4. Validate the resulting endpoint with an overlap test. Enforce authored region
   bounds inside the same candidate validation; a later clamp may invalidate
   safety. Reject infeasible candidates instead of alternating unbounded solvers.
5. Re-aim once at the corrected position and report framing/visibility losses.

The anchor and previous base may already be inside geometry after a teleport,
moving door or world change. Use a bounded supported depenetration query or a
small authored set of fallback candidates. Revalidate the retained pose against
the current scene before reusing it. If no safe pose is available, return
`NoValidPose` and let the game select a validated first-person/fixed fallback,
fade, or suppress the affected world view. Safety cannot be guaranteed when the
query provider is unavailable or no feasible space exists. Never publish NaNs,
trust an obsolete safe pose, or silently claim a clear path.

Camera safety remains a synchronous check against the supplied scene snapshot.
Ideally moving blockers and camera targets use the same presentation poses. If a
backend only queries the latest fixed-tick physics state, document that mismatch
and conservatively cover interpolated blocker motion or provide a presentation
query snapshot. That is a condition of the safety claim, not a camera-side fix.
Continuous tests cover movement during this update against that snapshot; they
do not guarantee safety against geometry changing after evaluation.

Target visibility is a separate optional stage. Sample a bounded set of authored
target points/radii, such as head and torso, and report visible weight. Do not
confuse scene occlusion with renderer occlusion culling. A brief visibility loss
can be tolerated without delaying an immediate penetration correction. The
implemented stage is described under
[Target visibility and scored recovery](#target-visibility-and-scored-recovery).

When a game enables recovery, try a small deterministic candidate list: current
shot, compressed arm, preferred shoulder, alternate shoulder, bounded yaw/pitch
offsets, then a declared fallback. Each candidate requires body/near-plane safety
and permitted traversal. Scores expose visibility, composition error, deviation
from player control, travel and switching penalties separately. Use score margins
and dwell time. Reuse a winning candidate as a hint while its target/scene/filter
revisions remain compatible; current safety is always rechecked.

If query capacity runs out, skip optional visibility search, retain a currently
validated base and report quality loss. Mandatory final safety has a reserved
query allowance and cannot be starved by candidate scoring. Renderer-owned
occluder fading can be an authored alternative; the camera supplies blocker
identities and weights through an explicit request, not material mutation.
General camera pathfinding and breadcrumb navigation remain extensions for a
game that proves it needs them.

## Effects and comfort controls

Impulses carry stable event identity, seed, amplitude, duration, clock domain and
optional spatial attenuation. They enter through the successful tick's persistent
presentation outbox and are consumed once, including across several catch-up
ticks. Keep a small reserved slot array; combine matching low-value events or
evict by an explicit priority rule on overflow. Trace dropped/merged impulses.

Evaluate smooth noise by absolute effect age and event seed, rather than drawing
new independent random values each rendered frame. Use FoundationMath's existing
addressed randomness to prepare coefficients from a stable cosmetic domain,
event identity and coefficient slot at activation. Use a fixed number of block
samples for continuous coefficients; bounded-integer rejection has a separate
budget. An independently owned PCG stream is an alternative with a fixed draw
count and an explicitly recorded call order. Camera effects never consume a
gameplay random stream. Replay records seeds, address/domain and
generator contract versions, activation times and definition revisions.

Accumulate translation in an explicitly named frame and small rotation offsets
as bounded rotation vectors, then compose the resulting unit rotation once.
Clamp total translation/angular amplitude. Effects with their own exact authored
orientation compose in stable order; quaternion rotations are not commutative.
Lens kick stays within the validated clip/lens profile. Positional shake gets a
reserved final sweep/overlap validation from the safe base; reduce or remove it
if validation fails. Rotational shake is covered only by a guard enclosing the
final near-plane footprint. Any FOV expansion enlarges that guard before safety.

Expose independent comfort scales for shake translation, shake rotation, roll,
bob, zoom kick and motion blur. Disabling a channel must preserve shot selection,
control input and nominal follow state. World-up rigs default to a stable horizon;
vehicle/cinematic roll is deliberate. Spatial audio uses an explicit game-selected
listener pose, commonly the constrained base or player, with separately computed
velocity. Cuts/teleports reset Doppler history. Do not drive audio automatically
from visual shake or a detached debug camera.

## Rail cameras and cinematic tracks

The [sequencer and cinematic capture design](sequencer-cinematics.md) owns
object/camera track authoring, exact sequence timing and image-sequence export.
The camera contract below supplies its pose/lens evaluation boundary.
The proposed [handheld directing pass](phone-performance-capture.md#extend-the-shot)
would turn a tracked phone move into editable camera keys.

`Ludus::GameplaySequencer` exposes the adapter in
`ludus/gameplay/sequencer/camera_rail.hpp`. Baseline fixed, follow and orbit rigs
in `Ludus::GameplayCamera` remain independent of FoundationGeometry. Pass a
World-space `PreparedPath` to `TryPrepareCameraRail`. The rail owns that path,
the [FoundationGeometry distance map](curves-surfaces.md), and optional
transported frames from the same revision. An unsuccessful bake preserves both
the input path and the accepted rail. Keep an old rail owner alive and unmoved
until its readers have finished, and publish a new owner separately.

Pass one optional `SequenceRailShot` per camera-selection interval to
`TryEvaluateSequenceRailCamera`. An interval without a rail uses the ordinary
authored position, orientation and lens tracks. For a rail, either supply initial
distance and speed in World units or supply a prepared scalar time-to-distance
track. Timing keys are in seconds relative to the interval start. They hold
their endpoints and can use FoundationGeometry Step, Linear or authored
Hermite interpolation. Equal incoming and outgoing Hermite slopes give the
same one-sided speed at an interior key. The timing track supplies a distance
before applying the rail's Reject, Clamp or closed-path Wrap policy. The
adapter reports that requested distance and speed, including when the spatial
policy clamps the result. Uniform spline parameter steps generally vary in
distance. A rail and position keys on the selected binding are conflicting
writers.

Lens and keyed orientation use the sequence clock. For tangent aiming,
prepare transported frames with an explicit seed up and geometry policies.
The camera's local -Z follows the geometric tangent, including during reverse
travel. An optional roll track rotates about that tangent and uses the same
interval-local seconds as distance. Frame preparation and evaluation apply
FoundationGeometry's policies for straight segments, inflections, cusps,
reversals and closed-loop twist.

Keyed orientation uses the sequencer's hemisphere-corrected shortest-arc
SLERP. When the endpoint dot product is exactly zero, the first nonzero X, Y
or Z component of the relative rotation selects the positive axis in the
starting camera's frame. Negating either quaternion representation preserves
the physical path. Piecewise SLERP keeps the orientation continuous across
linear keys. Its angular velocity can change abruptly there. Intentional
long turns require additional keys. A named shot with a smooth-turn
requirement would need explicit interpolation, endpoint and continuity
contracts.

Cuts select the next interval at its exact start tick and restart the
interval-local distance and roll clock. Use distinct camera bindings for
independently keyed orientation or lens across a cut. Seeking samples absolute
time without replaying missed frames. Optional sequence looping wraps the
half-open playback range using integer tick arithmetic and preserves its
fractional tick. The sample exposes the selected interval, loop index and
rail revision so the caller can reset history after a cut, loop wrap or
replacement. The caller also signals explicit seeks. This adapter supplies
authored pose and lens for cinematic use, where a consumer may apply a
separate collision policy.

The C4 fixture compares constant speed and Hermite pacing on the same
parabolic rail at integer and fractional sequence times, including both
sides of timing keys. It independently inverts analytic arc length with a
0.002 World-unit position tolerance. Its rotation fixture measures incoming
and outgoing angular velocity in World coordinates and checks each against
the analytic shortest arc within 0.001 rad/s. The turning axes differ at the
middle key even though both sides reach the same physical rotation. The
installed SDK consumer exercises authored timing, a cut and looped seek
through the exported adapter.

## Renderer views projection and history

The renderer accepts `CameraSample` and a real drawable viewport, chooses an
origin, subtracts it in float64, then narrows through `TryMakeRelative` with the
declared range. All scene transforms for that view use the same origin. Build
view matrices by rigid inversion of the camera quaternion/translation; repeated
look-at construction need not introduce an up-vector singularity or discard roll.
An aiming stage encountering coincident eye/target retains a declared valid
orientation or reports degradation. It never normalizes zero or changes the
global up axis silently.

Use the existing checked reverse-Z factories. Clear depth to 0 and select
Greater/GreaterEqual in a future depth-enabled rendering path. Backend Y/depth
adaptation occurs once in graphics code, matching the negotiated backend, viewport
and front-face contract. Canonical matrices stay right-handed, column-vector,
Y-up and depth `[0, 1]`. CPU structs are not a shader ABI: use explicit matrix
exports and verified uniform packing.

The renderer derives one stable projection and a separate raster projection
including jitter. Gameplay/framing, editor picking and UI projection use the
stable view. Raster and temporal reconstruction use the recorded jittered view.
Visibility uses a stable frustum expanded to contain the permitted jitter range,
or the union of those views, so objects at the border do not flicker. Extract it
with the existing Math frustum modes; infinite reverse-Z has an inactive far
plane. A normalized zero far plane is not a valid six-plane frustum.

`RenderViewId` and generation identify a logical rendering stream, independently
of entity/rig IDs and physical surface images. History additionally records
world identity, sample/discontinuity revision, clip profile, viewport extent,
origin, jitter and accepted render sequence. Split-screen slots, stereo eyes,
reflections and editor views have separate histories. Never key temporal textures
only by camera position, a pointer address, or `frameIndex % 2`.

Previous matrices correspond to the sample that produced the retained history
image. Commit history only when the associated rendering work is accepted, under
the renderer's resource dependency/completion rules. Skipping a frame advances
neither its history image nor its previous matrix. CPU camera presentation may
continue while render submission is skipped. Device loss/surface generation
changes follow RHI lifecycle rules; a successful camera evaluation is not a
successful draw or presentation.

An origin change does not move the physical camera. Either recompute previous
transforms in the matching coordinate system or apply the verified previous-origin
translation. With column vectors and current relative position `world - oCurrent`,
the previous view receives a translation by `oCurrent - oPrevious` before its
previous matrix. Object motion still needs its own previous world pose. If the
delta cannot be represented in the allowed local range, reject history. Do not
generate false motion blur or temporal ghosting from an origin change.

Cuts, world replacement, unavailable previous samples and incompatible projection
changes reject history. Continuous camera shake is real raster motion and normally
belongs in motion vectors; discontinuity reasons decide whether to reset it.
Resize, dynamic resolution and jitter changes use explicit renderer compatibility
rules. Reset by default when the corresponding history cannot be reprojected
correctly. The renderer may preserve compatible rescaled history only after tests.

World-to-screen utilities return front/behind/outside classifications and preserve
homogeneous `w` until checked division. Picking accepts physical pixel coordinates
and viewport offsets, respecting device pixel ratio at the input adapter. An
infinite reverse-Z far sample at depth zero may unproject to a point at infinity:
construct the ray from the near point and a finite depth/basis direction, rather
than dividing by zero. Orthographic rays have parallel directions and per-pixel
origins. Off-axis stereo, oblique portal/reflection clips and lens distortion are
future typed graphics extensions with separate checked math and conformance tests.

For future XR, the director supplies an authored body/world pose. The XR runtime's
tracked head and per-eye projections compose above it in the rendering bridge,
with a dedicated late-update policy. Never smooth, shake or override tracked head
motion through ordinary follow stages. Comfort locomotion and tracking loss require
an explicit XR design and device validation before this path is offered.

The [VC0 replay](virtual-camera.md#replay-a-tracked-shot) runs in the native
World viewport's separate monitor. During presentation it samples the GUI
session's monotonic clock in microseconds before each raster extraction.
The installed GameplayCamera evaluator accepts the same trace in a runtime
without Qt or a graphics device.

The [Virtual Camera roadmap](virtual-camera.md#delivery-roadmap) covers
handheld tracking for a single World view, independent monitors and recorded
takes. Its [calibration](virtual-camera.md#from-tracking-space-to-world-space)
maps room movement to a camera pose before view extraction.

## Camera authoring tiers

Status: the [physical camera model](#physical-camera-model) (C6) is implemented;
C7 to C9 are proposed. The rigs, director, rails and Sequencer tracks above are
the shared base.

The camera must be easy for someone who only picks a template and deep enough
for a cinematographer. Each tier adds capability on top of the tier below it,
using the same data, so moving to a deeper tier never discards work. A template
is a rig definition the user can open and edit; a shot is a rig definition with
cinematographic intent attached; a physical camera is a lens setting any of
them may use.

| Tier | Who | What they author | Owner and section |
| --- | --- | --- | --- |
| 1. Templates | Users who want a working camera | Choose first person, third person over the shoulder, top-down, isometric, side view, orbit/inspect, fixed, chase or cockpit, and set a few named parameters | Rig recipes as validated presets, [rig recipes and composition](#rig-recipes-and-composition) |
| 2. Logic | Users who want behaviour | Switch, override and blend between rigs in response to game events and camera zones | The director control surface and zone overlays, [shot selection](#shot-selection-and-control-ownership), exposed to Behavior scripts |
| 3. Real cameras | Users who know cameras | Sensor format, focal length, f-number, focus, shutter, ISO and white balance | [Physical camera model](#physical-camera-model) (C6) |
| 4. Shooting gear | Users who stage shots like a crew | Camera supports such as dolly, slider, crane, Steadicam, handheld and drone; set lighting and sound placed for the shot | [Camera support gear](#camera-support-gear) (C7); lights and sound stay with their owners |
| 5. Cinematography | Directors and cinematographers | Shot sizes, angles, moves, coverage rules and blocking, authored as static Sequencer shots or chosen at run time by context | [Cinematography grammar](#cinematography-grammar) (C8) and [context-aware direction](#context-aware-direction) (C9) |

Templates ship as data that the engine validates in a regression test, like
physical-camera presets. **Customize** copies a template into the project as an
ordinary rig definition; the copy no longer follows the template. Behaviour at
tier 2 uses the existing control operations (`SetBaseRig`, `AcquireOverride`,
`ReleaseOverride`, `RequestCut`) and zone overlays rather than a new camera
event system, so scripts cannot bypass priority, hysteresis or control
ownership. The deeper tiers keep the existing rules: the game owns policy and
explicit player control, physical safety wins over composition, and effects
never feed nominal state.

## Physical camera model

Status: implemented (C6, [#2939](https://github.com/The-Ludus-Project/Ludus/issues/2939)),
except for the effects its other [consumers](#consumers) own. The settings,
validation, derivation and presets are in
`<ludus/gameplay/camera/physical_camera.hpp>`. Scene sources, Sequencer and the
Editor author them, and reference captures trace their aperture and focus. The
viewport does not yet draw their defocus, motion blur, exposure or white balance.

`CameraLens` states only what projection needs: a field of view or visible span
and the clip planes. Exposure is a separate EV100 value, the reference integrator
generates pinhole rays, and the planned defocus and shutter work each declares
its own parameters: an aperture radius in world units for thin-lens capture, an
exposure duration for shutter capture. A camera operator thinks in focal length,
sensor format, f-number, shutter and ISO, and expects one setting to change
everything it changes on a real camera: opening the aperture both brightens the
image and shortens the depth of field. The physical camera model is the single
record from which those values are derived, so that exposure, depth of field and
motion blur cannot disagree about the camera that produced them.

### Layers and ownership

| Layer | Who uses it | Contents |
| --- | --- | --- |
| Preset | Most game developers | A named, engine-shipped or project-owned settings record, for example "Game default" or "Super 35, 24 fps, 180°" |
| Physical settings | Users who know cameras | Sensor format, focal length, f-number, focus distance, shutter, ISO, exposure compensation, white balance and effect policies |
| Resolved values | Renderer, capture, Sequencer | The existing `CameraLens` plus a value-only `CameraOptics` record: aperture diameter and focus distance in world units, shutter interval in seconds, EV100 and white point |

`Ludus::GameplayCamera` owns the settings record, its validation and the
derivation, as ordinary functions over FoundationMath values; it gains no
renderer dependency. `CameraSample` carries the resolved `CameraOptics` beside
`CameraLens`, as metadata that evaluation never reads for placement, framing or
collision. The renderer owns everything that needs scene images: defocus,
motion blur, exposure application and the colour stage. A rig without physical
settings resolves `CameraOptics` to a pinhole with an instantaneous shutter and
the view's existing exposure policy, so present rigs, rails and scenes render
exactly as they do now.

Each quantity has one authority. In **Simple** mode the authored vertical field
of view is the authority and focal length is displayed, derived from the chosen
sensor. In **Physical** mode focal length is the authority and the field of view
is derived. Shutter is authored either as an exposure time or as a shutter angle
with a capture frame rate; the other is derived. Never store both forms of one
quantity, because an edit to one would leave the other silently stale.

### Settings

| Group | Fields | Units and rules |
| --- | --- | --- |
| Sensor | Width, height, gate fit, anamorphic squeeze | Millimetres; gate fit is Fill, Overscan, Horizontal or Vertical; squeeze is the horizontal desqueeze factor, 1 for spherical lenses |
| Lens | Focal length, f-number, optional T-stop, focus distance, aperture blade count and rotation | Millimetres; dimensionless; world units, or infinity; zero blades means a circular aperture |
| Shutter | Exposure time, or shutter angle with capture frame rate; shutter offset | Seconds; degrees and frames per second; offset places the open interval relative to the frame time |
| Sensitivity | ISO, exposure compensation | ISO arithmetic speed; stops, positive brightens |
| Exposure policy | Physical, Metered with a priority, or Manual EV100 | Metered keeps one of aperture, shutter or ISO fixed and solves the others within their allowed ranges |
| White balance | Colour temperature and tint | Kelvin along the Planckian locus and a signed tint offset from it |
| Effect policies | Depth of field and motion blur: Physical, Off or Override | Override supplies an explicit aperture or interval for art direction without changing exposure |

The world unit scale (metres per world unit) converts the millimetre lens and
sensor values to scene distances. Validation rejects a nonfinite or nonpositive
value and a combination whose EV100 falls outside
`MIN_EXPOSURE_VALUE_100`..`MAX_EXPOSURE_VALUE_100`. Each failure names the
setting to change and the range that would be accepted; a metered camera that
hits a limit reports which setting saturated.

### Derivations

With focal length `f`, f-number `N`, focus distance `d_f`, object distance `d`,
exposure time `t`, ISO `S` and exposure compensation `E_c`:

| Value | Derivation |
| --- | --- |
| Effective sensor extent | Gate fit against the drawable viewport aspect selects the sensor height `h` used for projection; squeeze multiplies sensor width before the fit |
| Vertical field of view | `2 atan(h / (2 f))`; 36 × 24 mm with a 50 mm lens gives about 26.99° |
| Aperture diameter | `D = f / N`, converted to world units for the lens sample domain |
| Blur circle on the sensor | `c = D · abs(d - d_f) / d · f / d_f`, converted to pixels through `h` and the viewport height |
| Hyperfocal distance | `H = f² / (N c_max)` for a declared acceptable blur `c_max`; displayed, never authored |
| Exposure time from angle | `t = (angle / 360°) / frameRate`; 180° at 24 fps gives 1/48 s |
| EV100 | `log2(N_e² / t) - log2(S / 100) - E_c`, where `N_e` is the T-stop when given and otherwise `N`; f/2.8, 1/50 s, ISO 100 gives about 8.61 |
| Metered aperture priority | `t = N_e² · 100 / (S · 2^EV100)` from the meter's EV100 |
| Metered shutter priority | `N_e = sqrt(t · S · 2^EV100 / 100)`, clamped to the lens range |

EV100 feeds the existing `ComputeExposureMultiplier`, after Lagarde and de
Rousiers, so physical exposure and the incident-light meter
(`ComputeIncidentExposureValue100`) keep their current calibration. Physical
exposure is meaningful only for scenes in physical light units; a scene authored
for the graph's unit multiplier keeps `ExposureMode::Graph`.

The baseline lens is a non-breathing thin lens: the sensor stays at `f`, so
focusing changes neither the field of view nor the image scale, and the blur
circle projects the focus-plane cone `D · abs(d - d_f) / d` onto the sensor by
`f / d_f` rather than the Gaussian conjugate `f / (d_f - f)`. That keeps raster
defocus ([#1474](https://github.com/The-Ludus-Project/Ludus/issues/1474))
matched to reference thin-lens rays
([#1423](https://github.com/The-Ludus-Project/Ludus/issues/1423)) and admits
close macro focus at and inside `f` (where `2 atan(h / (2 f))` reaches 1:1
sensor framing), as in the macro leaf and forest-floor shots of Rense de Boer,
[*Exploring the limits of real time rendering*](https://www.youtube.com/watch?v=qlyzo9ll9Vw)
(February 6, 2018, 0:05, 0:53 and 1:11). Conjugate lens extension, focus
breathing, effective-aperture bellows loss, vignetting, distortion and off-axis
blur structure belong to the compound-lens trial
(issue [#2517](https://github.com/The-Ludus-Project/Ludus/issues/2517)), not to
this model. The thin-lens ray construction follows Matt Pharr, Wenzel Jakob and
Greg Humphreys, *Physically Based Rendering: From Theory to Implementation*, 4th
edition, section 5.2.3, [The Thin Lens Model and Depth of Field](https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models#TheThinLensModelandDepthofField):
sample a point on the aperture disk, find the point on the plane of focus that
the pinhole ray reaches, and aim the lens ray at it. Thanks to them; their
section 5.4.2, [Modeling Sensor Response](https://pbr-book.org/4ed/Cameras_and_Film/Film_and_Imaging),
likewise folds exposure time and sensitivity into one imaging ratio and applies
white balance at the sensor, which supports placing both in this record.

### Consumers

One record drives every effect; no consumer declares its own camera parameters.

| Consumer | Reads | Issue |
| --- | --- | --- |
| Reference thin-lens capture, CPU oracle and GPU path tracer | Aperture diameter, blade shape, focus distance | [#1423](https://github.com/The-Ludus-Project/Ludus/issues/1423) |
| [Camera aperture diffraction in Wave Tracing](rendering-algorithms.md#camera-aperture-diffraction-in-wave-tracing) | Pupil diameter, blade count and rotation, focal length, focus distance and fitted sensor dimensions | [#3803](https://github.com/The-Ludus-Project/Ludus/issues/3803) |
| Realtime raster defocus and bokeh | Blur circle in pixels, blade shape | [#1474](https://github.com/The-Ludus-Project/Ludus/issues/1474), [#1478](https://github.com/The-Ludus-Project/Ludus/issues/1478) |
| Interactive ray-traced defocus | Film and lens domains | [#2470](https://github.com/The-Ludus-Project/Ludus/issues/2470) |
| Offline shutter capture | Shutter interval and offset | [#1426](https://github.com/The-Ludus-Project/Ludus/issues/1426) |
| Interactive motion blur | Exposure time relative to the frame delta, scaled by the comfort control in [effects](#effects-and-comfort-controls) | [#2353](https://github.com/The-Ludus-Project/Ludus/issues/2353) |
| Exposure adaptation and brightness-aware tone mapping | Exposure policy, priority and EV100 range | [#1459](https://github.com/The-Ludus-Project/Ludus/issues/1459), [#2508](https://github.com/The-Ludus-Project/Ludus/issues/2508) |
| Colour grade | White point before the grade | [#2654](https://github.com/The-Ludus-Project/Ludus/issues/2654) |

Reference consumers follow the
[CPU and GPU reference requirement](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement):
both paths estimate the same lens and shutter integral from the same resolved
values. Capture output records the settings record, its resolved values and the
world unit scale beside each image; the Editor writes them as
[`<base>.camera.json`](../development/editor-workspace.md#capture-through-the-worlds-camera).

For diffraction, extend the resolved optics with the pupil shape, focal
length and fitted sensor dimensions needed by the renderer. Derive the
physical pixel pitch from that gate and the actual capture extent. Resizing
changes the sampling of a fixed optical pattern. Changing the f-number
changes the pattern itself. Keep the pinhole default as an explicit bypass.

### Colour stage order

The camera supplies a white point; the renderer owns the colour stage. Apply it
once, in this order, in scene-linear values with the Rec. 709 primaries that the
renderer's photometric proxy and luminance weights already assume:

1. Exposure: multiply radiance by the EV100 multiplier.
2. White balance: adapt from the authored white point to the output white with
   a declared chromatic adaptation transform.
3. Creative grade: an authored look such as slope, offset, power and saturation
   or a lookup table, in scene-linear or a declared log encoding ([#2654](https://github.com/The-Ludus-Project/Ludus/issues/2654)).
4. Display transform: the [tone curve](renderer-systems.md#linear-composition-and-capabilities),
   now Reinhard or Khronos PBR Neutral.
5. Output encoding: sRGB for SDR now; HDR output is separate work ([#2005](https://github.com/The-Ludus-Project/Ludus/issues/2005)).

Grading before the display transform keeps a strong tint from saturating
highlights. Thanks to **Waylon Brinck** (Naughty Dog), *The Technical Art of
Uncharted 4*, SIGGRAPH 2016 Talks, slides 7–17: a cyan multiply before the tone
curve left some white in overexposed clouds. Their 32³ table baked the grade
and the tone curve together over sRGB inputs 0 to 2, and a compositing tool
rewrote it while the game refreshed about five times a second. Ludus keeps
stages 3 and 4 separate in its contract. A combined table is an implementation
choice that [#2654](https://github.com/The-Ludus-Project/Ludus/issues/2654)
must compare with the separate stages over a declared input domain, together
with live reimport while navigating the World viewport.
[Talk page](https://advances.realtimerendering.com/other/2016/naughty_dog/index.html)

Interchange with film pipelines, such as ACES or OpenColorIO configurations,
is an import/export boundary for captures, not the realtime path. Add it when a
named pipeline needs it, and record the encoding of every exported image.

### Presets

Ship presets as data that the engine validates in a regression test, so that no
built-in preset can fail its own limits. Engine presets include:

- **Game default**: Simple mode with today's default field of view, metered
  exposure, depth of field and motion blur off. Selecting it changes no pixel
  of an existing scene.
- Sensor formats with the source of their dimensions, for example full frame
  (36 × 24 mm), Super 35 and Micro Four Thirds. Manufacturers' gates differ;
  a preset names the one it reproduces.
- Shooting styles that combine them, for example a cinema preset at 24 fps with
  a 180° shutter and a stills preset with aperture-priority metering.

Projects add their own presets beside their content. A preset is copied into a
camera when applied; editing the camera afterwards does not change the preset.

### Editor and authoring

The World's [Camera tab](../development/editor-workspace.md#edit-the-worlds-camera)
offers Simple and Physical modes and shows the
derived values read-only beside the authored ones: field of view, aperture
diameter, EV100, exposure time and shutter angle, hyperfocal distance and the
near and far limits of acceptable focus. A viewport gesture sets focus distance
to the picked surface. The viewport's navigation distance is named "Orbit
distance", because it is not optical focus. The tab edits the imported scene's
camera. Camera entities that a project's component schema binds have a field of
view but no physical settings.

The scene source `camera` object has an optional
[`physical` block](scene-source-format.md#physical-camera). A camera
supplies either `vertical_fov_degrees` or a physical focal length with a sensor,
not both; import rejects a camera that has both and names the two fields.

Sequencer lens tracks key the authored quantities and interpolate them in the
domain where equal steps look even: focal length, f-number, exposure time and
ISO in log2, and focus distance in dioptres (`1 / d`), which reaches infinity
and gives an even focus pull. Field-of-view blends already use log projection
scale (see [transitions and cuts](#transitions-and-cuts)).

## Camera support gear

Status: proposed (C7, [#2943](https://github.com/The-Ludus-Project/Ludus/issues/2943)).

A camera support decides how the camera may move. In Ludus it is a typed
placement constraint with its own dynamics, evaluated in the placement and
damping stages of the [evaluation pipeline](#the-evaluation-pipeline). A support
never bypasses collision, final safety or control ownership, and it has no
visible model in game; the Editor may draw it for previsualization.

| Support | Constraint | Dynamics and authored limits |
| --- | --- | --- |
| Tripod with fluid head | Fixed position | Pan and tilt drag, maximum angular speed, optional horizon lock |
| Slider or dolly on track | Position on a prepared path, as the [rail](#rail-cameras-and-cinematic-tracks) | Cart mass-like acceleration and speed limits; manual position or nearest point to a target |
| Crane or jib | Position on a sphere sector around a pivot | Arm length, boom and swing ranges, counterweight inertia |
| Steadicam or gimbal | Follows an operator path | Low-pass position, stabilized horizon, small float |
| Handheld | Follows an operator pose | Procedural sway and breathing from the [effects](#effects-and-comfort-controls) noise, under the comfort scales |
| Drone or cable camera | Free flight in a bounded volume | Speed, acceleration and banking limits |
| Vehicle mount | Attached to a rigid socket | Mount offset and vibration from the effects stage |

Nearest-point dolly tracking is unstable where many path points are equally
near the target, such as an arc around it; Unity's
[Cinemachine Spline Dolly documentation](https://docs.unity3d.com/Packages/com.unity.cinemachine@3.1/manual/CinemachineSplineDolly.html)
warns of the same case. Ludus limits the search to a window around the previous
path position and reports when the window loses the target. The God of War drive
rail and dolly used the same local search from the previous parameter, with light
damping of its output ([review](camera-systems-gems-review.md#iterating-on-a-dynamic-camera-system)).

Set gear belongs to its owners and is authored explicitly. Soft boxes, fresnel
spots, reflectors, flags and negative fill are World lights, bounce surfaces and
occluders with physical units; a set-lighting kit is a set of presets for them,
never lights added automatically to hide missing lighting. A boom microphone is
an [audio listener](audio-authoring.md) placement policy that may follow the
active shot's subject rather than the camera. The camera supplies the shot
context those owners may read: the active shot, its subjects and the camera
pose.

## Cinematography grammar

Status: proposed (C8, [#2944](https://github.com/The-Ludus-Project/Ludus/issues/2944)).

A **shot** is a resource that states cinematographic intent and resolves into
an ordinary rig definition and framing parameters. The same shot resource is a
clip in the Sequencer and a candidate for the run-time director, so a
hand-authored cutscene and a dynamic camera use one vocabulary.

| Part of a shot | Values |
| --- | --- |
| Subjects | One or more target bindings, each with optional framing landmarks: top of head, eyes, chin, chest, waist, hips, knees and feet heights in the subject's up direction |
| Shot size | Extreme wide, wide, full, medium wide (cowboy), medium, medium close-up, close-up, extreme close-up; each is the landmark at the bottom frame edge plus headroom |
| Subject arrangement | Single, two-shot, over the shoulder, group |
| Angle | Eye level, high, low, overhead, and Dutch roll in degrees |
| Composition | Subject screen position such as the thirds, lead room in the look or travel direction, headroom |
| Size policy | Reach the shot size by moving the camera (default) or by changing the lens |
| Lens | Field of view, or a [physical camera](#physical-camera-model) preset |
| Support | Any [camera support](#camera-support-gear) |
| Move | Static, pan, tilt, whip pan, push in or pull out, truck, pedestal, crane, arc, zoom, dolly zoom, rack focus |

Shot size resolves to distance through the visible height: with landmarks
`y_top` and `y_bottom` and headroom fraction `h_r`, the frame must show
`H = (y_top - y_bottom) / (1 - h_r)` at the subject, so
`d = H / (2 tan(verticalFov / 2))` when the size policy moves the camera.
Two-subject and group shots use the existing group fit; the queued
subject-oriented composition research (CR-05, CR-06 in the
[reference review](camera-systems-gems-review.md#initial-reading-queue)) is the
candidate improvement for two-shots and over-the-shoulder framing.

Moves are typed and parameterized, not keyframe recipes:

- A **dolly zoom** keeps the subject's frame height constant while distance
  changes: `d tan(verticalFov / 2)` is held constant, so the field of view is
  solved from the dolly distance every frame.
- A **whip pan** is a transition between two shots with a bounded peak angular
  speed. Its streak comes from [shutter](#physical-camera-model) motion blur,
  not from a separate effect.
- A **rack focus** is a focus-distance track between two subjects,
  interpolated in dioptres.
- A **Dutch angle** is authored roll, which keeps horizon-lock off for that shot.

Coverage rules are checks, not hidden corrections. The **180° rule** keeps
consecutive shots of the same subjects on one side of the line of action
between them. The **30° rule** requires a cut to change the angle around the
subject by at least 30° or the shot size by at least one step. When a cut breaks
either rule, the Sequencer marks it and offers a fix, such as **Mirror to the
other side of the line** or **Blend instead of cut**. The run-time director
treats both rules as constraints when it chooses the next shot.

**Blocking** is the staging of subjects and cameras over time. In the Sequencer
it is a set of subject marks and camera marks on the timeline. The Editor
previsualization shows the line of action, the marks, each shot's frustum and
its support, so a shot list can be planned before the scene is final.

## Context-aware direction

Status: proposed (C9, [#2945](https://github.com/The-Ludus-Project/Ludus/issues/2945)).

The context-aware director chooses shots at run time from game context, using
the shot resources above. It is an optional library above GameplayCamera,
provisionally `Ludus::GameplayCameraDirection`. It turns context into the
director's existing requests, so the director stays small and the game still
owns policy.

The game publishes a bounded **context** each tick, for example player speed
and heading, the current focus or interaction target, dialogue participants and
the current speaker, combat state and nearby subjects. **Idioms** map context
to shots. Each idiom is a small state machine over shot resources with entry
conditions, a minimum dwell time and named exits. This follows Li-wei He,
Michael F. Cohen and David H. Salesin, "The Virtual Cinematographer: A Paradigm
for Automatic Real-Time Camera Control and Directing", SIGGRAPH 1996, pp.
217–224, [DOI 10.1145/237170.237259](https://doi.org/10.1145/237170.237259),
which encodes film idioms as hierarchically organized finite state machines.
Thanks to them; Ludus adds the existing priority, hysteresis, coverage-rule and
physical-safety contracts around each transition.

A third-person game might use these idioms:

| Context | Shot |
| --- | --- |
| Exploring | Wide shot, player at the composition point, lead room toward the travel direction, offset smoothly with movement |
| Approaching or focusing on a point of interest | Push in to a medium wide (cowboy) shot or medium close-up of the player and that target |
| Talking to a character | Establishing two-shot, then over-the-shoulder shot and reverse shot following the speaker, on one side of the line of action |
| Leaving the context | Return to the exploring shot with a blend |

Explicit player camera input always wins: while the player steers the camera,
the director does not change shots, and it resumes only after the configured
inactivity delay, as auto-recentering does. A shot change must beat the
incumbent by the named score margin and respect the minimum dwell time. Physical
safety and visibility take precedence over composition, and the result reports
which composition goal was lost. Comfort settings can limit automatic cuts and
camera moves. Every choice is traced with its context, candidates, scores and
rule checks, so a designer can see why the camera cut.

## Memory errors and performance

Initialize fixed capacities with current fallible `Array<T>` operations, then
reuse storage. Required views/requests/target buffers cannot grow silently in
the update path. Optional trace/effect overflow has a documented drop policy;
required capacity exhaustion returns a status without losing an accepted request.
Definition parsing, path preparation and capture export may allocate outside the
hot update. No proposed allocator is a prerequisite.

Apply the [primitive boundary contracts](primitive-types.md) to capacities,
sequence counters and captured data. Use `usize` for resident sizes/indices,
fixed-width fields with declared byte order for binary traces/checkpoints, and
opt-in checked integer casts/arithmetic before allocation sizing, narrowing or
identity advancement. Preserve outputs on failure and report counter exhaustion;
never dump native structs or rely on padding, host endianness or native size width.

All public operations are `noexcept`, return an explicit checked result where
fallible, and use Ludus aliases. Include exactly the named math/container headers
after Base; keep `<cmath>`, heavy serialization facilities and private adapters
out of installed headers. Required numerical extensions go into FoundationMath
`.cpp` implementations, respecting ADR 0003 rather than introducing `<cmath>`
in GameplayCamera. Avoid engine exceptions, RTTI-driven per-frame dispatch,
owning callbacks and diagnostic formatting on the hot path.

Validate required inputs/configuration first, advance small candidate state in
reserved scratch, then publish output and accepted state together. Invalid input
preserves the previous accepted state/output. Geometry hits and reduced quality
are successful results with flags; unavailable mandatory queries or no feasible
pose are explicit failures. The game decides how to recover a failed output
without faulting authoritative simulation merely because a camera is unavailable.
Optional debug/log failures cannot prevent valid camera publication.

After a gap caused by failed mandatory evaluation, the next accepted update
re-primes the affected histories and marks a discontinuity, or uses an explicitly
recorded recovery policy. It must not treat the last failed callback's delta as
the elapsed time since the last accepted pose. Rejected updates do not consume
pending required control requests; optional effects use their absolute clock
and recorded overflow policy.

Evaluation scales with visible directors, at most two live rig endpoints per
director, bounded target groups, active impulses and query allowances. Inactive
rigs normally cost no update work. Never walk the whole world, rebuild a BVH,
prepare spline tables, allocate a string, or perform synchronous GPU readback to
score a gameplay camera. One local array scan is normally cheaper to maintain
than a heap/index for the small request count; measure before replacing it.

Provide named initialization profiles. An illustrative desktop profile could
reserve four directors, 32 requests/director, eight group targets/director and
16 impulse slots/director; these are configurable capacity examples, not verified
hardware budgets. Query allowances must reserve the exact mandatory checks for
the selected constraint recipe and final effects, then separately bound candidate
search. An invalid profile fails at construction rather than starving safety.

Cache definition coefficients and compatible lens projections by full revision,
viewport/clip inputs and effect envelope. Reuse prepared rails. Cache optional
visibility candidates by explicit validity keys, not by time alone. Safety against
moving blockers still runs for every updated player view. Asynchronous scoring
is optional: validate owner, target, scene, definition and request revisions on
completion, and synchronously recheck chosen safety. Do not await workers or GPU
queries inside a browser callback.

Profile camera update separately from scene culling, render encoding and GPU time.
Record per-stage median and tail CPU time, query counts and time, visible directors,
evaluated rigs, cache hits, allocations, discarded clock time, drops, clamps and
fallbacks. Establish budgets on actual supported native/browser hardware. The
proposal supplies no measured speedup. Jobs, SIMD and more elaborate caching are
appropriate only when this small serial baseline is measured to be a bottleneck.

## Debugging authoring and replay

Provide a bounded `CameraTrace` ring with plain records. Each frame identifies
the chosen request and contenders, definition revisions, tick pair/alpha, clock,
target values, every pipeline checkpoint, damping displacement/velocity, blend
source/destination/weight, query inputs/results and scene revision, effect
contributions, quality losses, drops and reset reason. Include numeric identities
and optional bounded names. Capture only enabled channels and count lost records.

The first debugging surface can be logs, exported traces and a simple overlay:
show desired and final eye/pivot, boom/swept volume, contact normal, safe fraction,
near rectangle, target samples, framing zones, bounds and frustum. Explain
"why this camera", "why this correction", and "why history reset" from one record.
Use ordinary breakpoints at stage functions and a single-step/replay control;
a custom node graph or capture viewer is unnecessary for the first implementation.

A detached debug camera is a different director/output source. Keep evaluating
and drawing the gameplay camera's diagnostics while viewing them externally.
It does not replace movement basis, weapon aim, audio listener or world input.
An explicit freeze-gameplay-culling mode helps inspect missing draws; make it
visible and separate from normal debug-camera culling. Avoid debugger features
that silently mutate player camera history.

Rig editing uses typed fields, units, ranges, validated transactional publication,
preview and reset controls. Useful views include a top/side camera diagram,
timeline plots of desired/final position and response, and a before/after replay.
Begin with text plus scalar controls; build richer tools after the runtime
contracts work. Report invalid fields beside their authored location and retain
the last valid definition. No compiler restart or engine-wide reflection registry
is required for a parameter change.

Keep replay guarantees distinct. Gameplay replay records fixed-tick controls and
authoritative aim. Camera reproduction additionally records presentation deltas,
interpolated targets, initial/checkpoint camera state, shot requests, effect
events/seeds, definition revisions and ordered query results. Replaying recorded
queries diagnoses the camera independently of a live physics backend. Re-running
queries against a scene is a different integration test. Same-build numerical
reproduction is testable; cross-platform bit-identical floating-point camera
motion is not promised by current FoundationMath.

Checkpoints include nominal histories, safe base/recovery state, overrides,
transition endpoints/time, clock revisions and active impulses. Renderer history
textures are not camera save state. Scrubbing/rebinding invalidates incompatible
state explicitly. Running diagnostic display or changing the debug viewpoint
must not advance a random stream or affect the tested camera.

## Implementation phases and acceptance

Implement vertical slices with a real consumer. Start in the consuming game's
presentation layer; extract shared evaluation to GameplayCamera when the stable
contracts and a second recipe justify the module. Do not generate a directory
of unimplemented extension interfaces at phase zero.

| Phase | Deliverable | Acceptance evidence |
| --- | --- | --- |
| C0 | Pose/lens/sample contract, fixed and orthographic follow, checked renderer adapter | Projection/viewport agreement, interpolation cadence, no warm update allocations and usable traces |
| C1 | Orbit/third-person placement, control aim, damping and bounded transitions | Response at multiple rates, selection/override lifecycle, interruption, pause, hitches, target loss and cuts |
| C2 | Query adapter, boom/movement sweeps, final safety, bounded recovery and optional target-visibility scores | Walls/corners/doors, near-plane protection, initial overlap, infeasible regions and failures without publishing invalid poses |
| C3 | Impulses/comfort, group framing and transactional live parameters | Effects independent of gameplay, no accumulated drift, capacities, final effect safety and editor error feedback |
| C4 (implemented) | Prepared rail and cinematic track adapter | Constant-distance travel, quaternion continuity limits, cuts/seeks/loops and immutable revision lifetime |
| C5 | Optional shot-quality search and renderer temporal integration | Stable automatic selection, query accounting, split-screen/history isolation and actual temporal image tests |
| C6 | [Physical camera model](#physical-camera-model): settings record, derivation into `CameraLens` and `CameraOptics`, presets, scene source and Sequencer tracks | Derivations against hand-computed values, Game default reproducing current images, validation errors naming the setting, presets passing their own limits, and one consumer reading `CameraOptics`. Implemented |
| C7 | [Camera support gear](#camera-support-gear): typed supports as placement constraints with dynamics | Limits and dynamics per support, collision and final safety unchanged, nearest-point dolly stability on an arc, Editor previsualization |
| C8 | [Cinematography grammar](#cinematography-grammar): shot resources, shot sizes from landmarks, typed moves, coverage-rule checks and blocking marks | Shot size against hand-computed distances, dolly zoom holding frame height, 180° and 30° checks with offered fixes, the same shot as a Sequencer clip and a director candidate |
| C9 | [Context-aware direction](#context-aware-direction): idiom state machines over shot resources driven by game context | Explicit control priority, dwell and score margin, coverage rules across automatic cuts, traced decisions, a third-person exploring/approach/dialogue fixture |

Implement and validate this initial architecture first, preserving the scope and
conditional features of these phases. Record its delivered revision, fixtures,
tuning and measurements as the baseline. Then use the
[conference and journal research backlog](camera-systems-gems-review.md#conference-and-journal-research-backlog)
for a separate improvement pass with reviewed sources and measured comparisons.
The reference review owns that queue and its experiment/decision records.

Basic reverse-Z rendering belongs in the appropriate graphics slice; camera unit
tests can validate matrices before that slice exists. General scene rendering
and temporal anti-aliasing remain separately implemented features. Do not report
a 3D player camera as visually validated using only the current fullscreen API.

For C0, adapt world_demo's current center/extent fields into the new sample and
back to its procedural rectangle renderer. Keep the authored schema and the
existing resize rule: visible vertical span is
`max(authoredVerticalExtent, minimumVisibleWidth / aspect)`. Add follow behavior
as a separately enabled recipe. A future matrix-based renderer must produce the
same planar mapping before replacing this adapter. This supplies an immediate
small consumer while the general graphics work proceeds independently.

Required implementation tests include:

- Numeric invalid inputs, zero delta/snap time, extreme supported magnitudes,
  quaternion sign equivalence and half-turn behavior; held-target damping
  subdivision tests and sampled-moving-target error bounds.
- Tick/render schedules at 30, 60, 120 and 240 Hz with zero/multiple ticks per
  frame, pause/step, hidden-tab resume and hitches; input impulses consumed once.
- Equal-priority requests, cancellation while aiming, repeated selection,
  interrupted transitions, stale/cross-owner handles, capacity and generation
  exhaustion, missing targets, world replacement and live edits.
- Sweeps through thin walls, corners, moving doors, shoulder swaps, an obstructed
  anchor, wide FOV/aspect, moving/rotating near planes, positional effects,
  contradictory bounds, query unavailability/truncation and exhausted search.
- Framing targets behind/at the eye, off-center composition, group radius/aspect
  extremes, 2D bounds smaller than the viewport and look-at/up degeneracies.
- Camera-relative rendering near large coordinates, cut/resize/history rejection,
  skipped submissions, separate views and backend projection/depth/front-face
  image fixtures; picking with viewport offsets and physical pixel scaling.
- Captured replay with recorded queries, checkpoint restoration, debug tracing
  on/off, different camera effect settings and unchanged authoritative state.

Measure single-view follow/orbit, split screen, repeated blends, dense occluders,
groups, rails, capture and browser pause/resume. Report quality and latency along
with CPU cost. Acceptance requires legible tuning controls and reproducible
failure traces as well as numeric tests; automated validity cannot prove a
comfortable or artistically useful shot. Playtest the intended genres and
support settings with representative players.

Implementation must pass the repository's pinned warning-clean native build,
unit tests, ASan/UBSan, format/tidy, header/include and build-budget gates plus
installed-SDK consumers where a new module is exported. Run the pinned web builds
and real backend image checks for affected graphics paths. Game project creation
or repair follows the prescribed selectable CMake preset checks. The design
proposal alone does not execute those runtime gates or claim implementation readiness.

## C0 runtime and usage

Consumers include [world_demo](../examples/world-demo.md) for fixed/planar follow
and the [Cornell box sample](../examples/cornell-box.md#9-follow-the-engine-frame-lifecycle)
for a fixed perspective shot. Each renderer owns its checked extraction adapter. The native editor also publishes
fixed C0 samples from its private [World navigation controller](../development/editor-workspace.md#world-viewport-navigation);
input, focus/pivot state and project-local preferences stay with the editor.
This does not deliver the general C1 director or its transition/damping stages.

The initial C0 implementation exports `Ludus::GameplayCamera` on native and web
targets. Its public contracts live in `camera.hpp` and `evaluation.hpp` under
`modules/gameplay/camera/include/ludus/gameplay/camera/`. It supplies an authored
rigid pose, explicitly tagged lens, value-only sample, fixed recipe and immediate
orthographic XY follow. The optional trace copies desired placement and accepted
publication, including binding, definition and presentation revisions. A game can
store those records in its own bounded ring; C0 creates no capture service.

```cpp
#include <ludus/gameplay/camera/evaluation.hpp>

using namespace ludus::gameplay::camera;
const CameraRigDefinition definition
{
    .Recipe = CameraRecipe::OrthographicFollow,
    .Pose = { .Position = {0, 0, 10} },
    .Lens = { .VerticalSpan = 14, .MinimumVisibleWidth = 24 },
    .FollowOffset = {2, 0},
};
// Supply the same already-interpolated target that will be drawn.
const CameraTargetSample target{ .Position = {3.25, 4, 0}, .BindingId = 7 };
CameraSample sample;
CameraTrace trace;
const auto status = TryEvaluateCamera(definition,
    { .PreviousTick = 10, .CurrentTick = 11, .RenderAlpha = 0.25F,
      .PresentationSequence = 20, .DiscontinuityRevision = 1 },
    &target, sample, &trace);
// Publish sample only when status == CameraStatus::Success.
```

Evaluation is stateless, allocation-free and does not advance a clock. Repeating
a preview cannot advance follow history. Invalid input or a missing follow target
preserves both output and optional trace; the returned status explains rejection.
Follow requires an orthographic lens and XY identity rotation (either quaternion
sign), adds an explicit planar offset, and retains the authored eye Z. Dead zones,
look-ahead, bounds, damping, selection, overrides, transitions, constraints and
effects are not part of this first runtime slice. [C1](#c1-runtime-and-usage)
adds state, timing, selection and transitions; the later phases retain their
acceptance requirements above.

World Demo previews use `GameWorld::Extract` to sample a fixed or immediate
follow shot at an explicit alpha. They share draw extraction with the
[live director](#c1-runtime-and-usage) and leave its history untouched.

The private `camera_view` adapter belongs to world_demo, not GameplayCamera or
RHI. It subtracts a renderer-owned float64 origin before checked narrowing,
constructs the rigid inverse and canonical reverse-Z projection, and resolves
the actual drawable aspect. Orthographic visible span remains
`max(VerticalSpan, MinimumVisibleWidth / aspect)`. It validates physical viewport
extents and preserves outputs on failure. The procedural adapter accepts only
identity-rotation XY orthographic views with a fullscreen viewport; unsupported
perspective, rotation or viewport offsets are rejected explicitly. Scene draws
must use the same origin; the current demo uses zero and a local range of 1e6.
No GPU matrix ABI, jitter, depth attachment, temporal history or new backend
coordinate conversion is introduced.

The module and portable renderer-adapter tests cover numeric rejection, lens
tags, quaternion sign equivalence, transactionality, relative origins, reverse-Z
depth, viewport offsets, resize mapping and 30/60/120/240 Hz target sampling.
Separate allocation probes exercise production fixed/follow evaluation, copied
traces, successful view construction and missing-target rejection. world_demo
integration tests check interpolation, pause/step, target loss and unchanged
authoritative state. The parser/demo remains deferred on macOS as before;
the camera module and renderer adapter are built and tested there independently.

## C1 runtime and usage

C1 adds third-person orbit placement, authoritative control aim, damping and a
per-output director with bounded transitions. Its contracts live in `control.hpp`,
`evaluation.hpp` and `director.hpp` beside the C0 headers. The Cornell box sample
and the editor's fixed samples still use C0 evaluation.

**World Demo.** `Application::playFrame` calls `GameWorld::ExtractPresentation`
once after `TickDriver::Advance`, even when zero or several ticks ran. The
application owns the director across room loads. Its default shot uses the
authored fixed camera. With `Application::SetCameraFollow(true)`, the active
player's creation sequence binds the rig and the interpolated draw supplies its
XY target. The director advances a critically damped spring with a 0.1 second
response time. It caps the accepted frame interval at its own 0.1 second limit.
The camera never feeds movement input or the replay hash.

A new registry identity cuts the shot even if the new room reuses the player's
creation sequence. Pause entry and single steps snap to the inspected pose.
On resume the driver supplies a zero-time baseline and the camera primes from
the visible pose. A missing player or failed update preserves the previous
`RenderFrame` and camera publication. The renderer builds the view from the
accepted sample without interpolating it again.

**Control aim.** `CameraControlView` is game-owned yaw/pitch: yaw about world +Y
(positive turns left), pitch about the yawed +X (positive looks up), zero looking
along -Z. `TryAdvanceControlView` applies a pointer displacement once, without the
tick duration, and integrates stick deflection over the tick; it wraps yaw into
[-pi, pi) by a floor rule and clamps pitch to `CameraPitchLimits` strictly inside
(-pi/2, pi/2). `TryComputeMovementForward` derives the ground heading from yaw
alone, so a near-vertical view never normalizes a zero vector. Cameras read the
view through `CameraUpdateContext::Control` and never write it back.

**Orbit.** `CameraRecipe::Orbit` places the pivot at the target plus a world
`PivotOffset`, orients from the control view with the rig's own pitch clamp, and
puts the eye at `pivot + Rotate(look, ShoulderOffset + (0, 0, ArmLength))`. With a
zero shoulder offset the pivot stays on the view axis. `TryEvaluateCamera` returns
the undamped shot; `TryAdvanceCameraRig` advances a plain `CameraRigState`: the
pivot through the exact critical spring (`PivotSmoothTimeSeconds`) and the orbit
look through exponential half-life damping with `SlerpShortest`
(`LookHalfLifeSeconds`, normally zero for aiming). Orthographic follow uses the
same pivot spring. A new state, a different binding or a changed
`CameraTargetSample::DiscontinuityRevision` (teleport) snaps the history. A zero
delta advances nothing. Both kernels are documented in
[dynamics kernels](../development/dynamics-kernels.md#presentation-damping-kernels).

```cpp
#include <ludus/gameplay/camera/director.hpp>

using namespace ludus::gameplay::camera;
CameraDirector director; // one per logical output; TryConfigure sets its OutputId
const CameraRigRequest explore
{
    .Definition =
    {
        .Recipe = CameraRecipe::Orbit,
        .Lens = { .Projection = CameraProjection::PerspectiveInfinite, .VerticalFov = 1, .NearPlane = 0.1F },
        .Orbit = { .PivotOffset = {0, 1.5F, 0}, .ArmLength = 6 },
        .Damping = { .PivotSmoothTimeSeconds = 0.15F },
    },
    .BindingId = playerBinding,
    .Transition = { .DurationSeconds = 0.4F, .Path = CameraBlendPath::AroundPivot },
};
director.SetBaseRig(explore);           // aiming would AcquireOverride a closer shoulder rig
const CameraTargetSample targets[] = {{ .Position = playerChest, .BindingId = playerBinding }};
CameraSample sample;
CameraDirectorTrace trace;
if (director.TryUpdate({ .PreviousTick = previous, .CurrentTick = current, .RenderAlpha = alpha,
                         .PresentationSequence = sequence, .DeltaSeconds = presentationSeconds,
                         .Control = controlView, .Targets = targets },
                       sample, &trace) == CameraStatus::Success)
{
    // Publish sample; reject renderer history when sample.DiscontinuityRevision changed.
}
```

**Selection.** The game sets a base rig and acquires overrides with a priority and
owner. An active override beats the base, higher priority wins, equal priority keeps
the incumbent, and otherwise the most recent acquisition wins. Re-sending an
identical request does not restart its blend. `CameraOverrideToken` carries the
output, slot and generation: releasing a released, retired or foreign token returns
`StaleHandle`, `RevokeOverridesOwnedBy` releases a destroyed owner's overrides, and
`Reset` revokes everything on world replacement. The director reserves
`MAX_CAMERA_OVERRIDES` (8) slots; a slot retires after
`MAX_CAMERA_OVERRIDE_GENERATION` acquisitions instead of wrapping. A new request
enters with its own `CameraTransition`; a rig revealed by a release enters with the
release's transition.

**Transitions.** A blend advances the previous rig and the new one, eases the
normalized time (linear or smoothstep), slerps orientation and interpolates the eye
linearly or `AroundPivot` (the eye's offset from the pivot is interpolated in camera
space, so a shared pivot keeps its place on screen). Set
`CameraTransition::Orientation` to `KeepHorizon` for world-up rigs: the default
`ShortestArc` slerp rolls the horizon by about 9° in a 1 s blend from a level orbit
view to a level view turned 2.1 rad and pitched 0.5 rad further down, while
`KeepHorizon` interpolates heading about world +Y, pitch and roll separately and
stays level. Lens magnification is linear in log projection scale. If the selection changes during a blend, the last published
sample becomes a frozen outgoing endpoint, so the new blend starts exactly from what
was shown; at most two rigs are ever evaluated. An outgoing rig that loses or
teleports its target also freezes. Changing projection kind or clip planes cannot
blend and cuts, as does a zero duration. C1 promises pose continuity at interruption,
not velocity continuity.

**Cuts and timing.** Each update consumes at most
`CameraDirectorSettings::MaximumDeltaSeconds` (0.1 s by default); a longer hitch is
clamped and the excess reported in `CameraDirectorTrace::DiscardedDeltaSeconds`. A
zero delta pauses blends and damping. Cuts re-prime histories and increment the
published `DiscontinuityRevision`, which the director owns; the trace's
`CameraCutReason` says why (first publication, request, zero duration, incompatible
lens, world revision, target teleport or recovery). Updates are transactional: a
failure (invalid input, no selection, a missing selected target) publishes nothing,
keeps pending requests, and makes the next accepted update a `Recovery` cut. On
target loss the game selects a validated fallback; the director never substitutes
the world origin.

The module tests cover control input at several tick rates, yaw wrapping, orbit
placement and pitch clamps, held-target damping at 30, 60, 120 and 240 Hz (equal to
1e-9), moving-target lag, look half-life, pause, teleports, selection and override
lifecycles, capacity and generation exhaustion, blends that complete together at
every rate, mid-blend reversal, projection cuts, hitches, target loss and transactional
failures. The installed SDK consumer (`tests/sdk_consumer/camera.cpp`) projects one
World target through the renderer's `BuildViewDescription` at the same four rates:
reversing an explore-to-inspect blend halfway moves the target by well under one
blend frame's motion (0.3 px against up to 8.7 px at 30 Hz on a 1280 x 720 view),
and overview (orthographic) to inspect (perspective) cuts both ways with an
incremented revision. No 3D player camera is visually validated by these checks.

C1 itself omits collision ([C2](#c2-runtime-and-usage)), effects and comfort (C3), dead zones, look-ahead,
auto-recentering, a first-person or free-flight recipe, trace rings and editor
director integration. Games choose their own pause, suspension and replay policy.

## C2 runtime and usage

C2 adds the query interface, boom and movement sweeps, the near-plane guard,
endpoint and region validation, and bounded recovery. The camera-side contract is
`collision.hpp`; the PhysicsCollision adapter is
`ludus/gameplay/camera/physics/collision_world_queries.hpp` in
`Ludus::GameplayCameraPhysics`. A rig opts in with
`CameraRigDefinition::Collision`; disabled parameters keep the C1 behavior.

```cpp
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/camera/physics/collision_world_queries.hpp>

using namespace ludus::gameplay::camera;
CameraRigRequest chase = explore; // the C1 orbit request
chase.Definition.Collision = { .IsEnabled = true, .MinimumBoomLength = 1,
                               .ShouldTryAlternateShoulder = true };
director.SetBaseRig(chase);
// After posing this presentation's colliders:
ludus::physics::collision::CollisionReadView view;
world.TryAcquireReadView(view);
const physics::CollisionWorldCameraQueries queries(view, { .IgnoredColliders = playerColliders }, sceneRevision);
frameInput.CollisionQueriesOrNull = &queries;
frameInput.ViewportAspect = drawableWidth / drawableHeight; // widest drawable of this output
const CameraStatus status = director.TryUpdate(frameInput, sample, &trace);
view.Release();
// QueryUnavailable or NoValidPose: nothing was published; select a fallback view.
```

**Query interface.** `CameraCollisionQueries` offers a sphere sweep (`Clear`,
`Hit` with the earliest fraction, normal and blocker identity, or
`StartedOverlapping`) and a sphere overlap, plus the snapshot's scene revision.
The game builds one adapter per update over an immutable snapshot and its filter,
which must exclude the followed bodies explicitly. Any failed, incomplete or
malformed answer makes the update fail with `QueryUnavailable`; it is never read
as clear. The solve reserves four queries per candidate and one for the held
pose. Only the desired shot can spend up to three additional sweeps on a detour,
for a total limit of 16 (`MAX_CAMERA_COLLISION_QUERIES`).

**Guard.** `TryComputeCameraGuardRadius` implements the near-plane radius above
from the final lens and the frame's `ViewportAspect`, adds `GuardMargin` and is
never smaller than `BodyRadius`. Orthographic lenses use their resolved visible
span. A collision rig without a finite positive aspect is invalid input.

**Solve.** During [presentation](frame-update.md#presentation-and-rendering),
the game's frame loop passes its presentation delta in seconds to
`CameraDirector::TryUpdate`. The director constrains the blended base with the
blended pivot as the boom anchor before publication. It tries the desired shot,
followed by the alternate shoulder and centered boom when enabled and the shot
has a shoulder offset.

1. The boom sweep from the anchor rejects a candidate whose anchor starts
   overlapping, and shortens it immediately at a hit, stopping
   `CAMERA_COLLISION_SKIN` short; a boom below `MinimumBoomLength` is rejected.
2. The same candidate recovers outward with `RecoveryHalfLifeSeconds` toward the
   freshly queried safe length. A partly compressed boom waits until the safe
   length grows by `RecoveryHysteresis`; a clear boom always recovers. A zero delta
   pauses recovery but never delays shortening.
3. Sweep from the previous eye to the proposed eye. On a hit, the desired shot
   tries one lateral waypoint by default. If that fails, stop just short of the
   hit when the anchor can reach the stop. If the stop loses that reach, take
   the boom eye as a cut. A blocker already covering the previous eye rules out
   continuous motion and still causes a cut.
4. Check the resulting eye and its movement against any authored region.
   An overlap test validates a candidate that passes the region checks.

If every candidate fails, the last safe eye is held (`HeldPose`) if it passes the
current region and overlap checks. Otherwise the update fails with `NoValidPose`.
Shortening toward the anchor keeps the anchor at the same image position and
preserves the C1 control aim. The first candidate accepted here is the base for
the optional [visibility stage](#target-visibility-and-scored-recovery).

**Movement detour.** The solver backs off from the proposed eye along the
movement by one guard radius, capped at half the movement. It offsets this
point along camera X toward the opposite shoulder (right for a centered shot)
by one guard diameter, capped at the movement length. This gives one waypoint
without a scene search. Both legs and the anchor-to-waypoint path must clear the
same body and near-plane guard. The waypoint must also respect the boom minimum,
region and final overlap check. The director publishes only the waypoint. The
next update solves again with the new shot and scene, so a clear second leg
never authorizes travel in a later snapshot.

A waypoint can briefly shift the subject off its intended screen position.
Orientation and the damped boom target stay unchanged. Set
`Collision.ShouldTryDetour = false` for the original stop-or-cut response and
13-query ceiling. Inspect `CameraDirectorTrace::Collision.Detour` to distinguish
a waypoint from a blocked leg, lost anchor reach, limit rejection, overlap or
an unattempted detour. A failed query still aborts the entire update.

**Rig region bounds.** Set `CameraRigDefinition::Collision.RegionBounds` on a rig
with collision enabled to confine the eye to an inclusive, world-axis-aligned
box. Set `IsEnabled` and supply finite double-precision `MinimumWorld` and
`MaximumWorld` corners in world units. The minimum must be at most the maximum
on each axis. Equal limits admit a plane, line or point. Rig validation reports
`InvalidInput` for nonfinite or inverted limits, including on disabled bounds.
The box constrains the eye center. The boom anchor and guard sphere may extend
outside it, while geometry still has to clear the usual sweeps and overlap.

The selected rig's region applies from the first blend update. The solver tests
the resulting eye after boom compression and movement resolution. With a
previous stable eye, both endpoints must be inside the box, which proves that
the straight movement segment stays inside. A cut that re-primes the solver
checks only the new endpoint. A candidate outside the box is rejected in the
same bounded search, with zero additional physics queries. If the last eye
lies outside the newly selected or edited region, it cannot be held. A failed
solve keeps the last publication and reports `NoValidPose`, so the game can
select a fallback or cut to an admissible eye. A later translation impulse that
would leave the region is suppressed by the director.

### Target visibility and scored recovery

A clear boom does not mean the target is visible: a crate under the boom can hide
the torso while the anchor stays in view. Enable
`CameraRigDefinition::Collision.Visibility` and supply up to four target regions
per update to measure this and let a clearer shoulder win. The stage is off by
default and needs collision enabled on the same rig.

```cpp
chase.Definition.Collision.ShouldTryAlternateShoulder = true;
chase.Definition.Collision.ShouldTryCenteredBoom = true;
chase.Definition.Collision.Visibility = { .IsEnabled = true, .TargetVisibleWeight = 0.75F };
director.SetBaseRig(chase);
// Every update, posed like the followed target and excluded from the query filter:
const CameraVisibilityTarget body[] = {
    { .CenterWorld = headWorld, .Radius = 0.13F, .Weight = 0.4F },
    { .CenterWorld = torsoWorld, .Radius = 0.3F, .Weight = 0.6F },
};
frameInput.VisibilityTargets = body;
director.TryUpdate(frameInput, sample, &trace);
const CameraVisibilityTrace& visibility = trace.Collision.Visibility;
```

**Measurement.** A region with a radius takes four thin casts, one to the area
centroid of each quadrant of the disc facing the eye. The quadrants are turned
22.5 degrees from the image axes, so a horizontal or vertical blocker edge crosses
one sample at a time. A region with zero radius takes one cast. Weights are relative
and `VisibleWeight` is the visible fraction of their sum. Samples outside the image
still count as visible; the composition component covers framing. The casts use the
collision adapter and its filter, so glass that stops the camera also hides the
target. `TryMeasureCameraVisibility` runs the same measurement from any eye.

**Choice.** The mandatory solve above accepts its base first. If the base reaches
`TargetVisibleWeight`, the stage ends there. Otherwise the remaining enabled
candidates go through the same boom, movement, region and overlap checks, and each
safe one gets a `CameraCandidateScore` with separate components:

| Component | Unit |
| --- | --- |
| `VisibleWeight` | Fraction of the total region weight |
| `CompositionError` | Image heights between the weighted target center and its place in the desired shot, at most 1 |
| `ControlDeviation` | Desired boom lengths from the controlled eye |
| `Travel` | Desired boom lengths from the last accepted eye |

`Cost` adds the components with the authored `Visibility.Costs`, charging visibility
only for weight missing below the target. The lowest cost wins and ties keep the
earlier candidate. The default costs mostly rank views that see equally much. Raise
the composition, deviation and travel costs to hold the controlled shot through a
larger loss. The controlled shot returns on the first update in which it reaches the
target again. There is no switch margin or dwell time yet
([#2623](https://github.com/The-Ludus-Project/Ludus/issues/2623)), so a choice can
move the eye by a full shoulder width in one update.

**Safety and capacity.** Visibility never overrides clearance. It cannot accept an
eye that failed a check, delay a boom shortening or introduce a cut. Its casts have
their own allowance, `Visibility.MaximumCasts` (at most 48,
`MAX_CAMERA_VISIBILITY_CASTS`), and never draw on the 16 mandatory queries. When the
allowance runs out, `Status` is `Exhausted`; when the adapter fails a cast or an
optional candidate's check, it is `Unavailable`. Both keep the best completely
measured candidate, or the base, and the update still succeeds. Unmeasured weight is
reported as `UnknownWeight` and never counts toward `IsTargetMet`. Malformed regions
are invalid input and fail the update like any other malformed target.

**Evidence.** `ludus_gameplay_camera_tests` compares the sample pattern with the
analytic coverage of a disc behind a sliding edge (largest error 0.16, against 0.5
for a center ray) and covers score components, every cast allowance from 0 to 24,
failed and malformed casts, unsafe alternates, held poses and director publication.
`ludus_gameplay_camera_physics_tests` replays the chase route with an occluder that
hides the torso and then the head, judged by a silhouette oracle built from the known
boxes. The installed SDK consumer repeats that route. See the
[measurements](camera-systems-gems-review.md#c2-target-visibility-probes).

### Publication and evidence

**Publication.** The constrained pose is published, captured by interrupted
blends and retained as the last safe eye. A collision cut increments the revision
with `CameraCutReason::CollisionCorrection`; every other cut re-primes the
collision history. Failures preserve the publication, requests and history, and
the next accepted update is a `Recovery` cut. `CameraDirectorTrace::Collision`
records the desired eye, guard radius, scene revision, candidate, safe and
accepted boom fractions, compression, movement, anchor-obstruction and cut flags,
the constraining blocker, the query count and the visibility stage.

**Evidence.** `ludus_gameplay_camera_tests` checks the solve against exact
half-space blockers: the guard against rotated near-plane corners for fields of
view from 0.3 to 3 rad and aspects from 0.5 to 3.5, immediate shortening, damped
and paused recovery, hysteresis, side walls at wide fields of view, starting
overlaps, held and rejected poses, candidate order, unavailable and malformed
queries, and transactional director publication. Region cases cover narrow
bounds, a boom shortened into the region by a blocker, infeasible bounds,
retained eyes outside changed bounds, blends and translation impulses. The native
fixture `ludus_gameplay_camera_physics_tests` runs the director through the adapter against
a PhysicsCollision world of boxes: a sliding door, an orbit past a thin pillar, an
obstructed and an enclosed anchor, and a 60 Hz chase route that rounds a left
corner between thin walls (corner tick 90). Every accepted tick is checked against
the known boxes with independent analytic distances: guard clearance, near-plane
corners, a clear path from the anchor and, for continuous publications, a clear
path from the previous eye. The installed SDK consumer repeats a wall and an
enclosed-anchor case through the exported targets.

The route replays a moving post that crosses the boom (1.5 m/s) with start times
derived from geometry so its nominal boom entry falls one tick before, at and after
the corner tick, plus a static post and an unobstructed control. Same-build replays
reproduce every accepted eye exactly. The original local response measured as follows.

| Variant | Constrained ticks | Collision cuts | Largest step | Ticks to regain control view |
| --- | --- | --- | --- | --- |
| Control (walls only) | none by a blocker | 0 | 0.55 m | — |
| Static post | 91–99 | 1 | 1.75 m | 1 |
| Moving post, entry 89 | 89–94 | 4 | 1.64 m | 5 |
| Moving post, entry 90 | 90–94 | 3 | 1.59 m | 5 |
| Moving post, entry 91 | 91–94 | 2 | 1.77 m | 5 |

"Regain" counts ticks after the post last constrained the eye until it is within
0.1 m of the control. With detours enabled the moving runs took 2, 0 and 0
cuts respectively and still regained the view within five ticks. No tick
failed in either mode. See the [detour experiment](camera-systems-gems-review.md#c2-bounded-movement-detour)
for the query costs, step sizes and short corridor comparison.

## C3 runtime and usage

The director applies composition to the blended nominal pose, constrains the
base against collision, measures the accepted framing, then applies a separate
presentation offset. The game continues to resolve aim during its fixed
simulation tick. The director trace exposes the effect-free camera as `Stable`.
The renderer receives `Published`. Follow damping, collision recovery and
interrupted blends use the stable state.

Resolve the group from the same interpolation pair and alpha used to draw the
World. Pass up to `MAX_CAMERA_FRAMING_TARGETS` bounding spheres and the physical
drawable aspect through `CameraFrameInput`. Set `CameraRigDefinition::Framing`
on a request. The camera keeps its nominal orientation, moves the view sideways
to place the weighted mean center at `Composition`, and retreats within
`MaximumDolly`. Only when the farthest retreat is too close does it widen the
lens, within the authored limit. A zero lens limit locks magnification. The trace reports conservative projected bounds
and residual in normalized top-left coordinates from the stable view. Clip
planes participate in fit. Collision still owns physical safety, so a valid
sample can report `FramingLimited`. The trace then names the cause in `Limit`
(authored dolly and lens limits, the far plane, or a collision correction) and
holds the projected bounds of each target in `TargetBounds`, so a tool can say
which target crosses which edge. `HasLostPriority` and `LostPriority` name the
highest priority that is not fully framed, also when collision moved the eye.
The fit uses bounds only. It does not consider
screen order or occlusion; see
[choosing between framed views](#choosing-between-framed-views).

To frame a combat group, give the followed target the highest `Priority`, and ease
each other target's `Weight` on the presentation clock:

```cpp
// enemy.Activation eases from 0 to 1 after the enemy joins, and back to 0 before it leaves.
targets[count++] =
{
    .CenterWorld = enemy.CenterWorld,
    .Radius = enemy.Radius,
    .Priority = 1,
    .Weight = enemy.Activation,
};
```

Submit the enemy until its weight reaches zero. With a 0.5 s smoothstep, an enemy
at the edge of the frame in the test fixture moves the eye by less than 15 units
and the followed target by less than 0.85 image sizes per second, at 30, 60, 120
and 240 Hz. The same enemy added at full weight moves them by 2.8 units and 0.2
image sizes in one frame at every rate.

Call `TryEditBaseRig` with a higher definition revision for a compatible live
edit. The selected request, damping history and clip planes are preserved. Use
the returned field group to explain rejected edits at their controls. The
Editor World viewport has a temporary **Camera composition…** window in the View
menu; see [the Editor window](#compose-a-shot-in-the-editor).

Issue impulses from the successful simulation tick's presentation outbox. Pass a
monotonically increasing event ID within each world revision to `AddImpulse`.
An admitted event is idempotent. The fixed slot capacity rejects excess events
without consuming their IDs. Effects decay from absolute presentation age
using a smooth envelope with an addressed cosmetic phase. Translation, camera
pitch/yaw and roll have independent comfort multipliers in `TrySetComfort`.
Rejected updates and zero-delta updates advance no effect age. If collision is
enabled, a translated effect gets a separate guard sweep and endpoint overlap.
A blocked or unavailable effect query suppresses the effect and keeps the
validated stable view. Rotation alone is covered by the same spherical guard.

### Choosing between framed views

`TryFitCameraFraming` in `framing_candidates.hpp` runs the director's framing
step on one nominal view. `TrySelectCameraFraming` runs it on up to
`MAX_CAMERA_FRAMING_CANDIDATES` nominal views, checks two optional requirements
and picks one view:

- **Screen order.** `CameraScreenOrder` asks for the first target left or right
  of the second. The line joining two targets divides the level views around
  them into two sides with opposite orders. `TryTurnFramingView` turns a view
  about the group; half a turn gives one representative of the other side.
- **Visibility.** `MinimumVisibleWeight` asks for a fraction of the
  [visibility regions](#target-visibility-and-scored-recovery) to be seen from
  the framed eye. Zero only measures it. Projected fit cannot supply this: a
  target behind a wall has the same bounds as one in the open.

An accepted incumbent stays, so small target motion does not change the side.
`OrderTolerance` lets the incumbent alone reverse the order slightly, which
keeps two targets that waver about a shared column from alternating sides. If
the incumbent fails, the first accepted view in list order wins and
`HasSwitched` asks for a cut. If no view is accepted, the incumbent remains as
a drawable fallback and its `Outcome` gives the reason: `FramingLimited`,
`OrderReversed`, `Occluded` or `VisibilityUnknown`.

Give the chosen nominal view to the director's base rig with `TryEditBaseRig`,
and call `RequestCut` after a switch. The director still owns transitions,
collision and effects. Selection casts rays for every view, so run it when a
shot starts or at a low rate, not for every frame. The game owns the list of
views. There is no search between them, and no view is preferred for being
centered or on a third.

### Comfort and follow trial

`CameraComfortTrial` in `comfort_trial.hpp` runs one fixed route for comparing
presentation settings. A target travels straight, turns a quarter turn at once
with no look input, receives a recorded quarter-turn look, performs one action
and then receives one camera-only impulse. Aim, action and target path depend
only on the completed 60 Hz tick. The settings under comparison are the comfort
multipliers, the follow lag (`Damping.PivotSmoothTimeSeconds`) and whether the
impulse plays.

The report contains the authoritative results, the largest displacement of the
target from its starting image position after the turn, the time after the turn
at which it was last outside the declared band, and any camera cut with its
cause. `Stop` ends a run and keeps the event that was in progress.

These values were measured with a five-unit arm, 0.9 rad vertical field of view,
three units per second, level pitch and a band of 0.05 image heights:

| Follow lag | Largest displacement (image heights) | Last outside the band |
|---|---|---|
| 0 s | 0.000 | never |
| 0.1 s | 0.057 | 1.63 s |
| 0.25 s | 0.150 | 1.87 s |
| 0.4 s | 0.242 | 1.92 s |

The recorded look starts 1.5 s after the turn. Until then the lagging camera
views the new travel direction from the side, so the target stays off its
framing point. The numbers describe this route and are not comfort limits.

#### Run a paired trial with a person

Nobody has run this trial yet, so no comfort benefit is claimed.
[Ludus#4520](https://github.com/The-Ludus-Project/Ludus/issues/4520)
tracks it. To run it:

1. Write down the display, its size and refresh rate, and the viewport size.
   Keep them for every run. Tell the participant that they can stop at any time,
   for any reason, with **Stop route**, **Close** or Escape.
2. Before every run, ask how they feel now and write down the answer. Ask the
   same question after the run. Compare each answer with the one before that
   run, not with a general threshold.
3. Include control runs: clear **Include the roll impulse** and keep the follow
   lag at 0.
4. Play the authored setting and the reduced setting in alternating order, for
   example A, B, B, A. Start the next participant with B. Change only roll
   strength in a comfort comparison, or only follow lag in a follow comparison.
5. After each run, also ask when and where the movement felt comfortable,
   disorienting or harder to follow. Record their words with the part of the
   route and the settings that the readout names.
6. If discomfort remains before the next run, wait or end the session. Mark a
   comparison without both runs as incomplete. Record a stop as a result, with
   the event in the readout. Do not average it away.
7. At the end, ask the participant to reduce the roll themselves. Record whether
   they find **Roll strength** without help.

#### Compare first adjustments with and without the named edge

Nobody has run this comparison yet either. It tests whether naming the subject,
the edge and one change leads an author to the right first adjustment.

1. Choose two subjects and set **Maximum dolly** to 0. Prepare a left case by
   lowering **Composition X** until the readout names the left edge, and a right
   case by raising it equally far from 0.5. Write down the settings of both.
   Both must have a change that makes them fit.
2. Prepare one more case that no single change can fit, for example
   **Composition X** at 0.101 in a tall viewport. It checks that the author
   understands the named limit.
3. In the runs without the cue, cover the readout. Keep the view and the other
   controls the same. Alternate which edge and which condition comes first.
4. Record the first field the author changes and whether it moves the shot
   toward fitting, how often they undo a change, the help they ask for, and
   whether the readout reports a fit at the end.
5. If authors already make the right first adjustment without the cue, record
   that result. It is a reason to simplify the readout.

### Compose a shot in the Editor

**View → Camera composition…** in a World viewport frames one or two objects of
the current World by their bounding spheres, at the current drawable aspect.
**Apply** validates the whole edit. A refused edit names the field and a usable
value, moves the keyboard focus there and keeps the last accepted camera.
**Close** restores the viewport's own camera; the World is never changed.

The readout states whether the group fits, and for a limited group which subject
crosses which edge, the limit that stopped the fit and the change that is known
to work: one field where that is enough, otherwise the fields to set together. It lists the projected bounds of each subject's sphere by name; a long
or flat subject draws smaller than its sphere. It reports
separately how much of each subject other meshes leave visible. Those rays test
mesh triangles; analytic surfaces, voxels and distance fields do not block them.

**Screen order** and **Minimum visible** compare the original view with views
turned to either side and the opposite side. Clear **Allow other sides of the
group** to keep the original view and see why it does not meet the shot.

![Four viewport images beside the composition window. A blue wall hides the green subject, a view from the side reveals it, the opposite side reverses the order, and a limited shot has the red subject across the left edge of the safe rectangle.](../development/images/camera-composition.png)

From top to bottom: the wall hides "Rival" although both subjects fit; screen
order and **Minimum visible** choose a side view that reveals it; the opposite
order; and a shot limited by a dolly of 0. The windows show the readouts of the
first and last.

**Play roll impulse** plays one effect at the chosen **Roll strength**.
**Run route** moves the first subject along the
[trial route](#comfort-and-follow-trial) in the viewport. A Sequencer preview
must be closed first, because both draw temporary transforms.

### C3 evidence

| Fixture | Checks |
|---|---|
| `composition_tests.cpp`, `framing_candidates_tests.cpp`, `comfort_trial_tests.cpp` in `modules/gameplay/camera/tests` | Projection from pose and lens alone, ray-traced coverage of each target, one side change for a half turn of wavering targets, drift after repeated impulses, and equal aim and action at 30, 60, 90 and 144 Hz |
| `framing_priority_tests.cpp` in `modules/gameplay/camera/tests` | The followed target inside the safe rectangle on an eight-target combat route with the lost priority named, every random group whose highest priority fits alone, admission and removal speed at 30, 60, 120 and 240 Hz, no jump along random weights and positions for three projections, a target crossing behind the eye, and collision precedence |
| `apps/editor/tests/camera_composition_tests.cpp` | Window edits in wide and tall viewports, refused and limited edits, the route, and silhouettes in rendered images against the readout |
| `tests/sdk_consumer/camera_composition.cpp` | The same shots and route through the installed SDK, projected by the installed renderer and cast against an installed collision world |

The rendered-image test ran on Mesa lavapipe. The
[paired trial](#run-a-paired-trial-with-a-person) and the
[first-adjustment comparison](#compare-first-adjustments-with-and-without-the-named-edge)
need people and are not done;
[Ludus#4520](https://github.com/The-Ludus-Project/Ludus/issues/4520)
tracks them.

C3 credits these sources for the ideas adapted here:

- Michael Gleicher and Andrew Witkin, ["Through-the-Lens Camera
  Control"](https://graphics.cs.wisc.edu/Papers/1992/GW92/camera.pdf), SIGGRAPH
  1992: state the shot as image-space goals. Ludus fits with bounded
  steps, without a constraint solver.
- Phil Wilkins, *Iterating on a Dynamic Camera System*, GDC 2011, slides 97-141:
  frame the lowest priority first and the highest last, ease each target in from
  the most important one, and keep targets in front of the camera. Ludus moves
  the eye instead of turning it, and also eases each target's share of the group
  center.
- Marc Christie and Jean-Marie Normand, "A Semantic Space Partitioning Approach
  to Virtual Camera Composition", *Computer Graphics Forum* 24(3), 2005,
  <https://doi.org/10.1111/j.1467-8659.2005.00849.x>: one representative view
  for each part of space with the same screen order.
- Shao-Kui Zhang et al., ["SceneViewer: Automating Residential Photography in
  Virtual Environments"](https://cg.cs.tsinghua.edu.cn/course/vis/Shao-Kui/SceneViewer.pdf),
  *IEEE TVCG* 29(12), Algorithm 3: measure what a
  candidate view sees separately from where targets project.
- Evan Todd, ["The Poor Man's 3D
  Camera"](https://etodd.io/2017/11/28/poor-mans-3d-camera/#ux): leave the
  player's look alone when travel changes suddenly.
- Marynel Vázquez and Aaron Steinfeld, "An Assisted Photography Framework to Help
  Visually Impaired Users Properly Aim a Camera", *ACM TOCHI* 21(5), 2014,
  <https://doi.org/10.1145/2651380>: name the subject, the edge and one
  adjustment.
- Tim Weissker, ["This Lecture Makes Me
  Sick"](https://www.tim-weissker.de/preprints/2026-ssq-lecture.pdf), *IEEE
  TVCG* 32(5): compare with a personal baseline and define the stop procedure
  before the trial.
- Hoh, Zhang and Dodgson, ["Rule-of-Thirds or Centered? A Study in Preference in
  Photo Composition"](https://fanglue.github.io/papers/AsiaPoster.pdf): compare one subject at both positions, with neither as a
  default.

## Decisions changed by the article review

The companion [Gems review](camera-systems-gems-review.md) records exact reading
scope and source limitations. These refinements are integrated above:

| Initial position | Final refinement |
| --- | --- |
| Collision as a final stage | Distinguish boom compression, traversal, endpoint overlap and visibility; reserve mandatory checks |
| Camera body radius | Derive a near-plane-enclosing guard from final lens/aspect; do not test only the eye |
| Optional analytic smoothing | Specify velocity state, response-time units and exact held-target equations; reject unsupported historical speed/stability promises |
| Capture nominal pose on blend interruption | Capture the visible constrained base before effects so an obstruction does not create a restart jump |
| Rail as a placement recipe | Separate time/distance domains, orientation/roll/lens tracks and cuts; do not infer C2 rotation from position |
| Renderer consumes camera values | Distinguish gameplay director from reusable RenderView extraction for shadows/reflections and renderer-owned dependencies |
| Stage trace and debugger access | Add an independent debug camera, culling inspection, checkpoint state and recorded-query replay |
| General camera-relative projection | Reuse existing reverse-Z frustum semantics and preserve inactive infinite far planes |

The request lifecycle, two-endpoint bound, temporal image identity, query-capacity
reservation and failure publication rules are Ludus engineering choices. The
review does not establish that any book specifies this complete architecture.

## Modern primary references and extension policy

Unity's [Cinemachine camera documentation](https://docs.unity3d.com/Packages/com.unity.cinemachine@3.1/manual/CinemachineCamera.html)
describes composition by position, rotation and noise components plus routing and
standby policies. Its [Brain documentation](https://docs.unity3d.com/Packages/com.unity.cinemachine@3.1/manual/CinemachineBrain.html)
documents selection/blending and update placement relative to target movement.
Those reinforce modular evaluation and explicit update ownership; Ludus uses
ordinary functions and game-owned policy rather than importing Unity's object model.

The [Cinemachine Deoccluder documentation](https://docs.unity3d.com/Packages/com.unity.cinemachine@3.1/manual/CinemachineDeoccluder.html)
separates visibility response, scoring and bounded effort. This informs optional
shot recovery; published hit-count suggestions are not Ludus budgets.
[Ryan Juckett's spring derivation](https://www.ryanjuckett.com/damped-springs/)
provides a modern primary cross-check of analytic stepping and shared coefficients.
The architecture's staged ownership, safety and failure contracts remain design
decisions rather than claims of measured superiority over those systems.

Defer a general rig graph, arbitrary dynamic plug-ins, neural camera director,
unrestricted camera pathfinding, GPU readback scoring, per-camera worker tasks,
and universally C2 gameplay blends until a concrete requirement and measurement
justify them. Add special capabilities through typed recipes/adapters and keep
the fixed evaluation order. The target is a camera whose result, cost and history
an engineer can explain from a single captured frame.
