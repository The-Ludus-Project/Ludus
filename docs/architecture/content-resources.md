# Content resources and loading

Status: Architecture contract; initial native implementation is described in
[implementation evidence](../development/audio-content-evidence.md). Baseline inspected on October 2, 2026,
HEAD `9a71dd1`. This historical proposal specifies shared resource identity and
loading for levels and audio. The implemented native audio subset is documented
in the linked evidence; general level loading remains a separate proposal.
Read [audio authoring](audio-authoring.md), [milestones](audio-content-milestones.md),
and [implementation handoff](audio-content-codex-handoff.md).

The proposed [resource manager architecture](resource-management.md) extends these
contracts to shared asynchronous acquisition, typed resident versions, explicit
budgets and later cooking/streaming. Its [reference review](resource-management-reference-review.md)
records the relevant Gems readings and design refinements. That broader proposal
preserves the current version-1 formats and does not claim its future coordinator
or nonblocking integration is already implemented.

## Outcome and boundaries

A composer exports audio, registers it under a stable resource ID, authors sound
behavior, and saves a project that another machine can load. A level references
those same IDs. Development tools and packaged games validate the same definitions.

Start with an explicit catalog and typed audio loader. Do not require reflection,
a general importer plugin system, a database, a VFS, a binary bank compiler,
a job scheduler, or the proposed world implementation. A compiled sample can
exercise loading before levels exist. The following choices are Ludus proposals.

## Ownership and dependency direction

| Owner | Responsibility |
| --- | --- |
| Content catalog | Immutable ID, kind, relative path and revision records |
| Audio content loader | Decode definitions, resolve references, prepare audio, own leases |
| Game session | Active/pending level leases, sound delivery, music context |
| AudioSystem | Prepared clip/stream storage, playback and acknowledged retirement |
| Editor document | Mutable draft, saved digest, validation errors, document revision |
| Packaging tool | Validate dependencies and stage immutable release files |

Introduce `modules/content/`, exported as `Ludus::Content`, only for the catalog,
resource IDs, owned byte acquisition, bounded status/diagnostics and leases that
have demonstrated use. It depends on Base and Containers, never Audio, RHI,
GameplayWorld or Qt. Audio definitions and preparation belong in
`modules/audio/content/`, exported as `Ludus::AudioContent`, depending on Content
and Audio. Dynamic music later uses `modules/audio/music/`, `Ludus::Music`.
Keep source files in `src/`, public headers in `include/`, implementation headers
in `src/internal/`. Content and AudioContent now export these SDK targets; Music remains proposed.

Cooked interchange formats are contracts owned by neither the tools that write
them nor the runtime that reads them. The LUSCN cooked scene format lives in
`modules/content/scene_format/`, exported as the header-only `Ludus::SceneFormat`
INTERFACE target: versioned POD record layouts (header, texture, material V1/V2,
mesh, vertex, object), limits and constants with `static_assert`ed sizes. It
depends only on FoundationBase. `Ludus::SceneCook` and the Editor World composer
write it, and `Ludus::Resources` (`SceneDefinition::Decode`) reads it for the
renderer; the cooker never links the renderer and the runtime never links the
cooker. A format change bumps its version in that header and updates both sides
in the same change.

Qt adapters stay private to `apps/editor`. Do not move Qt JSON objects into runtime
headers. Select and pin a bounded, explicit-error JSON parser during the first
implementation audit; demonstrate compatibility with `-fno-exceptions`, duplicate
key detection and fallible storage. The parser stays behind `.cpp` boundaries.
Reuse a suitable existing codec if one has appeared since this baseline.

## Catalog schema

The conventional location is `content/catalog.json`, relative to the game source
root. Do not change the strict version-1 editor project descriptor just to add
content; derive this location from its resolved `source_dir`. Changing roots is
future versioned project configuration. The current root is its parent `content/`.

This is a complete illustrative catalog:

```json
{
  "version": 1,
  "resources": [
    { "id": "audio/impact-a", "kind": "audio-source", "path": "audio/impact-a.wav" },
    { "id": "sound/impact", "kind": "sound", "path": "audio/impact.sound.json" },
    { "id": "audio/forest-loop", "kind": "audio-source", "path": "audio/forest-loop.flac" },
    { "id": "music/forest", "kind": "music", "path": "audio/forest.music.json" }
  ]
}
```

All fields shown are required. IDs are case-sensitive lowercase ASCII letters,
digits, slash and hyphen, maximum 128 bytes. Segments are nonempty; no leading or
trailing slash. IDs are globally unique across kinds. Paths use forward slashes,
are relative, nonempty UTF-8, maximum 1024 bytes, and contain no empty, dot or
parent segments, backslash or absolute prefix. Resolve under the canonical content
root and reject symlink escapes too. Files must be regular files. Do not interpret
IDs as paths. Catalog entries can move without changing IDs.

