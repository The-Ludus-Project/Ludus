# Sequencer, cinematics and controlled image sequences

Status: design recorded November 2, 2026, against `ec0cd669`. SQ0 is
implemented: the runtime sampler under [runtime sampling](#runtime-sampling),
and source/cooked sequence assets, durable binding resolution and camera
selection under [sequence assets and binding resolution](#sequence-assets-and-binding-resolution).
The capture runner, its raster producer and the `ludus-sequence-capture`
command are implemented for camera and object tracks (SQ1 and SQ2); see
[run a sequence capture](#run-a-sequence-capture). The native editor
[authors a sequence](#author-a-sequence-in-the-world-viewport) of object and
camera tracks. SQ3 adds [editable generators](#generate-editable-tracks) and a native
[graph proof and export](#render-a-project-graph) workflow. See the qualification
limits below before using a graph for comparisons.
Existing camera, geometry and capture facilities are identified under
[integration](#integration-and-ownership).
[World Demo playback](#world-demo-playback) samples camera and object tracks
in `ludus_world_demo` during [presentation](frame-update.md#presentation-and-rendering),
after the last completed tick and before draw extraction. Its absolute playhead
uses completed room ticks plus the tick driver's fractional phase. Offline
capture retains its independent schedule of absolute output ordinals.

The first deliverable is a repeatable camera traversal through an authored
World, exported as numbered rendered images. Authors can also animate scene
objects to exercise transforms, occlusion and lighting under controlled inputs.
Use a small typed sequencer with absolute-time evaluation and an offline capture
runner. Interactive playback and export consume the same evaluated scene.

This page owns sequence timing, binding, track generation, playback and
multi-frame capture. [Camera systems](camera-systems.md#rail-cameras-and-cinematic-tracks)
owns camera evaluation; [geometry](curves-surfaces.md) owns prepared curves and
distance maps; [frame capture](render-graph-frame-capture.md) owns converging and
reading one frozen render-graph image. Keep those contracts in their owners.

The proposed [Virtual Camera recorder](virtual-camera.md#record-a-take)
turns tracked performances into editable camera and physical lens tracks.

## Runtime sampling

The installed `Ludus::GameplaySequencer` target under `modules/gameplay/sequencer`
provides `time.hpp` and `sequence.hpp`. It depends on Base, Containers, Math and
GameplayCamera; it has no Qt, World, RHI, filesystem or renderer dependency.
This is the runtime portion of SQ0, not completion of SQ0's asset/cooker contract.

`TryGetSequenceFrameTime` computes exact nonnegative whole/fractional ticks from
an absolute output ordinal and rational rate. It reduces fractions and decomposes
the ordinal before checked multiplication, without nonstandard integer types or
floating-delta accumulation. Negative times and pre-roll are not admitted yet.

`TryPrepareSequence` accepts borrowed object/camera groups and copies them into
an immutable move-only `PreparedSequence`. All groups have unique nonzero
sequence-local binding IDs. The caller resolves durable source identities before
constructing these groups; IDs are not persisted runtime handles. Each group owns
one writer per channel by construction. Duplicate groups are rejected rather than
merged or prioritized. Preparation validates all key times/values before allocating
exact array capacities. Failed preparation retains the accepted revision.

Object channels cover parent-local `TransformTRS` translation/rotation/positive
scale and Step visibility. These local transforms use FoundationMath's float32
representation. Camera positions remain float64 world coordinates; camera
orientations and lenses use the existing camera types. Sampling does not compose
parents, narrow world positions, select shots or update camera metadata. Those
operations stay at the future scene/viewport adapter boundary.

```cpp
#include <ludus/gameplay/sequencer/sequence.hpp>

using namespace ludus::gameplay::sequencer;

SequenceStatus SampleEntrance(ludus::gameplay::camera::CameraSample& outSample) noexcept
{
    const SequencePositionKey entrance{0, {0, 1, 10}};
    const SequenceCameraTrack cameraTrack
    {
        .BindingId = 1,
        .PositionKeys = {&entrance, 1},
    };
    PreparedSequence sequence;
    const SequenceStatus preparation =
        TryPrepareSequence({ .Cameras = {&cameraTrack, 1} }, {}, sequence);
    if (preparation != SequenceStatus::Success)
    {
        return preparation;
    }
    SequenceTime time;
    const SequenceFrameSchedule schedule{ .Rate = {30000, 1001}, .TicksPerSecond = 24 };
    const SequenceStatus timing = TryGetSequenceFrameTime(schedule, 1, time);
    if (timing != SequenceStatus::Success)
    {
        return timing;
    }
    // time is exactly 1001/1250 of one tick; the single position key holds.
    return TryEvaluateSequenceCamera(sequence, 1, time, outSample);
}
```

Prepare once and retain the revision when sampling a traversal repeatedly; this
small example deliberately contains its whole ownership/error boundary.

`TryEvaluateSequenceObject` and `TryEvaluateSequenceCamera` publish one complete
binding value at a time, allocate nothing and preserve outputs on failure. They
are independent of earlier calls, service cadence and seek direction. A scene adapter must
stage all binding values before publishing a complete frame. The per-binding
APIs alone cannot guarantee that transaction.

Empty channels retain base values, single keys are constant, exact interior keys
select outgoing spans and times outside a channel hold its nearest endpoint.
Step/Linear vector and lens tracks and Step/shortest-path spherical rotation
tracks are implemented. Projection changes require a Step. Quaternion keys/base
rotations within the named unit tolerance are normalized in the owned copy;
larger errors are rejected. The half-turn policy below is shared by object and
camera rotation sampling. Source values are never rewritten.

Span durations are bounded by `MAX_SEQUENCE_SPAN_TICKS` (2^53 ticks) so their
integer local timing values convert exactly to binary64. Fractional offsets and
interpolation are rounded numerical values, not exact rational transforms.
Absolute epochs may use the full uint64 tick range. Camera lens endpoints are
validated during preparation; rare interpolation rounding can still collapse
near/far planes. Sampling then returns `OutOfRange` and preserves the prior output.
Whole-span export preflight remains future capture-runner work.

`SequenceLimits` defaults to 256 groups, 65,536 total keys and an 8 MiB prepared
payload. `GetPreparedBytes` counts the storage object and exact capacities;
allocator metadata and an old accepted revision coexisting during replacement
are additional peak memory. Admission and payload arithmetic are checked before
allocation. Tests exercise an exact-byte allowance and one-byte-short rejection.

The sequencer tests cover rational schedules including the 96-frame example,
overflow and large epochs, copied source lifetime, Step boundaries, constant/base
channels, reordered seeks, no container allocation during repeated evaluation,
quaternion sign/half-turn handling, lens validation, duplicate groups, invalid
views/keys, budget rollback, moved ownership and failed-output preservation.
The installed-SDK consumer also prepares and samples a camera through exported
headers and the `GameplaySequencer` component. Renderer traversal, image export,
parent composition, browser execution and UI acceptance are not established by
these runtime tests.

### World Demo playback

The [opening shot](../examples/world-demo.md#play-the-opening-shot) is authored in
[room_shot.cpp](../../apps/world_demo/room_shot.cpp). The application prepares
one in-memory sequence at startup. Its two local bindings name the camera
output and the active player in either built-in room. The player is a root,
so its keyed local XY translation is also its world position.

After `TickDriver::Advance`, `Application::playFrame` supplies the completed room
tick and the exact fraction `GetTickPhase() / PHASE_UNITS_PER_TICK` at 60 ticks
per second. Pausing drops the remainder. Single-step advances the integer tick.
Seeking samples the same channels directly. No elapsed frame deltas accumulate.

The camera position and lens use Step keys at ticks 0 and 120. The director
cuts when the fixed rig changes and supplies the frame metadata. The player
draw moves linearly to the turn and back. At tick 240 normal extraction resumes.
A rejected sample or missing player leaves the previous camera and draws
together. Simulation transforms, collision and replay hashes stay independent
of these overrides. This example does not load sequence assets or export
animated objects.

## Sequence assets and binding resolution

SQ0 adds three pieces over the sampler. Each validates with the same
GameplaySequencer rules, so a source document, a cooked asset and an in-memory
definition cannot disagree about what is valid.

| Piece | Owner | Contract |
| --- | --- | --- |
| Durable definition and resolution | `Ludus::GameplaySequencer`, `binding.hpp` | Borrowed `SequenceDefinition`, `TryValidateSequenceDefinition`, `TryPrepareSequencePlan` against a `SequenceSceneCatalog`, `TryEvaluateSequenceCameraSelection` |
| Cooked layout | `Ludus::SequenceFormat` (`modules/content/sequence_format`) | Header-only LUSEQ v1 and v2 tags, field offsets, record widths and admission limits |
| Source document and codecs | `Ludus::SequenceContent` (`modules/content/sequence_content`) | `.luseq.json` reader and canonical writer, deterministic cooker and validating decoder |

### Definitions and validation

A `SequenceDefinition` holds the World reference, timebase, playback range
`[PlaybackStartTick, PlaybackEndTick)`, durable bindings, channel tracks and the
camera selection. Bindings have a nonzero sequence-local `BindingId` and one of
the [binding kinds](#assets-and-bindings). Each track has a nonzero `TrackId`,
writes one `SequenceChannel` of one binding and may be disabled. Identities
survive rename and reordering; labels are authoring data only.

`TryValidateSequenceDefinition` needs no scene. It rejects:

- duplicate binding or track identities, unknown kinds or channels, and fields
  set for another binding kind;
- a World-object binding without a World document, or a legacy binding without
  a pinned World content digest;
- an object channel on a camera binding, or the reverse;
- a [physical camera channel](#physical-lens-tracks) on a camera whose settings
  do not author that value, or a complete lens track on a camera with physical
  settings;
- a track without keys, or keys in a view that does not match its channel;
- two enabled tracks writing one binding channel (`ConflictingWriter`, naming
  both tracks; row order does not change the answer);
- camera selection intervals that leave a gap, overlap, miss the playback range
  or name a non-camera; selection is required exactly when a camera binding exists;
- keys the sampler rejects. Each track is checked on its own, so the diagnostic
  names the track that holds a duplicate time or a nonunit rotation.

A new or fully disabled sequence is valid content, but it has nothing to prepare.

### Resolution against one scene revision

The scene adapter, not GameplaySequencer, reads the World. It describes the
objects available in one scene revision as a `SequenceSceneCatalog`. Each
`SequenceSceneTarget` carries its source-object UUID and subobject key, its
version-1 legacy key or both, whether it accepts transform and visibility
overrides, its frozen parent-local base values and its parent index.

`TryPrepareSequencePlan` validates the definition and then:

1. Rejects a different World document or pinned digest (`WorldMismatch`).
2. Resolves each active binding: those written by an enabled track, plus cameras
   named by the selection. An inactive binding with no target is not an error.
3. Requires exactly one matching target (`MissingBinding`, `AmbiguousTarget`)
   that accepts every enabled channel (`UnsupportedChannel`), with a valid base
   transform and a parent chain that reaches a root (`ParentCycle`).
4. Rejects two bindings that resolve to one target, such as a UUID and a legacy
   key for the same entity (`DuplicateBinding`).
5. Prepares a `PreparedSequence` whose object groups use the catalog's base
   values, and publishes it with the active binding table and camera selection.

Every failure fills a `SequenceDiagnostic` with the binding, track(s), interval
or target involved, and preserves any accepted plan. The plan retains no pointer
to the definition or catalog. [Extract object overrides](#extract-object-overrides)
composes parents and samples complete packets from it.

`TryEvaluateSequenceCameraSelection` returns the camera and interval index at a
time. Intervals are half-open, so a time exactly on a boundary selects the later
interval: a cut on an exact frame boundary applies on that frame. Times outside
the playback range return `OutOfRange`; the exclusive end is not an output time.

### Sequence source document

A `.luseq.json` document has this shape (abridged to one binding of each kind):

```json
{
  "format": "ludus.sequence",
  "version": 1,
  "sequence": "8a2b4c6d-1e3f-4a5b-9c7d-2e4f6a8b0c1d",
  "world": {
    "document": "0b7e8c1d-2f43-4a96-9d51-6c2e4f8a1b3d",
    "digest": "",
    "path": "levels/corridor.world.json"
  },
  "ticks_per_second": 48000,
  "playback": {"start": 0, "end": 192000},
  "bindings": [
    {
      "id": 1,
      "label": "Entrance camera",
      "kind": "sequence-camera",
      "camera": {
        "position": [0.0, 1.5, 10.0],
        "rotation": [0.0, 0.0, 0.0, 1.0],
        "lens": {
          "projection": "perspective-finite",
          "vertical_fov_radians": 1.0,
          "vertical_span": 14.0,
          "minimum_visible_width": 0.0,
          "near": 0.1,
          "far": 200.0
        },
        "output": 1,
        "revision": 1
      }
    },
    {"id": 3, "label": "Crate", "kind": "world-object", "object": "5d1f0e7a-93c2-4b8e-a4f6-1e2d3c4b5a69", "subobject": 0}
  ],
  "tracks": [
    {
      "id": 10,
      "label": "Approach",
      "binding": 1,
      "channel": "camera-position",
      "enabled": true,
      "keys": [
        {"tick": 0, "interpolation": "linear", "value": [0.0, 1.5, 10.0]},
        {"tick": 192000, "interpolation": "linear", "value": [0.0, 1.5, -10.0]}
      ]
    }
  ],
  "camera_selection": [
    {"start": 0, "end": 192000, "camera": 1}
  ]
}
```

- `world.document` is the World's `AssetId`, or empty for a version-1 World.
  `world.digest` is 64 lowercase hexadecimal digits pinning the saved World
  resource, or empty. `world.path` is an editor locator and is not cooked.
- Binding kinds are `sequence-camera`, `world-object` (`object`, `subobject`)
  and `legacy-world-object` (`legacy_id`, following the
  [version-1 World ID rule](object-handles-uuid.md)).
- Channels are `translation`, `rotation`, `scale`, `visibility`,
  `camera-position`, `camera-rotation` and `camera-lens`. Visibility keys are
  `{"tick", "visible"}`; others are `{"tick", "interpolation", "value"}` with
  `step` or `linear`. Vectors and quaternions are arrays; quaternions are
  `(x, y, z, w)`. Distances are world units and angles are radians.

### Physical lens tracks

A sequence camera can carry the [physical camera model](camera-systems.md#physical-camera-model).
Add a `physical` object beside its `lens`, with the same members as the
[scene source's block](scene-source-format.md#physical-camera), and save the
document as version 2. This camera pulls focus from 2 units to infinity:

```json
"camera": {
  "position": [0.0, 1.5, 10.0],
  "rotation": [0.0, 0.0, 0.0, 1.0],
  "lens": {"projection": "perspective-finite", "vertical_fov_radians": 0.66, "vertical_span": 14.0,
           "minimum_visible_width": 0.0, "near": 0.1, "far": 200.0},
  "physical": {"lens": {"focal_length_mm": 35, "f_number": 2.8, "focus_distance": 2},
               "effects": {"depth_of_field": "physical"}},
  "output": 1,
  "revision": 1
}
```

```json
{"id": 20, "label": "Focus pull", "binding": 1, "channel": "camera-focus-distance", "enabled": true,
 "keys": [{"tick": 0, "interpolation": "linear", "value": 2},
          {"tick": 96000, "interpolation": "step", "value": "infinity"}]}
```

| Channel | Value | Interpolated in | Needs |
| --- | --- | --- | --- |
| `camera-focal-length` | Millimetres | log2 | A camera that authors a focal length |
| `camera-f-number` | f-number | log2 | Physical settings |
| `camera-exposure-time` | Seconds | log2 | A shutter authored as an exposure time |
| `camera-iso` | ISO speed | log2 | Physical settings |
| `camera-focus-distance` | World units or `"infinity"` | Dioptres (`1 / d`) | Physical settings |

Equal steps in log2 are equal stops, so an f/2 to f/8 pull passes f/4 halfway.
Dioptres reach infinity in a finite move and give an even focus pull. A track
replaces only its own setting; the binding supplies the others. Each sample is
validated as a complete settings record, so a pull whose combined exposure leaves
the EV100 range fails with `OutOfRange` instead of being clamped.

The `lens` beside the block still supplies the projection and clip planes. With
a focal length, its `vertical_fov_radians` is a resolved copy that evaluation
replaces, because the field of view depends on the output aspect. Capture passes
its output extent; pass a `PhysicalCameraView` to `TryEvaluateSequenceCamera` or
`TryEvaluateSequenceRailCamera` for a viewport. Without physical settings the
field of view stays authored and the block is not allowed to disagree with it.

Version 1 rejects the block and the five channels. Physical cameras require at
least version 2. Generated tracks use source version 3, which adds an optional
`generation` string to each track (at most `content::MAX_MESSAGE_BYTES` UTF-8
bytes). It records the last recipe, source digest and settings. Subsequent key
edits keep that historical note. Evaluation and cooking consume the keys alone.
Without generation notes the writer still chooses version 1 or 2 as before.

### Reading and writing

The reader is strict: unknown or duplicate members, missing members, wrong types,
unknown tags and uppercase or noncanonical UUIDs are errors. Float32 fields accept
any finite number within float32 range and round to nearest. The writer emits
schema order with two-space indentation and keeps each key and numeric array on
one line, so equal documents produce equal bytes and reading the output
reproduces the document. Float32 values are written as their exact float64
expansion, so an authored `0.1` is saved as `0.10000000149011612`. The `physical`
block and its keys use the shortest decimal that reads back as the same float32,
so f/2.8 stays `2.8`. A rejected setting reports its member path and its accepted
range, for example `bindings[0].camera.physical.lens.f_number: 0 is outside 0.1 to 1000`.

### Cooked LUSEQ asset

`TryCookSequence` writes the little-endian layout in
`ludus/content/sequence_format/luseq.h`: a 120-byte header, then binding,
track and camera-interval records, then each track's keys in track order.
Version 2 adds one 152-byte physical camera record for each camera with physical
settings, between the intervals and the keys, and the header word that version 1
reserves holds their count. The cooker writes version 2 only when such a camera
exists, so existing cooked files do not change; the decoder reads both versions.
Fields are serialized one at a time from the explicit schema, never from host
structs. Fields a binding kind does not use, unused legacy-key bytes and reserved
words are zero, so cooking is canonical. Labels and the World path are not
cooked; runtime diagnostics name identities instead.

`TryDecodeSequence` rejects bad magic, unknown versions, nonzero reserved or
unused fields, unknown tags, counts above the format limits, a key count that
disagrees with the tracks, short payloads and trailing bytes, then validates
the document like the source reader. Cooking a decoded document reproduces the
input bytes. The format admits 256 bindings, 1,024 tracks, 256 camera intervals
and 65,536 keys; `GetSequenceContentLimits` passes these to the sequencer.

### SQ0 evidence

`ludus_gameplay_sequencer_tests` covers UUID, legacy and camera resolution with
catalog base values, conflicting and disabled writers, every definition shape
error, selection gaps, overlaps and coverage, missing, ambiguous, unsupported
and cyclic targets, World and digest mismatches, failed preparation preserving
the accepted plan and track-order independence.

`ludus_sequence_content_tests` reads a 4-second, 24 fps corridor fixture with
two cameras cut at two seconds, a sliding and spinning crate and a legacy guard
hidden at the cut. It checks canonical source and cooked round-trips, strict
rejections, corrupt cooked bytes and output preservation. It then decodes the
asset, resolves it against a catalog and samples `TryGetSequenceFrameTime`
ordinals: exactly 96 frames, the cut on frame 48 and analytic first, middle and
last camera positions; the terminal key is not a frame. `ludus_sequence_format_tests`
pins the wire offsets.

`SequenceContent` is an in-tree library, like `ContentIdentity`, whose legacy-ID
rule it reuses. The SQ1 runner takes a borrowed `SequenceDefinition`, so the
installed runtime does not need it; the installed `ludus-sequence-capture`
executable links it statically. The cooked decoder therefore stays beside the
cooker rather than in `Resources` for now.

### Edit a sequence

`sequence_edit.h` in the in-tree SequenceContent library holds the authoring
commands that every editing surface shares. They add, retarget and remove
bindings; add, mute, reorder and remove tracks; set, move, shift and remove keys
of any channel; edit camera cuts and the playback range; and convert the timebase.

- **One command is one edit.** A command works on a private copy, validates it
  against the same rules as source read, cook and capture, then replaces the
  document. A rejected edit changes nothing and names the field.
- **Identity, not position.** Commands name tracks and bindings by ID and keys by
  track ID and authored tick. Reordering rows changes no sampled value. A new
  row never takes an ID that is still in use.
- **Collisions are refused.** Setting a key at an occupied tick replaces its value.
  Moving or shifting a key onto another one fails and names it.
- **Conflicting writers name both tracks.** Muted tracks may share a channel;
  enabling a second writer fails.
- **Timebase conversion is exact.** `TryConvertSequenceTimebase` never rounds. It
  returns the first time that has no whole tick in the new timebase.

The caller owns undo history. These commands never change the World.

### Extract object overrides

`TryPrepareSequenceScene` (`scene_extraction.hpp` in `Ludus::GameplaySequencer`)
pairs a resolved plan with the hierarchy of its catalog.
`TryExtractSequenceOverrides` then writes one `SequenceTargetOverride` per
affected target at an absolute time, without allocating. An affected target has
an object binding, or descends from a target whose transform is animated.

- Parents are composed before children into `Affine3`, whatever the catalog
  order, so a rotating child under a nonuniformly scaled parent keeps its shear.
  An unbound ancestor or descendant may have any finite TRS.
- Visibility belongs to its target and is not inherited.
- Preparation checks every key against `PositionResolutionWorld` (1/256 world
  unit by default). When float32 positions would be coarser, it fails with
  `InsufficientPrecision`, the responsible track and the achievable resolution.
- The adapter applies the packet to a candidate extraction. The editor preview
  and the capture runner use the same call at the same exact time.

`ludus_gameplay_sequencer_tests` covers shear, sibling isolation, import bases,
visit order, output preservation, a 270° turn through a middle key with either
quaternion sign, rotor phase against an animated root, world positions under a
moving parent and the precision budget.

## Author workflow

1. Open a World and choose **Create sequence**. The sequence references that
   World; it does not contain another copy of the scene or its imported assets.
2. Choose **Add camera track**, pilot the viewport to an entrance pose and choose
   **Set key**. Move into the scene, choose a later time and set another key.
   **Generate traversal** can instead turn ordered poses or an existing prepared
   path into keys. Preview the path, timing and orientation before applying it.
3. Select an object and choose **Add object track**. Available channels are
   translation, rotation, scale and visibility when the scene adapter supports
   them. For example, rotate a test object while the camera approaches it.
4. Scrub, play and step the timeline. The viewport shows the sequenced scene;
   stopping preview restores the ordinary World view. Saving the sequence never
   bakes sampled values into World properties.
5. Choose **Render image sequence**. Select a saved capture preset, output
   directory and frame range; inspect the resolved graph/output, camera,
   resolution, image count, memory/storage estimate and unsupported capabilities.
6. Start the job. It captures every requested time, even if one image takes
   minutes. Inspect completed images and the run manifest; cancellation retains
   committed frames and marks the run incomplete.

The initial traversal needs one camera and no animated objects. Creating a track
means creating authored animation data, not generating geometry or inventing
scene lights. Object population belongs to [procedural generation](procedural-content-generation.md).
Manual camera navigation recording is optional later work; the first workflow
uses explicit poses and deterministic generators.

## Scope and selected decisions

| Concern | Initial contract |
| --- | --- |
| Scene behavior | Kinematic sequence sampling; physics, scripts, audio and gameplay do not advance |
| Time | Integer authored ticks, rational output frame rate and absolute evaluation |
| Object animation | Typed translation, quaternion rotation, scale and visibility channels |
| Camera | Pose and lens channels plus a camera selection/cut track |
| Multiple writers | Reject conflicting writers; no hidden track priority or implicit blending |
| Preview | Transient overrides over an immutable World snapshot |
| Export | Offscreen image sequence, frozen inputs, bounded work and explicit completion |
| Test default | Independent images: reset render history at each output time |
| Reproduction | Exact times/inputs; image tolerances tied to renderer/backend capabilities |

Nested sequences, skeletal clips, audio synchronization, arbitrary property
reflection, event tracks, automatic object spawning, motion blur, editorial shot
blends and video encoding are outside the first implementation. A sequencer
does not require the proposed skeletal animation runtime. It must remain useful
with ordinary raster rendering; reference path tracing is optional.

## Assets and bindings

Introduce a versioned source sequence document, provisionally `.luseq.json`,
under the project's authored content, and a cooked sequence asset for runtime
and SDK consumers. These names are proposals, not recognized file types today.
The source records a sequence identity, World reference, timebase, playback
range, bindings, tracks and generation provenance. A separate capture preset
records render/output settings so the same motion can test several graphs.

Each binding has a durable sequence-local identity and an explicit target kind:

- **World object:** World identity plus source-object identity, resolved through
  the existing [object identity](object-handles-uuid.md) boundary. Display names,
  list indices, pointers, runtime entity handles and GPU indices are not durable
  bindings. A source object that expands into several draw objects needs an
  adapter-owned stable subobject key; ambiguous expansion is rejected.
- **Sequence camera:** a camera definition owned by the sequence. It is available
  without adding a camera entity to the World. An adapter may also bind an
  authored World camera when it can supply the required typed fields.
- **Legacy World object:** an explicit compatibility binding to the saved World
  resource and its version-1 scoped entity key. Pin its content identity for
  export. Renaming the display name is safe; changing/removing the key requires
  explicit rebinding. Never silently migrate or mint UUIDs while opening a sequence.

Current version-2 World records do not support the imported `scene` extension;
the first imported-scene traversal must support the explicit version-1 route.
A camera-only sequence can reference a frozen imported scene without object
bindings. Do not make broader World UUID migration a prerequisite for that case.

The scene adapter advertises capabilities per binding: local transform,
visibility, rigid camera pose and supported lens fields. Imported instances
must preserve source identity through extraction before their object tracks can
be enabled. An object that has no writable transform reports that limitation;
there is no fallback to a nearby name or similarly numbered mesh.

Preparation resolves all active bindings against one scene revision, validates
types and parent relationships, and publishes an immutable evaluation plan.
Track identifiers survive rename/reordering. Source keys remain editable; the
cook owns sorted spans, binding tables and source maps. Unknown schema versions,
duplicate identities, duplicate key times and unknown channel kinds are errors.
Load/prepare failure preserves the accepted document and prepared revision.

Define source-byte, track/key-count, prepared-memory, evaluated-object and capture
budgets in their respective owners. Checked arithmetic validates combinations,
including image bytes and frame counts. The built-in fixture must fit these
limits. Numeric budgets are selected with the first implementation's measured
fixtures, rather than copied from unrelated World or renderer limits.

## Time and evaluation

The sequence declares positive integer ticks per second and integer key times.
Its output rate is the positive rational `P / Q` frames per second; support
rates such as `30000 / 1001` without rounding them to an integer. Reduce rational
values and check multiplication, addition and conversion ranges before use.

Choose the timebase so authored keys land on the grids the sequence uses. A
timebase of 24 or 48000 ticks per second serves one native rate, but 48000 cannot
key a 90 Hz frame (`533 1/3` ticks). `FLICKS_PER_SECOND` (705,600,000) puts every
frame of 24 to 144 Hz, the NTSC `/ 1001` rates and the common 8 to 192 kHz audio
sample rates on whole ticks, and **New Sequence** uses it. The
uint32 timebase field holds it, and `MAX_SEQUENCE_SPAN_TICKS` still allows a
147-day span. Output frames that fall between ticks remain exact rationals either way.

Capture uses an explicit sequence start tick `A` and output-frame ordinal `n`:

```text
sampleSeconds(n) = A / ticksPerSecond + n * Q / P
sampleTicks(n)   = A + n * ticksPerSecond * Q / P
```

`sampleTicks` is rational: do not round it onto the authored tick grid. Compare
it with key times using checked rational arithmetic; convert only the local
span offset/duration to floating point for interpolation. Never accumulate
floating deltas from the previous frame. Reject time ranges whose local
conversion cannot meet the declared sampling precision.

An export range is `[firstFrame, endFrame)` with a positive frame step. Emit
`firstFrame + k * step` while it is less than `endFrame`, retaining that absolute
ordinal in file names and the manifest. Empty ranges are rejected. The UI shows
the count, first time and last sampled time before starting. A terminal key at
the exclusive end can shape interpolation but is not an extra output image.
To capture it, extend the requested range explicitly. Looping preview wraps into
the playback range; export performs one explicit finite range.

Within a channel, the outgoing span owns an exact interior key. Step holds the
left value until the next key, whose value applies at its own time. Before the
first and after the last key, hold the endpoint value. A single key is a
constant channel; an absent channel uses the frozen base value. Channel mute
restores that base value. Use the same boundary rules in preview, cook and CLI.

`EvaluateSequence` conceptually takes a retained plan, immutable base snapshot
and absolute time and writes a complete value-only override packet. It has no
wall clock, GPU calls or World mutations. The caller reserves output storage;
evaluation allocates nothing and returns an explicit status. Any failure
preserves its previous complete output. Scrubbing in any order and repeated
evaluation at one time produce the same values under the same numeric profile.

The adapter applies all overrides to a candidate extraction, then publishes it
atomically. Never combine the new camera with the preceding time's objects.
An accepted document revision and its pending renderer preparation are distinct:
retain the last drawable preview while preparing a replacement or after failure.

## Transform and camera channels

Use FoundationMath conventions: right handed, +Y up, local camera forward -Z,
column-vector transforms, radians and quaternion orientation. Authoring may
display degrees, but the saved schema declares units and converts at the UI
boundary. Reuse FoundationMath vectors, quaternions, `TransformTRS` and `Affine3`;
do not introduce sequencer-specific matrix arithmetic.

| Channel | Supported interpolation and validation |
| --- | --- |
| Translation | Step/Linear first; prepared Hermite/path motion in the generation phase; finite values in declared world units |
| Rotation | Step or shortest-path quaternion interpolation; finite unit keys, hemisphere continuity and a deterministic tie policy at a half turn |
| Scale | Step/Linear first; finite strictly positive components; no zero crossing, negative scale or shear keys initially |
| Visibility | Step only; controls render inclusion without creating/destroying the bound object |
| Camera lens | Step/Linear for supported continuous fields; projection-kind changes are cuts; validate all evaluated lens values |
| Camera selection | Nonoverlapping half-open intervals with exactly one camera throughout the export range; adjacent intervals meet without a gap |

Object tracks replace parent-local channels. Unanimated channels come from the
base local transform. Compose parents before children into world `Affine3`,
preserving shear produced by that composition. Initial binding rejects cycles,
unsupported parent extraction and base transforms that cannot be represented by
the requested local TRS override without loss. World-space position authoring
may be converted using a valid parent transform at the keyed time; do not label
that a world-space constraint at every later time. Reparenting tracks are deferred.

Use float64 world positions and float64 path origins. Existing scalar prepared
tracks store float32 values: prepare bounded local offsets, retain their origin
and validate the [geometry precision floor](curves-surfaces.md). Add the origin
in float64 when publishing camera/world positions. Requests exceeding the
precision budget fail preparation; silently narrowing large world coordinates
is unacceptable. Any missing general interpolation primitive belongs in Math
or Geometry, with its own tests, rather than another spline library here.

Use Step/Linear first to keep the traversal independent of camera-director C4.
Reuse `CameraSample` and its validator, then the renderer's view construction at
the actual captured extent. Do not bypass the renderer's depth convention adapter.
The camera is rigid: animated scale on a parent cannot enter its orientation or
projection. Initial sequence cameras are unparented world poses.

The runtime [prepared rail adapter](camera-systems.md#rail-cameras-and-cinematic-tracks)
can sample the same camera selection, lens and keyed orientation while supplying
position from a prepared geometry revision. The caller supplies the rail and its
timing for each selection interval. Source and cooked sequence documents continue
to represent the typed position, orientation and lens channel keys above.

Looking along a path is optional and uses Geometry's prepared transported frames
with authored roll and named cusp/up/closed-loop policies. Keyed orientations
are the baseline. Never differentiate noisy samples and improvise a global up
axis. Initial rotation tracks promise positional orientation continuity only;
they do not promise continuous angular velocity. Intentional long rotations
require intermediate keys with unambiguous adjacent arcs; winding/smooth
quaternion tracks need a later explicit contract.

For a zero dot product between adjacent quaternion keys, choose the endpoint
sign whose relative quaternion's first nonzero vector component in `(x, y, z)`
order is positive. Otherwise negate the endpoint only for a negative dot product.
This fixes the half-turn tie without a history-dependent choice; cook and runtime
must share it. Tests cover equivalent signed keys and exact half turns.

Cuts, seeks, loop wraps and definition/binding replacements signal a camera
discontinuity. Camera easing, shake and collision avoidance are off by default
for controlled tests. A later collision adapter must expose prevent, report-only
or ignore and record the selected policy and any result; geometry avoidance must
not silently change an authored benchmark path.

Only one enabled writer may own a binding/channel at a time. An ordinary
translation track conflicts with a path track that writes translation. Camera
pose writers and camera lens writers can coexist because their channels differ.
Reject conflicts with both track names; row ordering never changes the answer.

## Generate editable tracks

In **Preview**, select an enabled transform row or one of its keys. Choose
**Edit → Generate editable keys**. Put one time and value on each line, for
example `0.5 s: 1, 3, 0`. A bare integer is a tick. Times must increase and
land on whole ticks. Rotation values use the same degrees as the key editor.

| Generator | Editable output |
| --- | --- |
| Between poses | Keep every timed pose, including intermediate poses at uneven intervals. |
| Transform sweep | Keep only the first and last pose and interpolate between them. |
| Travel along path | Bake local translation or camera position from the timed controls and a positive duration. |
| Ease between poses | Start and stop gently at every listed pose, on the same line or arc. Works on position, rotation and scale tracks. |
| Anticipation | Select an interior translation key. Insert the sampled start of the lead and a pose opposing the next displacement, then return to the selected key at its original time. |
| Camera relative to selected World object | Select a moving object and a camera position track. Each control time samples the bound object's world transform. The local offset and rotation replace both camera channels. Use a rigid subject with unit scale. |

Choose **Preview** to see the affected row, key counts, range and interpolation.
**Compare original** switches between the last valid candidate and the accepted
motion at the current playhead and view. Look through the sequence camera to
inspect a camera move. An invalid update disables replacement and leaves the
last valid comparison available. **Cancel** restores the accepted sample.
**Replace keys** is one undoable edit, including both channels of a relative
camera. Save the sequence to persist the keys. Relative motion is sampled only
at the listed times. Add times around a tight turn, and explicitly regenerate
after moving the subject.

![Between poses with three timed positions and the last valid candidate displayed at revision 8](../assets/editor/sequence-generator.png)

*The candidate replaces two keys with three. At zero seconds, choose
**Compare original** to see the previous starting position without applying
the edit. The revision line identifies the image already on screen.*

### Ease a move

Two keys joined by a **Linear** blend start and stop at full speed. To make a
door, prop or camera ease in and out:

1. Select its position, rotation or scale track and choose
   **Edit → Generate editable keys**.
2. Choose **Ease between poses**. Each listed pose is a place where the motion
   comes to rest, so remove any line it should pass through at speed.
3. Choose **Preview**, scrub or compare, then **Replace keys**.

Ease inserts linear keys that follow `u²(3 − 2u)` between each pair of poses.
The motion never passes a pose or leaves the line or arc between them. **Bake
error** bounds how far playback may differ from that curve: metres for position,
degrees for rotation and a factor for scale. The key times and values you
entered stay unchanged. Repeated poses remain holds, and a pose with a **Step**
blend still jumps to the next one.

To retune the move, open the generator again and choose **Ease between poses**.
It offers the original poses instead of the inserted keys, including a pose whose
value you changed on the timeline. If you moved, added or removed a key, or edited
an inserted one, it lists every key so that no edit is lost. It also does this for
a track with too many poses to record. Delete the inserted lines first. To ease a
camera's position and rotation, ease both tracks from the same key times.

### Bake a timed path

Travel converts distinct waypoints to a centripetal Catmull–Rom curve. Repeated
adjacent positions pin holds. **Authored time** scales each waypoint time to the
requested duration and interpolates arc distance between waypoints. **Constant
speed** distributes distance uniformly between holds. A stationary path stays
still. Changing only duration keeps the path revision. The report shows the
prepared length, revision and a conservative position error in track units.
Rotation stays on the authored channel. **Retime camera rotation with position**
maps its keys to the same fractions of the new duration, preserving orientation
without resampling. All rotation keys must lie in the input span and map to
whole ticks. Clear the option to keep their original times. Object rotation
always keeps its original times.

The bake bisects on whole ticks. For a segment of length `L` and chord `c`,
a point at distance fraction `t` is within `tL` and `(1-t)L` of the endpoints.
Weighting the squared distances by `1-t` and `t` bounds squared deviation from
the chord by `t(1-t)(L²-c²)`. The implementation includes allowances for
distance inversion and precision. Linear playback approximates the prepared
motion within the reported bound. It need not have exactly constant speed.
Increase the key budget, duration or tolerance when subdivision reaches a limit.

For a box crossing, enter the obstacle's start X, end X and minimum permitted
track Y. Include the object's lower extent and the desired clearance in that
height. The check clips each baked segment to the closed X interval and tests
both clipped heights, including between frames. Use the reported tick interval
and waypoint to repair the crossing. This check assumes a fixed lower extent
and uses the track's coordinates throughout.

### Import a handheld camera take

A camera take records timestamped poses of a tracked device. Importing one adds
an ordinary sequence camera with editable position and rotation keys. The saved
sequence never reads the take again.

1. Start **Preview** on a saved or new sequence and put the playhead where the
   move begins. Look through the shot it should start from.
2. Choose **Edit → Import camera take…** and select a `.camera-take.json` file.
3. Set the calibration. **Starting shot** places the first tracked pose at the
   current view, or at the shot previewed while recording. **Tracking scale**
   corrects the device's metres. **Fit to marks** computes it from known
   positions in the take. **World units per metre** enlarges the move on purpose.
4. Choose **Preview**, then compare **Before import**, **Raw** and
   **Stabilized** at any time in the take. Select a row in the table to seek to
   that mark or gap.
5. Choose **Add stabilized camera** or **Add raw camera**. One undo removes it.
   The viewport stays in the sequence camera. Choose **Editor camera** to leave it.

**Stabilize over ±** sets the half window of a local quadratic fit. It removes
shake without flattening steady acceleration. **Position error** and **Rotation
error** bound the distance between the keys and that path. If the move needs
more than **Max keys**, the dialog reports the required count. Allow more keys
or a larger error.

![Import dialog with two gaps, eight known positions and raw and stabilized errors](../assets/editor/camera-take-import.png)

*The synthetic take after **Fit to marks**. Compare the two error columns. The
lost interval at 2.6 s and the recentering at 4.5 s have their own rows.*

A gap is never bridged silently:

| In the take | In the sequence |
| --- | --- |
| Tracking reported lost | Hold the last pose, then cut to the next one in the same tracking frame. |
| No pose for longer than the take's limit | Hold, then cut. |
| Recentered or recalibrated | Hold, then continue from the held shot. The true offset is unknown, so later marks measure the drift. |

An invalid file or an import that exceeds a limit leaves the sequence and its
cameras unchanged and names the value to repair. [Direct a virtual camera](phone-performance-capture.md#direct-a-virtual-camera)
covers recording, the file format and measured accuracy.

## Preview and editor interaction

### Author a sequence in the World viewport

Save the World, open **Sequencer** in the World toolbar and select **New
Sequence**. A new clip spans two seconds on the flick timebase. The outline
lists tracks and keys as text beside a canvas that shows the keys on a time ruler.
The World and its undo history stay unchanged while a sequence is edited.

![Sequencer above the World viewport: a track outline and time ruler, a refused key time with two repair buttons, and the crate drawn at its sampled pose](../assets/editor/sequence-timeline.png)

*Key time 0 s was refused because another key holds it. The typed value and the
last accepted preview stay, and the repairs appear beside the field.*

**Key an object.** Select an entity with a transform, move the playhead and pose
it with the viewport's Move, Rotate or Scale tool. **Set Key** stores the shown
channel at the playhead; seeking first returns to the authored sequence pose.
Object keys are parent-local. **Edit → Key World Position…** converts a World
position through the parent at that exact time. Escape cancels a drag.

**Key a camera.** Frame the shot and choose **Edit → Add Camera from View**. The
**View** choice switches between the **Editor camera**, the **Sequence camera** and
**Pilot camera**. Navigating the editor camera never changes a key. In Pilot,
navigation starts at the shot and **Set Camera Key** stores the new pose. **Cut
to Camera** starts a camera at the playhead. Object keys are untouched, so a
recorded action can be reframed freely.

**Edit a physical camera's lens.** The timeline shows the lens tracks of a
[physical camera](#physical-lens-tracks) with their units, such as
`f/2.8`, `1/50 s` and `infinity`, and edits, moves, shifts and removes their keys
like any others. The **Sequence camera** view fits the sensor to the viewport's
current shape. **Set Camera Key** stores only the pose of such a camera, because
its settings and lens tracks define the lens. Adding physical settings or a new
lens track still takes an edit of the `.luseq.json` file. An RT1 capture taken
from the **Sequence camera** view is a pinhole; the World camera's settings do not
apply to it.

**Edit keys.** Drag a key, or select its row and edit **Key time**, **Value** and
**Blend** below the outline. Dragging snaps to whole frames; hold Alt for the
exact tick. Every operation is also in the **Edit** and **Timing** menus and in
the row's context menu; none needs the Properties panel.

| Key | Command (with the outline or canvas focused) |
| --- | --- |
| Space | Play or pause |
| `[` and `]` | Previous and next key |
| `,` and `.` | Previous and next frame |
| Ctrl+Home, Ctrl+End | Playback start and end |
| S, F2, Delete | Set, edit and delete a key |
| C, M | Cut to camera, mute track |
| Alt+Up, Alt+Down | Move the track one row |
| `+`, `-`, `0` | Zoom in, zoom out, zoom to range |
| Ctrl+Z, Ctrl+Shift+Z | Undo and redo |

Shortcuts use Command instead of Ctrl on macOS.

**Retime.** **Shift Track…** and **Shift from This Key…** move one channel's keys
and leave the others alone. **Align to Key** copies the exact time of a key on
another track. **Timing** sets the display unit (seconds or frames), looping,
the playback range and the timebase. A time marked `≈` is rounded for display;
the key keeps its exact tick.

**Read the preview.** The line under the outline separates what the viewport is
*showing* from what was *requested* while an image is still on its way, with the
keys around each time. A late image never replaces a newer one. Play follows the
clock and may skip images; seeking to a time evaluates the same pose.

**Repair a problem.** A rejected edit appears beside the key editor with the
reason and up to two repairs, and the last accepted preview stays on screen:

| Problem | Repair offered |
| --- | --- |
| A key already has that time | Move to the next free frame, or replace that key after a confirmation |
| Two enabled tracks write one channel | Mute the named track |
| A turn of more than 180° between two keys | Add the middle key that keeps its direction |
| A target is missing | Rebind the row to the selected entity, or remove its tracks after a confirmation that lists them |
| A time has no whole tick in a new timebase | Names the time to move first |
| Positions too far from the origin | Names the track and the achievable resolution |

**Save.** **Save** writes the clip beside its World and lists it under **Sequences**
in Project Explorer. Opening it there, or through **Browse Sequences**, brings up
its World and timeline. Each clip keeps its own history. **Apply Pose to World**
is a separate World edit with its own undo; it stops the preview first.

Version-1 World bindings are pinned to the saved file, so save placement changes
before creating a clip. Version-2 bindings use the World and entity UUIDs.

### Key a hinge in the World viewport

In a default World, keep the existing door leaf and handle in their closed
poses. Choose **Add World Preset → Hinge** and use **Move** or the Transform
inspector to place its origin on the door edge. The hinge has no mesh.
Leave its scale at (1, 1, 1) so the assembly rotates rigidly.

Select the leaf and handle together in the hierarchy, right-click the selection
and choose **Set Parent (Keep World Pose) →** the hinge. The Editor converts
both Transforms to parent-local coordinates in one World undo step. Each
primitive keeps its mesh, material, scale and entity key. Use the same menu
to move the selection to another hinge or back to **World Root**. Detach
children before deleting their hinge. A missing parent, a cycle or an
out-of-range local Transform leaves the previous World in place.

1. Save the World and select the hinge in the hierarchy. For an imported
   assembly, select the mesh with the authored pivot and its existing children.
2. Select **New Sequence**. At tick zero, choose the **Rotation** channel and
   **Set Rotation Key** to capture the closed pose.
3. Move the playhead to the opening time. Drag a ring with the viewport's
   **Rotate** tool to pose the hinge and select **Set Rotation Key**.
4. Drag the playhead to inspect the swing, then **Save** the clip.

Transform-only hinges support Sequencer preview. **Interact Sequence** in Play
still requires an imported mesh target and one enabled rotation track.

### Rebind a rotation after saving a version-1 World

Saving any World edit can change the file digest, even when the target did
not change. Save the World, then reopen the clip from **Browse Sequences**
or Project Explorer. Sequencer looks up the original entity ID in the
saved World. Selecting another entity cannot redirect the track.

Review the clip and World paths, target name and ID, key count and old and
new SHA-256 digests. **Cancel** leaves the clip untouched. **Rebind and Save**
updates the digest in the clip and starts preview. Scrub to check the
motion. The sequence ID, track and keys stay the same. **Undo Rebind**
restores the previous binding in the timeline. Choose **Save** to write it
back, or **Redo Rebind** to return to the new binding.

If the target is missing or no longer supports rotation, restore the
original entity and its transform, save the World and reopen the clip.
Version-2 UUID bindings keep their usual open and preview workflow.

### Play a saved rotation on Interact

In **World**, select the imported mesh named by the saved rotation binding.
Add **Interact Sequence**, enter the project-relative `.luseq.json` path,
and set **Reach** in metres. Save the World. For a version-1 World,
[rebind the clip](#rebind-a-rotation-after-saving-a-version-1-world)
before starting Play.

Choose **Play This World** with Raster. A fresh **Interact** press in reach
plays one enabled rotation track on the Play clock. The mesh pivots around
its authored origin and its children follow. The clip plays once per
session and holds the final pose. Play prepares and embeds the clip, so it
reads no loose source asset at runtime. A stale or unsupported clip names
the owning entity during preparation. Any **Static Collider** on the animated
entity or its descendants moves rigidly with the accepted pose and yaw; if a
candidate pose would overlap the player (for example while closing), both the
render pose and collision pause together until the path clears. A pose rejected
by Raster preserves both. Preparing a collider under a non-uniformly scaled or
sheared parent fails with a repair naming the collider and its parent scale.
Sound and screen fade use separate actions.

### Play a saved camera shot on Interact

**Interact Sequence** also accepts a clip that contains only perspective
sequence cameras, such as an [imported take](#import-a-handheld-camera-take).
Add it to any entity. The player presses **Interact** within **Reach** of that
entity's pivot.

The shot plays on the Play clock while the player stands still. Hold left or
right to scrub at four times normal speed. Press **Interact** again to leave.
The walking view returns at the end, and the shot can be replayed. Cuts, lenses
and keys come from the prepared snapshot. Play needs neither the source clip
nor the recording device. If Raster rejects a shot view, that view is never
shown. The shot stops and the walking view returns.

A clip that mixes cameras with an animated entity is rejected during
preparation. Save them as two clips.

### Preview contract

The World viewport remains the visual surface. The built-in views (Solid, Albedo
and Lit) and the project render graph draw the same sampled poses and hidden
objects. A baked object that the sequence moves uses its realtime material until
the preview stops, because its lightmap belongs to the authored pose.

Edits, menus, keyboard commands and context menus share document operations, and
one drag is one transaction. A rejected edit keeps the accepted draft, the typed
input and the last drawable image. Deleting tracks and rebinding keep one undo
step. Auto-key is off: a viewport manipulation previews a candidate and **Set Key**
commits it. The native editor can [render a graph](#render-a-project-graph).
The [capture command](#run-a-sequence-capture) renders the corridor fixture.

Interactive playback may skip presentations to follow its preview clock; export
never skips requested frames. Each preview sample still uses absolute time.
Leaving preview drops the overlay, including after deletion, project close or
failure. It must not restore an old copied World over newer authored edits.
Edits prepare a new base/sequence pair; callbacks carry document, sequence,
World and generation identity so stale work cannot publish.

## Capture execution

### Render a project graph

1. Save the World and sequence. Build and show the selected accumulating graph
   output in the World viewport. Resolve any missing bindings and enter Preview.
   For a direct light already present in the World, **Visibility: Hide** removes
   its contribution to the project graph until a **Show** key. Built-in views
   do not preview changes to lights.
2. Choose **Edit → Render image sequence**. Set the extent, whole frames per
   second, positive seed and two sample targets. Proof quality must be lower
   than full quality. A graph without an admitted accumulation output cannot
   render this profile. If its capture package is preparing, wait for the
   build to finish and reopen the dialog.
3. Choose **Render proof** and a writable parent directory. Inspect the first,
   middle and last frames plus up to two on each side of the first camera cut.
   The list identifies the absolute ordinal, exact tick fraction and camera
   binding. To inspect a bound mesh, select it in the World before opening the
   dialog and enable the framing check. The proof shows projected World bounds
   as fractions of the image, the change in viewing angle in radians and the
   horizontal direction of the projected center within each shot. A displacement
   of at most 0.001 frame widths reads as still. These measurements describe the
   bounding box, independent of occlusion. Only the author changes the cut.
4. Choose **Render all** in the same dialog to keep the same frozen inputs.
   Each run creates a fresh directory. Close the dialog to change the settings
   or edit the sequence and make another proof.

The native adapter freezes the sequence bytes, World extraction and selected
graph package. It rebuilds a private graph from that package for each sampled
pose and waits for the capture to complete. The runtime runner accepts sparse
absolute ordinals in `SequenceCaptureRunDescription::Proof`. It maps seed plus
ordinal into the nonzero revision space, with wrap from the largest revision
to one. Neither delays nor skipped proof ordinals affect this mapping.
`run.json` records the proof list, sample target and seed under `renderer`.
Each graph record includes the sampling revision, invocation count including
declared warm-up, linear filename and SHA-256. The runner validates the capture
header, extent, revision, completion flags, finite values and every pixel count
before publication. Only a manifest entry commits a PNG and its linear file.
These files do not archive all external dependencies for later replay.

The [installed SDK lighting fixture](../../tests/sdk_consumer/sequence_capture/CMakeLists.txt)
uses the ComputeBvh configuration and a diffuse receiver. Configure that
directory against an installed SDK, build and install into an empty prefix.
Run `python3 tests/sdk_consumer/sequence_capture/verify.py <prefix> <new-directory>`
to compare isolated, unlit, full, delayed and failed runs. The control keeps the light
off at the cut. The other runs compare the center pixel of the first lit frame
within 0.00001 linear RGB distance or inject a preparation failure before
submission. This checks a direct light and independent images. It does not
qualify asynchronous indirect lighting, browser export or other adapters.

On software Vulkan (llvmpipe, Debian 13) at `e14a6c1b7`, each center channel
measured 0.15915494 in the isolated, full and delayed post-cut frames, matching
the diffuse response of 0.5 divided by π. The unlit control measured zero.
The injected preparation failure left only the pre-cut frame in the manifest.
The run started with an empty shader cache and used `GALLIVM_PERF=nopt` to
reduce llvmpipe compilation time.

### Freeze and preflight

Starting a job snapshots the saved sequence, World, extraction bindings,
resolved assets, graph generation/configuration/output, capture profile and
preset. Unsaved documents must be saved through the normal save workflow first;
failed save leaves drafts intact and starts no job. Retain exact source/package
bytes or content-addressed copies for the run; storing paths alone cannot freeze
files that a subsequent build replaces. Later editor changes do not enter it.

Preflight validates every active channel, all bindings, camera coverage, frame
range, time arithmetic, extent, scene/renderer admission and output route.
Animated values require whole-span checks where constraints can fail between
keys, especially cubic lens/scale values. It verifies the selected renderer can
update the animated scene and resets it correctly; a camera-only implementation
must report unsupported object animation rather than ignore tracks.

Check memory/readback capacity and estimated disk use with checked arithmetic;
disk estimates are advisory because free space can change. Never raise an
authored limit implicitly. A stale/unbuilt package offers the existing explicit
Build operation; a sequence export never silently compiles a different draft.
Unsupported graph features or renderer profiles are explicit failures with the
required next step. No silent raster/CPU fallback is permitted for a test run.

### Per-frame transaction

```text
Preflight -> Preparing -> Evaluating -> PreparingScene -> Rendering
                         ^                                |
                         |                                v
                         +---- Committing <- Encoding <- ReadingBack
                                  |
                             Finalizing -> Complete
```

Each arrow represents an explicit Ready/Pending/failure boundary. The runner:

1. Evaluates the complete override packet at the exact requested time.
2. Extracts the matching scene/camera and waits for its private producer to be
   Ready. Geometry/transform changes may require acceleration rebuilds; never
   capture the last drawable frame as if it were the requested candidate.
3. Resets per-image render history and stochastic state under the preset, then
   renders a raster image or converges an admitted graph to its exact sample
   target. The evaluated scene and camera stay frozen throughout those samples.
4. Waits for readback completion, retaining producer/consumer ownership and GPU
   resources until their completion tokens retire. Encoding cannot read an
   unfinished buffer. Device loss fails the job with the failing frame ordinal.
5. Encodes into temporary files, publishes the required files, then commits a
   frame record to the run manifest. Only that record makes the frame complete.
   Advance sequence time only after commit. The initial runner permits one
   frame in flight; parallel capture is not needed for correctness.

Service work is bounded and nonblocking on the current owner thread. A worker
may encode/write owned completed CPU buffers; it cannot call RHI or borrow
mutable scene storage. GUI responsiveness and offscreen GPU workloads need
separate measurements. Do not claim that bounded CPU service prevents long GPU
dispatches; use the existing capture-profile/tile contract for expensive graphs.

Cancel stops new work and reaches a safe retirement boundary. Preserve committed
frames, mark `Cancelled`, and remove only owned temporary files after their
writers finish. A stopped/partial single-frame accumulation is diagnostic data,
not a completed sequence frame. Failure records `Failed`, its first cause and
ordinal. Completed images remain inspectable. Disk-full errors identify the
directory and offer export to another location; GPU failures name backend/device
and offer a new run after recovery.

### Render modes and history

The required mode is **Independent images**. Each output ordinal starts with
empty temporal history and the same explicitly derived initial sampling policy.
Derive a stable stochastic identity from the sequence/run seed and absolute
frame ordinal, independent of wall time, worker order, readback delay or retries.
Current render-graph capture uses scene revision in sampling; the adapter must
map this identity deterministically into that input, record it, and prove it is
decoupled from incidental editor revision counters before claiming resume parity.

Raster capture is a single completed draw of the selected output. Reuse the
private producer model, but do not inherit `ViewportRasterCapture`'s 64-frame
cap as an export convergence rule. Accumulating ray routes use
`RenderGraphCapture` and its exact target/count/failure contract. In neither case
does render sample count advance sequence time.

Temporal reconstruction, exposure adaptation and other history-dependent graph
features need declared reset support. Otherwise reject them for independent
images. A later **Continuous traversal** mode may retain history across adjacent
frames with explicit warm-up, cut reset and seek/replay rules; skipped output
frames would still require history advancement. That mode is a distinct test
profile, not a transparent optimization of independent images. Motion blur
requires shutter-time scene evaluation and is deferred, rather than approximated
by accumulating different camera times in the existing frozen-frame API.

Graph capture is not a reference oracle. Optional reference comparisons use
the existing CPU oracle and GPU reference with the same sequenced inputs and
[reference parity requirements](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement).
No new transport or material feature is part of this proposal.

## Artifacts, reproduction and test use

Create a fresh run directory; do not overwrite existing frames. The SQ1 runner
writes this layout into an existing directory:

```text
out/captures/entrance/run-0001/
    run.json
    frame-000000.png
    frame-000001.png
    frame-000000.lurgcap   # accumulating graph profile only
```

PNG is the required viewable output. For accumulating graph comparisons, also
save the existing `.lurgcap` linear values and exact counts. Reference captures
retain their own existing format. Raster PNG comparisons are display-space
tests; never infer linear radiance by treating display bytes as linear values.
Additional linear raster formats require an explicit renderer/encoder contract.

The manifest has a schema version and records:

- Sequence/World identities and hashes, dependencies, generator provenance and
  source/cooked revisions; frozen inputs sufficient to rerun or a precise list
  of unavailable content-addressed dependencies.
- Engine/toolchain build, renderer/backend/device/driver, graph/package/capture
  profile hashes, configuration/output route, selected capabilities and extent.
- Timebase, rational output rate, frame range/step, track/binding identities,
  history mode, seed policy, sample target, exposure and display encoding.
- Per frame: absolute ordinal and exact rational time, camera identity/pose/lens,
  the resolved `optics` of a camera with physical settings,
  evaluated scene identity, stochastic identity, file hashes, committed sample
  counts and diagnostics. Profiling times are observations, not test inputs.
- Run state (`Running`, `Complete`, `Cancelled`, `Failed`), committed frame set
  and first failure. `Complete` requires all requested records and files.

Write files and manifest replacements transactionally in the destination's
supported filesystem. A crash between file publication and manifest commit
leaves uncommitted files, never invented success. On reopening, validate hashes
and treat those files as incomplete. Preserve the accepted manifest on a failed
replacement. Browser export has its own storage/publication contract.

Resume is admitted only for independent images with identical frozen inputs,
numeric profile and render settings, verified file hashes and a tested seed/reset
contract. Initially a partial run may be inspected and the traversal restarted
in a new directory; do not claim automatic resume before that evidence exists.
Retain absolute ordinals when rendering a subset, so a subset and full run can
be compared directly.

The same prepared evaluation and capture runner should serve the editor and a
future installed-SDK/CI executable. A CLI request names World, sequence, preset
and destination and returns nonzero for invalid, unsupported, cancelled or
failed runs. This is an interface requirement, not existing command syntax.
Separate capability skips from passes in CI.

## Run a sequence capture

The command renders a sequence's cameras, object transforms and visibility as
independent raster images. The installed
`Ludus::RuntimeSequenceCapture` library (`modules/runtime/sequence_capture`) has
three parts, and the `ludus-sequence-capture` command
(`tools/sequence-capture`) drives them for the built-in corridor World.

| Header | Contract |
| --- | --- |
| `plan.hpp` | `TryPrepareSequenceCapture` validates the definition, rejects an enabled object track that its target cannot accept as `UnsupportedAnimation`, resolves bindings against the catalog (pinning the World identity and digest), checks rate, extent, encoded image size and range, then samples every requested ordinal. `TryGetSequenceCaptureFrame` maps one absolute ordinal to its exact time, selected camera and camera values, and `TryExtractSequenceCaptureOverrides` its object overrides. |
| `runner.hpp` | `SequenceCaptureRunner` advances one step per `Service` call with one frame in flight. It publishes `frame-NNNNNN.png` only where no file exists, then replaces `run.json` through a compare-and-swap of its own last revision. The manifest record commits the frame; sequence time advances only after it. Failure and `Cancel` abandon the frame in flight and keep committed images. |
| `raster.hpp` | `RasterSequenceFrameRenderer` draws through `RasterViewport` on a headless device. Each frame poses a new scene snapshot from the overrides and omits hidden targets; the base scene stays unchanged. It waits until the requested view is drawable (`RasterViewport::HasPendingView`), draws once, waits for the submission and reads the display image back in bands. It releases each ticket and the display lease only after copying their bytes. |

Absolute ordinals count from the playback start tick. Each frame is sampled from
its ordinal alone, so a subset run and a complete run render an ordinal
identically. Every image starts without history; the raster profile has none
to reset. `CameraSample::DiscontinuityRevision` carries the camera-selection
interval, so a cut is visible to the renderer.

### Run the corridor fixture

Configure a native build with tests and the pinned shader tools, for example
`./init.sh --cli --with-tests --with-editor --preset-only macos-clang-debug`.
The command is built and installed only where the renderer shaders compile
(not on Windows yet). Then run:

```bash
mkdir -p out/captures/corridor
out/build/macos-clang-debug/tools/sequence-capture/ludus-sequence-capture \
  --sequence tools/sequence-capture/fixtures/corridor.luseq.json \
  --output out/captures/corridor
```

Expect 96 committed images and a `complete` manifest. On Linux, run the same
command with `env -u DISPLAY -u WAYLAND_DISPLAY` to confirm that no X11 or
Wayland compositor is needed. It still needs a Vulkan loader and a driver;
Mesa lavapipe is enough. The installed SDK puts the command in `bin/`.

| Option | Meaning |
| --- | --- |
| `--sequence FILE` | `.luseq.json` source. It must name the corridor World and its digest (`acceptance.py --world-digest` prints it). |
| `--output DIRECTORY` | Existing directory without `run.json`. Create it first; a run never overwrites earlier images. |
| `--world corridor` | The only World this command renders. For project Worlds, use the native editor graph job. |
| `--width`, `--height` | Image extent, default 320 by 180. The encoded image must fit 32 MiB. |
| `--rate N[/D]` | Output rate, default 24; `N` means `N/1`. Both parts must be positive. |
| `--first`, `--count` | Absolute ordinal range; a zero or missing count runs to the playback end. |
| `--preparation-delay-polls`, `--readback-delay-polls` | Test fault injection: hold a prepared view, or a completed readback ticket and its display lease, for that many polls. |
| `--timeout-seconds` | Cancel when one setup stage or frame makes no progress for this long, default 600. At most 18,446,744,073, so the wait fits in nanoseconds. |

Exit codes: 0 complete; 1 usage; 2 invalid or unsupported sequence; 3 no
usable device, with the backend named and nothing written; 4 output directory
unavailable or already used; 5 a frame failed. On a failed or cancelled run,
the committed images stay valid. Start again in another directory.

`tools/sequence-capture/fixtures/corridor_objects.luseq.json` animates objects in
the same World: a landmark that moves and rotates, a turning box and a visibility
step on the frame of the cut.

`run.json` (`format` `ludus.sequence-capture`, version 2) records the state
(`running`, `complete`, `cancelled` or `failed`) and the first failure with its
ordinal. It also records the sequence identity and SHA-256, the World,
backend, adapter and renderer profile, and the history mode. Run fields are
the timebase, playback range, rational rate, ordinal range and extent. Each
frame record holds its ordinal and exact time (`tick` plus
`numerator/denominator`), the selected camera binding and interval, the
position, orientation and lens, and the image name and SHA-256. Its `objects`
member (new in version 2) holds the number of object overrides and the SHA-256 of
their sampled values, so two runs can prove that they drew the same poses. On Mesa the
adapter name identifies the llvmpipe driver. The RHI does not report driver
versions.

### Acceptance evidence

`ludus_runtime_sequence_capture_tests` (CPU, every pull request) checks
96 frames at `n / 24` seconds and the analytic first, middle and last cameras
across the cut. A 30000/1001 rate keeps exact fractional ticks. It also covers
subset and full sampling parity, rejected settings that preserve the plan, World
digest pinning and PNG structure. Object cases check that each frame samples at
its own time, that retiming one channel or reframing the camera leaves every
other override equal, and that a track its target cannot accept is refused. A fake
renderer delays every frame. All 96 ordinals still commit in order, no image
appears before its record and delayed and prompt runs write identical bytes.
The tests also cover failure, cancellation and refusing to overwrite.

`ludus_sequence_capture_acceptance` runs the command on the device with
`DISPLAY` and `WAYLAND_DISPLAY` removed. Linux CI uses lavapipe; macOS uses Metal.
It checks the following, independently of the engine:

- The complete run commits exactly 96 images in order while preparation and
  readback are delayed. Manifest hashes match the files, and it prints the
  backend and adapter.
- Every time equals `n * 48000 / 24` ticks exactly. Every camera matches the
  fixture's keys.
- The red landmark's centroid lies within 2 pixels of a separate pinhole
  projection in frames 0, 47, 48 and 95. The landmark appears more than
  20 pixels apart on the two sides of the cut, and the manifest names camera
  1, then camera 2.
- Ordinals 47 and 48 captured on their own, without delay, match the complete
  run's times, cameras and pixels.
- A control sequence yaws the target camera 15 degrees. Its frame 48 fails
  the same landmark check.
- With `corridor_objects`, the moving landmark matches its own projection, the
  turned box ends where its outermost corner projects and the hidden object
  disappears exactly at frame 48. The last frame captured alone has the same
  object digest and pixels within one step as in the complete run.
- Rerunning into a used directory, binding a missing object and, on Linux,
  pointing `VK_ICD_FILENAMES` at a missing driver are refused without
  committed images.

Limits: the profile is `raster-flat-unlit`. Corridor colors are authored flat
materials; there are no scene lights, shadows or lit materials. Images are
display-encoded sRGB RGBA8 PNGs with stored (uncompressed) deflate blocks;
they are larger than compressed PNGs and contain no linear radiance. A run
admits at most 16,384 images. Resume, browser export, Windows, and Worlds
other than the corridor remain later phases.

### Editor acceptance evidence

`ludus_editor_world_sequence_timeline` runs every pull request with the Properties
panel absent. It covers concurrent tracks with mute, undo, save and reopen;
conflicting writers; retiming; keyboard editing in the outline; shear under a
scaled parent; world-position keys; requested and presented times while images lag;
drag snapping, Escape and selection across zoom; alignment; looping, the exclusive
end and visibility steps; exact timebase conversion; long turns; reframing;
isolated sequences and missing targets; the precision limit; and **Apply Pose to
World**. Each case checks that the World document and file stay unchanged.

The `[sequence-viewport]` case renders on the device: it checks that tracked poses
reach the pixels, that a hidden object disappears and that the last image survives
a failed edit. It needs `portable-raster`; the evidence so far is lavapipe.
[#4503](https://github.com/The-Ludus-Project/Ludus/issues/4503) tracks the
physical Vulkan, Metal, D3D12 and WebGPU object-track gaps.

In batch [52477526652](https://github.com/The-Ludus-Project/Ludus/actions/runs/52477526652)
(`e4ea8521f`, containing PR #4364 merge `6edffaa76`), the Linux Editor job
passed `ludus_gameplay_sequencer_tests`, `ludus_sequence_format_tests`,
`ludus_sequence_content_tests`, `ludus_runtime_sequence_capture_tests`,
`ludus_player_sequence_tests`, `ludus_editor_world_sequence_rebind` and
`ludus_editor_world_sequence_timeline`, and the Development and SDK job passed
the installed-SDK consumer (`ExerciseInstalledSequencer()`, including
`ExerciseInstalledSceneExtraction()`). All four Linux ASan/UBSan shards,
formatting, static analysis, browser software GPU tests, Windows MSVC/D3D12
jobs and the macOS native/oracle jobs also passed; `native / macOS ASan and
UBSan` was cancelled, so promotion to `main` remains pending.

The generator tests reopen saved clips and compare nine quarter-second
samples from the capture plan with the World preview. They cover a manually
edited intermediate pose, anticipation, a held arc with clearance, camera
retiming and a camera relative to a turning object. The two endpoint samples
of the turn agree with the local offset. Halfway through the turn, the straight
chord misses the four-metre radius by about 1.172 m. Add intermediate times
for a closer fit. The Vulkan viewport test switches back to the original
before a candidate is presented, compares both images again after an invalid
edit and checks the restored image on cancellation.

The anticipation trial still needs an author to compare editing time and
corrections with manual keying, locate the first change and judge whether the
comparison helps. Automated pose checks cannot answer those questions.

These author trials from the SQ2 plan need people and have not been run: spatial
motion traces and trajectory scrubbing, spatial markers, low-resolution scrubbing,
performed motion, adjustable drag precision, coupled dolly and zoom, paint-style
muting, and density or overview strips. They are tracked in
[#4504](https://github.com/The-Ludus-Project/Ludus/issues/4504); add one only
after authors report the problem it addresses.

## Integration and ownership

| Owner | Reuse and required addition |
| --- | --- |
| FoundationMath / FoundationGeometry | Existing checked transforms, quaternion operations, prepared paths, scalar tracks, distance maps and transported frames; add general missing kernels here |
| FoundationIdentity / Content identity | Existing durable IDs; resolve through source adapters and preserve the explicit legacy World route |
| `SequenceFormat` (SQ0) | Header-only Base-dependent cooked tags, versions, widths and limits; serialize fixed-width fields explicitly, never host structs/padding |
| `SequenceContent` (SQ0) | Source parsing, canonical writing, validation, deterministic cooking and validating decoding; depends on runtime math/evaluation contracts, never the renderer |
| `GameplaySequencer` (SQ0) | Typed immutable plan, binding resolution against an adapter catalog, binding/channel conflict checks and allocation-free absolute-time evaluation; depends on Foundation and GameplayCamera, not Qt, Platform, RHI or World component layouts |
| Scene adapter (SQ2) | `scene_extraction.hpp` samples portable override packets. The editor's `sequence_scene_adapter` builds the catalog from a World and applies packets to the preview extraction; the capture command does so for the corridor. World access stays outside GameplaySequencer |
| GraphicsRenderer | Existing `CameraSample` adapter, scene submission, GPU ownership and `RenderGraphCapture`; add the missing portable raster single-frame capture boundary |
| `RuntimeSequenceCapture` (SQ1, SQ2) | Preflight, the one-frame-in-flight runner, its committed-frame manifest and the `RasterViewport` producer with object overrides; no editor or Qt dependency. The runner validates graph output and the native editor owns World freezing and graph submission |
| Editor / CLI | Document commands, sequence editing, job controls and filesystem/export adapters; both call the same runtime runner |

SequenceFormat's wire records store identity bytes; typed UUID conversion belongs
above that Base-only boundary. The decoder currently lives in SequenceContent
beside the cooker, as GeometryContent's does; see the SQ0 evidence note. Prepared storage has explicit owners; borrowed views cannot outlive a
plan/snapshot revision. Public APIs use Ludus types, bounded views and explicit
status/output-preservation contracts, with `noexcept` on evaluation/service
paths. Document each new public declaration with Doxygen when implemented.

Existing [`RenderScene`](../../apps/editor/src/internal/render_scene.h) and
[`WorldDocument`](../../apps/editor/src/internal/world_document.h) are editor
adapters, not portable engine APIs. Do not link RuntimeSequenceCapture to Qt to
reuse them. Extract the narrow data/submission boundary needed by the runner,
preserve existing publication ownership and add SDK-consumer evidence.
[`ViewportRasterCapture`](../../apps/editor/src/internal/viewport_raster_capture.h)
and [`ViewportGraphCapture`](../../apps/editor/src/internal/viewport_graph_capture.h)
demonstrate private producer lifetimes; their UI/file helpers remain editor-side.

Native export is the first qualification target. Browser editing/evaluation
should retain the same asset/timing semantics, but multi-image download, memory
budgets, offscreen GPU capabilities and cancellation require separate acceptance.
An unavailable browser export explains the limitation and offers saving the
sequence/preset for a supported native runner. Do not advertise native filesystem
or GPU behavior as browser support.

## Delivery and acceptance

The separate [phone performance capture plan](phone-performance-capture.md#delivery-plan)
proposes character and dialogue bindings for a playable shot. Its
[timing contract](phone-performance-capture.md#share-a-clock-with-sequencer)
covers voice scheduling, cuts, seeks and handoff to gameplay. SQ0–SQ4 retain
their camera, object and image capture scope.

| Phase | Deliverable | Required evidence |
| --- | --- | --- |
| SQ0: asset and sampler (implemented) | Schema, bindings, preparation, Step/Linear TRS, quaternion rotation, visibility and camera/lens/cuts | Boundary/time overflow, duplicate keys, unit/finite checks, channel conflicts, parent validation, missing bindings, precision and output preservation; reordered seeks equal direct evaluation |
| SQ1: camera traversal capture (implemented; see [evidence](#acceptance-evidence)) | Camera-only sequence, independent raster images, runtime runner and SDK/CLI consumer | Exact frame count/times; no skipped frames under injected preparation/readback delay; source pinning; offscreen readback ownership; same ordinal in subset/full capture; reset evidence |
| SQ2: editor and object tracks (implemented; see [evidence](#editor-acceptance-evidence)) | Shared sequence commands, pilot/Set key, override extraction, animated object capture and complete UI failure paths | Properties-hidden edits, cancel/Undo, World save unchanged by playback, rejected edits preserving drafts, stale jobs, last drawable during pending/failure and correct new publication |
| SQ3: generators and converged graphs | Path/distance timing, generation preview/transactions, graph capture profile and linear artifacts | Bounded path error, frame reset/seed repeatability, exact per-image counts, animated scene rebuild correctness, graph and raster profile distinction |
| SQ4: operational qualification | Validated resume if supported, CI fixture, native platform matrix, separately qualified browser capabilities | Cancel/device-loss/disk-full/crash recovery, hashes, memory bounds, SDK parity, complete manifest criteria, visual and numerical comparisons |

SQ1 establishes the camera-only raster test path. The requested object-track
feature requires SQ2; generated traversal and converged graph workflows require
SQ3. No phase is complete merely because the editor timeline looks plausible.

The built-in acceptance fixture contains an entrance, a corridor with visibly
distinct near/far objects, an occluder and a final target. A 4-second, 24-fps
camera track exported over `[0, 96)` produces exactly 96 images at times
`n / 24`; the terminal pose key at 4 seconds is excluded. Check the first,
middle and last sampled camera poses analytically. Use authored lighting and
record the renderer profile's lighting limits.

Add one positive-scale object translating behind the occluder and rotating,
plus a visibility step on a second object. Include parent-local composition,
a camera cut on an exact frame boundary and both legacy and UUID binding cases.
Record projected landmarks/visibility expectations so a frozen camera, stale
transform or wrong output route cannot pass on image count alone.

Repeat the fixture with different GUI service cadence and injected GPU/readback
delays. Evaluated transforms, rational times and selected inputs must match;
pixel hashes are required only within a qualified deterministic renderer/device
profile. Cross-device comparisons use declared absolute/relative pixel error,
image metrics and, for stochastic graphs, statistical tolerances over raw linear
outputs. Establish thresholds with evidence; sequence determinism alone does not
promise bit-identical GPU floating-point results across drivers or backends.
Register the runnable case and evidence in the existing
[benchmark scene guide](../development/benchmark-scenes.md) when implemented.

## Consulted references and departures

Thanks to Epic Games for [Cinematics and Sequencer](https://dev.epicgames.com/documentation/unreal-engine/cinematics-and-movie-making-in-unreal-engine),
especially Tracks, Cameras and Rendering: the object/camera track authoring model
and separate image-output job inform this workflow. Ludus starts with a typed
kinematic evaluator and does not adopt the broader non-linear editing framework.

Thanks to Epic Games for [Image Settings](https://dev.epicgames.com/documentation/unreal-engine/cinematic-rendering-image-quality-settings-in-unreal-engine),
especially Output and Anti-Aliasing: explicit frame ranges, output rate and
sampling controls inform preflight. Ludus initially isolates each time sample;
temporal shutter sampling, warm-up and history-dependent rendering need their
own contracts rather than being inherited as implicit export settings.

Thanks to the Blender documentation contributors for
[Rendering Animations](https://docs.blender.org/manual/en/latest/render/output/animation.html):
image-sequence output informs retaining completed frames after interrupted work.
Ludus adds explicit committed-frame manifests and hash checks; restart/resume
claims require its own tests. These are workflow references, not copied code.
Carry concise source attribution into affected implementation boundaries when
these ideas are implemented, following the contributor guide.

Thanks to Charles Csuri for [*Computer Animation*, SIGGRAPH '75, pp. 95–96](https://ohiostate.pressbooks.pub/app/uploads/sites/45/2017/09/animation-csuri.pdf#page=4):
ANIMA's explicit mapping from action time to film frame number informs
`TryGetSequenceCaptureFrame`. Ludus derives each frame from its absolute ordinal
with exact rational arithmetic rather than stepping frame by frame.

Thanks to Christopher Horvath and the Facebook contributors for
[Flicks](https://github.com/facebookarchive/Flicks) (README, "Details"): the
705,600,000 ticks-per-second unit that divides common frame and audio sample
rates becomes `FLICKS_PER_SECOND`. Ludus keeps its integer-tick and exact rational
rate model instead of a `std::chrono` duration, and adopts no code.

Thanks to Sascha Willems for [*Headless Vulkan examples*, Headless rendering](https://www.saschawillems.de/blog/2017/09/16/headless-vulkan-examples/#headless-rendering):
its bounded submit, wait and readback sequence informs `RasterSequenceFrameRenderer`,
which uses the portable RHI's submission tokens and readback tickets instead of
raw Vulkan.

Thanks to Amy Pavel, Björn Hartmann and Maneesh Agrawala for [*Shot Orientation
Controls for Interactive Cinematography with 360 Video*, UIST 2017](https://people.eecs.berkeley.edu/~bjoern/papers/pavel-orientation-uist2017.pdf):
aligning important content across shot boundaries informs the cut landmark
check. Ludus asks the same attention-continuity question of a conventional
raster cut with authored poses, and adds a misoriented control shot.

The SQ2 acceptance cases adapt published interaction and animation work, as
reviewed in [issue #1189](https://github.com/The-Ludus-Project/Ludus/issues/1189).
Thanks to the authors:

- Ronald J. Hackathorn, [*Anima II: A 3-D Color Animation System*](https://ohiostate.pressbooks.pub/app/uploads/sites/45/2017/09/animaII-hackathorn.pdf),
  SIGGRAPH '77, §3.3: independent object motions on one timeline.
- Julian Gomez, [*Twixt: A 3D Animation System*](https://diglib.eg.org/items/c3111e0c-4a39-46c5-8c66-051e17651ab5),
  EG '84, §§2.2, 3.1 and 3.3: retiming one parameter track.
- Mina Huh et al., [AVscript](https://www.yihaopeng.tw/pdf/CHI23_AVScript.pdf#page=6), CHI 2023,
  §§4.2.2–4.2.3: a navigable textual outline, here of exact authored keys.
- Nadia Magnenat-Thalmann and Daniel Thalmann, [*Subactor Data Types as Hierarchical Procedural Models for Computer Animation*](https://diglib.eg.org/items/355f283c-4494-49bf-9c2b-7ba71ff4bb54),
  EG '85, §§1–3: local motion inside a moving parent.
- Scott Snibbe, [*A Direct Manipulation Interface for 3D Computer Animation*](https://diglib.eg.org/items/95c4fae6-022a-40a8-a2b0-b37bb3bb5ea3),
  EG '95: a spatial goal at an explicit time, here a parent-local key.
- Paul André et al., [*Continuum*](https://www.cs.cmu.edu/~pandre/pubs/continuum-uist07.pdf), UIST 2007:
  hierarchical detail independent of temporal zoom.
- Shen et al., [CAST+](https://www.yunhaiwang.net/tvcg2024/castplus/CASTPlus.pdf), TVCG 31(2):
  aligning keys across tracks, here without a persistent link.
- Andrew J. Hanson, [*Quaternion Applications*, part I](https://legacy.cs.indiana.edu/ftp/hanson/Siggraph12QuatCourse/course_20_2012.part1.pdf),
  SIGGRAPH Asia 2012: rotation direction through intermediate orientations.

No code was adopted from these works.
