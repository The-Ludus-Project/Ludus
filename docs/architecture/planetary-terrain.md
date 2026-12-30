# Planetary curvature for massive Worlds

**Conditional design.** Keep the [planar terrain contract](terrain.md#coordinates-and-canonical-surface)
for existing and new Worlds by default. A large map, a geographic heightmap
or a spherical sky does not select a curved surface. The editor and SDK
do not yet offer the planetary terrain profiles described here.

## When to use curvature

Start [PC0](https://github.com/The-Ludus-Project/Ludus/issues/3497) only when a named project needs a long sight line, a large
traversable region or geographic accuracy that a single tangent plane
might not deliver. Use the [combined workload budgets](https://github.com/The-Ludus-Project/Ludus/issues/3453).
Record the body, anchor, source units, highest observer, longest required
view, physical footprint and camera poses. Agree on tolerances **before**
comparing the two models.

| What matters to the project | Test against an independent reference |
| --- | --- |
| Walking, bridges and shores | Height and contact error in metres, change in local up and grade in degrees |
| Distant landmarks and flight | Visible silhouette, horizon angle, pixel displacement and false occlusions at the specified field of view and resolution |
| Geographic alignment | Horizontal and vertical residuals at known control points, with datum and source uncertainty reported separately |
| Runtime cost | Added cook time, resident and transient bytes, frame tails and time to safe entry on the named profile |

For a smooth sphere of radius `R`, let `d` be the horizontal distance from
the tangent point **in the tangent plane**, with `0 ≤ d < R`. The surface
falls below that plane by `d² / (R + sqrt(R² − d²))`. Local up turns through
`asin(d / R)`. If the input is distance `s` **along the sphere**, use
`2R sin²(s / (2R))` for drop and `s / R` radians for the angle instead.

For illustration, take the [atmosphere profile](https://github.com/The-Ludus-Project/Ludus/blob/develop/modules/graphics/renderer/shaders/renderer_atmosphere_layout.h#L7) ground radius of 6,360 km
and a square centred on the anchor. At side length `L`, evaluate the side
midpoint at `L / 2` and the corner at `L / sqrt(2)`.

| Projected footprint | Drop at side midpoint | Drop at corner | Up change at corner |
| --- | ---: | ---: | ---: |
| 600 × 600 m | 7.1 mm | 14.2 mm | 0.0038° |
| 16 × 16 km | 5.03 m | 10.06 m | 0.102° |
| 18 × 18 km | 6.37 m | 12.74 m | 0.115° |
| 64 × 64 km | 80.50 m | 161.01 m | 0.408° |

These are differences between ideal reference surfaces. They do not
predict the error in player contact on a consistently flat map. For
example, an 18 km mountain backdrop around a 600 m playable area needs
a skyline comparison and a separate ground-contact check. A flat World
can pass both. Moving the render origin improves arithmetic precision
but cannot change the shape of the surface.

**Decision.** Retain flat terrain if the project passes. If it fails,
separate projection, survey, quantization, LOD and origin precision errors
from curvature. Record a failing pose and the smallest change that meets
the budget. Use a bounded spherical region first when appropriate. Require
separate evidence for an ellipsoid, multiple surface charts or an orbital
camera. Closing the comparison with a flat result leaves those tasks
deferred. None blocks ordinary [landscape delivery](open-world.md#delivery-order)
or the [64 km planar stress trial](https://github.com/The-Ludus-Project/Ludus/issues/3477).

### PC0 reference measurements

Reproduce the [PC0](https://github.com/The-Ludus-Project/Ludus/issues/3497)
comparison from the repository root using the pinned atmosphere radius
(`6,360,000 m`), terrain format limits and [OW1 workloads](world-budgets.md#reference-workloads):

```bash
python3 scripts/python/planetary_curvature_study.py
python3 scripts/python/planetary_curvature_study.py --json --output out/pc0-study.json
python3 -m unittest discover -s scripts/python -p 'test_planetary_curvature_study.py' -v
```

Pass `--config <project.json>` to evaluate a named project with its own route,
anchor, body radius, viewpoints, sight lines and pre-declared thresholds.

The defaults evaluate five named scenarios at `1920×1080`, `60 Hz`, `60°`
vertical FOV, comparing equal-height center, side midpoint, corner and far-route
samples against an independent binary64 body-fixed sphere (`+X` east, `+Y` up,
`−Z` north). Notice the small difference at `64 × 64 km` between the
horizontal-radius formula `d² / (R + sqrt(R² − d²))` (`161.01 m` at
`d = 45,255 m`, used in the table above) and radial tangent-plane projection
`d = R tan θ` (`161.00 m`). The OW1 stress workload uses `65,536 × 65,536 m`
(`168.82 m` corner drop).

Pre-declared thresholds fixed before measurement:

- **Walking / contact control** (`dolomites-control-600m`, `ow1-resident-1024m`):
  `0.10 m` drop, `0.05°` up tilt, `0.50 m` horizon occlusion, `2.0 px` screen
  shift, `0.05 m` shoreline height, `0.10 m` landmark displacement.
- **Backdrop / ride** (`lagazuoi-backdrop-18km`, `ow1-traversal-16km`):
  `15.0 m` drop / shoreline / landmark, `0.25°` up tilt, `10.0 m` horizon
  occlusion, `5.0 px` screen shift.
- **Planetary-accuracy stress check** (`ow1-stress-ov2-64km`):
  `1.0 m` drop / shoreline / landmark, `0.25°` up tilt, `10.0 m` horizon
  occlusion, `5.0 px` screen shift.

Measured geometric errors against the independent sphere:

| Scenario | Side drop | Corner drop | Corner up tilt | Horizon hidden | Screen shift | Decision |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| `dolomites-control-600m` | 0.0071 m | 0.0142 m | 0.0038° | 0.000 m | 0.03 px | `retain-flat` |
| `ow1-resident-1024m` | 0.0206 m | 0.0412 m | 0.0065° | 0.000 m | 0.05 px | `retain-flat` |
| `lagazuoi-backdrop-18km` | 6.3679 m | 12.7358 m | 0.1147° | 0.000 m | 0.94 px | `retain-flat` |
| `ow1-traversal-16km` | 5.2758 m | 10.5517 m | 0.1044° | 0.000 m | 0.85 px | `retain-flat` |
| `ow1-stress-ov2-64km` | 84.4120 m | 168.8206 m | 0.4175° | 0.068 m | 3.41 px | `bounded-curvature` |

Non-curvature errors reported separately (survey datum uncertainty remains
`unknown` until a project supplies a datum):

| Scenario | Projection horiz / vert | `Unsigned16` step | Patch / page chord | Binary32 origin (0.5 ULP) | Rebased binary32 (100 m) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `dolomites-control-600m` | 0.0000 m / 0.0000 m | 0.00305 m | 0.00008 m / 0.0052 m | 0.000022 m | 0.000004 m |
| `ow1-resident-1024m` | 0.0000 m / 0.0000 m | 0.00183 m | 0.00002 m / 0.0013 m | 0.000043 m | 0.000004 m |
| `lagazuoi-backdrop-18km` | 0.0085 m / 0.0000 m | 0.02289 m | 0.00201 m / 0.1288 m | 0.000691 m | 0.000004 m |
| `ow1-traversal-16km` | 0.0064 m / 0.0000 m | 0.00610 m | 0.00008 m / 0.0052 m | 0.000691 m | 0.000004 m |
| `ow1-stress-ov2-64km` | 0.4100 m / 0.0060 m | 0.00381 m | 0.00032 m / 0.0206 m | 0.002762 m | 0.000004 m |

Performance headroom (`native-desktop-1080p60`, preserving provenance from
[world-budgets.md](world-budgets.md#resident-baseline)):

- `ow1-resident-1024m`: GPU `124.2 MB / 384 MiB` (`69.2%` headroom, **measured**),
  CPU `42.2 MB / 1 GiB` (**measured**). Terrain CPU p99 is over its `0.75 ms`
  target due to 1,024 per-patch draws (#3597); detail selection itself takes
  `0.12–0.14 ms`.
- `ow1-traversal-16km` and `ow1-stress-ov2-64km`: GPU `402 MB / 768 MiB`
  (`50.1%` headroom, **lower bound** estimate); CPU peak and frame tails are
  **unknown** until OV1 and OV2 (#3477) measure them.

**PC0 decision: retain flat terrain by default; defer PC1–PC9.**
All four ordinary and backdrop workloads pass `retain-flat`. Only the
`65,536 × 65,536 m` stress check fails the tight `1.0 m` planetary-accuracy
thresholds (`vertical_drop_metres=168.8206`, `up_tilt_degrees=0.4175`,
`shoreline_height_error_metres=168.8206`, `landmark_displacement_metres=168.8251`,
horizon hidden `0.068 m` at `40 km` from `120 m` flight altitude, where
`is_falsely_visible_on_flat` is true). Because the extent is only `1.03%` of
`R` (`0.59°` span), that profile maps to `bounded-curvature` rather than
`global`—but no active Ludus World declares that planetary-accuracy requirement
today. Keep the default planar terrain path unchanged and leave
[PC1](#world-geometry-and-coordinates) deferred until a named project runs
this tool with failing declared tolerances.

## World geometry and coordinates

The proposed World geometry binding [PC1](https://github.com/The-Ludus-Project/Ludus/issues/3498) owns a versioned model, reference
dimensions in metres, vertical reference, body axes, anchor and supported
extent. Missing bindings retain the existing planar interpretation and
products. The World editor should show the measured discrepancy and offer
an explicit preview. Changing a model invalidates dependent products.
List affected data and preserve overrides. Require an undoable confirmation
with **Cancel** as default before changing authored data. Reject unsupported
consumers and keep the last drawable revision.

For a sphere, put the centre at the origin of the body-fixed frame.
A unit direction `u` and signed reference height `h` give
`positionBody = (R + h) u` and `upBody = u`. Reject an undefined direction
or a nonpositive resulting radius. Use binary64 for conversions and checked
subtraction before narrowing for a view. At a local anchor use Ludus
`+X` east, `+Y` up and `−Z` north. Rotate directions without translation.
Specify a reference meridian at the poles and canonical ownership at the
longitude wrap. A view rebase changes neither the physical frame nor a
sample key. Persist the model identity and stable surface address in
cooked data and saves, never a camera-relative offset alone.

**Geographic extension** [PC2](https://github.com/The-Ludus-Project/Ludus/issues/3499). Use an ellipsoid only when the spherical
comparison fails the geographic requirement. Build on
[geographic setup](https://github.com/The-Ludus-Project/Ludus/issues/3474)
and its declared source transform. Convert to the target horizontal and
vertical reference before computing body-fixed coordinates. Measure
ellipsoidal height along the ellipsoid normal. Radial up generally differs
from this normal. Require a named correction and valid coverage for a
different height datum. Report unsupported data instead of substituting
zero. The sky profile radius does not define a survey datum.

Thanks to the PROJ contributors for
[Geodetic to cartesian conversion](https://proj.org/en/stable/operations/conversions/cart.html)
and [Geocentric to topocentric conversion](https://proj.org/en/stable/operations/conversions/topocentric.html).
Use their axis and local-frame conventions as conversion checks, then map
east, north and up to Ludus axes. This comparison adds no runtime dependency.

## The canonical surface

Keep the existing generators in their source domains. The terrain adapter
[PC3](https://github.com/The-Ludus-Project/Ludus/issues/3500) maps final heights onto the reference surface once. Terrain cooking
owns the finest decoded triangles, shared edges and orientation. Use them
for ray queries, collision, picking and contact. The render cut approximates
the same surface. Include the chord error of a curved tile even when every
sample has the same height. Bound displacement and normals at seams,
corners and mixed detail levels. A visual bend alone would leave gameplay
and water on a different surface.

- **Motion** [PC4](https://github.com/The-Ludus-Project/Ludus/issues/3501). On a sphere, resolve down opposite local radial up
  with a declared acceleration law. Ground slope compares contact normal
  with reference up. Simulate within a bounded local frame. At a fixed
  tick handoff preserve body-space pose, velocity, heading and contact
  ownership. Keep interaction limits explicit. A new camera cannot change
  gravity. Reject an unqualified gravity model.
- **Water and dressing** [PC5](https://github.com/The-Ludus-Project/Ludus/issues/3502). For the spherical profile a level lake
  has constant reference height. Compute drainage from differences in
  physical head and surface distance. Using a distant anchor's Y component
  would manufacture downhill flow. Test a level basin and an outlet.
  Evaluate aspect, density per surface area, road grades and placement
  frames locally. Measure ridge and gully curvature from local relief so the body
  itself never counts as a landform. Keep stable placement keys through camera changes.

**View-anchored detail.** Cosmetic detail that nothing reads back, such as
ripple normals, foam, caustics and cloud texture, may use a flat grid that
travels with the viewer. Keep it in
[per-view renderer state](renderer-systems.md#view-dependent-ocean-rendering).
On a sphere, set `y` to the viewer's local up, then
`x = normalize(cross(y, zPrevious))` and `z = cross(x, y)`. With a
right-handed cross product an unchanged `y` leaves this frame fixed. Swapping
the operands to `cross(zPrevious, y)` reverses `x` and `z` on every update.
Reinitialize after a teleport, where `zPrevious` can lie almost along the new
`y`. Around a closed route the frame turns by the solid angle the route
encloses. An offline replay of a loop at 45° colatitude ended 105.4° from
its start. Two viewers, or one viewer returning by another route, therefore
see different grids. Never save, network or answer gameplay queries in grid
coordinates.

To bend the grid onto the sphere, map a unit-plane point at radius `r` by
inverse stereographic projection, with the viewer's surface point at the
origin. Compute the drop below the tangent plane as `−2r² / (1 + r²)` times
the radius. The equal expression `(1 − r²) / (1 + r²) − 1` cancels in
binary32. At the 6,360 km profile radius, an offline binary32 replay lost
up to 0.38 m of height with it, more than the whole 0.31 m drop at 2 km.
The first form stayed within 0.14 mm out to 100 km.

Waves that must agree wherever they are sampled need a body-frame wave
vector `V` and a phase computed from `dot(V, positionBody)`. At a point with
local up `n`, the tangent component of `V` sets the local wave vector. Its
length falls by `cos θ`, where `sin θ = dot(n, V)`, so the wavelength
stretches near the wave's axis. Scaling the amplitude by the same `cos θ`
fades the wave there. Evaluate buoyancy, contact and saved heights from that
body-frame function, never from a projection made at the viewer's anchor.
Such a projection serves only the per-view grid.

Thanks to **Tom Winter and Salvatore Giuffrida** (Hello Games), *The Changing
Tides of NMS: Crying Saltwater Tears Trying to Implement Dynamic Water on a
Sphere*, [Graphics Programming Conference 2026](https://graphicsprogrammingconference.com/archive/2026/),
slides 23–30 and 37–46 and Appendix A. They moved a flat water grid with the
viewer by re-deriving its tangent frame, bent it by stereographic projection
and projected 3D Gerstner waves onto the local plane. Ludus adds the
right-handed operand order, the cancellation-free drop and body-frame
evaluation for queries. The checks above are Ludus replays, not results from
the talk.

## Streaming and the sky

**Multiple charts** [PC6](https://github.com/The-Ludus-Project/Ludus/issues/3503). A chart maps a bounded surface region to tile
coordinates. Only add an atlas when one chart cannot cover the route within
tolerance. Extend [cell ownership](world-partition.md#cook-ownership-once)
with oriented neighbor links and a canonical owner for every shared sample.
For a cube-face layout test all edge orientations and three-face corners.
Exchange halo samples and transform tangent vectors across the join.
Resolve stable IDs independently of load order. Retain safe physical pins
and parent coverage during delayed, cancelled or failed refinement.

Use conservative curved bounds for the full height interval. A peak can
project above the geometric horizon. Compare any rejection against an
unculled control and disable it when bounds are inconclusive. The
[ridge visibility experiment](https://github.com/The-Ludus-Project/Ludus/issues/1667)
and [motion precision study](https://github.com/The-Ludus-Project/Ludus/issues/3444)
remain separate.

**Atmosphere and lights** [PC7](https://github.com/The-Ludus-Project/Ludus/issues/3504). The existing spherical atmosphere and
[weather deck approximation](world-environment.md#weather-driven-cloud-layer)
do not curve terrain. For a curved World resolve the centre, radii, units,
observer frame and altitude from one binding. Apply curvature once. Check
the validity of any local cloud approximation over the visible domain.
Reject an incompatible shell or report a supported reduced profile.
Derive the local celestial observer from the same position and clock.

For a smooth sphere and observer height `h ≥ 0`, the geometric horizon
dips by `acos(R / (R + h))` below local horizontal. Compare that control
before adding relief, clouds or optical effects. Inspect both cameras
after a rebase and test a light below the local horizon. Reuse the existing
[orbital atmosphere check](https://github.com/The-Ludus-Project/Ludus/issues/1449)
for scattering. It does not verify the terrain silhouette.

## Qualification

| Decision | Required evidence |
| --- | --- |
| Bounded region [PC8](https://github.com/The-Ludus-Project/Ludus/issues/3505) | Replay the original failing route with matched flat and spherical scenes. Check simultaneous ground, water, movement and sky results in the viewport, Play and a clean installed player. Publish supported extent, height range, precision, backend and cost. |
| Global view [PC9](https://github.com/The-Ludus-Project/Ludus/issues/3506) | Only for a named whole-body view, ascend across a chart corner, inspect the limb and descend elsewhere. Exercise missing finer data and memory pressure. Check depth, silhouette, transitions, identity and safe arrival. This is a camera trial and makes no claim about orbital dynamics. |

An ellipsoidal survey, a regional walk and a whole-body view qualify
different capabilities. Record failures and unsupported combinations
alongside successful results in the [GPU coverage ledger](../development/gpu-coverage-ledger.md)
where GPU evidence is involved. Retain a flat control with the existing
sky, controller and save behavior throughout.