Version 1 now also accepts `mesh` for Stage 3 immutable CPU geometry. Existing
three-kind catalogs retain their byte/schema behavior; older readers reject this
new kind explicitly. A mesh path is a normalized identity/source label in the
initial in-memory adapter, not a file-format or runtime-import promise. See the
[implemented mesh profile](resource-management.md#implemented-stage-3-profile).
The browser labels mesh entries explicitly and reports that mesh editing is unavailable.
Audio import preserves those entries without treating them as sound dependencies;
the audio workspace and audio packaging validator reject mesh roots explicitly.
Catalog version 2 accepts `level` for an immutable game-owned definition alongside
`cooked-geometry`. The [World Demo](../examples/world-demo.md) binds its parsed
definition in memory. The catalog path labels the input and the game still owns
the level schema and decoding. Catalogs using only version 1 kinds keep their
version 1 encoding. A game binding validates that a level's audio
key names the required sound/music kind. Numeric resource indices are resolved
on the cold path and never persisted as authored identity.

### Transactional catalog reads

`Catalog::Read` validates a bounded candidate and publishes it in resource ID
order. A failed read preserves the previous entries and their borrows. Entry
strings are copied into the candidate, so the input bytes can be released after
the call.

For schema and entry validation, `Diagnostic::Field` identifies where to look.
For example, `version` identifies a missing or unsupported version, and
`resources[3].path` identifies the path in the fourth authored record. A shape
error can identify the containing object as `$` or `resources[3]`. These paths
have no source byte offset and use `parsing::UNKNOWN_BYTE_OFFSET`. Syntax
failures use the JSON parser's byte offset when available. A record count limit
or failure to allocate the candidate points to `resources`.

The encoded input is capped at `MAX_DOCUMENT_BYTES`. Candidate storage is one
allocation of `count * sizeof(Resource)`, bounded by `MAX_RESOURCES`. The
separately bounded JSON workspace overlaps both the candidate and the previous
entries until publication. The catalog's allocation domain can measure all
three as requested bytes. See [P2 measurement and failure evidence](parsing.md#p2-catalog-read-evidence).

## Definition validation

Readers reject duplicate keys/IDs, unknown fields or versions, wrong kinds,
missing references, invalid scalar types, nonfinite values, and dependency cycles.
Own all surviving data before releasing input buffers. Diagnostics include resource
ID, source file, property path, error code and line/column where available.
Ordinary malformed content returns a status, never an assertion or exception.

Version-1 default ceilings are 1 MiB per JSON document, 4096 catalog entries,
32 nesting levels, 256 dependency edges per definition and 16384 total edges.
Lower application limits are allowed; increasing them requires capacity and
peak-memory evidence. Audio byte and PCM limits remain separate and use the
existing AudioSystem budget. Check every size product and peak allocation.

### Limit ownership

Admission ceilings are inclusive. `ludus/content/limits.h` owns Content's
`MAX_DOCUMENT_BYTES`, `MAX_RESOURCES` and the independent `MAX_SAVE_BYTES`
persistence budget. `ludus/content/scene_format/limits.h` owns cooked mesh,
texture and bundle ceilings shared by producers and runtime decoders.
`ludus/content/scene_cook/limits.h` owns importer source-file, metadata,
artifact/resident-closure and scene-catalog budgets.
`ludus/content/sprite_format/limits.h` owns the sprite atlas's page extent, page,
frame, clip, cell and gutter ceilings, shared by its cooker and its reader. The
original public headers
continue to expose these names for source compatibility.

The scene asset catalog (`assets/catalog.json`, an object of resource records)
is a different schema from Content's audio catalog (an array of records): its
encoded JSON ceiling is **64 MiB**, while scene level/metadata documents remain
**1 MiB**. Each record's build carries one `source_inputs_sha256`, the SHA-256
of its import's canonical source-input digest map (build record schema 2). The
imported scene manifest keeps the map itself, so the catalog grows with resources,
not resources times source files. Records of the frozen `pbrt-reference-v1`
profile keep the full map in `source_inputs` (schema 1) so their artifact keys
stay equal to the scene pipeline goldens. Schema 1 records written by earlier
imports remain valid; reimporting their source rewrites them in schema 2. The
4096-record ceiling is unchanged. Neither catalog's encoded byte ceiling is
a peak-memory guarantee: parsing, candidate construction and serialization can
coexist with the published representation.

Editor preview JSON/mesh files and encoded PNG files have independent input
ceilings in `apps/editor/src/internal/render_scene_limits.h`. Decoded texture
and assembled bundle checks use SceneFormat's constants. Equal numeric values
do not imply shared policy; source bytes, decoded bytes and peak allocations
must remain distinct. Changes to capacity require updating readers, parser
budgets, writers, diagnostics and boundary regressions together. Do not raise a
limit as part of a naming or ownership refactor.


Definitions form an acyclic dependency graph: sound/music -> audio-source.
Future dynamic music also references stinger sound definitions. No executable
scripts, plugin names or arbitrary runtime function references belong in content.

## Loading and resource leases

Conceptual state flow:

```mermaid
stateDiagram-v2
    [*] --> Unloaded
    Unloaded --> Reading
    Reading --> Validating
    Validating --> Preparing
    Preparing --> Ready
    Reading --> Failed
    Validating --> Failed
    Preparing --> Failed
    Ready --> Retiring
    Retiring --> Unloaded
```

Every pending stage can be cancelled. Request identity contains loader session,
request generation and catalog revision. Late completions cannot publish into a
replacement request or closed editor project. Failure/cancellation releases only
candidate leases and preserves any active revision. Failed resources can be
retried explicitly; no unbounded automatic retry.

A lease pins one immutable definition revision and its dependency closure.
Multiple clients may share a prepared clip within the same audio session and
preparation profile. Cache keys include source content digest, import settings,
loop descriptor and session rate/identity; a hash alone is not a durable resource
ID. A stream source can be shared, but each stream playback needs its own prepared
instance, decoder and ring. Release cannot immediately free storage still used
by voices or jobs. Use AudioSystem retirement and terminal acknowledgments.

Acquire all required candidate resources before level activation. Validate peak
budgets for active and candidate content together. On failure keep the active
world and audio leases intact. Optional resources require an explicit game-owned
fallback policy; do not turn missing required music into success silently.

Preparation and file operations run outside the audio callback. Native acquisition
uses owned readers on a worker; browser acquisition returns to the event loop
while fetch is pending. Initial browser streaming still retains bounded encoded
bytes, as specified by the existing audio design. Do not advertise HTTP range
streaming or bounded download memory.

All AudioSystem calls remain serialized on its control owner. UI/background
results carry owned values to that owner; they never call it concurrently.
Expose status polling and cancellation instead of blocking the browser or GUI.

## Saving and replacing content

Canonical writers emit version and fields in fixed order, explicit defaults,
sorted catalog IDs, stable numeric formatting and a final newline. JSON has no
comments. Reject unsupported versions instead of dropping unknown data on save.

Documents track the last-read digest. Before replacement, reject an external
change with a conflict diagnostic and retain the dirty draft. Write a temporary
file in the same directory, flush as supported, and atomically replace the
original. On failure retain the original and report failure. Replacement protects
one file; do not claim a transaction across catalog, definition and audio files.

Import external audio by copying into the content root. Prepare/validate a staged
copy first, then publish it and register it. If catalog publication fails, the old
catalog remains valid; report the unreferenced file and allow cleanup. Never
publish a catalog pointing to a file that has not been successfully written.
Deleting registered sources is refused while referenced; report the referring IDs.

The [S3 editor content browser](../development/editor-workspace.md#s3-content-browser)
implements native copy imports with immutable, content-keyed source candidates
and a compare-and-swap catalog switch. Both Content and Audio entry points use
the same implementation. Candidates and superseded versions are retained;
automatic garbage collection is not implemented.

Reimport keeps the resource ID and authored settings, validates changed sample
rate/length/loops, and prepares a new revision before publishing. Old voices retain
the old revision until completion; new triggers use the new revision. Existing
music continues until an explicit restart or safe musical boundary in later work.
Peak-budget failure preserves the old revision. Whole-world restart is not
required for an audio replacement.

### Native saves

Include `<ludus/content/content.h>` and link `Ludus::Content`. Read saved bytes
into an owned buffer, then use their digest when publishing a validated draft:

```cpp
ludus::content::Bytes saved;
auto status = ludus::content::ReadFile(root, "catalog.json",
                                     ludus::content::MAX_DOCUMENT_BYTES, saved);
if (status == ludus::content::Status::Ok)
{
    const auto expected = ludus::content::Hash(saved.Data());
    // draftBytes is the validated candidate document owned by the caller.
    status = ludus::content::SaveFile(root, "catalog.json", draftBytes, &expected);
}
```

`ReadFile` replaces its output only on success. After a successful save, retain
the digest of the new bytes for the next edit. Pass `nullptr` instead of an
expected digest to require that a new destination does not exist. Run these
synchronous operations outside audio callbacks and render critical paths.

`Content::SaveFile` supports Windows, Linux, macOS and Emscripten MEMFS.
Windows verifies the expected SHA-256 against a bounded read bracketed by native
revision observations. The [FoundationFilesystem publisher](filesystem.md#f5-persistence-and-cooked-file-hints)
then rechecks that revision under its writer lock before staging and before
atomic replacement. Create-only saves check absence under the same lock.
Windows requests file sync and inherits the directory ACL. The native revision
stamp cannot detect an external writer that preserves its metadata.
The browser path requires one filesystem owner and never yields between digest
checks and rename. It skips the unsupported native writer lock and publishes only
volatile session memory; download is still required to keep edits across reload.
It keeps the same public signature and SHA-256 expected-digest policy. Other platforms return
`Unsupported`; portable catalogs and JSON processing do not depend on this save
backend. Watchers and asynchronous acquisition are separate filesystem operations.

The caller supplies a trusted existing root and a validated relative UTF-8 path.
Root symlinks are allowed; every child-directory component and destination is
opened relative to a descriptor with symlink following disabled. Destinations
must be regular files or absent; FIFO checks are nonblocking. Already-open
directory mutation, hard links and privileged actors are not a sandbox guarantee.
The caller creates parent directories; the adapter does not create them.

On Linux and macOS, a nonblocking exclusive `flock` on the parent directory serializes cooperating
Ludus writers. A busy lock, missing expected file, or digest/absence mismatch
returns `Conflict`. Other open/read errors retain their actual Content status
(`IoError`, `Limit`, or `OutOfMemory`) rather than being called a conflict.
The expected digest is checked before staging and immediately before rename;
uncooperative writers can still race the final check and publication.

Writes are capped at 32 MiB. The adapter exclusively creates `leaf.ludus-save`
in the same directory with mode 0600. The suffix counts toward native filename
limits. Existing temporary files or symlinks are never overwritten or removed;
report `IoError` and inspect them before retrying. Checked complete writes retry
interruptions and short progress; file sync and close must succeed before atomic
publication. Darwin uses its `renameat` API, declared by `<sys/stdio.h>` without
importing C stdio diagnostics; Linux retains its descriptor-relative rename
syscall. Existing readers retain their opened revision after replacement.

Failure before rename preserves the destination and attempts to remove the owned
temporary. Cleanup may itself fail, so a crash or filesystem error can leave a
temporary for manual inspection. `Ok` reports completed atomic publication.
Directory sync after publication is best-effort; failure cannot roll back the
completed rename and is not returned as a failed save. File `fsync` is not a
drive-cache flush or a power-loss durability guarantee. This API intentionally
does not claim those stronger guarantees.

Native tests cover create/replace, empty files, stale/absent digests, busy locks,
UTF-8 nested names, root aliases, child/leaf/temporary symlinks, FIFO/directory
rejection, size admission and retained reader revisions. A separate exception-free
test archive compiles the same implementation with private syscall seams on both
Linux and macOS. It exercises interrupted/short/zero/partial writes, file sync and
close failure, rename failure, an edit between digest checks, temporary cleanup,
lock release on retry, and best-effort directory sync. Hooks are not installed or
present in the production archive. macOS CI runs native and fault tests in
Development and under ASan/UBSan, and analyzes the save implementation and tests.

Thanks to **Apple**, *Mac OS X Manual Pages*,
[flock(2)](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/flock.2.html),
[rename(2)](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/rename.2.html)
and [fsync(2)](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/fsync.2.html),
for advisory-lock ownership, atomic rename and the distinction between filesystem
sync and drive durability used here. The implementation is independent; no
upstream code was copied.

## Packaging and reproducibility

Begin with a tool that accepts explicit root resource IDs, walks dependencies,
validates content, and copies WAV/FLAC plus definitions into a clean staging
folder with a generated catalog. Game level code supplies its resource roots;
do not infer every possible dependency from arbitrary game source code.

Generate sorted output and a manifest of SHA-256 source/output digests, schema
version and tool version. Write the completion manifest last. Failed staging is
not a usable release and does not replace the previous complete package.
Runtime opens only the release catalog and does not depend on DAW files, host
absolute paths, the editor or a developer cache. Include resource licenses in
release inputs where required. Binary packs and lossy encoding are later work.

Derived waveform/preparation data is rebuildable. Store it under ignored project
output, keyed by source digest plus algorithm/tool/settings version. Commit source
audio, definitions and catalog according to the game repository's binary storage
policy. DAW projects and instrument licenses stay under composer control; never
package them implicitly.

## Relation to the world design

Follow [level loading](level-data.md) for candidate activation and
[frame updates](frame-update.md) for presentation delivery. This package adds
resource mechanics without making Content depend on the world or inventing
built-in entity kinds. A standalone audio sample must remain possible.

### Authored scene lighting (LUSCN v3)

LUSCN version 3 retains the 68-byte header and texture payloads. Its material,
vertex and object records are respectively 48, 40 and 64 bytes. An object gains a
stable nonzero scene-local identity; a vertex gains independent normalized bake
coordinates. Material emission retains its sidedness, emitter equivalence-group
identity and optional per-placement luminous flux. Producers resolve requested
power independently for each bound Shape using its world-space area and emitting
side count. Merging emitters is valid only when their resolved RGB luminance,
sidedness and power semantics agree. The existing six-mesh/eight-material limits
remain explicit admission limits; exceeding them must fail with a diagnostic.

The final 28-byte lighting trailer selects the fixed linear Rec.709 photometric
proxy, followed by at most 128 analytic light records of 64 bytes each and an
optional tightly packed float32 RGB environment. Directional RGB intensity is
illuminance in lux; point/spot intensity is candela. Emission and environment
radiance use RGB nits. This proxy deliberately approximates spectral authoring;
it does not promise PBRT spectral parity. Environment images are equirectangular,
rows north to south, with an explicit RGB multiplier. Zero dimensions select
constant RGB radiance; a black value means no environment. Mapping conversion
belongs to the producer, before serialization; equal-area maps cannot be labelled
equirectangular without resampling. HDR pixels are retained without tone mapping.

The canonical field schema, offsets, flags and bounds live in
`ludus/content/scene_format/luscn.h`. Serialization is field-by-field little-endian,
never a host-struct copy. The runtime decoder rejects unknown versions/profiles,
flags, duplicate instance or analytic-light IDs, invalid ranges, malformed HDR
payloads and nonfinite values. Decode works on a worker and publishes owned
immutable arrays only on success; every failure preserves the caller's previous
scene. Version 1/2 input retains its original material and sampler semantics,
two-sided emission, black environment and empty analytic light list. Stable IDs
are derived from legacy object and emissive-material order.

The allocation-free `BakeChartLayout` helpers assign a four-texel tile to each
triangle: a two-by-two interior plus one-texel replicated gutter. A corner's chart
UV depends only on its triangle and corner number. Version 3 producers duplicate
indexed vertices and store those UVs; version 4 consumers duplicate vertices when
they need charts and assign the same UVs (see [indexed scene meshes](#indexed-scene-meshes-luscn-v4)).
Source texture UVs remain separate. Sample without mipmaps. Distinct placements require independent baked
irradiance because transforms and visibility differ. Chart allocation, mesh
vertex expansion and irradiance storage must all fit their explicit budgets;
packing does not establish a valid bake or perform transport. The first layout
supports coarse per-triangle irradiance and is not a general lightmap unwrapper.

The scene asset pipeline stores the validated v3 lighting trailer in a content-addressed
`lighting` artifact. Its owning scene manifest references that logical ID and binds
its exact artifact revision through the normal dependency closure. Save, reopen,
relocation and release publication therefore need no source files to reconstruct
lights or HDR environments. V3 artifacts use build target `portable-rgba8-f32-le-v3`;
legacy artifacts retain their existing keys and byte-identical v2 assembly.

V3 material JSON adds `emission_flags`, `emission_power` and `area_source_id`.
The source ID is two exact unsigned 32-bit JSON integers `[low, high]`, never a
floating-point 64-bit value. Assembly scopes analytic IDs by the lighting artifact
identity and emitter equivalence groups by their owning scene identity. Placed
instance IDs derive from persistent level object UUIDs, so renaming/reordering or
moving a project does not change identity. Duplicate/colliding instance and analytic
IDs reject; reusing an imported scene's provenance does not duplicate its lighting.

Distinct imported environments add in linear radiance. Constant environments sum;
equal-sized HDR maps and constant/map combinations sum with a shared per-channel
scale. Source scales sum within the v3 `[0,10000]` bound and normalized HDR texels
remain in that range; overflow rejects the candidate. A single imported map retains
its original texels and multiplier, including zero-energy channels. Different HDR
map dimensions reject explicitly: this storage codec does not choose a resampling
policy. The combined light list remains bounded at 128 and the assembled packet
remains bounded by its version's byte limit (64 MiB for versions 1–4 and 576 MiB
for versions 5–11). Individual artifacts retain the 384 MiB `MAX_ASSET_BYTES`
ceiling. Encoded logical dependency closures have a separate 640 MiB
`MAX_RESIDENT_CLOSURE_BYTES` ceiling
because they also carry material JSON, scene manifests and licenses. Shared files
are charged once per selected logical resource. This is not a decoded or peak-memory
budget, and assembly still enforces the version's bundle limit. No environment or
light is silently dropped.

When legacy and v3 resources coexist, assembly expands legacy vertices with zero
bake UVs and synthesizes stable legacy emitter identities while retaining their
two-sided emission semantics. Zero UVs preserve the missing-chart state; they do not
qualify a valid indirect bake. Producers must supply actual nonoverlapping bake
charts before requesting baked lighting. The source asset regression suite exercises
runtime decoding after multi-import, save/reopen, relocated reconstruction and
release publication, alongside the unchanged legacy byte goldens.

### Indexed scene meshes (LUSCN v4)

Version 3 stores one 40-byte vertex per triangle corner, because each vertex
carries its own bake chart UV. Its 500,000-vertex ceiling therefore admits at
most about 166,000 triangles, which cuts real scenes such as Sponza (262,000
triangles over 192,000 vertices) roughly in half. Version 4 keeps every
version 3 header, texture, material, object and lighting record, but mesh
vertices are the 32-byte version 1/2 `VertexRecord` again and meshes stay
indexed. Bake chart UVs are not stored. A consumer that needs charts expands
each triangle corner and assigns `TryGetBakeChartUv(layout, triangle, corner)`,
which yields the same per-triangle layout that version 3 stored. The decoder
leaves `SceneMesh::BakeTexcoords` empty for version 4, and the static lighting
bake derives its tiles from the indices.

`MAX_VERTICES` still bounds unique vertices across the bundle and `MAX_INDICES`
each mesh. Because consumers expand corners, version 4 adds
`MAX_TOTAL_INDICES` (1,500,000) across all meshes: three times the corner count
that version 3's vertex ceiling allowed. The best-effort importers and the
Editor's World composition now write version 5 (below). The reference profile
keeps its version 1/2/3 output and byte goldens.

The scene asset pipeline splits a version 4 bundle into parts with build target
`portable-rgba8-f32-le-v4`. Version 4 mesh parts have the legacy vertex layout.
Assembly selects version 4 whenever any mesh part is version 4. Version 3 mesh
parts then drop their stored bake UVs, since consumers derive identical
coordinates, and legacy mesh parts are copied unchanged. Without a version 4
part, assembly produces exactly the version 2 or 3 bytes it produced before.

### Import profile and alpha masks (LUSCN v5)

Versions 1 to 4 share the *resident reference profile*: 6 meshes, 8 materials,
8 textures, 128 objects, 32 MiB of textures and a 64 MiB bundle, sized for the
first reference scene. Real scenes need one material per source material; the
best-effort planner used to merge Khronos Sponza's 25 materials into six. Version 5
keeps every version 4 record except the material, and admits the larger *import
profile*. `IMPORT_LIMITS` in SceneFormat's `limits.h` governs one source cook.
`content::scene_format::GetBundleLimits(version)` selects the assembly and
decoder limits for the version.

| Limit | Versions 1–4 | One source cook, versions 5–11 | Assembled World, versions 5–11 |
| --- | --- | --- | --- |
| Meshes / materials / textures | 6 / 8 / 8 | 256 / 256 / 256 | 256 / 256 / 256 |
| Placed objects | 128 | 1,024 | 1,024 |
| Unique vertices (combined) | 500,000 | Bounded by encoded bundle bytes | Bounded by encoded bundle bytes |
| Indices (combined, versions 4 and later) | 1,500,000 | Bounded by encoded bundle bytes | Bounded by encoded bundle bytes |
| Combined RGBA8 texture bytes | 32 MiB | 256 MiB | 352 MiB |
| Bundle bytes | 64 MiB | 384 MiB | 576 MiB |

Per-texture limits (4096 texels per side, 16 MiB) are unchanged.

The import profile no longer imposes separate 2,000,000-vertex and
6,000,000-index scene ceilings. Its conservative count guards are derived from
the corresponding bundle byte ceiling and the wire component widths, so any geometry that
fits the actual bundle passes those guards. The decoder validates each mesh's
encoded extent before allocating. The best-effort planner reserves the complete
geometry (32 bytes per v5 vertex, 48 per v6 vertex, four per index, plus records)
and rejects an oversized scene rather than dropping placements. Textures and
lighting share the remaining bytes. This changes admission policy without
changing the v5/v6 wire layout; old binaries retain their older admission limits.
Renderer preparation, GPU allocation and bake-atlas limits are separate contracts.
The best-effort cooker shares byte-identical vertex records before budgeting;
see the [Bistro geometry acceptance](../development/best-effort-scene-import.md#pbrt-bistro-geometry-acceptance)
for retained triangle counts and remaining material approximations.

`MaterialRecordV5` (56 bytes) stores `AlphaMode` in the version 3 reserved word,
then `AlphaCutoff` and a new reserved word. `ALPHA_OPAQUE` ignores texture alpha
and requires a zero cutoff. `ALPHA_MASKED` discards surface points whose straight
base-texture alpha is below `AlphaCutoff` in [0, 1] (equal alpha survives), in
rasterized views and in transport alike; an untextured masked surface is fully
covered. The decoder exposes them as `SceneMaterial::IsAlphaMasked` and
`AlphaCutoff`, and rejects unknown modes, an opaque nonzero cutoff and thresholds
outside [0, 1]. There is no blended transparency.

The best-effort importers cook alpha masks into the base texture's alpha (see
[best-effort scene import](../development/best-effort-scene-import.md#budget-planner)).
The Editor draws masked materials with the renderer's `MaterialAlpha::Masked`, in
the lit, debug and unlit paths; Solid shading samples no texture and draws them
covered. The Editor's World composition writes version 5 or later, so composed Worlds use
the import profile.

The scene asset pipeline splits a version 5 bundle into parts with build target
`portable-rgba8-f32-le-v5`; mesh parts keep the version 4 layout. Material
descriptions of version 5 parts add `alpha_mode` (`"opaque"` or `"masked"`) and
`alpha_cutoff`. Assembly selects version 5 when any part is version 5, any
material description carries an alpha mode, or the level exceeds the resident
reference profile's mesh, material, texture or object counts; otherwise it
produces the version 2 to 4 bytes it produced before. A level places at most
1,024 objects, and a closure at most every part of one version 5 bundle plus a
scene and lighting part per import. Each catalog record identifies its import's
source set by one digest of the input map, so full Bistro (about 527 records from
1,131 source files) takes about 0.4 MiB of the 64 MiB catalog limit; the full
map in every record would have taken about 59 MiB.

### Surface maps, emission maps and tangents (LUSCN v6)

Version 6 keeps the version 5 records and import profile, and adds the material
detail the renderer's authored lit programs already sample:

- `MaterialRecordV6` (64 bytes) replaces the version 5 reserved word by
  `SurfaceTexture`, then `EmissionTexture` and `NormalScale`. The surface map is
  **linear data**: RG encode the tangent-space normal XY as `2 * channel - 1`
  (positive Z reconstructed), B multiplies `Roughness` (floored at 0.045) and A
  multiplies `Metallic`. The emission map is sRGB colour whose RGB multiplies
  `Emission`. Both share the base texture's coordinates and address mode.
  `NormalScale` in [0, 8] is zero without a surface map. Textures carry no encoding
  of their own: a texture referenced as a surface map must not also be a base or
  emission texture, and the decoder marks it `SceneTexture::IsLinear`.
- `VertexRecordV6` (48 bytes) appends `Tangent` (XYZ, handedness W). W is +1 or -1
  with the bitangent `cross(Normal, Tangent.xyz) * W` (the MikkTSpace/glTF
  convention), and the XYZ part perpendicular to the normalized normal must exceed
  `MIN_TANGENT_PERPENDICULAR`; or the tangent is all zero, and consumers derive the
  vertex's frame from its texture coordinates. The decoder exposes them as
  `SceneMesh::Tangents`, laid out like `MeshDescription::Tangents`.

The best-effort importers write version 7, retaining the v6 mesh/map layout and
adding the linear base-color multiplier in the v7 material extension (see
[best-effort scene import](../development/best-effort-scene-import.md#budget-planner)).
The Editor uploads surface maps as `Rgba8Unorm`, passes mesh tangents to
`CreateMesh` and the maps to `LitMaterialDescription::SurfaceMap`, `NormalScale`
and `EmissionMap` in Lit and the debug views; area-light proxies of
texture-modulated emitters use the emission map averaged over the emitting surface. Composed Worlds are
version 7 when source material extensions are present; authored schema meshes
carry absent tangents.

The scene asset pipeline splits version 6 bundles with build target
`portable-rgba8-f32-le-v6`. Material descriptions add `surface_texture`,
`emission_texture` (texture IDs or empty) and `normal_scale`, and depend on their
base, surface and emission textures in that order. Assembly selects version 6 when
any mesh part is version 6 or any material description has maps; older mesh parts
then gain absent tangents, version 3 parts dropping their stored bake UVs.


### Typed source materials (LUSCN v7)

LUSCN v15 admits coated conductors (`MaterialModel::CoatedConductor`, tag 13) in
the v7 record. `AlphaU` holds the coat's GGX alpha and `AlphaV` the conductor's.
`CoatingEta` and `CoatingThickness` hold the coat, and `Eta` and `K` the
conductor's complex index. Every field keeps the shared bounds of
`IsMaterialScatteringValid`. See the
[coated conductor layer](renderer-systems.md#coated-conductor-layer).

LUSCN v26 adds [finite contours](../development/editor-workspace.md#cut-a-rectangle-in-a-screen)
to the planar mask trailer. A zero opening count selects this representation.
Three little-endian uint32 words give the zero marker, occupancy at infinity
(1 for a perforated plane or 0 for a finite plate) and the segment count.
Each of the 1 to 32 segments stores four binary32 coordinates in local metres
(begin U, begin V, end U, end V). Each loop closes before the next starts.
The decoder rejects broken chains, zero-length segments, loops shorter than
three sides and coordinates outside the mask limits before publishing the scene.
World source retains the editable nodes. Only the evaluated result is cooked.
Interval masks in the same trailer retain their v25 encoding.

LUSCN v25 admits planar masks (`ANALYTIC_PLANAR_MASK`). After the analytic surface
records, one 24-byte `PlanarMaskRecord` follows for each mask, in surface order: the
opening count, the flags for an opening without an end, and two pairs of ends. Ends that
the mask does not use are zero. The v24 foliage follows the masks, and its table is empty
in a World without plants. World assembly selects v25 only when a mask is enabled, so
other bundles keep their version and bytes. Openings that are out of order, touch or are
not finite are rejected.

LUSCN v24 ends with the World's painted foliage, after the analytic surfaces: a
`FoliageTableRecord` with the set and part counts, each `FoliageSetRecord` followed
by its page bytes, then the `FoliagePartRecord`s. A set is one terrain's canonical
LUFOL page set with the lattice domain and terrain revision it must carry, its
sample spacing and its lattice origin in the World. A part names the mesh, material
and coarse mesh drawn at every placement of one species variant, so a mesh is stored
once for any number of plants. The decoder reads every page set in full and rejects
a repeated identity, a page set of another domain or revision, and a part that names
an absent set, species, variant, mesh or material. World assembly selects v24 only
when a terrain carries plants, so other Worlds keep their version and bytes. Scene
objects never include the plants. See
[Paint foliage in World](foliage.md#paint-foliage-in-world).

LUSCN v23 keeps the v22 layout and admits `ANALYTIC_HALF_PLANE` as a third kind of
analytic surface. World assembly selects it only
when an enabled Analytic Surface is a half-plane. An earlier version with that kind is
rejected. Scene bounds omit half-planes too.

LUSCN v22 appends three little-endian `uint32` texture indices to every material
after its cliff width: the colour atlas, surface atlas and control image of a
[layered terrain](terrain.md#layered-materials-in-world). All three are
`NO_TEXTURE` for an ordinary material. A layered material is opaque
metallic-roughness without a surface map, emission map or cliff width, and its
base texture keeps the baked colour. The decoder rejects a partial set, a wrong
atlas extent, a control image that names an absent layer or whose weights do not
sum to one, and colour use of a linear image. World assembly selects v22 only for
a World with layered terrain, so other Worlds keep their version and bytes.

LUSCN v21 ends with a list of analytic surfaces, after the environment pixels:
a `uint32` count of at most 256, then one 64-byte `AnalyticSurfaceRecord` each. A
record holds the source identity, `ANALYTIC_SPHERE` or `ANALYTIC_PLANE`, a material
index and the local-to-world transform. World assembly selects v21 only when the
World has an enabled Analytic Surface. The decoder rejects a zero or repeated
identity, an unknown kind, a missing material and a transform without an inverse.
Scene bounds omit planes. See
[Trace analytic spheres and planes](../development/render-graph-scene-shaders.md#trace-analytic-spheres-and-planes).

LUSCN v20 appends one little-endian binary32 tile width in metres to every
material after any program or spectrum. World assembly selects v20 only
when a slot requests [cliff projection](../modules/graphics/terrain.md#trial-cliff-projection-on-scene-meshes).
Zero keeps mesh UVs, including for other slots sharing the source material.
The decoder rejects negative or nonfinite widths, positive widths without
a finite reciprocal and incompatible materials. Earlier versions imply zero.

LUSCN v19 adds a measured complex index spectrum to rough conductor lobes
(`MaterialModel::Conductor` and `DiffuseConductorMix`, issue #2955). A 4-byte
little-endian `ConductorSpectrumRecord` follows each such material's v7 extension,
and its program record when it has one. The record holds one
`ConductorSpectrum` tag (`conductor_spectrum.h`): `None` (0), `Silver`,
`Aluminium`, `Gold` or `Copper`. Every other model writes no record.
`GetMaterialScatteringBundleVersion` selects v19 only for a material that names
a spectrum, so RGB-authored Worlds keep their earlier version and bytes. The
record's `Eta` and `K` hold the table's RGB index at 630, 532 and 465 nm, which
RGB transport uses. See
[spectral conductor indices](../development/polarimetric-wave-tracing.md#spectral-conductor-indices).

LUSCN v16 admits the `Eye` material (tag 14) using the v7 record width. Its first
`Eta` channel holds the relative cornea index. The three `K` channels hold the
inner iris radius, outer limbus radius and iris depth in globe-radius units.
`CoatingThickness` holds the dimensionless wetness. The other optical fields
retain their defaults and metallic is zero. The same fields are validated when
assembling a World override. See [raster eye](renderer-systems.md#raster-eye).

LUSCN v14 admits skin, written for a
[`skin` source material](scene-source-format.md#skin). The tag-12 material keeps
the v7 record: its K vector holds the RGB scattering distance in metres, each in
[0, `MAX_SKIN_SCATTERING_DISTANCE`] (0.1 m), and every other scattering field keeps
its default, so equal skin materials cook to equal bytes. The v6 record's metallic
must be zero; the decoder rejects any other value. Its base colour, roughness and
emission are the record's ordinary fields, so a zero distance is the
metallic-roughness material.

LUSCN v12 admits medium interfaces, written for a
[`medium_interface` source material](scene-source-format.md#medium-interface).
The tag-10 material keeps the v7 record: its K vector holds the enclosed medium's
RGB absorption per metre, and every other scattering field keeps its default, as
`IsMediumInterfaceValid` checks. Objects using the material are the closed medium
boundary, not surfaces. `IsMaterialScatteringValid` rejects the tag, so renderers
never install it as a surface material. Applications pass the boundary to RT1
captures as a `ReferenceMediumDescription`, as the
[reference-scene sample](../examples/reference-scene.md#absorbing-medium-capture) does.

LUSCN v11 admits [closure programs](scene-source-format.md#closure-program).
A program material keeps the v7 record with default scattering fields.
A 656-byte `MaterialProgram` record follows its extension; no other material
has one. The record holds the version, the constant, instruction and lobe
counts, eight float4 constants, 32 eight-byte instructions and eight 32-byte
lobes, in little-endian field order. Unused slots and padding are zero, so
equal programs cook to equal bytes. The decoder validates the record
completely. A project material description's `source_material` stores the
record as a lowercase hex `program` string, only for a program material.
Assembly decodes it through the same validator and writes it back after the
extension.

LUSCN v10 admits the version-1 [project BRDF program](scene-source-format.md#project-brdf-program)
using the v7 record width. For its tag, the two three-float vectors hold the
lobe weights and powers. The coating-thickness field holds the declared
fixed-dimension reflection flag as zero or one. A World or level slot can
carry a `project_brdf` binding with the project material resource ID
(`material`) and optional perceptual `roughness`. The material is a version-1
project BRDF or a closure program. It takes precedence over
the inherited material and preserves the original binding and coating.
Assembly checks every binding before it visits dependencies. A binding whose
material is missing from the catalog, or is no longer a project material,
fails with the material, the slot and the repair.
Slots with the same material resource and effective roughness share a cooked
record, including explicit roughness equal to the imported default.

LUSCN v9 admits a storage-only unresolved marker for named PBRT materials
without a supported model. It retains the v7 layout and the original material
identity. World level `material_mappings` optionally maps original material
resource IDs to replacement material resource IDs. Assembly resolves a single
mapping per slot and retains the original IDs and import provenance for
reimport. Renderers require resolved scattering. World draws the unresolved
surface with an editor diagnostic and asks the author to choose a replacement.

World level `material_definitions` optionally holds a created material per
resolved material resource ID. An entry is `{"model":"diffuse","base_color"}`,
`{"model":"metallic_roughness","base_color","metallic","roughness"}`,
`{"model":"coated_diffuse","base_color","coating_alpha","coating_eta",
"coating_thickness"}`, or `{"model":"coated_conductor","base_color",
"coating_alpha","coating_eta","coating_thickness","conductor_alpha",
"conductor_eta","conductor_k"}`, with a linear RGB `base_color` in [0, 1],
`metallic` in [0, 1], `roughness` in [0.045, 1], `coating_alpha` in [0.001, 1],
`coating_eta` in [1, 10000], `coating_thickness` in [0, 10000],
`conductor_alpha` in [0.0001, 1], three positive `conductor_eta` channels and
three nonnegative `conductor_k` channels, each at most 10000. Assembly writes every slot
that resolves to the ID with that model and those values in one shared v7
record. A diffuse record has zero metallic and roughness 1. A coated-diffuse
record is an ordered dielectric coat over a diffuse substrate: its base colour
is the substrate, and the coat controls seed the typed coat parameters that a
slot or shared coating instance then overrides through the coating path. A
coated-conductor record is metallic paint: `AlphaU` holds the coat alpha and
`AlphaV` the conductor alpha, and its base colour, metallic 1 and the
conductor alpha's square root as roughness are the raster approximation. The
record keeps the imported textures, emission, alpha mode and name, and the base
colour scales the base colour map. Skin and hair-card slot overrides apply on
top; a coating still needs a coated material (imported or created).
A source cannot be both a mapping source and a created material. The
catalog is unchanged, so reimport resolves new slots through the same entry.
Validation names the repair for an unknown model, missing or extra members and
out-of-range values.

World and level documents can store one `shared_coatings` instance per resolved
material resource ID. A slot-level `coating` record takes precedence over that
instance. A coated diffuse's instance is `{"alpha","eta","thickness"}`. A coated
conductor's instance adds its conductor, `"conductor_alpha"`, `"conductor_eta"`
and `"conductor_k"`, in the created material's ranges. Its conductor alpha sets
the record's raster roughness. Assembly rejects an instance whose shape does not
match the material's model and names the repair. Slots with neither use the imported values. Cooking interns matching
coatings per source material in the same table, including an override equal to
the imported defaults. Material mappings resolve the inherited instance from the original ID on reimport.

A World or level slot can carry a `hair_card` object instead of a coating or a
project BRDF. It holds the five
[hair-card strand controls](scene-source-format.md#hair-card), under the same
names as the scene source, and an optional `alpha_cutoff` in [0, 1] that
overrides the mask cutoff of a masked material. Assembly writes such a slot as a
LUSCN v13 `HairCard` record with zero metallic, keeping the inherited base colour,
roughness, textures and mask, and splits it from slots that inherit the same
material. Slots with equal controls share a record. Validation rejects a card
combined with a coating or project BRDF, out-of-range controls, and a cutoff on an
unmasked material, each with a message that names the repair.

A slot can instead carry a `skin` object holding a
[`scattering_distance`](scene-source-format.md#skin): three linear RGB metres in
[0, 0.1]. It may also hold a `base_color`, three linear RGB values in [0, 1] that
replace the inherited reflectance (which scales the base colour map), and a
`roughness` in [0.045, 1]. Assembly writes it as a LUSCN v14 `Skin` record with
zero metallic. The record keeps the inherited emission and textures, and the
inherited base colour and roughness that the slot does not set. The inherited
material keeps its own metallic for slots that still use it. Equal skin objects
share a record. Validation rejects skin combined with a coating, a project BRDF or
a hair card, out-of-range values, missing distances and other members, each with a
message that names the repair.

Version 7 keeps all version 6 records and appends a `MaterialExtensionV7` after
**each** material. Its width is derived from the explicit wire fields in
`ludus/content/scene_format/luscn.h`; never serialize host padding. The extension
stores a source command identity, a counted UTF-8 name with zero padding, a
`MaterialModel` tag, linear RGB reflectance, RGB complex-IOR `Eta` and `K`, resolved
GGX `AlphaU`/`AlphaV`, and coating IOR/optical thickness. Invalid tags, names,
padding, finite ranges or truncation reject without replacing the decoded scene.
Version 7 retains the import profile's geometry/texture/aggregate limits.

The source-material object in a project's immutable material artifact owns the
same fields, independently of texture catalog IDs. Split and assembly preserve it;
assembly chooses v7 when any referenced material has that object. Materials from
older bundles keep their original metallic/roughness model and untextured-black
contract. When mixed with v7 assets, assembly resolves that legacy base explicitly.
World composition also preserves these fields when combining imported and authored
geometry. Texture dependencies continue to refer to immutable catalog revisions.

The typed PBRT importer resolves its declared defaults at import. The current
subset admits diffuse, conductor, coated-diffuse and smooth dielectric or thin
dielectric definitions. A dielectric takes a scalar `eta`, or a `"spectrum eta"`
naming a pbrt-v4 glass or tabulating its index, stored as
[`n_d` and an Abbe number](renderer-systems.md#dispersive-dielectrics), and roughness
below pbrt-v4's smooth threshold. A coating's unexposed layer settings retain PBRT's defaults (zero medium scattering albedo,
zero phase anisotropy, ten internal events and one evaluation sample). It requires
explicit `remaproughness=false` and positive isotropic alpha for rough source
models. Unsupported profiles reject; no anonymous conversion to a different
material type is implied. `CoatedDiffuse` stores intent but still shades through
the documented legacy approximation. See the [scene guide](../examples/reference-scene.md#material-preserving-project-imports).

Named material logical UUIDs derive from the import namespace and exact source
name, with a separate per-emitter suffix for emission variants. Inline materials
use the source command identity. Runtime table indices remain transient: saved
Worlds reference logical material IDs, and each extracted triangle resolves its
accepted material binding. Changing optical parameters creates a new immutable
artifact revision and resets reference accumulation.
