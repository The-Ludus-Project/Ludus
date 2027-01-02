# Human character generation

**H0–H7 implemented, H8 in progress.** Start with one full-body human family. An artist should
be able to change a person's proportions, keep the same face, try an outfit
and see that person walk in a packaged game. The first deliverable is smaller.
It lets a content author inspect a neutral body and verify its measurements
without launching the Editor.

The [procedural content architecture](procedural-content-generation.md#characters-and-population)
owns the shared recipe and assembly rules. This page specifies which human
inputs produce a valid character, how edits affect its parts and how to test
the result. The [delivery plan](#delivery-plan) tracks implementation.

## What exists today

| Surface | Available evidence | Next decision |
| --- | --- | --- |
| Engine | The [P1 executor](procedural-content-generation.md#p1-staged-scatter-generation) validates stage inputs, caches products and rejects stale candidates. [Animation A0](skeletal-animation.md#a0-skeleton-and-pose-foundation) checks skeletons and mesh bindings. | [Inspect the neutral adult](#inspect-the-neutral-adult) with the H0 cook and [shape a body](#shape-a-body) with H1, [shape a face](#shape-a-face) with H2, [choose its surfaces](#choose-an-appearance) with H3, [fit its hair](#fit-hair) with H4 and [rig a body](#rig-a-body) with H5. [Combine a body and face](#combine-a-body-and-face) with H2a. |
| Editor | The [MakeHuman portrait](scene-source-format.md#makehuman-head) has editable skin, hair and eye slots. Its source attribution in `tests/scenes/characters/makehuman-head/art/LICENSE.txt` records the crop and omitted rig. | Keep it as a material comparison. Open the [generated human](scene-source-format.md#generated-human) to inspect a face the generator cooked, and the [generated human with hair](scene-source-format.md#generated-human-with-hair) for its fitted hair, brows, lashes and beard. [Choose hair in World](#choose-hair-in-world) for a human that cooks in place. |
| Game | `tests/sdk_consumer/animation.cpp` prepares a skeleton and samples a clip through the installed API. | Load a generated character in a clean native game and compare it in motion with World and Play. [Animation A5](https://github.com/The-Ludus-Project/Ludus/issues/1181) owns skinned presentation. |

## What a family owns

A family is a set of assets that can share a documented set of shape controls,
part anchors and rig semantics. Begin with one authored adult neutral body in
a declared rest pose. Keep its vertex correspondence fixed. A single continuous
head and body simplifies neck edits. Separate eyes, teeth, hair and clothes
bind through named anchors or skinned parts. Admit another topology only with
its own validation and an explicit mapping for any transferred choices.

Keep human measurements, joint names, face regions, age stages and fit rules
in the `modules/content/procedural/character` domain. The shared
executor sees typed inputs, stable keys and products. A later mammal, fish,
bird, insect or fictional creature can supply different anatomy, symmetry,
attachments and motion tests. For example, a fin needs its own deformation
landmarks and a swim test. It has no reason to implement a hand socket or
wear a shirt. Extract a common operation when a second family demonstrates
the same contract. The first delivery includes no other species or universal
anatomy schema.

## From recipe to character

| Record | Owner and contents | Lifetime |
| --- | --- | --- |
| Family manifest | Content author. Stable family ID and revision, neutral topology, landmarks, targets, control ranges and joint guides, part catalog, pose tests, fit tolerances and asset provenance. | Versioned input shared across people. |
| Human recipe | Project. Persistent person ID, family reference, seed and address version, style profile, explicit controls, selected parts, locks and per-property reroll counters. | Authored source. Preserve intentional choices across edits. |
| Resolved choices | Character generator. Canonical control values, part and material IDs, derived measurements, dependency digests and validation report. | Reproducible candidate tied to an input revision. |
| Cooked definition | Content. Immutable references to mesh levels, skeleton, per-mesh skin bindings, sockets, bounds, collision proxies, materials and fitted parts. | Published together. Multiple people may share products. |
| Live instance | Game and Animation. World transform, clip time, pose, expression, interaction and game state. | Per instance. A blink never changes someone's saved face. |

Use the existing [identity and randomness rules](procedural-content-generation.md#determinism-and-persistent-identity).
Key a property draw by stable person, property and occurrence through the
checked address adapter. Resolve explicit choices first. A lock pins the
resolved value, including one originally drawn at random. Rerolling an
unlocked property advances only its counter. Sort eligible choices by stable
ID before sampling. Reject collisions, exhausted counters and missing locked
assets with the affected ID and a concrete repair. A seed alone cannot
reproduce a person after the catalog changes.

### Worked edit

An artist selects person `market.17`, locks the face and changes shoulder
breadth. The existing jacket fits only up to 0.46 m between the family's
shoulder landmarks. The candidate measures 0.48 m. These numbers illustrate
one jacket's metadata, not human limits.

1. The generator evaluates the new surface, joint guides and jacket fit.
   The face controls, eye materials and hair choice stay fixed.
2. World keeps the accepted person visible. At the control, show the jacket,
   the two measurements and the compatible larger size. If the author locked
   the size, name the lock too.
3. Offer **Unlock jacket size and fit Large** with **Cancel** selected by
   default. Confirming applies both edits in one undo step after validation.
   Cancelling keeps the previous size, lock and body. With no compatible size,
   offer the last accepted breadth or let the artist choose another jacket.
4. Save the accepted choices. Reloading the person in a game resolves the
   larger jacket by ID even if the catalog was reordered. Recolouring it
   changes the material binding alone.

### Cooking and publication

Build a demand-driven plan with the [shared coordinator](procedural-content-generation.md#p1-staged-scatter-generation).
Resolve identity and controls, evaluate surfaces, derive anchors and rig
bindings, fit selected parts, then validate the assembled character. Split
products at meaningful dependencies so an unchanged output digest stops
downstream work.

| Change | Recompute or validate | Reuse when inputs are unchanged |
| --- | --- | --- |
| Leg length | Body, face placement and pose checks, affected joint guides, skeleton compatibility, skin bindings, foot contacts, fitted trousers, collision and bounds | Face recipe, eye maps and selected hairstyle |
| Jaw width | Face region, teeth anchors, facial hair, affected weights, neck seam and bounds | Leg shape and trouser fit |
| Iris colour | Eye material assignment and definition | Eye geometry, skeleton and outfit |
| Family topology revision | Revalidate correspondence, anchors, weights, seams, fitted parts and level mappings | Explicit choices only through a qualified migration |

Separate selection from placement. A locked hairstyle keeps its ID while
its roots can move with the scalp. A shared mesh can still need new inverse
binds. Connect each stage to the actual input products it reads.

Cook topology, targets, fit and weight transfer offline. Keep the runtime
consumer limited to selecting validated combinations and loading their
ordinary resources. A game that needs continuous runtime reshaping must
first bound the permitted space, latency and memory on its target. Use
[Content](content-resources.md) for resource ownership. Put any new shared
record layout in a FoundationBase-only format target, with versioned
little-endian fields, explicit widths and one owner for limits. Validate
counts, arithmetic, encoded bytes, decoded bytes and peak candidate memory
before allocation. Runtime code must work without the cooker or Editor.

A save identifies the accepted definition, its dependency revisions and
resolved choices, plus any game-owned mutations. Keep the prior product
when available. If a revision is missing, require an explicit migration
map for changed IDs and controls, revalidate the whole result and report
unmapped choices. Never silently redraw a person. Preserve the original
save on failed migration.

## Delivery plan

The numbers group work by subject. H1 and H2 can proceed independently
after H0. [P3](https://github.com/The-Ludus-Project/Ludus/issues/1205)
still owns shared assembly and [P4](https://github.com/The-Ludus-Project/Ludus/issues/1206)
owns garment construction and dynamics. A human fixture can exercise P3
without waiting for simulated cloth.

| Work | Requires | First useful result |
| --- | --- | --- |
| [H0](https://github.com/The-Ludus-Project/Ludus/issues/3509) | Existing procedural core | Inspect a neutral human and its measurements |
| [H1](https://github.com/The-Ludus-Project/Ludus/issues/3510) | H0 | Compare body proportions on the same topology |
| [H2](https://github.com/The-Ludus-Project/Ludus/issues/3511) | H0 | Recognize two faces through a change of expression |
| [H2a](https://github.com/The-Ludus-Project/Ludus/issues/3623) | H1, H2 | [Cook both recipes on one surface](#combine-a-body-and-face) |
| [H3](https://github.com/The-Ludus-Project/Ludus/issues/3512) | H2 | Edit skin, eyes and teeth on a generated face |
| [H4](https://github.com/The-Ludus-Project/Ludus/issues/3513) | H2 | Fit hair and facial parts to different heads |
| [H5](https://github.com/The-Ludus-Project/Ludus/issues/3514) | H1 | Verify joint motion and skin deformation headlessly |
| [H6](https://github.com/The-Ludus-Project/Ludus/issues/3515) | H5, P3 | Keep outfits and accessories fitted across builds |
| [H7](https://github.com/The-Ludus-Project/Ludus/issues/3516) | H1, H3 | Reproduce a roster and age a selected person |
| [H8](https://github.com/The-Ludus-Project/Ludus/issues/3517) | H4, H6, H7, A5 | Edit, play and ship the same animated person |

### H0 Canonical family

Record the source revision, digest, attribution and redistribution terms
for every mesh, target and map. Reject missing provenance at import. Convert
once to right-handed, +Y up, metres. Record the forward axis, rest transforms
and left/right convention from the person's perspective. Fingerprint ordered
vertices and triangle connectivity separately from UV and material revisions.
Catalog order can change. Reindexing vertices breaks target correspondence
unless the importer supplies a verified remap.

Place surface landmarks by stable triangle ID and three finite, nonnegative
barycentric weights that sum to one within the declared tolerance. Re-evaluate
on the deformed triangle. Reject missing or degenerate triangles. Store
internal joint guides separately from surface points. Name the measurement
method, pose and units. For example, stature is crown height above the sole
plane, shoulder breadth is the distance between two named shoulder points,
and limb length follows a chain of joint guides.

Check a small mesh with hand-computed coordinates before inspecting the
full fixture. Compare independently measured values, repeat with shuffled
manifest entries and inject a duplicate ID, reversed side and stale target.

#### Inspect the neutral adult

Build the native inspector in a configured checkout. For example, on Linux run

```bash
cmake --build --preset linux-clang-development --target ludus_inspect_human
out/build/linux-clang-development/modules/content/procedural/character/ludus_inspect_human tests/scenes/characters/neutral-human
```

The directory supplies `family.json` and `mesh.json`. The inspector prints
all six points in metres and exits with zero on success. The original Ludus
mannequin (`ludus/neutral-adult`, family and source revision 1) ships under the
repository MIT license. Retain the copyright and permission notice from
`LICENSE` when redistributing it. The continuous mesh has 468 positions and
932 triangles. Its projected UVs overlap. It is an untextured proportions
fixture with 21 internal joint guides, a neck loop and scalp and eye anchors.
Skin weights, animation and shape targets are later deliveries.

| A-pose measurement | Independent construction | Expected metres |
| --- | --- | ---: |
| Stature | Crown Y minus contact plane Y | 1.760 |
| Shoulder breadth | Distance between X = ±0.200 at Y = 1.455 | 0.400 |
| Eye separation | Each eye lies three quarters of the way from the midline to X = ±0.044 at Y = 1.650 | 0.066 |

The fixture test allows 10⁻⁹ m absolute error. To inspect another revision,
keep the version-one fields and conventions shown in the fixture.

- Supply family and source IDs, positive revisions, attribution, license and
  a material revision ID. The A-pose uses right-handed metres, +Y up, +Z
  forward and +X to the person's left. Mesh and family frames coincide.
  Joint rotations are identity and guide positions are absolute family
  coordinates. List each guide exactly once in `jointOrder`, root first
  with an empty parent, then children after their parents.
- `sourceSha256` covers the exact mesh file bytes, including line endings.
  The other lowercase SHA-256 fields cover the flattened arrays in order,
  without counts or padding. Encode positions and UVs as little-endian
  binary64 and triangle indices as little-endian uint32. Each position has
  one UV pair in [0, 1]. Keep each coordinate within ±10 m. Twice the area
  of every triangle must exceed 10⁻¹² m².
- A landmark's triangle ID is its zero-based row in `triangles` for this
  revision. The three weights follow the stored corner order and must be
  finite, nonnegative and sum to one within 10⁻⁹. The neck seam is a
  closed edge loop of 3–64 distinct vertex indices, without a repeated
  endpoint. Keep the six named landmarks and the three anchor bindings.
- Limit the manifest to 16 KiB, the mesh to 256 KiB, the surface to 2,048
  vertices and 4,096 triangles and the guide tree to 64 joints. The two
  JSON reads share a peak limit of 4 MiB of parser workspace by releasing
  the manifest before decoding the mesh. Each input allows depth 8, 64
  members per object, 4,096 elements per array, 32,768 values and 255
  bytes per string.

`Ludus::ProceduralCharacter` exposes `TryCookHumanFamily` for in-memory
use. Keep a dedicated generation coordinator across edits. Named entries
are encoded in schema or joint order before cache lookup. The connected
mesh is immutable during the request. The inspection product holds the
SHA-256 of the canonical parameters and six binary64 XYZ triples in crown,
sole, left shoulder, right shoulder, left eye, right eye order. Failed edits
preserve the accepted product and measurements. Restore the matching mesh
and manifest after a correspondence failure. A new vertex order requires
a separately qualified family revision with new bindings.

### H1 Body shape

Treat controls as authored changes in appearance. Muscularity and soft-tissue
fullness describe silhouettes. They do not measure strength or health.
Evaluate each vertex in the neutral mesh's local space in stable target order.

```text
shaped vertex = neutral vertex
              + sum(control weight × target displacement)
              + sum(combination weight × corrective displacement)
```

A target contains metre offsets from the same neutral reference. A corrective
stores only the residual after the primary targets. Define the response curve,
range and interacting controls per target. For a requested physical dimension,
evaluate the family's calibrated mapping and report the achieved measurement.
Reject an unreachable request with the supported interval. Check both individual
limits and combined constraints before publishing. Author weights and body
proportions separately from live pose corrections.

Use the neutral mesh, two distinct builds, boundary values and a combined
shape excluded from calibration. Measure silhouette and landmark errors,
locally inverted or collapsed triangles, seam separation and self-intersection.
Zero controls must reproduce the baseline. Include a pair that fails only
in combination.

#### Shape a body

Pass a recipe, relative to the family directory, as a second argument:

```bash
cmake --build --preset linux-clang-development --target ludus_inspect_human
out/build/linux-clang-development/modules/content/procedural/character/ludus_inspect_human tests/scenes/characters/neutral-human builds/held-out.json
```

The directory also supplies `body.json` and `targets.json`. The inspector
prints the measurements, the quality checks and the resolved controls in
`controlOrder`, and exits with zero on success. A rejected recipe prints the
failing check, the controls responsible and a repaired value. For example,
`{"schema": 1, "controls": {"muscularity": 1, "soft-tissue": 1}, "measurements": {}}`
reports that the pair sums to 2, above its combined limit 1.5, and suggests
setting `soft-tissue` to 0.5.

A recipe sets controls directly by ID, or requests a measurement in metres
under `measurements`. A requested measurement is solved on the control that
`calibration` in `body.json` names, with the other controls held fixed. The
neutral fixture calibrates `stature`, `shoulder-breadth`, `left-arm-length`
and `left-leg-length`. The solver rejects a request outside the interval that
the control reaches with a repair at the nearer end, and a request for a
control that the recipe also sets. The cook verifies each request against
`measurementMetres`.

`body.json` (revision 1, SHA-256 `91ca0ea6…850ab`) declares six controls,
six targets and five correctives in fixed order:

- Each target follows one control through a piecewise-linear response with
  at most 8 knots. The knots span exactly the control's range, include
  (0, 0) and keep the weight within [−1, 1]. The `full` target responds
  slowly up to half fullness: `[[0, 0], [0.5, 0.35], [1, 1]]`.
- Each corrective names two targets and receives the product of their
  weights. The fixture's correctives scale the other targets with
  `stature`, so a tall build keeps its proportions.
- An exclusion caps the sum of two controls. Muscularity and soft-tissue
  fullness may reach 1 each but not 1.5 together.
- `trianglesSha256` binds the body to the H0 topology and `targetsSha256`
  covers the exact `targets.json` bytes (99,333 bytes, SHA-256
  `ff984785…5692c4`). A changed family revision, topology or target file
  reports stale targets instead of shaping the wrong vertices.

`targets.json` stores sparse metre offsets per target or corrective. Vertex
indices are strictly increasing, and each offset stays within
`maximumOffsetMetres`. Guide offsets are keyed by H0 joint name. The
fixture shapes are original Ludus mannequin shapes under the repository MIT
license, rounded to 1 µm.

| Limit | Value |
| --- | ---: |
| `body.json` | 16 KiB |
| `targets.json` | 256 KiB |
| Recipe | 4 KiB |
| Controls | 16 |
| Targets | 32 |
| Correctives | 32 |
| Response knots | 8 |
| Exclusions | 16 |

The cook checks every triangle and guide against the declared tolerances
after shaping. The first failure in this order is reported:

| Check | Fixture tolerance | Report |
| --- | ---: | --- |
| Normal alignment with the neutral triangle | ≥ 0.8 | Inverted triangle |
| Area ratio to the neutral triangle | 0.5–2.5 | Collapsed or stretched triangle |
| Relative length change of a neck-seam edge | ≤ 0.15 | Stretched seam |
| Bone length between a guide and its parent | ≥ 0.05 m | Short bone |
| Guide drift from the centroid of its three nearest neutral vertices | ≤ 0.05 m | Detached guide |
| Triangle pairs that intersect but did not in the neutral mesh | 0 | Self-intersection |

A geometric failure names the two controls whose weighted offsets
contribute most at the failing triangle, guide or edge. Its repair is the
largest value of the weaker control that passes every check, found by
bisection toward zero. The neutral mesh already has one intersecting pair
(triangles 368 and 371) under its arm; only new pairs fail.

Measurements use the H0 landmarks plus the arm (shoulder, elbow, wrist) and
leg (hip, knee, ankle) guide chains, the perimeters of three declared vertex
loops for chest, waist and hip girths, and the axis-aligned extents of the
shaped vertices for the silhouette. The silhouette is a metre measurement
of the posed mesh, not a pixel comparison at a recorded camera. The fixture
tests compare every build with analytic values computed independently
from the authored construction, within 5 × 10⁻⁶ m (offsets are stored to
1 µm). Left and right measurements are identical.

| Build (`builds/`) | Stature | Shoulders | Arm | Leg | Chest | Waist | Hip | Width | Depth |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `neutral.json` | 1.760 | 0.400 | 0.5472 | 0.8084 | 0.9466 | 0.7629 | 0.9445 | 0.928 | 0.331 |
| `short.json` (height −1) | 1.560 | 0.3545 | 0.4850 | 0.7166 | 0.8391 | 0.6762 | 0.8372 | 0.8225 | 0.2934 |
| `tall.json` (height 1) | 1.960 | 0.4455 | 0.6093 | 0.9003 | 1.0542 | 0.8496 | 1.0518 | 1.0335 | 0.3686 |
| `held-out.json` | 1.9234 | 0.3910 | 0.5463 | 0.9102 | 0.9706 | 0.9136 | 1.1026 | 0.9149 | 0.3650 |

The held-out build (height 0.5, leg length 0.75, arm length −0.5, shoulder
breadth −0.5, muscularity 0.4, soft tissue 0.6) is not used by calibration.
Its worst checks are an area ratio of 1.38, a normal alignment of 0.984, a
seam stretch of 0.057, a guide drift of 0.017 m and a shortest bone of
0.092 m.

`TryCookHumanBody` runs two stages. The surface stage keys on the canonical
body model and resolved controls; the definition stage keys on the family,
body and material identities and the surface product. A material-only edit
reuses the cached surface and re-cooks only the definition. Reordered JSON
members and recipe entries produce identical bytes, cold or warm. Zero
controls reproduce the H0 `positionsSha256` exactly. Failed edits preserve
the accepted body.

### H2 Facial identity

The proposed [performance rig](phone-performance-capture.md#transfer-and-edit-motion)
extends the expression controls beyond the H2 test poses. Its first trial
checks an authored reaction on two identities before fitting phone footage.

Author neutral face targets for eye spacing, cheek volume, nose, lips and
jaw, with optional left and right residuals. Keep a constrained transition
band at the neck. Combine body and head changes once in the shared space.
Reconstruct eyeball centres and radii, eyelid margins, mouth corners and
dental anchors from the result. Keep the lower teeth attached to the jaw.

Inspect two identities from front, profile and three-quarter views with
matched cameras. Apply a blink and a jaw opening as test poses. Measure lid
contact, lip gaps, globe penetration and neck continuity. On returning to
neutral, compare the saved identity and the original landmarks. Reject a
crossed lid and identify the interacting controls.

#### Shape a face

Pass `--face` and a face recipe, relative to the family directory, and
optionally a pose:

```bash
cmake --build --preset linux-clang-development --target ludus_inspect_human
out/build/linux-clang-development/modules/content/procedural/character/ludus_inspect_human tests/scenes/characters/neutral-human --face faces/a.json poses/held-out.json
```

The directory also supplies `face.json` and `face-targets.json`. The
inspector prints the face's measurements, quality and controls in
`controlOrder`, each pose test's measurements and, when a pose is given,
the posed face. It exits with zero on success. A rejected recipe prints the
failing check, the feature, the controls responsible and a repaired value.
For example, `{"schema": 1, "controls": {"eye-opening": -1, "left-lid-droop": 1}}`
reports that the left upper lid crosses the lower lid by 1.78 mm, driven
by `left-lid-droop` and `eye-opening`, and suggests setting `eye-opening`
to −0.24.

A face recipe sets identity controls only. A pose sets expressions only,
under `expressions`:

```json
{"schema": 1, "controls": {"left-eye-height": 0.8, "right-lid-droop": 0.6}}
{"schema": 1, "expressions": {"blink": 0.6, "jaw-open": 0.7}}
```

An expression in a recipe, or an identity control in a pose, is rejected
by name, so a blink or open jaw can never be saved into a face. The cook
evaluates identity targets alone for the saved face. Expression targets
and their correctives are added only for the declared pose tests and for
`TryPoseHumanFace`, which poses a cooked face without publishing anything.
It first checks that the recipe reproduces the face's positions. A pose
with every weight zero returns the face's positions SHA-256 exactly.

To animate two saved faces through a turn, [preview authored hesitation](phone-performance-capture.md#preview-authored-hesitation).
The offline dialogue sampler adds independent lids, gaze, brows and mouth
controls while keeping the H2 recipes unchanged.

`face.json` (revision 1, 5,521 bytes, SHA-256 `aa3edfa5…80b4c696`) declares
for the H0 topology:

- The head `region` (vertices 118–190), which every face target must stay
  within, and its `transition` band (the neck ring, 118–129), where identity
  offsets stay within `maximumTransitionOffsetMetres`.
- Ten identity controls in `controlOrder`: `eye-spacing`, `eye-opening`,
  `nose-length`, `jaw-width`, `cheek-fullness`, `lip-fullness` and the
  independent `left-eye-height`, `right-eye-height`, `left-lid-droop` and
  `right-lid-droop`. Two expressions in `expressionOrder`: `blink` and
  `jaw-open`.
- Twelve targets with the H1 response curves, and three correctives that
  cancel a lid's opening or droop under a full blink so that it still closes.
- Sixteen named features: each globe, the inner and outer canthi, upper and
  lower lids, lips, mouth corners and upper and lower teeth. A feature may
  name up to four attachment vertices. The globe radius is reconstructed as
  the mean distance from the globe centre to its two canthi.
- `measurementVertices` for the nose tip and the jaw corners, and the pose
  tests: `blink` must close both eyes and seal the lips; `jaw-open` must keep
  the eyes open and part the lips.
- `targetsSha256` over the exact `face-targets.json` bytes (3,584 bytes,
  SHA-256 `0ecc1d88…7e359880e6`). A changed family revision, topology or
  target file reports stale targets.

`face-targets.json` stores sparse vertex offsets and feature offsets per
target or corrective, in metres. The lower teeth move only with
`jaw-open`, so they stay attached to the jaw. The fixture shapes are original
Ludus mannequin shapes under the repository MIT license.

| Limit | Value |
| --- | ---: |
| `face.json` | 16 KiB |
| `face-targets.json` | 64 KiB |
| Face recipe | 4 KiB |
| Pose | 4 KiB |
| Identity controls | 16 |
| Expressions | 8 |
| Targets | 32 |
| Correctives | 32 |
| Pose tests | 8 |
| Attachment vertices per feature | 4 |

The cook checks the saved face with its eyes open and lips sealed, then
each pose test. The first failure in this order is reported:

| Check | Fixture tolerance | Report |
| --- | ---: | --- |
| Normal alignment with the neutral triangle | ≥ 0.8 | Inverted triangle |
| Area ratio to the neutral triangle | 0.5–2.5 | Collapsed or stretched triangle |
| Relative length change of a transition-band edge | ≤ 0.35 | Stretched transition |
| Upper lid below the lower lid | gap ≥ −0.5 mm | Crossed eyelid |
| Lids open or closed as required (contact within 0.5 mm) | — | Unexpected lid state |
| Lid distance outside its globe | 0–4 mm | Globe penetration or detached eyelid |
| Upper lip below the lower lip | gap ≥ −0.5 mm | Crossed lips |
| Lips sealed or open as required (contact within 0.5 mm) | — | Unexpected lip state |
| Lip depth in front of the teeth | ≥ 3 mm | Teeth through lips |
| Feature drift from the mean motion of its attachment vertices | ≤ 8 mm | Misplaced anchor |
| Triangle pairs that intersect but did not in the neutral mesh | 0 | Self-intersection |

Neck continuity holds by construction: the H0 neck loop lies outside the
region, so no face target moves the seam shared with the body. The cook
reports its largest displacement, and limits the transition band's offsets
and edge stretch above it. A failure names the feature (or
triangle and edge) and the two controls contributing most there. The
repair changes the weaker identity control that the recipe can change,
found by bisection toward zero: a failing pose test is repaired through
the identity, and a transient pose through its expression. An authored
target that breaks a pose test at the neutral face, such as a `jaw-open`
shape that leaves the lower teeth behind, names the expression with no
repair.

Measurements are in metres. Each fixed orthographic camera reports the
width and height of the head and neck: front looks at the face along −Z,
three-quarter is turned 45° about +Y, and profile looks at the face's left
side along −X. The tests compare every
face and pose with values computed independently from `face.json` and
`face-targets.json`, within 10⁻⁹ m:

| Face (`faces/`) | Eye separation | Lid gap L / R | Nose | Jaw | Three-quarter width | Profile width |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `neutral.json` | 0.0660 | 0.01072 / 0.01072 | 0.0460 | 0.1340 | 0.19146 | 0.2320 |
| `a.json` | 0.0724 | 0.01162 / 0.01162 | 0.0508 | 0.1280 | 0.19316 | 0.2368 |
| `b.json` | 0.0612 | 0.00922 / 0.00922 | 0.0404 | 0.1448 | 0.19217 | 0.2264 |
| `asymmetric.json` | 0.06604 | 0.01072 / 0.00502 | 0.0460 | 0.1340 | 0.19146 | 0.2320 |

Every face closes to a 0.299 mm lid gap under `blink` and parts its lips by
12.434 mm under `jaw-open`. The held-out pose (`poses/held-out.json`, blink
0.6 and jaw-open 0.7, in no pose test) leaves an 8.70 mm lip gap and lid gaps
of 4.47, 4.83 and 3.87 mm for the neutral face, A and B, and 4.47 / 2.19 mm
for the asymmetric face. The front view stays 0.178 × 0.220 m for every
face. The asymmetric face raises only the left eye features by 2.4 mm.

Over all 147 single and paired control extremes with both pose tests and
the held-out pose, the worst checks are an area ratio of 0.673 to 1.42, a
normal alignment of 0.959, a transition stretch of 0.312, a lid clearance
of 0.44 to 3.5 mm, a teeth clearance of 6 mm and an anchor drift of 6 mm,
with no seam displacement. The only failing extreme is the crossed lid
above.

`TryCookHumanFace` runs three stages. The identity stage keys on the
identity model and controls, so a pose-test or expression edit reuses it.
The pose-test stage takes the identity product and evaluates every pose
test. The definition stage binds the family, face and material identities
to both products, so a material-only edit re-cooks only the definition.
Reordered JSON members and recipe entries produce identical bytes, cold or
warm. Failed edits preserve the accepted face.

The H2 cook treats the mannequin's eyes, lids and teeth as named points.
[H3](#h3-surfaces) builds visible surfaces on them.

#### Combine a body and face

Append `--body` and a build recipe to the face command. Both recipes use
the same `family.json` and `mesh.json`. The family directory must also
contain the [body targets and manifest](#shape-a-body).

```bash
inspector=out/build/linux-clang-development/modules/content/procedural/character/ludus_inspect_human
family=tests/scenes/characters/neutral-human
"$inspector" "$family" --face faces/a.json poses/held-out.json --body builds/tall.json
"$inspector" "$family" --face faces/b.json --body builds/short.json
```

In C++, set `HumanFaceInputs::Body`, `BodyTargets` and `BodyRecipe` to
the bytes of `body.json`, `targets.json` and the build recipe. Leave all
three empty for a face on the neutral body. Pass the same inputs to
`TryCookHumanFace` and `TryPoseHumanFace`. On success `HumanFace::Body`
holds the H1 measurements before facial edits and `HumanFace::Positions`
identifies the final surface. A rejected build carries its H1 diagnosis
in `HumanFaceReport::Body`. A failure at any stage preserves the previously
accepted character.

H2a takes the checked H1 positions as the base for the face. It measures
head height from the neck loop's mean Y to the highest vertex in the
face region. Include the crown in this region and keep it above the neck.
The shaped-to-neutral height ratio scales every facial displacement,
including expression correctives. Each feature keeps its scaled offset
from the centroid of its attachment vertices. Features without attachments
follow the neck centre. Longer legs move the head without enlarging it.

The face checks compare triangles, transition edges, seam positions and
intersections with the shaped body. The H2 clearance and contact limits
stay in metres. A body edit invalidates the surface, identity and pose
checks. A material edit reuses all three and rebuilds the two definitions.
The five stages publish in one revision.

![Front views of tall A and short B with eye and mouth points on the enlarged heads. The orange transition ring sits above the green neck seam.](../assets/characters/body-face-cook.png)

The illustration projects the cooked positions and named features at
rest, with the same scale within each pair. These measurements use
revision 1 of the neutral family, body and face. Peak stretch includes
both declared pose tests and the held-out pose.

| Build and face | Stature (m) | Eye separation (mm) | Nose projection (mm) | Jaw width (mm) | Peak transition stretch |
| --- | ---: | ---: | ---: | ---: | ---: |
| Tall A | 1.96 | 80.627 | 56.573 | 142.546 | 0.28789 |
| Short B | 1.56 | 54.245 | 35.809 | 128.345 | 0.25937 |

Both builds keep zero seam displacement and introduce no intersections.
The tests allow 2 µm per scaled measurement for rounding at the two
endpoints of the stored H1 displacements. Zero body controls reproduce
the H2 identity and pose products exactly. Zero facial controls preserve
the H1 positions digest.

### H3 Surfaces

An appearance gives an accepted face its skin tone, local skin details, two
irises, teeth and gums. It fills five material slots: **Skin**, **Eye left**,
**Eye right**, **Teeth** and **Gums**. Left and right are the person's own.
Choices never depend on the face shape or on a game role.

![Four views of the generated human in the default graph. Front portrait: hazel right eye, blue left eye and a mole on the left cheek. Eye close-up: an orange fleck below the left pupil. Back of the head: one unbroken birthmark across a texture seam. Front portrait with a darker skin tone and the same shape, eyes and marks.](../assets/characters/generated-human-surfaces.jpg)

#### Choose an appearance

To look at the result, open the [generated human](scene-source-format.md#generated-human)
World in the Editor. To make another one, write an appearance recipe:

```json
{
  "schema": 1,
  "skin": {"tone": "tone-2", "details": {"flush": 0.6, "freckles": 0.8, "birthmarks": 1}},
  "eyes": {"left": "blue-marked", "right": "hazel"},
  "teeth": "natural",
  "gums": "rose"
}
```

Then export the face with it. The recipes are relative to the family
directory and the output directory must exist:

```bash
cmake --build --preset linux-clang-development --target ludus_export_human
mkdir -p out/human
out/build/linux-clang-development/modules/content/procedural/character/ludus_export_human tests/scenes/characters/neutral-human faces/a.json appearances/marked.json out/human
```

The command prints each slot's choice and the measured seams, and writes:

- `human.gltf` and `human.bin`, with one mesh and one named material per
  slot, a fixed key, fill and back light and a portrait camera.
- Five PNG textures: skin colour, roughness and normals, and the two eyes.
- `appearance.json`, the resolved record. It holds every slot's choice,
  factors, mesh digest and texture digests, the eye parameters, and the
  digests of the face, rig inputs and geometry the appearance was bound to.
- `LICENSE.txt`, copied from the family directory.

In World, choose **Import scene…** and select `human.gltf`. glTF has no skin
or eye model, so use [Make Skin](../development/editor-workspace.md#make-a-slot-skin)
on the **Skin** slot and [Make Eye](../development/editor-workspace.md#make-a-slot-an-eye)
on both eyes, and enter the scattering distances and eye parameters from
`appearance.json`. After exporting again to the same directory, reimport the
scene. The original slots
[keep these overrides](../development/best-effort-scene-import.md#precedence-of-world-edits)
and take the new textures.

Append `--pose poses/jaw-open.json` to export a transient expression with
the same textures. The pose is not saved in the appearance.

A rejected export prints the cause and the repair, and leaves the output
directory as it was. For example, without `maps/skin-freckles.pgm` it names
the **Skin** slot, the map and the file, and offers `skin.details.freckles`
at 0 until the file is restored.

#### Surface inputs

`surface.json` (revision 1, 4,472 bytes, SHA-256 `df18300f…e8e3e199`) belongs
to one family, face and topology revision. It declares:

- The skin UV revision `skin-atlas-v1` with the digest of
  `surface-mesh.json`, and the eye UV revision `eye-front-projection-v1`.
- Eight texture maps, each with its file, UV revision, encoding, size,
  channels and SHA-256. Colour maps are `srgb`. Masks, roughness and normals
  are `linear`. A map with the wrong encoding for its use is rejected.
- Six skin tones with a linear base colour and a
  [scattering distance in metres](scene-source-format.md#skin), three
  details with a mask and a tint, three irises, two tooth and two gum
  choices, and the shared eye parameters.
- The tolerances in the table below.

`surface-mesh.json` (84,991 bytes, SHA-256 `b095dcd2…430c7c75`) cuts the H0
mesh into seven atlas charts and opens the eyes and mouth. Each vertex is an H0
vertex or feature plus small offsets, so the surface follows every H2 edit
and expression. The head is mapped at 1.2 mm per texel and the body at
7.1 mm. No triangle is mirrored or overlaps another.

`generate_surfaces.py` in the same directory builds both files and paints
the maps from the H0 mesh, using the Python standard library. Build
`ludus_generate_human_surfaces` after changing the mesh or the script. The
`ludus_human_surfaces_current` test rejects stale output. All shapes and
maps are original Ludus work under the repository MIT license.

Two marks make orientation errors visible. The `birthmarks` mask paints a
mole on the person's left cheek and a patch on the back of the head that
crosses the seam between two charts. The `blue-marked` iris has an orange fleck on
the person's left, below the pupil.

| Limit | Value |
| --- | ---: |
| `surface.json` | 16 KiB |
| `surface-mesh.json` | 256 KiB |
| Appearance recipe | 4 KiB |
| Vertices, and triangles, per part | 4,096 |
| Maps | 32 |
| Map width and height | 1,024 texels |
| Skin tones | 16 |
| Skin details | 4 |
| Irises | 16 |
| Tooth choices, and gum choices | 8 |

#### Surface checks

The cook validates every map the recipe uses, then the layout, geometry and
textures. Measured values cover the four fixture faces with the three
fixture appearances:

| Check | Fixture tolerance | Measured | Report |
| --- | ---: | ---: | --- |
| Map supplied, unchanged, on the slot's UV revision and in the right encoding | — | — | Missing map, changed map, wrong UV revision or wrong encoding |
| Skin texture scale on the neutral family | 0.15–7 m per UV unit | 0.192–6.28 | UV scale |
| Signed UV area, and overlap between triangles | > 0, none | > 0, none | Mirrored or overlapping UV |
| Colour step across a UV seam, as a fraction of the encoded range | ≤ 0.01 | 0.0030 | UV seam |
| Roughness step across a UV seam | ≤ 0.03 | 0.0192 | UV seam |
| Normal direction step across a UV seam | ≤ 2° | 0.635° | UV seam |
| Normal alignment of a shaped triangle with its neutral side | > 0 | 0.465 | Inverted surface |

Seams are compared at five points along each of the 139 seam edges. A
failing detail, whether its map is missing, stale or steps across a seam, is
repaired by setting its strength to 0. An unknown tone, iris, tooth or gum
reports a declared choice, and a strength outside its range reports the
nearest supported value. A skin roughness, normal or iris map has no recipe
repair, so the report names the file to restore or repaint. After any
failure the accepted appearance stays readable.

#### What an edit rebuilds

`TryCookHumanAppearance` runs eight stages. A tone or detail edit re-cooks
the skin colour and the definition. It reuses the geometry, the rig inputs
and the other four textures. An iris edit re-cooks that eye, and a tooth or
gum edit only the definition. A face edit rebuilds the geometry and the
definition and keeps every texture. Reordered recipe members give the same
bytes, cold or warm. `TryPoseHumanAppearance` builds the meshes of a
transient expression without publishing them.

The marked portrait has 2,649 vertices and 4,454 triangles, and its cached
products take 3.02 MB. In an optimized build on an Apple M5 that was busy with
other work, the cold cook took a median of 366 ms (p95 661 ms) over 41 runs,
and the change from `marked.json` to `marked-dark.json` 199 ms (p95 470 ms).
The process peaked at 22 MiB.

#### Renderer profile

The portraits were checked in World's default clustered deferred graph on Metal
(Apple M5), under the three fixed directional lights of the export: 3.6 lux key,
1.4 lux fill and 2.4 lux back.

| Slot | Material model in this profile | Map use |
| --- | --- | --- |
| Skin | [Skin](renderer-systems.md#raster-skin-diffusion): dielectric specular and diffuse, with the diffuse light spread by the tone's scattering distance | sRGB colour, linear roughness and normals |
| Eye left, Eye right | [Eye](renderer-systems.md#raster-eye): refracting cornea over a recessed iris | sRGB colour, mapped by the eye's own front projection |
| Teeth, Gums | Metallic-roughness dielectric | None; colour and roughness factors |

The views cover the front, eyes, three-quarter, back and whole body, the
darker tone and the open jaw. The eyes, mole and fleck are on their authored
sides, the birthmark is unbroken across its seam, and no part shows its
inner side. Hard key-light shadows and faint shadow stripes at the temple
follow the coarse facets.

Other raster profiles and ray previews shade the skin and eyes with their
metallic-roughness surface. The CPU and GPU reference captures carry skin
diffusion, but shade the eye without its cornea.

H3 covers the head and body surface of the H0 mannequin, whose coarse shape
stays visible. The textures are 512 texels wide, and the skin has no pore
detail, tear line, tongue or per-region scattering.
[H4](#h4-hair-and-facial-parts) adds hair and lashes.

### H4 Hair and facial parts

Hair is a curated library of [hair cards](scene-source-format.md#hair-card)
fitted to an accepted face. A recipe fills four regions, **Hair**, **Brows**,
**Lashes** and **Facial hair**, or excludes them explicitly. The cook
measures every fit at rest and through a blink and an open jaw, and rejects
one that floats, sinks into the skin or reaches too far from the head.
Strand growth and dynamics can wait for a demonstrated failure of the
curated parts.

![Six views in the default graph. Head A with cropped brown hair, brows, lashes and a short beard from the front and from three quarters, and its closed eyes with the lashes turned down. Head B with an auburn bob, brows and long lashes from the front, three quarters and back.](../assets/characters/generated-human-hair.jpg)

#### Fit hair

To look at the result, open the
[generated human with hair](scene-source-format.md#generated-human-with-hair)
World in the Editor. To make another one, write a hair recipe:

```json
{
  "schema": 1,
  "hairline": "full",
  "scalp": {"style": "bob", "fitRevision": 1, "locked": true, "dye": "auburn"},
  "brows": {"style": "fine-brows", "fitRevision": 1, "locked": false, "dye": "auburn"},
  "lashes": {"style": "long-lashes", "fitRevision": 1, "locked": false, "dye": "black"},
  "facial-hair": {"excluded": true}
}
```

Then add it to the [appearance export](#choose-an-appearance):

```bash
out/build/linux-clang-development/modules/content/procedural/character/ludus_export_human tests/scenes/characters/neutral-human faces/a.json appearances/marked.json out/human --hair hairstyles/cropped-beard.json
```

The export gains one mesh and one two-sided, alpha-tested material per
region that is not excluded, and `hair-strands.png`, the strand texture they
share. The dye is the material's base colour factor. `appearance.json` gains
a `hair` member with every style, fit revision, lock, exclusion and dye, the
limits and the measured fits. An export without `--hair` writes the same
bytes as before.

In World, use [Make Hair Card](../development/editor-workspace.md#make-a-slot-a-hair-card)
on each hair slot and set **Strand direction** to 90°: the strands run from
root to tip along V. The slots keep these overrides on reimport.

A style that does not fit is reported with a repair and never replaced for
you. `hairstyles/receding-bob.json` asks for a locked bob on a receding
hairline. The export names the temples, which the bob covers and the
hairline leaves bare, offers the `full` hairline, and keeps the previous
files. An unlocked style is also offered the first other style in the
library that fits.

#### Hair library

`hair.json` (revision 1, 5,986 bytes, SHA-256 `2737a876…6beb605f`) belongs to
one family, face and surface layout. It declares:

- Eleven coverage regions as lists of skin triangles, from `crown` to
  `sideburns`, and two hairlines, `full` and `receding`, with the coverage
  each leaves bare.
- Eight parts, each with its file, region, revision, coverage, conflicts and
  SHA-256. A bob and a full beard conflict because both cover the sides and sideburns.
- Five dyes with a linear base colour and roughness.
- The strand maps, their UV revision `strand-strips-v1` and the alpha cutoff.
- The tolerances in the table below.

Each part is a list of cards. A card stores the skin triangle and
barycentric weights of its root, a local frame, its strip of the strand
maps, and two to 16 rows of centre and half-width offsets in that frame, in
metres. Scalp hair, brows and facial hair use the root triangle as their
frame, so they follow the head, skin and jaw. Lashes use the lid: its X axis
runs from the globe centre to the upper lid, so they turn with a blink.
Offsets are never rescaled, which preserves the authored strand directions.
A frame whose sides are nearly parallel (sine below 0.05) is rejected.

`HumanHairCard` gives each fitted card's root, axes, skin triangle, weights
and first vertex, so H5 skinning and wind can move a card about its root.

`generate_hair.py` in the same directory builds the library from the H0 mesh
and the H3 surface with the Python standard library. Build
`ludus_generate_human_hair` after changing either or the script. The
`ludus_human_hair_current` test rejects stale output. All cards and maps are
original Ludus work under the repository MIT license.

Raise a part's `revision` when its fit changes. A recipe that still names
the old `fitRevision` is refused until someone checks the style.

| Limit | Value |
| --- | ---: |
| `hair.json` | 32 KiB |
| Hair part | 512 KiB |
| Hair recipe | 4 KiB |
| Parts | 32 |
| Cards per part | 1,024 |
| Rows per card | 16 |
| Coverage regions | 32 |
| Hairlines | 8 |
| Dyes | 16 |

#### Hair checks

The cook measures each region of the accepted face at rest and in every H2
pose test. Distances are signed distances to the posed skin, taken at the
edges and centre of each row and midway to the next one. The sign comes from
every skin face that touches the closest point. Closed lips are two sheets that
touch, and the faces of one sheet alone can point the wrong way there.

- **Root gap** and **root depth**: how far the root row floats above or
  sinks under the skin.
- **Card depth**: how far the rest of a card enters the skin.
- **Eye depth**: how far a card enters either globe.
- **Outline**: how far a card reaches past the head's outline in the front,
  three-quarter or profile view.

The limits are declared per region. They were set from the measurements of
the four fixture faces with some headroom, so they catch a worse fit and do
not claim a visual threshold. Limits, in millimetres:

| Region | Root gap | Root depth | Card depth | Eye depth | Outline |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalp | 1 | 2 | 2 | 0 | 30 |
| Brows | 0.5 | 1 | 1 | 0 | 6 |
| Lashes | 0.5 | 0.75 | 1 | 0.5 | 15 |
| Facial hair | 1 | 2 | 2 | 0 | 20 |

Worst value over the neutral, A, B and asymmetric faces at rest, in a blink
and with the jaw open, in millimetres. Outline lists front, three-quarter and
profile:

| Style | Cards | Root gap | Root depth | Card depth | Eye depth | Outline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `cropped` | 532 | 0 | 1.58 | 0.28 | 0 | 8.8 / 11.0 / 8.9 |
| `bob` | 418 | 0 | 1.67 | 1.63 | 0 | 22.1 / 21.3 / 15.5 |
| `natural-brows` | 78 | 0 | 0.94 | 0 | 0 | 0 / 1.4 / 0 |
| `fine-brows` | 78 | 0 | 0.69 | 0 | 0 | 0 / 1.3 / 0 |
| `short-lashes` | 20 | <0.01 | 0.57 | 0.59 | 0.43 | 0 / 4.2 / 0 |
| `long-lashes` | 20 | <0.01 | 0.57 | 0.67 | 0.43 | 0 / 7.0 / 0 |
| `short-beard` | 246 | 0 | 1.73 | 0.26 | 0 | 0 / 6.6 / 2.5 |
| `full-beard` | 387 | 0 | 1.95 | 0 | 0 | 9.5 / 7.7 / 3.9 |

The tests check the sign of these distances with a generalized winding
number, which shares no code with the cook. Clearance is measured against
skin and eyes. Cards of different regions are kept apart by the declared
conflicts, not by a card-to-card test.

A failure names the region, style, card, row, pose, measured value and
limit. The accepted hair stays readable.

#### What a hair edit rebuilds

`TryCookHumanHair` runs ten stages: a fit and a check for each region, the
strand texture and the definition. A dye or lock edit re-cooks only the
definition. Changing one style rebuilds its fit and check and the
definition. A jaw-width edit refits the facial hair, whose skin moved, reuses
the other three fits and the strand texture, and rechecks every region
against the new skin. Reordered recipe members give
the same bytes, cold or warm. `TryPoseHumanHair` builds the meshes of a
transient expression without publishing them.

The cropped hair with brows, lashes and short beard has 876 cards, 7,916
vertices and 6,164 triangles. In a `linux-clang-development` build on an Intel
Core i5-8265U, the cold hair cook took a median of 476 ms (p95 517 ms) over
41 runs, the change to grey 93 ms (p95 106 ms) and a jaw-width edit 473 ms
(p95 502 ms). The face cook is not included. The process peaked at 13 MiB.

#### Hair in the renderer

The views were checked on Vulkan (Intel UHD 620) under the export's fixed
lights, for both hairstyles on heads A and B, a blink and an open jaw.

- The default clustered deferred graph shows the cutout strands and dye with
  ordinary dielectric lighting.
- The [Forward lit template](../development/render-graph-authoring.md#use-the-forward-lit-template)
  adds the hair card's strand highlights. With the default highlight settings
  they turn the dark dyes grey where the fill and back light graze the cards.

H4 covers the coarse H0 mannequin and its faces. The bob's parting follows
the crown's large triangles and looks jagged from the front. The cards have
no strand transparency beyond the alpha test, no level of detail and no
motion of their own.

Wind on hair cards needs no simulation. Each card can rotate about its stored
root anchor, using the skinned local frame to find the side that faces the
wind. Thanks to **Andrew Maximov** (Naughty Dog), *The Technical Art of
Uncharted 4*, SIGGRAPH 2016 Talks, slides 103–109. Skinning moved their vertices
in local space, which broke baked pivots. They exposed one pivot vertex's
skinned position per card and skinned an extra direction attribute. H4 stores
the equivalent root anchors and frames. H5 skinning does not carry them to the
posed mesh yet. Try this only when a named character's hair
must react to [World wind](world-environment.md#clocks-positions-and-wind),
and share the gust with foliage.
[Talk page](https://advances.realtimerendering.com/other/2016/naughty_dog/index.html)

### H5 Skeleton and skinning

Derive joint locations from the shaped guides using authored offsets and
axes. Preserve joint and socket semantics. Start by copying canonical weights
by vertex correspondence, then apply authored regional corrections. Validate
finite nonnegative values, influence limits and normalized sums. Recompute
each mesh's inverse bind transforms and palette map. Check bind reconstruction
in one declared space before evaluating motion.

A shared joint name does **not** guarantee clip compatibility. The
[skeleton fingerprint](skeletal-animation.md#a0-skeleton-and-pose-foundation)
includes rest transforms. If those change, prepare the new skeleton and
cook a compatible target clip from the same source motion or reject the
assignment. Never relabel an old clip. Keep animation control in Animation.

Use a scalar skinning comparison on a walk and a held-out reach. Sample at
matched times on both builds. Measure foot slip during authored contacts,
hand and socket drift, elbow deformation, bounds containment and the change
at a mesh level switch. Reject an old binding on the new skeleton.

#### Rig a body

Pass `--rig` and a body recipe, relative to the family directory, and
optionally a motion:

```bash
cmake --build --preset linux-clang-development --target ludus_inspect_human
out/build/linux-clang-development/modules/content/procedural/character/ludus_inspect_human tests/scenes/characters/neutral-human --rig builds/held-out.json motions/reach.json
```

The directory also supplies `rig.json` and `rig-skin.json`. The inspector
prints the adapted skeleton with its compatibility fingerprint, the sockets
and every mesh level with its bind error. With a motion it also prints the
measurements at 65 matched times. It exits with zero when every declared
limit holds, and otherwise names the joint, socket, loop or level that broke
one, with the measured value and the limit.

`TryCookHumanRig` shapes the body as in H1 and then derives the rig:

- Each joint sits at its shaped guide plus an offset in the joint's own
  frame. Its Y axis follows the bone to the `aim` joint, and its Z axis is
  the authored `pole` made perpendicular to the bone. A joint without an
  `aim` continues its parent's bone. A positive turn about X carries every
  bone toward its pole, so one motion bends the same way on every build.
- Joint IDs 1–21 and socket IDs 101–107 are persistent. They belong to the
  rig, not to a build.
- Every level copies the canonical weights by vertex index, after the
  regional corrections. A correction moves a fraction of the weight on
  listed vertices from one joint to another. The fixture moves half of the
  shoulder weight on three rib vertices per side to the chest.
- Inverse bind transforms and the palette are computed per level from the
  float64 joint frames, and Animation validates the skeleton and each
  binding. The cook then skins each level in its bind pose and rejects a
  vertex that moves further than `bindReconstructionMetres`.
- A socket sits on the centroid of up to four surface vertices. Each palette
  entry has a joint-space box, and the union of the posed boxes contains the
  skinned level.

The weight stage reads no shape, so a proportion edit reuses it: all four
stored builds have the same weight digest. Muscularity and soft tissue move
no joint guide, so they keep the skeleton and rebind only the mesh. Reordered
JSON members and influences produce identical bytes, cold or warm. A failed
cook preserves the accepted rig and its bindings.

A motion stores each joint's rotation relative to rest, and its root offsets
and travel in leg lengths. `TryCookHumanClip` keeps an existing clip only
when the motion document's SHA-256 and the skeleton fingerprint both match.
Otherwise it cooks a new clip from the same motion, and the outcome reports
which happened. Evaluating an old clip on a changed skeleton fails with
`StaleClip`, and Animation rejects an old binding as an incompatible skeleton.

| Fixture (revision 1) | Bytes | SHA-256 |
| --- | ---: | --- |
| `rig.json` | 4,529 | `501f802f…f817fde8` |
| `rig-skin.json` | 20,351 | `990af78b…e80528ed3` |
| `motions/walk.json` | 19,104 | `201238ca…a09f5506b` |
| `motions/reach.json` | 14,803 | `7a7fca8a…849aab378` |

`generate_rig.py` writes these files from the H0 mesh. The
`ludus_human_rig_current` test runs it with `--check`, and the
`ludus_generate_human_rig` target rewrites them. The rig, weights and motions
are original Ludus work under the repository MIT license.

| Limit | Value |
| --- | ---: |
| `rig.json` | 16 KiB |
| `rig-skin.json` | 128 KiB |
| Motion | 256 KiB |
| Influences per vertex | 4 |
| Mesh levels, including the canonical mesh | 4 |
| Sockets | 16 |
| Anchor vertices per socket | 4 |
| Weight corrections | 16 |
| Joint loops | 16 |
| Samples per motion | 256 |
| Contacts per motion | 16 |

`TryEvaluateHumanMotion` samples the clip at evenly spaced times, skins every
level and reports the first broken limit in this order:

| Check | Fixture tolerance | Report |
| --- | ---: | --- |
| Socket movement during an authored contact, in the world | ≤ 10 mm | Contact slip |
| Socket height from the sole plane in a grounded contact | ≤ 10 mm | Ground gap |
| Socket anchor from the skinned vertices it was placed on | ≤ 20 mm | Socket drift |
| Joint-loop perimeter relative to the bind pose | 0.6–1.5 | Collapsed or stretched joint |
| Skinned vertex outside the posed joint boxes | ≤ 0.01 mm | Escaped bounds |
| Removed vertex from the surface of a simplified level | ≤ 40 mm | Level transition |

The walk lasts one second at 32 samples per second and travels 1.1 leg
lengths. The two-second reach is held out: no weight or mesh level was tuned
to it, and only the level-distance limit below changed after measuring it. Both motions were
solved on the neutral skeleton only. Worst values over 65 times:

| Build and motion | Foot or hand slip | Ground gap | Back socket drift | Elbow ratio | Knee ratio | Level switch |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Neutral walk | 0.433 mm | 0.420 mm | 2.37 mm | 0.986 | 0.919 | 19.5 mm |
| Held-out walk | 0.494 mm | 0.627 mm | 2.68 mm | 0.986 | 0.920 | 21.6 mm |
| Neutral reach | 0.0003 mm | 0.0001 mm | 5.50 mm | 0.799 | 1.000 | 28.2 mm |
| Held-out reach | 0.568 mm | < 0.0001 mm | 6.19 mm | 0.803 | 1.000 | 32.4 mm |

The slip is the foot's in the walk and the held hand's in the reach. The
other six sockets drift by less than 0.001 mm, because the vertices under
them follow one joint. No vertex escapes its bounds, and the bind error is at
most 0.00018 mm on both levels. The short and tall builds also pass every
limit. The level switch is worst on the upper body (vertex 248) in the walk
and at the bending left elbow in the reach.

The tests repeat both motions on both builds with a separate float64 pose
and skinning calculation. It composes joint frames from the skeleton records
and clip samples and does not read the inverse binds or palettes. Every
vertex of both levels agrees within 5 × 10⁻⁶ m, and the left foot's slip, the
left hand's socket drift and the left elbow ratio within 10⁻⁶ m or ratio.

**Level distance.** The `distant` level keeps 352 of 468 vertices. Its limit
was first set to 20 mm without a viewing distance behind it, and the walk on
the held-out and tall builds and the reach on every build exceeded that. It
is now 40 mm, which is below one pixel at 40 m with a 60° vertical field of
view and 1,080 lines (42.8 mm per pixel). Use the level beyond that distance.
The change came after the measurement, so treat the limit as a derived
switching distance, not as a held-out result or a perceptual test.

H5 checks CPU linear blend skinning without contact correction at runtime.
The four rig fixtures use neutral faces. The [combined cook](#combine-a-body-and-face)
checks facial identity and expressions separately from H5 skinning. GPU
presentation, foot planting and the two-handed grip are in
[Animation A5](skeletal-animation.md#a5-skinned-character-and-demo).

`generate_rig.py` also writes the A5 demo's `idle`, `run`, `carry` and `aim`
motions (clip IDs 203–206) in the same format. Each passes every limit above on
the neutral, held-out, short and tall builds. They are demo content, not
held-out evidence for the rig.

### H6 Wardrobe

Use `<ludus/content/procedural/character/human_wardrobe.h>` from
`Ludus::ProceduralCharacter`. The [shared assembly](procedural-content-generation.md#clothing-and-garment-construction)
resolves part, slot, socket and material IDs. The human fitter adds a
shell for each garment and one rigid accessory. It qualifies the supplied
static poses. Live cloth and interpolation between poses are outside this check.

1. Cook an H5 rig and evaluate the poses with Animation. Use the full mesh.
   Pin the library to the rig name, revision and family triangle digest.
   Rebuild P3 socket placements with `TryGetHumanSocketFrame` after a body edit.
2. Give each garment part a unique layer in its outfit. List its panels by
   canonical body triangle ID. An anchor shared across panels defines a seam.
   Each size sets a shoulder breadth ceiling and outward ease in metres.
   The smallest fitting ceiling wins unless the slot has a size lock.
   A shell uses its source vertex's skin influences and the full mesh palette.
   Leave its P3 local offset at identity. The rigid part instead composes its
   offset with the named H5 socket in joint space.
3. Call `TryFitHumanWardrobe` with a P3 cache, the last accepted outfit and
   one to 32 evaluated component poses. On success, use `HiddenFaces` for
   visibility. On failure, keep the accepted body and outfit together.
   Inspect `HumanFitReport` for the part, slot, failed measurement and limit.
   Size alternatives are breadth-compatible IDs. Qualify the chosen repair
   against all poses before accepting it.
4. Keep the original recipe, locks and dyes together for undo. For a dye
   change, pass the accepted fit back in. A matching `FitKey` preserves the
   geometry buffers and measurements. Save the build and library identities,
   selections and P3 bindings. Refit on reopen and compare the IDs.

#### Two outfits across two builds

The native consumer in `tests/sdk_consumer/human_wardrobe` runs in the
source tree and against the installed SDK. Run the two phases locally
from the source root after configuring a native test build.

```sh
cmake --build out/build/macos-clang-development --target ludus_human_wardrobe_replay
ctest --test-dir out/build/macos-clang-development -R ludus_human_wardrobe --output-on-failure -V
```

The fixture uses revision 1 of the neutral-adult family, rig, reach and
seated clips and the wardrobe library. The choices are explicit and use
no random seed. Trail (31) uses a vest (11). Winter (32) adds the jacket
(12). Both put part 13 on `left-grip` (104). The Small and Large ceilings
are 395 and 460 mm. Vest ease is 6 or 7 mm and jacket ease is 15 or 17 mm.
The panels cover 50 body faces for Trail and 98 for Winter.

![Twelve unmasked fits with the vest in teal, the outer jacket in red and the left grip accessory origin in gold.](../assets/characters/human-wardrobe-fit.png)

Compare the arm openings at full reach and the jacket hem above the bent
hips. This CPU projection uses the posed triangles with the entire body
visible. The dot marks the attachment origin. The rows show rest, reach
at one second and seated at one second.

The fitter samples signed distance to the unmasked skin at each garment
vertex, edge midpoint and face centre. It checks the outward separation
at shared layer anchors and tests triangle crossings between samples.
The minimum gap is 1 mm for both checks. The seam limit is 0.5 mm.
Drift measures the joint anchor against the skinned centroid after removing
the authored offsets. The H5 limit is 20 mm.

| Build and shoulder breadth | Size | Minimum body gap, both outfits | Minimum Winter layer gap | Largest drift |
| --- | --- | ---: | ---: | ---: |
| Held-out, 391.0225 mm | Small (21) | 5.573 mm | 8.774 mm | 0.000134 mm |
| Neutral, 400 mm | Large (22) | 6.253 mm | 9.744 mm | 0.000067 mm |

These macOS arm64 Development measurements use Clang 23.1.3. All twelve
cases had zero sampled penetration and seam separation. Extending the
jacket to the hip fails seated clearance. Closing an arm opening introduces
penetration. Separating the panels by 2 mm fails the seam check.

For the [locked jacket edit](#worked-edit), the consumer starts with Small
locked on slot 2. Changing to the neutral build exceeds that size by 5 mm.
The diagnostic offers Large. The consumer unlocks the slot, refits, undoes
both changes together, replays the repair and dyes the jacket teal (41).
A second process reorders the catalog and size rows, reconstructs the outfit
and compares the size IDs, fit key and entire P3 binary. The consumer also
checks rejection of a corrupted record.

### H7 Populations and aging

Use `<ludus/content/procedural/character/human_population.h>` from
`Ludus::ProceduralCharacter`. Supply a `HumanPopulationPlan` with the H1–H3
family documents and maps, a root seed and a nonzero project revision.
Give each body, face, style and cosmetic preset a persistent nonzero ID.
A cosmetic ID is local to its style. Bump the revision when changing these
assets, the style distribution or the stage definitions.

1. Give each `HumanPersonRecipe` a persistent 64-bit ID and a baseline body.
   Set `LockedFace` or `LockedStyle` to require a particular choice. Zero
   requests a draw. To pin a drawn face, copy the resident's `Face` into
   `LockedFace` and cook the edit.
2. Call `TryCookHumanPopulation` with the recipes, a generation cache store,
   a trace and the last accepted population. Read `People` in ID order,
   `Counts` in style order and `DistinctAppearances` by H3 definition digest.
   Two people with the same geometry and materials count once, even when
   they belong to different style groups. Adding a person can change a
   constrained assignment. The report lists those IDs in `ChangedStyles`.
3. Save the accepted `Snapshot` bytes alongside the game's own records.
   `TryLoadHumanPopulation` checks the version, seed, revision and checksum,
   reruns the recipes and verifies the resolved choices and definition
   digests. Retain the original assets to replay an older revision.
   On failure the previous population and its snapshot remain available.
   The cache and trace can contain work from a rejected candidate.
   To stop a long cook, pass a `GenerationCancellation`. It is polled before
   each person's body and face, before the styles are assigned and before each
   person's appearance. The cook then returns `Cancelled`.

For an adult stage, add a `HumanAdultStage` mapping the baseline body ID
and stage name to an absolute H1 build. Set the person's `Stage` and cook
again. The map always starts from the saved baseline. An empty name
restores it. Author the variant with the identity controls you want to
keep. H2 rechecks the same face against the resulting build, style fit
uses measured stature in metres and H3 validates the selected surface.
A style represents a group of appearance recipes. Garment deformation
belongs to H6. The game supplies elapsed time, roles and relationships.

Version 1 uses the person ID as the random scope. The HFAC, HSTY and HCOS
domains separate face, style and cosmetics. Face and cosmetic draws use
dimension zero. Only cosmetics use the reroll counter as the event.
`TryRerollHumanCosmetic` advances that counter on a draft, failing before
wraparound. A draw can select the same preset again. Style preferences
use successive dimensions to sample positive weights without replacement.
Catalog order and cache hits never advance a draw.

The solver admits 1–64 people, 1–16 styles, up to 32 entries in each preset
list and 32 stage mappings. It reserves locked styles and searches in
person ID order, pruning branches that cannot fill the remaining quotas.
`AssignmentLimit` permits at most 65,536 tentative assignments. On
`SearchExhausted`, increase the budget within that bound or simplify the
constraints. On a proven quota conflict, compare `Required` and `Available`
for the reported style. For example, locking three coats against two slots
requires unlocking one coat or increasing the quota. A missing lock needs
the original preset restored or an explicit edit to that person's recipe.
Check `Detail` for a rejected body, face or surface.

Run the `[population]` cases of `ludus_procedural_character_tests` from
`tests/scenes/characters/neutral-human` to exercise the four-person roster,
adult stage replay, rerolls and failed edits.

### H8 World and SDK

Use one document history for direct edits, locks, rerolls and repairs.
Tag each preview request with the document and dependency revisions. Keep
the last drawable character while a replacement is pending or fails. Show
the candidate's diagnostics beside the edit and label which revision is
visible. Discard late completions. Publish only a complete ready replacement.
Cancel restores the accepted draft. Safe repairs may run automatically.
Changes to authored choices require confirmation and an undoable transaction.

The Editor implements the first three parts: [choosing hair in World](#choose-hair-in-world),
then [its pictures](#choose-hair-from-pictures) and [rerolls](#reroll-hair-in-world),
then [body and face](#shape-a-human-in-world) with [roster members](#choose-a-roster-member-in-world).
[Issue 3517](https://github.com/The-Ludus-Project/Ludus/issues/3517) lists what
follows: outfits, skinned motion in Play, and packaging.

#### Choose hair in World

A **Generated Human** is an entity whose component stores a folder, a body, a
face, an appearance, a hairline and, per region, a style, its fit revision, a
dye and a lock. The World holds these choices and no cooked geometry. The Editor cooks
the skin, eyes, mouth and hair when it prepares the view.
[Place a generated human](../development/editor-workspace.md#place-a-generated-human)
gives the steps.

The folder holds the libraries that the [export](#fit-hair) reads, with the
file names of `tests/scenes/characters/neutral-human`. Every path is relative
to the project.

| Choice | What happens |
| --- | --- |
| A style that fits | It applies as one undo step, with the part's current fit revision. |
| A style another part blocks | The list names the blocking part. Choosing it opens a dialog that offers the cook's repair first. If the blocking part is unlocked, the dialog also offers to change that part. **Cancel** is the default. |
| A hairline that leaves a style's skin bare | The dialog names the region and offers a style that fits, if the region is unlocked. |
| **None** | The region is excluded and its lock is cleared. Its dye is kept for the next style. |
| A dye | Only the hair's definition is cooked again. Its geometry is reused. |

`TryReadHumanHairCatalogue` lists what a library offers, and
`TryCheckHumanHairRecipe` applies the cook's own rules for names, revisions,
hairlines and conflicts before anything is fitted. The fit against the face is
measured during the cook. If it fails there, or a file is missing, the view
keeps the last human that cooked and Properties shows the reason.

Every drawn part belongs to the entity, so a click on the hair selects the
person. Each part keeps its own mesh ID for render graphs. The skin, eyes and
hair use the material models of the [renderer profile](#renderer-profile) and
hair-card scattering at 90°. The human stands in its rest pose. Play and
packaged games leave it out and list it among the omitted components.

#### Choose hair from pictures

The picker shows every style of a region on the selected human. A picture cooks
the human's own recipe with that one style replaced, so the face, the other
regions and the region's dye are the person's. All pictures of a region share a
camera, which is placed from the eyes alone. No style can move it.

| Case | Picture |
| --- | --- |
| A style that another part blocks | The blocking part is left out, and the picker says so: **Shown without Bob.** Choosing the style asks the same question as Properties. |
| A style that the hairline leaves without skin | The picture uses a hairline that fits, and the picker names it. |
| A style that cannot be cooked | There is no picture. The picker gives the cook's reason, such as the missing file. The style stays in the list. |
| A file of the human that changed on disk | The region is drawn again when it is shown, after a choice, or when the window becomes active. |

One background worker cooks the pictures in turn with caches of its own. The
Editor and the viewport's cook do not wait for it. It cooks the face and skin
once. A new choice replaces the pictures that have not started, and the last
picture of a style stays until its replacement is ready. A browser has no such
worker, so there each picture is made between two events of the Editor.

The pictures are drawn on the CPU with one key light and a sky light, so they
need no render graph and look the same on every graphics backend. They show
shape and colour. They are not the renderer's hair scattering, so judge the
material in the viewport.

The keyboard and the controller give the picker the same commands. Controller
buttons are read by position, through Apple's Game Controller framework on
macOS, XInput on Windows, evdev on Linux and the Gamepad API in a browser. The
[Editor guide](../development/editor-workspace.md#compare-hairstyles-in-pictures)
lists the controllers that each one supports.

The readers belong to the Editor. A panel asks for the buttons that are down
while it is in front. A game needs what the
[input contract](keyboard-input-decision-log.md) gives it for keys: ordered
events, one owner, and a reset when the focus is lost. A game reader should
therefore be designed in `Ludus::Input` and `Ludus::Platform`. It can reuse the
button mappings, which include no platform or Qt header.

#### Reroll hair in World

A reroll draws a style for every region that has one and no lock, and one dye
for all of them. If a region is locked, its dye is used where possible, so that
the brows match hair that is kept. Locked regions, bare regions and the hairline
never change.

The component stores a reroll counter. The entity's identity is the random
scope, `HWHR` is the domain and the counter is the event. The same person,
choices and library therefore give the same next reroll on every machine.
Undo restores the counter with the hair, so a reroll after an undo repeats the
one that was undone. The counter wraps to 0 after 2,147,483,647.

Styles are tried in the drawn order and checked with
`TryCheckHumanHairRecipe`. The search steps back from a style that leaves a
later region without one, for at most 1,024 checks. It accepts only a recipe
that passes the check and differs from the current hair. If there is none, or
nothing is unlocked, the World does not change and the Editor says why.
The check covers names, revisions, hairlines and conflicts. As with a direct
choice, the fit against the face is measured when the human is cooked.

#### Shape a human in World

The component stores a body recipe and a face recipe by file, and the controls
that the person changed by name. The cook puts the changes in the recipe before
it reads it, so the files in the folder stay as their author wrote them.

`TryReadHumanShapeControls` in
`<ludus/content/procedural/character/human_shape_choice.h>` lists every body and
face control with its range and the value that the recipes resolve to. It
applies the rules of [H1](#shape-a-body) and [H2](#shape-a-face) for names,
ranges, measurements and exclusions without cooking a surface, so Properties
can check a change before it applies.

| Change | What happens |
| --- | --- |
| A control within its range | It applies as one undo step. A slider applies when it is released. A typed value that ends with a click on another choice applies together with that choice. |
| A control back at the recipe's value | The change is removed. |
| A control that a measurement of the recipe decides, such as `height` for `stature` | The change replaces the measurement. |
| A value outside the range, or a pair that the body excludes | A dialog gives the limit and offers a value that passes, for either control of a pair. **Cancel** is the default. |
| A shape that only the cook can reject, such as crossed eyelids | The view keeps the last human that cooked. Properties names the cause and then offers [repairs that cook](#repair-a-shape-that-does-not-cook). |
| Another recipe file | The changes to the previous one are removed. Undo restores both. |

A shape that is already rejected, for example after its recipe file changed, still
shows its stored values, and a body problem does not hide the values of the face.
A change that leaves such a problem as it is, or lessens it, applies. A change
that adds a problem of its own opens the dialog, even though the older problem is
still there.

The face lock works as a hair lock does. Choosing a roster member does not
replace a locked face, and a repair that would change it says that it unlocks
it. The person can still change a locked face directly.

A World saved before these choices existed has no body recipe. It keeps the
family's own body, which equals the neutral recipe exactly.

#### Repair a shape that does not cook

A valid body and face can still fold the skin or move the scalp out of a
hairstyle. Only the cook can tell, so Properties shows the cause first and looks
for repairs in the background. It cooks every repair before it offers it, and
shows at most three:

1. The value that the body or face report names.
2. For hair that does not fit, the first other style of that region that does,
   or **None**. The dye stays.
3. For each changed body or face control, the value nearest to the chosen one
   that cooks, in steps of 0.01. The search halves the way back to the recipe's
   value.

A repair replaces values that a person chose. Its button therefore opens a dialog
that lists each replaced value, lock and style with its old and new value.
**Cancel** is the default. A repair of a locked part says that it unlocks it. Each
is one undo step. If there is none, the message says what to choose instead.

The `neutral-human` folder has these limits, measured over its controls with
both cooks:

| Choice | Limit | Measured |
| --- | --- | --- |
| `bob` at `height` 1, as in `builds/tall.json` | Scalp penetration of 2 mm | 3.0 mm |
| `bob` at `height` −1, as in `builds/short.json` | Silhouette distance of 30 mm | 30.8 mm |
| `short-beard` at `jaw-width` 1 | Penetration of 2 mm | 7.4 mm |
| `short-lashes` at `eye-opening` 1 | Penetration of 1 mm | 1.4 mm |
| `nose-length` 1 | No folded skin | Folds at the nose |

`bob` fits at `height` −0.5, 0 and 0.5, and `cropped` fits every shipped body. The
roster's Bram has the tall body, so choosing Bram for a human with the bob
offers **Change Hair to Cropped**.

#### Choose a roster member in World

A roster is a JSON file in the folder's `rosters`. It gives the inputs of
[H7](#h7-populations-and-aging) by file:
`tests/scenes/characters/neutral-human/rosters/market.json` is an example.

| Field | Contents |
| --- | --- |
| `schema` | 1. |
| `seed`, `revision` | 64-bit numbers in quotes, because JSON readers round large numbers. Increase `revision` when a file of the roster changes. |
| `bodies`, `faces` | `id` and `file` of each recipe. |
| `stages` | Optional adult stages: `name`, the baseline `body` and the `variant` body. |
| `styles` | `id`, `name`, `weight`, an optional `quota`, optional `minimumStature` and `maximumStature` in metres, and the `appearances` with an `id` and `file` each. |
| `people` | `id` in quotes, `name` and `body`. Optional are `face` and `style`, which lock a choice, `stage` and `reroll`. |

The quotas hold for the whole roster, so choosing one person resolves all of
them with `TryCookHumanPopulation`. This runs on a background worker and can be
cancelled. The result applies only if the human is still selected and has not
changed since. A number that is still being typed, a slider that is being
dragged and an open question count as changes. Cancelling, or choosing another
person, stops the cook before the next person. Otherwise it is discarded and the Editor says so.

The person's body, face and appearance files replace those of the human in one
undo step. The hair stays, because a roster does not describe it. The component
also stores the roster and the person's ID, which a game joins its own records
by. A later change to the roster does not redraw a human that is already placed.
Choose the person again to take it over. **None** forgets the person and keeps
the shape.

An unknown field, a value of the wrong type, a repeated ID or a missing reference is reported with the name
of the entry. If the quotas cannot be met, the message names the style and the
numbers to change.

#### Finish H8

In World, choose a roster member, change proportions, lock the face, reroll
hair and switch outfits. Exercise keyboard and controller input, invalid
edits, cancellation, undo, redo, save and reopen. Play the selected World.
Package that character and motion in a clean installed native SDK sample
without source assets or Editor libraries. Compare person and binding IDs,
visible assignments and posed landmarks at matched ticks on the selected
camera. Include a missing dependency and an incompatible save. Static
portraits cannot qualify skinned motion.

## Evidence for each delivery

Pin fixture and tool revisions, seed, numerical profile and reference outputs.
Declare tolerances before evaluation, in metres for gaps and landmark errors,
radians for rotations and pixels at a recorded camera and resolution for
silhouettes. Keep a held-out shape or pose alongside boundary cases. Record
maximum error and the offending region, plus an artist's comparison of the
silhouette and face. Averages can conceal a single detached eyelash.

Require identical canonical choices and cooked bytes under repeat runs in
the same profile, reordered independent inputs and cold or warm caches.
Compare different numerical profiles with documented tolerances. Include
malformed inputs, capacity failures and stale work. Record unique mesh and
texture bytes, peak memory with both generations resident, cold cook time
and median and p95 edit latency. For GPU results, name the backend, device
and capability in the [coverage ledger](../development/gpu-coverage-ledger.md).
Qualify browser support separately when a browser consumer exists.

## Design references

Thanks to Matthew Loper, Naureen Mahmood, Javier Romero, Gerard Pons-Moll
and Michael J. Black for [SMPL, A Skinned Multi-Person Linear Model](https://smpl.is.tue.mpg.de/)
(SIGGRAPH Asia 2015, project abstract). The distinction between identity,
pose correction and shape-dependent joint placement informs H1 and H5.
Ludus starts with authored displacements and joint guides.

Thanks to Tomas Möller and Ben Trumbore for [Fast, Minimum Storage
Ray-Triangle Intersection](https://doi.org/10.1080/10867651.1997.10487468)
(Journal of Graphics Tools 2(1), 1997). H1's self-intersection check tests
each triangle edge against the other triangle with their method.

Thanks to J. Andreas Bærentzen and Henrik Aanæs for [Signed Distance
Computation Using the Angle Weighted Pseudonormal](https://doi.org/10.1109/TVCG.2005.49) (IEEE Transactions on
Visualization and Computer Graphics 11(3), 2005). H4 signs the distance from
a card to the skin with their pseudonormal. Thanks to Adriaan Van Oosterom and
Jan Strackee for [The Solid Angle of a Plane Triangle](https://doi.org/10.1109/TBME.1983.325207)
(IEEE Transactions on Biomedical Engineering 30(2), 1983). H4's tests sum
their solid angles as the independent inside test.

Thanks to Tianye Li, Timo Bolkart, Michael J. Black, Hao Li and Javier Romero
for [Learning a model of facial shape and expression from 4D scans](https://flame.is.tue.mpg.de/)
(SIGGRAPH Asia 2017, project abstract and variation examples). Separating
neutral shape, expression and articulated parts informs H2's return-to-neutral
test. Neither reference introduces a dependency on model files, scan data
or training code.
