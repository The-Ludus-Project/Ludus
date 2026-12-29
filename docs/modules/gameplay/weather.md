# Regional climate and deterministic weather

Three Foundation-only modules implement the climate and weather slice of the
[World environment architecture](../../architecture/world-environment.md#authored-climate-and-resolved-weather)
([#1704](https://github.com/The-Ludus-Project/Ludus/issues/1704)) and its shared
[World wind](#world-wind)
([#1705](https://github.com/The-Ludus-Project/Ludus/issues/1705)). They build
for native and browser targets and are installed in the SDK.

| Target | Headers | Role |
| --- | --- | --- |
| `Ludus::WeatherFormat` | `ludus/content/weather_format/weather_format.h` | LUWTH cooked climate contract: units, limits, record layouts, codecs and the shared validation rules. Header-only; owned by neither producer nor consumer. |
| `Ludus::ContentWeather` | `ludus/content/weather/climate_cook.h` | Headless cooker. Validates an authored climate in natural units and writes one canonical blob. |
| `Ludus::GameplayWeather` | `ludus/gameplay/weather/climate.h`, `weather_simulation.h`, `wind.h`, `rain.h` | Loads a blob, resolves weather and wind at World positions on fixed ticks, applies gameplay overrides, emits addressed events and saves its state. |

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
- **Wind** (`ClimateWindDescription`, optional) shapes the presets' ground and
  cloud winds with heights, a gust, a speed cap and local sources. See
  [World wind](#world-wind).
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
second. `Ludus::WeatherFormat` owns these limits. A climate without wind of its
own cooks to format version 1, byte for byte as before; a climate with wind
cooks to version 2, which appends the wind records. Runtimes from this release
load both. The World frame is +X east,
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

## World wind

One provider answers every question about wind in the World, in metres per
second toward the direction the air moves. At a position and a tick it adds, in
this order:

1. **Mean.** The weather's ground wind at and below `GroundHeightMetres`, its
   cloud wind at and above `CloudHeightMetres`, and a linear blend of the two
   vectors between them. Regions, schedules and overrides have already shaped
   both winds. Without authored wind the heights are 0 m and 2,000 m.
2. **Gust.** The mean times `Strength` times a pulse from −1 to +1. The pulse
   travels across the World along the gust direction at
   `TravelSpeedMetresPerSecond`, and its peaks are `WavelengthMetres` apart. At
   strength 0.5 the wind swings between half and one and a half times the
   mean, and it averages the mean. The first lull stands at the World origin at
   tick zero.
3. **Sources.** Each source whose sphere contains the position adds its wind, in
   ascending ID order. A **directional** source adds one velocity. A **radial**
   source blows away from its centre, or toward it with a negative speed, and
   adds nothing at the centre itself. The wind has full strength up to `Radius`
   minus `Falloff` and fades smoothly to zero at the radius. Sources do not
   gust. A climate holds at most 16.
4. **Speed cap.** A sum faster than `MaximumSpeedMetresPerSecond` is scaled
   down to it and keeps its direction.

Zero ground and cloud wind outside every source is exactly zero wind, whatever
the gust strength.

| Field | Admitted range |
| --- | --- |
| Cloud height above ground height | more than 0, at most 100 km |
| Speed cap | above 0, at most 260 m/s |
| Gust strength | 0 (steady) to 1 |
| Gust travel speed | above 0, at most 150 m/s |
| Gust wavelength | 1 m to 100 km, and at least eight ticks of travel |
| Source radius | above 0, at most 10 km |
| Source falloff | above 0, at most the radius |
| Source velocity component or radial speed | ±150 m/s |

**Gameplay** calls `TrySampleWind(positionWorld, sample)` on the live tick, or
`TryPreviewWind` for another tick. `WindSample` holds the resolved velocity and
its mean, gust and source parts as integer codes, identical on every target.
`ConvertWindVelocity` turns codes into m/s.

**Presentation** calls `TryCaptureWind(originWorld, snapshot)` once per tick and
then `SampleWind(snapshot, offsetFromOrigin)` as often as it likes. A snapshot is
an immutable copy of plain float32 values relative to its origin, with no link to
the simulation, so a renderer can pack it for a shader. It evaluates the same
formulas and agrees with the gameplay query to 0.02 m/s per component within
4 km of its origin, for feathers and falloffs of at least 10 m. When the
floating origin moves, capture again at the new origin: the gust phase belongs
to the World, so the wind does not change. No shader evaluates the snapshot yet.
Foliage ([#1697](https://github.com/The-Ludus-Project/Ludus/issues/1697)) is the
first planned GPU consumer and owns how plants bend.

**Clouds** move with the cloud wind only. Every tick adds the cloud wind of the
tick it leaves, sampled at the climate's
[cloud anchor](../../architecture/world-environment.md#weather-driven-cloud-layer),
to `GetCloudDisplacementWorld`. Gusts and sources stay near the ground and never
drag the cloud map. The sum is exact integer arithmetic, so the clouds do not
jump when the wind changes speed, a schedule loops or a save loads.

### Shape one named gust

A schedule already describes a wind that rises and falls once: its ground wind
follows straight lines between presets. Three entries with short holds, a calm
preset, a peak preset and the calm preset again, give a lull, a peak and a
return to calm at exact ticks, at every position of the region at once. Use the
travelling gust for repeated gusts that cross the World, and a schedule or a
gameplay [override](#override-the-weather-from-gameplay) for a gust that a scene
must hit on cue. A test evaluates such a schedule at its lull, half rise, peak
and return. Sources therefore have no timing curve of their own. Thanks to
**Witawat Rungjiratananon**, *Physics Simulation R&D at Square Enix*, SIGGRAPH
Asia 2015, whose artist-drawn wind curves prompted this comparison.
[Slides](https://www.jp.square-enix.com/tech/library/pdf/SA2015_slides.pdf)

### Measure the delay of a travelling gust

The shared corpus `tests/sdk_consumer/weather_wind_corpus.cpp` checks that a
gust arrives when its authored speed says. A constant 6 m/s wind blows along
(0.8, 0, 0.6). One gust of strength 0.5 and 240 m wavelength travels the same
way at 12 m/s. Three probes record the wind each tick: one upwind, one 90 m
downwind and one 90 m across the wind. The gust should reach the downwind probe
after 90 / 12 = 7.5 s and both upwind probes together. The corpus measures the
time between peaks, the lag with the highest correlation and that correlation
separately.

| Read by | Peak delay | Lag at best correlation | Correlation | Across-wind lag | Peak speeds |
| --- | ---: | ---: | ---: | ---: | ---: |
| Gameplay query | 7.5 s | 7.5 s | 1.0 | 0 s | 9.000 and 9.000 m/s |
| Snapshot, origin moved by 1 km in X and Z halfway | 7.5 s | 7.5 s | 1.0 | 0 s | 9.000 and 9.000 m/s |
| Gameplay query, far clock | 7.5 s | 7.5 s | 1.0 | 0 s | 9.000 and 9.000 m/s |

The far-clock run starts about 2,700 years into the session at the same gust
phase. The Environment preview, the in-tree player and the installed SDK player
all evaluate this provider. The measurement shows that the engine keeps its own
authored timing. It does not claim that real gusts travel this way.

Thanks to **Mikio Shinya and Alain Fournier**, *Stochastic Motion – Motion Under
the Influence of Wind*, Eurographics '92, §§3.1–3.3, pp. 121–122, for the delay
between separated points in a wind that advects with its mean flow. Ludus uses
one deterministic pulse with an authored travel speed instead of their
stochastic spectrum. [Paper](https://diglib.eg.org/items/53db8ff0-dd78-4763-b4dd-c16930ee8b20)
Thanks to **Rupert Renard**, *Wind Simulation in God of War*, GDC 2019, for
separating wind sources from the objects that receive the wind. Ludus evaluates
the sources directly instead of on a simulated grid.
[Slides](https://media.gdcvault.com/gdc2019/presentations/Renard_Rupert_Wind_Simulation.pdf)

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

`TrySaveState` writes the tick, seed, event ordinal, cloud displacement, wetness, snow, active
overrides and pending commands with the climate identity. That identity is its ID, revision,
tick rate and the 128-bit fingerprint of the exact cooked blob, which covers
every preset revision. `TryLoadState` restores the same next tick and ordinal.
It returns `IncompatibleClimate` for a save from another climate or preset
revision, and leaves the state unchanged. Repair it by calling
`ResetToAuthoredBaseline` or by loading a save that matches the mounted
climate. Malformed saves fail with `InvalidState`. Version 3 stores four bytes of wetness
after cloud displacement. Versions 1 and 2 restore dry ground. Version 1
also starts clouds at the authored position. Version 4 adds four bytes of
retained snow after wetness. Earlier saves start without snow.

## Rain and wet surfaces

Set **Precipitation** in a climate preset, apply the climate and choose
**Environment → Rain, snow and surfaces…**. Set **Ground Y** to the outdoor
impact plane in World metres. With a roof, enter the top height and the
footprint of the overhang. Match these values to the authored geometry.
The position inspector shows the local rate after interception.
The bounds intercept both rain and snow. They do not add a mesh, hide
the sky or stop the wind. **Apply precipitation settings** makes one undoable edit. Save before Play.

The optional `rain` member of the World below describes the trial roof.
Omitting the member selects open ground at Y = 0, full porosity, exact
interception and a budget of 1,024 candidates per view. Use `"roof": null`
for an open area. A World without a climate stays dry.

```json
{
  "rain": {
    "groundY": 0,
    "particles": 1024,
    "porosity": 1,
    "heightMap": false,
    "roof": {"west": -5, "north": -4, "east": 0, "south": 3, "height": 3}
  }
}
```

### Winter precipitation and snow cover

In **Environment**, set a preset's temperature and precipitation in mm/h
of liquid water equivalent. A schedule can move from rain to sleet to snow
without changing the total rate. Select **Compare**, hold that preset or
follow the schedule and step the clock. **Rain** and **Snowfall** give
the two outdoor rates. **Snow cover** gives the retained fraction at the
World reference point. Set **Particles per view** to zero to isolate the
surface response. Use one roof rectangle to model an overhang or a
continuous canopy at a tree line. Match it to the top and footprint of
the shelter. Individual leaves and gaps are not inferred from meshes.

`ResolvePrecipitation` reads temperature and total precipitation **after**
regional blending and overrides. At or below −1 °C all precipitation is
snow. At or above +1 °C it is rain. Between them the snow fraction falls
linearly. Snow rounds to the nearest µm/h with ties up and rain receives
the remainder. At 0 °C and 12 mm/h each rate is 6 mm/h. Only the liquid
portion feeds the rain film. Above +1 °C the thaw rate is 10 mm/h per
degree above that threshold, capped by available snow. These are gameplay
defaults for a thin surface layer. They omit solar heating
([#2512](https://github.com/The-Ludus-Project/Ludus/issues/2512)), compaction
and water redistribution. The game decides whether exposure affects survival.

`GetState().Snow` stores one exposed history alongside wetness. Each
tick adds the frozen rate code, preserving light snow without rounding
each increment away. Divide by `3600 × ticksPerSecond` to get µm of
water, or by `GetSnowCapacity(ticksPerSecond)` in floating point to get
coverage. Full cover holds 1 mm of water. This measures water per unit
horizontal area. It does not predict the depth of loose snow.

For a local or moving receiver keep a separate `uint32` and save it with
the object. After a successful `TrySampleRain`, update it each fixed tick.

```cpp
const SnowBalance balance = AdvanceSnow(storedSnow, sample.Exposed, { .TicksPerSecond = ticksPerSecond });
storedSnow = balance.Retained;
```

In the same units, previous storage plus `sample.Exposed.Snow` equals
`Retained + Melted + Overflow` for one tick. In a held interval multiply
the input by the tick count. Shelter intercepts new snow immediately.
Existing snow can still thaw in shelter. `OutdoorSnowRate` reports the
rate above the shelter. Wind affects the visual trajectories only.

### Replay winter

Build the same three executables and install the linear graph as for the
[overhang trial](#replay-the-overhang-and-window). Run the winter replay
in a new directory from the repository root.

```bash
build=out/build/linux-clang-development
QT_QPA_PLATFORM=offscreen python3 tests/sdk_consumer/rain_world/winter.py \
  "$build/apps/editor/ludus_editor_tests" \
  "$build/apps/first_person_player/ludus_terrain_player_trial" \
  out/rain-player out/winter-route
```

The 60 Hz schedule uses accelerated rates to exercise the cap and both
loss paths in a short trial. At tick 0 it rains at 40 mm/h. Tick 30
starts 120 mm/h at 0 °C, split equally. Tick 90 starts 500 mm/h at −5 °C.
At tick 540 precipitation stops and +21 °C removes 200 mm/h. The open
slope should be fully covered at tick 530, half covered at tick 1080 and
clear at tick 1620. Compare it to the floor on the left, first under a
roof and then under a continuous tree canopy. Both use the same shelter
footprint. A moving probe crosses its east edge twice.

The replay compares RGB hashes and water balances across the Editor,
Play and the installed player. At tick 530 it also changes the view,
stops the wind and compares 1,024 exact candidates with 64 using sampled
heights and a surface-only view. See `results.json` for state, memory
and frame p95. The file `pass-p95-ms.json` summarizes each capture's
`timings.json`. The players time the same linear graph in draw order,
with an extra composite after the raster passes.

### Winter trial results

All 17 cases matched in linear RGB bytes and reported weather across
the Editor, Play and installed SDK player. These captures come from
the installed player. At tick 530 the wind carries flakes to the left.
The slope on the right has a full coat while the floor under the roof
stays bare.

![Snowflakes in a crosswind above the pale slope beside the roof](images/winter-roof.png)

With the canopy in place and particles off, the floor sample under
the trees also matched its starting pixels. The slope changed during
thaw in both scenes. At tick 1620 both entire images matched their
respective starting frames with particles off.

![Bare ground under a row of trees beside the covered slope](images/winter-canopy.png)

![The same roof and slope after the snow has melted](images/winter-thaw.png)

By tick 540 the open surface received 228,600,000 rate codes summed
over ticks. Of those, 216,000,000 remained and 12,600,000 overflowed.
The moving probe missed 89 ticks under shelter, retained 184,100,000
and lost all of it to thaw. Switching cameras, particle counts or
clipping methods left those histories unchanged.

On Linux x86-64, the weather state occupied 2,944 bytes and the
per-view `RainDescription` occupied 96 bytes. Snow adds four bytes to
a version 3 save. The 53,248 bytes of particle line storage are part
of the existing shared scratch. Snow reuses the same instance buffer
and a spare component of the deferred film parameter.

The table gives GPU p95 in milliseconds at 640 × 360 on a physical
Intel UHD Graphics 620 with Vulkan, Mesa 26.2.4 and Ubuntu 26.04.1.
Each cell gives **frame / deferred lighting / particle overlay**.
The Editor measured 20 frames per case. Each player measured 100
after ten warm-up frames. The lighting pass includes the sky and
other materials. The frame times overlap across profiles on this
shared machine.

| Roof scene | Editor | Play | Installed SDK |
| --- | ---: | ---: | ---: |
| Bare, tick 0 | 20.24 / 17.321 / — | 23.17 / 16.875 / — | 22.74 / 17.428 / — |
| Full, surfaces only | 22.17 / 16.150 / — | 23.14 / 18.087 / — | 22.65 / 18.235 / — |
| Full, 1,024 exact | 20.96 / 18.532 / 0.037 | 22.62 / 17.000 / 0.046 | 22.53 / 17.180 / 0.038 |
| Full, 64 sampled | 21.94 / 15.763 / 0.011 | 22.85 / 17.642 / 0.013 | 22.09 / 17.784 / 0.018 |
| Half, tick 1080 | 20.66 / 17.446 / — | 22.16 / 18.056 / — | 22.95 / 17.229 / — |

### Gameplay and persistence

Call `TrySampleRain` with a mounted simulation, a `RainShelter` and the
receiver's World position. On success `OutdoorRate` and `ExposedRate` are in
micrometres per hour. The roof cuts the second rate to zero below its top
for west ≤ X < east and north ≤ Z < south. The top itself receives rain.
Both rates use the receiver's actual climate sample. A roof leaves
`WindWorld` unchanged. These queries work without an Atmosphere or a renderer.

`PlayerSimulation` advances the climate during Play's fixed update at
60 Hz. Each tick integrates the precipitation at the cloud deck's sample
point before advancing the weather clock. A seek over a held interval
multiplies the same single-tick change by the number of ticks. Pausing or
hiding Play freezes the film along with the climate.

The exposed regional film uses billionths of full coverage. Positive
rainfall at *r* mm/h adds *r* / 25 of full coverage per second.
At zero exposure the film loses 1/8 of full coverage per second. Each
single-tick magnitude rounds up to the next integer unit, with saturation
at dry and full coverage. `GetState().Wetness` is saved with the weather.
Under a fixed roof the stationary floor starts dry and stays dry.

For an object that moves between the two areas, retain a separate
`uint32` per object. Each tick, sample at the object's current position
and replace its stored value with
`AdvanceWetness(stored, sample.ExposedRate, ticksPerSecond)`. Include that
value in the object's save data when it affects gameplay. The weather save
does not own object histories. The default deferred view accepts one
moving receiver through `ReceiverMinimumWorld`, `ReceiverMaximumWorld`
and `ReceiverWetness` in `RainDescription`. Divide the object's stored
value by `SATURATED_WETNESS` in floating point. Keep its box tight to avoid
applying its film to neighbouring geometry. Shelter cuts incoming rain
immediately while the carried film drains.

### What the raster graph draws

The Editor and Play both use `MakePlayableRain`. The default clustered
deferred graph draws depth-tested streaks and impacts in a 16 m repeating
World volume around the eye. At 40 mm/h and above it considers 1,024
seeded trajectories, scaled linearly below that rate and capped by
**Particles per view**. Drops fall at 8 m/s with horizontal drift capped
at 12 m/s per axis. The camera selects nearby copies of the same trajectories.
At zero budget the shader still receives the film and rate. Rain stops
immediately at cessation. Ripples and streaks on surfaces stop too.

The same budget includes snowflakes. The frozen fraction selects short
white ribbons falling at 2 m/s with the same drift cap. Flakes disappear
at impact without splashes. In the deferred lighting pass an exposed
surface blends toward a rough, pale dielectric in proportion to retained
cover and the upward component of its geometric normal. An open slope
receives a lighter coating than level ground. Vertical faces, the
sheltered floor and the moving film receiver get no stationary layer.
No extra texture or draw pass is required. The existing rain feature
reports the omission on graphs without clustered deferred support.

The ground and moving receiver use the same material stages. Porosity
controls how much linear albedo approaches its square over the first 35%
of coverage. Roughness approaches 0.1 from 20% to saturation. Dielectric
normal-incidence reflectance approaches 0.02 from 25% to 50%. Normal
detail fades toward the geometric normal from 45% to 95%. Only the last
2% flattens upward-facing surfaces into puddles. The World-space pattern
blends falling streaks into rings as the normal turns upward. A dry
material bypasses the response. This raster approximation does not
simulate subsurface pore transport or change occlusion, friction or
terrain cook wetness.

The exact rectangle is the default. **Compare point-sampled particle
clipping** builds a 16 × 16 CPU height texture over the same roof plus
a metre on each side. The point sample selects the roof or ground plane
for visual interception only. It can move a roof edge by half a texel.
Gameplay always samples the authored bounds. The approximation covers
one overhang and a level ground plane. It cannot represent stacked roofs,
foliage runoff or arbitrary mesh collisions.

### Replay the overhang and window

The [rain trial](https://github.com/The-Ludus-Project/Ludus/issues/1707)
uses a two-region World with a directional Sun, an overhang, a window,
two fixed cubes and a third cube crossing the eave. The first 15 ticks
are clear, the next 15 overcast and the next 240 carry 40 mm/h rain.
The sky inputs stay fixed to isolate the material changes. Rain stops at
tick 270 and the exposed ground dries by tick 750. The actor starts at
X = 1 m, walks to X = −1 m over ticks 90–120, waits for 60 ticks, then
returns by tick 210. X = 0 belongs to the outdoors.

On Linux build `ludus_editor_tests`, `ludus_renderer_tests` and
`ludus_terrain_player_trial` and install the matching Development SDK.
Use the pinned Clang and CMake, a desktop session with Vulkan timestamp
queries, and Python with Pillow. Give the replay a fresh output directory
for each build. Each case includes the saved World, the Editor-prepared
snapshot, an unfiltered graph with tone mapping disabled and the three
captures with their timing and wetness logs.

```bash
build=out/build/linux-clang-development
"$build/modules/graphics/renderer/ludus_renderer_tests" '[rain]'
"$build/modules/graphics/renderer/ludus_renderer_tests" '[.rain-receivers]' -s
cmake -S tests/sdk_consumer/rain_world -B out/build/rain-world -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_COMPILER=clang++ \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/linux-clang-development"
cmake --build out/build/rain-world
cmake --install out/build/rain-world --prefix "$PWD/out/rain-player"
QT_QPA_PLATFORM=offscreen python3 tests/sdk_consumer/rain_world/verify.py \
  "$build/apps/editor/ludus_editor_tests" \
  "$build/apps/first_person_player/ludus_terrain_player_trial" \
  out/rain-player out/rain-route
```

The CPU check traces 1,024 seeded candidates at each of 120 ticks from
each eye. It intersects the falling line with the top plane at Y = 3 m,
rejects a trajectory intercepted there and rejects segments entering the
sheltered floor volume. An impact on open ground belongs to Y = 0.
A misassigned impact counts separately from a streak. Counts below are
per eye. The outdoor and window views gave the same counts. The map
covers 7 × 9 m, so each of its 256 one-byte texels covers
0.4375 × 0.5625 m. The exact rectangle had no leaks or wrong impacts.
Lost streaks are measured against that baseline.

| Wind X (m/s) | Roof impacts | Ground impacts | Map leaks | Map lost streaks | Map wrong impacts |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 0 | 211 | 1,249 | 134 | 158 | 18 |
| −4 | 191 | 1,200 | 270 | 143 | 34 |

On an i5-8265U the CPU took 124–138 µs per view to generate the exact
ribbons and 145–151 µs with the sampled map, including rebuilding its
256 bytes. These are means over 120 ticks for each wind and eye.
The exact test both preserved the eave and cost less in this trial.

The renderer allocates scratch only on the first active view. The
1,024 particle and 165 grid slots share 52-byte lines and 192-byte
instances, or 290,116 host bytes per renderer. With the grid hidden,
four 80-byte vertices and six 32-bit indices add 344 bytes to the
instance upload. The observed peak of 616 ribbons used 118,616 bytes.
The 1,024-ribbon bound is 196,952 bytes per prepared view. These counts
exclude driver padding and in-flight copies. Six extra float4 words
add 96 bytes per deferred view. The save grows by four bytes.

The material test checks all five blend weights at 1,001 equally spaced
wetness values on hard and porous surfaces. At normal incidence a fully
wet porous base of 0.6 darkens to 0.36. At GGX alpha 0.01 the direct
single-interface evaluation was 16.02779 against 16.02414 from the
[coated-diffuse reference](../../architecture/renderer-systems.md#non-scattering-coated-diffuse-reference)
with IOR 1.33 and optical thickness 0.01. The relative difference was
0.023% in this highlight-dominated case. The raster approximation omits
internal scattering and does not claim agreement at grazing angles.

### Rain trial results

At tick 90 the covered cube is on the left. The moving cube is in the
middle and the exposed control is on the right. A fixed low Sun lights
all three front faces. The narrow strips in the sky and in front of
the cubes are depth-tested rain.

![A bright dry cube under the roof beside two darker wet cubes on open ground](images/rain-overhang.png)

The view from under the roof looks through the window toward the ridge.
The sky and outdoor drops remain visible in the opening.

![The stationary dry cube and window viewed from under the roof during heavy rain](images/rain-window.png)

At the same tick, disabling particles changed pixels in the window
opening and left both gameplay exposure and the material input unchanged.
The dry cube and covered floor patches matched their dry baselines
exactly with the particles hidden. The exposed floor and upright face
both changed between full rain and cessation at the same saturated
wetness. Subtracting those frames at the top edge of the exposed cube
isolated the animated detail. The maximum difference was five linear
8-bit codes per channel, within the trial's eight-code seam limit.
The first rainy tick with particles off and the fully dried view both
matched the starting dry image byte for byte.

The table follows the moving cube. Exposure is the rate entering the
tick, while the film includes all preceding ticks. The shader receives
the stored fraction, rounded to a 32-bit float.

| Tick | X (m) | Local rain (mm/h) | Film (billionths) | Material input |
| ---: | ---: | ---: | ---: | ---: |
| 30 | 1 | 40 | 0 | 0 |
| 45 | 1 | 40 | 400,000,005 | 0.400000 |
| 105 | 0 | 40 | 1,000,000,000 | 1 |
| 106 | −0.067 | 0 | 1,000,000,000 | 1 |
| 120 | −1 | 0 | 970,833,324 | 0.970833 |
| 180 | −1 | 0 | 845,833,284 | 0.845833 |
| 195 | 0 | 40 | 814,583,274 | 0.814583 |
| 196 | 0.067 | 40 | 841,249,941 | 0.841250 |

The 38 cases produced 114 matching 640 × 360 RGB captures on physical
Intel UHD Graphics 620 (WHL GT2) with Vulkan, Mesa 26.2.4 and Ubuntu
26.04.1. Each case compared the Editor's viewport extraction, the native
Play raster trial and the same trial linked against installed SDK
libraries. These are linear 8-bit exports with fixed lighting, no tone
mapping and no antialiasing. This Linux run measures the player renderer
and saved snapshot, without the macOS interactive player shell.

The table reports whole-frame GPU p95 in milliseconds. Each Editor
value uses 20 frames without pass statistics. Each player uses 100 timed
frames after ten warm-up frames. The two clipping methods run on the CPU
before rendering. GPU timing includes the resulting draws.

| View and condition | Editor | Play | Installed SDK |
| --- | ---: | ---: | ---: |
| Dry baseline | 60.52 | 68.61 | 64.84 |
| Saturated with ripples and streaks, no particles | 63.22 | 67.71 | 67.27 |
| Same, with 1,024 candidates | 67.30 | 78.04 | 81.21 |
| Saturated at cessation, no surface animation | 65.88 | 62.94 | 64.29 |
| Half dry | 61.75 | 63.75 | 66.20 |
| Dry again | 63.75 | 64.45 | 65.74 |
| Outside, vertical, exact | 58.19 | 66.62 | 65.13 |
| Outside, vertical, sampled | 60.68 | 64.30 | 65.17 |
| Outside, crosswind, exact | 66.77 | 65.37 | 64.67 |
| Outside, crosswind, sampled | 61.16 | 62.48 | 63.99 |
| Window, vertical, exact | 66.44 | 67.39 | 70.93 |
| Window, vertical, sampled | 67.07 | 66.01 | 67.51 |
| Window, crosswind, exact | 63.26 | 67.78 | 69.37 |
| Window, crosswind, sampled | 64.03 | 67.41 | 67.23 |

In Editor, Play and SDK order, the rain overlay pass alone took
0.042, 0.049, 0.061 ms at p95. With particles off, the deferred
lighting pass measured 47.166, 50.149, 47.783 ms dry and
46.973, 51.066, 50.289 ms with animated wet surfaces. These paired
measurements include the sky and other lighting work. Frame timing varies
across runs on this shared laptop. The receiver errors, CPU cost and
smaller working set favour exact clipping.

## Author a World climate

A built-in World stores its climate in the optional root member `climate`. A
World without it has no weather, and older Worlds keep their bytes. The Editor
validates the member with `TryCookClimate` on load and on every edit, so a
saved World always cooks for Play. It reports the first failing preset, schedule
entry, region or wind source by name, with its repair. Durations are in Play's fixed ticks
(`PLAYABLE_WORLD_TICKS_PER_SECOND`, 60 per second).

```json
"climate": {
  "version": 2, "id": 1, "revision": 3,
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
                "feather": 200 }],
  "wind": { "groundHeight": 0, "cloudHeight": 1500, "maximumSpeed": 60,
            "gust": { "strength": 0.5, "direction": [2, -1], "travelSpeed": 24, "wavelength": 120 },
            "sources": [{ "id": 1, "name": "Vent", "kind": "radial", "center": [-100, 10, 100],
                          "radius": 250, "falloff": 100, "speed": 8 },
                        { "id": 2, "name": "Draft", "kind": "directional", "center": [-250, 20, 100],
                          "radius": 200, "falloff": 150, "velocity": [3, 0.5, 14] }] }
}
```

A climate uses `version` 2 when it has a `wind` member, a `generation` member or
both, and `version` 1 when it has neither. A version 1 climate keeps the bytes it
always cooked to; an Editor older than version 2 asks for the newer one.

`generation` marks a climate with generated records. It holds the profile, the
generation inputs, the terrain evidence and the generated value of each record.
Play ignores it. Removing it makes every record the author's; also set `version`
to 1 if the climate has no `wind`. Generating a climate again keeps its `wind`.

The members and their units follow the cooker's source fields. Names are Editor
labels and are not cooked. `WorldDocument::SetClimate` replaces or removes the
member in one undoable **Edit Climate** step and maintains the revisions: an
unchanged commit adds no history, the climate revision rises with each change,
and each preset's revision rises when its values change.

**Play.** Preparing a World for Play cooks its climate into the `.luplay`
manifest. The `climate` member is `null` without a climate. Otherwise it
contains the LUWTH `bytes` as lowercase hex with their `sha256`. With
authored rain settings this pair sits inside `climate.climate` alongside
`climate.rain`. `DecodePlayableSnapshot` checks the digest and admits the
bytes with `TryLoadClimate`. The first-person player then mounts them at Play's
tick rate and reports the weather and wind at the spawn. In the first-person `Play` loop, `PlayerSimulation`
uses the World `TickDriver` to consume the monotonic presentation timestamp.
The fixed update runs the fluid surfaces and mounted climate together at 60 Hz
before gameplay reads the weather. It collects the frame's events in tick order,
carries the cloud map by the simulation's cloud displacement when a deck exists, then publishes
the completed tick for the celestial clock. The driver's frame clamp and
four-tick catch-up limit apply to both simulations. Hidden and paused frames
drop elapsed time. A fixed sky or absent Atmosphere still permits weather.

The Play bar shows **Weather tick** and the wind speed at the player's eye for a
World with a climate. Point at it to read the wind vector and how far the clouds
have moved. **Pause** freezes that tick and **Step** advances it once. With the day–night cycle enabled,
scrubbing, changing sky speed and **Reset to World** affect the celestial clock
only. Stop and start Play to remount the saved climate at tick zero.

**Clouds.** A World with both a climate and an Atmosphere draws the climate's
clouds. The viewport and Play blend coverage, type and density from a 3 × 3
grid across the climate domain. Cloud wind moves both the large shapes and
the fine detail through that grid. At the World origin (or the domain centre
if the origin lies outside), temperature and humidity set a shared cloud
base about 125 m above the World origin for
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
4. Use **Wind** to set the ground and cloud wind heights, the speed cap and the
   travelling gust. **Add Source** places a directional source at the centre of
   the domain; **Kind** makes it radial. The fields first show the wind the
   climate already has, so raising **Gust strength** is enough to start a gust.
   **Reset Wind** removes the whole group from the draft.
5. While the tool is shown, the viewport draws the domain, each region's edge
   and its feather depth as dashed outlines on the ground plane (Y = 0). Solid
   lines show the wind: a circle at each source's radius and one where its
   falloff starts, an arrow at the inspected position as long as the air moves
   in one second, and an arrow at the cloud wind height for the distance the
   clouds have moved.
6. **Preview** evaluates the authored climate at **Preview time**, a tick of
   Play, at **Inspect X**, **Inspect height Y** and **Inspect Z**. The readout identifies the climate,
   revision, tick and World position. It shows the contributing regions
   with their weights, the temperature, humidity, cloud coverage,
   precipitation, ground wind and fog. It then splits the wind at that height
   into its climate, gust and source parts, and gives the cloud movement for
   preview times up to 18,000 ticks (five minutes). The preview never changes the World.
   A note under each preset's fields says how its cloud values reach the
   viewport and Play.
7. **Apply** commits the whole draft as one undoable **Edit Climate** step.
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

## Compare seasons and weather

The World editor's **Compare** tab shows two saved environments, **A** and
**B**, from the same viewpoint or along the same route. A preview is
disposable: it never changes the World, placed objects, the Undo history or a
running Play session.

1. Under **State**, choose **A** and set a **Name**, **Date and time**,
   **Weather tick**, **Weather** and **Region**. *Follow the schedule* keeps the
   climate's own weather at that tick; a named preset is held instead. *Whole
   World* holds the preset everywhere; a region holds it there only.
2. **Use Current View** takes the viewport's camera. **Save State** stores the
   state in the World as one undoable edit.
3. Choose **B**, set the other environment, then **Use Other State's Camera** so
   that landmarks line up, and save it.
4. **Show A** and **Show B** switch the viewport between the states. The camera
   is held, so navigation does nothing until you choose **Leave Preview**.
5. **Play**/**Pause**, **Step**, **Jump** and **Reset** move the preview clock.
   60 ticks are one second of Play. With a day-night cycle the date moves with
   the ticks. **Reset** returns to the saved state.

**Leave Preview** restores your view and the World's own environment. Another
sidebar tab, another World and Play also end the preview.

**Route.** **Add Current View** appends a viewpoint. With **Look from the
route**, the slider places the camera between the viewpoints; **Walk while
playing** moves it as the preview plays. Both states use the one route, of up to
64 viewpoints. The camera follows straight lines and ignores collision.

### Shown and simulated channels

The table under the preview separates what the viewport draws from what is only
a number:

| Label | Meaning | Channels |
| --- | --- | --- |
| **Shown** | The viewport draws it | Sun, Moon and sky, clouds, cloud movement, rain, snowfall, wet surfaces, snow cover and enabled climate fog |
| **Simulated, not drawn** | The value is exact for the tick, but the picture ignores it | Ground wind, temperature, humidity, rain and snowfall with zero particles, and fog when climate fog is off |
| **Not simulated** | No system produces it yet | Seasonal foliage |
| **Unavailable** | It exists, but not for this state; the row names the repair | For example, clouds in a World without a climate |

The project's render graph draws the shown channels. While a built-in view is
selected they read **Not in this view**, because those views draw the World's
saved light.

For height fog in Engine Raster, enable **Climate fog** on the Atmosphere.
The Compare tab marks fog as **Shown** when the Atmosphere and its cloud
weather are also enabled.

The Clouds row reports local coverage at the inspected position and the
shared base height. The sky interpolates samples at the centres of nine
equal tiles. A region too small to reach a sample can change the reading
without changing the sky.

Cloud movement is accumulated: it depends on every tick since tick zero. The
preview rebuilds it by replaying the climate, which gives the position that Play
reaches at the same tick. A state records the fingerprint of the climate it was
saved with. After the climate changes, movement is **Unavailable** rather than
guessed; the other channels use the current climate. Save the state again to
accept the new climate.

### Choose the starting weather

**Use Preview as Starting State** makes the previewed tick, weather, date and
time the World's start, in one undoable edit named **Set Starting Environment**.
Play and the installed player then begin there, with the clouds where the
preview showed them. The player's spawn point does not move to the preview
camera. The button is disabled while the state belongs to an earlier climate.
**Start at the Schedule** returns the weather to tick zero of the climate's
schedule and keeps the date.

A climate edit that removes the starting preset or region, or the climate
itself, asks first. **Remove and Apply** removes the starting weather in the same
undoable edit; Cancel keeps both.

The World stores `weather_start` as `{"version", "tick", "preset", "region"}`,
with 0 for *Follow the schedule* and *Whole World*. The tick is at most
5,184,000, which is one day of Play. Preparing Play runs
`WeatherSimulation::TryMountAt` and writes the resulting saved state, with its
SHA-256, into the `.luplay` manifest as `weatherStart` (manifest version 13).
Worlds without a starting weather keep their earlier manifest version. The
player restores it through `TryMountPlayableWeather`, which refuses a state from
another climate. Play time still counts from zero.

## Pause, step, preview and reset

The session's fixed ticks are the weather clock, so the session's controls
drive it without a separate weather state:

| Control | Call | Effect |
| --- | --- | --- |
| **Pause** | Stop calling `TryAdvance` | Frames keep rendering. Any number of views can sample the paused tick in any order, and nothing changes. |
| **Step** | `TryAdvance(1, ...)` | Advances exactly one tick, with that tick's events and the next ordinals. |
| **Preview** (scrub) | `TryPreview` | Evaluates another tick without changing the simulation, its saved state or its event ordinals, and emits no events. |
| **Reset** | `ResetToAuthoredBaseline` | Returns to tick zero, with no overrides or pending commands, ordinal zero, dry ground and no cloud displacement. Replaying the same commands reproduces the same event addresses. |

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
higher-priority ridge region, a travelling gust and two overlapping wind sources, plus an interrupted local storm, a pending release,
a rejected release, a temperature-only override and a rejected interruption.
The corpus checks that cooking the climate in reverse authoring order
gives identical bytes. It then compares these runs:

- single ticks and mixed chunks of 5, 15 and 5 ticks;
- a save and load at tick 50, while the storm blends in with commands pending;
- reordered authoring and submission order.

Samples are taken at six positions, including the region feather, the overlap
and a domain corner. Each sample comes with a projected preview 37 ticks ahead
and an authored preview at half the current tick, with the wind at 2 m and 750 m,
and is compared with wind snapshots captured there and a kilometre away. All runs must produce identical events, samples and final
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

The same report carries the wind, which the case compares with the tool's
readout to 0.01 m/s and 0.01 m at tick 40:

| Marker | World position (m) | Value |
| --- | --- | ---: |
| Ground receiver in the climate wind | (−700, 2, 0) | (−3.542, 0, 1.761) m/s |
| Ground receiver where both sources overlap | (−200, 2, 100) | (−8.735, −0.139, 15.850) m/s |
| Cloud tracer | whole layer | moved (−7.025, 0.167, −3.513) m |

The rain override changes precipitation only, so the wind is the same in both
runs. The player also checks the
[gust delay](#measure-the-delay-of-a-travelling-gust) and exits with an error if
it misses the authored 7.5 s.

A second `[weather-play]` case generates a winter and a summer start on one
terrain, saves and prepares both, and replays them with `ludus_climate_player`.
The two files must place the same objects. For the installed player, set
`LUDUS_SDK_CLIMATE_PLAYER` to `ludus_sdk_climate_player` in the same way.

A third `[weather-play]` case saves a storm state in the Compare tab, steps it,
applies it as the starting state and prepares the World. The player's `start`
report must give the same tick, preset, 40 mm/h of rain and cloud position as the
preview.

With a native Editor test build, run the cases against the installed SDK on Linux
from the source root. Omit the environment variable for the in-tree player.

```bash
./scripts/install-sdk linux-clang-development
LUDUS_SDK_WEATHER_PLAYER="$PWD/out/build/sdk-consumer/linux-clang-development/ludus_sdk_weather_player" \
  out/build/linux-clang-development/apps/editor/ludus_editor_tests '[weather-play]' -s
```

## Not yet covered

Dragging region edges in the viewport is not yet supported; edit them in the
tool. Changing the season during Play and weather that varies with altitude inside
one region are separate slices. The wind has no obstacles, wakes or turbulence
([#1710](https://github.com/The-Ludus-Project/Ludus/issues/1710)), and nothing
in the World bends in it yet
([#1697](https://github.com/The-Ludus-Project/Ludus/issues/1697)). Wind sources
are edited in the tool, not dragged in the viewport.
