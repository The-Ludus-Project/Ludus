# Game world reference

This small game demonstrates the first implementation of the
[world architecture](../architecture/game-world.md). Move the orange player
with WASD, attack nearby red guards with Space, and reach the green exit to load
the other room. P pauses, N advances one neutral tick while paused, and R restarts.
Click or focus the browser canvas before using keyboard controls. The green and
grey rectangles behind the actors are [scatter placements](#scatter-placements)
generated for each room from the session's world seed.

The reusable engine module contains only identity and component storage. This
application owns the level schema, component roster, simulation policies, input
bridge and session. It draws through the engine Renderer, the same renderer the
Editor's World viewport uses. The model builds and tests with the normal native
presets even when the graphical application is disabled.

The authored fixed shot remains the default. Use native `--follow-camera` or
browser `?camera=follow` to follow the orange player with a damped planar camera.
The [camera director](../architecture/camera-systems.md#c1-runtime-and-usage)
follows the interpolated player once per presentation. Restarting or entering a
room centers the player immediately. If the target disappears, the renderer
keeps the last accepted frame. Both shots use the same level schema and
minimum-width resize rule.

## Play the opening shot

Start `ludus_world_demo --sequence` or open the browser player with
`?camera=sequence`. In the built-in rooms, watch the orange player travel
right. At two seconds the camera cuts to a closer view as the player turns
back. At four seconds the level camera and the simulated player position
return. Press **R** to replay from the start of the room. **P** pauses and
**N** steps one tick while paused.

| Tick 119, wide view | Tick 120, cut to the return trip |
| --- | --- |
| ![The orange player above the guard in the wide room](images/world-demo-sequence-119.png) | ![The same pair in a closer view at the turn](images/world-demo-sequence-120.png) |

These 192 × 128 Vulkan frames show the first room one tick apart. The orange
player stays just above the red guard as the camera moves closer.

This [Sequencer example](../architecture/sequencer-cinematics.md#world-demo-playback)
overrides the player draw. Input, combat and collisions still use the simulated
position, so leave the movement keys up to watch the shot. The sequence uses
the windowed player's presentation loop and cannot run with `--headless`,
`--follow-camera` or fixtures that require the fixed camera.

## Run the application

Prepare the normal pinned native tools and dependencies with `./init.sh --cli`.
The optional renderer also requires the pinned Slang/SPIR-V tools:

```bash
./scripts/shader-probe bootstrap
out/host-tools/venv/bin/cmake --list-presets=configure
out/host-tools/venv/bin/cmake --list-presets=build
out/host-tools/venv/bin/cmake --list-presets=test
out/host-tools/venv/bin/cmake --preset linux-clang-development   -DLUDUS_BUILD_WORLD_DEMO=ON   -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"   -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val"
out/host-tools/venv/bin/cmake --build --preset linux-clang-development --target ludus_world_demo
out/build/linux-clang-development/apps/world_demo/ludus_world_demo
```

The CMake cache stores local tool paths; do not commit those paths. Existing CMake
Tools settings select the pinned CMake and selectable presets. `--headless` runs
120 simulation ticks without a window; with `--headless`, `--frames N` runs `N`
ticks instead. Without `--headless`, `--frames 10` presents ten native frames and
exits through ordinary shutdown. `--trace-output <path>` captures the whole run
with FoundationProfiling and writes a Perfetto trace there; it fails in a
profiling-disabled Release build and is not available for the browser window.
[Runtime profiling](../development/runtime-profiling.md) runs these modes on a
schedule. The player exits before opening a window when an argument is unknown,
lacks its value, is out of range or repeats the level choice. Its error names the
option and the values it accepts.

In Perfetto, the trace includes [allocation-domain gauges](../modules/foundation/profiling.md#memory-gauges)
on the main thread alongside the timing events. Headless runs sample before
loading the World, after activation and after the last tick while the session is
still alive. Native windowed runs sample before application startup and on
both sides of explicit shutdown. Use `LiveRequestedBytes` to compare the
covered footprint and the change in `AllocatedBytes` and `FreedBytes` to see
cumulative traffic between samples. The memory coverage manifest lists excluded
paths. Concurrent activity can affect the consistency of a sample.

The native loop is [paced](../architecture/high-resolution-time.md#native-frame-pacing).
The FIFO swapchain paces presented frames. Frames that present nothing (startup,
loading) wait at 60 Hz instead of polling. While the window is minimized or
occluded, every frame waits at 10 Hz (or a lower cap) and the simulation pauses;
showing the window restarts pacing at once. `--frame-rate N`
caps every native frame at `N` per second (1 to 1000); with `--headless` it paces
each tick iteration without changing the ticks run or the replay hash.
Use `--frames 300 --pacing-report` in a Development build to log wake lateness,
frame starts, CPU EndFrame returns, adjacent display intervals and the reported
refresh period. A zero sample count means that measurement was unavailable.
Use `--pacing-trace` for the ordered rows or `--pacing-slowdown` to add
repeatable delays and recovery. Both trace options require a native window.
See the [measurement procedure](../architecture/high-resolution-time.md#native-frame-pacing).
Browser builds use presentation callbacks and reject native pacing options.

To investigate uneven motion, run the native player with `--follow-camera` and
hold a movement key in an open part of the room. The player should move slightly
ahead of center and settle back at center after you release the key. Pause or
step to center the exact completed pose. In a debugger, compare the player draw
with `CameraTrace.Desired` and the damped eye with `Camera.Pose` in the same frame.
If the whole image holds, compare frame-start and
EndFrame-return intervals with `--frames N --pacing-report`. EndFrame-return
time measures the CPU boundary and can differ from when an image appears on
screen. The Editor's Timing panel measures the separate live-reload game host.
For this demo launched via **Play This World**, use the player's own report.
[Huw Bowles, Jitternator debugging experiments](https://github.com/huwb/jitternator/blob/8830f3734d4bf8ff97b27132fbd8ef5c251b1232/README.md#debugging-experiments--tests).

For the browser, prepare `./init.sh --cli web-emscripten-development --preset-only`,
enable `LUDUS_BUILD_WORLD_DEMO=ON` in that preset's local CMake cache, and run
`./scripts/build web-emscripten-development`. Serve
`out/build/web-emscripten-development/apps/world_demo/` over HTTP. The graphical
application is opt-in so normal native onboarding does not require shader tools.
Browser builds use the existing pinned Slang, SPIRV-Tools and SPIRV-Cross helpers.

### macOS Metal

The graphical demo is supported on macOS. Its level parser uses Ludus-owned
binary32 decimal conversion, so floating-point `std::from_chars` availability
is no longer a requirement. Prepare the native SDK/dependencies with `init.sh`
and bootstrap shader tools as above, then configure the engine workspace:

```bash
out/host-tools/venv/bin/cmake --preset macos-clang-development -DLUDUS_BUILD_WORLD_DEMO=ON -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"
out/host-tools/venv/bin/cmake --build --preset macos-clang-development --target ludus_world_demo
out/build/macos-clang-development/apps/world_demo/ludus_world_demo
```

For Debug, substitute `macos-clang-debug` in both commands and the executable
path. In VS Code, configure that engine preset with `LUDUS_BUILD_WORLD_DEMO=ON`
and the prepared Slang compiler path, then select `ludus_world_demo` as the
launch target. Tests with `world` in their names are separate executables.
`--headless` runs the simulation without a window; `--frames 3` renders three
frames through Cocoa/Metal and exits. No installed SDK consumer project is
needed for this engine application.

### Standalone Linux package

See [Linux Release World demo crash reporting](../development/diagnostics.md#linux-release-world-demo-crash-reporting)
for the installed-SDK consumer, plain and capture packages, opt-in controls
and private symbol handoff.

### Standalone macOS package

The installed-SDK consumer in `tests/sdk_consumer/world_macos` packages this
player and its renderer dependencies. It needs the checkout for the sample
sources and an installed Development SDK with fatal packet and breadcrumb
support for capture. It builds without Qt or the Editor. From a prepared
checkout on Apple silicon, use a fresh build and install directory per variant.
Set `sdk` to your installed prefix if it differs.

```bash
tools="$PWD/out/host-tools"
sdk="$PWD/out/install/macos-clang-development"
export PATH="$tools/venv/bin:$tools/bin:$PATH"
export CC="$tools/bin/clang" CXX="$tools/bin/clang++" OBJCXX="$tools/bin/clang++"
export MACOSX_DEPLOYMENT_TARGET=14.0
export CXXFLAGS="-stdlib=libc++ -nostdinc++ -isystem $tools/libcxx-include"
export OBJCXXFLAGS="$CXXFLAGS"
build_player() {
    variant=$1
    shift
    cmake -S tests/sdk_consumer/world_macos -B "out/$variant" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_OSX_SYSROOT="$tools/macos-sdk" \
        -DCMAKE_PREFIX_PATH="$sdk" -DLUDUS_WARNINGS_AS_ERRORS=ON \
        -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" "$@" &&
    cmake --build "out/$variant" --target ludus_world_demo &&
    cmake --install "out/$variant" --prefix "$PWD/out/$variant-package"
}
build_player control
build_player capture -DLUDUS_WORLD_CRASH_CAPTURE=ON \
    -DLUDUS_WORLD_BUILD_ID=local-2105-a -DLUDUS_WORLD_CRASH_QUALIFICATION=ON
python3 tests/sdk_consumer/world_macos/qualify.py out/capture-package out/control-package \
    local-2105-a out/private-world-report
```

The default control package has no reporting dependency. With capture enabled,
the player builds its own copy of the pinned Crashpad handler, installs the
notices and generates a sibling dSYM. Use a unique build ID for each distribution.
Reconfigure from the intended revision before building. The app records the
configure-time revision, dirty flag, SDK revision and build flavor.

**Keep qualification builds private.** Only these builds accept
`--qualify-world-crash` and require an absolute `LUDUS_WORLD_TEST_PROFILE` for
capture. Only the controlled crash launch gets the
[qualification tag and grouping](../development/diagnostics.md#separate-qualification-crashes-in-sentry).
The local test relocates both apps, runs Metal, crashes a child player
once, verifies local retention, then submits that same dump and bounded
diagnostics to a temporary loopback receiver. It rejects a configured remote
destination. Keep the new evidence directory restricted and follow the
[standalone symbol handoff](../development/diagnostics.md#standalone-world-demo-handoff).

For ordinary builds omit `LUDUS_WORLD_CRASH_QUALIFICATION`. An empty
`LUDUS_WORLD_SENTRY_DSN` keeps reports local. To enable submission, configure
the player's own approved public HTTPS DSN in the form
`https://PUBLIC_KEY@HOST/PROJECT_NUMBER`. Never embed an upload token.
Run the installed `ludus_world_demo.app/Contents/MacOS/ludus_world_demo`.
Launches default to local capture. Passing **`--send-crash-reports` as the
first argument** authorizes sending pending and new reports for that destination
on this launch. Omit it on the next launch to pause. An in-flight upload can
finish. Run one instance per profile. Reports contain selected process memory,
stacks, OS metadata and the [diagnostics manifest](../development/diagnostics.md#crash-diagnostics-manifest).
They live in `~/Library/Application Support/Ludus/WorldDemo/CrashReports/<destination-hash>/`.
Changing the destination selects a separate database. The Editor's preferences
and team destination never authorize the player.

### Windows Direct3D 12

Use an x64 Visual Studio 2022 developer shell with MSVC 14.44 and Windows SDK
10.0.26100.0. Prepare CMake, Ninja and the pinned Conan dependencies as in the
[Ninja runtime step](../../.github/workflows/windows-direct3d12.yml). Set
`LUDUS_WINDOWS_DEPENDENCIES` to the CMakeDeps output directory containing
Catch2, FreeType and HarfBuzz metadata for RelWithDebInfo. Configure and build
from the source checkout.

```powershell
python scripts/shader-probe bootstrap
cmake --preset windows-msvc-runtime
cmake --build --preset windows-msvc-runtime --target ludus_world_demo ludus_world_frame_renderer_tests
python scripts/pack apps/world_demo/levels out/world-levels.lupak
out/build/windows-msvc-runtime/apps/world_demo/ludus_world_demo.exe --level-pack out/world-levels.lupak first-room.world.json
```

`--level-pack <archive> <relative-entry>` loads the starting room from an
existing version-1 Ludus pack. Native Linux and macOS builds accept the same
pack. The named entry goes through the same World validation as `--level` and
the embedded room. The existing restart and exit actions still select the
embedded rooms. On Windows the player logs the selected Direct3D 12 adapter
and whether it is hardware or software.

For a bounded check, add `--frames 3 --follow-camera`. The
`ludus_world_packed_room_d3d12` test compares loose and packed replay hashes,
requires three presented frames and rejects a corrupt pack. The
`ludus_world_frame_renderer_pixels` test reads back the authored room's
raster output. CI sets `LUDUS_TEST_REQUIRE_WARP=1` for those checks. For a
physical GPU run, remove that environment variable and verify that the player
logs a hardware adapter. Exercise WASD, Space, pause, minimize and restore,
resize, and close on the same packed room.

## Edit levels and gameplay

Edit [first-room.world.json](../../apps/world_demo/levels/first-room.world.json) or
[second-room.world.json](../../apps/world_demo/levels/second-room.world.json), then build. CMake embeds these files;
there is no duplicated C++ level literal. `ReadLevel` owns the result, rejects
unknown/duplicate fields, and validates kinds, references and procedural visual
keys. IDs use lowercase ASCII letters, digits and hyphens, with at most 31 bytes.
The Worlds share the editor’s version-1 entity/component envelope and the
game-owned `ludus.world-demo.v1` schema. `ReadWorldLevel` uses the bounded Ludus
JSON parser during loading; it owns the resulting typed Level and releases all
parser storage before returning. Input is limited to 64 KiB, 49 authoring
entities, bounded nesting/strings and no duplicate or unknown fields.

`ReadWorldLevel` also reads version-2 World records, which carry a document UUID
and one UUID per entity, keep each `id` as `label`, and name enemy targets by UUID.
It resolves targets back to labels, so gameplay and the replay hash do not change.
The committed rooms stay version 1. [identity-migration.json](../../apps/world_demo/levels/identity-migration.json)
holds their committed UUIDs, and `ludus-cook identity apply` produces the version-2
form without minting; see [UUID authoring records](../architecture/object-handles-uuid.md#stage-3-uuid-authoring-records).

Use the [World workflow](../development/editor-workspace.md#s4-scene-authoring)
for transforms, player/enemy/exit fields, collision boxes, camera/bounds and seed.
The same saved World feeds both trusted preview and the sample player.

### Actor sprites

The player and guards play a six-frame walk from
[actor.png](../../apps/world_demo/sprites/actor.png). They face the way they last
moved and stand on the first frame when they stop. The art was drawn for Ludus and
is covered by the repository's MIT licence. The two actors share its grey-scale
frames and differ by tint.

![The first room in the Editor's World viewport and in Play, with the same walk sprites at the same pixels](images/world-demo-sprites.png)

The capture above holds both actors on one frame each, so the images can be
compared. The lower row enlarges the player and the guard four times.

To use your own art, draw a PNG grid and describe it in a recipe beside it:

```json
{
  "schema": "ludus.sprite-sheet.v1",
  "sheet": "actors.png",
  "columns": 3,
  "rows": 2,
  "frames": 6,
  "pivot": [16, 16],
  "filter": "nearest",
  "gutter": 1,
  "trim": true,
  "max_page_extent": 2048,
  "clips": [
    { "name": "player", "first": 0, "count": 6, "frame_milliseconds": 100, "loop": true },
    { "name": "guard", "first": 0, "count": 6, "frame_milliseconds": 140, "loop": true }
  ]
}
```

Cook it into the World's folder. The command prints the page count, the occupancy
including gutters and the file size.

```bash
out/build/linux-clang-development/modules/content/scene_cook/ludus-cook sprites my-worlds actors.sprites.json actors.luspr
```

Then add **Sprite atlas** to the World's Level settings and name the file. The path
is relative to the World and cannot leave its folder. The atlas needs a `player`
and a `guard` clip. **Sprite pose** on an actor holds one frame, mirrored or not,
in place of its clip.

A missing atlas, a page over the size limit or a frame outside the atlas stops the
load. The Editor shows the reason in the World viewport and keeps the last image.
The player prints it and exits with status 1. A session keeps the atlas it started
with: use one atlas for all the rooms of a level pack.

Clips advance on the presentation clock, after the ticks of a frame. They stop
while the game is paused or its window is hidden. Gameplay cannot read them, so
the replay hash is the same whichever frame shows. The
[sprite contract](../architecture/renderer-systems.md#atlas-backed-sprites) covers
filtering, layers and trimming. After changing the built-in art, regenerate its
atlases with the `ludus_generate_world_demo_sprites` target.

### Scatter placements

Each room may author a room-scoped scatter of static placements, the first
consumer of the [addressed randomness](../architecture/randomness.md#milestone-1-procedural-placement)
outside the renderer and slice P0 of the
[procedural content generation architecture](../architecture/procedural-content-generation.md#p0-room-scoped-scatter).
The recipe is ordinary World content, so the Editor inspects it with the same
schema-driven fields as every other component:

| Component | Entity count | Properties |
| --- | --- | --- |
| `scatter` | one per world | `units_per_metre` (1 to 1000 lattice units per metre), the region `min_x`/`min_y`/`max_x`/`max_y` in metres inside the level bounds, and `keep_out_margin` in metres |
| `scatter_layer` | one to four | `layer` (stable ID 0 to 255, unique in the room), `cell_size` and `candidates` per cell (1 to 64) in lattice units, `min_scale`/`max_scale` in thousandths, and an optional `harvestable` boolean (default false; at most one layer per room) |
| `scatter_variant` | one to four per layer, in document order | `layer` it joins, `exclusion_radius` in lattice units (at most the cell size), drawn `half_x`/`half_y` in metres at scale 1000, and `red`/`green`/`blue` |

The kernel works on an integer lattice; `units_per_metre` converts authored
metres (rounded to the nearest unit) and converts generated positions back for
drawing. Keep-outs are not authored separately: every player and enemy spawn
point, every exit and every collision box, each expanded by `keep_out_margin`,
excludes candidates from all layers. Layer IDs are persistent: a retired ID is
never reused, because it is part of every placement identity together with the
room ordinal, cell and candidate index.

The room ordinal comes from the checked-in catalog in
[room_catalog.h](../../apps/world_demo/internal/room_catalog.h), which maps each
level's document UUID (the committed values in `identity-migration.json`) and,
for version-1 records without a UUID, its settings `id` to a nonzero `uint16`
that is never reused. The random domains (placement, variant, transform, regrow
and cosmetic) are the checked-in manifest in
[random_domains.h](../../apps/world_demo/internal/random_domains.h); both tables
assert their uniqueness at compile time. The session owns an explicit
`WorldSeed` with a fixed default and records the value each world was prepared
with (`GetWorldSeed`); the level's authored `seed` stays content data and does
not influence placements, so two rooms never repeat each other's scatter.

Placements are generated once, when a room's candidate world is prepared, and
stored as compact records (`GetPlacements`), never as entities. Preparation
performs the only allocations: one scratch buffer for every candidate of every
layer and the room's placement storage. The tick and extraction paths allocate
nothing. Extraction draws every placement behind the entities, scaled and
rotated from the generated transform, and samples only the cosmetic domain at
event zero for a per-placement tint. Placements, the scatter recipe, the room
ordinal and the world seed enter the replay hash; cosmetic tints enter nothing,
so rendering, frame pacing, interpolation and extra extractions never change it.

Loading rejects an unusable recipe with nothing published: a repeated layer ID or
name, a variant naming no layer, an empty region or one outside the level
bounds, an exclusion radius above its cell size, an inverted scale range, more
than 4096 candidates (`MAX_ROOM_SCATTER_CANDIDATES`) or more than 128 accepted
placements (`MAX_ROOM_PLACEMENTS`), or marks more than one layer `harvestable`.
A level with a scatter whose room is not in the catalog fails preparation with
`InvalidConfiguration`; the active world is preserved. Levels without a `scatter`
component need no catalog entry and draw nothing extra. The legacy v1 writer has
no scatter representation, so `WriteLevel` omits it.

#### Saved accepted placements

A World may also save the room's
[staged generation](../architecture/procedural-content-generation.md#p1-staged-scatter-generation)
state in an optional root member beside `entities`. The Editor's
[Scatter tab](../development/editor-workspace.md#repair-a-stale-scatter-candidate)
writes it when you override or publish; it is not authored by hand:

```json
"scatter_generation": {
  "version": 1,
  "overrides": [
    {"layer": 1, "candidate": 0, "cell_x": -4, "cell_y": -2, "x": -905, "y": -431,
     "variant": 1, "rotation": 20480, "scale": 1100}
  ],
  "accepted": {
    "input": "<64 hexadecimal digits>",
    "digest": "<64 hexadecimal digits>",
    "placements": [ ... ]
  }
}
```

Each placement names its layer ID, candidate index and cell, its lattice
position, variant index, rotation in 1/65536 turns and scale in thousandths; the
room is the World's catalog ordinal. Overrides are listed in layer, then cell
and candidate order, at most 64 (`MAX_ROOM_SCATTER_OVERRIDES`). When `accepted`
is present, preparation places exactly its placements, at most 128, and never
generates the room, whatever the session seed. Each placement must still fit the
room's recipe: a recipe layer in recipe order, a candidate and cell of that layer
with its position inside the cell and region, and a variant and scale in range.
Otherwise preparation fails with `InvalidConfiguration` and the active world is
preserved. The digests identify the input and layers the placements were
accepted from; the game does not read them, and the Editor uses them to report
placements that no longer regenerate. Without `accepted`, the room is generated
from its recipe and the overrides only affect the Editor.

#### Harvesting and regrowth

A `scatter_layer` marked `harvestable` lets the player harvest its placements.
When the player overlaps one during a tick, the world records a tombstone keyed
by the placement's packed scatter scope (its persistent identity) in the `Commit`
phase. A tombstone is a world mutation, not a random draw. Because regeneration
reapplies the session's tombstones when a room is prepared, a harvested placement
stays harvested across leaving and re-entering the room within a session.

A harvested placement regrows a new variant after `REGROW_DELAY_TICKS`.
To author weighted regrowth, set `regrow_weight` on one or more
`scatter_variant` components in the harvestable layer of a World JSON file.
A missing weight contributes 1. A weight of 0 excludes the variant from
regrowth. Set at least one weight above 0 and keep their sum at or below
`UINT32_MAX`. Initial scatter continues to give every variant equal probability.

The uniform policy draws at `(scatter.regrow domain, placement scope, ordinal, 0)`.
Weighted policy v1 draws one unbiased ticket at dimension 1 with the checked
sum as the bound, then selects a cumulative interval in document order.
Rejection attempts stay within that address. The placement's ordinal starts
at 1 and advances exactly once when `Commit` publishes a successful regrow.
Rebuilding, faulting a tick or exhausting the draw's retry budget preserves the
ordinal. An ordinal at `UINT32_MAX` leaves the placement harvested and records
an exhaustion through `GetRegrowExhaustions`.

The replay hash includes the weighted recipe identity, regrow ordinals and
current placement state. Harvest and regrow storage is allocated during room
preparation, so tick, commit and extraction allocate nothing.

#### Session checkpoints

`Session::TrySaveCheckpoint` saves the session's random state into a caller
buffer of at most `MAX_SESSION_CHECKPOINT_BYTES`. It first records the active
room's placements into the tombstone store, as leaving the room would, then
writes this little-endian layout:

| Part | Fields |
| --- | --- |
| Envelope | Four ASCII bytes `LWDS`, schema version `uint32`, total byte length `uint32`. The writer uses v3 when any override is weighted and v2 otherwise. |
| Random checkpoint | One [LRCP v1 record](../architecture/randomness.md#replay-persistence-networking-and-entropy) with the root seed, version-specific content identity, zero streams and zero identity allocators. Each event stores the regrow domain, placement scope and nonzero regrow ordinal. |
| Tombstone overrides | A `uint32` count equal to the event count, followed by the overrides in event order. Bytes 0–7 hold the matching scope, byte 8 the legacy variant index and byte 9 the regrow state. In v3, bytes 10–17 contain the ordered regrow recipe identity and bytes 18–49 contain the stable variant ID. |

The length is 76 bytes plus 26 per tombstone in v1 and v2, or 76 plus 66 per
tombstone in v3. The caller may pass a larger buffer. The reader consumes the
declared record. Every version admits up to `MAX_SESSION_TOMBSTONES`.
The content identity includes the source schema version, random domain
manifest, room ordinals, scatter layout and regrow address. In v3 it also
includes the weighted policy, selector and dimension versions.

| Version | Meaning of byte 9 on read |
| --- | --- |
| 1 | Field ID 3, harvested flag. Zero means available. One means harvested with an omitted delay of **zero** ticks, so the first committed tick can regrow it. Other values fail. |
| 2 and 3 | Field ID 4, regrow clock. Values 0–60 mean harvested with that many simulation ticks remaining in the room. Tag 254 means harvested with the v2 default of **60** ticks. Tag 255 means available. Values 61–253 fail. |

The writer uses tag 254 for a full delay. Leaving a room freezes the
remaining duration. Returning to it or reloading its checkpoint resumes that
duration on the new room clock. For instance, a placement saved with 12 ticks
left regrows on tick 12, using its saved ordinal and variant sequence.
Migrating a v1 harvested flag writes explicit zero in v2. The two versions'
default delays produce different gameplay, even when the flag was the last
byte of the old record.

Field IDs identify meanings in the positional schema and diagnostics. The
version selects the layout on disk. Scope and variant retain IDs 1 and 2.
The checked-in layouts under `apps/world_demo/checkpoints/` reserve retired ID 3.
V3 adds the ordered recipe identity (field 5) and the stable variant ID (field 6).
For a weighted record, the legacy index is zero. The stable ID is the
zero-padded legacy label, or a zero byte followed by the variant entity's 16
canonical UUID bytes and padding. For a uniform record in a mixed v3 checkpoint,
the new fields are zero. Model configuration validates the layout history.

`Session::TryRestoreCheckpoint` validates framing, RNG contracts, owner
identity, unique counters and all overrides before replacing the seed and
tombstones or discarding the active world and pending load. A failed read
preserves the session and input bytes. The optional
`SessionCheckpointDiagnostic` reports the known source version, destination
version and failing override field ID. Correct the indicated field in the
source version or recover a valid backup. Outstanding commands retire as on
[activation](#addressed-commands-and-session-flow). Consume pending retired
outcomes before retrying a restore that failed for outcome capacity.
`Prepare` checks each matching variant against its regenerated layer.
Weighted overrides require the saved placement scope, selected variant ID and
ordered recipe to match. Changing the order, weights or variant IDs rejects
that room load and preserves the active room. Retry with the original recipe
to continue the saved sequence.

Entity, combat and pacing state are not part of the checkpoint.
`apps/world_demo/tests/harvest_tests.cpp` checks the reload replay, every
rejection and the short-buffer case. The source and installed-SDK checkpoint
replay loads the frozen `harvested-v1.bin` from the v1 writer, compares
independently specified v2 bytes, runs the room through regrowth, and checks
generated old records with their seed on failure.

`Level` is also directly constructible in code. `Prepare` and `BuildNext` use the
same world semantics for compiled definitions and decoded JSON. `WriteLevel`
produces the legacy v1 interchange JSON into fallible owned storage, preserving the output on
failure. Entity records sort by authored ID. The codec has no filesystem writes;
an editor must provide atomic source-file replacement through its own platform
boundary.

[world.h](../../apps/world_demo/internal/world.h) defines the game-owned component roster and observable
state. [world.cpp](../../apps/world_demo/world.cpp) has the explicit BeginTick, Intent, Motion, PlayerPose, Gameplay,
Commit and publication sequence. Add a component pool's initialization, recipe
insertion and destruction removal together. Gameplay uses player/enemy/exit
capabilities rather than branching on recipe kinds after construction.

`RunTick` advances exactly 1/60 second (`TICKS_PER_SECOND`). The application
reads one FoundationTime timestamp per callback and calls the
[GameplayWorld driver's](../modules/gameplay/world.md#fixed-tick-driving)
`Advance` with a callback that runs the active World. The driver owns the [FrameClock](../wiki/guides/time.md#keep-frame-stalls-visible):
it accepts at most 250 ms per frame (`MAXIMUM_FRAME_DELTA`) and runs at most four
ticks (`MAXIMUM_CATCH_UP_TICKS`). Debt is an integer phase: each frame adds
accepted nanoseconds times the tick rate and a tick consumes `PHASE_UNITS_PER_TICK`
(10^9), so one second at 60 Hz is exactly 60 ticks however it is split into frames.
Whole ticks beyond the budget are counted by `GetDiscardedTicks()`, separately from
`GetClampedTime()`; the sub-tick remainder (`GetTickPhase()`) carries and sets the
interpolation alpha in [0, 1). The FrameClock is the only clamp. `Configure`
accepts a `TickPolicy` (rate, clamp, budget) and returns `InvalidConfiguration`,
keeping the previous policy, for a zero rate or budget or a phase that could
overflow `uint64`. A different rate changes real-time speed, not `RunTick`'s
step, so record the policy with replays. A failed tick, including tick-number
exhaustion, publishes no tick and faults the driver. Input edges survive zero-tick frames and apply once
during catch-up. Cancellation takes priority over presses; the bridge waits for
neutral controls before rearming.

Pause/resume, focus changes, queued browser input resets (hide or blur), hidden
frames, faults and activation reset debt and the frame baseline, so the next Playing frame is a
zero-elapsed baseline and never catches up excluded time. Focus changes preserve
pause/fault mode. Diagnostics separate accepted time, time clamped by the frame
cap, excluded lifecycle time and clock regressions; for a monotonic sequence the
three totals equal the observed span. A regressed sample adds no time and cannot
become a baseline below the highest observed reading. A simulation fault retains
the previous render frame until restart and never publishes that tick's presentation.

## Ownership and limits

The reference world reserves 48 entities, 32 commands/outcomes, 64 optional
presentation records, 16 outstanding completion tickets and 193 render records
(`MAX_RENDER_DRAWS`: the room floor, 48 entities, 16 collision boxes and 128 placements).
Content permits 32 initial entities, 16 static boxes and 128 scatter placements.
These limits leave room for every active entity, static geometry and placement
in the render frame. Queue overflow
and commit preflight return explicit errors; optional presentation overflow counts
drops. Runtime spawning currently accepts guards targeting the existing player.

Queued destruction immediately excludes the entity from systems. The registry
and components remain alive until commit. Spawns publish complete bundles after
preflight; they appear in that tick's render frame and first simulate on the next
tick. Preflight conservatively ignores slots freed by that same batch. Spawn
outcomes remain available until the following BeginTick boundary. Combat uses
creation order for ties, and trigger contacts distinguish enter, stay and exit.
The first entering exit in stable order determines the next level. That required
outcome publishes only after the tick succeeds; a fault discards the pending
transition together with its presentation records.

A session parses an owned candidate and requests a private revision of the
`world/level` definition from the [resource manager](../architecture/resource-management.md).
Each interactive `PollLoad` services up to two records before observing readiness,
even during loading or pause. Once it holds an exact-version lease, the session
prepares the world from that definition, builds one recipe per subsequent poll
and binds forward references. At the frame boundary, after checking command
capacity and harvest state, it commits the revision and moves the world into
place before any fixed ticks. The previous room stays available until that
commit. Failure, cancellation and supersession release only the candidate.
Later frames retire unused definitions. Shutdown releases the leases, cancels
outstanding requests and drains the manager.

The two visual keys select clips of the session's sprite atlas, which stays on the GPU
for the whole session.
The old render frame is an owned value; the Renderer and its one quad mesh survive
level changes. Browser loading returns between construction steps.

`BeginRequest` returns an owned ticket and reserves completion capacity before
admission. `SubmitCompletion` is an owner-thread mailbox API; a worker would need
its own synchronized transport. It rejects foreign worlds or mismatched tickets,
and BeginTick sorts one bounded result batch by request ID. Superseded and destroyed
entities reject delayed results. Reservations persist until their matching result
or cancellation acknowledgement is consumed. This sample provides no worker pool.

### Player melee pose

After Motion, the active player's hand extends and retracts once per second.
The room prepares a looping two-sample [clip and skeleton](../architecture/skeletal-animation.md)
and both pose buffers at load time. Each fixed tick advances playback by 1/60
second and evaluates the weapon tip, a rigid child of the hand. Gameplay uses
the tip's distance from the component origin as the attack radius. A guard must
be strictly inside that radius, which varies from 2 to 2.25 metres, measured
from the player's position after collision. The attack cooldown is unchanged.

`GetPlayerPose()` exposes the last committed tip, tick and playback cursor.
Tick zero means the player has yet to produce a pose. Presentation never advances
this clip or draws the weapon. A paused step advances it once. If evaluation
fails, the tick faults before Gameplay and the trace records the Animation
status in `PoseResult`. Even a later Commit failure preserves the last published
pose. The replay hash includes the tip, tick, playback time and cycle.

### Room water

Each room owns one bounded [shallow-water field](../architecture/fluid-field.md)
over its level bounds, with a flat bed 0.5 m deep. Cells whose centres lie
inside an authored collision box are solid. The field has two cells per world
unit along each axis, clamped to 4–64 cells, so the first room has 48 × 28
cells (about 150 KB). `GameWorld::Prepare` allocates it. Ticks, forcing and
sampling reuse that storage. The water is not drawn yet.

Water advances inside `GameWorld::RunTick`, in the
[Motion phase](../architecture/frame-update.md#simulation-phase-contract):

1. Bodies move and collide.
2. Each active body with motion drags a wake brush along its displacement
   from the tick's previous to its current transform, in Motion pool order.
   A stroke that would leave the basin or cross a solid cell applies no
   forcing and counts as rejected. Frame time, interpolation and presentation
   never force the water.
3. The field advances by the fixed tick duration, `1 / TICKS_PER_SECOND`
   seconds. Zero-tick, paused and hidden frames run no tick, so the water does
   not move. A paused Step advances exactly one tick.
4. Gameplay samples the advanced water under the player. `GetPlayerWater`
   publishes that read only when the tick commits.

Calm water settles. Once every face speed is at most 1 mm/s and every elevation
at most 0.5 mm for half a second with no new wake, the field zeroes its
velocity and foam and stops running solver substeps. A wake takes about 15
seconds to die down that far. A settled tick still advances its full duration,
with zero substeps in the trace, and the next moving body wakes the water. Any
moving body, including an enemy chasing the player, keeps it awake. Set
`SettleSpeed` or `SettleHeight` to zero to keep it always awake. See
[settling](../architecture/fluid-field.md#settling).

`WaterPolicy` records the resolution, depth, damping, settling thresholds, wake
brush and per-tick work bound. Treat it as replay metadata. Each `Field::TryAdvance` call
completes at most 8 solver substeps, and a tick may make 4 calls. When a call
returns `WorkLimit`, the next call requests only the duration still
unadvanced. Completed substeps are never replayed. With one substep per call,
the resumed field matches an uninterrupted advance bit for bit.

If the work bound runs out, the tick is incomplete. `RunTick` returns
`CapacityExceeded` from Motion. It does not increment the tick number or
publish the player read, presentation records or command outcomes. The world
enters `Faulted`, and the tick driver stops ticking. The trace keeps the
partial water progress: calls, substeps, advanced and remaining seconds. As the
[fault policy](../architecture/frame-update.md#simulation-phase-contract)
requires, there is no hidden rollback. The field keeps its partial state for
diagnosis, and the faulted world never advances it again. Restart from the
level definition. At the default 0.5 m depth, a 60 Hz tick takes one substep.

The replay hash covers every cell's elevation, foam and displacement and the
published player read. Water is room-local transient state. Leaving a room,
loading a session checkpoint or restarting resets it to rest.

The `[water]` cases in `ludus_world_demo_tests` cover the following:

- equal water and replay hashes at every completed tick for 60 Hz, 144 Hz and
  uneven frame cadences;
- no change on short, paused or hidden frames;
- a resumed `WorkLimit` that reproduces the uninterrupted field;
- an exhausted work bound that faults in Motion without publishing;
- undisturbed water that settles, runs no substeps and wakes with the next step.

### Addressed commands and session flow

These are the [Gameplay G1](../architecture/gameplay-foundations.md#debugging-performance-and-acceptance)
contracts: typed addressed commands, cancellation scopes and a small session
state machine. They are game-owned code in this application, not engine API.

`PostDamage` admits a typed `DamageCommand` addressed to an active entity at an
idle boundary and returns a token. The next BeginTick captures every admitted
command. Gameplay delivers the batch after player and enemy combat and before
exit triggers, in admission tick, producer and sequence order. A command admitted
during delivery waits for the next tick, so delivery never drains recursively.
Each token receives exactly one `CommandOutcome`: `Applied`, `StaleTarget`,
`MissingCapability`, `Cancelled` or `Superseded`. Outcomes publish only when their
tick commits, accumulate across catch-up ticks until `ConsumeCommandOutcomes`, and
a faulted tick publishes none. Admission reserves the eventual outcome: pending,
captured and unconsumed outcomes share `MAX_ADDRESSED_COMMANDS` (16), and a full
world rejects admission with `CapacityExceeded`. A paused world holds its
commands until a tick runs. `GetReplayHash` returns zero while commands await a tick.

`OpenCommandScope` returns a generation-checked cancellation token, optionally
owned by an entity (at most `MAX_COMMAND_SCOPES`, 8, open). A command carries its
scope from admission, and delivery revalidates it. Cancelling or closing the scope,
or queuing its owner's destruction, resolves the command as `Cancelled`, even
after its batch was captured. Closing retires the generation, so an old token never
aliases a reused slot. `Session::Activate` retires the replaced world's commands:
unconsumed outcomes move to `GetRetiredCommandOutcomes`, and every unresolved
command is `Superseded`. Activation waits instead of dropping outcomes when that
list is full.

The game runs `PollLoad` once per frame before `ProcessFlowBoundary`.
A second boundary handles typed input requests before simulation without
servicing resources twice.
The states are Boot, Frontend, Preparing, Faulted, Shutdown and the Session
superstate's Playing, Paused and Result. A boundary captures the admitted requests
and observes a ready or failed candidate, an authoritative fault and a reached
level outcome. It applies at most one transition: Quit first, then Fault, a
candidate result, Leave, Load, Complete/Continue, Pause/Resume and ServicesReady,
with ties going to the earlier request. Every request receives one
`FlowRequestResult`: `Applied`, `Rejected` (no transition from this state),
`Superseded` or `PreflightFailed`. Requests made during a boundary wait for the
next one. A Load preflight parses its source and reserves the next load's
cancellation scope before any exit action runs, so an unknown room leaves the
state unchanged. Preparing owns its load: leaving it for any reason other than
activation or candidate failure cancels the load exactly once
(`GetCancelledLoads`). A failed candidate returns to the retained Playing,
Paused, Result or Faulted state, and to Frontend for an initial load. A retained
session is held while its replacement prepares. Each state's `FlowPolicy`
(simulation, input route, step) drives the tick driver. P, N and R become Pause or
Resume, `StepFlow` and Load requests; Quit has a reserved request slot. Tools
and the headless runner keep the direct `RequestLoad`, `PollLoad` and `Activate`
calls and leave the flow in Boot. Observers poll `GetLastChange`; scoped
`FlowChanged` subscriptions and gameplay-produced commands are later work.

Ludus profiling scopes measure ticks, Intent, Motion, Gameplay, Commit and render
extraction. A 64-record tick trace ring stores consumed input, phase/status and
queue counts.
Records carry tick numbers; the physical ring is not a chronological span after
wrapping. Const pool access exposes health, transforms and AI action phases to a
debugger. Same-build replay tests feed recorded tick inputs through `RunTick` and
compare canonical hashes that include content and gameplay state while excluding
world IDs, addresses, pool order and rendering history. Hashes include runtime
colliders and outstanding request reservations. `GetReplayHash` returns zero
outside an idle boundary or while commands/completions await the next tick.
A replay file format and
cross-platform floating-point determinism are future work.

## Gameplay audio

On Linux and macOS, use the [Audio Content sample](../architecture/audio-authoring.md)
to supply an authored impact sound. The default player opens no audio device.

```bash
python3 examples/audio-content/generate_fixtures.py out/world-audio
out/build/linux-clang-development/apps/world_demo/ludus_world_demo --gameplay-audio out/world-audio
```

Let the guard approach and hit the player, or press **Space** within melee reach.
Each committed damage event requests `sound/impact` from the directory's
`catalog.json`. The sample routes it to the `sfx` bus and `impacts` group.
If the device or cue is unavailable, play continues silently. Run the
[room pilot](#optional-room-audio-pilot) separately to hear its labels in isolation.

The player delivers all completed ticks before acquiring an image, including on
a skipped frame. The cue's cooldown uses the originating 60 Hz tick. A second
hit can therefore be intentionally suppressed by the authored policy. Rejected
requests are counted and dropped without retry. Point sounds use the copied hit
position, with the listener at the room origin facing north. One-shots can
finish after the target dies. If the definition loops, one loop per target stays
at the hit position until removal, pause or level replacement. **N** while
paused consumes hits silently. Resuming allows new hits without replaying old ones.

## Optional room audio pilot

The Linux and macOS players can speak a nearby landmark on request. Ordinary
play opens no audio device. For the [#1473 trial](https://github.com/The-Ludus-Project/Ludus/issues/1473),
use the Linux Development player built above and a working native output device.
The guard-free room, starting marks and ten sounds travel together. The player
opens the same pack for the World and every clip.

```bash
build=out/build/linux-clang-development
cmake --build "$build" --target ludus_world_demo ludus_world_room_cue_tests
ctest --test-dir "$build" -R '^ludus_world_room_cue_tests$' --output-on-failure
mkdir -p out/pilot
cp "$build/apps/world_demo/ludus_world_demo" out/pilot/
python3 apps/world_demo/package_room_cues.py out/pilot/rooms.lupak
mv out/pilot out/relocated-pilot
cd out/relocated-pilot
./ludus_world_demo --level-pack rooms.lupak room.world.json --room-cues scan
./ludus_world_demo --level-pack rooms.lupak room.world.json --room-cues list
```

Before entering, give the player the selected mode and controls in their preferred
format. The console also prints them on startup. **Scan** uses the arrow keys
for north, east, south and west. **List** uses **L**. **X** stops, **C** repeats
the request from the current position, and **R** restarts at the packed mark.
**WASD** always controls movement. Use `--room-cues both` for the interruption
exercise only. Hold no keys to stay quiet. If sound fails, the console names
the device or pack repair and the room stays playable.

### What the cue reports

After simulation, the request samples the last completed tick. The green exit
(`exit-a`, centre 5, 0) and the small collision box (`post`, centre 4, 3) qualify
within **10 metres inclusive**, excluding a coincident centre. The larger absolute
axis gives the bearing, with exact diagonals going east or west. North is +Y.
Touching any other collision box, even at a corner, blocks the sight line to
the centre. The list speaks the exit first and then the post when eligible.
Scan gives just the nearest eligible object in one sector. The exit wins ties.
The result stays a snapshot until the next request. Leaving the room, restarting
or losing focus clears playback, the list and repeat memory. The exit leads to
the normal second room, where there is no post.

| Pack entry | Player position (m) | Expected result at rest |
| --- | --- | --- |
| `room.world.json` | −5, 0 | Both east, post nearer, exit exactly at range |
| `far.world.json` | −6, 0 | Neither within range |
| `split.world.json` | 2, 0 | Exit east, post north |
| `tie.world.json` | −3, −1 | Both east at equal distance, scan selects exit |
| `corner.world.json` | 0, 5.5 | North empty, east blocked, exit south |

Use a different entry in the same launch command to reset to a mark.
The fixture uses fixed English WAVs generated with eSpeak NG 1.52.0
(`espeak-ng -v en-us -s 155 -w exit-east.wav "exit, east."` and the other
object/bearing pairs). The short tones are windowed sine waves. Playback
requires no speech service. The pack test removes the loose staging tree,
checks the offline Ludus mixer and rejects a pack missing a label.

- Add `--empty-tone` to hear a 90 ms tone for a deliberately empty or blocked
  request. Neither case names an object. An empty request during speech leaves
  speech alone and suppresses the tone.
- Leave the companion off for audio only. Use `--cue-companion static` for
  white signs with bearing arrows, `active` to mark the current row in yellow
  with a bar, or `visual` for the static signs alone. Console text gives the
  same World, tick, object ID and bearing. In active mode pair the mixer and
  marker changes by those identifiers and the audio frame. These are owner
  observations of the mixed voice and requested overlay. Speaker onset and
  physical display onset are unavailable. A stopped voice may finish its
  brief device fade. The next item waits for the previous voice to retire.
- For matched incidental-sound runs, the first label is scheduled 600 ms
  after the request on the mixer clock. Omit `--cue-sound` for quiet. Use
  `long` or `short` with that flag to end a 150 ms chime 350 or 50 ms before
  speech, or `overlap` to start it with the label. Keep gain and route fixed.

### Check the Linux package before a session

Run the automated check separately from any player session. From a checkout
of the revision to test, dispatch the focused Linux job with
`gh workflow run project-sdk.yml --ref develop -f room_cues=true`.
The job runs the offline tests, moves the player and pack together outside
the checkout, then sends synthetic keys to a private Sway display. Only
the test player's output reaches the private PulseAudio monitor. The check
uses no microphone and keeps no audio file after it exits.

The right arrow at the initial mark must produce **post east**. **L** at
the split mark must produce **exit east**, then **post north**. The check
pairs each active marker with its mixed voice by World, tick, object and
bearing, verifies ordered start and end frames, and matches the recorded
output to the expected WAVs in order. It compares 10 ms amplitude envelopes
at 2 ms offsets to accommodate resampling and startup delay. Each phrase
must have a cosine similarity of at least 0.93 and beat every other label
near the same onset. The offline test separately checks exact mixer samples.

Before inviting a player, repeat those two requests on the actual Linux
setup with their chosen output. Listen for the words in order, stop a
list with **X**, move and repeat with **C**. Restart with **R** and check
that **C** stays quiet. If a label is missing or unclear, check the output
route and rebuild the pack before proceeding. The automated run cannot
establish physical audibility, intelligibility or display timing.

### Participant briefing and observation sheet

Run the comparison only with blind or low-vision players who choose to take
part, after verifying audible output from the relocated Linux package.
Offer this explanation in the player's preferred format before starting.

> Try finding the exit twice, once with each control. Pick something else
> you would enjoy trying, such as retracing your path. You can ask for help,
> pause or stop at any time. You needn't talk while moving. I'll take notes
> on your setup, choices, turns, retries, time, what helped and what got in
> your way. We'll share group findings on the project issue. You can take
> part with notes alone. Screen, voice and input recordings are each optional.
> We will agree on the purpose, audience and retention of each before starting
> it and ask again before changing how we use it.

Rehearse notes only and separately agreed capture with a volunteer before
recruitment. Ask what would be collected and shared if they declined recording.
Revise unclear wording. No capture is required. Leave traces and recording
tools off and do not save console output for notes-only runs. Keep individual
sheets private. Use one anonymous sheet per route.

For the rehearsal, try these two choices with the same exit task and one
untimed recovery. Ask the reader to explain each choice back before the run.

1. **Notes only.** Decline every recording. Use the sheet to reconstruct
   the first turn, any help, the outcome and the recovery. Confirm that
   only group findings would appear on the issue.
2. **Separate permissions.** Rehearse agreeing to one use, such as a screen
   recording for a private review, while declining voice and input capture.
   Note the agreed audience and deletion date. Propose a different use, such
   as sharing the clip publicly. Check that declining it leaves the original
   limits in place and the route available. A rehearsal needs no actual clip.

| Field | Note |
| --- | --- |
| Run | Anonymous ID, order, mark, mode, display, sound condition, consent choices |
| Context | Preferred and actual setup, missing options, familiarity, chosen goal |
| Expectations | What will Scan report here? What does an empty answer mean? What next? |
| During route | Request and first turn times, intended object, contacts, corrections, repeats, shortcuts, unintended or dropped input, help |
| Outcome | Exit reached, post discovered independently, recovery strategy and prompts, sight-only facts, chosen goal, route time |
| Immediate debrief | At one noted turn, what did you hear, why move that way, what helped or interrupted you? Pace, effort, willingness to reuse, debrief time |

Alternate scan/list order on matched routes. At the close and split marks
compare standing with crossing on foot. Ask for the object and bearing after
each run and check against the request tick. Vary quiet, both gaps and overlap.
At the corner alternate silence and tone, then ask the player to find the exit.
Note confusion with failed activation and unnecessary retries. Interrupt the
list, move, scan again, then restart or cross the exit during speech and try
repeat. Check for a stale voice or marker. Only with players who choose the
companion, alternate static and active lists and compare visual alone with
static plus speech. Note missed turns and return to the right item.

After timing, offer an untimed reset for a player-chosen recovery. Mark each
step independent, helped or described. Ask the player to correct the notes
and suggest a change in any preferred format, including after an unaided run.
Read it back, agree on success and retest one feasible suggestion at the same
mark. Offer follow-up only by agreement. Report aggregates and conflicting
experiences on the issue. Decide from the player's goal, agency and friction
alongside time. Distance, advance warnings, extra detail, concurrent cues,
tutorials and transition sounds remain conditional on the observations in
[#1473](https://github.com/The-Ludus-Project/Ludus/issues/1473). No participant
outcomes or default change are established by the automated test.

### Spawn dust fixture

A completed runtime Spawn event carries the anchor for one dust puff. The
application consumes the outbox before acquiring the next image. An event's room,
completed tick and sequence address its random samples under the session seed.
The application samples motion at the latest completed tick, including when a
presentation repeats a tick or catches up across several. World activation
retires the previous pool. Particle state belongs to the application, and replay
hashes cover authoritative World state.

The puff lasts 25 ticks (about 0.42 s at 60 Hz). Its six clumps start in a
shallow band under the spawn anchor. Their centres are 0.10–0.33 world units
to either side and 0.38–0.54 units below. They spread sideways and rise as
they grow and fade, travelling 0.32–0.72 units out and 0.28–0.50 units up over
the nominal lifetime. The last sample is at age 24, and age 25 returns no
draws. [KinemaFX §4.1.1](https://arxiv.org/html/2507.19782v1#S4.SS1.SSS1)

The pool holds eight whole bursts (48 particles). A full pool preserves
its current bursts and drops the incoming burst. Admission uses each event's own
tick, so a skipped image cannot change which burst gets the last slot.

The clumps use the unit quad and the existing straight-alpha Painter input over
the room's Linear8 target. The renderer associates the colour when preparing
the draw. For this untextured puff, the colour contract is one alpha-blended
Painter layer with straight linear RGBA tints. A second consumer or measured
bottleneck would justify revisiting that choice.

To see the fixture on a native build, package the checked-in rooms and use the
first room with its fixed camera. The guard appears at world position (2.5, 2.2)
on tick 120, two seconds after activation. Leave the controls idle for a
repeatable comparison.

```bash
python scripts/pack apps/world_demo/levels out/world-levels.lupak
player=out/build/linux-clang-development/apps/world_demo/ludus_world_demo
"$player" --level-pack out/world-levels.lupak first-room.world.json --spawn-dust-fixture
"$player" --level-pack out/world-levels.lupak first-room.world.json --spawn-dust-baseline
```

Both runs issue the same Spawn at the same tick with the same room seed and
camera. The baseline hides the dust. For an observed comparison, alternate
which run each participant sees first. Ask what happened and where before
explaining the cue. Record events they miss or misattribute, and whether the
dust makes the new guard harder to see. Judge those observations alongside the
scene raster cost within the 16.67 ms frame interval at 60 Hz.
[How does Juicy Game Feedback Motivate?](https://people.csail.mit.edu/dkao/pdf/3613904.3642656.pdf)
[User Experience Research and Design in Video Games](https://portal.findresearcher.sdu.dk/en/publications/user-experience-research-and-design-in-video-games/)

The `[spawn-dust]` cases in `ludus_world_render_items_tests` compare the initial,
early, middle and final samples at 30 and 144 Hz, stress overflow at expiry,
compare World hashes against a presentation-free control, and exercise reset
and World replacement. The GPU pixel check compares overlapping Painter draws
against an independent straight-alpha blend and display transform.

#### Native Vulkan evidence

On an Intel UHD Graphics 620 with Mesa 26.0.8, both relocated package runs
presented 175 frames and logged one Spawn at tick 120. The 960 × 640 Wayland
readback sequence below uses the packaged room, a fixed 60 Hz fixture clock
and the same crop around the spawn in every frame. Both modes had matching
World hashes at the sampled ticks. The cue changed 162 pixels at birth, 236
at the early sample, 340 at the middle sample and 626 at the final sample.
The two images matched pixel for pixel before Spawn and from the first
post-expiry sample. The guard remained visible above the clumps at birth and
through the fading trail during visual inspection.

![Cropped Vulkan frames showing the spawn before the event, a baseline at birth, and the cue at birth, early, middle, final and expired ticks](images/world-demo-spawn-dust.png)

For cost, a local instrumented run held the same completed tick after the
spawn and sampled the existing `Viewport/Scene` GPU scope. Each row contains
at least 138 samples. The stress run queued ten Spawn events before tick 120
and applied the same commands in visible and baseline runs. The CPU update at
birth took 2.6 µs for one burst and 15.0 µs for stress in the visible run.
Stress reached 48 particles and rejected two incoming bursts. The median CPU
draw extraction time at the held tick was 0.86 µs for six particles and
1.66 µs for 48.

| Workload | Visible scene instances | Scene draw packets | GPU median | GPU p95 |
| --- | ---: | ---: | ---: | ---: |
| One Spawn, baseline | 61 | 1 | 0.425 ms | 0.775 ms |
| One Spawn, cue visible | 67 | 2 | 0.452 ms | 0.789 ms |
| Ten Spawns, baseline | 70 | 1 | 0.447 ms | 0.782 ms |
| Ten Spawns, cue visible | 118 | 2 | 0.456 ms | 0.795 ms |

The scope covers the scene raster pass. Its measured cost stays below 0.8 ms
at p95 for this workload. Keep the effect demo-owned given the single consumer
and the measured cost. The observed comparison with players is still pending.

## Rendering and validation

The player draws each frame through the engine
[Renderer](../architecture/renderer-systems.md#views-and-depth-l1) on one explicit
RHI device; it keeps no shader of its own. `render_items` turns the extracted
`RenderFrame` into scene items. Each of its up to 193 draws becomes one opaque
flat-material item over a shared unit quad, scaled by its half extent and rotated
by its angle. The first draw is the room floor over the level bounds, in
`ROOM_FLOOR_COLOR`. The draw's position in the frame becomes its depth key, so
later draws cover earlier ones without blending. Actors are drawn over that scene as
[sprites](#actor-sprites) and leave out their quads. A live graph has no sprite
stage and draws the quads. The gameplay camera sample
becomes a reverse-Z orthographic view through the game's checked `camera_view`
builder.

By default `FrameRenderer` presents through the Renderer's `RasterViewport`, the same
interactive output the Editor's World viewport uses. It prepares the flat, views
and lighting-output profiles, replaces the snapshot every frame, and composites
to the surface in the same submission. The last drawable view keeps presenting
while a newer view's upload is Pending. The standalone game and hosted Play use
an 8-bit linear scene target, per-channel Reinhard tone mapping at exposure one,
and sRGB output. The Editor's Edit view uses PBR Neutral. The game's `Linear8`
profile rounds dark values before tone mapping. See
[Linear composition and capabilities](../architecture/renderer-systems.md#linear-composition-and-capabilities)
for a precision check when adding gradients to the demo.

Outside the room's bounds the Renderer's black clear shows. Collider boxes are
axis-aligned. Visual rotation affects drawing. Narrow windows expand the camera
height to keep the authored horizontal bounds visible. The item and view builders
have no window, device or Qt dependency, so an Editor view of a World-demo World
can draw the same geometry from the same extraction.

### Live graph reload

To edit the player's opaque raster shader while the game runs, add
`-DLUDUS_BUILD_SHADER_WORKER=ON` to the native World Demo configure command.
Build both `ludus_world_demo` and `ludus-shader-worker`. The player watches one
trusted directory for an atomically published `main.lurgrt`. The worker owns
compilation. Without `--live-graph`, play uses the ordinary viewport and opens
no watcher.

For example, from the repository root on macOS, copy the generated presentation
template to a new editable directory. Keep the worker and watcher running during
play. Use a fresh directory for each copy so reconfiguring never overwrites edits.

```bash
build=out/build/macos-clang-development
demo="$build/apps/world_demo"
work=$(mktemp -d)
cp -R "$demo/live-graph" "$work/source"
mkdir "$work/published"
"$build/modules/tooling/shader_compiler/ludus-shader-worker" --serve "$work/compiler.sock" &
worker=$!
while [ ! -S "$work/compiler.sock" ] && kill -0 "$worker" 2>/dev/null; do sleep 0.1; done
./scripts/ludus --json render-graph watch "$work/source/main.lushader.json" "$work/build" \
  --helper "$demo/ludus-graphs/ludus_world_frame_renderer/world_graph/helper" \
  --compiler "$PWD/out/shader-tools/slang/bin/slangc" --worker-socket "$work/compiler.sock" \
  --runtime-package "$work/published/main.lurgrt" &
watcher=$!
echo "$work/source/main_shaders/color.slang"
"$demo/ludus_world_demo" --live-graph "$work/published"
kill "$watcher" "$worker"
```

On Linux use the Linux build tree and pass the pinned `--validator` to the
watcher. On Windows use the [named pipe and DXC options](../development/render-graph-authoring.md#windows-worker).
The browser and simulation-only `--headless` mode have no native reload loop.

In the printed file, change `return value.Color;` to `return float4(0,1,0,1);`
and save. The room turns green when the new generation becomes drawable.
Keep the template's single presentation camera and viewport-sized targets.
The graph draws the extracted opaque quads directly to the surface without the
viewport display transform. The ordinary viewport presents during initial setup
and on frames with straight-alpha overlays.

A compiler error leaves the published file unchanged. A malformed file fails
delivery. An incompatible CPU interface requires restoring the template interface
or rebuilding and restarting the host. The previous graph keeps rendering during
replacement and after rejection. The generation log records a successful surface
submission, independent of delivery and activation. The `ludus_world_live_graph`
CTest checks these boundaries with a shader worker and GPU pixel readback through
the player's frame loop.

### Native agent replay

The G2 replay loads the first room, adds a second guard and uses the authored
`exit-a` as a one-owner interaction slot. It drives the same native World through
direct serial ticks and synthetic 30, 60 and 144 Hz presentation. Each replay
runs both guard insertion orders and reverses the observations' producer order.
The authored observation revisions and action keys stay fixed.

Each guard's first decision is due on tick 1. A three-tick cadence puts both
guards back to sleep until tick 4. They read slot revision 1 on tick 1. On tick 2
the observations disagree, and revision 3 (available) supersedes revision 2
(unavailable) before either guard wakes. Both tick-4 decisions read revision 3
and the unchanged control fact at revision 1. A speculative proposal from tick 1
is rejected at commit against the new slot revision. Higher authored priority
wins, then the lower authored action key breaks a tie. Both guards ordinarily
have priority 1, so guard A wins. With priority 2, guard B wins. If guard A is
cancelled after due capture and before dispatch, its captured wake becomes stale
and only guard B can claim the slot. The winner holds the slot through tick 8
and the game releases the lease on tick 9.

The other cases address guard A's first wait, which has a deadline of tick 4.

| Input | Expected wait decisions and committed command |
| --- | --- |
| Event on tick 3 | Event resumes wait 1 on tick 3. Wait 2 starts immediately, stays dormant through the old tick-4 deadline and times out with one command on tick 6. |
| Event on tick 4 | Addressed delivery precedes due capture. The event wins the tie, resumes wait 1 and commits one command on tick 4. |
| Event on tick 5 | Wait 1 times out and commits one command on tick 4. The tick-5 event carries the consumed ticket and is stale. |
| No event | Wait 1 times out and commits one command on tick 4. |

The trace records ordered requests, captured wakes, cancellation, dispatch,
proposal revisions and reservation results. The runner compares the full trace
to a fixed expected sequence and inspects the final reservation owner, action
states, pending wakes, World command outcome and guard health. Runtime
entity slots and tickets are process-local. The trace uses authored action keys
and per-action wait numbers for comparison.

With native tests enabled, build the `ludus_world_agent_replay` target and run
`ctest --test-dir <build> -R '^ludus_world_agent_replay$' -V`. The native SDK
installation check rebuilds and runs the same game model and replay against the
installed public headers and libraries. To run it independently, configure
`tests/sdk_consumer/gameplay_agents` with `CMAKE_PREFIX_PATH` set to the installed
SDK, build it and run the same CTest entry.


### Native two-cell traversal

Build `ludus_world_cell_replay` and run
`ctest --test-dir <build> -R '^ludus_world_cell_replay$' -V`. The installed SDK
consumer under `tests/sdk_consumer/gameplay_agents` builds the same headless
fixture. Its cook extracts the player spawn, guard and target identities, floor
bounds and one scatter colour from each authored room into six entries in
`world-cells.lupak`. Neither room supplies two detail levels for one object.

A traversal keeps one World and one player record. The guard resolves the
player by authored name. Each package read carries its World, destination,
revision and request generation. The replay controls when the simulation
receives those bytes. A teleport publishes the spawn and collision together
between ticks. Cell-local queries then see the destination and the player
record acquires its new membership. Render and job readers can still hold the
source snapshot. Both must release it before the fixture admits another cell.

The 60 Hz simulation runs under synthetic 30 and 144 Hz presentation. Completion
times below are scheduled inputs. Each row uses the same two-cell storage budget.
Times are simulation ticks and byte counts cover uncompressed package entries.

| Crossing | Request B | Required data ready | Teleport and queries see B | Wait at doorway | Peak accepted payload |
| --- | ---: | ---: | ---: | ---: | ---: |
| Warm, at doorway | 5 | 6 | 6 | 1 | 252 B |
| Warm, three-tick look-ahead | 2 | 3 | 5 | 0 | 252 B |
| Cold, at doorway | 5 | 9 | 9 | 4 | 252 B |
| Cold, three-tick look-ahead | 2 | 6 | 6 | 1 | 252 B |

Reversing at tick 4 discards 126 bytes of speculative work. Approaching again
at tick 7 reaches the doorway at tick 10. With look-ahead, warm entry commits
at tick 10 and cold entry commits at tick 11. Without look-ahead those ticks
are 11 and 14, with zero discarded bytes. On reentry the camera faces away and
the replay skips the optional colour read. Delayed collision still holds the
player in the source room. The output also reports the two live cell objects'
combined size for the current ABI. Pack metadata, I/O scratch and the replay's
completion buffers are outside that residency measurement.

### Record GPU passes from the Editor

When the Editor plays the game in its World viewport (**Play This World** with
**Play mode** set to **In viewport**), the game runs in a hosted window. Only then does it
create its device with GPU timing and attach a `rhi::HostedGpuRecorder` that
reports as `ludus_world_demo`. Recording **GPU** in the
[Profiling window](../development/editor-workspace.md#recording-cpu-and-gpu-profiling)
while it plays saves a trace of the game's own passes:
`Viewport/Scene`, `Viewport/Composite` and `Viewport/Present`. Its process is
named after the game and its process ID. A standalone window pays nothing for
this: it has no recorder and no timing queries. The recorder owns pass timing
while it records, and the game never arms it. On a device without per-pass
timestamp counters the trace holds whole-frame durations instead, and the status
says frame timing only. The
[Hosted recording](../architecture/editor-gui-systems.md#hosted-recording)
contract describes coverage, disconnection and the export.

Native tests cover identity retirement, stale/foreign handles, sparse removal,
compiled and JSON definitions, canonical round trips, candidate ownership,
input/catch-up/pause, commands, combat/contacts, completions and replay.
`ludus_world_session_flow_tests` covers the G1 contracts: command ordering under
different frame partitions, queue bounds, cancellation after capture, once-only
outcomes through faults and replacement, pause and step, failed replacement and
cancelled loads. The
follow-camera regression drives the real tick and extraction paths with an
uneven schedule, including a 52 ms interval within the catch-up budget. It
checks the draw and desired target against a constant-velocity trajectory one
tick behind elapsed time, then checks the published eye against one spring step
per callback. Other cases cover elapsed-time clamping, pause and step, resume,
room replacement with a reused binding, and retention after target loss.

The scatter tests pin the first room's placement digest, and check presentation
isolation (rendering, pacing, interpolation and extra cosmetic draws leave the
replay hash), content isolation (another room's recipe, a new layer and changed
transform ranges leave existing placements), catalog and manifest rejection, and
load failures that publish nothing. A separate non-sanitized allocator test
injects every candidate storage allocation failure, including the two scatter
allocations, and proves prepared simulation/extraction paths allocate no storage.
`ludus_world_render_items_tests` compares every sampled pixel centre of the
example room with the retired fullscreen shader's coverage rule, and checks
draw order, depth range, colours and rejected frames. The GPU test
`ludus_world_frame_renderer_pixels` presents that room on a headless device
through `FrameRenderer`, then reads back the presented display image. It compares
the image with the same coverage rule passed through an independent restatement
of the display transform. It also checks that rejected and zero-extent frames
keep the last drawable view.

![The orange player just right of center in the moving follow shot](images/world-demo-follow.png)

In this 192 × 128 Vulkan readback, the player has moved right for half a second
at 60 callbacks per second. The player is about three pixels right of center.
The spring closes that gap when the player stops.

The contributor workflow also checks native ASan/UBSan, format/tidy, header/include
boundaries and installed SDK consumption. Browser QA uses the repository's pinned
[Playwright/PNG prerequisites](../development/tools/web-browser-tests.md):

```bash
node apps/world_demo/tests/browser-test.mjs   out/build/web-emscripten-development/apps/world_demo out/world-browser
```

Set `LUDUS_WORLD_WEBGL=1` to exercise the Auto fallback without WebGPU. The harness
verifies the selected backend and player/guard/exit pixels, compares the page's
scatter placement digest with the pinned native value, captures canvas and
narrow-layout screenshots, and checks movement, pause, step,
restart and focus cancellation. Its Chromium/SwiftShader run is software GPU
acceptance; it does not establish hardware performance or public hosted acceptance.

Fiber scheduling, dependency graphs, render threads, generalized timer queues,
prefab reflection, external media preparation and live component patching remain
the conditional extensions described in the design docs. They are not prerequisites
for this jam baseline.

Recorded checks and remaining limits are in the
[validation record](../development/game-world-validation.md).

## Author a level with the Editor

The [World workspace](../development/editor-workspace.md#s4-scene-authoring)
shares this sample's private level codec, not its gameplay state. Native runs
accept `--level <path>` (at most 64 KiB, regular file, strict v1 validation). It
can be combined with `--headless` or `--frames 3` to qualify a saved World. Invalid
files fail before candidate activation; no source file is rewritten. Without
`--level`, the built-in first room remains the default. Browser CLI file loading
is not an authoring workflow.

Legacy v1 level JSON remains readable for import and player compatibility. The
Editor converts it to a sibling World file and preserves the original; new
authoring and the shipped rooms use `.world.json`.
