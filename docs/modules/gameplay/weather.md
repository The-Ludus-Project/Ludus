# Regional climate and deterministic weather

Three Foundation-only modules implement the climate and weather slice of the
[World environment architecture](../../architecture/world-environment.md#authored-climate-and-resolved-weather)
([#1704](https://github.com/The-Ludus-Project/Ludus/issues/1704)). They build
for native and browser targets and are installed in the SDK.

| Target | Headers | Role |
| --- | --- | --- |
| `Ludus::WeatherFormat` | `ludus/content/weather_format/weather_format.h` | LUWTH cooked climate contract: units, limits, record layouts, codecs and the shared validation rules. Header-only; owned by neither producer nor consumer. |
| `Ludus::ContentWeather` | `ludus/content/weather/climate_cook.h` | Headless cooker. Validates an authored climate in natural units and writes one canonical blob. |
| `Ludus::GameplayWeather` | `ludus/gameplay/weather/climate.h`, `weather_simulation.h` | Loads a blob, resolves weather at World positions on fixed ticks, applies gameplay overrides, emits addressed events and saves its state. |

## Author and cook a climate

Describe the climate with `ClimateSource`:

- **Presets** (`WeatherPresetSource`) give every channel in natural units, with
  a stable nonzero ID and a revision. Change the revision whenever the values
  change.
- **Schedules** (`WeatherScheduleSource`) list entries that hold a preset for
  `HoldTicks`, then blend linearly toward the next entry over `BlendTicks`.
  Entries before `LoopStartEntry` play once from tick zero. The rest then
  repeat, so the last entry blends into the loop entry.
- **Regions** (`WeatherRegionSource`) are World XZ rectangles inside the
  climate domain. Each has a schedule, a priority and an inward feather in
  metres. The **default schedule** drives the default region: everywhere
  outside or between regions.
- The **domain** is the climate's explicit outer boundary. **TicksPerSecond**
  is the session tick rate that the durations assume.

`TryCookClimate` validates the source and quantizes every value to an integer
code. Values round to the nearest code, with ties toward +infinity. It writes
presets and schedules in ascending ID order, and regions in resolution order
(descending priority, then ascending ID). Reordering authored records
therefore produces identical bytes. On failure, `ClimateCookResult` names the
first failing record (`Subject`, `SubjectId` and `Detail`, the entry index or
channel) and leaves the output unchanged. Correct the named record. For
example, a `ValueOutOfRange` preset names the channel whose value lies
outside the range below.

| Channel | Code unit | Admitted range |
| --- | --- | --- |
| Temperature | millidegree Celsius | −100 to +100 °C |
| Relative humidity, cloud coverage, cloud type | 1/65536 | 0 to 1 |
| Ground and cloud-layer wind (X, Y, Z) | mm/s, toward the direction the air moves | ±150 m/s per component |
| Cloud density scale | 1/65536 | 0 to 8 |
| Fog excess extinction | 10⁻⁶ m⁻¹ | 0 to 1 m⁻¹ |
| Fog scale height | mm | 0 to 20 km |
| Precipitation (liquid water equivalent) | µm/h | 0 to 500 mm/h |

A climate holds at most 32 presets, 16 schedules, 64 schedule entries and
8 regions besides the default region. Tick rates range from 1 to 1000 per
second. `Ludus::WeatherFormat` owns these limits. The World frame is +X east,
+Y up and −Z north. Coordinates are millimetre codes within ±10,000 km.

## Run the simulation

```cpp
Climate climate;
if (TryLoadClimate({bytes.GetData(), bytes.GetSize()}, climate) != WeatherFormatStatus::Success) { /* report */ }
WeatherSimulation weather;
if (WeatherSimulation::TryMount(climate, sessionTicksPerSecond, worldSeed, weather) !=
    WeatherSimulationStatus::Success) { /* report */ }

StaticArray<WeatherEvent, MAX_WEATHER_EVENTS_PER_TICK> events{};
usize eventCount = 0;
(void)weather.TryAdvance(1, {events.GetData(), events.GetSize()}, eventCount); // once per fixed tick
WeatherSample sample;
(void)weather.TrySample(positionXWorld, positionZWorld, sample);
```

`TryLoadClimate` applies the same `ValidateClimateRecords` rules as the cooker.
It rejects truncation, trailing bytes, an unknown version and non-canonical
order. Mounting fails with `TickRateMismatch` unless the session runs at the
climate's tick rate. The session's fixed ticks are the only clock: pausing
means not advancing, and stepping means advancing one tick.
`ResetToAuthoredBaseline` returns to tick zero.

`TrySample` resolves the current tick at a World position, not at the camera.
Two cameras, or a camera and a gameplay query, sampling the same position get
the same answer, and sampling never changes the state. Resolution proceeds in
this order:

1. **Regions.** In resolution order, each region claims its feathered
   coverage of the weight still available. Coverage is zero on and outside the
   edge and rises with a smoothstep to one at the feather depth. The default
   region takes the remainder, so `RegionWeights` sum to exactly 65536.
2. **Schedules.** Each weighted schedule contributes its held or blended preset
   at the tick.
3. **Overrides.** Active overrides, highest priority first with ties by
   ascending ID, claim channel by channel their footprint coverage times their
   current weight of what higher overrides left. The running schedule fills the
   residual.

`ConvertWeatherChannels` converts codes to natural units for presentation.
Gameplay thresholds should compare codes, which are identical on every target.

## Override the weather from gameplay

Submit a `WeatherOverrideCommand` for a future tick with `TrySubmit`:

- **Begin** starts an override. It blends in from zero weight toward a preset
  over `BlendInTicks`, then holds. After `HoldTicks` it **expires** and blends
  back to the running schedule over `BlendOutTicks`. `HoldTicks = 0` holds
  until a **Release**, which starts the same return blend. The override
  replaces only its `ChannelGroups`, either everywhere (`IsGlobal`) or inside
  a feathered footprint.
- **A Begin for an active ID interrupts it.** The new blend starts from the
  override's current weight and channel values, before position weighting.
  Weather is therefore continuous at every position, whoever triggered the
  change. An interruption keeps the priority, groups and footprint; use a new
  ID for a different footprint.

Commands apply in (tick, override ID, action) order, so the order of
submission within a tick never matters. `TrySubmit` rejects commands in the
past, unknown presets, invalid groups or footprints, duplicates and a full
queue. A conflict that depends on the state at the apply tick becomes an
`OverrideRejected` event: releasing an inactive override, a full active set or
an interruption that changes the footprint.

## Events and saves

`TryAdvance` emits schedule entry and blend starts per region and the override
lifecycle (`Started`, `Interrupted`, `Released`, `Expired`, `Ended` and
`Rejected`). Phase changes come first, then commands, then schedule
boundaries: the default region, then regions by ascending ID. `(Tick, Ordinal)`
addresses each event. The ordinal counts every event in the session and is
saved, so replays and deduplication see the same addresses. The tick at mount
(zero) emits no events. If `outEvents` is too small, nothing changes;
`MAX_WEATHER_EVENTS_PER_TICK` entries per advanced tick always suffice.

`TrySaveState` writes the tick, seed, event ordinal, active overrides and
pending commands with the climate identity. That identity is its ID, revision,
tick rate and the 128-bit fingerprint of the exact cooked blob, which covers
every preset revision. `TryLoadState` restores the same next tick and ordinal.
It returns `IncompatibleClimate` for a save from another climate or preset
revision, and leaves the state unchanged. Repair it by calling
`ResetToAuthoredBaseline` or by loading a save that matches the mounted
climate. Malformed saves fail with `InvalidState`.

## Author a World climate

A built-in World stores its climate in the optional root member `climate`. A
World without it has no weather, and older Worlds keep their bytes. The Editor
validates the member with `TryCookClimate` on load and on every edit, so a
saved World always cooks for Play. It reports the first failing preset, schedule
entry or region by name, with its repair. Durations are in Play's fixed ticks
(`PLAYABLE_WORLD_TICKS_PER_SECOND`, 60 per second).

```json
"climate": {
  "version": 1, "id": 1, "revision": 3,
  "domain": { "minimumX": -2000, "minimumZ": -2000, "maximumX": 2000, "maximumZ": 2000 },
  "defaultSchedule": 10,
  "presets": [{ "id": 1, "revision": 2, "name": "Clear", "temperature": 22.5, "humidity": 0.35,
                "groundWind": [2, 0, -1], "cloudWind": [4, 0.25, 2], "cloudCoverage": 0.1,
                "cloudType": 0.9, "cloudDensity": 0.6, "fogExtinction": 0.00035,
                "fogScaleHeight": 160, "precipitation": 0 }],
  "schedules": [{ "id": 10, "name": "Lowlands", "loopStart": 0,
                  "entries": [{ "preset": 1, "hold": 2400, "blend": 600 }] }],
  "regions": [{ "id": 7, "name": "Valley", "priority": 1, "schedule": 10,
                "bounds": { "minimumX": -800, "minimumZ": -500, "maximumX": 600, "maximumZ": 700 },
                "feather": 200 }]
}
```

A climate with generated records uses `version` 2 and adds a `generation`
member. It holds the profile, the generation inputs, the terrain evidence and
the generated value of each record. Play ignores it. Removing it and setting
`version` to 1 makes every record the author's.

The members and their units follow the cooker's source fields. Names are Editor
labels and are not cooked. `WorldDocument::SetClimate` replaces or removes the
member in one undoable **Edit Climate** step and maintains the revisions: an
unchanged commit adds no history, the climate revision rises with each change,
and each preset's revision rises when its values change.

**Play.** Preparing a World for Play cooks its climate into the `.luplay`
manifest (version 2): `climate` is `null`, or the LUWTH `bytes` as lowercase hex
with their `sha256`. `DecodePlayableSnapshot` checks the digest and admits the
bytes with `TryLoadClimate`. The first-person player then mounts them at Play's
tick rate and reports the weather at the spawn. In the first-person `Play` loop, `PlayerSimulation`
uses the World `TickDriver` to consume the monotonic presentation timestamp.
The fixed update runs the fluid surfaces and mounted climate together at 60 Hz
before gameplay reads the weather. It collects the frame's events in tick order,
carries the cloud map with the preceding wind when a deck exists, then publishes
the completed tick for the celestial clock. The driver's frame clamp and
four-tick catch-up limit apply to both simulations. Hidden and paused frames
drop elapsed time. A fixed sky or absent Atmosphere still permits weather.

The Play bar shows **Weather tick** for a World with a climate. **Pause** freezes
that tick and **Step** advances it once. With the day–night cycle enabled,
scrubbing, changing sky speed and **Reset to World** affect the celestial clock
only. Stop and start Play to remount the saved climate at tick zero.

**Clouds.** A World with both a climate and an Atmosphere draws the climate's
clouds. The cloud coverage, type and density of the weather at the World
origin shape one cloud layer over the World. Cloud wind carries it during Play.
Temperature and humidity set its base: about 125 m above the World origin for
every degree Celsius between the temperature and the dew point. Cloud type
also sets the cloud's thickness and water content, so a full deck hides the
Sun's disk and thin cloud only dims it. The layer
replaces the Atmosphere's manual cloud fields. The viewport shows the weather
at Play's first tick. The deck rules, the coverage map and the current limits
are in
[Weather-driven cloud layer](../../architecture/world-environment.md#weather-driven-cloud-layer).
A World without an Atmosphere has no sky, so its climate draws no clouds; add an
Atmosphere from the World's **Add** menu.

**Installed SDK.** `Ludus::WeatherFormat`, `Ludus::ContentWeather` and
`Ludus::GameplayWeather` are SDK components. The installed consumer
(`tests/sdk_consumer/weather.cpp`) runs the golden corpus against them. A second executable,
`ludus_sdk_weather_player`, builds the first-person player's fixed update and
snapshot reader against the installed libraries. It runs headlessly on the
same climate and accepts a prepared `.luplay` file to check the Editor handoff.
It rejects a climate whose fingerprint differs from the golden fixture.

## Edit a climate in the Environment tool

Open **Environment** beside **Lights** and **Materials** in the World sidebar.
The tool works with Properties hidden.

1. In a World without a climate, choose **Add Climate**. It starts a draft with
   a 2 km domain around the origin, a **Clear** preset and a **Default**
   schedule that holds it.
2. Edit the **Climate** domain and default schedule. Use **Presets**,
   **Schedules** and **Regions** to choose, **Add** or **Remove** records and
   edit the chosen record. A schedule's entries list each preset with its hold
   and blend in ticks (60 per second of Play). **Loop from** names the entry
   that follows the last one. A region has a priority, a schedule, World edges
   in metres and an inward feather distance.
3. Every committed field edit is checked by the cooker. A failure stays at the top
   of the tool and names the record and its repair, for example *Region “Ridge”
   must be a nonempty rectangle inside the climate domain. Shrink the region or
   enlarge the domain.* **Apply** is refused until the draft is valid.
4. While the tool is shown, the viewport draws the domain, each region's edge
   and its feather depth as dashed outlines on the ground plane (Y = 0).
5. **Preview** evaluates the authored climate at **Preview time**, a tick of
   Play, at **Inspect X** and **Inspect Z**. The readout identifies the climate,
   revision, tick and World position. It shows the contributing regions
   with their weights, the temperature, humidity, cloud coverage,
   precipitation, ground wind and fog. The preview never changes the World.
   A note under each preset's fields says how its cloud values reach the
   viewport and Play.
6. **Apply** commits the whole draft as one undoable **Edit Climate** step.
   **Revert** discards the draft. **Remove Climate…** names what it removes and
   asks first; Cancel is the default, and Undo restores the climate.

A document refresh, such as Undo, keeps an unapplied draft. If the World's
climate changed meanwhile, the tool says that **Apply** replaces it and
**Revert** shows the World's climate. Save the World before Play, which
packages the saved file.

## Generate a seasonal climate

**Generate** in the Environment tool fills the draft with seasonal presets,
schedules and regions. The rules are in
[Seasonal climates](../../architecture/environment-generation.md#seasonal-climates-eg5-implemented).

1. Choose a **Profile**: *Temperate maritime*, *Cold continental* or *Hot
   desert*. **Load…** reads another `*.climateprofile.json`, for example one with
   measured local values and their source.
2. Choose the season that **Starts in** Play's first tick, the **Season length**
   and the **Transition** in ticks (60 per second of Play).
3. Choose the **Terrain** whose height and exposure adjust the weather, or **No
   terrain**. **Region limit** caps the derived regions and **Region contrast**
   is the smallest temperature difference that forms one.
4. Choose **Generate**. The result is a draft: inspect it with **Preview**, which
   also names the season, then **Apply**.

The section lists the sources, the height and exposure of each region, the units
and the assumptions that replace missing local data. Below each generated record
the tool shows how its values were derived.

**Your changes stay.** A record you edit becomes yours, and **Regenerate** keeps it
whole. Records you did not edit take the new values. **Use Generated** discards
your changes to the shown record. A generated record you remove stays removed
unless another record needs it or you select **Bring back generated records you
removed**. An edited region keeps its bounds, and the terrain below it is measured
again. The domain never changes after the first generation. Undo returns the
previous climate with its generation inputs.

Generating beside a climate you made by hand asks first. It changes the default
schedule to the generated seasons and keeps all your records. Later generations
keep a default schedule you choose yourself.

**When generation is refused,** the draft stays as it was and the tool names the
cause and the repair. A climate holds 32 presets, so a profile with many states
may need a lower region limit. A rotated terrain cannot be read on the World
axes; set its rotation to 0° or choose **No terrain**. After you edit a terrain,
choose **Regenerate** to update the climate; it does not follow by itself.

## Pause, step, preview and reset

The session's fixed ticks are the weather clock, so the session's controls
drive it without a separate weather state:

| Control | Call | Effect |
| --- | --- | --- |
| **Pause** | Stop calling `TryAdvance` | Frames keep rendering. Any number of views can sample the paused tick in any order, and nothing changes. |
| **Step** | `TryAdvance(1, ...)` | Advances exactly one tick, with that tick's events and the next ordinals. |
| **Preview** (scrub) | `TryPreview` | Evaluates another tick without changing the simulation, its saved state or its event ordinals, and emits no events. |
| **Reset** | `ResetToAuthoredBaseline` | Returns to tick zero, with no overrides or pending commands and ordinal zero. Replaying the same commands reproduces the same event addresses. |

`TryPreview` has two modes:

- **Authored** evaluates the climate alone at any tick, including earlier
  ticks: schedules and regions, without overrides or pending commands.
- **Projected** carries the live state forward to a tick at or after the
  current one. It applies pending commands and override phase changes, so it
  shows what the session will see then if no further commands arrive. Only
  commands and phase ends change the state, so the projection jumps between
  them. Its cost does not depend on how far ahead the preview is. A projected
  tick before the current one returns `PreviewInPast`; use an authored preview
  instead.

A weather preview is separate from a sky scrub, which overrides only the
celestial instant ([#1606](https://github.com/The-Ludus-Project/Ludus/issues/1606)).
Each stays independently inspectable. Camera position never enters the
resolution: views inside and outside a region boundary each sample their own
position, and samples at the same position agree whichever view asks.

## Determinism evidence

All authoritative arithmetic is integer fixed point. The only floating-point
steps are quantizing authored values and sample positions, done as separate
binary64 operations that no target can fuse. The golden corpus
(`tests/sdk_consumer/weather_golden_corpus.cpp`) runs a
200-tick route. Its climate has a feathered valley region overlapping a
higher-priority ridge region, plus an interrupted local storm, a pending release,
a rejected release, a temperature-only override and a rejected interruption.
The corpus checks that cooking the climate in reverse authoring order
gives identical bytes. It then compares these runs:

- single ticks and mixed chunks of 5, 15 and 5 ticks;
- a save and load at tick 50, while the storm blends in with commands pending;
- reordered authoring and submission order.

Samples are taken at six positions, including the region feather, the overlap
and a domain corner. Each sample comes with a projected preview 37 ticks ahead
and an authored preview at half the current tick. All runs must produce identical events, samples and final
state, and the digest must equal the one recorded from the native reference
build. `ludus_gameplay_weather_tests` checks it natively. The browser presets
build `tools/web-weather-probe`, and `./scripts/test web-emscripten-development`
runs the same corpus under Node as `ludus_web_weather_corpus`.

### Turn back during a storm

The shared corpus also sends a probe along World Z = 0 from X = −900 m.
At tick 4 it reaches the valley edge and begins a 16-tick storm override of
clouds and cloud wind. At tick 12 it turns back and interrupts that override
with an eight-tick blend to Clear. The replacement starts at the uninterrupted
storm's exact sample at that tick, with override weight 32768/65536. It reaches
Clear on leaving the valley. Coverage and density below are codes in units of
1/65536. Wind is World XYZ in mm/s.

| Tick | X (m) | Coverage | Density multiplier | Cloud wind |
| --- | ---: | ---: | ---: | --- |
| 11 | −625 | 58819 | 91587 | (11540, 250, 5770) |
| 12, both sides of the handoff | −600 | 60621 | 93389 | (14000, 250, 7000) |
| 13 | −625 | 56164 | 88932 | (14726, 250, 7363) |
| 20 | −800 | 6554 | 39322 | (4000, 250, 2000) |

The event addresses are (4, 0), (12, 1), (15, 2), (20, 3), (24, 4) and
(24, 5). The digest covers every event, eleven probe samples and the final
save. It must agree with a chunked run, a restore at tick 9 with the turn
pending, and a replay with the camera on the ridge instead of in the valley.

### Compare a preview with standalone Play

The Editor case `[weather-play]` commits the two regions and four presets in
one World edit, saves, reopens, inspects and prepares the World. The player
reports these rates for climate 1, revision 1, tick 40, World X = −700 m,
Z = 0 m, halfway through the valley feather.

| Commands at tick zero | Environment authored (mm/h) | SDK projected (mm/h) | Player observed (mm/h) |
| --- | ---: | ---: | ---: |
| None | 3.000 | 3.000 | 3.000 |
| Rain preset 3, override 5 | 3.000 | 6.000 | 6.000 |

The precipitation-only command starts at tick 32, blends in over four ticks,
holds for ten and blends out over four. The session saves identical bytes
before and after previewing and emits no preview events. The player advances
to tick 39, pauses and steps once. It compares integer codes and reports the
accepted override and rates in µm/h as JSON. No further command intervenes.

A second `[weather-play]` case generates a winter and a summer start on one
terrain, saves and prepares both, and replays them with `ludus_climate_player`.
The two files must place the same objects. For the installed player, set
`LUDUS_SDK_CLIMATE_PLAYER` to `ludus_sdk_climate_player` in the same way.

With a native Editor test build, run the cases against the installed SDK on Linux
from the source root. Omit the environment variable for the in-tree player.

```bash
./scripts/install-sdk linux-clang-development
LUDUS_SDK_WEATHER_PLAYER="$PWD/out/build/sdk-consumer/linux-clang-development/ludus_sdk_weather_player" \
  out/build/linux-clang-development/apps/editor/ludus_editor_tests '[weather-play]' -s
```

## Not yet covered

Dragging region edges in the viewport is not yet supported; edit them in the
tool. Changing the season during Play, weather that varies with altitude inside
one region, accumulated surface
wetness ([#1707](https://github.com/The-Ludus-Project/Ludus/issues/1707)) and
the shared wind provider
([#1705](https://github.com/The-Ludus-Project/Ludus/issues/1705)) are separate
slices.
