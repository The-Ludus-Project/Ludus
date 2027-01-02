# World environment architecture

**Status.** Proposed. Build one World in which regional climate sets the
weather schedule, wind carries clouds, a passing shower produces rain under
the cloud layer, and exposed surfaces dry after the shower. The same inputs
drive Editor preview, Play and a packaged game. The first delivery uses
authored regional schedules and bounded fields within a ground-based World.

## Existing facilities

| Capability | Ludus today |
| --- | --- |
| Sky and celestial lighting | The [clear-sky Atmosphere](renderer-systems.md#clear-sky-atmosphere-design) implements Earth scattering, sky lighting and aerial perspective on admitted profiles. [Celestial drivers](game-world.md#earth-celestial-transforms) sample the Sun and Moon from an explicit epoch and observer. [#1606](https://github.com/The-Ludus-Project/Ludus/issues/1606) owns the playable day–night clock and scrub controls. The [orbital limb tests](renderer-systems.md#celestial-background-and-orbital-views) cover grazing sunlight and planet shadow from space. |
| Render graph integration | The renderer reports [World feature support](../development/render-graph-scene-shaders.md#world-features) from the selected graph. Raster clear-sky support and RT1 sky support have different transport contracts. |
| Clouds | [#1319](https://github.com/The-Ludus-Project/Ludus/issues/1319) tracks a bounded cloud transport prototype and its integration with aerial perspective. |
| Wind | [PhysicsFluid](fluid-field.md) owns numerical grid operations. [Sandbox](drift-game-integration.md) owns its wind policy. [GameplayWeather](../modules/gameplay/weather.md#world-wind) owns the shared analytic World wind. [Foliage #1697](https://github.com/The-Ludus-Project/Ludus/issues/1697) consumes it and owns plant response. |
| Climate and precipitation | [Terrain fields](../modules/content/terrain.md) supply elevation-derived wetness and drainage for generation. [GameplayWeather](../modules/gameplay/weather.md) cooks regional climates and resolves deterministic weather, including precipitation rate, at World positions. Exposure-dependent surface wetness is proposed here. |

## Ownership and data flow

| Owner | Product |
| --- | --- |
| Content and cooker | Versioned climate regions, weather presets and schedules, cloud profiles and optional maps. Validate units, extents, resource references, bounds and compatible profile choices. Cook headlessly through the [resource model](content-resources.md#ownership-and-dependency-direction). |
| GameplayWorld and GameSession | Own environment region bindings, active transitions, authoritative tick timing, seed, overrides and weather events. Expose bounded queries at explicit World positions and ticks. Keep live state separate from the authored World. |
| World extraction | Resolve one immutable environmental input for each accepted World sample. Include exact profile revisions, region data, time and wind phase, and the existing celestial and Atmosphere references. Share the sample across all views and consumers for that presentation. |
| GraphicsRenderer and RHI | Resolve light and medium transport, prepare graph resources and histories, and retain exact resource leases through GPU completion. Cloud noise, particle detail and reprojection have presentation lifetimes. |
| Gameplay, materials, audio and FX | Sample weather and wind through their respective tick or presentation input. Each consumer defines its response. For example, foliage owns bend and culling bounds, and materials own wet appearance. |
| Editor | Author and inspect through World document transactions. Preview through the normal renderer, and run the same cooked configuration and World schedule in Play and packaged SDK fixtures. |

The environment is an optional World binding. Older Worlds preserve their
authored sky and lighting, with zero precipitation and additional fog and
calm wind. The existing Atmosphere component remains the physical air and
celestial lighting owner. Prepare profile changes as an atomic candidate with
existing World and resource leases. Failed or stale work preserves the last
drawable generation. Distinguish resource generation from tick identity so
continuous weather can advance with resident data and asynchronous texture
preparation can still finish.

## Authored climate and resolved weather

The proposed [landscape generator](environment-generation.md#order-of-evaluation)
can supply initial presets and regional schedules. Store the accepted result
as ordinary climate data so an author can refine it in the Environment tool.
Feed long-term regional conditions into biome decisions. Runtime precipitation
and wind affect presentation and simulation without invalidating the cooked
placement set.

**Climate** describes persistent regional conditions. A climate asset binds
an ordered weather schedule, seasonal schedule selection and optional
long-term temperature and moisture fields. Start with a default climate
and bounded XZ regions with feather distances in world metres. Each region
has a stable ID and priority. Resolve its local schedule at the same tick
as other regions. For each region in descending priority, multiply its
feathered coverage by the weight still available. Subtract its contribution
from the remaining weight. Stable ID breaks priority ties. The default region
takes the remainder, so the weights sum to one. Use an authored
World coordinate domain, with checked grid addresses and an explicit outer
boundary. Sample regions at the receiver or medium position, so crossing an
interior threshold cannot erase fog or change weather outside its windows.

**Weather** controls short-term conditions. A preset supplies the following
values. A schedule specifies preset references, hold and blend durations in
ticks, and a declared looping boundary. Begin with deterministic authored
sequences. A future procedural scheduler can use
[addressed randomness](randomness.md) by World seed, region ID, calendar
period and decision ordinal. Rendering and query order do not consume
authoritative draws.

| Channel | Contract |
| --- | --- |
| Temperature and relative humidity | Degrees Celsius and fraction [0, 1] at the defined reference height. An optional profile supplies the altitude response. These are independent weather fields. |
| Ground and cloud-layer wind | Vectors in m/s toward the direction air moves. Altitude interpolation is defined by the wind provider. Component-space interpolation handles calm and opposing winds without a direction singularity. |
| Cloud coverage and density | Dimensionless coverage and type/shape weights per layer, plus a density multiplier. The renderer's cloud profile sets extinction and vertical support. |
| Fog | Excess extinction in inverse metres at the height reference plus scale height in metres. Optional bounded fog regions contribute local medium data. |
| Precipitation | Nonnegative liquid-water equivalent rate in mm/h. Split the blended rate into rain and snow using the resolved temperature. |
| Surface state | Bounded rain film and snow water equivalent, advanced on fixed ticks. Terrain cook wetness retains its long-term terrain meaning. |

Validate finite values, ranges, sorted times, capacity and dependency closure
before publication. Interpolate bounded scalars and vectors. Interpolate numeric
cloud shape weights within an admitted layer profile. Profile or texture
changes require an explicit asset transition and checked peak residency. Use stable,
quantized channels for any gameplay threshold or authoritative event address
that has a cross-target determinism claim. Visual interpolation may use
floating point and declared tolerances.

Resolve schedule, regional weights and then game overrides. An override is an
explicit tick command with a stable ID, priority, footprint, affected channels
and blend interval. Apply higher-priority contributions first for each
channel, with the running schedule filling residual coverage. On interruption,
carry the resolved channel values at the transition boundary into the new
blend. Within a region this is per participating source before position-based
weighting, so the starting value does not depend on who triggered the command.
On expiry, start a return blend toward the running underlying schedule.
Define tie breaks by stable ID and re-evaluate all participating regional
weights at the sample position. Keep scheduled weather changes, override
decisions and threshold events in fixed-tick order. Authoritative events are
emitted once per accepted transition or threshold crossing, with stable
addresses for replay and deduplication.

## Clocks, positions and wind

The [seasonal comparison workflow](world-building.md#history-and-living-systems)
uses a disposable preview clock and compatible accumulation state.
Scrubbing a comparison must leave session time, authored historical events
and the saved starting weather unchanged. Only the explicit
[starting state](../modules/gameplay/weather.md#choose-the-starting-weather)
edit changes the last of these.

Reuse the session's fixed ticks as the sole time authority for weather,
wind accumulation and gameplay. Pause freezes progression and Step advances
one tick. The same sample records the corresponding celestial instant. The
existing Earth date, time and location feed Sun and Moon. A visual sky scrub
can override the preview celestial instant without emitting weather events,
moving the player or changing stored state. A separate environment preview
scrub evaluates an authored schedule or preview checkpoint without writing
the save or replay. Reset returns to the session's authored baseline. Advancing
a compressed day changes the mapping to celestial time. Wind speed in m/s
integrates over simulation seconds.

Save tick, seed, exact climate and schedule identities, active transitions and
overrides, and any gameplay-authoritative accumulation or wind displacement
that cannot be derived from those inputs. Restore the same next tick and event
ordinal. Reject incompatible revisions with a named migration or reset path.
A future multiplayer host replicates validated environment state or ordered
commands and time anchors using the existing networking contract. GPUs
consume read-only visual samples. Frame rate, shadow quality and render
history cannot affect simulation outcomes.

Use the World convention +X east, +Y up and −Z north for the Earth anchor.
Atmosphere retains planet-relative radial height and binary64 intersections.
A weather region declares a local frame and altitude reference. The control
layer uses a bounded slab. The [weather deck](#weather-driven-cloud-layer)
approximates curvature in its local frame. Neither changes terrain geometry.
For a [planetary World](planetary-terrain.md#streaming-and-the-sky),
check the approximation against the selected body and visible domain.
Orbital clouds require their own geometry and horizon acceptance. Evaluate
field addresses from stable World coordinates and use camera-relative
positions for rendering. Preserve phase across origin rebases, motion and
long sessions.

**Shared wind.** [GameplayWeather](../modules/gameplay/weather.md#world-wind)
implements this contract. Start with a bounded analytic provider. Interpolate authored
mean velocity between ground and cloud heights, add coherent gusts with
world-anchored phase, and add directional or radial sources within authored
smooth falloff volumes. Bound overlaps and evaluate additive sources in stable
ID order, with zero contribution at an undefined radial direction at the
centre. Cap resultant speed after summation. Expose a gameplay tick query and
an immutable presentation representation. Verify both agree at matched samples
within their contract. Calm is exactly zero. Cloud advection integrates the
mean layer velocity sampled at its authored World anchor through fixed
ticks or an equivalent integral of authored curves. Use that displacement
for the whole first layer. Regional coverage can vary spatially while the
detail translates coherently. Carry displacement through transitions and
loop boundaries, using stable coordinate wrapping for tileable fields. A changing speed preserves
cloud position at the transition instant. Ground gusts and local sources can
drive foliage and particles without dragging the entire cloud map.

Qualify a spatially simulated wind provider only if named consumers need
obstacles, wakes or transport that analytic sources cannot represent. Begin
by comparing against PhysicsFluid where its grid semantics match. Treat
simulation ownership, resolution, memory and boundary behavior as independent
decisions. A view-centred GPU grid may supplement cosmetic winds within a
declared valid region. Authoritative queries retain their CPU provider or
receive a separately qualified simulation source.

## Atmospheric transport and renderer integration

Retain the shipped clear-sky path as the zero-cloud, zero-fog control.
Represent added media by extinction in inverse metres, scattering albedo,
normalized phase functions in inverse steradians and a dimensionless density.
Define the forward angle using the existing Atmosphere convention. For a
segment carry scene-linear premultiplied radiance `L` and RGB transmittance
`T`. Compose adjacent segments front-to-back as
`(L_front + T_front * L_back, T_front * T_back)`. Radiance after the farthest
segment includes the attenuated opaque or celestial boundary. A ray clips at
the first opaque depth, ground or atmosphere exit as applicable. A homogeneous
step of length `d`, extinction `sigma` and source radiance per metre `j`
uses `T = exp(-sigma * d)` and `L = j * (1 - T) / sigma` componentwise,
with the `j * d` limit at zero extinction. A vacuum step contributes
`(0, 1)`. Apply each medium's optical depth once.

- **Controlled cloud.** Use [#1319](https://github.com/The-Ludus-Project/Ludus/issues/1319)
  for the initial homogeneous layer, its nonuniform and phase controls, and
  ground, horizon and sunset tests. Reuse Atmosphere Sun/planet visibility.
  With overlapping media, accumulate extinction from all participants and
  source terms under the common view transmittance. A coarse cloud depth
  plus an aerial-perspective lookup is an approximation to compare against
  that shared integral. Applying a second full camera-to-background haze
  over an already composited cloud would count air twice.
- **Authored cloud volumes.** Resolve data from a world-space 2D coverage/type
  map, a vertical shape envelope and bounded tileable 3D detail. Start with
  one cloud layer and an explicit empty map. Keep coverage controls distinct
  from optical density. Evaluate the same density rule for camera rays,
  directional light rays and shadow projections. Use positive optical
  depth, exponential transmittance and a bounded normalized phase. Begin
  with a full-step, non-temporal comparison path. Add conservative empty
  skipping, fewer steps or lower resolution after measuring error and cost.
- **Lighting.** Resolve a bounded transmittance map along the admitted
  directional Sun, anchored and snapped in the light plane with a valid
  receiver footprint and altitude range. Receivers outside it use explicit
  unit transmittance or a qualified fallback. Apply cloud, geometry and
  atmospheric visibility once to the matched direct light. Visibility of
  the solar disk follows the view ray. Changes to diffuse sky and specular
  environment require a separate measured, low-frequency update from the
  same sky/cloud radiance and a coherent publication policy. Avoid hiding
  missing cloud effects by reducing the authored light globally. The
  first cloud profile declares its approximation for clear-air incident
  scattering under clouds.
- **Fog.** Begin with excess height fog and a bounded world-space local
  region. Accumulate overlapping air, cloud and fog coefficients under the
  shared transport rule. An analytic or bounded march establishes the
  reference image for raster qualification. Promote to a frustum volume
  for local lights only if measurements justify sampling, memory and temporal
  cost. Resolve shelter at positions in the scene. A camera-only fog toggle
  can remove exterior fog through a window.
- **Graph and history.** Add a renderer-owned scene-linear path with declared
  depth, color, lighting and volume accesses. Publish before exposure and
  output transforms. Reuse the graph's World-feature reporting for unsupported
  or approximate profiles. If a temporal path is qualified, own history per
  view. Reproject with camera change and cloud displacement, reject
  disocclusion, and invalidate on cuts, resize, incompatible profiles,
  scrub or unhandled origin changes. Pending assets and path disagreement
  surface through the same viewport diagnostic. Clear-sky fallback retains
  the authored environment and reports missing clouds or fog.

The initial media profile targets the default native clustered deferred graph.
Qualify a reduced WebGPU profile against the same analytic controls. WebGL 2
can ship the same weather state with an explicit clear-sky/ordinary background
fallback and bounded rain or wind consumers as supported. Report each tested
profile. Transparency, secondary views and reflections require explicit
transport and cost coverage before claiming support. Any reference transport
extension must provide matched frozen inputs and the same declared integral
under the [paired CPU/GPU contract](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement).
Use raw scene-linear comparisons before temporal or display filtering.

### Height fog and one local volume

In **World**, add an **Atmosphere**, bind a directional **Sun** and choose
**Engine Raster** with a perspective camera. The following fields are optional.
Existing Worlds start clear.

- **Height extinction** adds extinction at ground level in inverse metres.
  **Fog scale height** is the vertical distance in metres over which that
  value falls by a factor of e. **Climate fog** takes both numbers from the
  same reference weather sample as the cloud base while a climate is mounted.
  A zero climate scale selects 100 m. Manual values remain in the World.
- Set **Fog volume** to a Transform entity and **Local extinction** to a
  positive value in inverse metres. Inside the box the two extinctions add.
  **Fog albedo** in [0, 1] applies to both. A **Fog shelter** cuts a dry
  interval out of both media on the view and light rays. Looking through
  a window still shows the exterior segment.
- **Fog light** selects one static point light for the local box. Its RGB
  intensity in candela, range and position come from the saved light.
  Assign **Fog blocker** and **Second fog blocker** to opaque boxes to cast
  light shafts. Each box uses the referenced Transform position for its
  centre and positive XYZ scales for its full dimensions in World metres.
  These axis-aligned proxies ignore rotation and mesh shape. A unit cube
  with no rotation matches the proxy. Arbitrary geometry still terminates
  the view at opaque depth.
- The World feature **Height and local fog** reports an omission on other
  graphs, orthographic views, an Atmosphere without scene lighting or the
  experimental voxel cloud. The saved World keeps the inputs. No blended,
  reflected or reference path is qualified by these raster checks.

The camera and Play use the same packed camera-relative boxes. The
scene-linear sky and deferred surface resolve share the march. Its end is
the earlier of the ray boundary and the farthest fog contribution. Height
fog has a 2048 m range and the local box has its own extent. The march
uses 16 steps over the prefix outside the box and 32 over the clipped
local chord, cutting steps at the shelter, height limit and cloud faces.
The renderer API's `MinimumLocalStepMetres` can enlarge the stride for
convergence tests. The default is zero. Every frame rebuilds the ray from
the current view without jitter or history.

A local-only chord ending within 64 m with no shelter or cloud and the
point inside the box uses a shorter calculation. It holds the air at
midpoint altitude, samples the Sun four times and samples the point
light 32 times. A stride override uses the general march. Within four
strides of the point light both paths integrate the clamped inverse-square
factor along the step, including its one-centimetre core. The range window,
light visibility and other attenuation still use the midpoint.

Each step sums air, cloud and fog optical depths and source terms before
applying the exponential weight above. The clear-air prefix is subtracted
from the existing background before applying the excess transmission to
the remainder. A cloud piece crossing the end of the prefix resumes there.
The point source uses isotropic single scattering, the raster range window
and inverse-square falloff. The light chord includes both fog components
and air at the sample altitude. A sample in either blocker shadow is dark
to the point light. The Sun uses the atmosphere table and the fog optical
depth toward it. This profile does not update surface lighting, resolve
general mesh shadows on fog or model multiple scattering in fog.

#### Replay the window

Open [the saved World](https://github.com/The-Ludus-Project/Ludus/blob/develop/tests/fixtures/first_play/fog-window.world.json).
Look along negative Z from (0, 2, 0) m through the opening. Move to
(0, 2, −5) m and return. Inspect the two screens beside the warm shaft
and the distant receiver. The `[fog]` Editor test captures these views
at 720p and 1080p and prepares the same World for Play. Set
`LUDUS_EDITOR_FOG_CAPTURE` to an output directory to retain the PNGs and
`window.luplay`. Configure the installed SDK consumer in
`tests/sdk_consumer/world_features` with `-DLUDUS_FOG_SNAPSHOT=<absolute
path to window.luplay>` to replay the cooked geometry after a cut and
resize. The return pixel must match the initial pixel and differ from
the clear control. With the capture directory set, the Editor also
replays 20 diagnostic views of the cooked scene's geometry. The SDK
consumer builds Play's scene and renderer sources against the installed
libraries. It runs the same camera and medium changes with tone mapping
and antialiasing disabled for the linear checks.

For a direct comparison, build `ludus_fog_player_trial` in the native
test build and `ludus_sdk_fog_player` in the SDK consumer. Run each
with the saved `window.luplay` followed by the SDK build's
`ludus-graphs/ludus_sdk_fog_player/fog_linear/fog_linear.lurgrt`.
The first 16 readbacks use the display graph. The remaining pairs
compare clear and fogged rays through the staged linear graph.
`ctest -R ludus_sdk_fog_window` runs the installed version.

Run `ludus_renderer_render_tests "[fog]"` for linear RGBA8 probes and
`ludus_renderer_render_tests "[fog-cost]"` for alternating 1080p timing.
The light test projects each blocker's four XZ corners onto the view line
and independently integrates the visible intervals with 32,768 midpoints.
The maximum absolute error limit is 0.025, with a one-code limit for
shadow and empty controls and 3% for signed aggregate energy error.
Absorption and homogeneous scattering allow two readback codes, and
changing the step partition allows one. The grazing test uses the clear
sky or opaque measurement at that endpoint and checks the common
foreground contribution against solar quadrature.

#### Fog measurements

These captures show the same saved World on an eight-core Apple M5 GPU,
macOS 26.6 (25G72), in the native Editor on 2026-12-28. The darker regions
are the two point-light shadows. The steps visible near the blockers are
a limitation of binary visibility at 32 midpoints.

| From shelter at 720p | After the cut at 1080p |
| --- | --- |
| ![Warm exterior shaft through a dry window](../assets/renderer/fog-window.png) | ![View inside the local fog with two screens on the right](../assets/renderer/fog-exterior.png) |

The 720p return PNG matched byte for byte. The relocated SDK consumer
read RGB (86, 71, 37) at 640 × 360, (83, 70, 38) after the cut at
320 × 180 and (86, 71, 37) on return. Disabling fog gave (129, 118, 87).
These are display checks. The following errors use the linear renderer
probes.

- The maximum shaft error was 0.00684 and the signed energy error was
  +0.20%. A 16-sample trial lost 0.03417 on the narrow opening and was
  rejected. At 32 samples the fully shadowed control stayed within one
  code. The overlap test also splits a red and green emitting cloud
  inside a step and checks each source with the combined extinction.
- For a seven-metre chord the one-step, seven equal steps and 2 + 2 + 2 + 1 m
  partitions agreed within one code. With extinction 0, 0.00001, 0.15
  and 2 per metre, respectively, the installed replay's green channel
  read 122, 122, 146 and 43 for **every** partition. The Editor repeated
  the controls within one code. The renderer separately checked radiance
  on black and transmission from the difference against a 0.25 backdrop.
- Two parallel rays 4 cm apart cross a moving side face of a 4 m box
  before the saved receiver. At extinction 0.5 per metre the split pair
  should transmit 1 and 0.135335, averaging 0.567668. Averaging optical
  depths would transmit 0.367879 on both. The installed SDK read 56/56
  and 8/57 in linear green. Clipping the chord at 2 m gave 21/57 on
  the dense side. With optical depth 1 on both rays it read 21/56 and
  21/57. Only the two uniform positions of the three-position sweep
  admit a common value. The production march evaluates both rays
  separately. No homogeneous-cell shortcut was adopted.
- The grazing test swept slopes −0.002, 0 and +0.002 at solar elevation
  sine 0.05. The common foreground contribution agreed within two codes
  for the sky and the 500 m silhouette. A ray aimed at the point source
  with 0.5 cd also matched 131,072-sample quadrature within two codes
  on both integration paths.

The table shows two runs of 20 alternating, warmed samples per case,
1920 × 1080, full-screen opaque receiver at 12 m. Times are milliseconds.
Concurrent workloads on the host varied. The 2.5 ms incremental target
was missed in both runs. Solar fog alone accounts for much of the cost.
Adding the two blocker tests did not dominate the march. Every case used
110,471,176 live resource bytes after completion. The shared device
high-water mark was 110,473,512 bytes, including the clear control.
There is no history allocation.

| Case | Median resolve, run 1 / 2 | p95 resolve, run 1 / 2 | p95 whole frame, run 1 / 2 |
| --- | ---: | ---: | ---: |
| Clear | 9.29 / 9.40 | 29.72 / 21.95 | 30.01 / 22.01 |
| Local, Sun only | 25.27 / 24.57 | 53.91 / 72.55 | 54.22 / 72.61 |
| Point light, no blockers | 30.84 / 30.34 | 62.86 / 87.10 | 63.34 / 87.17 |
| Narrow shaft | 33.81 / 33.51 | 60.20 / 72.68 | 60.58 / 72.75 |
| Overlapping shadows | 33.98 / 34.12 | 50.38 / 59.44 | 50.67 / 59.51 |
| Height and narrow shaft | 140.36 / 139.74 | 161.13 / 175.29 | 161.49 / 175.36 |

#### Fog sampling comparison

Run `ludus_renderer_render_tests "[fog-resampling]"` on a GPU with
compute storage and timestamps. This isolated 1080p comparison charges
both construction and resolution of a full green radiance and transmission
image. It excludes the rest of the deferred frame. Each variant starts
with the same point and fog as the shaft probe, symmetric blocker offsets
of 0.625 m and a one-centimetre light core. It uses a wider view to include
the projected light. The fixed control here uses ordinary midpoints to
show the error that led to the near-light correction in the renderer.

The radial candidate uses 1,024 epipolar lines with 8-pixel spacing along
each line. It marches directly at depth jumps, within the first radial
cell, outside the sample domain or when projection fails. The frustum
candidates store cumulative radiance and transmission in 8 × 8 pixel
columns and interpolate in depth at each pixel's own endpoint. The wall
and the rear surface at pixels 960 and 961 share a column. Reference
radiances were 0.06003 and 0.09343. At pixel 1203 on the same rear plane
the reference was 0.30779.

| Sampling | p95 ms, run 1 / 2 | Live and peak bytes | Wall / rear | Same-depth shaft | Light centre |
| --- | ---: | ---: | ---: | ---: | ---: |
| 32 midpoints | 9.67 / 12.57 | 33,177,648 | 0.05983 / 0.09296 | 0.30325 | 36.37 |
| Radial | 1.73 / 2.15 | 41,041,968 | 0.05983 / 0.09296 | 0.30329 | 36.37 |
| 16 slices | 1.03 / 1.15 | 41,472,048 | 0.05251 / 0.06105 | 0.31190 | 7.99 |
| 32 slices | 1.56 / 1.30 | 49,766,448 | 0.06276 / 0.09812 | 0.33047 | 14.47 |

At 384 × 216, crossing a slice face from −2.99 to −3.01 m gave
absolute shaft errors up to 0.02072 for 16 slices and 0.00702 for
32. The constant-source control stayed within 0.0011. Through the
window the four results were 0.09430, 0.09430, 0.09781 and 0.10420
against 0.09582. The projection at the eye plane used the direct
fallback. The centre reference of 222.6 exposes the severe loss of all
four midpoint variants. Keep the corrected direct path in World and
Play. Neither interpolation candidate is enabled.

#### Reduced WebGPU fog probe

Use the build's `luslc` and pinned `slangc`, Node 22 or newer and
`CHROME` pointing to a WebGPU-capable Chromium. From the repository root
run the following commands with an existing `out` directory.

```sh
luslc lower --include-directory modules/graphics/renderer/shaders --style strict \
  --output out/fog-window.slang tests/sdk_consumer/world_features/fog_window.lusl
slangc out/fog-window.slang -DLUDUS_ATMOSPHERE_SURFACE=0 \
  -I tests/sdk_consumer/world_features -I modules/graphics/renderer/shaders \
  -I modules/foundation/math/shaders -I modules/graphics/rhi/shaders \
  -entry FogMain -stage fragment -target wgsl -o out/fog-window.wgsl
node tests/sdk_consumer/world_features/fog_window.mjs out/fog-window.wgsl
```

Chromium 140 on the same Mac reported Apple metal-3 with fallback false.
Six RGBA32Float pixels exercised the renderer's fog function with a dark
Sun. Green radiance was 0.26082 unblocked, 0.10886 through the gap,
0.17714 with coincident blockers and 0 fully blocked. All four excess
transmissions were 0.30119. The dry interval gave 0.21630 at 11 m and
0.57100 at 5 m. This probe covers the shader only. Browser Editor,
packaged browser Play and browser performance remain unqualified.

### Controlled cloud layer

The first cloud profile ([#1319](https://github.com/The-Ludus-Project/Ludus/issues/1319))
is one bounded, homogeneous slab owned by the World's Atmosphere entity. It
qualifies the layer's integration and composition before weather, shape or
lighting work builds on it. The editor workflow is in
[Add a clear-sky atmosphere](../development/editor-workspace.md#add-a-clear-sky-atmosphere).

- **Inputs and units.** `AtmosphereDescription::Clouds`
  (`CloudLayerDescription`) uses the Atmosphere's local frame. The origin is
  the surface anchor, +Y is the anchor's up and +X is the entity's local X,
  made perpendicular to up. The slab is flat in that tangent frame. It covers
  |x| ≤ X size / 2, |z| ≤ Z size / 2 and base ≤ y ≤ base + thickness, all in
  metres. Density is a dimensionless multiplier of the profile extinction in
  inverse metres. The medium is grey: a single-scattering albedo in [0, 1]
  and a Henyey–Greenstein phase function in inverse steradians, with
  asymmetry |g| ≤ 0.99. Its cosine is between the view direction and the
  direction toward the Sun, the Atmosphere's forward convention. Within the
  edge fade of each side, density falls smoothly to zero; the base and top
  are sharp. Sizes are limited to 200 km, where the flat slab is still within
  about 0.8 km of the ground sphere. A weather layer is curved and may reach
  1000 km ([Weather-driven cloud layer](#weather-driven-cloud-layer)). The top must stay below the shell. The
  renderer rejects invalid fields with `InvalidDescription` and keeps the
  last drawable view.
- **Transport.** The slab's part of a view ray is clipped to its box and to
  the first opaque surface or the ground. Thirty-two uniform midpoint steps
  integrate single scattering of the Atmosphere's Sun. Each step uses the
  homogeneous-step rule above, so a constant density has exact transmittance.
  The source at a step is scattering × phase × the Sun's illuminance. The Sun
  reaches the point through the clear air, read from the transmittance table
  at the point's spherical altitude and zero in the planet's shadow. It is
  also attenuated by the slab's exact box path toward the Sun, at that step's
  density. The source also scatters the slab's multiply scattered light,
  isotropically; see the next bullet.
- **Multiple scattering.** Single scattering alone leaves an optically thick
  deck nearly black from below, because almost no direct sunlight reaches its
  base. Each step therefore adds the light the slab has already scattered,
  from a conservative two-stream solution for an infinite, horizontally
  homogeneous slab with the step's extinction σ. Arthur Schuster's
  [*Radiation Through a Foggy Atmosphere*](https://ui.adsabs.harvard.edu/abs/1905ApJ....21....1S)
  (Astrophysical Journal 21, 1905) introduced the two-stream method; the
  closure below is Ludus's. Take hemispherically isotropic upward and
  downward fluxes `F↑`, `F↓`, a backscattered fraction `(1 − g)/2` per
  scattering and a diffusivity of 2. In optical depth `t` from the top,
  `dF↓/dt = dF↑/dt = −k (F↓ − F↑)` with `k = 1 − g`. The net flux
  `N = F↓ − F↑` is constant. The Sun's horizontal flux `F0 = μ0 E` enters the
  top, where `μ0` is the cosine of the Sun's elevation from the layer's up and
  `E` the illuminance after the air. A black bottom at `t = τ = σ · thickness`
  gives `N = F0 / (1 + k τ)`, `F↓ = N (1 + k (τ − t))` and
  `F↑ = N k (τ − t)`, so the slab transmits `1/(1 + kτ)` and reflects the rest.
  The mean intensity of both streams is
  `J = (F↓ + F↑)/(2π) = N (1 + 2k(τ − t))/(2π)`. Subtracting the unscattered
  beam's share, `E T_sun/(4π)`, where `T_sun` is the step's transmittance
  toward the Sun, leaves light that has scattered at least once. The step adds
  `scattering × max(J − E T_sun/(4π), 0)`, so single scattering stays exact in
  the Sun term and the two are not counted twice. The estimate ignores the
  slab's sides and the ground's reflection, and treats the collimated Sun as
  diffuse incidence. It brightens a thick base to roughly `F0 / (2π(1 + kτ))`.
- **Composition.** With `C` the clear-sky result of the whole ray and
  `(L_air, T_air)` the clear air from the camera to the slab's entry, the
  pixel is `L_air + T_air * L_cloud + T_cloud * (C − L_air)`. The air inside
  and behind the slab stays in `C` behind the cloud, so the air is counted once.
  Zero density reproduces `C` exactly. The sky draw uses the sky-view
  table's `C` and a 16-step air segment to the entry. The deferred resolve
  keeps the segment affine in surface radiance. It applies the same rule to
  the existing camera-to-surface aerial perspective, also in the skin
  resolve. All of this happens before exposure and tone mapping. Frostbite's
  cloud and aerial-perspective composition, §5.9.1 of Hillaire's course notes
  cited in the renderer, is the design reference.
- **Two-region test field.** `CloudLayerDescription::TestField`
  (`CloudLayerTestField`) is a renderer validation fixture that World
  extraction and the Editor never author. A plane in the layer frame splits
  the slab into two homogeneous regions. Each has its own extinction, still
  multiplied by density and the edge fade, and a scene-linear source radiance
  `S` in nits that emits `σ · S` per metre. A region of transmittance `T`
  alone therefore adds `S · (1 − T)`. The view march splits the step that
  crosses the plane into two homogeneous parts, so transmittance and source
  are exact for the piecewise-constant field. The path toward the Sun is
  split at the plane too. The source adds to the Sun's single scattering and
  does not depend on the Atmosphere's illuminance. With the field disabled
  the march is the homogeneous one above.
- **Limits.** Perspective cameras inside the shell only. Orthographic and
  orbital views, forward and ray-traced graphs, and RT1 reference captures
  omit the layer. Ray graphs do not report it as a World feature yet. The
  layer shadows the matched direct Sun
  ([Cloud shadows](#cloud-shadows-on-the-direct-sun)) and Moon
  ([Moonlight](#moonlight-through-the-air-and-clouds)), scatters the Moon's
  light at night, and replaces the sky it hides in surfaces' diffuse sky
  light and reflections ([Light under clouds](#light-under-clouds)). Skylight
  scattered within the cloud is an opt-in validation control. The cloud's
  multiply scattered solar light uses the horizontally homogeneous estimate
  above, so cloud sides and gaps get the light of an infinite deck of the same
  density.

The `[cloud-layer]` renderer tests draw the default clustered deferred graph.
They compare the central pixel's linear RGBA8 export with a binary64
reference and repeat each probe under day and sunset Suns. The probes look at
the zenith, obliquely, and toward the slab near the horizon from 30 km and
60 km outside its footprint. The reference integrates the slab with 4096 view
steps, exact box paths toward the Sun, the two-stream field above, and the
clear-sky quadrature's air transmittance and Earth shadow. It composes the measured clear pixel with the
rule above. The tolerance is one readback code plus 3% of the expected
radiance. That covers half a code of rounding in each readback, the 32 shader
steps, table interpolation and the 16-step air segment. A zero-density layer
must match the clear frame byte for byte. A pure absorber isolates the
transmittance `exp(−σd)`. An emissive surface seen without sunlight is
unchanged in front of the slab. A surface 500 m inside it is attenuated by
exactly `exp(−σ · 500 m)`.

On Apple M5 Metal, the worst probe error was 0.0026, below one readback code.
The tests' 96 × 64 export cannot show cost, so it was measured separately at
1920 × 1080 over 40 frames alternating clear and clouded skies in one process.
A slab that fills the view adds about 10–15 ms of frame GPU time; GPU clocks
vary between runs. A 60° view toward the slab near the horizon from 30 km
adds about 1 ms. Cutting the view steps from 32 to 8 recovered only part of
the full-view cost; the rest is not yet attributed. A disabled layer costs
one uniform branch. See [exact empty-space skipping](#exact-empty-space-skipping) for a measured shortcut on the bounded test fields.

#### Two-region controls

Two further `[cloud-layer]` tests use the two-region test field without
sunlight, so only the view ray's extinction and the test sources act. The
slab is 800 m deep along Z and split at its middle. The camera sits at the
slab's middle height, 500 m outside it, and an emissive triangle on the
central ray is the opaque backdrop. A binary64 reference integrates each
case with 65,536 midpoint steps that are not aligned to the plane. Its
error, at most half a step of optical depth at the crossing, is within
1e-5.

- **Nonuniform transmittance.** The front region has σ₁ = 0.001 m⁻¹ and the
  back region σ₂ = 0.0025 m⁻¹. Backdrops lie 300, 700, 1100 and 1500 m away
  along Z: in front of the layer, inside the front region, inside the back
  region and behind both. The test repeats them on a ray 36.87° off the
  slab's normal, which lengthens every path by 1.25. The expected
  transmittance is `exp(−σ₁d₁ − σ₂d₂)` with each length clipped to the
  backdrop. The observed value is the clouded pixel divided by the clear
  pixel, and the air in front cancels. At every depth an empty layer must
  match the clear frame byte for byte. The tolerance is one readback code,
  half a code of rounding in each of the two frames, because the split
  march is exact up to float32 rounding.
- **Region order.** Region A has σ = 0.002 m⁻¹ and source (0.8, 0.2, 0.1).
  Region B has σ = 0.0005 m⁻¹ and source (0.1, 0.3, 0.9). Both are 400 m
  deep, so swapping their coefficients reverses their order on the same
  ray. The reference integrates each region alone for `L` and `T`. Three
  frames keep the terms separately inspectable. Absorbers in front of the
  emissive backdrop give `T_A · T_B`. The sources in front of a black
  backdrop give `T_air · (L_A + T_A · L_B)`, where `T_air` is the clear air
  to the entry. Both together give the composed pixel. The tolerances are
  one code for each isolated term and 1.5 codes for the composed pixel,
  which also carries the clear frame's rounding. Reversing the order must
  move the cloud from red toward blue and leave the transmittance within
  one code.

| Case (Apple M5, Metal) | Expected | Observed (R, G, B) |
| --- | --- | --- |
| Head-on, 700 m | T = 0.8187 | 0.8174, 0.8167, 0.8186 |
| Head-on, 1100 m | T = 0.4066 | 0.4083, 0.4059, 0.4060 |
| Head-on, 1500 m | T = 0.2466 | 0.2458, 0.2489, 0.2457 |
| Oblique, 700 m | T = 0.7788 | 0.7801, 0.7782, 0.7797 |
| Oblique, 1100 m | T = 0.3247 | 0.3250, 0.3235, 0.3276 |
| Oblique, 1500 m | T = 0.1738 | 0.1757, 0.1737, 0.1747 |
| A in front: cloud radiance | 0.4472, 0.1337, 0.1265 | 0.4471, 0.1333, 0.1255 |
| B in front: cloud radiance | 0.3776, 0.1436, 0.2051 | 0.3765, 0.1451, 0.2039 |
| Either order: `T_A · T_B` | 0.3679 | 0.3651, 0.3710, 0.3667 |

The 300 m backdrops in front of the layer read 1.0 exactly. The worst
transmittance error was 0.68 codes, and the worst order-check error was
0.0018, under half a code. The observed transmittance is quantized to
about 1/clear code, which is why individual ratios scatter by a few
thousandths.

The same 1920 × 1080 in-process method as above measured the field's cost,
with 12 alternating blocks of 20 frames on a heavily loaded Apple M5. For a
view-filling slab in the sky draw, the frame medians were about 1.2 ms
clear, 15.4 ms homogeneous and 17.0 ms with the two-region field. The
per-block median difference between the field and the homogeneous layer
was about 0.9 ms, within the run-to-run spread. With an opaque surface
behind the slab, the deferred resolve medians were about 45, 76 and 76 ms.
That deferred-path cost of about 30 ms is the existing per-pixel cloud and
air-segment work. The field
adds no measurable cost there. The extra split part per step is empty
except where the ray crosses the plane, and a disabled field takes the
homogeneous path.

#### Angular, density and skylight controls

The native clustered deferred graph takes the optional
`CloudLayerDescription::Validation` settings on a renderer view. World
extraction keeps the default settings. An SDK caller can use the same
cooked clustered deferred graph and set these fields on its
`view.Atmosphere.Clouds` before updating the graph. The
ordinary layer uses 32 view steps, the solar two-stream term, and no
incident skylight.

- **Angular response.** Disable the cloud's two-stream term and hold the
  view and Sun elevations fixed. The light path stays inside the footprint
  at both Sun azimuths, with the same length to the cloud top. The normalized
  Henyey–Greenstein phase uses the dot product of the view ray and the
  direction toward the Sun, which is also the dot product of the incoming
  and outgoing photon directions. The isotropic control is `1 / (4π)`.
  The test subtracts a pure absorber with matching extinction to isolate the
  cloud radiance. A separate black and emissive backdrop pair measures the
  background transmittance, and an empty-cloud frame gives clear-air
  radiance. A binary64 quadrature integrates `σₛ p exp(−τ_view − τ_sun)`
  with clear-air Sun transmittance and the camera-to-entry air segment.
  Channel tolerances are one linear RGBA8 code plus 3% of the cloud
  radiance. The directional ratio has a 12% tolerance for dividing two
  differences of quantized readbacks.
- **Compact density.** Center the profile in the slab and normalize each
  coordinate by 75% of that axis's half-extent. With
  `q = (x, y, z)` in this frame, the multiplier is
  `[(1−x²)(1−y²)(1−z²)]² (1+xyz)/2` inside `[-1,1]³` and
  zero outside. It multiplies extinction and scattering and has continuous
  first derivatives at the support. Select it on a flat slab with the two-region
  field and weather map disabled. The view samples use the original step
  midpoints. The Sun path uses three midpoint samples with the view sample's
  edge fade held fixed. Surface shadows sample the same profile with 16
  midpoints. Extinction probes switch the
  Sun and albedo off, sweep the camera past the fixed support, and repeat
  all matched rays after translating the layer and camera together.
  Simpson integration over 32,768 subdivisions supplies the independent
  transmittance for 8, 32 and 64 view steps. The test includes a grazing
  ray, a miss and a path clipped by opaque depth. Its tolerance is two
  linear readback codes including rounding.
- **Incident sky.** The synthetic constant radiance fills the sphere and
  analytically scatters as `albedo × (1 − T_cloud) × radiance` in the
  homogeneous control. The atmospheric source samples the clear-sky table
  at the camera altitude, using four equally spaced bins in zenith cosine
  and eight azimuths. Each direction has the same solid angle. The
  renderer weights it by the phase function and normalizes the discrete
  phase sum over the whole sphere. Directions below the geometric horizon
  have zero incident radiance. The table supplies diffuse atmospheric
  radiance, excluding the solar disk and celestial background. The probe
  holds this incident field constant inside the cloud and applies no
  attenuation on incoming sky paths. It applies the same view-ray
  extinction as the Sun source. The binary64 reference integrates the
  clear atmosphere along these incident rays. The viewport test captures
  clear air, pure absorption, Sun only and Sun plus skylight before tone
  mapping. At twilight the Sun is below the geometric horizon throughout
  the slab. The tolerance on the sky contribution is one linear readback
  code plus 6% for table interpolation and quadrature.

On Apple M5 Metal, the isotropic azimuth ratio was 1.000 (reference
1.000) and the directional green-channel ratio was 5.000 (reference
5.091). The directional azimuths read 0.07451 and 0.37255 nits after
subtracting the absorber. Smooth-density transmittance at the center,
grazing, and opaque-clipped probes was 0.6092, 0.9916 and 0.8875 against
0.6117, 0.9953 and 0.8877. The maximum transmittance error was 0.00374
at all three step budgets and the miss reproduced the clear frame.
The measured incident-sky increments were (0.00784, 0.01569, 0.03137)
nits in daylight and (0.00392, 0.00392, 0.00392) at twilight. The
respective reference increments were (0.00864, 0.01675, 0.03079) and
(0.00500, 0.00292, 0.00352). Both cases used cloud transmittance 0.54881.
The clear-air pixel was (0.19216, 0.21961, 0.19608) in daylight and
(0.02745, 0.00392, 0.00000) at twilight. The twilight Sun-only and
absorber frames agreed byte for byte.

#### Exact empty-space skipping

The optional traversal clips the loop to the compact profile's support or
to the occupied part of a two-region field with an empty region. It keeps
boundary steps and their neighbors, preserves the original sample positions
and applies opaque-depth clipping before selecting the steps. Each skipped
interval has zero extinction and zero source, so the omitted contribution
is exactly zero for any finite background. Dense fields and fields without
a conservative support bound keep the full step range. The march runs
through the last occupied step, even behind dense foreground extinction.

The sparse fixture has 100 occupied metres at the rear of an 800 m box.
On its central ray behind both regions the skip executes 5 of 32 loop
iterations. Both paths execute 32 for the dense fixture. The native regression
tests both fields with opaque depth inside the rear region and behind it.
It includes a backdrop above one nit and a bright rear source behind
dense extinction. It compares the entire image at an exposure of 1/16
with Reinhard and sRGB, checks that the comparison stays below clipping,
and decodes the output for the scene-linear error check. The analytic
error bound is zero. The observed maximum error after decoding the
quantized readback was zero.

The opt-in Catch2 benchmark `Measure cloud traversal*` uses the same
cooked graph with a 1920 × 1080 backdrop on Apple M5 Metal. Each case
warms the shadow atlas and sky tables before timing the published view.
Cases alternate order and report the median of seven device-clock
samples for the whole frame and `Deferred/Lighting` pass.

| Case | Resolve GPU time (ms) | Frame GPU time (ms) |
| --- | ---: | ---: |
| Clear | 11.82 | 11.87 |
| Sparse, full (32 steps) | 25.75 | 25.86 |
| Sparse, skip (5 steps on center ray) | 22.81 | 22.88 |
| Dense, full (32 steps) | 35.80 | 35.86 |
| Dense, skip requested (32 steps) | 36.23 | 36.28 |
| Smooth density, 8 steps | 23.47 | 23.54 |
| Smooth density, 32 steps | 34.20 | 34.27 |
| Smooth density, 64 steps | 45.89 | 46.01 |
| Day, Sun only | 33.95 | 34.01 |
| Day, Sun and sky | 41.56 | 41.62 |
| Twilight, Sun only | 21.25 | 21.32 |
| Twilight, Sun and sky | 25.42 | 25.48 |

Sparse skipping saves about 3 ms per frame in this fixture. The dense
test shows no speedup. The optimization stays opt-in and the authored
World profile keeps its full march.

### Weather-driven cloud layer

A World climate's cloud channels drive the controlled layer above
([#1706](https://github.com/The-Ludus-Project/Ludus/issues/1706)). Climate authoring is in
[Author a World climate](../modules/gameplay/weather.md#author-a-world-climate).

- **From weather to a deck.** The viewport and Play resolve the shared geometry at
  the World origin, or the domain centre when the origin lies outside it (`GetCloudDeckSamplePosition`). `ResolveCloudDeck`
  (`ludus/gameplay/weather/cloud_deck.h`) turns the sample into a deck. The
  climate's temperature and humidity describe the air at the World origin.
  The base lies at the lifting condensation level, 125 m per kelvin of
  dew-point depression above the origin, with the Magnus dew point. It is
  clamped to [0, 8 km], so saturated air puts the base at the origin's height.
  Thickness grows linearly with cloud type, from 800 m for stratiform to 2400 m
  for cumuliform. So does the liquid water content, from 0.25 g/m³ to
  0.5 g/m³. With 10 µm droplets, Graeme L. Stephens's
  [optical depth of water cloud](https://doi.org/10.1175/1520-0469(1978)035%3C2123:RPIEWC%3E2.0.CO;2),
  `τ = 3 LWP / (2 ρ_w r_e)` (Journal of the Atmospheric Sciences 35, 1978),
  gives an extinction of 0.0375 m⁻¹ to 0.075 m⁻¹ at unit density
  (`ComputeCloudExtinctionPerMetre`). The droplet radius and water contents
  are representative values, not a survey. A full stratiform deck then has an
  optical depth of 30. Its direct transmittance, about 10⁻¹³, hides the Sun's
  disk, whose radiance is about 1.5 × 10⁴ times the solar illuminance per
  steradian. The layer's earlier default extinction, an optical depth of about
  four, let the disk outshine the cloud around it. Thin columns of a partial
  cover still pass a dimmed disk, as thin cloud does. Coverage, type and the
  density multiplier pass through. The
  base is measured above the Atmosphere anchor's tangent plane, so a World whose
  Atmosphere anchor is sea level 2.75 km below the origin gets its cloud base
  2.75 km higher. Mark G. Lawrence's
  [relative humidity and dew point conversion](https://doi.org/10.1175/BAMS-86-2-225)
  supplies the dew point and the 125 m/K rule.
- **Layer.** With a climate, the Editor's World extraction replaces the
  Atmosphere's manual cloud fields. The layer is 1000 km square, the largest
  admitted for a weather layer (`CloudLayerWeather::MAX_LAYER_SIZE_METRES`),
  with a 30 km edge fade, centred on the Atmosphere anchor. It uses
  the deck's extinction and the default albedo and phase, with
  `CloudLayerWeather` enabled.
  A weather layer follows the planet: its base and top are altitudes
  `y + (x² + z²)/(2R)` above the anchor's level surface, with `R` the ground
  radius. A deck 4 km up is visible about 400 km away from a 3 km summit, but a
  flat slab, limited to 200 km, would end several degrees above the horizon,
  leaving a band of clear sky under an overcast. The paraboloid stays within
  5 cm of the sphere 100 km out and about 30 m 500 km out, and the view and Sun paths solve its
  faces as quadratics in the cancellation-free form, which stays accurate in
  float32. A ray from inside or above the slab that dips through the base
  leaves it and, as the surface falls away, re-enters it about a couple of
  hundred kilometres out, where the far deck lies beyond the horizon. The sky
  and surface passes march both pieces and compose them back to front, each
  with the air in front of its own entry. Keeping only the first piece made
  the far deck vanish whenever the camera rose through the base height. The
  view and Sun-shadow paths otherwise use the first piece. The viewport shows the
  authored weather at Play's first tick. Play advances the mounted climate on
  its fixed ticks and resolves the deck again every tick.
- **Regional controls.** `TrySamplePlayableClouds` also reads the mounted
  simulation at the centres of nine equal tiles of the climate domain. The
  same schedules, overrides and feathering apply as at the reference point.
  When the readings differ from the reference, the GPU bilinearly blends
  coverage, type and density across those centres in World XZ, clamping at
  the outer samples. The grid stays fixed while the noise moves. The peak
  sampled density scales extinction and each point uses its fraction of that
  peak. A zero peak or entirely empty map omits the layer. A uniform climate
  still uses the scalar controls. The packaged player rebuilds the grid from
  the mounted climate, so an older scalar snapshot needs no format change.
- **Coverage map.** `CloudLayerWeather` multiplies the layer's extinction at
  a point by a deterministic factor. Its lattice coordinates are the point's
  layer-frame X and Z divided by the feature size (default 6 km), minus the
  displacement in cells. Lattice values are Chris Wellons' lowbias32 hash of
  the wrapped cell and octave, using its top 24 bits. Three octaves of
  quintic-faded value noise add with frequencies 1, 2, 4 and weights 1, ½,
  ¼, each periodic every 64 · 2^k cells. A logistic remap with scale 0.092
  makes the normalized sum `n` close to uniform, `u = 1 / (1 + e^((0.5 − n)/0.092))`,
  with a CDF error of at most 0.02. The coverage density is
  `w = clamp((u − (1 − c(1 + e))) / e, 0, 1)` with transition width
  `e = 0.15`. Zero coverage is omitted at packing and draws the clear sky
  exactly. Full coverage gives `w = 1` everywhere. The half-density contour
  encloses about `c` of the area, within `e/2`.
- **Cloud type.** A column of density `w` reaches the height fraction
  `H = lerp(1, w, type)` of the slab. Density thins out over 10% of the
  thickness above it, so the factor is `w · clamp((H − h)/0.1 + 1, 0, 1)`
  for the height fraction `h`. Stratiform cloud fills the slab wherever it
  has coverage. Cumuliform cloud keeps thin columns low and lets dense ones
  reach the top. Full coverage is exactly the homogeneous layer for any type.
- **Fine detail.** Climate-driven layers multiply the vertical profile
  `b` by `1 − 0.125 · noise · (1 − b)`. The noise uses trilinear filtering
  of eight lowbias32 values in a periodic 16³ lattice, eight cells per
  feature in all three dimensions. Height is altitude above the curved base.
  This removes at most 1/32 of unit density before regional scaling.
  It leaves clear and fully dense points unchanged, so only those samples
  can skip the detail calculation. No interval becomes eligible for a
  longer step. Manual weather defaults to zero erosion.
- **Wind.** The weather simulation sums the cloud wind over its fixed ticks
  in integer codes ([World wind](../modules/gameplay/weather.md#world-wind)),
  and Play projects that displacement onto the layer's X and Z axes. Each
  fixed tick uses the wind of the tick it leaves, so changing or reversing
  wind, a schedule loop or a loaded save moves the map without a jump. Gusts
  and wind sources do not move it. The renderer
  reduces the displacement modulo the map's 64-cell period in binary64
  before converting it to float32 cells, so long sessions keep full
  precision. The Editor shows displacement zero.
- **Transport.** The view march is the homogeneous one with the factor
  applied to extinction and scattering, including the two-stream field.
  Sunlight toward each step takes the mean factor of three midpoint samples
  along the path toward the Sun. It is exact for a field that is constant
  along that path, such as a stratiform column under a zenith Sun. A view
  ray's steps grow with the distance from the camera: each is the longer of
  a thirty-second of the feature size and a thirty-second of its distance,
  but no longer than a thirty-second of a short path, up to 256 steps, the
  last of which reaches the end of a longer path. A near cloud is therefore
  sampled alike however far the path runs on behind it. From inside the slab
  a grazing ray crosses over 100 km of it, and the far deck beyond the
  horizon lies below the near clouds' bases. Steps of a fixed share of that
  path would be several hundred metres long even beside the camera, so the
  near clouds' silhouettes and faces would change with the clouds behind
  them. A climate's cloud is opaque within about a hundred metres, and one
  sample per step would light each pixel from a different depth inside it,
  which reads as grain. The march therefore works in two levels, after
  Schneider and Vos's long steps until a sample finds a cloud. A step whose
  sample, or a neighbour's, lies in a cloud is marched in parts of half a
  mean free path at the densest of those samples and the previous part's, or
  at an eighth of full extinction where that is thinner. A ray marches at
  most 128 parts in all; the last part takes the rest of its step, and any
  later such step is one part. Parts of a fixed length would spend that
  budget in the thin edges of the clouds in front, and the clouds behind
  them would turn grainy again. A step whose three samples lie in clear air
  adds nothing. The march stops once the transmittance falls below a
  thousandth and counts the rest of the piece as opaque. The Sun's disk is
  about 10⁴ times brighter than the sky, so the thousandth left would show
  it through a cloud whose true transmittance is far smaller. A validation
  step count or a test field turns these refinements off. The march then
  takes uniform steps: the validation count, or else 32 or enough that none
  is longer than an eighth of the feature size, up to 128. Each view ray
  places its samples at one hashed position within its steps and parts
  instead of their midpoints. The position is lowbias32 of the direction's
  bits, so a frame is deterministic. Where steps are still long, they would
  otherwise cut the map into contour bands; the hash turns them into fine
  grain.
- **Limits.** All columns share the reference base, thickness, water content
  and wind. A small region between grid samples can be absent from the sky.
  Sky lighting uses mean cover. The grid approximates regional variation
  on a bounded budget and does not reproduce every local reading.

#### Cloud detail comparison

Use the non-temporal linear export with a fixed camera and exposure. Require
byte equality between full detail and the pointwise shortcut on each device,
including after wind reversal. An empty map must reproduce the disabled
layer. Compare the half-density footprint and the mean profile at each
height with detail off and on. Limit changed half-density classifications
to 2% of the sampled columns. Allow at most 1/32 absolute density loss
at unit scale, no gain and no change in the positive support. Compare
adjacent equal-cover samples across the stratiform to cumuliform transition.
For the grazing control in [#1706](https://github.com/The-Ludus-Project/Ludus/issues/1706),
require the 65,536 and 131,072 midpoint transmissions to agree within 0.00001.
Allow 0.025 absolute error in each of transmission and linear radiance against
the same hashed probes, separately from the march error against the converged
integral. Reject any reduction that misses the feature. For matched Vulkan and
WebGPU frames allow mean absolute RGB error of two 8-bit codes. The hash of
the view direction bits can differ between shader compilers, so also inspect
the spatial error and report the maximum.

The binary64 section spans eight feature widths at Z = 0.75 features.
Coverage is 0.5. Type rises from zero to one over 2,048 columns. The 33
height samples include the base and top of an 800 m layer. At 0, 25 and
50 seconds (10 m/s east, then west), erosion changed the half-density
classification of 13, 10 and 13 columns. The largest point loss was
0.03047 and the largest mean loss at any height was 0.00224 or less.
Positive support was unchanged. The returning profile matched exactly.

The grazing calculation starts at (−6000, base + 100, 16000) m, runs
32 km along local +X and uses 0.1 stratiform cover, 6 km features and
0.004 m⁻¹ extinction. The first two columns of transmission estimates
use offset 0.9375754. The reference uses 131,072 midpoints. Halving that
reference count changed transmission by less than 0.000000003. The last
two columns separate the 32-probe quadrature error in transmission from
the radiance error for constant incident radiance 0.5 and unit albedo.

| Travel (m) | Erosion | T, 16 | T, 32 | T, reference | ΔT, 32 | ΔL, 32 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 0 | 0 | 1.00000 | 0.41503 | 0.38959 | +0.02544 | −0.01272 |
| 250 | 0 | 0.43872 | 0.43401 | 0.37255 | +0.06146 | −0.03073 |
| 0 | 0.125 | 1.00000 | 0.42461 | 0.40287 | +0.02174 | −0.01087 |
| 250 | 0.125 | 0.45706 | 0.44642 | 0.38622 | +0.06021 | −0.03010 |

The 16-probe candidate misses every occupied sample at the initial
position, with or without erosion. Keep the existing view march. The
32-probe control also has measurable quadrature error and cannot stand
in for the midpoint reference.

The weather tests are `[cloud-layer]` renderer tests and the `[clouds]`
weather and player tests. A layer with no coverage must match the clear frame
byte for byte. A layer with full coverage must match the homogeneous layer for
three cloud types at an arbitrary displacement within one readback code per
pixel, which covers the hashed sample positions and the curvature. With a
zenith Sun and a nadir view from above the layer, which keeps the saturated
solar disk out of the probed pixel, partial stratiform coverage must match a homogeneous layer whose density comes
from an independent binary64 evaluation of the map, within one readback code. A
map carried by the wind must match a still map seen from a camera moved the
opposite way. A whole period of travel must draw the same frame. The player
tests check the schedule, a wind reversal returning the map to zero and
whole-tick accumulation.

#### Weather replay measurements

Build `tests/sdk_consumer/cloud_weather` with CMake against the installed
native or browser SDK, using the shader tools from that SDK build. Run
`cloud_weather` in a writable directory. The optional
`-DLUDUS_CLOUD_FULL_HD=ON` selects 1920 × 1080 on the native build.
For WebGPU, install the pinned runner with `npm ci` in
`tools/web-browser-tests`, set `CHROME` to the physical browser executable
and run
`node tests/sdk_consumer/cloud_weather/measure.mjs <web-build> <output> <native-320-directory>`.
The runner serves the build on loopback, rejects a fallback adapter and
compares the linear readbacks. WebGPU frame timings come from the RHI.
The browser probe adds render-pass timestamp queries and resolves them
after the frame submission.

The installed consumer decodes the cooked Default graph with ToneMap and
Antialias disabled. It mounts the golden climate with the first-person
player and freezes the initial tick's weather while the simulation integrates
two wind overrides. Travel is 100 seconds at (−8, −4) m/s in World XZ and
200 seconds at (4, 2) m/s. The regional control holds coverage at 0.5 on
both sides of a stratiform to cumuliform boundary. The probe also reads
a layer from inside, looks toward the horizon at sunset, rejects an invalid
type, supersedes a pending resize and restores the original dimensions.
The explicit clear-sky mode disables clouds on a view copy, reports how to
restore them and reproduces the clear image. The cooked Forward graph has
no Atmosphere sky. It reports the missing layer and reproduces its ordinary
cloud-disabled background. Both keep the original climate available.

The grazing probe uses a 256 × 128 viewport and a projection with exact
binary scales. A tiny residual transverse direction changes the hash of
every step, even if the eye and target look aligned. A green emissive plane
clips the ray. Green divided by clear green gives T. Constant red incident
radiance of 0.5 with no Sun isolates scattered L. On Vulkan the 16-probe
readback gave (T, L) = (1, 0). At 32 probes the corresponding values were
(0.41566, 0.29412) without erosion, (0.42169, 0.28627) with erosion and
(0.44578, 0.27843) after 250 m of travel. The full and gated images agreed
byte for byte. The reversal reproduced the starting image.
At 16 probes with erosion, the axial pixel still missed at rest and read
(0.45783, 0.27059) after travel.

![Cloud replay from the installed native and WebGPU packages](../assets/renderer/cloud-weather.png)

Vulkan is on the left and WebGPU on the right. The first row shows the
clear sky and initial weather from below. The middle row shows equal
coverage with differing types before and after wind travel. The final
row looks down on the regional layer and toward the horizon at sunset.
Only the standard sRGB display encoding was applied to these 320 × 180
linear exports. The broad flat bases and visible grain are limits of this
single-layer model.

**Selected World viewport.** The Editor test
`The selected World viewport renders its authored Atmosphere entity`
uses the same golden climate. It waits for the sampled map and presented
revision, previews noon with the authored Earth Sun and holds the camera
fixed. Emptying the map or shifting the field by (−800, −400) m in
World XZ changed the image. Returning the displacement to zero recovered
the original pixels. The test also navigates inside and above the layer.
Set `LUDUS_EDITOR_CLOUD_CAPTURE` to an existing directory to save the
three presented views. These Vulkan captures use the offscreen Qt test
window and the live project graph.

| Looking up from below | Looking down from above |
| --- | --- |
| ![World viewport below the layer](../assets/renderer/cloud-world-below.png) | ![World viewport above the layer](../assets/renderer/cloud-world-above.png) |

**Native Vulkan.** Intel UHD Graphics 620 (WHL GT2), Mesa 26.2.4, Ubuntu
26.04.1, Clang 23 development build. A fixed tick including extraction
cost 0.0077 ms p95 over 1,000 ticks. Each row uses one published warm-up
and the nearest-rank p95 of 20 GPU timestamp samples. The lighting pass
includes the view march. The frame includes the cloud-shadow pass.
Readback and presentation are outside this interval. Runs shared this
laptop with compilation, so the numbers describe this device and load.

| View | Lighting p95 (ms) | Frame p95 (ms) | Peak resident bytes |
| --- | ---: | ---: | ---: |
| 1080p clear | 5.76 | 13.40 | 335,769,600 |
| 1080p weather without erosion | 243.35 | 262.85 | 333,668,352 |
| 1080p weather with every detail evaluation | 331.31 | 357.14 | 333,668,352 |
| 1080p weather with pointwise gating | 256.29 | 274.45 | 335,769,600 |
| 320 × 180 clear | 0.58 | 0.72 | 122,540,032 |
| 320 × 180 weather without erosion | 9.61 | 47.06 | 122,540,032 |
| 320 × 180 weather with every detail evaluation | 13.27 | 50.77 | 122,540,032 |
| 320 × 180 weather with pointwise gating | 10.02 | 32.09 | 122,540,032 |
| Grazing, 16 probes without erosion | 24.43 | 36.28 | 127,860,736 |
| Grazing, 16 probes with erosion | 21.64 | 39.17 | 127,860,736 |
| Grazing, 32 probes without erosion | 27.08 | 42.76 | 127,860,736 |
| Grazing, 32 probes with every detail evaluation | 25.19 | 45.21 | 127,860,736 |
| Grazing, 32 probes with pointwise gating | 23.44 | 38.86 | 127,860,736 |

The driver totals sample Linux i915 `drm-resident-*` in the replay's
`/proc/<pid>/fdinfo` about every 10 ms, counting each DRM client once
between successive exports. They include other allocations on the same
clients. RHI logical bytes were constant across the four 1080p cases
(100,067,244) and the four 320 × 180 cases (11,363,244). The peak Vulkan
allocator blocks were 301,989,888 and 100,663,296 bytes respectively.

**Reduced WebGPU.** Chrome 159.0.8154.112 on the same laptop reported
Intel gen-9, no fallback adapter, and timestamp queries on the selected
device. Weather plus extraction measured 0.10 ms p95 at browser clock
precision. All 33 linear RGB exports matched Vulkan byte for byte, including
the horizon, resized, failed and restored views. The last render pass of
the linear graph is the lighting resolve. Each row includes 20 frame and
render-pass timestamp pairs. The separate WebGPU timestamps are an
instrumentation probe, not evidence for the RHI per-pass API.

| View | Lighting p95 (ms) | Frame p95 (ms) | Peak resident bytes |
| --- | ---: | ---: | ---: |
| 320 × 180 clear | 0.37 | 0.44 | 75,714,560 |
| 320 × 180 weather without erosion | 9.42 | 26.80 | 113,762,304 |
| 320 × 180 weather with every detail evaluation | 12.55 | 34.58 | 105,357,312 |
| 320 × 180 weather with pointwise gating | 10.14 | 26.32 | 96,985,088 |
| Grazing, 16 probes without erosion | 14.65 | 29.96 | 203,390,976 |
| Grazing, 16 probes with erosion | 14.65 | 32.53 | 290,639,872 |
| Grazing, 32 probes without erosion | 22.17 | 39.27 | 220,733,440 |
| Grazing, 32 probes with every detail evaluation | 23.51 | 42.79 | 237,936,640 |
| Grazing, 32 probes with pointwise gating | 20.01 | 36.68 | 255,422,464 |
| Grazing, 128 × 64, gated | 9.25 | 23.14 | 343,076,864 |

The browser totals count the launcher's Chrome process tree by DRM
client between the first and last timed submissions of each view. The
browser retained resources across views. The entire run peaked at
351,936,512 bytes. These totals include browser and measurement resources.
The RHI reported the same logical bytes as Vulkan at 320 × 180. They do
not measure an allocation difference attributable to detail.

The 1080p lighting p95 difference for detail was 12.94 ms with gating
and 87.96 ms with every evaluation. Even removing all detail left the
base march far above the proposed 2.5 ms incremental target, including
at 320 × 180. Changing how detail is stored cannot make that base fit.
This profile keeps the full march, uses no texture for erosion and
allocates no temporal history. The measurements do not qualify 60 Hz
on this adapter. A consumer can use the reported clear-sky mode or
the Forward background when it cannot afford this profile. The sunset
comparison tests consistency across renderers. It supplies no independent
low-Sun multiple-scattering error measurement. The separate transport
study is tracked in [#1847](https://github.com/The-Ludus-Project/Ludus/issues/1847).

#### Fast reveal and foreground depth

Set `CLOUD_HISTORY=1` for the browser replay to write the optional
`history.json` alongside `report.json`. The standalone compute experiment
uses the exported green ratios before tone mapping. It admits only the
30,688 rays that hit the emissive backdrop. A 128 × 64 march reproduces
every even pixel of the 256 × 128 full-step reference. The four pixels in
a tile share that one ray. The control uses the current sample alone.
The history trial mixes in half the previous estimate only at the same
depth class and within 1/16 transmission of the current estimate. It
discards history at startup and on a cut. Neither version traces extra rays.

With lighting fixed, move the field 1,750 m across the ray to expose a
clear gap, hold, reverse, hold and cut to a 180° roll. This is a
discontinuity stress test. The movement is much faster than ordinary wind.
The following errors are absolute differences in transmission. Missing
cloud is the positive part of estimated minus reference T. False haze is
the negative part in magnitude. Both are averaged over all admitted pixels.

| Frame | Mean error without history | Mean error with history | Missing cloud with history | False haze with history | Rejected pixels |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold start | 0.02531 | 0.02531 | 0.01207 | 0.01324 | 30,688 |
| Reveal | 0.04597 | 0.05306 | 0.02288 | 0.03018 | 17,828 |
| Hold | 0.04597 | 0.04948 | 0.02280 | 0.02668 | 48 |
| Reversal | 0.02531 | 0.02821 | 0.01609 | 0.01212 | 17,828 |
| Cut | 0.02531 | 0.02531 | 0.01207 | 0.01324 | 30,688 |

Of 5,713 pixels going from T below 0.9 to exactly clear, mean residual
haze was 0.01955 without history and 0.01958 with it. On reversal both
trials restored density immediately at 5,699 pixels. The other 14 still
missed on the next frame. The fixed sampling pattern keeps missing them.

For the depth control, keep the cloud stationary and pan a one-pixel
opaque strip across columns 128 through 131 and back. The strip clips
before cloud entry (T = 1), imposed on the exported rays. Each move
uncovers 128 pixels. Twice on the return, all 128 lack a compatible
current sample in their tile. They stay clear until a compatible ray
returns one frame later. On the final return the gap persists if held.
Across the pan, both methods gave 0.01199–0.01364 missing cloud and
0.01311–0.01316 false haze. The depth check rejected 304–432 pixels
per moving frame.

After a warm-up, the browser ran each seven-frame sequence 20 times.
With and without history, pair each reconstruction timestamp with the
corresponding reduced lighting sample by repeat number. The p95 of these
sums estimates GPU work including reconstruction. The two passes ran
separately, so this excludes synchronization and transfer latency.

| Sequence | Reconstruction p95 alone, off / on (ms) | Lighting plus reconstruction p95, off / on (ms) |
| --- | ---: | ---: |
| Wind and cut | 0.061 / 0.132 | 9.285 / 9.360 |
| Depth | 0.064 / 0.132 | 9.315 / 9.376 |

Reject this reconstruction. It adds error at the reveal, cannot restore
a missing depth class and already exceeds the proposed target in a small
view. The Editor and Play keep no cloud history.

### Cloud shadows on the direct Sun

The cloud layer attenuates the Atmosphere's linked Sun on lit surfaces
([#1708](https://github.com/The-Ludus-Project/Ludus/issues/1708)). The first
slice marched the light ray at every lit pixel, the design's non-temporal
comparison path. The resolve now reads a bounded cloud shadow map instead, and
the per-pixel march remains as the map's texel function and its reference.

- **Where it applies.** `EvaluateAtmosphereDirectLight` gives the matched
  direct Sun's illuminance at a receiver. It is the only place the clustered
  deferred resolve, its skin resolve and the LUSL lit recipes take the Sun's
  colour. It multiplies three visibility terms once each: the solar
  illuminance, the air's transmittance table toward the Sun, and the cloud
  layer's transmittance. Geometric shadowing stays with the light's shadow
  map. The Atmosphere's Moon takes the same function
  ([Moonlight](#moonlight-through-the-air-and-clouds)). Other directional
  lights, local lights, the sky's diffuse light and the specular environment
  are unchanged. The solar disk still follows the view ray. The World viewport
  and the SDK player draw the same graph, so both show the shadow.
- **Light-ray transmittance.** `ComputeCloudLayerSunTransmittance` defines the
  shadow. The receiver's world position moves into the layer frame, anchored at
  the view's camera like the drawn layer. The ray toward the Sun is clipped to
  the layer exactly as a view ray is: the footprint box and the flat
  or curved faces. The optical depth uses the drawn layer's density rule: the
  extinction at the ray's entry, split at a test field's plane, times the
  mean of the selected density profile and the edge fade at the crossed
  part's midpoint. Inside the cloud the Sun term uses three midpoint
  samples for the weather map or the compact profile. A receiver's light ray
  can cross the whole layer, often a kilometre or more slanted, where the
  weather map's finest octave changes several times. It takes 16 midpoint
  samples of either profile.
- **Cloud shadow map.** `AtmosphereCloudShadowMain`
  (`renderer_atmosphere_cloud_shadow`) draws a 512 × 512 map with 100 m texels.
  Each texel holds the light-ray transmittance from just below the base, flat
  or curved, under the texel's centre. A receiver below the base whose light
  ray enters through the base sees exactly that transmittance at its entry
  point. The map is anchored in the layer frame and centred on the view's
  camera, snapped to whole texels (`GetCloudShadowMapCorner`), so its texels
  stay put under a moving camera. The map pass and the resolve derive the
  anchor from the same layer uniform. The map occupies rows 64 to 575 of the
  transmittance table's texture, below the table. Every pass that reads the
  table can therefore read the map without another binding: the resolve's
  sixteen raster slots are all in use. The texture grows from 256 × 64 to
  512 × 576 RGBA16F, adding 2.2 MiB once per renderer.
- **Declared receivers, update and fallback.** `SampleCloudShadowMap` serves
  three cases:
  - **Missing the layer.** A light ray that misses the layer transmits
    everything, so receivers above the layer or beside the footprint are
    exact.
  - **Inside the map.** A receiver below the base whose ray enters through the
    base within the map, about 25.6 km around the camera, reads it bilinearly
    at the entry point.
  - **Anywhere else.** Inside the layer, or entering beyond the map, the
    receiver takes the low-frequency mean-cover estimate of
    [Light under clouds](#light-under-clouds) over the span above it. That
    estimate is exact for a homogeneous layer covering the light ray.

  The table passes draw the map again every frame the view has a layer, before
  the resolve reads it. It therefore follows the wind and each climate tick at
  once, and has no history to age or stale generation to admit. Without a
  layer (none authored, zero coverage, or an orthographic or orbital view) the
  map is not drawn and the transmittance is exactly one.
- **Skin resolve.** The skin-lit atmosphere resolve keeps the per-pixel light
  ray. On Apple M5 the Metal compiler service failed on every retry building
  that resolve with any version of the map lookup, even one reduced to the
  layer clip and a constant. It builds the resolve with the exact march.
  Skin covers a small share of pixels.
- **Cost.** The per-pixel march on a sunlit ground filling a 1080p view cost
  about 5 ms of GPU frame time on Apple M5. Halving its samples saved under
  1 ms, so most of that cost came from the march's code in the resolve, not
  its samples. The map replaces it with one bilinear read, plus a pass
  over 512 × 512 texels per frame. An interleaved A/B under a host load of 16
  to 53 measured what a weather layer added to that view, including its
  environment light and haze. With the per-pixel march it added 10.6 and
  11.1 ms. With the map it added 1.1, 1.7, 3.2 and 3.8 ms.
- **Limits.** The shadow darkens only the direct Sun. Light from the cloud
  base reaches surfaces through the environment
  ([Light under clouds](#light-under-clouds)). Bilinear texels of 100 m
  smooth the map's detail below about 200 m, well under the weather map's
  6 km features. Beyond the map the mean-cover estimate places no gaps.

The `[cloud-shadow]` renderer test lights a grey receiver below the layer with
a linked red Sun and an unlinked green control light from the same direction.
The receiver's red radiance minus its sky-only radiance must equal the clear
Sun's direct term times an independent binary64 transmittance, within 1.5
readback codes plus a stated fraction of the direct term. The cases are:

- an empty layer, which must reproduce the clear frame byte for byte;
- a thick homogeneous layer under a 30° Sun, `e^−2`;
- a 6° Sun through 5 km of thinner cloud, `e^−1`;
- a receiver whose light ray leaves through the footprint's side halfway up;
- a 1.7° Sun whose ray enters the base about 33 km away, beyond the map, where
  the mean-cover fallback must equal the exact light ray of a wide homogeneous
  layer;
- two wind displacements of a stratiform weather map, against a 1024-step
  march of the map along the light ray.

Every case below the base now reads the map, so the homogeneous cases bound
its bilinear error by 1% of the direct term and the weather cases by 0.5%.
The second weather displacement is drawn in the next frame, which proves the
map is redrawn. The green control must not change. Moving the camera along
its view re-anchors the layer frame and the map without moving the shadow. The cloud also changes
the receiver's sky light, so each case draws its sky-only frame under the same
layer, and the tolerance is two readback codes.

### Moonlight through the air and clouds

The Atmosphere's Moon reaches lit surfaces through the same air and cloud as
the Sun ([#3666](https://github.com/The-Ludus-Project/Ludus/issues/3666)).
Before, only the Sun's light was replaced, so a full overcast at night still
left the ground in full moonlight.

- **Description.** `AtmosphereDescription::MoonSourceId` names the scene's
  directional Moon light and `LunarIlluminance` its illuminance above the air.
  The Moon's direction is `Celestial.DirectionToMoonWorld`, which also places
  its disk. The World extraction and Time-lapse take them from Atmosphere →
  Moon: an Earth Moon's boundary illuminance, or a static Moon's authored
  illuminance, as for the Sun. Play's day–night cycle updates them each tick,
  and the playable snapshot carries them for a fixed sky. A Moon switched off
  in the viewport's Lights list drops out with its light.
- **Where it applies.** The resolves call `EvaluateAtmosphereDirectLight` for
  the Moon's light with its lunar illuminance and direction, exactly as for
  the Sun. The air's transmittance table applies per receiver, and the light
  is zero below the receiver's horizon. The Moon light's own colour, the
  Celestial drivers' sea-level estimate, is ignored there.
- **Which body the map follows.** One cloud shadow map serves both bodies.
  It follows the Sun unless the Sun is below the camera's geometric horizon
  and the Moon is above it (`TryPackCloudLayer`, the layer uniform's
  `ShadowWorld` row). At night the Sun sends the view's neighbourhood no direct
  light, so the Moon takes the map at no extra cost and its shadows move with
  the weather. The other body takes the map's mean-cover estimate, exact under
  a homogeneous deck. A daytime Moon is a few millionths of the Sun's
  light, and only a receiver on high ground could still see a Sun below the
  camera's horizon. A second map would cost another 512 × 512 pass each frame
  and 2 MiB of texture; a per-pixel march for the Moon would bring back the
  5 ms march the map replaced. The skin resolve marches both bodies'
  light rays exactly, as before.
- **The clouds themselves.** At night the cloud layer scatters the Moon's
  light as it scatters the Sun's. Without this, a night layer was lit only by
  the Sun below the horizon and drew as a black shape against the stars.
  `TryPackCloudLayer` writes the Moon's direction and `LunarIlluminance` into
  the layer uniform's `MoonWorld` and `LunarIlluminance` rows when the World
  has an Atmosphere Moon with illuminance and the Sun is below the camera's
  geometric horizon. The sky display and the deferred resolves read those
  rows through the same uniform, so both draw moonlit clouds. Each view-march
  sample then evaluates the Moon with `EvaluateCloudLayerLight`, the same code
  the Sun uses: single scattering over a 3-step light march through the
  layer, the slab's two-stream multiply scattered light, and the air's
  transmittance toward the Moon, zero below the sample's horizon. In
  twilight both bodies light the layer, and the light march runs twice per
  sample. By day the rows stay zero: the Moon's few millionths of the Sun's
  light are left out, so a daytime layer keeps its cost and its pixels.
- **Moonlit air.** The same two rows stay available on clear nights, even
  with the cloud layer and the visible lunar disk off. When the Sun drops
  below the camera's geometric horizon and the linked Moon has positive
  illuminance, the sky pass draws a second 192 × 128 region below the Sun's
  in the same texture. It uses the Moon's zenith angle and the same density,
  phase functions, atmospheric transmittance and weather shade as the solar
  region. Only the Sun contributes higher scattering orders. Each sample
  tests its own horizon, so the Moon can still light high air after moonset.
  Daytime and moonless views allocate and sample only the solar region.
- **Sky and haze.** The display samples each region at the view's azimuth
  relative to that light, multiplies by its RGB illuminance and adds the
  two radiances. The sky table stores radiance per unit illuminance, so a
  brightness change reuses it. The deferred lighting environment depends
  on both brightness and direction. Diffuse skylight and reflections see
  the combined sky. Aerial perspective integrates moonlight only as far as
  the surface or cloud entry. Both lights share the same view transmittance,
  applied once. Orbital views integrate the shell crossing directly.
  The incident sky approximation inside the cloud march remains solar.
- **Reference captures.** Reference captures and ray graphs omit the layer.
  Their light lists replace the Moon's light with
  `ResolveAtmosphereMoonIlluminance`, the lunar illuminance through the air
  at the observer, as they do for the Sun. CPU and GPU reference transport
  read the same list.

These Vulkan frames keep the stars, lunar disk, camera and exposure fixed.
The Sun is directly below the observer. The comparison uses an enlarged
0.018 radian lunar radius and 8 lux per channel to make the scattered light
visible in an unscaled RGBA8 readback.

| Before, disk only (`MoonSourceId = 0`) | After, linked Moon |
| --- | --- |
| ![Bright Moon against the dark sky](../assets/renderer/moon-disk-only.png) | ![Scattered light around the Moon and along the horizon](../assets/renderer/moonlit-air.png) |

The `[moonlight]` test isolates the air with no disk, stars, clouds or
direct lights. It compares the clear sky and the haze over 10 km against
independent binary64 single scattering in each channel, then checks diffuse
skylight, a dark Moon and daytime equality. The night scene in the LUSL
and Slang comparison includes both the lunar disk and scattered light.

The `[cloud-shadow]` Moon test lights the same grey receiver with a linked red
Moon 30° up and an unlinked green control light. Under a full deck at night
its red radiance must equal the sky-only radiance plus the clear Moon's direct
term times `e^(−τ/μ)`. Two wind displacements of a weather deck at night must
match a 1024-step march of the map along the Moon's ray, which the mean-cover
estimate cannot. A daytime Moon under a homogeneous deck must match its exact
light ray through the fallback. The linked Moon must arrive dimmer than the
same light unlinked, and the green control must not change. CPU tests check
that the resolved Moon equals the resolved Sun at the same elevation and
illuminance, and the Editor and player tests check the source plumbing.

The `[cloud-layer]` moonlit-cloud test puts the Sun at the nadir and the Moon
where the composition test's daytime Sun stands, 45° up. It probes the zenith
and an oblique view in the sky display, and a 30 km horizon view in front of
a black surface beyond the layer, which the deferred resolve composes. Each
probe's central pixel must match the composition test's binary64 reference
with the Moon's direction and illuminance in place of the Sun's, within the
same tolerance. Each must also exceed the same layer without its Moon by 20
codes. By day the same Moon must leave the frame byte-identical to the
Moon-free frame. A CPU test checks that `TryPackCloudLayer` fills the Moon
rows at night and in twilight, and leaves them zero by day, without a Moon
or with a dark one.

### Light under clouds

Once the cloud blocks the direct Sun, the clear sky's diffuse light would leave
an overcast scene dark blue instead of soft grey. The environment that lights
surfaces therefore sees the cloud too
([#2726](https://github.com/The-Ludus-Project/Ludus/issues/2726)). This is the
design's low-frequency update from the same sky and cloud radiance, and it
declares the first profile's approximation for clear-air incident scattering
under clouds.

- **One place.** `SampleAtmosphereEnvironment` returns the environment's
  radiance from a direction. The cosine quadrature of diffuse sky light, the
  reduced-resolution sky visibility pass and the specular reflection lobe all
  read it, so they stay consistent. The sky draw and aerial perspective keep
  their own per-pixel cloud composition and do not read it, so nothing counts
  the cloud twice. Without a layer the function returns the sky-view table
  unchanged.
- **Model.** The environment is seen from the view's camera, like the sky-view
  table. Environment light is low frequency, so the layer counts at its mean
  cover `c`: one for a homogeneous layer, the weather coverage otherwise. It
  does not use the map at each point. A direction with cosine `u` to the
  layer's up crosses `L = span / |u|`, where `span` is the layer's height range
  on that side of the camera. The footprint's edges and the curvature are
  ignored: they only change near-horizon paths, which cross opaque cloud
  either way. The clear sky shows through the
  fraction `T = 1 − c(1 − e^(−σL))`. The rest shows the deck's radiance from
  the same conservative two-stream solution as the cloud's multiply scattered
  light, with `k = 1 − g`, `τ = σ · thickness`, `μ0` the Sun's cosine to the
  layer's up and `N = μ0 / (1 + kτ)`. Looking up, the base sends the light the
  deck transmitted diffusely, `(N − μ0 e^(−τ/μ0)) / π`. Looking down, the top
  sends the light it reflected, `N k τ / π`. Both scale with the solar
  illuminance through the air down to the layer's middle height. The direction
  composes as `T · sky + (1 − T) · L_cloud`.
- **Cost.** `PrepareAtmosphereEnvironment` evaluates once per pixel what every
  direction shares: the layer's uniform, the solar illuminance at the layer
  (one transmittance-table sample) and both deck radiances. Each environment
  direction then costs a division and an exponential. On Apple M5 at
  1920 × 1080, the `cloud_shadow_ground` A/B under a host load near 30 measured
  the cloud shadow and environment together at +6.6 and +6.9 ms. With the
  environment term disabled it measured +7.4 and +8.8 ms, so the environment
  adds no measurable time. A first version that clipped each direction to the
  curved layer and sampled the table per direction added about 8 ms.
- **Limits.** Partial cover mixes clear sky and cloud in proportion; it does
  not place the gaps the map draws. The air's own haze is shaded separately
  ([Haze under clouds](#haze-under-clouds)). Inside the layer the base or top radiance
  stands in for the cloud's own field. Skylight onto the deck, the ground's
  reflection and a sunlit deck's change under the planet's shadow are not
  modelled. The ground half of the environment still comes from the clear
  sky's table.

The `[cloud-environment]` renderer test looks straight down at a grey,
upward-facing receiver with no direct light, so the frame is the
environment's horizontal irradiance times one scale for every channel. The
clear frame's blue channel calibrates that scale against an independent
binary64 hemisphere quadrature. The quadrature uses 256 × 64 directions of
equal projected solid angle, the CPU sky tables, the exact ray clip of the
flat slab or curved shell (so it also bounds the span-over-cosine
approximation), and the Sun's air transmittance by quadrature. With
a thick homogeneous deck and with half weather coverage, every channel must
match within 1.5 readback codes plus 2%. An empty layer must reproduce the
clear frame byte for byte. On Apple M5 Metal the largest difference was 0.53
codes.

### Haze under clouds

The clear air between the camera and distant ground, and the sky's own
haze, scattered full sunlight under an overcast. Far mountains stayed blue
and the horizon stayed bright. A weather layer now shades the air's
in-scattering with the same inputs the environment light uses
([#2738](https://github.com/The-Ludus-Project/Ludus/issues/2738)).

- **Model.** `IntegrateShadedAtmosphere` is the transport library's air
  integration with an `AtmosphereCloudShade`: a horizontally homogeneous deck
  at its mean cover `c`, from `PrepareAtmosphereCloudShade`. At an air step of
  altitude `a` and solar cosine `μ`, the deck's span above the step is
  `clamp(top − max(a, base), 0, thickness)`. The step's single- and
  multiple-scattered sunlight keeps the share
  `S = 1 − c(1 − e^(−σ · span / μ))`. Below the base the air also scatters the
  base's two-stream radiance from the upper hemisphere,
  `σs · c · L_base / 2` (half the sphere of an isotropic source), lit by the
  Sun through the air down to the layer's middle height. `IntegrateAtmosphere`
  is the same integration without a shade, so other callers are unchanged.
- **Where it applies.** The aerial perspective in front of surfaces in the
  deferred and skin resolves, the sky-view table, and the sky draw's air
  segment in front of the cloud all use it. The sky's composition
  `L_air + T_air · L_cloud + T_cloud · (C − L_air)` therefore subtracts air
  shaded the same way. The model depends only on altitude and the light direction, like
  the sky-view table's parametrization. The cached table's key holds the
  shade's inputs: whether a weather layer is drawn, its extinction, base and
  top, phase asymmetry and coverage threshold, and each active light's cosine to
  the layer's up. A coverage change redraws it; wind displacement does not.
- **Scope.** Only a weather layer, the World's clouds, shades the air. The
  homogeneous validation slab leaves it clear, so the analytic transport tests
  of [Controlled cloud layer](#controlled-cloud-layer) keep their clear-air
  reference. The multiple-scattering table, orbital views and every frame
  without a weather layer are byte-identical.
- **Cost.** Each air step adds one exponential, and the sky-view table is
  redrawn only when the shade's inputs change. The 1080p `cloud_shadow_ground`
  A/B with shadow, environment and haze together measured +7.1 and +7.4 ms
  under a host load near 17. Without the haze it measured +6.6 and +6.9 ms
  under a load near 30, so the haze adds at most about half a millisecond.
- **Limits.** The shade ignores the map's gaps and the footprint, so there are
  no light shafts, and air outside a small footprint is shaded as if under the
  deck. Air above the deck takes no light reflected from its top. The planet's
  shadow on the deck is the transmittance table's.

The `[cloud-haze]` renderer test places the camera inside a thick deck's height
range, outside its footprint, looking away from it. It looks at a black metal
surface 20 km away, which reflects nothing, and at the sky just above it.
Nearly all the air either view reaches lies below the deck's top, where its
span is opaque toward the Sun, and above its base. So the haze and the sky
must be the clear frame times `1 − c`, within 1.5 readback codes plus 3%, at
two coverages; the largest difference was 0.75 codes. The second coverage
also proves the table's key redraws it. The validation slab must leave the
frame byte-identical, and a wind displacement must not change it. Below a
1 km deck the haze and sky must exceed the shaded share
`S · clear` by more than the readback rounding: the base's light measured 20
to 30 codes.

### Auroral curtains

`AtmosphereDescription::Aurora` is an opt-in emission field for the native
clustered deferred renderer. A folded arc and a fainter companion extend
between 100 and 300 km above the Earth sphere. The Atmosphere entity sets the
tangent frame. The arcs run along its local X axis with their centres toward
local +Z. Broad creases deepen and relax at different points along the arcs.
Individual shafts pulse at seeded rates and phases along the curtain. Bright
patches gather above a sharp green lower edge, with a faint red upper trail in
the most active regions. The shape and brightness vary over a 120-second loop
independently of the Sun and celestial background. The authored brightness
scale is scene-linear nits per metre.

The renderer clips the ray to the emitting shell, each ribbon's bounds and the
first opaque hit. The planet blocks rays that hit the ground before reaching
the emitting shell. The ribbon profile is the product of a procedural
footprint and an altitude-dependent emission profile, following Lawlor and
Genetti's [Interactive Volume Rendering Aurora on the GPU](https://lawlor.cs.uaf.edu/~olawlor/papers/2010/aurora/lawlor_aurora_2010.pdf).
The height and colour choices follow the observed green and red oxygen emission
ranges described by [NASA](https://science.nasa.gov/sun/auroras/). The moving
folds follow [NOAA's aurora observations](https://www.spaceweather.gov/content/aurora-tutorial).
The renderer skips empty intervals using a conservative upper bound on the footprint's
slope, then integrates the remaining intervals with bounded midpoint steps.

The clear-air model ends at the aurora's base, so every visible sample along a
ray shares the same camera-to-top transmittance. The view integral multiplies
that transmittance by the sum of emission per metre times segment length. A
constant emitter in vacuum would therefore add its emission per metre times
visible length. The cloud pass attenuates the aurora behind it. The sky and
opaque surface resolves add the result before exposure. Zero emission skips
the layer entirely.

This profile draws the curtains from perspective views inside the clear-air
shell. For opaque geometry beyond the shell, use `ShouldLightScene` to enable
the finite-distance resolve. Forward and ray graphs report the missing World
feature. Orthographic, orbital and RT1 reference views omit the curtains.
Aurora contributes to camera rays only. Environment lighting, exposure
metering and reflections use the existing sky and lighting inputs.
[#1932](https://github.com/The-Ludus-Project/Ludus/issues/1932)
tracks the sampling and target-resolution qualification.

### Voxel cloud prototype

`AtmosphereDescription::VoxelCloud` is an opt-in prototype of one bounded,
authored 3D cloud for close-up and fly-through views
([#3064](https://github.com/The-Ludus-Project/Ludus/issues/3064)). It follows
the voxel method of Andrew Schneider's *Nubis³* (SIGGRAPH 2023 Advances):
a precomputed voxel density field, ray-marched with a distance field that
steps over empty space. The regional layer above remains the World's cloud
system and the fallback on every other profile.

**Field.** A `VoxelCloudFixture` selects a deterministic field for the
native renderer tests and benchmark. The [decision on #3064](https://github.com/The-Ludus-Project/Ludus/issues/3064)
ended the trial before World authoring or Play integration. The World
viewport and the saved snapshot used by Play and the macOS Raster World
package use the regional layer.
`VoxelCloudFixture::Cumulus` is a tower of seven overlapping puffs on a flat
base, eroded by two octaves of hashed value noise, with a one-voxel-thick
shelf near its top as the thin feature. The grid has 64 × 32 × 64 voxels.
At the default 40 m voxel the box is 2.56 × 1.28 × 2.56 km, centred on
`CenterLocal` in the Atmosphere's tangent frame, the cloud layer's frame.
Density is a dimensionless multiplier of `ExtinctionPerMetre` (inverse
metres; default 0.02 m⁻¹, a 50 m mean free path in the core), quantized to
multiples of 1/1024. The distance field stores, for every voxel centre, the
Euclidean distance in voxels to the nearest occupied centre. An exact
separable transform (Felzenszwalb and Huttenlocher) computes it, rounded down
to multiples of 1/16 and capped at 64 voxels. Both quantizations are exact
in half precision, so `BuildVoxelCloudField` gives a CPU reference the
values the GPU reads.

**Storage.** The field is an RGBA16F atlas of 512 × 256 texels: one X–Z
slice per voxel layer, eight slices per row, density in red and distance in
green. The deferred resolve has no free binding, so the atlas lives in the
transmittance table's texture below the cloud shadow map, rows 576–831.
The texture grows from 512 × 576 to 512 × 832. The program uploads the
fixture once into a separate source texture, and each view with a voxel
cloud copies it into those rows before the sky draw and the resolve
(`renderer_atmosphere_voxel_cloud_copy`), because the transmittance table's
first draw clears the whole texture. The cloud costs 2 MiB of resident
texture storage: 1 MiB of atlas rows and 1 MiB of source. *Nubis³* reports
25 MB for its 512 × 512 × 64 field.

**March.** The view ray is clipped to the box, to the first opaque surface
and to the ground or the top of the shell. It is then divided into equal
steps no longer than `StepMetres` (default 20 m), at most 256. Every sample
sits at the same hashed fraction of its step. Density is the trilinear
interpolation of the eight surrounding voxel centres, computed from `Load`s
in float32, and is zero outside the grid. At a sample with density, a
six-step march toward the Sun, with steps doubling from half a voxel,
gives the optical depth to the Sun. Three octaves of Henyey–Greenstein
single scattering then give the multiple-scattering approximation of
Wrenninge, Kulla and Lundqvist: each octave halves the weight, the optical
depth and the asymmetry. The clear sky's zenith radiance is added as
isotropic, unattenuated skylight. Sunlight reaches the box through the air
at the box centre's altitude and is zero below the horizon. Each step
applies `T_step = exp(−σΔ)` and adds `T · S · (1 − T_step)`. The march
has no early exit.

**Empty-space skipping.** `VoxelCloudMarch::DistanceField` reads the stored
distance `s` at the voxel centre nearest a sample. Trilinear density is
nonzero only within √3 voxels of an occupied centre. Every sample within
`s − |p − c| − √3` voxels of the current one is therefore provably empty, so
the march resumes at the first sample beyond that radius. A 0.001-voxel
margin covers float32 rounding of the positions. Skipped samples contribute
exactly zero, and the remaining samples keep their positions and
accumulation order. The accelerated and full-step marches therefore give the
same image. `VoxelCloudMarch::FullStep` is the comparison path.

**Composition.** The sky display and the clustered deferred resolve compose
the voxel cloud after the regional layer. They use the layer's rule: the
air in front of the cloud's entry, the cloud, then the rest of the segment.
The voxel cloud is therefore always in front of the layer. Perspective
cameras inside the shell draw it from outside or inside the box.
Orthographic and orbital views, forward and ray graphs, reference captures
and the skin resolves omit it. Its march is too large for the Metal
compiler service on the skin recipe, like the cloud shadow map's lookup.
The box is flat in the tangent frame. The cloud casts no shadow on surfaces
or on the layer, and its skylight ignores occlusion by the cloud itself.

**Declared targets.** These were set before comparing candidates, for the
fixture at 40 m voxels, 1920 × 1080 on Apple M5 Metal:

| Quantity | Target |
| --- | --- |
| Incremental p95 GPU time over the clear frame (`Deferred/Lighting`) | ≤ 2.5 ms, the environment budget under [Delivery and qualification](#delivery-and-qualification) |
| Resident storage, voxel field and distance field | ≤ 4 MiB |
| Distance-field march against the full-step march | Byte-identical images, including grazing rays at the shelf and cameras inside |
| Transmittance against a binary64 march of the same quantized field | Within two 8-bit readback steps |

The native regressions `[voxel-cloud]` check the fixture's determinism,
quantization, exact distance field and atlas encoding, and the description's
validation. On the GPU they compare the marches byte for byte. The views
are a ray through the tower, a ray along the shelf's plane, a ray grazing
the shelf, a camera inside the box, an opaque ridge in front of the cloud
and a ray above the box, each with a high and a low Sun. The disabled and
extinction-free cloud must draw the clear frame. A pure absorber's
transmittance is compared with the binary64 reference through the tower,
along and across the shelf, behind a ridge inside the cloud and from
inside.

The opt-in benchmark `Measure the voxel cloud route*` moves the camera along
a route from far, through the approach, the boundary and the inside, to after
the exit. The camera looks along −Z, 3° up, with a 1-radian vertical field of
view at 1920 × 1080. At each stop it times the clear frame, the regional layer
with the Dolomites trail's Clear preset, and both voxel marches. It reports
the median and p95 of twenty device-clock samples for the frame and
`Deferred/Lighting`, which holds the sky draw and the resolve where both kinds
of cloud are composed.

**Measurements.** These are from Apple M5 Metal, debug build, on 2026-12-13.
Other build jobs kept the machine's load average between 50 and 170, so the
absolute times are inflated and noisy. The ratios held across two runs.
`Deferred/Lighting` GPU time in milliseconds, median / p95:

| Stop | Clear | Regional layer | Voxel, full step | Voxel, distance field |
| --- | ---: | ---: | ---: | ---: |
| Far (12 km) | 1.7 / 6.5 | 44.3 / 54.8 | 3.3 / 7.0 | 2.9 / 7.5 |
| Approach (4 km) | 1.9 / 6.2 | 18.0 / 22.3 | 19.4 / 23.2 | 12.0 / 16.3 |
| Boundary | 2.4 / 8.8 | 24.0 / 30.4 | 149.1 / 164.2 | 84.9 / 93.6 |
| Inside | 3.6 / 6.8 | 24.1 / 30.1 | 182.8 / 202.9 | 154.8 / 170.3 |
| After the exit | 1.7 / 6.2 | 16.7 / 24.2 | 3.2 / 6.9 | 3.1 / 6.2 |

Total frame time tracks `Deferred/Lighting` within 2 ms at every stop.
The voxel cloud's resident storage is 2 MiB, inside its target. The
distance-field march produced the full-step image at every regression view,
and its transmittance stayed within the declared readback tolerance.

**Decision.** Do not carry the voxel profile forward as a World cloud profile
in this form. Where the cloud fills the view, both marches miss the 2.5 ms
target by more than an order of magnitude. The distance field saves 38 % at
the approach, 43 % at the boundary and 15 % inside, where few samples are
empty. At the boundary and inside, even the accelerated march costs 3.5 to
6.4 times the regional layer. Every sample with density runs a 6-step light march of 8
`Load`s each at full resolution. *Nubis³* reports 2.2–4 ms at 960 × 540 with
reduced-resolution rendering and temporal reprojection, which this prototype
does not have. A next candidate needs these, before more field detail:

- a reduced-resolution march with temporal reprojection;
- hardware-filtered 3D textures in a binding of their own;
- a cached light-transmittance volume in place of the per-sample light march.

The regional layer remains the World's cloud system, and the prototype stays
opt-in for comparisons.

**Check a light cache before replacing the Sun march.** The
[cache comparison](https://github.com/The-Ludus-Project/Ludus/issues/3729)
can use the same field and route. For one Sun direction, compare a scalar
optical depth per voxel with the six-step march and a converged light ray.
For skylight, measure the error of the current unoccluded source separately.
A directional cache could serve both lights, but a good sky average can hide
a large error toward the Sun.

Thanks to Chris Lewin (EA SEED) for the first-order approximation of
directional optical depth in
[*Vaporwave: Scalable Real-Time Smoke Simulation & Rendering*, GPC 2025, slides 42–51](https://static.graphicsprogrammingconference.com/public/2025/slides/vaporwave/Lewin-vaporwave-scalable-real-time-smoke-simulation-rendering.pdf#page=44).
The following control tests that approximation before any filtering or
quantization. At the surface of a uniform sphere with unit optical depth
along a radius, let `μ` be the cosine with the inward normal. The chord gives
`τ = 2 max(μ, 0)`. Projecting onto a constant and a linear term gives
`τ₁ = 0.5 + μ`. Looking straight out, `exp(−τ₁)` is 1.649 where the ray
should transmit exactly 1.

Averaging transmittance uniformly over directions gives 0.7162 for the
sphere and 0.7128 for the fit. Clamping negative fitted depth to zero
restores the physical bounds but lowers the mean to 0.6384. These values
can be reproduced by averaging `exp(−τ)` at 4,096 evenly spaced midpoints
in `μ` from −1 to 1. Check both directional bounds and mean error before
timing a candidate.

## Rain, wetness and authoring

Sample a bounded world-space shelter mask at receivers. The initial fixture
has one authored overhang or volume and exposed terrain. The renderer emits
a bounded set of depth-tested rain particles near each view. Wind supplies
drift and the precipitation rate supplies particle intensity through a
calibrated visual mapping. Use the regional weather footprint to place
cloud coverage and precipitation consistently. Gameplay rain intensity is
resolved from authored inputs at the tick, independent of rendered cloud
density or view history. Rain exposure is a position-based input available
to gameplay and wetness without sampling the view's particles. Camera motion,
resize or particle budget changes leave outdoor precipitation unchanged.

Start with bounded regional accumulation and material-specific responses.
For example, given fractional wetness `w`, integrate exposure-scaled rain
gain against `(1 - w)` and drydown against `w` at a fixed simulation tick.
Define the gain per unit rain rate, drying in inverse seconds and the
interior/shelter policy before admitting the preset. Preserve a distinct
nonzero drying interval after rain ends. If gameplay needs persistent local
wetness, integrate exposure per addressed cell or actor in a separately
budgeted store. Particles, splashes and decals are presentation. The
[winter response](../modules/gameplay/weather.md#winter-precipitation-and-snow-cover)
partitions the resolved rate into rain and snow and retains exposed snow
alongside the film. A stationary roof or tree canopy masks both phases.
Surface friction, water redistribution, lightning damage and audio behavior
can consume dedicated gameplay events or queries when a named application
requires them.

Expose an **Environment** World tool with climate and preset editors, a
region overlay, an explicit preview time and a selected position inspector.
The inspector shows the contributing regions, transition and override,
precipitation rate, wind vector, fog/cloud capability and the active
rendered generation. Keep sky scrub and weather preview independently
inspectable. Commit accepted edits through World undo. Report invalid
references, unsupported profiles and exceeded budgets in the acting panel
with repair guidance. Keep working defaults on a missing optional feature.
Exercise with Properties hidden, project save/reopen, Play and an installed
SDK fixture mounting the same cooked files.

## Delivery and qualification

Use a fixed camera/tick route through a two-region valley with a foreground
ridge, an overhang and window, directional Sun, a horizon view and a
clear → overcast → rain → clear sequence. Include a wind reversal, a failed
preset replacement, a rebase and an interrupted transition. Record revision
and tick with each sample. Compare analytic extinction, premultiplied
scene-linear radiance and intended direct shadow. Qualify clear baseline,
inside/above/below layer, grazing angles, occluders before and within media,
independent views and pause/scrub. Assess near-zero density in absolute units
and bright samples in relative units with profile-specific tolerances declared
before qualification.

As initial budgets, target 0.25 ms p95 CPU weather/extraction and 2.5 ms p95
incremental GPU environment work (cloud, fog, direct cloud lighting) in a
single 1080p view at 60 Hz on a named native reference GPU. These are proposed
qualification targets. Record CPU/GPU per-pass distributions, history and
peak resource bytes, step counts and rejection rates, worst-case horizon
coverage, cold preparation and steady-state cost. Hold output profile, camera
and quality fixed for comparisons. Run deterministic headless tests on
native and browser builds. Software GPU results qualify behavior. Measure
physical WebGPU hardware before making browser performance claims.

| Slice | Delivery gate |
| --- | --- |
| [Shared climate and weather](https://github.com/The-Ludus-Project/Ludus/issues/1704) | One default region and one feathered override. Compare per-tick golden samples/events across chunked stepping, pause, replay, save/load, iteration-order changes, and distinct view locations. Qualify Editor preview and SDK packaged play. The [runtime](../modules/gameplay/weather.md#determinism-evidence) and its [pause, step, preview and reset semantics](../modules/gameplay/weather.md#pause-step-preview-and-reset) are in place, with [Environment tool authoring](../modules/gameplay/weather.md#edit-a-climate-in-the-environment-tool) and [standalone SDK Play on the shared session clock](../modules/gameplay/weather.md#compare-a-preview-with-standalone-play). |
| [Analytic World wind](https://github.com/The-Ludus-Project/Ludus/issues/1705) | Match sampled speed and direction at ground and cloud heights, calm, bounded falloff, and uninterrupted phase after clock restore and rebasing. Qualify two consumers using a cloud tracer marker and a ground receiver. |
| Cloud prototype | Reuse [#1319](https://github.com/The-Ludus-Project/Ludus/issues/1319) and its analytic and scene-linear controls. |
| [Weather-driven clouds](https://github.com/The-Ludus-Project/Ludus/issues/1706) | One authored coverage/type map, stable advection and accepted snapshots tied to World revisions. Verify clipping, horizon, day/night, clear recovery and profile fallback. |
| [Rain and surface response](https://github.com/The-Ludus-Project/Ludus/issues/1707) | Verify shelter, indoor/outdoor views, onset and drying independently of particle budget. Run the same route through Editor and packaged SDK play. |
| [Cloud direct lighting](https://github.com/The-Ludus-Project/Ludus/issues/1708) | Compare a moving footprint with independent light-ray transmittance. Verify low Sun, map coverage, exposure independence and no duplicate direct attenuation. |
| [Local fog](https://github.com/The-Ludus-Project/Ludus/issues/1709) | Check air/fog/cloud overlap against a segment integral and matched exterior rays viewed through a window. Measure the bounded march before scaling to a froxel profile. |
| [Conditional spatial wind](https://github.com/The-Ludus-Project/Ludus/issues/1710) | Compare an analytic provider and a bounded field on a named wake/obstacle scenario. Preserve useful fallback and report quality, stability, memory and total frame cost. |

## Reference decisions

The local `references/game-dev-gems-toc.md` surfaced the talks on regional
weather, cloud density authoring, coupled lighting and procedural winds.

- Thanks to **Emily Zhou and Colin Weick**, *Simulating Tropical Weather in
  Far Cry 6*, GDC 2022, slides 15–29 and 32–34. Reuse authored regional
  schedules, gameplay overrides and distinct accumulated wetness. Their
  indoor/window example motivates position-based weather and shelter queries
  instead of globally fading effects when the camera moves indoors.
  [Talk slides](https://media.gdcvault.com/GDC%2B2022/Speaker%2BSlides/SimulatingTropicalWeather_Weick_Colin_Zhou_Emily.pdf)
- Thanks to **Andrew Schneider**, *Nubis³: Methods (and Madness) to Model
  and Render Immersive Real-Time Voxel-Based Clouds*, SIGGRAPH 2023 Advances
  in Real-Time Rendering in Games, the voxel modelling, signed distance field
  and ray-march sections. The [voxel cloud prototype](#voxel-cloud-prototype)
  keeps a voxel density field and a distance field that skips empty space. It
  does not adopt the up-res noise, adaptive inner steps or jitter, and it skips
  only samples the field proves empty.
  [Course](https://advances.realtimerendering.com/s2023/index.html)
- Thanks to **John C. Hart**, *Sphere Tracing: A Geometric Method for the
  Antialiased Ray Tracing of Implicit Surfaces*, The Visual Computer 12(10),
  1996, for stepping a ray by a conservative distance bound.
  [DOI](https://doi.org/10.1007/s003710050084)
- Thanks to **Pedro F. Felzenszwalb and Daniel P. Huttenlocher**, *Distance
  Transforms of Sampled Functions*, Theory of Computing 8(19), 2012, for the
  exact separable squared Euclidean distance transform of the voxel field.
  [DOI](https://doi.org/10.4086/toc.2012.v008a019)
- Thanks to **Magnus Wrenninge, Chris Kulla and Viktor Lundqvist**, *Oz: The
  Great and Volumetric*, SIGGRAPH 2013 Talks, for approximating multiple
  scattering by octaves of single scattering with reduced optical depth and
  asymmetry. [DOI](https://doi.org/10.1145/2504459.2504518)
- Thanks to **Andrew Schneider and Nathan Vos**, *Nubis: Authoring Real-Time
  Volumetric Cloudscapes with the Decima Engine*, SIGGRAPH 2017, density and
  authoring sections. Separate horizontal coverage/type, vertical shape and
  procedural detail. The first Ludus producer uses an authored map and
  bounded advection. Simulated cloud maps need a dedicated content case.
  [Course](https://www.advances.realtimerendering.com/s2017/index.html)
- Thanks to **Sébastien Hillaire**, *Physically Based Sky, Atmosphere and
  Cloud Rendering in Frostbite*, SIGGRAPH 2016, §§5.6.3 and 5.9. Adapt
  finite-segment composition. Qualify a cloud-depth aerial-perspective
  approximation against controlled overlap before adopting it.
  [Course notes](https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/s2016-pbs-frostbite-sky-clouds-new.pdf)
- Thanks to **Fabian Bauer**, *Creating the Atmospheric World of Red Dead
  Redemption 2*, SIGGRAPH 2019, slides 14–20, 33–35, 42–49 and 69–71.
  The map/height split, cloud transmittance projection and near/far
  volume distinction motivate explicit pass products and coverage tests.
  Keep history and frustum volumes conditional on a measured budget.
  [Course](https://advances.realtimerendering.com/s2019/)
- Thanks to **Rupert Renard**, *Wind Simulation in God of War*, GDC 2019,
  the motors and advection sections. Separate bounded analytic wind sources
  from field resolution and receivers. Start with the direct analytic
  provider. Evaluate a grid when a named obstruction or wake justifies it.
  [Talk slides](https://media.gdcvault.com/gdc2019/presentations/Renard_Rupert_Wind_Simulation.pdf)
- Thanks to **Mikio Shinya and Alain Fournier**, *Stochastic Motion – Motion
  Under the Influence of Wind*, Eurographics '92, §§3.1–3.3, pp. 121–122. The
  delay between separated points of an advected wind is the acceptance
  measurement for a [travelling gust](../modules/gameplay/weather.md#measure-the-delay-of-a-travelling-gust).
  Ludus uses one authored pulse instead of their stochastic spectrum.
  [Paper](https://diglib.eg.org/items/53db8ff0-dd78-4763-b4dd-c16930ee8b20)
- Thanks to **Waylon Brinck** (Naughty Dog), *The Technical Art of Uncharted
  4*, SIGGRAPH 2016 Talks, slides 59–66. One wetness value drives staggered
  ramps: porous albedo darkens toward its square first, roughness and specular
  then approach water's values, and only a nearly saturated surface flattens
  its normal map and finally its geometric normal into a standing puddle.
  Porosity is the only other input. This is the candidate material response to
  accumulated wetness in [#1707](https://github.com/The-Ludus-Project/Ludus/issues/1707),
  compared with the [coated-diffuse reference](renderer-systems.md#non-scattering-coated-diffuse-reference).
  The talk's distance-mipped fog texture (slides 18–27) approximates
  in-scattering by blurring an authored sky image toward the camera. Ludus
  does not adopt it: aerial perspective and haze come from the same
  Atmosphere and weather inputs as the sky.
  [Talk page](https://advances.realtimerendering.com/other/2016/naughty_dog/index.html)
