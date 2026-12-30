# Skeletal animation architecture

Status: proposed architecture for Ludus, October 11, 2026, against checkout
`ab49fe8`. Repository capability descriptions below refer to that historical
snapshot; implementation must reconcile them with the current module contracts.
This proposal defines runtime and content contracts. Slices A0 to A5 are
implemented in `modules/animation` and, for skinning, the renderer; see
[A0 skeleton and pose foundation](#a0-skeleton-and-pose-foundation),
[A1 reference sampler and playback](#a1-reference-sampler-and-playback),
[A2 ACL cooker and runtime decoder](#a2-acl-cooker-and-runtime-decoder),
[A3 compiled pose plans](#a3-compiled-pose-plans),
[A4 native modifiers](#a4-native-modifiers) and
[A5 skinned character and demo](#a5-skinned-character-and-demo). The editor
can [edit the A5 take](#editing-the-a5-take). The
[Gems review](skeletal-animation-gems-review.md) records the initial design,
consulted chapters, and revisions incorporated here.
[World Demo](../examples/world-demo.md#player-melee-pose) (`ludus_world_demo`)
stages the active player’s compiled single-layer plan for 1/60 second in each fixed
`GameWorld::RunTick`. After Motion it evaluates the component pose so Gameplay
can read the weapon tip for that tick’s attack. The World publishes the player clock
only after Commit succeeds. Cosmetic sampling belongs in
[presentation](frame-update.md#presentation-and-rendering).

## Recommendation

Build a native C++23 animation runtime around immutable assets, small explicit
instance state, and a linear pose evaluation plan. Keep control updates separate
from pose evaluation. Control advances states, playback, synchronization, events,
and root motion at the simulation tick. Pose evaluation samples, blends, and
modifies joints at the rate the consumer requires. This separation is the most
valuable optimization boundary: reducing visual work must not change gameplay.

Use Animation Compression Library (ACL) as the preferred production codec,
subject to the integration and quality gates below. Own the skeleton, playback,
blending, state-tree semantics, extension boundary, and debugging experience.
Start with scalar kernels and an uncompressed reference sampler. Add SIMD and
jobs where representative measurements justify them. Keep GPU skinning in the
renderer. A native pose pipeline should work headlessly before a character can
be drawn.

Use a small hierarchy of animation states and a short ordered list of layers.
Offer a visual editor for these declarative assets when authors need it. Keep
arbitrary gameplay scripting, reflection dispatch, and script VMs outside pose
evaluation. Do not create Luduscript for animation. Games may use the providers
in the [gameplay language proposal](scripting.md) to select actions and fill typed
inputs; joint loops and numerical solvers remain native.

This is a production-oriented design with a path to contemporary locomotion and
character quality. Its optimization claims require measurements on Ludus content;
neither a novel algorithm nor a large feature list establishes a universal best
animation system.

| Concern | Selected default | Extension condition |
| --- | --- | --- |
| Pose representation | Parent-relative translation, unit quaternion, and scale | Component-space operations at explicit conversion points |
| Compression | Private ACL adapter and cooked quality profiles | Another codec must beat the same quality and workload gates |
| Playback | Explicit clip players and marker synchronization | Distance matching and motion matching for demanding locomotion |
| Blending | Normalized base blend, ordered masked overrides and local additives | Component-space rotation layers for a demonstrated aim requirement |
| Transitions | Crossfade baseline; inertialization for suitable visual transitions | Keep crossfades where outgoing authored motion must remain active |
| Control | Bounded hierarchical states with typed predicates | Small parallel regions for independent actions |
| IK | Analytic two-bone and aim; bounded long-chain solver | Coupled full-body solving for a concrete interaction |
| Execution | Serial reference, reused buffers, then coarse character jobs | GPU pose evaluation for measured crowds |
| Authoring | Versioned text assets and focused inspectors | Visual state/layer authoring over the same schema |

## Fit with Ludus

FoundationMath already defines right-handed coordinates, +Y up, column vectors,
Hamilton quaternions in `(x, y, z, w)` order, and parent-before-local composition.
Its `TransformTRS` is authoring data; `Affine3` composition retains shear. Use
those conventions without an animation-specific matrix or quaternion convention.
See [FoundationMath](../../modules/foundation/math/README.md).

FoundationMemory supplies fallible `AllocationDomain` allocation, Containers
supplies owned storage, and FoundationThreading supplies bounded CPU job graphs
with a serial path. Content already has catalog and file facilities. These are
useful boundaries, not evidence of an animation cooker or streaming system.
The current public RHI supports bounded fullscreen drawing; general mesh buffers,
skinning, and character rendering need their own graphics feature slice.

The [world](game-world.md) and [tick](frame-update.md) contracts keep gameplay
ownership explicit. Do not put animation behavior into the entity registry or
make the world depend on a humanoid controller. The game's animation integration
owns entity-to-instance bindings and the phase sequence.

Proposed targets follow the established public/include and private/src layout:

| Target and location | Owns | Dependencies and exclusions |
| --- | --- | --- |
| `Ludus::Animation`, `modules/animation/` | Skeleton/clip views, poses, control, evaluation, blending, generic constraints | Base, Math, Containers, Memory; private Logging/Profiling and codec adaptation. No World, RHI, physics scene, scripting VM, or Qt |
| `Ludus::AnimationContent`, `modules/animation/content/` | Validated cooked packages, asset generations and runtime bindings | Animation and Content. File acquisition and import remain outside evaluation |
| Animation cook tool | Import normalization, retargeting, clip preparation, compression, program compilation | Offline tooling and private importer/codec dependencies; not part of the runtime SDK |
| Game integration | Typed inputs, movement authority, scene queries, game modifiers, action policy | World/physics/game APIs and Animation |
| Renderer integration | Mesh skin bindings, palette upload, skinning, GPU retirement | Graphics/RHI and immutable animation outputs |
| Optional editor panels | Clip preview, masks, states, layers, rig constraints | Editor-side clients of the cooker and runtime; Qt remains outside Animation |

Keep this to two runtime libraries initially. State trees, layers, and IK are
sections of Animation, not independent plugin frameworks. Extract a target only
when a real consumer needs that dependency boundary.

Public headers expose Ludus types, light views, handles, statuses, and
non-template operations. ACL/RTM types and templates stay in private translation
units. No heavy public headers, exceptions, public `internal/` includes, or
dependency backedges into FoundationBase. Every fallible API returns a status;
hot-path APIs are `noexcept`. Native and browser implementations use the pinned
toolchains, including a serial browser execution path.

## Ownership and frame flow

```mermaid
flowchart LR
    Author[Clips rigs masks states] --> Cook[Validate and cook]
    Cook --> Assets[Immutable asset generation]
    Input[Typed game inputs] --> Control[Fixed tick control update]
    Assets --> Control
    Control --> Motion[Root motion request]
    Motion --> Motor[Game movement and physics]
    Control --> Plan[Selected pose plan]
    Assets --> Plan
    Plan --> Sample[Sample and decompress]
    Sample --> Blend[Base overrides additives transitions]
    Blend --> FK[Local to component transforms]
    Motor --> Query[Owned scene query results]
    Query --> Solve[IK and ordered game modifiers]
    FK --> Solve
    Solve --> Output[Pose curves sockets and bounds]
    Output --> Render[Renderer palette and skinning]
```

An asset generation owns skeletons, clips, masks, rigs, and programs. These remain
immutable and pinned while jobs use them. Each `AnimationInstance` owns its state
path, clip cursors, action/layer weights, transition history, contact state, and
solver continuity state. One instance has one mutable owner per phase.

Workers receive copied inputs, immutable views, exclusive state/output ranges,
and preallocated scratch. They return results; they do not call back into a mutable
world, an importer, a script VM, RHI, or a physics scene. The owner accepts results
in stable instance order after the lifetime fence. Asset release, instance removal,
and game-code unload happen after all readers finish.

Keep two output uses explicit:

- **Simulation output:** tick-stamped root motion, control events, and any
  required gameplay joints/sockets. Evaluate required joints every tick even
  when the mesh is invisible. Gameplay decides whether a pose-dependent collision
  or attachment is part of authoritative simulation.
- **Presentation output:** a pose and curves sampled at a specified presentation
  time, visual IK, deformation metadata, and renderer bounds. Evaluation can run
  less often, but cannot advance simulation state or deliver gameplay events.

For the baseline, keep previous/current completed simulation poses and blend
local transforms for rendering, then run FK. This follows the world's delayed
interpolation convention. A higher-quality character can evaluate the same
snapshot of the selected plan at its render time and solve visual contacts there.
That second path is read-only with respect to control and simulation history.
Record the chosen presentation policy so preview, captures, and debugging agree.

Each evaluation domain owns its history. A presentation evaluation can update
its own contact/transition history once for that presentation sample; it cannot
overwrite simulation solver state. An extra inspector read must use a snapshot
or scratch copy rather than advance either domain again.

The initial tick integration runs input/action decisions, animation control,
root-motion/motor application, required simulation pose and scene-query phases,
then gameplay socket/event consumption. Preflight authoritative assets and output
capacity before applying motion. Tag motion/event delivery with tick and activation
identity. A late critical failure faults the tick/session under the game policy;
it does not roll back already applied motor or external effects. Never retry a
partially applied tick as though nothing happened. Cosmetic pose failure can retain
the last valid output independently.

## Skeletons poses and bindings

### Skeleton asset

Cook a flat, depth-first, parent-before-child skeleton. Store the parent index,
exclusive subtree end, stable joint ID, rest local transform, and optional debug
name per joint. A synthetic identity root makes multi-root imports explicit.
Bound joint counts and use checked index conversions; a compact index width must
not silently limit future rigs. Imported names are authoring identifiers, not
runtime string lookups.

Include a skeleton compatibility identity covering joint IDs/order, hierarchy,
rest transforms, units, and conventions. A matching bone count is insufficient.
Separate a stable authoring identity from the revision/content hash. A clip binding
maps tracks to joints once, validates defaults, and records both generations.

Do not equate rest pose, mesh bind pose, additive reference pose, and retarget pose.
They have separate roles. Each mesh skin binding owns its palette-to-skeleton map
and inverse bind transforms, including any mesh-to-skeleton conversion. Modular
meshes may share a skeleton and pose without sharing inverse bind data.

### Local pose and component pose

Use a dense logical pose in skeleton joint order. Local values are translation,
unit rotation, and scale; component values are `Affine3` transforms. Publish a
readable scalar access interface. The evaluator may use a private array-of-structures
of SIMD-width structure-of-arrays blocks for contiguous joint work. Do not impose
one CPU instruction width on asset formats or game-facing APIs.

For joint `j`, with column-vector conventions:

```text
component[root] = ToAffine3(local[root])
component[j]    = Compose(component[parent[j]], ToAffine3(local[j]))
```

Keep local transforms canonical. Component transforms are derived caches with a
validity set, not independently editable persistent state. A modifier changes
local values and invalidates the affected subtree; dependent component reads
rebuild those joints first. Never decompose an arbitrary sheared component matrix
back to TRS as an implicit convenience operation.

Validate finite values, nonzero normalizable rotations, and the chosen scale
domain while importing/loading. Normalize rotations at controlled boundaries and
after blending. Begin with strictly positive scales; reject negative, zero, and
near-singular scales with an asset diagnostic. Nonuniform positive scale can be
supported for sampling, blending, affine FK, and matrix skinning. Rigid IK and
component rotation layers require an explicitly validated compatible chain;
otherwise report unsupported scale and keep its FK pose.

Pose identity includes skeleton generation, joint validity, evaluation time,
LOD plan, and coordinate space. Uncomputed lanes are never interpreted as current
joint values. Tail SIMD lanes have identity padding and are excluded from results.

### Subskeletal animation and masks

A subskeleton is a joint selection in one skeleton, not a second independently
animated skeleton. Author masks by subtree, named joint group, and explicit joint
weights. Cook them into weights, nonzero ranges, and any track selection needed
by the program. Feather weights across spine/shoulder boundaries to avoid abrupt
upper-body changes. Mask values and layer weights are finite and bounded.

Keep three sets distinct: joints a layer may **write**, joints the evaluation must
**sample**, and joints component-space operations must **read**. A hand-only local
additive may write only the hand. FK for that hand still needs its ancestors from
the base pose. IK also needs its chain, target frame, and any dependent sockets.
Union these requirements and cook an ancestor-closed FK set for each LOD plan;
do not automatically give ancestors a nonzero blend weight.

Initialize an override sample's missing tracks from the skeleton rest pose.
Initialize an additive sample's missing tracks from additive identity. An override
then applies only its authored mask; it must not erase unrelated joints. At lower
LODs, explicit mesh and rig remaps define retained joints, skin weights, sockets,
and disabled constraints. There is no unchecked assumption that the first N
joints are a valid LOD.

Guillaume Blanc's ozz-animation demonstrates full and partial blending through
the same pose operations with per-joint weights. Ludus adopts that common-kernel
idea and adds explicit sampling/FK dependency sets.
[Partial animation blending](https://guillaumeblanc.github.io/ozz-animation/samples/partial_blend/).

## Import cooking and decompression

### Cook pipeline

Keep editable source clips and cooker intermediates separate from runtime blobs:

1. Normalize coordinate conventions, meters, skeleton IDs, local transforms, and
   quaternion continuity. Validate hierarchy, durations, sample rates, and tracks.
2. Apply an explicit retarget profile when needed. Bake the result into the target
   skeleton for the normal shipping path.
3. Prepare clip semantics: loop boundaries, motion-root extraction, additive
   reference conversion, contact/sync markers, curves, and event channels.
4. Resample the authored curves at a quality-profile rate and check the resampling
   error against the original interpolation. Detect constant/default subtracks.
5. Compress with the selected codec and runtime-matching error metric. Preserve
   root trajectories and event metadata independently of pose compression.
6. Reconstruct through the actual runtime adapter, validate quality, and publish
   an immutable versioned package with the program's bindings and debug map.

Clip format metadata records skeleton identity, duration semantics, codec/version,
loop policy, additive convention/reference, root-motion policy, quality profile,
and cooker provenance. Serialized fields have explicit widths and byte order.
Validate counts, offsets, alignment, sizes, and bounds before entering a trusted
decoder; do not reinterpret arbitrary package bytes as codec objects.

Retarget profiles explicitly map source/target joints or chains, their reference
poses and axes, translation/length policy, twist distribution, and motion-root
scale. Matching joint names does not establish compatible rest orientations or
proportions. Convert reference-relative motion through the declared bases, bake
target local tracks, then validate target-space contacts and sockets. Recompute
additive deltas against the target reference and regenerate motion/contact metadata;
retargeting already prepared deltas without that information is insufficient.
Runtime retargeting for avatars/VR is a later producer with the same explicit
profile and per-instance state. Modular body parts using the same compatible
skeleton normally share its pose rather than retarget it every frame.

Use a few author-facing profiles such as Hero, Standard, and Crowd, with optional
important-joint overrides. Values are project measurements, not universal error
thresholds. Show the tradeoff as bytes, decode time, and error at selected joints,
contacts, and sockets. Cache import/retarget/resampling intermediates separately
from final packing so a quality adjustment does not repeat unrelated expensive
steps. Thanks to Søren Hannibal's compression chapter for this pipeline refinement;
see the [chapter review](skeletal-animation-gems-review.md#compression-and-cooking).

### Bake a step for a second rig

Use `ludus::animation::cook::TryRetargetStep` from
`<ludus/animation/cook/retarget.hpp>` for a clamped step with one planted
foot. The [Take 4](phone-performance-capture.md#delivery-plan) workflow
needs to transfer a step to a second build. This trial isolates its leg
motion using two original seven-joint rigs distributed with the SDK test.
The hand pin, recorded actor and interactive editing belong to Take 4.

1. Prepare the source and target skeletons in metres. Supply a source clip
   with planar travel and an explicit final key. Use unit scale and rotate
   the limbs about their rest joints. Only the pelvis may translate relative
   to rest.
2. Set the two compatibility fingerprints in `StepProfile`. Supply a source
   ID for every target joint in target order. Keep the same parents. The
   joint axes must correspond in their respective rest frames. The cooker
   computes `targetRest * (inverse(sourceRest) * sourceLocal)` for rotations,
   keeps target bone offsets and scales root travel and pelvis displacement
   once. Give the profile and output clip their own IDs and revisions.
3. Choose the target ankle, sole offset, inclusive key interval, knee
   direction and anchor in the initial trajectory frame. A new footprint
   can move along the floor to suit the target stride. It stays fixed
   throughout stance. Set `ShouldPlant` to false to measure direct transfer,
   then enable it and revise the profile to solve the hip, knee and ankle
   at each stance key. This solve holds the ankle at identity in world
   space (+Y up, +Z forward). It leaves the swing leg alone.
4. Keep the returned `RetargetedStep` with its source identity, fingerprint,
   profile revision and measured target contact. Play its ordinary
   `Motion` clip. On failure, the previous result remains playable. Check
   `StepDiagnostic` for the joint ID and key. Repair a duplicate mapping,
   move an unreachable anchor into range, or supply denser keys when the
   interpolated sole misses the anchor. The acceptance bound is 1 mm at
   each key and midpoint. There is no continuous-time guarantee.

#### Reproduce the transfer

With a matching installed native SDK and Clang toolchain, run from the checkout.
Only the optional preview needs Pillow (13.0.0 in the recorded run).

```bash
case_dir=tests/sdk_consumer/retarget
cmake -S "$case_dir" -B out/step -G Ninja -DCMAKE_PREFIX_PATH="$LUDUS_SDK" \
    -DCMAKE_CXX_COMPILER=clang++-23 -DCMAKE_BUILD_TYPE=Debug
cmake --build out/step
ctest --test-dir out/step --output-on-failure
python3 -B "$case_dir/check.py" out/step/ludus_retarget_step --preview out/step/preview
```

The source has two 0.50 m links per leg. The target uses 0.48 m thighs and
0.32 m shins. Target IDs 100–106 map to source IDs 1, 5, 6, 7, 2, 3, 4
because the two hip subtrees swap order. Source reference rotations are
identity. Target knees turn 0.20 rad about X in the reference pose, with
the inverse on the shin offset and ankle rotation. Travel changes from
0.320 to 0.288 m over one second. The target sole sits 80 mm below ankle
103 and plants at (0.100, 0, 0.144) m from the first through the last key.

![Side view of the basis transfer and corrected step at both endpoints and between two keys](../assets/characters/retarget-step.png)

Follow the notch on the turquoise foot against the orange floor mark.
The top row drifts right and the lower row holds the mark. The muted leg
swings forward. This offline preview projects the installed player's
sampled joints at 0, 15/32 and 1 s. The Editor's A5 preview loads its own
neutral character and does not open this test rig.

The native consumer compares playback with a scrub at all 33 times and
checks event 42 at 0.5 s. The Python check composes signed planar angles
independently, checks the trajectory, and locates the forward knee by
intersecting circles at all 17 keys, including both endpoints. The
remaining 16 samples check interpolation. A second cook with just the
two endpoints fails the midpoint check. Stale compatibility, a duplicate
mapping and an unreachable ankle also leave the accepted generation intact.

| Linux Clang 23 replay | Peak absolute height | Time over 1 mm | Peak slip from onset | Time over 1 mm |
| --- | ---: | ---: | ---: | ---: |
| Source | 0.063 mm | 0 s | 0.008 mm | 0 s |
| Direct basis transfer | 28.800 mm | 1 s | 32.000 mm | 0.981 s |
| Corrected | 0.066 mm | 0 s | 0.010 mm | 0 s |
| Raised by 40 mm | 40.000 mm | 1 s | 0.010 mm | 0 s |
| Shifted by 120 mm over one second | 0.066 mm | 0 s | 120.000 mm | 0.992 s |

Times use linear interpolation of threshold crossings between observations.
For this step, retain the correction because it meets both limits. For a
blind review show only the three lettered GIFs from the preview directory.
Collect the affected foot, type of defect and when it occurs before sharing
the measurements. These numerical results do not establish what reviewers
can see.

### Codec decision

ACL's uniform-sampling design compacts constant/default subtracks and arranges
sample data for predictable access. Its decoder exposes all-track and single-track
operations and a custom writer. Use that writer to emit the runtime's pose layout
without exposing RTM values. Pin a tested release/commit and matching cooker;
do not silently track the moving upstream branch.
[Uniform sampling](https://raw.githubusercontent.com/nfrechette/acl/develop/docs/algorithm_uniformly_sampled.md),
[decompression](https://raw.githubusercontent.com/nfrechette/acl/develop/docs/decompressing_a_track_list.md).

The codec adapter exposes a small operation: validated clip view, bounded local
sample time, requested joint/track set, explicit default values, output, and
caller-owned decoder scratch. Keep cursors/contexts private to a player or job;
generation changes force rebinding. Two instances never share a mutable decoder
context. Seek, reverse playback, and a clip switch are first-class operations.

ACL can omit a subtrack whose samples match a nonidentity default. Bind the
writer to the exact defaults used by the cooker, indexed by cooked output
track. Validate the track-to-joint map and default-pose identity with the clip
binding. Exercise both full-pose and single-track decode with a nonidentity
default and reject an incompatible binding before sampling.
[ACL 2.1.0 transform track description](https://github.com/nfrechette/acl/blob/414689d5cff4286a7898487a46dc5e48005d38da/includes/acl/core/track_desc.h#L94-L110).

Sparse requests do not guarantee sparse decode cost. Measure all-track decode,
single-track loops, range/block decode, and mask-aware output using the pinned
codec. Skipping a writer store may still read/decode the track. Select a dense
decode crossover from representative masks; do not build a second bespoke codec
just to claim every masked joint is free.

Keep an uncompressed reference format for fixtures and diagnostics. ozz-animation
is a credible alternative complete runtime and a useful layout/job reference.
If delivery constraints favor using it wholesale, evaluate that alternative
against the same contracts. Avoid shipping both ACL and ozz clip decoders by
default, or mixing opaque representations into every runtime operation.
[ozz runtime](https://guillaumeblanc.github.io/ozz-animation/documentation/animation_runtime/).

Integration must compile with exceptions disabled, use explicit allocation failure,
preserve licenses, and match native/Wasm behavior within documented tolerances.
Review ACL's floating-point control assumptions on every worker; CPU FP traps are
a separate issue from C++ exceptions. Do not change a thread's FP mode invisibly
inside unrelated game work.

### Admission and allocation

Thanks to Nicholas Frechette and the ACL contributors for the codec and its
integration interfaces. Review these two boundaries again for the version
selected in A2.

- **Clip admission.** ACL 2.1.0's `compressed_tracks::is_valid` checks alignment,
  tag, algorithm, version, and optionally a hash. It accepts no buffer extent,
  and the hash length comes from the blob itself. Validate the package span,
  alignment, and declared sizes before calling ACL. Admit blobs from a trusted
  cook path. Accept externally supplied ACL bytes only after bounded structural
  validation of the selected payload version, including the ranges the decoder
  reads. Test that a truncated header, an inconsistent declared size, or an
  out-of-range internal offset is rejected before decode, with the published
  generation preserved.
  [ACL 2.1.0 compressed track validation](https://github.com/nfrechette/acl/blob/414689d5cff4286a7898487a46dc5e48005d38da/includes/acl/core/impl/compressed_tracks.impl.h#L278-L324).
- **Cooker allocation.** ACL 2.1.0 writes to the allocated transform output
  buffer immediately. A fallible allocator that returns null cannot make that
  path recoverable. An in-process compressor needs verified allocation failure
  handling or a reservation that covers a proven bound on all codec allocations.
  With an isolated cook process, the caller can report failure and discard the
  candidate before publication. Keep fallible runtime preparation in Ludus and
  verify zero allocations during seek and decode.
  [ACL 2.1.0 transform output allocation](https://github.com/nfrechette/acl/blob/414689d5cff4286a7898487a46dc5e48005d38da/includes/acl/compression/impl/compress.transform.impl.h#L382-L389).

### Quality means reconstructed motion

Compare decoded and original component-space motion at important joints and
representative points away from joint origins. Include hands, toes, head/face,
weapon tips, and long descendant chains. Test slow idles, high angular speed,
contact windows, interpolated times, looping seams, and retargeted/additive clips.
Measure position, rotation, and temporal deviation where the content needs it.
Any finite sampling test is evidence at those samples, not a proof of a continuous
maximum error bound.

Use a cooker metric matching Ludus's affine composition when scale can produce
shear. ACL explicitly distinguishes its QVV and matrix-based metrics for this
reason. Additive error checks must use Ludus's actual additive equations and a
representative base pose. Similar labels in two libraries do not establish
compatible math.
[ACL error metrics](https://raw.githubusercontent.com/nfrechette/acl/develop/docs/error_metrics.md),
[additive conventions](https://raw.githubusercontent.com/nfrechette/acl/develop/docs/additive_clips.md).

Bill Budge's Gems chapter strengthens the policy: decompress the parent when
assessing child error, and evaluate significant points. Its offline compensation
algorithm is an optional experiment; do not apply it over ACL without evidence
that it improves the final hierarchy, interpolation, additive behavior, and size.
It does not guarantee that end-effector translation error disappears.

### Residency and failures

Start with fully resident validated clips and pinned package generations. Prefetch
likely action/transition clips before activation. A missing visual clip preserves
the last valid pose or selects a declared fallback; control exposes the miss and
uses its authored fallback policy. An authoritative root-motion action cannot
quietly switch to a stale visual trajectory: reject or defer its activation before
committing control.

Introduce streamed quality tiers only after the resident path is measured. Never
perform synchronous I/O in evaluation or a worker callback. Pin the residency
snapshot through evaluation and retire streamed data after readers finish. ACL
database support has its own stream-in/stream-out synchronization constraints;
adopt them through the content owner, not an ad hoc decoder cache.
[ACL database support](https://raw.githubusercontent.com/nfrechette/acl/develop/docs/database_support.md).

## Playback synchronization and events

Each clip player stores the asset generation, activation identity, bounded local
time, signed loop count, playback rate, previous interval boundary, and completion
state. Use `float64` for time accumulation and `uint64` for tick/activation
identities; narrow sample time only at the decoder boundary. Checked arithmetic
rejects overflow. Clip duration and endpoint behavior are asset semantics, not
derived casually from a sample count.

Support play, pause, stop, seek, rate change, reverse, one-shot, and looping.
Seeking has an explicit policy: scrub without events by default, or traverse an
interval intentionally. A static pose may have one sample and a separate authored
control duration; eventful zero-duration clips are rejected. Nonlooping clips clamp
and latch completion once. A loop records crossings rather than losing them through
a bare modulo.

For forward events, deliver timestamps in `(oldTime, newTime]`; reverse traversal
uses `[newTime, oldTime)` for events marked reversible. Split wraps into ordered
intervals. Loop-start events use the new cycle identity, and one-shot endpoint
events occur once. Loop assets canonicalize a marker at duration to a loop-start
marker at zero; they cannot independently fire both aliases. State-entry events
are separate from a timestamp-zero marker.
Each event has instance/activation/cycle/event identity so replay and filtering do
not duplicate a crossing. Bound traversals and event output; an authoritative
overflow rejects the candidate update without advancing its cursor. Cosmetic
overflow may drop with a counter under an explicit project policy.

Treat events as data, never arbitrary callbacks from a decompressor. The owner
delivers control events once after a successful control commit. Gameplay owns
damage, action cancellation, and authoritative timing in its action system;
visual clip notifies request sound, VFX, and contact presentation. If a game needs
authored attack windows, cook them into the action/control timeline that ticks
independently of visibility. Skipping a pose never suppresses a gameplay window.

Synchronize locomotion by named contact markers and fractional position between
compatible marker pairs. A group has one leader, selected with a stable priority
and hysteresis; followers map to their own marker intervals. Validate ordering,
marker compatibility, and acceptable rate ranges. Use normalized phase only as
an explicit fallback. Different durations do not imply compatible gait phases.
Leader changes transfer phase rather than restart players. Suppress duplicate
group cosmetic events; action layers can have their own event ownership.

Epic's sync-group documentation informs the leader/follower and marker concepts.
Ludus adds deterministic identity, leader hysteresis, bounded traversal, and
separate control-event ownership.
[Animation Sync Groups](https://dev.epicgames.com/documentation/en-us/unreal-engine/animation-sync-groups-in-unreal-engine).

## Blending and transition math

### Curves and metadata

Scalar curves use stable channel IDs and a cooked schema defining interpolation,
default, range, and composition: normalized base blend, ordered override, additive,
or an explicit reducer. Examples are morph weights, contact weights, and pose-driven
correctives. A mask applies to joints; curve routing is a separate channel selection.
Clamp only when the channel schema calls for it. Discrete tags, action permissions,
and event identities are stepped control data and never interpolated as scalars.
Curve evaluation shares playback time but must not turn a throttled visual curve
into an authoritative action signal.

### Base blends and override layers

LERP applies to translations and scale values. Rotations use hemisphere-corrected,
normalized quaternion interpolation; raw four-component LERP is not a rotation.
Use FoundationMath's `NlerpShortest` for the default pair blend and
`SlerpShortest` when constant angular speed is an authored requirement. Codec
sampling uses the codec's supported interpolation, and cooker checks must match
that interpolation rather than assume every path uses SLERP.

For an N-way base blend, normalize finite nonnegative weights per joint. Align
quaternion hemispheres to a stable reference, accumulate weighted components in
a defined input order, and normalize once. A near-zero sum falls back to the
reference/rest rotation and records a diagnostic. This normalized approximation
is suitable for normal pose mixing; it is not a unique rotation average for
widely separated orientations. Reject unsuitable blendspace content during
authoring review rather than conceal cancellation.

A base blend always produces a complete required local pose, filling zero-weight
joints from rest. Ordered override layer `L` computes
`a[j] = layerWeight * mask[j]` and blends current pose toward its sample by `a[j]`.
Later layers win according to their weights; layer order is part of the asset.
Do not normalize independent override weights across the whole layer stack.

Blendspaces initially support a 1D interval and a cooked 2D triangulation. Clamp
outside inputs to a defined boundary, reject degenerate cells, and compute
nonnegative barycentric weights. Compatible gait clips share sync phase.
Separate blend weights from playback-speed control; tune speed/rate limits
against measured stride behavior.

### Additive convention

Freeze one local additive convention, using Hamilton multiplication and column
vectors. Given an authored sample `(tA, qA, sA)` and reference `(tR, qR, sR)`:

```text
deltaT = tA - tR
deltaQ = inverse(qR) * qA
ratioS = sA / sR                      # componentwise; positive scales

w      = layerWeight * mask[j]         # initial supported range [0, 1]
tOut   = tBase + w * deltaT
qOut   = normalize(qBase * SlerpShortest(identity, deltaQ, w))
sOut   = sBase * LERP((1, 1, 1), ratioS, w)
```

At weight one on the reference pose this reconstructs the authored sample.
Identity is zero translation, identity rotation, and unit scale ratio. Ordered
additives compose in declared order; quaternion addition is not the operation.
Additive references are named and revisioned: a rest pose, explicit reference
frame, or a same-time reference clip. Framewise references are baked by the cooker.
Negative weights and extrapolation need a later explicit convention and tests;
do not pass them into APIs whose parameter range is `[0, 1]`.

This right-multiplied rotational delta is Ludus's chosen convention. Verify or
adapt the codec's additive error metric and representation explicitly; do not
assume ACL's additive modes have this multiplication order. Unsupported matching
requires a custom metric or a regular-track payload containing the prepared
deltas, not silently incorrect compression.

Component-space rotation layers are a separate operation. They require valid
base ancestors, define the delta's frame and multiplication side, and recover
local rotations using rigid parent rotations while retaining authored local
translations/scales. They do not pretend a sheared affine has an unambiguous
unit rotation. Enable them only on compatible rigs. Ordinary upper-body actions
use local overrides; recoil/breathing use local additives; aim may use an explicit
component rotation layer or native constraint.

### Crossfades and inertialization

Crossfades evaluate both selected source and destination plans during a bounded
interval. A duration of zero is an immediate switch. Limit active transition
branches; interrupted fades capture the current composed pose when necessary
instead of retaining an unbounded chain of old graphs. Source event and root-motion
ownership is declared independently of visual fade weights.

Add inertialization after the crossfade baseline is validated. It captures outgoing
pose/velocity history, switches to destination evaluation, and decays the visual
offset over a finite interval. David Bollo's GDC 2018 talk supplies the production
motivation and finite-duration transition approach.
[Inertialization](https://media.gdcvault.com/gdc2018/presentations/bollo_david_inertialization_high_performance.pdf).

Store history at the blend stage being inertialized, before IK; otherwise contact
corrections can be mistaken for authored motion. Translation and rotational
offsets have explicit spaces. Rotation history needs hemisphere continuity and
validated log/exp or equivalent axis-angle operations; FoundationMath does not
currently provide every needed kernel. Track actual time between history samples.
On teleport, seek, skeleton swap, insufficient history, or a large LOD/time gap,
reset or use the declared crossfade fallback. On interruption, capture the current
inertialized output and velocity. Root motion and event cursors never acquire an
inertial visual offset.

Inertialization can retire the source pose evaluator. An outgoing action's required
control/event work may still continue until its policy retires it. Transitions
that must preserve authored outgoing contacts may use crossfades or a specific
contact-aware transition. Neither technique makes arbitrary motion pairs look good.

## State trees layers and evaluation plans

The animation state tree selects pose producers. The game action system selects
intent and permission: an animation state named Attack does not authorize damage.
Keep animation states about motion, such as Grounded/Idle/Move, Airborne,
Traversal, and Ragdoll. Separate independent upper-body action control only when
the game needs it; do not create a combinatorial state for every weapon and gait.

Each active region has one root-to-leaf path. A state specifies a pose producer,
initial player settings, typed predicates, exit conditions, transition mode,
sync group, and root/event policy. Predicates read a typed input snapshot and
declared control state. They perform no world queries, allocations, arbitrary
script calls, or hidden side effects.

Freeze these semantics:

1. At tick start, snapshot prior state and current game inputs. Completion and
   elapsed-time predicates see the prior completed tick; same-tick action urgency
   comes through explicit game input.
2. Consider ancestor/global overrides before child-local transitions, then authored
   priority and stable transition ID. Select at most one transition per region.
3. Apply exits from leaf upward and entries downward once. Entry/exit behavior
   changes bounded animation state and emits data; no recursive transition cascade.
4. Compute layer activation, weights, and sync mappings. Advance each distinct
   participating player once for the tick, including a source player retained by
   a transition policy.
5. Produce root-motion and event candidates, then commit control once after capacity
   and asset availability checks. Pose evaluation consumes the committed selection.

No implicit history state, event feedback transition, or zero-time cycle in the
first version. Validate unreachable states, conflicting priorities, maximum active
players, and all transition targets. Parallel regions read the same inputs and
commit independently into a fixed composition order; one region cannot mutate
another while predicates are running.

A practical hero layer stack is:

| Order | Producer | Composition |
| --- | --- | --- |
| 1 | Locomotion state producer or motion matching | Complete base pose and one declared locomotion trajectory |
| 2 | Full-body action/traversal slot | Bounded override with explicit root ownership |
| 3 | Upper-body action slot | Feathered spine/arm override; ordinary root weight zero |
| 4 | Breathing/recoil and optional aim data | Ordered local additive or explicit component rotation operation |
| 5 | Transition smoothing at configured blend boundaries | One owner per boundary, before contacts |
| 6 | FK, physical pose input, contacts, aim/hand IK | Explicit dependent modifier order |
| 7 | Twist/correctives and game-specific final adjustments | Declared joint/curve writes and bounds expansion |

The stack is project data, not a universal mandatory order. For example, foot IK
must see the final pelvis adjustment, and hand IK must see the final aim/spine
rotation. The compiler validates those dependencies for the selected program.

For a running character reloading a rifle, locomotion samples synchronized gait
clips, the reload overrides its feathered upper-body mask, and recoil adds its
reference-relative delta. Movement comes from the motor. After final aim/spine
adjustments, the secondary hand targets the rifle socket; pelvis/feet use owned
ground results. Twist/corrective work follows the constraints it depends on.
One inspector shows the contributing clips, mask weights, and both hand/foot
residuals. Changing the reload clip does not change locomotion control or damage
permission.

Compile authored pose graphs into a bounded linear instruction list with explicit
buffer operands. Initial operations are Rest, Sample, BlendPair/BlendSpace,
OverrideMask, AddLocal, Inertialize, LocalToComponent, SolveConstraint, and
GameModifier. This is a closed set of native pose operations, not a general script
bytecode. The readable scalar executor uses a straightforward switch and function
calls. Keep opcode count small.

Compilation resolves IDs and masks, rejects cycles, validates spaces/bindings,
computes required joints and buffer liveness, and reserves scratch. Runtime control
chooses a bounded active plan; it does not allocate a graph every tick. Memoize a
shared Sample only when clip generation, player time, defaults, joint request, and
sample semantics all match. Sharing a sample does not advance a player twice.
Stateful operations have unique state slots and one advance per evaluation domain.

Retain a map from every compiled operation to its authored state/layer/node and
source location. Dumping the plan should produce a short readable list. Avoid
code generation, a JIT, general graph optimization passes, and per-joint virtual
node objects until a measurement demonstrates their need.

## Root motion and locomotion quality

Root motion is a motion request to the game motor, not a direct write to entity
transforms. Extract a designated motion root into a separate scale-free trajectory
at cook time, with explicit planar/full-3D policy. Remove the extracted component
from the visual pose exactly once; preserve pelvis bob, lean, and other residual
motion according to the extraction profile.

Normalize trajectory `R(0)` to identity and store its reference offset explicitly.
The moving root can be a child of the synthetic skeleton root; hierarchy structure
does not implicitly select locomotion authority.

For a single clip interval with rigid trajectory `R`, use
`delta = inverse(R(old)) * R(new)` in the declared character-local frame. Split
loop crossings and compose deltas in order; retain the full cycle transform for
multiple loops and reverse traversal. Rotation and translation do not generally
commute. Never subtract root positions across a modulo wrap. Keep the trajectory's
endpoint even when a pose codec removes a duplicated loop sample.
ACL's loop documentation identifies this endpoint issue.
[Looping playback](https://raw.githubusercontent.com/nfrechette/acl/develop/docs/handling_looping_playback.md).

Default ordinary locomotion to motor-driven displacement using actual velocity
for the animation input. Traversal/actions may switch to a declared root-motion
owner. A locomotion blend may blend translation deltas and quaternion rotation
deltas with documented weights each tick; this is a chosen approximation with
tests, not a mathematical blend of rigid trajectories. Full-body actions specify
whether they override locomotion root motion or crossfade that request. Upper-body
layers and additives contribute no root motion unless explicitly authored to do so.

The motor applies collision, navigation, and network policy, then returns accepted
displacement and final character transform. Animation uses those results for
contacts and warping. Blocked movement never gets silently added again through
the skeleton. Motion warping is bounded to an authored window and target, with
limits on displacement, rotation, and speed; an unreachable target reports failure
or selects a game fallback. Warping cannot bypass collision.
Epic's window/target model is a useful precedent.
[Motion Warping](https://dev.epicgames.com/documentation/en-us/unreal-engine/motion-warping-in-unreal-engine).

Add distance matching for starts/stops only with cooked monotonic distance
segments and explicit rate limits. Motion matching can later replace the base
locomotion producer: query a cooked feature database with desired trajectory,
current pose/velocity, tags, and contact state; return clip/time plus a transition
request. Normalize feature units, expose per-channel costs, use stable ties and
switch hysteresis, and retain a reference exhaustive search for validating an
accelerated search. The query's pose features use a defined pre-IK stage and timing;
they cannot depend cyclically on the pose being selected.

Motion matching is appropriate when content diversity makes a locomotion graph
hard to maintain. It does not replace action state, layering, compression, IK,
or game policy. It also requires a useful motion database and tools.
[Epic Motion Matching](https://dev.epicgames.com/documentation/en-us/unreal-engine/motion-matching-in-unreal-engine).
Learned Motion Matching demonstrates a more compact learned replacement, but
training, generalization, inference platforms, and debugging add separate product
costs. Keep learned/generative controllers behind the same producer boundary;
do not make them a baseline dependency.
[Daniel Holden and collaborators, Learned Motion Matching](https://www.theorangeduck.com/page/learned-motion-matching).

## IK contacts and game modifiers

### Solver contracts

Each rig constraint has stable identity, selected joints, reference frame, target
frame, weight, limits, preferred bend/twist, iteration cap, tolerance, and LOD
policy. World targets are converted using the accepted character transform.
Invalid or stale targets fade out under an explicit policy. The solver receives
validated pose data and produces local corrections plus a diagnostic result:
Reached, Limited, Unreachable, Degenerate, or UnsupportedScale; include residual
position/orientation error and iteration count. Invalid input is a failing API
status, distinct from a valid target that cannot be reached.

| Constraint | Default algorithm | Required behavior |
| --- | --- | --- |
| Arm/leg | Analytic two-bone | Pole/preferred bend, minimum and maximum reach, soft extension, optional stretch policy, end orientation |
| Head/eyes/weapon | Aim/look-at | Explicit forward/up axes and offset, swing/twist limits, distributed weights when using a chain |
| Longer free chain | Bounded FABRIK candidate | Preserve lengths, reconstruct rotations with preferred twist, apply constraints during iterations, report residual |
| Strongly restricted chain | Bounded CCD candidate | Project each update into allowed DOFs, retain continuity state, reject excessive per-step corrections |
| Coupled full body | Optional later solver | Joint ownership, multiple effectors, priorities and pelvis balance solved as a coupled problem |

Begin with two-bone and aim. Compare FABRIK and constrained CCD on the intended
long-chain rigs before selecting their shipping implementation; do not implement
every solver speculatively. FABRIK's position-based construction comes from
Andreas Aristidou and Joan Lasenby, *FABRIK: A fast, iterative solver for the
Inverse Kinematics problem*, Graphical Models 73 (2011), pp. 243-260,
[DOI](https://doi.org/10.1016/j.gmod.2011.05.003).
The [Gems review](skeletal-animation-gems-review.md#ik-and-joint-limits) explains
the constrained CCD and Jacobian alternatives and the limits of NCF IK.

Guard zero-length bones, coincident targets, straight/folded limbs, parallel pole
vectors, and near-180-degree rotations. Clamp inverse-trig inputs. A valid
unreachable target returns a bounded best effort, never NaNs or endless iteration.
Use current FK lengths for permitted animated offsets, with the rig's scale
restrictions. Author stretch explicitly with limits; default rigid limbs retain
their lengths.

Limits live in a cooked joint constraint frame. Use hinge limits for hinges and
swing/twist limits for ball joints. Quaternion storage does not make swing/twist
decomposition singularity-free: a 180-degree swing needs a defined fallback,
hemisphere policy, and tests. A simple circular swing limit can precede an
elliptical limit. If an ellipse uses radial projection, describe that approximation;
it is not nearest-point projection. Thanks to Gino van den Bergen's chapter for
this distinction and the explicit singular case.

Preserve small continuity state such as preferred pole, twist, contact anchor, and
clamp-side hysteresis. The incoming FK pose remains the desired authored pose;
do not replace it wholesale with last tick's solved pose. Rebase or invalidate
continuity state on teleport, seek, incompatible generation, and LOD change.
Temporal speed limits, when requested by the rig, use actual elapsed time and
report the resulting residual rather than pretend to reach the target.

Solve into reserved chain scratch, blend the correction by the constraint's
weight, and rebuild affected component transforms before a dependent constraint.
Two constraints writing shared joints require a declared order or a coupled
solver. Arbitrary independent parallel solves do not constitute full-body IK.
Guillaume Blanc's ozz IK documentation informs the local correction and dependent
FK boundary.
[Inverse kinematics](https://guillaumeblanc.github.io/ozz-animation/documentation/ik/).

### Foot and hand contacts

Contact management is a state machine around IK, not just a raycast plus solver.
Use authored contact windows/curves and actual motion to enter Planting, Planted,
and Releasing. Capture an anchor on the contacted surface; for a moving platform,
store platform identity/generation and its local anchor. Apply hysteresis, maximum
reach, weight ramps, and an explicit release condition. Compute pelvis adjustment
before both leg solves; compute final aim/spine before weapon-hand constraints.

The game integration prepares bounded ground/interaction queries, obtains owned
results, and labels their tick/age and coordinate origin. Reuse last-frame visual
queries only within a stated age/motion bound. Gameplay-critical contacts use
the simulation phase's required fresh results. Worker evaluation cannot issue
uncontrolled physics queries. Missing ground, disappearing platforms, network
correction, teleports, and actor scale changes reset or release contact state.

Foot orientation uses the selected contact normal and a bounded ankle adjustment.
Do not lock a foot indefinitely when the motor has carried its hip out of reach.
Hand targets for two-handed weapons come from a declared primary-hand/weapon
socket frame, then solve the secondary hand. Cycles between weapon and both hands
must be broken by that authority or solved explicitly.

### Game extension boundary

Expose native modifiers with a descriptor containing stage, joint/curve read and
write sets, component-space requirements, state bytes, scratch bytes, input schema,
and a `noexcept` function entry point. The function consumes typed copied game
inputs and owned query results. It cannot allocate, mutate the world, issue I/O,
call RHI, or change another instance. Use compile-time game composition initially;
add a versioned C-compatible function table only when live reload requires it.

Useful stages are BeforeConstraints, Constraints, AfterConstraints, and Extract.
The program lists modifiers in order; validate declared dependencies and include
their joints in every applicable LOD plan. Arbitrary external calls cannot be
rolled back. A modifier reports status before its candidate pose is published;
in development, verify its write set and finite outputs.

Examples include vehicle-hand placement, weapon alignment, stylized squash,
twist-bone distribution, corrective morph curves, facial controls, and game-specific
injury posture. A critical failure rejects simulation output; a visual failure
selects the declared pass-through/last-valid fallback and logs a bounded diagnostic.
Physical/ragdoll poses enter as owned snapshots before dependent IK; blending
back to animation is an explicit action with alignment and contact reset. A
physics adapter owns simulation and transform conversion, not the animation core.

In the other direction, an animated bone that carries a physics attachment, such
as a held rope, a grabbed prop or a ragdoll's pinned hand, drives a kinematic
body. The adapter evaluates that bone for the end of fixed tick T and submits it
as tick T's `KinematicTargetCommand` before the rigid step. A pose from tick
T - 1 makes every attached constraint trail by one tick, which shows on fast
motion. When control passes to a ragdoll, create its bodies at the tick T pose.
Seed each body's velocities with `TrySetBodyVelocity` from the T - 1 to T pose
change divided by the tick duration, so the motion continues without a pop.
Thanks to Brandon Moro, *Integrating Physics into a Modern Game Engine*,
GDC 2004, slides on attachment sequencing and ragdoll setup, for both
problems. Ludus orders the attachment within one fixed tick instead of running
a second simulation, and derives velocity from the last two evaluated poses
rather than a projected future pose.

## Jobs memory LOD and rendering

Reserve instance state, decoder scratch, live pose buffers, constraints, events,
and diagnostics at construction/program binding. The compiled plan publishes its
worst-case capacities, including crossfades and modifier scratch. Admission
failure leaves the active instance unchanged. Evaluation uses reserved storage
and no steady-state allocation. Avoid materializing every intermediate component
pose when only one final FK pass is required.

Optimize in this order: avoid unnecessary producers; cache exact duplicate samples;
remove constant/default track work; reduce required joints; reuse pose buffers;
measure codec access; batch kernels; then parallelize. Instrument each stage so
an expensive state tree, decoder, solver, or GPU upload cannot hide inside one
Animation marker.

Batch whole characters or ranges of similar cost into coarse jobs using the
existing FoundationThreading graph. Avoid a job per bone/node. Initially keep
control and movement on the owner, then parallelize pose evaluation. Later control
jobs may produce disjoint candidates; event/root publication still has one owner.
The existing job system admits one graph through Wait; integrate with that
contract instead of inventing a second scheduler. Browser worker count remains
zero until a separately validated browser threading feature exists.

LOD decisions have separate axes: control rate, pose rate, joint set, constraint
set, and rendering representation. Keep authoritative control rate unchanged.
Pin gameplay-required joints/constraints and root trajectories independent of
visibility. Visual policy can reduce pose rate and long-chain iterations, disable
face/finger/twist work, share compatible crowd poses, or use renderer impostors.
Use hysteresis and bounded recovery on reappearance; rebuild newly needed joints
and invalidate stale histories before publishing the larger pose.

A baked vertex-animation texture is a further rendering representation for distant
cosmetic crowds. Each frame stores vertex positions and normals that the vertex
shader reads by exact texel, without filtering. It needs no pose evaluation or
skinning, but it cannot blend clips and has no joints for sockets or contacts.
Its memory also grows with vertices times frames. Thanks to **Andrew Maximov**
(Naughty Dog), *The Technical Art of Uncharted 4*, SIGGRAPH 2016 Talks,
slides 124–126, crediting effects artists **Raymond Popka** and **Lauren
Simpson**. Uncharted 4 used this for particle crowds and distant animals.
Compare it in [A6](https://github.com/The-Ludus-Project/Ludus/issues/1182)
when a crowd workload is measured, against shared poses at the same visible
quality. [Talk page](https://advances.realtimerendering.com/other/2016/naughty_dog/index.html)

Sharing requires identical skeleton/program generations, sample times, parameters,
and relevant state. Shared locomotion results may precede per-character IK;
world-space contact/aim results cannot be shared merely because clips match.
Budget by significance and measured costs with a minimum service rate to prevent
starvation. Record decisions for replaying visual captures. Epic's allocator
provides a production example of significance-based throttling; Ludus restricts
adaptive decisions to presentation so runtime load cannot alter game rules.
[Animation Budget Allocator](https://dev.epicgames.com/documentation/en-us/unreal-engine/animation-budget-allocator-in-unreal-engine).

Publish a renderer snapshot with palette joints, current/previous transforms,
asset generation, origin, curves, and conservative bounds. Baseline skinning uses
linear-blend matrix palettes. Define spaces so, after mesh-space conversion,
`skin[j] = component[j] * inverseBind[j]`; apply character-to-world once in the
renderer. Verify the bind pose reconstructs the undeformed mesh. The renderer
owns GPU buffers and fence-based retirement; animation workers make no RHI calls.

Normals/tangents, nonuniform scale, maximum vertex influences, mesh LOD remapping,
and previous-pose motion vectors need explicit shader contracts and CPU oracles.
Reset motion-vector history on discontinuities. Expand cooked motion bounds for
permitted procedural reach and additives, or compute a conservative joint bound;
an underbounded pose can be culled before it ever gets a chance to update. Dual
quaternion skinning is an optional rigid-transform rendering feature with its own
quality tests; it is not a general replacement for affine scaled transforms.
GPU crowd poses/skin caches are later renderer optimizations after CPU and upload
costs are measured.

## Inspection capture and failure behavior

Every instance can explain its current pose without an editor. Inspect state path,
transition reason and duration, players/times/loop counts, sync leader and marker
phase, layer/mask weights, root request/accepted movement, active constraints,
targets/residuals, LOD, asset generations, and fallback decisions. Include tick
and presentation stamps so stale targets and frames are visible.

Provide a readable plan dump, single-tick stepping, silent scrub, operation bypass,
and a selected-joint inspector showing local/component transforms after each
stage. A bounded trace ring records inputs, selected states/operations, event
crossings, query identities/results, and diagnostics. Capture optional intermediate
poses for a selected character rather than every pose in the world.

Debug overlays draw skeletons, joint axes, masks, contact anchors, poles, limit
cones, targets, and root trajectories through render extraction. Logs use
`LUDUS_LOG_*`; profiling/capture failures cannot crash evaluation. Memory/capacity
high-water counters belong beside timings.

An offline repro contains build/content identity, the selected program and clip
generations, input/control history, accepted movement, query results, solver
history, LOD policy, and sample times. Run it headlessly through the same scalar
or optimized evaluator. Fixed ticks and stable merge order support same-build
reproduction; they do not promise bit-exact floating-point results across native,
Wasm, SIMD, GPU, and future compilers. Networking normally replicates gameplay
actions and authoritative motion, with clients reconstructing presentation. Any
pose-dependent rollback state must explicitly checkpoint players, events,
contacts, and solver history.

Reload builds a candidate generation, validates bindings/capacities, and publishes
at a safe boundary after jobs finish. Compatible state IDs may migrate through a
declared schema; changed skeleton order, additive reference, or solver layout
requires remapping/reset. Failure keeps the prior generation. Game modifier
callbacks must retire before code unload, following the existing
[live-reload contract](project-live-reload.md).

## Implementation and acceptance

The [phone performance capture roadmap](phone-performance-capture.md#delivery-plan)
extends this work with offline pose estimation and target-specific baking.
Its [motion transfer tests](phone-performance-capture.md#transfer-and-edit-motion)
measure foot and hand contacts on a second build.

Keep the public API small. Proposed operation families are validate/bind assets,
prepare an instance with declared capacities, prepare/commit control, evaluate a
pose into caller-owned output, extract required sockets, and inspect/capture state.
Views state their generation, space, validity, and borrowing lifetime. Bind/prepare
operations may allocate fallibly; evaluate may not. Failure preserves published
state/output, although private candidate scratch can change. Returned statuses
distinguish invalid asset/input, incompatible generation, capacity/residency failure,
and unsupported operation from the nonfatal solver outcomes above.

These are vertical slices; advanced quality work can proceed only on a measured,
inspectable baseline. A phase is complete when its fixtures and evidence exist.

| Slice | Deliverable | Acceptance |
| --- | --- | --- |
| A0 | Skeleton/pose vocabulary, scalar FK, package validation, headless inspector | Invalid hierarchy/IDs/scales rejected; rest/bind distinctions verified; affine composition matches Math; failure leaves published outputs unchanged |
| A1 | Reference sampler, clip players, events, root trajectory | Seek/reverse/large wraps/endpoints tested; control behaves identically with visible and invisible meshes; blocked root movement does not apply twice |
| A2 | ACL cooker/private decoder adapter | Exception-free native/Wasm build; size/decode/quality report against original and reference; clip admission, default-pose binding, and allocation behavior verified |
| A3 | Masks, blends, additives, state tree, compiled plans | Identity and reconstruction properties; deterministic transition selection; no duplicate player/event advancement; bounded buffers; author-node trace mapping |
| A4 | Two-bone/aim, contact manager, native game modifier | Singular and unreachable fixtures remain finite; continuity/reset behavior; shared-joint ordering; moving-platform release; declared write sets |
| A5 | Character renderer integration and vertical demo | Rest/bind skinning oracle, scale and LOD remaps, bounds and motion vectors; actual walk/run plus upper-body action, recoil, feet and two-hand interaction |
| A6 | SIMD, jobs, presentation LOD, inertialization | Scalar parity, serial/job parity, no steady allocation, transition storms and reappearance; quality/time/memory gates on representative target machines |
| A7 | Optional motion matching, long chains, full body, advanced authoring | Each justified by game/content need, measured against baseline, with its own debugging and fallback acceptance |

Meaningful tests include nonidentity additive references, multiple quaternion
hemispheres, hierarchy branches, mask/ancestor separation, same-count incompatible
skeletons, retargeted scale, contact-correction resets, transition interruption,
simultaneous actions, missing residency, event-capacity exhaustion, stale jobs,
and generation replacement while readers are active. Fuzz cooked loaders and
program validation; never fuzz a trusted codec on unchecked arbitrary memory.

Benchmark complete pipelines as well as kernels: hero rigs, many standard NPCs,
low-LOD crowds, sparse upper-body overlays, random/reverse seeks, synchronized
transition storms, active contacts, and cold caches. Record rig/clip/layer counts,
CPU/ISA/build identity, median and tail latency, critical-path time, resident bytes,
scratch/state per instance, and allocations. Measure GPU upload/skinning separately.
For capacity planning use `livePoseBuffers * paddedJointCount * poseStride` plus
decoder/solver/history storage; publish real values from the compiled plan.

Initial synthetic capacity fixtures can include 8 hero instances with 160 joints
and 6 active layers, 128 NPCs with 96 joints and 3 layers, and 1,024 crowd instances
with 32 joints and one producer. These are proposed test loads, not supported
capacity claims; add actual production rigs, sharing rates, and constraint counts.
Report pose update rate separately from the simulation tick rate.

Set acceptance budgets before optimization for the target game and hardware,
including CPU critical-path and total worker time, GPU cost, memory, and the
quality limits for that stated character workload. A compression ratio is
meaningless without its fidelity limit and decoder workload. Do not accept a
faster path that violates contact, timing, or numerical contracts.

Implementation must run warning-clean builds, unit tests, ASan/UBSan, format/tidy,
header/include and build-budget gates with the pinned native tools. Browser
acceptance uses the pinned web tools and actual supported browser execution.
SDK consumers and a new demo project must pass the repository's selectable
configure/build/test preset checks. This documentation-only proposal requires no
project repair or tool/dependency download.

### A0 skeleton and pose foundation

`Ludus::Animation` (`modules/animation`, public headers under
`ludus/animation/`) implements A0 as a native and browser library. It depends
only on FoundationBase, Containers, Hash and Math. Every fallible operation
returns `AnimationStatus` and is `noexcept`. Preparation allocates fallibly.
Pose edits, forward kinematics, skinning palettes and inspection never allocate.

Use it in this order:

1. Fill a `SkeletonPackage` with an authoring identity, `MetersPerUnit` and
   borrowed `SkeletonJointRecord`s. Then call `TryPrepareSkeleton`. A record
   holds the joint ID, parent index, exclusive subtree end and rest transform.
2. Call `TryPrepareLocalPose` and `TryPrepareComponentPose` for that skeleton.
   A new local pose holds the rest pose. Edit joints with `LocalPose::TrySetJoint`
   or restore them with `TryResetToRest`.
3. Call `TryEvaluateComponentPose` to run scalar forward kinematics.
4. Optionally, call `TryPrepareSkinBinding` with a mesh's palette and inverse
   bind transforms. Then call `TryComputeSkinningPalette` for the evaluated pose.
5. Call `TryInspectSkeleton` and `TryInspectJoint` to read the state headlessly.

`TryPrepareSkeleton` validates the package before it publishes anything. It
rejects these inputs:

- An empty package, a zero authoring identity, or nonpositive or nonfinite
  units. These return `InvalidArgument`.
- A hierarchy that is not one tree in depth-first, parent-before-child order,
  with joint 0 as the only root. A cooked subtree end that does not match the
  derived one is also rejected. These return `InvalidHierarchy`. Add an
  explicit synthetic identity root for a multi-root import.
- A zero or duplicated joint ID. These return `InvalidJointId`.
- A nonfinite translation or rotation, or a rotation whose squared norm is
  outside `JOINT_ROTATION_UNIT_TOLERANCE`. These return `InvalidTransform`.
  Accepted rotations are normalized in the owned copy only.
- A scale component outside `[MIN_JOINT_SCALE, MAX_JOINT_SCALE]`, which
  includes zero, negative and near-singular values. This returns
  `UnsupportedScale`. Positive nonuniform scale is supported.
- More joints than `SkeletonLimits::MaxJoints` (default 4,096). This returns
  `BudgetExceeded`.

`Skeleton::GetCompatibility` is an XXH3-128 fingerprint of a versioned
canonical byte layout. It covers units, joint order, IDs, hierarchy and
normalized rest transforms. It excludes the authoring identity and revision, so
a recook with the same structure stays compatible. Poses and skin bindings
record the fingerprint and reject other skeletons with `IncompatibleSkeleton`.
This includes a skeleton with the same joint count but a different hierarchy.

Forward kinematics computes `component[j] = Compose(component[parent[j]],
ToAffine3(local[j]))` in skeleton order with FoundationMath `Affine3`. Shear
from nonuniform parent scale is kept. Component transforms are never decomposed
back to TRS. A `ComponentPose` owns a published buffer and a private candidate
buffer. Evaluation writes the candidate and publishes it only when every joint is
finite. A failure (`OutOfRange`, `IncompatibleSkeleton` or an invalid input)
leaves the published transforms and source revision unchanged. Until the first
success, `GetJoints` is empty, so unevaluated values are never read as joints.

A skeleton's rest pose is not a mesh bind pose. A `SkinBinding` belongs to a
mesh. It maps palette entries to skeleton joints by stable ID and owns that
mesh's inverse bind transforms, including any mesh-to-skeleton unit conversion.
Modular meshes can share a skeleton with different inverse bind data. The
palette oracle is `Compose(component[joint], inverseBind)`. It is identity at
the mesh bind pose, but not at a rest pose that differs from that bind pose. It
computes and checks every entry before it writes the caller's palette.

`JointInspection` copies one joint's index, ID, parent, depth, child count,
subtree end, rest value and current local value. When a component pose is
evaluated, it also copies the component transform and the local revision it
came from. `IsComponentCurrent` shows whether that pose is stale. Inspection only
reads, so it cannot advance pose history.

The fixtures in `modules/animation/tests` cover these cases:

- Each rejection class above.
- Rest and bind distinctions in a branching hierarchy (an A-pose rest and a
  T-pose bind), and a second modular binding.
- Forward kinematics on a four-joint chain with nonuniform scale. The fixture
  checks bitwise equality with FoundationMath composition, compares against
  `Matrix4` products and requires a measurable shear.
- Overflow, incompatible inputs and unprepared inputs, each of which preserves
  published output.

`ludus_animation_allocation_tests` fails each preparation allocation in turn.
It verifies that the previous generation survives each failure and that the
evaluation paths allocate nothing.

A0 limits:

- The package is an in-memory cooked record view. A2 serializes compressed pose
  tracks (LACL). A serialized skeleton package, `Ludus::AnimationContent`, a cook
  command and debug joint names remain cook-pipeline work.
- Component validity covers the whole pose. Subtree invalidation comes with
  modifiers (A3 and A4).
- Clips, sampling and time stamps begin in A1.

### A1 reference sampler and playback

A1 adds uncompressed reference clips, clip players, timeline events and root
trajectories to `Ludus::Animation` (`clip.hpp` and `clip_player.hpp`). It keeps
A0's rules: every fallible operation returns `AnimationStatus` and is
`noexcept`, preparation allocates fallibly, and sampling, activation, advances
and seeks never allocate.

Use it in this order:

1. Fill a `ClipPackage` and call `TryPrepareClip` with the skeleton its tracks
   name. The package holds the duration, the sample rate and count, the wrap
   mode, one parent-local track per animated joint (sample-major), events and an
   optional extracted root trajectory.
2. Call `TryActivateClipPlayer` with an instance identity, an activation
   identity, a start time and a signed rate.
3. Each simulation tick, call `TryAdvanceClipPlayer` with the step and a
   caller-owned `ClipEvent` buffer. Deliver the returned events, then hand
   `RootDelta` to the game motor.
4. Only when the character is visible, call `TrySampleClip` at the player's
   `GetTimeSeconds` to write the local pose. Then run A0 forward kinematics.
5. Use `TrySeekClipPlayer` to scrub, which delivers no events or root motion,
   or to traverse an interval intentionally. A traverse lands exactly on its
   target and completes a clamped clip only when the target is the endpoint. On
   a loop, a seek to the duration under either policy enters the next cycle.

**Clip timeline.** The duration is an authored asset value, separate from the
sample count. Sample `i` is at `i / SampleRateHertz` seconds. The last sample may
lie before the duration, where a cook dropped a duplicated loop endpoint. In that
gap a looping clip interpolates towards sample 0 and a clamped clip holds its
last sample. A static pose can use one sample with a positive control duration.
`TryPrepareClip` rejects these inputs:

- A zero authoring identity, or a duration, rate or sample count that is
  nonfinite, nonpositive or beyond `MAX_CLIP_DURATION_SECONDS` or
  `MAX_CLIP_SAMPLE_RATE_HERTZ`. A last sample later than the duration, or view
  sizes that do not match the counts, are also rejected. These return
  `InvalidArgument`.
- A zero-duration clip that loops or has events (`InvalidArgument`).
- A track joint ID that the skeleton lacks or that two tracks share
  (`InvalidJointId`). Pose samples follow A0's local-value rules.
- An event with a zero or duplicated ID, a time outside `[0, duration]` or out
  of nondecreasing order (`InvalidArgument`).
- A trajectory whose first sample is not the identity, or a planar trajectory
  with a Y translation or a non-yaw rotation (`InvalidTransform`). When the last
  sample lies on the duration, `RootEnd` must equal it.
- Track, sample or event counts above `ClipLimits` (`BudgetExceeded`).

**Reference sampler.** `TrySampleClip` interpolates translation and scale
linearly and rotation with FoundationMath `SlerpShortest`. Untracked joints
receive their skeleton rest value. It computes and validates every joint before
writing, then increments the pose revision once. It reads only the clip, so
skipping it cannot change control state.

**Player state.** A `ClipPlayer` stores the clip fingerprint, the instance and
activation identities, the `float64` cycle-local time, the signed `int64` cycle,
the rate, the previous interval boundary and the completion latch. It owns no
allocation and holds no clip reference. A player rejects a clip with a different
fingerprint (`IncompatibleClip`). The fingerprint is XXH3-128 over the clip
content and the skeleton compatibility identity, excluding the authoring
identity, so an identical recook keeps players valid.

**Events.** An advance covers `rate * deltaSeconds` of timeline:

- Forward traversal delivers events in `(old, new]`. Reverse traversal delivers
  events marked reversible in `[new, old)`.
- A loop crossing splits into per-cycle intervals, delivered in order. Each
  `ClipEvent` carries instance, activation, cycle and event identity, so a
  loop-start event uses the new cycle and a replayed crossing is recognizable.
- A looping clip stores an event authored at the duration as a loop-start event
  at zero, so the two aliases cannot both fire. Activation is not a traversal and
  fires no time-zero event.
- A clamped clip stops at the endpoint it reaches. It fires its endpoint event
  once, latches completion and reports `HasCompleted` on that step only. Later
  advances succeed without motion; a seek clears the latch.

Events are counted before any is written. When they do not fit the buffer, the
advance returns `EventCapacityExceeded` without moving the cursor, so no crossing
is lost. Full cycles are counted arithmetically, and an event-free loop crosses
any number of cycles in constant time. A traversal of more than
`MAX_CLIP_TRAVERSAL_CYCLES` (2^52) cycles, or a step whose timeline delta is not
finite, returns `OutOfRange`.

**Root motion.** `RootDelta` is a request to the game motor, in the
character-local frame at the start of the interval:
`inverse(R(old)) * RootEnd^cycles * R(new)`. It is composed in `float64` with
repeated squaring for many cycles and rounded once. Positions are never
subtracted across a wrap. A planar trajectory's delta is planar exactly. The
delta depends only on the traversed timeline interval, so motion the motor
rejected is never requested again. The cooked visual pose excludes the
trajectory, so the skeleton cannot re-add it. Apply an accepted delta with
`TryComposeRootTransforms`.

The fixtures in `modules/animation/tests` cover these cases:

- Each rejection class, endpoint canonicalization and fingerprint identity.
- Sampler interpolation, untracked joints, both endpoint-gap policies and
  rejected times or skeletons that leave the pose unchanged.
- Forward and reverse half-open intervals, exact endpoints and the once-only
  completion latch. A 1,001-cycle wrap delivers 4,003 ordered events, or is
  rejected unchanged with one slot fewer. A billion event-free cycles and
  overflow rejection are also covered.
- Scrub and traverse seeks, pause, rate changes, stop and a mismatched clip.
- A visible and an invisible player in lockstep across direction changes,
  with identical state, events and root deltas.
- A square walk whose two-cycle delta is `(1, 0, 1)`, not `(0, 0, 2)`. Per-tick
  deltas compose to the whole-interval delta, and reverse playback requests the
  inverse motion.
- A motor that blocks at a wall: each request covers one tick, the visual root
  never passes the wall, and the first unblocked request is one tick of motion.

`ludus_animation_allocation_tests` fails each clip preparation allocation in
turn, and verifies that sampling, activation, advances and seeks allocate
nothing.

A1 limits:

- Clips are in-memory reference packages. A2 adds compressed pose tracks and
  their default-pose binding; events and trajectories stay in the reference clip.
- One player drives one clip. A3 composes players into layers. Sync groups and
  marker-based phase matching remain future work. Event overflow rejects the step. A cosmetic
  drop-with-counter policy needs a project setting first.
- The trajectory is cooked input. Extraction from a motion-root joint belongs
  to the cook pipeline. Motion warping and distance matching come later.

### A2 ACL cooker and runtime decoder

A2 compresses clip pose tracks with Animation Compression Library (ACL) and
decodes them inside `Ludus::Animation`. Three targets share the work:

| Target | Role |
| --- | --- |
| `Ludus::AnimationFormat` (`modules/animation/format`) | Header-only LACL package contract, owned by neither cooker nor runtime |
| `Ludus::AnimationCook` (`modules/animation/cook`) | Offline compressor: reference `Clip` to LACL bytes |
| `Ludus::Animation` (`compressed_clip.hpp`) | Package admission and the private ACL decoder adapter |

Use it in this order:

1. Prepare a reference clip with `TryPrepareClip`, as in A1.
2. In a cook process, call `cook::TryCookCompressedClip` to produce an LACL
   package.
3. At load, call `TryPrepareCompressedClip` with the package bytes and the
   skeleton. It validates the bytes and publishes an immutable
   `CompressedClip`.
4. Give each caller its own `CompressedClipDecoder` from
   `TryPrepareCompressedClipDecoder`. Two instances never share a decoder.
5. When the character is visible, call `CompressedClipDecoder::TrySampleClip`
   at the player's time, or `TrySampleJoint` for one joint. Then run A0 forward
   kinematics.

The package holds only pose tracks. Events and the root trajectory stay in a
control `Clip`, which may have zero pose tracks. `ClipPlayer` advances that clip
exactly as in A1, so skipping visual decode cannot change control state.

**Pinned codec.** ACL 2.1.0 (commit `414689d`) and the Realtime Math (RTM)
2.2.0 commit it pins (`d7982f2`) are vendored under `third_party/acl` and
`third_party/rtm`. Each `SOURCE-LOCK.json` records the archive and a SHA-256
for every file. CMake verifies every file offline and rejects a header the lock
does not list. ACL's `includes/acl/io` directory (SJSON clip I/O) is omitted.
Both libraries are header-only and private: no ACL or RTM type reaches an
installed header, and their licenses are installed with the SDK. ACL assertions
stay compiled out, because the adapters validate every input first. The decoder
compiles only transform tracks, drop-W variable rotations, variable
translations and scales, and exactly the ACL 2.1.0 payload version. It leaves
the thread's floating-point environment untouched.

**LACL package.** A package is little-endian:

1. A 104-byte header: magic, format and codec versions, the skeleton
   compatibility identity, the source clip fingerprint, the clip identity and
   timeline, and the recorded cook settings.
2. One 48-byte record per output track: the joint identity and the exact ACL
   default value.
3. Zero padding to 16 bytes, then the ACL payload, which ends the package.

`ludus/animation/format/compressed_clip.h` documents every field.

**Admission.** `TryPrepareCompressedClip` checks the borrowed bytes before it
copies anything or calls ACL. It rejects these inputs:

- A short or oversized package, a wrong magic or version, nonzero reserved
  bytes, or a payload that does not end the package exactly
  (`MalformedPackage`; oversized is `BudgetExceeded`).
- An invalid timeline under A1's rules (`InvalidArgument`).
- A different skeleton (`IncompatibleSkeleton`).
- A track that names an absent or repeated joint (`InvalidJointId`).
- A track default that differs from that joint's rest value in any bit
  (`IncompatibleSkeleton`). ACL omits a subtrack whose samples equal its
  default, so a different default would decode wrong values.
- An ACL payload that is not exactly what ACL 2.1.0's writer produces for these
  settings (`MalformedPackage`).

ACL's own `compressed_tracks::is_valid` bounds no internal offset. The Ludus
check recomputes the writer's layout from the header counts and the packed
sub-track types. Every region offset, segment header, per-track bit rate,
segment size and the trailing load padding must match it. The decoder's
approximate segment search is also simulated for every key frame. The tests
cover every truncation and changed declared sizes. They move internal offsets
out of range with the payload hash recomputed. They also flip each byte of the
headers, tables and clip ranges, with a valid hash, three ways. Every change is
rejected or keeps the layout and decodes inside the buffer. A failure preserves
the published generation.

**Sampling.** The decoder maps time like the reference sampler:

- Before the last sample, both use the same time, narrowed to `float32` at the
  decoder boundary.
- In an endpoint gap, a looping clip interpolates towards sample 0 through
  ACL's wrap policy, and a clamped clip holds its last sample.

ACL interpolates rotations with normalized linear interpolation. The
reference uses `SlerpShortest`, and the measured error includes that
difference. A custom ACL track writer stores each output track in the
decoder's scratch and supplies the cooked default by output track. Untracked
joints receive their rest value. Every decoded track is validated before the
pose changes. Single-track decode uses ACL's scalar path and full-pose decode
its four-lane path. They agree within `1e-6` per component; the tests saw at
most `6e-8`.

**Allocation.** Package and decoder preparation allocate fallibly. Seeking,
sequential playback, single-track decode and rebinding a decoder to another
clip allocate nothing. `ludus_animation_allocation_tests` verifies both. ACL
2.1.0's compressor writes through its allocations without checking them, so the
cooker stops its process with `LUDUS_FATAL` when a codec allocation fails. Run
cooks in an isolated process and discard the candidate on failure. The cooker
allocates its own output fallibly.

**Cooker.** Every skeleton joint enters ACL's hierarchy, so the error metric
sees each tracked joint's ancestors. Untracked joints hold their rest value and
are stripped from the output. Output tracks keep the clip's track order. Each
track's ACL default is its joint's rest value. The error metric is affine
(ACL's matrix 3x4 metric, which keeps shear) whenever a rest or sampled scale is
nonuniform, and rigid otherwise. Loop optimization and keyframe stripping are
off, so every authored sample time survives. The cooker admits its own package
through `TryPrepareCompressedClip` before it returns it. The defaults are
0.1 mm precision at a 3 cm virtual shell with ACL's Medium level. Distances are
in meters and are converted with `Skeleton::GetMetersPerUnit`.

#### A2 qualification

`ludus_animation_codec_qualification_tests` cooks four clips on one rig. The
rig has 12 joints, including a hand socket and a toe, in meters. Every clip
lasts 4 s, at 60 Hz (241 samples), with 11 tracks:

- **Active:** sustained 2 Hz articulated motion.
- **Mostly idle:** a 0.5 s swing between two exact rest holds of 1.75 s.
- **Smooth:** 0.5 Hz sinusoidal rotation, translation and uniform scale.
- **Reversal:** the smooth clip's ranges as a triangle wave, with sharp
  reversals between keys.

The test probes 8 points per sample interval. It adds probes 1/960 to 1/120 s
on both sides of every hold boundary and reversal. The worst hand-socket and
toe error against the A1 reference must stay within 0.5 mm. The decoded point
velocity, by central difference over 1/960 s, must never point against the
reference where the reference moves faster than 5 cm/s. Its speed error must
stay within 0.5 m/s.

These rows use the default cook. They were measured on an Apple M5 in a macOS
Release build on one thread. The host was under heavy concurrent load (load
average above 40), and a second run varied individual timings up to 10x, so
treat timings as orders of magnitude. The uncompressed reference is 106,040
bytes per clip.

| Clip | Package bytes (ACL payload) | Cook ms | Full pose µs seek / sequential | Single track µs seek / sequential | Hand / toe error vs A1 (mm) | Hand / toe error vs authored (mm), A1 alone in brackets | Hand / toe speed error vs A1 (m/s) | Direction flips vs A1 |
| --- | ---: | ---: | --- | --- | --- | --- | --- | ---: |
| Active | 17,191 (16,551) | 8.8 | 0.63 / 0.61 | 0.18 / 0.14 | 0.096 / 0.095 | 4.06 / 7.13 (4.03 / 7.09) | 0.015 / 0.019 | 0 |
| Mostly idle | 5,723 (5,083) | 4.0 | 0.58 / 0.60 | 0.12 / 0.13 | 0.079 / 0.101 | 4.11 / 7.66 (4.10 / 7.67) | 0.015 / 0.017 | 0 |
| Smooth | 14,879 (14,239) | 14.5 | 0.74 / 0.72 | 0.17 / 0.13 | 0.095 / 0.089 | 0.29 / 0.48 (0.25 / 0.44) | 0.009 / 0.008 | 0 |
| Reversal | 14,967 (14,327) | 5.7 | 0.77 / 0.65 | 0.14 / 0.18 | 0.094 / 0.099 | 7.99 / 10.66 (7.99 / 10.65) | 0.007 / 0.009 | 0 |

Combined, the active and mostly idle clips cook to 22,914 bytes, 10.8% of their
212,080-byte reference. Unlike the mostly idle characters in Nicholas
Frechette's UE 4.15 test, the idle clip here is the cheaper one. ACL stores its
exact holds as default and constant subtracks, so it cooks to 33% of the active
clip. ACL's High level at the same 0.1 mm budget saves 120 bytes in total: 92
from the active clip and 28 from the idle one. That is 0.5%, the worst error
changes by about 0.01 mm, and cook time is similar, so the default stays
Medium. Choose project profiles from rows like these on the target content.

The reversal pair isolates sampling from compression. Against the A1 reference,
the codec adds at most 0.1 mm and never reverses a point's direction, on either
clip. Against the authored motion, the reversal clip is off by up to 10.7 mm,
with 8 reversed directions. The A1 reference already has that error before
compression: 60 Hz linear keys cannot place a reversal between two keys. More
codec work would not remove it; a higher authoring rate would. The same holds
for the speed error against the authored motion (up to 1.9 m/s at reversals).
The pinned ACL met its budget on every clip, so the nonuniform knot experiment
noted on the issue has no trigger yet.

The native suites run on macOS here and on Linux in CI. The Wasm path builds
`tests/sdk_consumer/animation_web` against the installed web SDK and runs it in
Node. It cooks, admits, plays sequentially, seeks and decodes single tracks
with exceptions disabled. The browser CI job runs it; it measures correctness,
not Wasm timing.

Thanks to Nicholas Frechette and the ACL contributors for the codec and its
documentation. These sources informed the qualification:

- Nicholas Frechette,
  [*Animation Compression Library: Unreal 4 Integration*](https://nfrechette.github.io/2017/10/05/acl_in_ue4/),
  section "The data". It motivates reporting clip rows before totals.
- Jason Goodhue,
  [*Velocity-based compression of 3D rotation, translation, and scale animations for AAA video games*](https://www.jp.square-enix.com/tech/library/pdf/Abstract_author_vers_20200817_SIGGRAPH2020_Goodhue.pdf),
  SIGGRAPH 2020 Talks, sections 2 to 6. It motivates the reversal pair.
- Hiroaki Mukai,
  [*Latent Nonuniform Splines for Animation Approximation*](https://www.jp.square-enix.com/tech/library/pdf/sa2012brief.pdf),
  SIGGRAPH Asia 2012 Technical Briefs, sections 2 and 3. It frames the
  untriggered knot experiment.

A2 limits:

- The admitted payload profile has no additive clips, no database or streaming,
  no keyframe stripping, no loop optimization and no ACL metadata.
- Settings are per clip. Per-joint precision overrides and named Hero,
  Standard and Crowd profiles come with project content.
- A serialized control clip (events and trajectory), `Ludus::AnimationContent`
  generations and a cook command remain cook-pipeline work. Masked and range
  decode crossovers still need measurements with representative masks.

### A3 compiled pose plans

Include `<ludus/animation/pose_plan.hpp>` and link `Ludus::Animation`.
Each `PosePlan` owns one playback instance. Give `TryCompile` a prepared
skeleton, an ordered array of A1 clips, and a `PoseProgram`. The in-memory
cook copies the settings, resolves parent and player IDs, expands masks and
samples any additive reference frames. Authoring views can then expire.
Keep the clips available for playback. The runtime checks their fingerprints
on each call. A failed cook leaves the previous plan usable. Inspect
`PoseDiagnostic.Field` and `Id` to repair the named record before retrying.

1. Declare players in clip order with unique nonzero instance IDs. Reusing a
   player shares its clock, events and sampled local pose. Use separate slots
   for independent activations of the same clip.
2. List parents before children. Give each leaf a stack of uniquely named
   layers. A normalized base group precedes ordered overrides and local
   additives. An empty base group starts from rest. An empty mask selects
   every joint. An explicit mask starts at zero and applies joint or subtree
   weights in order, so a later joint can refine a subtree. Additives use rest
   or a fixed time on a named player’s clip as the reference. A missing track
   has zero additive weight, even if that reference differs from rest.
   A track explicitly keyed at rest still contributes its delta.
3. Set the initial leaf and declare transitions. At tick start the first
   eligible ancestor wins, then the lowest numeric priority, then the lowest
   transition ID. An edge needs its boolean input and the minimum elapsed
   simulation time in its source state. Shared ancestors keep their elapsed
   time. A tick takes at most one edge. The compiler rejects missing targets,
   unreachable states and cycles composed of immediate edges without exit delays.
4. Call `TryStage(clips, flags, deltaSeconds)`. Read `GetCandidateOrNull()`
   for gameplay FK after success. Call `Commit()` once when the enclosing tick
   succeeds, then read `GetTrace()` for the path, exits, entries, player
   clocks, root request and events. To discard the step, stage again from
   the published state. A failed stage invalidates the candidate and leaves
   the published frame untouched.

Each participating player advances once, even if several layers or both
sides of a fade use it. Only destination players publish events, in slot
order. The destination's named base player owns root motion, or zero selects
motor control. A departing source advances silently until the fade boundary.
Interrupting a fade uses the previously published pose as a frozen source.
At the exact endpoint the destination has full weight.

The scalar path reserves one dense pose per player and explicit reference
frame, plus four for rest, the published frame, the candidate and the
interruption snapshot. `GetCapacity()` reports that total, the payload bytes for dense poses and
three event arrays, and the maximum simultaneous player count across leaves
and crossfades. Set `MaxPoseBuffers` to reject a larger cook before allocation.
`GetInstructions()` maps each operation to its state, layer and player slot.
The limits are 64 states, 256 transitions, 128 layers, 32 players, 4,096
joints and at most 4,096 mask entries per layer. The event budget defaults
to 64 and tops out at 4,096. It bounds the combined destination crossings
and each muted traversal separately. Overflow rejects the step. Retry with
a smaller interval or recompile with a larger budget. This first executor
uses one region, fixed layer weights and full reference samples. It does
not yet sample compressed clips or run contact solvers.

#### Walk-to-stop acceptance

Run `ludus_animation_tests '[plan]'` and
`ludus_animation_allocation_tests '[plan]'`. The two-joint fixture starts
with its stance foot at the world origin. The actor moves 0.25 m in the
first two 125 ms ticks. Both clips then share that reachable anchor.
The hip lowers from 1 m to 0.5 m while the foot compensates in local space.

| Exit time | Fade duration | First eligible tick | Full stop tick | Hip change per fade tick |
| --- | --- | --- | --- | --- |
| 250 ms | 500 ms | 3 | 6 | 0.125 m |
| 500 ms | 250 ms | 5 | 6 | 0.25 m |

An early held request waits one tick. A request one tick after eligibility
starts on that tick and shifts the boundary by one tick. The fixture checks
each pose against the linear ramp, root displacement, a single stop event,
and foot drift within 0.00001 m on each axis through the boundary. Fixed-step
replay repeats the same inputs and heights. With simultaneous jump and stop
requests, the Grounded override exits Move then Grounded and enters only
Airborne. With stop alone, Grounded stays active. The allocation test injects
each preparation failure and checks 128 interrupted fades without allocation.

### A4 native modifiers

Include `<ludus/animation/modifiers.hpp>` and link `Ludus::Animation`.
The [World Demo player rig](../../apps/world_demo/player_rig.cpp) uses this
pipeline during [Player pose](frame-update.md#simulation-phase-contract) in
`GameWorld::RunTick`. After collision, it stages playback with `TICK_SECONDS`
and runs a native modifier that reads the weapon tip in component space and
writes its radial reach to a curve. Gameplay reads both candidates before
the World commits. A rejected tick publishes neither clock nor modifier state.

1. Prepare a `ModifierPipeline` for one skeleton generation and one owner.
   Give each `PoseModifier` a unique ID. Declare all game joint and curve
   slots in callback order and mark writes explicitly. Use `BeforeConstraints`
   for a shared pelvis correction, `Constraints` for ordered solves,
   `AfterConstraints` for corrections or output curves and `Extract` for
   read-only inspection. Preparation copies bindings and rejects duplicate
   slots, reversed stages and undeclared shared writes. Use `Ordered` to
   compose with an earlier correction. For lower-priority aim or reach,
   `Yield` preserves the entire previously claimed chain and measures the
   remaining error. This policy does not search for an alternative joint solution.
2. Stage the A3 plan. Pass its candidate locals, the accepted rigid character
   transform, simulation tick, positive step in seconds, matching input
   schemas and initial curves to `ModifierPipeline::TryStage`. Use package
   units throughout. Read `GetCandidateJoints()` and `GetCandidateCurves()`
   only on success. Commit both owners once after accepting the tick.
   To retry, restage from the last publication. Read `GetReports()` after
   commit. Presentation may consume completed poses at any cadence.
3. Set `ShouldReset` for a seek, teleport, network correction or LOD change.
   Reprepare on a new skeleton revision. A reset clears continuity, game
   bytes and anchors before processing the new inputs. Use fresh authored
   locals each tick. Feeding back a solved pose would accumulate corrections.

The scalar path reserves two frames and FK scratch at preparation. Each
of at most 32 operations can bind eight joints and eight of the 64 curves,
with up to 128 bytes each of game history and transient scratch. Native
callbacks receive copies of the declared values. A read-only write, invalid
output or failing callback rejects the complete stage. Keep callbacks pure
and their code loaded for the lifetime of the instance. The engine can
discard its own buffers but cannot undo external effects.

#### Solvers and contact inputs

Aim writes one joint. Set its local forward, perpendicular up and optional
pivot offset. The target position and preferred up direction are in world
space. Swing aligns the offset ray, then bounded twist chooses roll.
Aim applies the weight to each correction after limiting it. Half weight
turns the joint halfway through the allowed swing and applies half the
allowed roll about that intermediate direction. Changing preferred up
leaves the swing path unchanged. With an offset, the point that follows
this arc is the point on the local ray at the target distance from the joint.
For distributed aim, list joints from parent to child with separate weights.
Two-bone and contact records write a direct root, middle and tip chain.
The solver uses current FK lengths, with no stretch. Use unit scale along
the complete path to the root. Other scales yield `UnsupportedScale`.
Set `ShouldOrientTip` to target a wrist rotation. A positive `SoftDistance`
eases extension exponentially over that band and can leave a measured
residual inside nominal reach. Swivel limits apply about the target axis
relative to the projected parent-space reference. The game selects the
interval for each target direction. A parallel pole reuses the last bend,
then falls back to the reference. There is no general anatomical rig fitter.

For a foot or hand, supply an owned, current-tick `ContactQuery`. A window
of at least 0.6 and relative speed at or below `CaptureSpeed` capture the
point and normal in platform space. A window of 0.4 or less, speed above
twice that threshold, stale or missing ground, or a changed platform identity
releases the anchor over `RampSeconds`. Release also starts when the required
ankle or wrist lies outside the chain's reach by more than `ReachSlack`.
The minimum reach is the absolute difference between the bone lengths and
the maximum is their sum. A lost platform
uses its last known world anchor during release. Supply the sole offset
and local normal. `SwingLimit` bounds tilt from authored component orientation.
The solver compensates the ankle position for the rotated sole offset.
Inspect position and normal errors separately. Automatic pelvis balance,
long chains and full-body coupling remain outside this slice.

Run `ludus_animation_tests '[modifiers]'`, `ludus_animation_allocation_tests`
and `ludus_world_demo_tests '[animation]'`. The two-foot fixture advances
eight 0.125-second ticks. The one-second source and two-second destination
share normalized contact phases through explicit start and rate settings.
The fade starts on tick 3. Left support covers ticks 1–4 and right support
4–6. Tick 4 checks both feet against the same corrected pelvis. The test
compares world positions when drawing every tick and every third tick.
The installed SDK animation consumer also stages aim during an A3 fade.

### A5 skinned character and demo

A5 draws cooked characters and proves the whole path in a playable sample.
The renderer owns palette upload, skinning, bounds, level selection and motion
vectors; its contract is
[Skinned meshes and motion vectors](renderer-systems.md#skinned-meshes-and-motion-vectors).
`Ludus::Animation` still has no renderer dependency: a game passes the output
of `TryComputeSkinningPalette` to `Renderer::CreateSkinPose`.

The [character demo](../examples/character-demo.md) is the consumer loop. Each
60 Hz tick it runs these steps in the
[Player pose phase](frame-update.md#simulation-phase-contract):

1. The motor turns accepted input into heading, speed and movement. The clips
   run in place and the feet follow the motor, so root motion is not applied
   twice.
2. The [pose plan](#a3-compiled-pose-plans) blends idle, walk and run on the
   whole body and overrides the upper body with a carry or aim layer. Aiming
   keeps the walk's phase, and walk and run change over at a foot strike.
3. The first [modifier](#a4-native-modifiers) program adds spring recoil to the
   chest and right arm, then plants each foot during its authored contact.
4. The right hand carries the tool. The second program solves the left arm to
   the tool's fore grip in that final frame.

A foot whose leg can no longer reach its anchor lets go on the next tick. The
tests run the 16-second script on the neutral, short and tall builds. They
require every support-hand error below 0.1 mm and every planted-foot error
below 2 mm. They also require that the uncorrected clips slip and miss the grip
by at least twice as much.

| A5 acceptance | Evidence |
| --- | --- |
| Rest and bind skinning | `ludus_renderer_tests '[skinning]'` compares the bind pose, posed positions, normals and tangents with a CPU oracle. `ludus_skinning_render_tests` compares skinned images with the same mesh posed on the CPU. |
| Scale | The same oracles cover nonuniform joint and object scale. The CPU oracle also covers mirrored joints. |
| LOD remaps | Two levels with differently ordered palettes draw identical color and motion images when the coarse level has the same geometry. |
| Bounds | A pose that leaves the view is culled, and one that returns from outside is drawn. |
| Motion vectors | Pixel motion is compared with CPU-projected positions of both frames, and history ends after each discontinuity. |
| GPU presentation | The demo presents to a Wayland window. The [GPU ledger](../development/gpu-coverage-ledger.md#ledger) records the adapter and the pairs without evidence. |

#### Editing the A5 take

[Character Animation](../development/editor-workspace.md#edit-a-character-animation)
uses one A5 evaluator in the native editor and the installed character demo.
The project document identifies version 1 of the neutral fixture. It records
the active clip, mask weight and timing options, one reach window, a world
displacement, a local bend and the contact policy. It never writes source keys.
The editor stages skin positions, joint overlays and the bounded trail together.
Only the latest successful revision can replace the displayed frame. A drag
commits one before/after pair to the shared document history on release.

The reach source owns the right sole contact over 0–2 s. Its root and lower
chain are stationary. The pin captures the sole at time zero, excludes its
ancestors from the arm write set and checks drift at each evaluated time.
The ordered A4 two-bone solve uses the source elbow as its pole and rejects
shoulder or elbow corrections beyond 1.2 rad. The independent local X control
admits ±0.35 rad. Both position limits are 1 mm. No orientation is requested.
A cubic smoothstep weights the solved local rotation deltas on either side
of the peak. Samples outside the window use the original pose directly.

On the 1 s fixture, move the wrist by (0, 25, −40) mm. The contact-aware and
single-pose edits produce identical wrists and stationary soles at 201 times
10 ms apart. Tests also check the joins at 0.6 and 1.4 s, samples 7 ms outside
each join, and a correction smaller than 0.01 mm at 1 ms inside each join.
The pin acts as a constraint check on this rig. Moving supports or a shared
pelvis solve would require a different test.

The carry trial uses the authored walk strikes to map the source walk with
carry onto a faster quarter turn. At 121 samples spaced 1/60 s apart, the
straight walk stayed in phase in both modes. The 1.25× turn reached half
a cycle of phase error with independent clocks and zero with alignment.
The maximum consecutive local shoulder angle was 0.00095 rad on the straight
walk and unaligned turn, and 0.00119 rad on the aligned turn. The rigid prop
follows the main grip. The support grip stayed within 0.001 mm at full weight.
Use alignment to synchronize the action, with no further attachment correction
for this take. Run `character_demo_tests '[.animation-measure]'` to repeat.

#### Distant level deformation

`character_demo_tests '[lod]'` measures the character's distant level against
its full level at matched poses. It also simplifies the full mesh to the same
700 triangles in two ways, with one edge-collapse implementation. *Bind
quadrics* judge a collapse in the bind pose only. *Pose quadrics* add the error
of four bent poses. Both keep the surviving vertices and their weights
unchanged, so weights stay normalized and the socket vertices' placement
does not depend on the drawn level.

Largest surface distance in either direction, sampled at seven points per
triangle, with the mean outline displacement over three views in parentheses,
in millimetres on the neutral build:

| Pose | Shipped level | Bind quadrics | Pose quadrics |
| --- | ---: | ---: | ---: |
| Bind | 16.1 (1.62) | 10.8 (0.62) | 12.5 (0.66) |
| Elbow bent 132° | 34.1 (1.75) | 49.7 (0.80) | 12.5 (0.61) |
| Knee bent 126° | 21.4 (1.86) | 45.9 (1.10) | 12.5 (0.93) |
| Arm twist, held out | 16.1 (1.69) | 10.8 (0.56) | 16.6 (0.58) |
| Walk, tick 150 | 25.8 (2.08) | 50.1 (1.08) | 15.2 (0.71) |
| Run, tick 300 | 25.4 (2.56) | 50.2 (1.27) | 16.1 (0.84) |
| Walk and aim, tick 610 | 32.9 (2.27) | 46.6 (1.75) | 14.6 (0.75) |
| Aim, tick 700 | 30.9 (1.96) | 49.2 (1.18) | 14.5 (0.76) |

The bind pose hides the problem. Bind quadrics look best there and are worst
once a limb bends. Pose quadrics halve the shipped level's worst error at the
same triangle count. They are the worst of the three in the held-out twist,
because no training pose twists a limb. The bent elbow and knee
extrapolate joints that the training poses also bend, so only the twist is an
independent pose.

**Decision.** The gap justifies keeping the pose-aware simplifier as an offline
trial in the demo's tests. It is not a cooker feature and the shipped level is
unchanged. The demo switches where the rig's 40 mm limit projects to one pixel,
and the shipped level stayed under 40 mm in every measured pose. That limit was
itself [set after a measurement](human-character-generation.md#rig-a-body).
Adopting pose quadrics would let the switch move closer; do that together with
a twist pose in the training set, other builds and a new character fixture.

Two related ideas stay unused because their conditions did not occur.
Refitting skin weights applies when a pose-aware level misses the deformation
budget, and this one does not. Transferring helper-joint weights applies to a
second body variant that reuses a helper-joint rig, and the demo's builds share
one rig without helper joints.

Both levels move alike: a vertex they share differs by less than 0.01 mm of
motion per tick over 700 ticks, so a switch in either direction keeps
continuous motion vectors. Shadow casters always use the full level. Forcing
the distant level at close range therefore shows blotches where its surface
lies behind the full level's shadow; they are below a pixel at the automatic
switch.

The World editor cannot show this character yet. Placing generated humans in a
World belongs to
[H8](https://github.com/The-Ludus-Project/Ludus/issues/3517), so the levels were
inspected in the demo only.

Thanks to Christopher DeCoro and Szymon Rusinkiewicz,
[Pose-independent Simplification of Articulated Meshes](https://doi.org/10.1145/1053427.1053430),
I3D 2005, for accumulating simplification error over poses. The trial keeps one
endpoint of each collapsed edge and separate quadrics per pose instead of
blending weights and transforming quadrics into one pose. Thanks to Michael
Garland and Paul Heckbert, *Surface Simplification Using Quadric Error
Metrics*, SIGGRAPH 1997, for the edge-collapse metric.

### Native animation qualification

[Run the character comparison](../examples/character-demo.md#compare-animation-updates)
from a checkout or the installed SDK. The experiment for
[A6](https://github.com/The-Ludus-Project/Ludus/issues/1182) retains serial
scalar evaluation as the default. It measures CPU work through palette
publication. Rendering, GPU upload, UI event delivery and display latency
are outside the timer.

**Reappearance.** Walk straight at 60 Hz with the neutral build. A fixture
adds a marker at 14.5 ticks in each one-second walk loop. The motor owns
the world trajectory. Turn away at tick 20 and turn back at 40 behind
a fixed Z plane. An untimed walk places the plane halfway between two
successive motor positions for reveals at ticks 74, 75 and 76. The first
visible tick must discover the crossing even without an intervening
palette. Compare every joint, event, motor and tool transform, grip and
foot reports against a full-rate replay. Require a planted left foot,
one history reset per gap and exact equality at every visible mesh level.
The log records the boundary, reveal, previous visible tick and resets.
This tests both timely discovery and consistency on return, following
[Chenney and Forsyth, I3D 1997, pp. 55–58](https://pages.cs.wisc.edu/~schenney/research/culling/i3d.pdf).

**Transitions and editing.** Flip aim every three ticks of the 960-tick
script and present every third tick. Separately, compare a captured linear
fade with a 12-tick cubic decay of the outgoing pelvis translation and
velocity relative to the incoming clip. Interrupt every five ticks through
tick 35, seek back every second and require exact convergence by the end of
each decay. The 100 mm rejection limit catches runaway offsets. It does
not qualify visual quality, rotations or post-IK transitions. The editor
control uses the preview's `EditSampler` and finest palette against the
app's `TrySeekEdit` at identical times for eight two-second walking takes
with half carry weight. Compare the wrist, sole, transforms, joints and
palette including the first visible sample on return.

**Range sweep.** Use one, eight, 32 and 128 independently advancing players.
Each fixture loops a moving, marked clip with a reversed binding. The
uniform rig has 96 joints. The mixed run groups 96-joint players first and
32-joint players second, with the single-player case using the smaller rig.
The owner advances players, submits up to four contiguous ranges to three
workers and a helping caller, waits, checks all binding revisions, then
swaps palettes in actor order. Delay the first mixed range in warmup and
separately invalidate the final binding before publication. Reject the
whole candidate on a stale binding.

| Policy | Pose and palette work |
| --- | --- |
| 0 | Serial sampling, forward kinematics and scalar palettes |
| 1 | Same serial pose, private four-wide palette composition |
| 2 | Equal actor counts, all pose ranges finish before palettes |
| 3 | Joint-count weighted ranges with the same barrier |
| 4 | Equal counts, each palette range waits only for its pose range |

After eight warmups, take 120 frames per policy. Time control through
owner publication, excluding the independent serial replay and parity
checks. Report the median and nearest-rank p95. Start delay runs from
submission to the last pose range starting. Wait includes any caller work.
Parallel pose and palette times are the longest individual range per frame.
These overlap and cannot be summed. Check the full root delta and each
event field, every component transform and every palette entry exactly.
Require unchanged allocation, free, failure and rejection counts in the
system and container domains across warmed updates. Bytes count live
container requests for the candidate, excluding the oracle, shared assets,
thread pool and stack. The block kernel stages three private blocks with
four lanes of twelve floats each (576 bytes total). Test identity padding
and separate channel offsets at three, four and five joints.

#### Linux CPU measurements

The reference run used Clang 23.1.9, Profile with RelWithDebInfo, on a
Linux x86-64 cloud host reporting Xeon Platinum 8573C with a four-CPU
quota. Each cell below is the median of three run-level p95 values, in
microseconds. Builds were paused for measurement. Shared-host scheduling
makes the tails noisy, particularly on small fixtures.

| Actors and joints | Serial | Blocks | Fixed | Weighted | Per-range |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 × 96 | 42 | 52 | 193 | 576 | 769 |
| 1 × 32 | 7 | 9 | 95 | 90 | 203 |
| 8 × 96 | 1,159 | 293 | 1,375 | 1,128 | 1,393 |
| 8 mixed | 266 | 282 | 1,078 | 1,116 | 1,281 |
| 32 × 96 | 1,220 | 2,378 | 2,489 | 3,260 | 2,318 |
| 32 mixed | 2,055 | 2,620 | 2,617 | 2,469 | 2,761 |
| 128 × 96 | 7,850 | 8,525 | 6,954 | 6,156 | 5,120 |
| 128 mixed | 5,449 | 6,519 | 4,774 | 7,566 | 5,654 |

The first tested size where fixed ranges improved both median and p95
was 128 uniform actors (median 4,789 to 3,586 µs). On 128 mixed actors
the median rose from 2,097 to 2,512 µs. The largest uniform and mixed
fixtures reserved 2,884,608 and 1,934,336 container bytes respectively,
with no measured warm allocations. The mixed fixture's fixed ranges
recorded 3,207 µs pose, 1,266 µs palette, 1,072 µs dispatch to last
start, 4,713 µs wait and 3 µs merge at p95. A per-range dependency
helped the uniform case but failed to repeat that result on mixed rigs.
The weighted policy has no repeatable advantage. Keep serial execution
in the one-character sample. Retain fixed ranges as the parallel control.

The 21-joint preview took 6.54 µs from seek input to CPU palette at p95.
Its palette alone took 433 ns scalar and 503 ns blocked. The compiled
block object contains packed `mulps` and `addps`, scalar arithmetic and
shuffles. This does not isolate alignment cost. The staged layout failed
the end-to-end adoption test. Pelvis decay differed by at most 13.85 mm
from the linear fade and used 56 bytes of history. At p95 the decay
cost 1.71 µs including an extra destination sample at a switch, versus
27 ns for a captured linear fade. Keep the existing crossfade.

All three reveals matched with zero pose error, one history invalidation
per reveal and no changed contact report. The script produced 312
transitions. Omitting 165 palette updates across the three walks measured
37.35 µs hidden versus 37.43 µs full at p95. The three recovery samples
per run gave a median run maximum of 16.35 µs, with one run reaching
379 µs. The app's edit seek measured 8.11 µs full, 6.15 µs deferred and
7.34 µs on return. Keep deferral opt-in. With so few recovery samples,
these numbers cannot establish a frame budget.

The range sweep exercises independent animated skeletons with gameplay
outputs. It contains no rendered crowd, vertex traffic or lighting pass.
It cannot select a baked texture, impostor, compact weights or corrected
normal representation. No coherence profile implicated false sharing.
The character sample has no browser target. No hardware GPU or interactive
Editor responsiveness claim follows from these CPU measurements.

### A3 review before implementation

The [A3 work item](https://github.com/The-Ludus-Project/Ludus/issues/1179) owns the first compiled plan. The following
decisions refine its acceptance. The current
[World Demo player rig](../../apps/world_demo/player_rig.cpp) advances one
player in a tick-local candidate, and `GameWorld::RunTick` publishes it after
Gameplay and Commit. Keep this rollback boundary when a plan drives the
weapon tip. A presentation sample, inspector read or failed tick must
never deliver another crossing.

**Handle missing tracks before computing additive deltas.**
[SampleJoint](../../modules/animation/src/clip.cpp) fills missing tracks
with rest. For a joint whose rest translation is 0 and named reference
translation is 2, applying that default as a full-weight additive would
translate the base by −2 despite no track being authored. Preserve track
presence at cook time. An absent additive track has zero effective weight,
even when the authored mask includes it. A present track explicitly keyed
at rest still subtracts the named reference. Test both against the same
dense pose with a nonidentity reference and compare reference and ACL
sampling. Use noncommuting rotations to expose reversed multiplication.

**Bound the plan at preparation.** Retain source IDs for each operation,
including the transition, and report peak simultaneous pose buffers,
scratch bytes and active players. Check the maximum, one fewer buffer,
a shared sample feeding two layers, and a transition interrupted during
overlap. Inject an invalid final joint and a full event buffer. Neither
failure may publish earlier joints, advance the revision, consume the
transition or lose a crossing. Retry once and compare with an uninterrupted
run, including an aliased destination if supported.

**Use one authored trace as the oracle.** For Grounded/Move → Stop and
Grounded → Airborne, record the prior completed tick, typed inputs, winner
ID, exits and entries, participating players, root owner and event IDs.
With both predicates true, expect Move then Grounded to exit and only
Airborne to enter. With the child alone, Grounded remains active. Edit
the exit threshold and duration, predict the first eligible tick and
sample the exact endpoint. Replay with and without extra presentation
samples. Compare world-space foot position against the declared support
anchor throughout the contact window. Record drift before evaluating a
contact correction under [A4](https://github.com/The-Ludus-Project/Ludus/issues/1180).

Keep marker synchronization and the A2 sparse-decode crossover visible as
separate measurements. Compare full and selected tracks at matched times
and joint masks, including ancestor closure. A passing blend identity
case establishes neither marker compatibility nor a faster sparse path.

## Research venues and adoption policy

Follow production experience and research together. The priorities below are
engineering recommendations for this proposal, not rankings of publication
quality. Venue scope identifies useful discovery channels; individual techniques
still need evaluation against Ludus's workload and contracts.

| Priority | Venue | Questions to investigate |
| --- | --- | --- |
| Essential | GDC Animation Summit and Programming sessions | Shipped transitions, motion matching, authoring tools, profiling, debugging and gameplay integration |
| Essential | [ACM SIGGRAPH/Eurographics Symposium on Computer Animation (SCA)](https://computeranimation.org/) | Character control, IK, contacts, motion editing, retargeting and physically based animation |
| Essential | [SIGGRAPH](https://s2026.siggraph.org/program/technical-papers/) and [SIGGRAPH Asia](https://asia.siggraph.org/2026/) | Motion synthesis, learned controllers, deformation, skinning and retargeting; relevant courses and production talks alongside papers |
| Targeted | [Motion, Interaction and Games (MIG)](https://mig.siggraph.org/2026/) | Responsive locomotion, character interaction and environment-aware movement |
| Targeted | [Interactive 3D Graphics and Games (I3D)](https://i3dsymposium.org/2026/papers.html) | Interactive deformation, retargeting, GPU execution and character scaling |

Monitor [ACM Transactions on Graphics (TOG)](https://dl.acm.org/journal/tog)
for frontier research and
[Computer Graphics Forum (CGF)](https://www.eg.org/wp/eurographics-publications/cgf/)
for research and surveys. SIGGRAPH currently has journal and conference paper
tracks, so TOG alone is not complete coverage. SCA currently publishes accepted
full papers in CGF. These conference/journal channels overlap; deduplicate by
paper rather than counting each appearance as separate evidence.

[Journal of Computer Graphics Techniques (JCGT)](https://jcgt.org/) is a secondary
source for compact mathematical and graphics techniques. Its
[stated scope](https://jcgt.org/news/2012-05-30-announce.html) emphasizes
self-contained techniques with practical or theoretical value. None of these
venues is exclusively about skeletal-animation runtime architecture.

Two production starting points are David Bollo's
[Inertialization: High-Performance Animation Transitions in 'Gears of War'](https://www.gdcvault.com/play/1025331/Inertialization-High-Performance-Animation-Transitions)
(GDC 2018), relevant to transition continuity and pose-evaluation costs, and
JC Delannoy's
[Animation Summit: Motion Matching at EA: Five Years Later](https://www.gdcvault.com/play/1028821/Animation-Summit-Motion-Matching-at)
(GDC 2023), relevant to production integration and animation authoring workflows.
The inertialization proposal above draws on Bollo's work. The venue shortlist
and Delannoy talk are further-reading recommendations, not additional algorithms
already incorporated into this design.

Prioritize transition continuity, persistent contacts and constrained IK,
compression quality/cost, and debugging before optional motion producers.
Before adopting a candidate, record target-hardware latency and memory,
interruption behavior, contact stability, authoring/debugging cost, licensing
and reproducibility. A paper's claim of real-time operation does not establish
that it fits the game's character count, hardware or critical-path budget.
Integrate successful techniques at the existing codec, producer, transition,
constraint or renderer boundaries; change the architecture only when measured
requirements justify it.

## Attribution for implementation

Thanks to Nicholas Frechette and ACL contributors for the codec, its integration
contracts, and error-metric guidance; Guillaume Blanc and ozz contributors for
the pose/job and partial-blending examples; David Bollo for production
inertialization; Epic Games for documented synchronization, motion-selection,
warping, and budget workflows; and the Gems authors identified in the companion
review for the refinements credited above.

When implementing an informed algorithm or section, add a concise reference and
thanks comment near the code identifying its author, exact title, chapter/pages
or stable URL/DOI, the adopted idea, and any departure. Link this design/review.
Preserve dependency licenses and adapted-code notices. This proposal adapts ideas;
it does not copy chapter implementations or imply that third-party benchmark
numbers apply to Ludus.
