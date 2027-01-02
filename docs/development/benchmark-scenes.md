# Benchmark scenes and system test suites

Status: continuation roadmap, October 7, 2026. The scene catalog below identifies
candidate tests; entries become validated only after a reproducible Ludus run
and recorded evidence.

Continue testing Ludus with recognizable reference scenes and controlled system
setups. Use each scene to check observable correctness as well as performance.
Cornell box and Sponza anchor the rendering work; stacks and tumblers, audio
fixtures, navigation maps and simulation cases extend coverage across the engine.
Keep small diagnostic cases alongside larger integrated levels.

The [engineering quality architecture](../architecture/engineering-quality.md#scenario-coverage-and-reproducibility)
owns scenario coverage, failure semantics and reproducibility policy. This guide
owns the scene catalog, priorities and continuation workflow. Existing
[CI behavior](continuous-integration.md) remains the authority for enabled gates.

## Next session

Use [Ludus Kanban](../wiki/contribute/index.md#prioritize-roadmap-work)
to select work and the [research decision](../architecture/production-research-readiness.md#research-decision)
to choose a control. Check the source, existing cases and required capabilities
before building a fixture. The initial priorities below record the original
order of investigation. The live board tracks prerequisites and current order.

The [Cornell box sample](../examples/cornell-box.md) already exercises an
analytic fullscreen shader. For difficult light transport, start with the
[imported chandelier](#glass-chandelier-in-a-cornell-box) and its regional
controls. These scenes use different geometry and lighting paths. A match
in the teaching sample cannot establish importer or transport correctness.

Follow [worktree and branch isolation](../../AGENTS.md#agent-branches-and-worktree-isolation-hard-rule).
Use freshly fetched `origin/develop` for new work and record the exact commit
used for each comparison. Keep scene-specific policies in the application.
When a case needs an unavailable subsystem, record the prerequisite and
select another admissible case.

## Initial priorities

| Priority | Suite and first cases | Admission and purpose |
| --- | --- | --- |
| 1 | Rendering: Cornell box, then Sponza | Establish a controlled lighting case first; admit Sponza when the chosen geometry/material path supports it. |
| 2 | Physics: box stack and tumbler | Require a contact solver and rigid-body lifecycle; measure resting stability and sustained contact churn separately. |
| 3 | Character movement: stairs, slopes and moving platforms | Require the chosen controller and collision queries; define step/slope/platform behavior explicitly. |
| 4 | Audio: overlapping effects, looping and streamed music | Extend the existing audio-content sample; check lifetime, loop seams, streaming progress and callback deadlines before advanced room acoustics. |
| 5 | World lifecycle: bounded spawn/despawn arena | Extend the world reference with entity generation, stale-reference and allocation checks. |
| 6 | Streaming: scripted traversal, reversal and teleportation | Start with supported filesystem reads; distinguish file acquisition from future renderer resource residency. |

Relevant starting points are the [world example](../examples/world-demo.md),
[world validation](game-world-validation.md),
[audio example](../examples/audio-content.md),
[audio evidence](audio-content-evidence.md),
[filesystem measurements](filesystem-benchmark.md), and
[Drift physics design](../architecture/physics-fluid-simulation.md).
Drift's analytic drag/ripple model does not establish a general rigid-body or
fluid solver. Navigation, crowds, animation and specialized simulation enter
the runnable suite as their required capabilities become available.

## Reference scene catalog

The linked resources include asset collections, sample applications, research
scenarios and formal benchmarks. They are references for constructing Ludus
cases, with different assumptions and acceptance criteria. The systems and
measurements below are proposed Ludus coverage, not claims that an external
collection supplies every check.

| Suite | Representative cases | Systems and observations |
| --- | --- | --- |
| Lighting and materials | Cornell box, material spheres, glass interiors | Direct/indirect lighting, shadows, materials, reflections, transparency and output encoding. |
| Rendering scale | Sponza, San Miguel, dense instanced geometry | Visibility, culling, batching, geometry throughput, texture residency and CPU/GPU frame time. |
| Asset import | Khronos assets isolating format features | Attributes, indices, transforms, cameras, materials, textures and supported extensions. |
| Animation | Fox, Animated Morph Cube, repeated animated characters | Skinning, morph weights, interpolation and looping; add explicit blending and event fixtures. |
| Rigid bodies | Stacks, pyramids, tumblers, convex piles, objects on triangle meshes | Broad/narrow phase, friction, restitution, sleeping, islands, penetration and jitter. |
| Continuous collision | Fast projectile against a thin wall | Tunneling across speed, angle, shape and timestep boundaries. |
| Constraints | Pendulums, chains, bridges, ragdolls and motors | Joint limits, constraint error, convergence and mass-ratio sensitivity. |
| Character movement | Stairs, ramps, ledges, ceilings, elevators and rotating platforms | Sweeps, ground detection, wall sliding, traversal boundaries and platform-relative movement. |
| Vehicles | Suspension course, slopes, uneven terrain, braking and turning | Wheel contact, suspension, traction, steering and chassis interaction. |
| Cloth and deformables | Hanging cloth, cloth over a sphere, rods and deformable solids | Stretch/bend constraints, collision, self-intersection, volume error and stability. |
| Fluids | Dam break, emitters and fluid interacting with solids | Neighbor search, pressure solving, boundary handling, density/volume error and coupling. |
| Simulation accuracy | Taylor–Green vortex; free fall, spring and pendulum fixtures | Integration error, numerical dissipation, timestep sensitivity and convergence against an applicable reference. |
| Pathfinding | Moving AI game maps, mazes, rooms and random obstacles | Path validity/quality, expanded nodes, query cost and unreachable goals. |
| Navigation meshes | Multi-level layouts, narrow passages and tiled terrain | Walkability, agent clearance, path queries, tile updates and crowd integration. |
| Crowds | ORCA circle crossing and evacuation; doorway counterflow | Neighbor queries, local avoidance, congestion, oscillation and arrival time. |
| Audio playback | Sound gallery, overlapping impacts, looping and streamed music | Decoding, mixing, routing, voice policy, playback lifetime, underruns and loop seams. |
| Spatial audio | Orbiting mono source, approach/recede, pass-by and connected rooms | Coordinate conventions, attenuation, HRTF, Doppler, occlusion, reflections and reverb where supported. |
| Networked simulation | Fiedler's interacting cubes and coupled physical groups | Replication, interpolation, synchronization, correction error and bandwidth under injected network conditions. |
| UI interaction | Widget gallery, long lists and overlapping windows | Layout, clipping, focus, input routing, text editing and keyboard/controller navigation. |

Reference collections and attribution:

- [PBRT scene distribution](https://www.pbrt.org/scenes-v3) and
  [Benedikt Bitterli's Rendering Resources](https://benedikt-bitterli.me/resources/)
  provide rendering scenes. Preserve each asset's author and license notices.
- [Khronos glTF Sample Assets](https://github.com/KhronosGroup/glTF-Sample-Assets)
  provide examples of asset and animation features, including Fox. The
  [Animated Morph Cube](https://github.com/KhronosGroup/glTF-Sample-Models/blob/main/2.0/AnimatedMorphCube/README.md)
  isolates animated morph weights.
- [Bullet benchmarks](https://github.com/bulletphysics/bullet3/blob/master/examples/ExampleBrowser/ExampleEntries.cpp),
  [Erin Catto's Box2D samples](https://box2d.org/documentation/samples.html) and
  [pyramid/tumbler measurements](https://box2d.org/posts/2023/10/simulation-islands/),
  and [Jorrit Rouwe's Jolt samples](https://github.com/jrouwe/JoltPhysics/tree/master/Samples/Tests)
  provide physics scenarios and diagnostic applications.
- [PositionBasedDynamics](https://github.com/InteractiveComputerGraphics/PositionBasedDynamics)
  and [SPlisHSPlasH](https://github.com/InteractiveComputerGraphics/SPlisHSPlasH),
  by Jan Bender and contributors, provide deformable/constraint and fluid examples.
  Use the [dam-break setup](https://github.com/InteractiveComputerGraphics/SPlisHSPlasH/blob/master/data/Scenes/DamBreakModel.json)
  as one candidate, preserving its numerical assumptions.
- The [Taylor–Green benchmark project](https://benchmark.coria-cfd.fr/index.php/Main_Page)
  distinguishes analytical verification in two dimensions from numerical
  reference comparisons in three dimensions. Select a case matching the solver.
- [Google DeepMind's MuJoCo Menagerie](https://github.com/google-deepmind/mujoco_menagerie)
  supplies articulated models for later robotics/control tests when relevant.
- [Nathan Sturtevant's Moving AI benchmarks](https://www.movingai.com/benchmarks/grids.html)
  supply maps and pathfinding problems; they are not complete playable levels.
  [Recast/Detour](https://github.com/recastnavigation/recastnavigation) provides
  navigation-mesh examples.
- [Optimal Reciprocal Collision Avoidance](https://gamma.cs.unc.edu/ORCA/), by
  Jur van den Berg, Stephen J. Guy, Jamie Snape, Ming C. Lin and Dinesh Manocha,
  provides crowd scenarios. The
  [Reciprocal n-body collision avoidance paper](https://gamma.cs.unc.edu/ORCA/publications/ORCA.pdf)
  includes circle crossing.
- [Audiokinetic's Wwise samples](https://www.audiokinetic.com/en/library/Launcher_2023.2.4.3909/?id=samples&source=InstallGuide)
  provide educational audio projects, including Cube, Wwise Adventure Game and
  Wwise Audio Lab. [OpenAL Soft's HRTF example](https://github.com/kcat/openal-soft/blob/master/examples/alhrtf.c)
  and [Valve's Steam Audio documentation](https://valvesoftware.github.io/steam-audio/doc/unity/index.html)
  inform spatial audio fixtures; their presence does not establish Ludus support.
- [Glenn Fiedler's Introduction to Networked Physics](https://www.gafferongames.com/post/introduction_to_networked_physics/)
  motivates interacting-cube scenarios, including tightly coupled motion.
- [Omar Cornut and contributors' Dear ImGui demo](https://github.com/ocornut/imgui/blob/master/imgui_demo.cpp)
  provides a reference for the widget-gallery approach.

These authors and organizations supply the reference assets and scenario ideas;
Ludus-specific adaptations should document meaningful departures near the code.

## Compare clustered forward and deferred raster

Use the offscreen Editor benchmark to test whether opaque material work or
G-buffer traffic warrants a visibility-buffer resolve experiment. Joshua Barczak's
[*Comments on Future Directions for Compute in Graphics*](https://www.joshbarczak.com/blog/?p=1317)
(2017, “Visibility Buffers and Shading”) motivates keeping a forward control
that uses the hardware raster-to-fragment path.

Build the native Editor with render preview and tests, and build
`ludus_editor_tests` and `ludus_renderer_render_tests`. The renderer test target
cooks both controls from the [default graph](render-graph-authoring.md#default-clustered-deferred-lighting)
with shared geometry and material callbacks and tone mapping disabled.
Run both packages against the same saved World and camera. Choose a small
control and a representative view with opaque overdraw or costly material
shading. Use opaque or alpha-masked meshes and shared analytic lighting without
shadows, atmosphere, or mesh-light illumination. The deferred-only lighting
work would confound the comparison.

```bash
build=out/build/macos-clang-development
graphs="$build/modules/graphics/renderer/ludus-graphs/ludus_renderer_render_tests"
mkdir -p out/raster-comparison
export QT_QPA_PLATFORM=offscreen
export LUDUS_RASTER_BENCHMARK_PROJECT=/path/to/project
export LUDUS_RASTER_BENCHMARK_WORLD=example.world.json
export LUDUS_RASTER_BENCHMARK_NAVIGATION=/path/to/saved-camera.json
for recipe in rg2_clustered_Default rg2_clustered_forward_control; do
    LUDUS_RASTER_BENCHMARK_RUNTIME="$graphs/$recipe/$recipe.lurgrt" \
    LUDUS_RASTER_BENCHMARK_OUTPUT="out/raster-comparison/$recipe.json" \
    LUDUS_RASTER_BENCHMARK_IMAGE="out/raster-comparison/$recipe.png" \
        "$build/apps/editor/ludus_editor_tests" '[.raster-mesh-light-benchmark]'
done
```

The navigation file is optional when the default framing gives the desired
view. Use new output paths for subsequent runs, and alternate package order
across processes. Compare the pass timings and full GPU frame durations at the
benchmark's fixed 1600×1080 extent. The JSON also records the selected profile,
logical deferred attachment bytes and CPU time inside `RenderGraph::Render`
before the completion wait. CPU frame-time tails during interaction or gameplay
need their own capture. The optional PNG is clamped linear RGBA8 and can flag
image mismatches between controls. A future visibility resolve still needs its
own derivative, coverage and raw linear output checks.
[Qualification issue #1409](https://github.com/The-Ludus-Project/Ludus/issues/1409).

## Measure normal-map minification

The fixture in `tests/scenes/materials/normal_minification` measures how a subpixel
normal field changes a metallic GGX highlight. It uses the production ForwardLit
material decoder and lighting function. All three graphs shade an opaque white
plane at authored perceptual roughness 0.25, metallic 1 and unit directional
illuminance. Each cooked scene contains three bindings of the same packed surface
texture with normal strengths 0, 1 and 2.

The baseline samples the packed mip normally. The experimental graph stores
the mean tangent slopes and the mean squared slope length in a companion sRGB8
image. For this white test material the base-color slot is available to carry
that image. Both the cooker and raster uploader filter it in linear light. The
stored slopes come from the quantized base normals. For strength `s`, the fit
points the normal along the scaled mean slope and uses
`roughness_eff = (roughness^4 + s² × variance)^(1/4)`, clamped to 1.
A trace variance at or below 0.003 is within the fixture's moment quantization
tolerance. Constant normals and zero strength use the decoded material directly.
The packed B and A channels still multiply perceptual roughness and metallic.
A general material would need separate storage for moments and albedo.

The reference graph runs on the original 64×64 tile. It loads mip-zero texels
at 16×16 stratified positions in each projected pixel and shades each one before
averaging radiance. Every graph exports the upper 24 bits of the achromatic
scene-linear float into an RGBA8 target. Both hosts read the exported bytes
before display conversion. The cooker case uses an 8192×64 source with adjusted
UVs and the same original texel density. The import report must show reduction
to 4096×32. Both routes use raster mip sampling after upload.

### Reproduce the comparison

From a native checkout with an installed renderer SDK, its shader tools, a built
`ludus-cook` and `ludus_editor_tests`, and Python with NumPy 2, run the following.
Set `SDK`, `COOKER`, `EDITOR_TESTS` and `SLANGC` to their absolute paths. Select
the matching native graph profile with `--profile` (Metal shown). The generator
also includes the WGSL target used by the editor’s compiled interface.

```sh
suite=tests/scenes/materials/normal_minification
study=out/normal-minification
python3 "$suite/fixture.py" "$study" --profile metal --cooker "$COOKER"
for method in baseline candidate reference
do
  ./scripts/ludus render-graph build "$study/$method/main.lushader.json" \
    "$study/build-$method" --helper "$SDK/lib/cmake/Ludus/shaders" --compiler "$SLANGC" \
    --runtime-package "$study/$method.lurgrt"
done
cmake -S "$suite" -B "$study/consumer" -DCMAKE_PREFIX_PATH="$SDK" -DLUDUS_SLANG_COMPILER="$SLANGC"
cmake --build "$study/consumer"
python3 "$suite/study.py" sdk "$study" "$study/consumer/minification_capture"
python3 "$suite/study.py" world "$study" "$EDITOR_TESTS" --compare-hosts
```

Each host writes raw frames and a `report.json` under its output directory. Use
`--pattern wave` on both commands for a shorter distance and strength comparison.
The sweep crosses one mip transition in sixteenth-octave steps at phases 0.125
and 0.625 texels. Energy is the sum in the central 16×16 pixels. Width is the
radiance-weighted RMS radius. Position is reported both as the centroid and as
the mean location of equally bright peak pixels. Angular profiles measure the
central four pixels as a light moves from −54° to +54° in 3° steps at view/light
azimuths 0°, 45° and 90°. The report includes the full profiles, RMS width,
trapezoidal integral and maximum shoulder error between 18° and 42° on either side.

### Apple M5 Metal results

On macOS 26.6, both hosts produced byte-identical RGBA exports for all 10,875
matched frames. The native World viewport loaded each cooked scene and presented
its graph revision before raw readback. The standalone app linked the installed
macOS SDK built at `c8b3337c`. Its decoder also verified that the complete packed
mip-zero RGBA images matched the authored normals, roughness and metallic bytes
in all eleven cases.

At 64×64 the periodic-wave whole-frame device medians were as follows, in
microseconds. Each cell uses 432 timed frames after the first three requests.
The device interval covers the graph draw and excludes CPU readback and display.
At this size a one-microsecond difference does not establish a production cost.

| Host | Runtime shipped | Runtime slope fit | Cooker shipped | Cooker slope fit | 256-sample reference |
| --- | ---: | ---: | ---: | ---: | ---: |
| World viewport | 50.04 | 51.40 | 49.88 | 51.42 | 728.69 |
| Installed SDK | 50.62 | 51.54 | 50.40 | 51.13 | 730.50 |

For the periodic X-normal wave at strength 1, the following are the worst errors
over both subtexel phases. Blend error is the largest absolute error between
integer LODs. Adjacent excess is the largest change in the signed error between
successive frames. Energy uses summed scene-linear radiance. Peak, centroid and
width errors use pixels.

| Filtering route and shader | Energy blend / adjacent | Peak blend / adjacent | Centroid blend / adjacent | Width blend / adjacent |
| --- | ---: | ---: | ---: | ---: |
| Runtime mips, shipped | 2038.83 / 1222.57 | 14 / 28 | 4.07 / 5.96 | 1.78 / 1.59 |
| Runtime mips, slope fit | 250.88 / 92.84 | 15 / 28 | 1.41 / 1.40 | 0.51 / 0.50 |
| Cooker reduction, shipped | 2038.83 / 1222.57 | 15 / 28 | 4.03 / 4.95 | 1.70 / 1.57 |
| Cooker reduction, slope fit | 250.88 / 92.84 | 15 / 28 | 1.35 / 1.34 | 0.50 / 0.45 |

At phase 0.125 and a footprint of 2.83 original texels per pixel, the central
four pixels gave radiance 4.6440 shipped, 1.0883 fitted and 0.0768 resolved.
At exactly two texels per pixel the corresponding values were 0.1309, 0.3845
and 0.0794. The fit overshot the baseline at that phase of the transition.

At strength 2 the worst runtime energy blend error fell from 1233.38 to 72.51.
The cooker route gave the same two values. The brightest pixel still jumped
between competing peaks. At strength 0 the candidate reproduced the baseline
at each measured footprint. It also reproduced the baseline for the flat and
uniformly tilted controls. At azimuth 0° the supersampled flat and tilted peaks
fell at −9° and +6°. The varying pattern with matched tilt retained its +6° peak.
Its fitted centroid was 4.98° against 5.16°, and its RMS width was 18.96°
against 18.63°. Its angular integral was 1.07 against 0.09.

The equal-moment tiles matched within 0.005 mean slope and 0.002 per covariance
entry after normal packing. Their radial fourth moments were 0.00103 and 0.00434.
At azimuth 0° their fitted peaks both fell at −9°, with widths 16.58° and
16.78°. The supersampled peaks were −30° and −9°, with widths 21.16° and 21.56°.
The maximum difference between the two shoulder profiles was 0.106 in the fit
and 10.47 in resolved radiance. Rounding leaves a small difference in the
stored summaries even at a footprint covering the full tile.

Rotating the principal covariance axis by 90° exchanged the resolved X/Y widths
of 27.58° and 20.21°. At 45° both tiles gave 25.15°. The scalar fit gave
20.13°–20.14° across all three azimuths. The eight-direction isotropic control
gave resolved widths of 27.71°–27.84° and a fitted width of 20.14°. The rotated
case therefore requires directional information as well as total variance.

Reversing which slope received the smoother roughness kept both marginal
distributions fixed. At azimuth 0° the resolved peaks moved from −36° to +21°
and differed by up to 106.14 in radiance at the same light angle. Both the
shipped mip and the fit produced identical profiles for the two assignments
on both routes. The worst fitted shoulder errors were 117.08 and 120.58.
Normal moments alone cannot recover this normal–roughness correlation.

Keep the fit experimental. It reduced energy and width error during minification,
but the resolved lobe shape, orientation and joint response would need richer
information. This planar benchmark isolates texture normals from geometric
curvature, glints and mixtures of different materials.

The analytic height gradients and resolve-first reference follow Blinn. The
adjacent-frame comparison follows Becker and Max's reflected-intensity criterion.
The paired distributions test prescribed normal densities, directional filtering
and joint reflectance filtering. [Blinn (1978)](https://ohiostate.pressbooks.pub/app/uploads/sites/45/2017/09/blinn-bump.pdf),
[Becker and Max (1993)](https://people.csail.mit.edu/ericchan/bib/pdf/p183-becker.pdf),
[Kautz et al. (2001)](https://vccimaging.org/Publications/Kautz2001RBS/Kautz2001RBS.pdf),
[Han et al. (2007)](https://www.cs.columbia.edu/cg/normalmap/),
[Baker (2005)](https://renderwonk.com/publications/i3d2005-tutorial/),
[Lagarde (2017)](https://openproblems.realtimerendering.com/s2017/02-PhysicallyBasedMaterialWhereAreWe.pdf#page=31).

## Check the Hair Curls strand proxy budget

[Hair Curls](https://noobody.org/resources/#hair-curl) by Benedikt Bitterli is
the static groom for [#1374](https://github.com/The-Ludus-Project/Ludus/issues/1374).
The test uses the complete black lock in `hair-curl/models/black_hair.pbrt`.
It contains 10,000 cylindrical strands, each with 64 cubic B-spline spans.
The [PBRT archive](https://noobody.org/resources/pbrt-v4/hair-curl.zip) includes
the CC0 license. Its SHA-256 is
`a0b130cc70b5032282740964afeb85da04e70f66ecd7f374f9bed714b9bdc102`.

The prototype's ceiling is **1 GiB of combined incremental host and device
geometry memory**, including cooking, BVH build, packing, upload and retained
geometry. The workstation has 7.1 GiB of system memory shared with its Intel UHD
620 GPU. A necessary admission check charges the GPU triangle records first.
The existing reference-compute representation uses 16 float4 words per
triangle, or 256 bytes. All the remaining allocations increase that cost.

The offline preflight counts four- and eight-sided tubes with flat triangulated
end caps. It converts each uniform cubic B-spline span to Bézier form and uses
FoundationMath subdivision until the inner controls of the curve-minus-chord
differ by at most one quarter of the strand radius. This threshold controls
longitudinal centerline approximation. On a straight section the four- and
eight-sided cross-sections have maximum radial errors of about 29% and 7.6%
of the radius respectively.

| Sides | Minimum triangles | Minimum packed bytes | Refined triangles | Refined packed bytes |
| --- | ---: | ---: | ---: | ---: |
| 4 | 5,160,000 | 1,320,960,000 | 68,642,192 | 17,572,401,152 |
| 8 | 10,360,000 | 2,652,160,000 | 137,324,384 | 35,155,042,304 |

The minimum uses one segment per source span. Refinement yielded 8,575,274
longitudinal segments. On Linux with Clang 23.1.4 and an Intel Core i5-8265U,
the streamed preflight took 4.6 s with about 5 MiB of peak process RSS.
The table reports projected bytes for the packed triangle records.

Both resolutions exceed the entire cap with GPU triangle records alone. The
preflight rejects them before allocating a proxy, leaving any active scene
untouched. Evaluate a compact curve representation using native procedural
AABBs on the qualified
[Metal profile](fullscreen-rendering.md#procedural-bounds-and-triangle-motion-r16cr17c).
BVH build, tracing time and matched CPU/GPU strand captures remain pending.

The compact host cook retains one 64-byte record per cubic span with four
Bézier points, two radii, a stable strand ID and endpoint cap flags. It derives
one 24-byte procedural box per span from the control hull expanded by the
maximum radius and rounds the box outward. The offline test counts spans
before allocating the candidate and charges both host arrays and equivalent
device upload space against the same geometry budget. Over-budget and
incomplete replacements preserve the accepted host arrays.

On the complete black lock, the 640,000 records occupy 40,960,000 bytes and
the boxes occupy 15,360,000 bytes. Equal-size device copies bring the input
allowance to 112,640,000 bytes, about 107.4 MiB. With concurrent host build
load, the count took 2.89 s and the pack took 9.90 s. Peak process RSS was
59,436 KiB. The count and pack include parsing the geometry stream. The
input allowance leaves room for a hierarchy within the 1 GiB ceiling. Native
hierarchy, scratch, and traversal costs require a separate measurement.

To reproduce the count, build the test target with `LUDUS_BUILD_TESTS=ON`:

```bash
cmake --build --preset linux-clang-development --target ludus_strand_proxy_preflight_tests
mkdir -p out/hair-curls
curl --fail --location https://noobody.org/resources/pbrt-v4/hair-curl.zip \
    --output out/hair-curls/hair-curl.zip
sha256sum out/hair-curls/hair-curl.zip
unzip -p out/hair-curls/hair-curl.zip hair-curl/models/black_hair.pbrt \
    > out/hair-curls/black_hair.pbrt
LUDUS_HAIR_CURLS_GEOMETRY=out/hair-curls/black_hair.pbrt \
    /usr/bin/time -v out/build/linux-clang-development/modules/graphics/renderer/ludus_strand_proxy_preflight_tests \
    '[.strand-proxy-asset]'
LUDUS_HAIR_CURLS_GEOMETRY=out/hair-curls/black_hair.pbrt \
    /usr/bin/time -v out/build/linux-clang-development/modules/graphics/renderer/ludus_strand_proxy_preflight_tests \
    '[.strand-compact-asset]'
```

### Compare compact strand intersections offline

The [strand geometry comparison](#check-the-hair-curls-strand-proxy-budget)
uses the proxy's flat end caps and the same cubic controls and radii in both
representations. The compact candidate defines the side as the boundary of a
sweep of circular discs in the tangent's normal plane. Its radius varies
linearly over the cubic parameter. Degenerate or folded side parameterizations
are outside this test.

In a coordinate frame where the ray is the positive Z axis, write the
centerline as `(x(u), y(u), z(u))` and the radius as `r(u)`. The side must
satisfy the disc-plane equation and its circular boundary equation. Eliminating
ray distance leaves the polynomial
`(x² + y² - r²) z′² + (x x′ + y y′)²`. Recover the ray distance in the original
equations and check the finite ray interval. If the ray lies in a plane of a
side cross-section, solve the circle in that plane. An endpoint disc hit
requires a unique crossing of its plane. The side owns a rim point for a ray
coplanar with the cap.

The candidate subdivides the polynomial in exact rational Bernstein form.
When every coefficient has the same weak sign, strictly positive interior
Bernstein weights rule out an interior root unless the polynomial is
identically zero. Endpoint roots remain eligible. A work limit or a continuum
of roots produces an unresolved query. An independent 80-digit scalar solve
partitions the original polynomial at derivative roots and bisects each
monotone interval. The candidate uses the same scalar refinement only after
it has rejected intervals. The straight-cylinder distances and cap normal
provide an independent geometry control.

On 13 probes, interval rejection retained all 27 scalar roots, including
roots later excluded by the finite ray interval or surface checks. It visited
707 intervals and used 3,696 scalar bisections after pruning, compared with
9,235 in the full scalar solve. The maximum side residual, measured as the
distance from the computed hit to its cross-section rim, was about
`1.8e-59` in fixture units. The curved double crossing selected distances
2.960446 and 4.958868 when the near plane moved from 0 to 4. Reversing candidate
order preserved the accepted hit.

A second refinement pass keeps the same intervals and derivative partition. It
uses a Newton step only inside the sign bracket and otherwise takes the
midpoint. Against the 3,696 interval bisections, it used 107 polynomial and
106 derivative evaluations, preserved the accepted roots and hit distances,
and gave a maximum side residual of about `1.5e-65` in fixture units. A factored
polynomial checks close roots, a repeated root, an endpoint and a nearly
vanishing leading coefficient against their known roots. These are
high-precision solver work counts. Native execution cost and the numerical
thresholds of a finite-precision implementation remain to be measured.

The tangency fixture checks offsets at, and 0.000001 fixture units either side
of, the 0.1-radius silhouette.

| Proxy | Straight control triangles | Largest fixture triangles | Maximum common-hit distance error | Maximum normal-angle error |
| --- | ---: | ---: | ---: | ---: |
| Four sides | 12 | 2,052 | 0.04000 | 45.001° |
| Eight sides | 28 | 4,108 | 0.01124 | 22.502° |

The triangle counts include both caps. At 256 packed bytes per triangle the
largest fixture requires about 0.50 MiB and 1.00 MiB respectively. These
synthetic measurements test the geometry and pruning contract. The exact
rational candidate provides a control for the
[compact curved-strand hierarchy](#build-and-trace-the-compact-curved-strand-hierarchy).

```bash
python3 scripts/python/benchmark_strand_intersections.py
python3 -m unittest discover -s scripts/python -p test_benchmark_strand_intersections.py -v
```

The projection and polynomial rejection build on [Reshetov, *Exploiting
Budan-Fourier and Vincent's Theorems for Ray Tracing 3D Bézier Curves*,
HPG 2017, §§3–5](https://doi.org/10.1145/3105762.3105783). The scalar comparator
uses derivative partitioning from [Yuksel, *High-Performance Polynomial Root
Finding for Graphics*, HPG 2022, §3](https://www.cemyuksel.com/research/polynomials/).

### Check paired fiber scattering at a fixed hit

The circular Chiang fiber control uses a unit tangent along X. Azimuth is
`atan2(Z, Y)` and the signed offset is the transverse hit offset divided by
the fiber radius. The evaluator returns the scattering integrand per solid
angle, with the fiber measure included. It exposes R, TT, TRT and the sum of
the higher internal orders. Componentwise absorption is measured per fiber
radius. At the tangent pole the azimuth is zero. The sampler selects a lobe
by its summed RGB attenuation, then returns the total integrand divided by
the marginal density of the selected direction.

The scalar tests integrate in sine elevation and azimuth. They check the
lossless lobe energies against binary64 Fresnel and a geometric series at
normal and 80° elevations, for narrow and broad widths. The absolute energy
and density tolerance is 0.005. Two sets of 16,384 draws at grazing test the
marginal density in the lowest elevation bin. Absorption attenuates the
longer internal path more strongly than TT and leaves R unchanged.

A directional sweep compares each separated lobe with binary64
quadrature of the spherical longitudinal proposal and the closed-form
trimmed logistic azimuth. The control uses a 1.55 index, a signed offset
of 0.42, a 0.035-radian tilt, a 0.085 first-order variance and a
0.11-radian azimuth scale. Linear RGB absorption per radius is
(0.45, 0.9, 1.3). Lobe widths are measured above half-maximum and
clipped at the elevation limits. All three azimuthal widths are 22.22°.

| View elevation | Order | Azimuth peak relative to view | Incident elevation peak | Longitudinal width | Red integrated energy |
| --- | --- | ---: | ---: | ---: | ---: |
| 0° | R | −49.67° | 4.125° | 40.25° | 0.04723 |
| 0° | TT | 161.77° | −2.125° | 19.50° | 0.38171 |
| 0° | TRT | 13.22° | −9.875° | 94.00° | 0.00758 |
| 80° | R | −49.67° | −89.875° | 24.00° | 0.42862 |
| 80° | TT | 137.32° | −89.875° | 12.50° | 0.10201 |
| 80° | TRT | −35.70° | −89.875° | 40.00° | 0.01366 |

The longitudinal profile must agree within 0.2% of peak height after
matching the scale. Peak and width tolerances are one and two elevation
bins, respectively. The azimuth tolerances use the corresponding
azimuth bins. The folded pole at grazing has the first bin as the
reported peak. The distinct azimuth peaks are consistent with the
out-of-plane highlight separation in
[Marschner et al.’s measurements](https://www.cs.cornell.edu/~srm/research/hair.html).

The compute control compares 64 matched directional inputs and proposal
samples. It also compares raw linear angular integrals with common random
numbers, using eight seeds of 512 samples for each combination of optical
profile and illumination. The directional distribution drops from 1 to
0.125 below sine elevation −0.96875. The per-component matched tolerance
is `0.002 × max(1, |CPU|)`. Independent midpoint quadrature on a 2,048 × 128
grid checks each estimator's mean within six standard errors plus 0.003.

Physical Vulkan results on Intel UHD Graphics 620, Mesa 26.0.8, are shown below
for the red channel. The uncertainty is one standard error across seeds.

| View and light | Quadrature | Fiber sampling | Uniform light sampling | Balance MIS |
| --- | ---: | ---: | ---: | ---: |
| Normal, lossless, dome | 1.00000 | 1.00000 ± 0.00000 | 0.83118 ± 0.12332 | 0.99593 ± 0.00182 |
| Grazing, absorbing, dome | 0.53021 | 0.53574 ± 0.00356 | 0.44287 ± 0.13338 | 0.53611 ± 0.00367 |
| Grazing, absorbing, directional | 0.24719 | 0.25148 ± 0.00212 | 0.21483 ± 0.05752 | 0.25105 ± 0.00205 |

```bash
cmake --build --preset linux-clang-development --target ludus_reference_fiber_tests
ctest --preset linux-clang-development -R '^ludus_reference_fiber_(tests|compute)$' --output-on-failure
```

The angular control exercises native compute storage and produces no scene
images. It also builds for the Metal test path. The
[compact hierarchy and capture fixture](#build-and-trace-the-compact-curved-strand-hierarchy)
cover cooking, curved hit recovery and end-to-end transport on Vulkan.

### Trace paired straight-fiber bundle controls

The native compute test traces four orthographic pixels through one, two or
six flat-capped cylinders using identical seeds on the CPU and GPU. Each pixel
uses 512 paths per seed and four seeds. The maximum depth is eight fiber
scattering events. The caps absorb, and the background is a unit backlight
with a squared cosine falloff. The origin at each side hit continues along
the sampled direction. The next query excludes that cylinder because the
near-field event already includes its internal propagation. A path that
interacts with at least two distinct strand IDs contributes to the
cross-strand channel. The sparse and dense light controls share the same
material, and the strongly absorbing control reuses the dense layout.

Eight probe rays check the cylindrical intersection against binary64
closed-form distances and normals. These include an end cap, near clipping
that reveals the second side, exact tangency, and ±0.000001 around the
silhouette of the 0.1-radius cylinder. The distance tolerance is 0.000003 in
fixture units and the Euclidean normal tolerance is 0.00003.

| Fixture | CPU transmitted RGB | Vulkan transmitted RGB | Vulkan cross-strand RGB | Vulkan red standard error |
| --- | --- | --- | --- | ---: |
| Single dark fiber | (0.12628, 0.05943, 0.02339) | (0.12629, 0.05944, 0.02339) | (0, 0, 0) | 0.00079 |
| Sparse light bundle | (0.57356, 0.53621, 0.49056) | (0.57353, 0.53619, 0.49054) | (0.10741, 0.09597, 0.08262) | 0.00174 |
| Dense light bundle | (0.37786, 0.33865, 0.29365) | (0.37779, 0.33860, 0.29361) | (0.25948, 0.22658, 0.18947) | 0.00533 |
| Dense absorbing bundle | (0.001010, 0.000530, 0.000453) | (0.001010, 0.000530, 0.000453) | (0.000040, 0.000010, 0.000006) | 0.000053 |

The values are raw linear averages on Intel UHD Graphics 620. The largest
per-pixel, per-seed CPU/GPU difference in any transmitted or cross-strand
channel was 0.00124. The general absolute tolerance is 0.002. For the strongly
absorbing control it is `0.03 × max(0.000005, |CPU|)` to resolve its small
nonzero cross-strand contribution. Cross-strand paths carry 19% of the sparse
red output and 69% of the dense red output. This fixture motivates measuring
cross-strand scattering on the complete lock before choosing an approximation.
The [static strand capture profile](../architecture/renderer-systems.md#static-strands-in-reference-captures)
runs compact curved geometry through the reference renderer.

### Build and trace the compact curved-strand hierarchy

The renderer's compact scene builder uses the same binned SAH as its triangle
reference. The builder budgets current host data, candidate storage and scratch
before it allocates. It publishes the candidate only after bounds validation
and the build succeed. The packed compute hierarchy keeps source strand IDs and
primitive order separate. Its leaves re-evaluate bounds from the cubic controls
and radius, so the device needs no second array of primitive boxes.

Both intersectors project the cubic into a ray-aligned view. They bound position
and derivative using the Bernstein control hulls to reject each signed
half-chord against the disc plane and finite ray interval. A simple retained
root is refined on the degree-ten equation before recovering distance from the
plane. For a nearly perpendicular ray, division by the small axial speed can
amplify rounding enough to violate the radius check. Both paths then recover
the signed half-chord and check it against the original disc plane. The
regression includes a ray from the black lock at strand 7754. An axial continuum or exhausted traversal
limit reports an unresolved query. The binary32 control tolerances are 0.000025
fixture units in distance and 0.002 in normal, tangent and signed offset.

The compact CPU hierarchy for Hair Curls built 448,873 nodes in 1.94 s. It
reserved 115,200,000 bytes of host scene storage. Incremental host peak,
including the preflight's retained source and hierarchy scratch, was budgeted
at 174,080,000 bytes. Peak process RSS was 139,832 KiB. A 16 × 16 orthographic
grid across the lock's XY bounds traced in 0.115 s. It found 113 hits and no
unresolved queries. This run measures a portable compact hierarchy on the CPU.
The native Vulkan fixture compares packed BVH traversal to analytic nearest
hits and their source IDs. The packed lock uses 72,745,920 bytes. The total
peak budget including two packed copies is 319,571,840 bytes.

A manual Vulkan dispatch on Intel UHD Graphics 620 used the same 256 rays
and the full packed lock. Five GPU timestamp measurements took 51.4–53.3 ms
for closest-hit traversal, excluding allocation, upload and readback. All
statuses, primitive IDs and strand IDs matched the CPU. The maximum distance
difference was 0.00000012 metres. This timing covers closest-hit queries.
The separate capture fixture exercises multiple scattering and linear
accumulation on single fibers and six-strand bundles. It compares raw RGB,
direct and indirect outputs for four probe rays, 64 paths per ray, two
seeds and a six-event limit. Each channel group uses an absolute RGB vector
tolerance of 0.008. A rigid rotation of the single-strand geometry and
all its rays preserves the raw RGB in both traversals.

### Reproduce the saved groom comparison

Use the complete black lock from the [checked archive](#check-the-hair-curls-strand-proxy-budget).
Build a native development preset with tests and Editor render preview,
including `ludus_editor_tests` and the installable libraries and tools.
These Linux commands use the preset's pinned shader tools. Run them from
the checkout with a fresh output directory and the archive at `out/hair-curl.zip`.
The external build finds Ludus only after the install prefix moves.

```bash
build=out/build/linux-clang-development
study="$PWD/out/groom-study"
mkdir -p "$study/data"
echo 'a0b130cc70b5032282740964afeb85da04e70f66ecd7f374f9bed714b9bdc102  out/hair-curl.zip' | sha256sum -c -
unzip -p out/hair-curl.zip hair-curl/models/black_hair.pbrt > "$study/data/black_hair.pbrt"
cp -r tests/sdk_consumer/static_groom "$study/consumer"
cp "$study/consumer/lock.world.json" "$study/data/"
cmake --install "$build" --prefix "$study/stage"
python3 scripts/python/engine.py bundle-sdk-dependencies linux-clang-development --prefix "$study/stage"
mv "$study/stage" "$study/relocated"
cmake -S "$study/consumer" -B "$study/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_COMPILER=clang++-23 \
    -DCMAKE_PREFIX_PATH="$study/relocated" \
    -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
    -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val"
cmake --build "$study/build"
(cd "$study/data" && ../build/groom_capture)
QT_QPA_PLATFORM=offscreen LUDUS_GROOM_STUDY="$study/data" \
    "$build/apps/editor/ludus_editor_tests" '[.hair-curls-study]'
(cd "$study/data" && python3 ../consumer/verify.py)
```

The [fixture](https://github.com/The-Ludus-Project/Ludus/tree/develop/tests/sdk_consumer/static_groom)
uses a [groom-only World](editor-workspace.md#capture-a-static-groom).
The Editor saves it, reopens it and compares every strand ID, radius, cap
and control point before tracing. Both drivers read the same source, look
down −Z from (−4, 3.125, 2) m and capture a 1.2 × 0.15 m strip at 32 × 4
pixels. Each uses RGB absorption (0.04, 0.07, 0.11) per radius, the default
fiber optics and a unit white cosine-squared backlight peaking along −Z.
Depth 8 includes an escape query after the eighth event. Roulette is off.

Each `{editor,sdk}-{cpu,gpu}-{7,31,73,103}.raw` stores one seed's mean
over samples 0–63. Read top-left first in row order, 12 native binary32
values per pixel. The four scene-linear RGB triples are total, primary
escape, one distinct strand and multiple distinct strands. Repeated hits
on one ID remain in the single-strand term. No reconstruction, display
transform, denoising or temporal reuse enters the comparison.

Require identical Editor and SDK means per seed on the same backend.
Check the component sum to 0.000002. For each triple averaged over the four
seeds, require a CPU/GPU mean absolute component difference at most 0.005
and a maximum at most 0.05. Also bound each single- and multiple-strand
regional mean component difference by 0.005. The pixel test allows paths
to diverge near silhouettes while the regional test checks energy.

Average the red multiple-strand contribution down each column. Use zero-based
columns 12–19 for the core, 3–11 and 20–28 for the two rims. Exclude the
outside background. For each region measure the equivalent rectangular
highlight width as 0.0375 m times the sum of the profile divided by its
peak. This preserves separated peaks and measures width within the crop.
The red share divides multiple-strand radiance by all strand radiance,
excluding primary escape. Standard errors use the four independent seed
means. Successive estimates accumulate the first one, two and four seeds.

#### Hair Curls results on physical Vulkan

The [raw comparison archive](fixtures/static-groom.zip) contains both World
files, all sixteen little-endian captures and the verifier from
[`17e565ff4`](https://github.com/The-Ludus-Project/Ludus/commit/17e565ff4cdd1ee21c9b5f5c41e5f214d8799f0f).
Extract it on a little-endian host and run `python3 -O verify.py` in that
directory to repeat the measurements without a GPU. Each Editor file was
byte-identical to the corresponding relocated SDK file. The Editor test
also compared the reopened geometry against all 640,000 original spans.

On Intel UHD Graphics 620 with Mesa 26.2.4 the four-seed total RGB
difference averaged 0.003203 and peaked at 0.017868. Primary escape
matched exactly. The single-strand differences averaged 0.000034
(maximum 0.002415) and multiple-strand differences averaged 0.003210
(maximum 0.017867). These tolerances apply to the four-seed comparison.
Individual paths can visit different strands after a small numerical change.

![CPU and Vulkan crops with the same dark core between two bright rims. The multiple-strand red profiles peak around columns 6 and 25.](images/static-groom.png)

The strips show the captured means with nearest-pixel enlargement and
sRGB display encoding. The lower pair uses a fixed 4× gain to show
multiple-strand light. The plot uses the unscaled linear data.

| Region | Traversal | Single-strand RGB | Multiple-strand RGB | Multiple-strand red share | Red standard error |
| --- | --- | --- | --- | ---: | ---: |
| Core | CPU | (0.00304, 0.00288, 0.00267) | (0.01386, 0.01079, 0.00794) | 82.0% | 0.00106 |
| Core | Vulkan | (0.00309, 0.00292, 0.00272) | (0.01579, 0.01217, 0.00885) | 83.6% | 0.00077 |
| Left rim | CPU | (0.06875, 0.06478, 0.05995) | (0.07226, 0.05942, 0.04658) | 51.2% | 0.00156 |
| Left rim | Vulkan | (0.06877, 0.06479, 0.05996) | (0.07188, 0.05910, 0.04631) | 51.1% | 0.00127 |
| Right rim | CPU | (0.06000, 0.05636, 0.05195) | (0.08422, 0.06765, 0.05162) | 58.4% | 0.00206 |
| Right rim | Vulkan | (0.05993, 0.05630, 0.05190) | (0.08447, 0.06775, 0.05165) | 58.5% | 0.00135 |

Each entry below pairs the mean multiple-strand red radiance with its
equivalent width in metres.

| Region | Traversal | 64 samples | 128 samples | 256 samples |
| --- | --- | ---: | ---: | ---: |
| Core | CPU | 0.01311 / 0.120 | 0.01406 / 0.121 | 0.01386 / 0.138 |
| Core | Vulkan | 0.01732 / 0.133 | 0.01712 / 0.124 | 0.01579 / 0.134 |
| Left rim | CPU | 0.06828 / 0.167 | 0.06976 / 0.180 | 0.07226 / 0.180 |
| Left rim | Vulkan | 0.06866 / 0.176 | 0.06985 / 0.185 | 0.07188 / 0.189 |
| Right rim | CPU | 0.08396 / 0.168 | 0.08699 / 0.167 | 0.08422 / 0.168 |
| Right rim | Vulkan | 0.08626 / 0.172 | 0.08585 / 0.176 | 0.08447 / 0.176 |

Multiple-strand paths carry most of the dim core and at least half the
red strand signal at either rim. Dropping them would visibly change this
backlit lock. The core is still noisy. Its CPU width moved by 0.016 m
between 128 and 256 samples, and the pixel pitch is 0.0375 m. Retain
this comparison for higher-sample and varied-light studies before choosing
a fast approximation. This strip alone cannot establish a general model
for other densities, materials, depths or camera angles.

## Measure raster hair on the character bust

Compare the [raster hair-card lobe](../architecture/renderer-systems.md#raster-hair-cards)
with ordinary masked PBR on the engine's
[character bust](../architecture/scene-source-format.md#character-bust).
Both variants draw the same ribbons, opacity texture, cutoff, camera, and lights
in one process. The ordinary masked control clears the Hair Card scattering
model. The benchmark alternates eight blocks of 20 GPU frame durations per
variant, following three warm-up frames per block.

Build `ludus_editor_tests` with render preview. The World test writes an imported
bust project with the hair slot assigned through the inspector and its strand
aligned with the ribbons. Use the Editor tests' cooked Forward lit graph.

```bash
build=out/build/macos-clang-debug
export QT_QPA_PLATFORM=offscreen
mkdir -p out/hair-bust
LUDUS_HAIR_BUST_PROJECTS="$PWD/out/hair-bust" \
    "$build/apps/editor/ludus_editor_tests" 'World dresses the character bust*'
cat > out/hair-bust/navigation.json <<'JSON'
{"x": 0, "y": 0.116, "z": 0, "radius": 0.1, "yaw": 25, "pitch": 8, "zoom": 2.6}
JSON
LUDUS_RASTER_BENCHMARK_PROJECT="$(ls -d out/hair-bust/hair-bust-*)" \
LUDUS_RASTER_BENCHMARK_WORLD=../authoring/starter.world.json \
LUDUS_RASTER_BENCHMARK_RUNTIME="$build/apps/editor/ludus-graphs/ludus_editor_tests/editor_forward_lit/editor_forward_lit.lurgrt" \
LUDUS_RASTER_BENCHMARK_NAVIGATION=out/hair-bust/navigation.json \
LUDUS_RASTER_BENCHMARK_HAIR_CONTROL=1 \
LUDUS_RASTER_BENCHMARK_OUTPUT=out/hair-bust/hair.json \
LUDUS_RASTER_BENCHMARK_IMAGE=out/hair-bust/hair.png \
    "$build/apps/editor/ludus_editor_tests" '[.raster-mesh-light-benchmark]'
```

Use a fresh output directory for repeat runs. The JSON records the adapter,
profile, extent, and both sets of frame times. Its overdraw measurement renders
each ribbon's opacity mask in isolation and counts the covered ribbon-pixel
samples, the footprint, and the pixels covered by more than one ribbon.
Samples divided by the footprint gives the average number of covered ribbons
per pixel before occlusion by other ribbons or by the head. This metric describes
the overlap presented to the depth test. GPU fragment work also depends on draw
order, helper lanes, and hardware early depth.

Read `pass_statistics[frame][pass]` against `pass_names[pass]`. Each entry
contains `vertex_invocations`, `fragment_invocations` and `passing_samples`.
JSON `null` means unavailable. Check `has_vertex_queries`, `has_fragment_queries`,
`has_occlusion_queries` and `statistics_dropped_passes` before comparing.
The counts cover the entire physical pass, including the head and any other
geometry. The isolated `hair_control.overdraw` masks exclude that work.
Transparent texels can also invoke a shader before discard, so the two
measurements need not have equal totals.

Each measured pair alternates which frame runs first. `gpu_frame_ms`,
`cpu_render_ms` and `pass_ms` retain the timestamps-only run. Subtract each
baseline frame from the matching `statistics_gpu_frame_ms` and
`statistics_cpu_render_ms` entry and report the median paired differences.
Only attribute these differences to counter overhead when the backend
admitted the queries. See [counter semantics](../architecture/profiling-final.md#physical-raster-counts).

On Apple M5 with Metal, the ForwardLit profile at 1600×1080 in
`macos-clang-debug` produced the following whole-frame GPU timings.
The grid was hidden. Each row is a separate process, and the last column
uses differences of the medians of paired blocks.

| Run | Masked PBR median | Hair median | Median paired difference |
| --- | ---: | ---: | ---: |
| 1 | 0.921 ms | 0.936 ms | +0.018 ms |
| 2 | 0.738 ms | 0.654 ms | −0.160 ms |

The paired differences changed sign between runs. The cost of the hair lobe
remains unresolved at this workload. The overdraw maps match
pixel for pixel in both runs. Each variant covers 44,687 pixels with
123,757 ribbon samples, or 2.77 samples per covered pixel. Of those pixels,
34,941 have at least two layers.

## Measure raster skin on the character bust

Measure the [raster skin diffusion](../architecture/renderer-systems.md#raster-skin-diffusion)
against ordinary PBR on the engine's
[character bust](../architecture/scene-source-format.md#character-bust). The
benchmark compares the skin World with a matched control in the same process,
on the same device and camera. The control is the same World with every skin
material reset to its metallic/roughness surface. Measured blocks alternate
between the control and the World as authored, so clock changes affect both
variants alike. GPU frame durations differ by up to a factor of two between
processes on Apple GPUs, so do not compare two separate runs.

Build `ludus_editor_tests` with render preview. The first command writes a
project whose World holds `infinite-head-lit.gltf`, with its slot made skin
through **Make Skin**. It prints the project path.

```bash
build=out/build/macos-clang-debug
export QT_QPA_PLATFORM=offscreen
mkdir -p out/skin-bust
LUDUS_SKIN_BUST_PROJECTS="$PWD/out/skin-bust" \
    "$build/apps/editor/ludus_editor_tests" '[.skin-bust-world]'
cat > out/skin-bust/navigation.json <<'JSON'
{"x": 0, "y": 0.09, "z": 0, "radius": 0.1, "yaw": 25, "pitch": 8, "zoom": 2.6}
JSON
LUDUS_RASTER_BENCHMARK_PROJECT="$(ls -d out/skin-bust/skin-bust-*)" \
LUDUS_RASTER_BENCHMARK_WORLD=../authoring/starter.world.json \
LUDUS_RASTER_BENCHMARK_NAVIGATION=out/skin-bust/navigation.json \
LUDUS_RASTER_BENCHMARK_SKIN_CONTROL=1 \
LUDUS_RASTER_BENCHMARK_OUTPUT=out/skin-bust/skin.json \
LUDUS_RASTER_BENCHMARK_IMAGE=out/skin-bust/skin.png \
    "$build/apps/editor/ludus_editor_tests" '[.raster-mesh-light-benchmark]'
```

`LUDUS_RASTER_BENCHMARK_SKIN_CONTROL` adds a `skin_control` object to the JSON.
It holds the number of skin materials and eight blocks of 20 GPU frame
durations for each variant, `control_gpu_frame_ms` and `authored_gpu_frame_ms`.
Each block follows three warm-up frames. The image's control frame is written
beside it as `skin-control.png`. `deferred_skin_allocations` and
`deferred_skin_attachment_bytes` report the diffusion targets.

Results on an Apple M5 (macOS, Metal, `macos-clang-debug` host build), at
1600×1080, from two processes over commit `4b764a89a` with this change.
The default distance is (1.50, 0.94, 0.57) mm:

| Run | PBR control median | Skin median | Difference | Ratio | Per-block differences |
| --- | --- | --- | --- | --- | --- |
| 1 | 3.49 ms | 5.20 ms | +1.71 ms | 1.49 | 1.11–3.42 ms, median 1.64 ms |
| 2 | 3.41 ms | 5.10 ms | +1.69 ms | 1.50 | 1.12–2.17 ms, median 1.59 ms |

The skin targets are three allocations, 62,208,000 bytes (36 bytes per pixel).
That is as much again as the clustered deferred G-buffer, 62,208,000 bytes. The
control allocates none. The two diffusion passes run over the whole target; a
pixel that is not skin returns after one load. A smaller bust on screen
therefore saves less than its pixel share.

The timings are whole-frame GPU durations. Metal reports one envelope per
command encoder, labelled by its outermost scope (`Main/raster/draw`), so the
`Deferred/Lighting`, `Deferred/SkinBlur` and `Deferred/SkinComposite` scopes
have no separate timings there. A backend with per-pass timestamps is needed to
split the difference between the three passes.

![The bust's face lit by a warm key light, ordinary PBR on the left and skin on the right: skin softens the normal-map shading and the hard shadow edge across the cheek, keeps the lips and brows sharp, and carries red light into the shadow under the chin](images/skin-bust-pbr-vs-skin.png)

The crop above shows the control on the left and skin on the right, as tone
mapped by the World's graph. Skin spreads the diffuse lighting of the
normal map's pores and the hard shadow edge across the cheek, as measured skin
does. Pre- and post-scatter texturing keeps the base colour's lips, brows and
stubble sharp. Red, which scatters furthest, reaches into the shadow under the
chin. Specular highlights are unchanged.

## Paint across the Infinite head UV seam

Codex painted a teal chevron on the nape of the Ludus
[character bust](../architecture/scene-source-format.md#character-bust), then
added a continuous gold stripe inside it. Each pass needed two strokes, one
on each side of the texture. **Both joins worked on the first attempt.**
This run showed the need to match two UV coordinates, with no corrective
strokes or demonstrated seam-repair bottleneck.

| Initial paint | Revision in progress | Accepted revision |
| --- | --- | --- |
| ![Teal chevron across the nape](fixtures/uv-paint/teal.png) | ![Gold stops at the split in the center](fixtures/uv-paint/first-inlay.png) | ![Gold continues through the center](fixtures/uv-paint/gold.png) |

Compare the [unpainted view](fixtures/uv-paint/before.png),
[first teal arm](fixtures/uv-paint/first-arm.png) and
[oblique revision](fixtures/uv-paint/oblique.png). The intermediate views
show unfinished strokes. All captures use the original mesh in an unlit
WebGL 2 preview. The rear camera is orthographic and looks along positive
mesh Z. The oblique view turns by 0.48 radians.

### Timing and scope

Codex operated a local Canvas 2D line brush (UV paint study 1.0, Edge 158)
through browser controls. The study used the existing UV layout and a known
split. The original unwrap time is unknown. The
[event log](fixtures/uv-paint/events.csv) records the browser's monotonic
clock in milliseconds. The [paint revision procedure](best-effort-scene-import.md#record-a-base-color-paint-revision)
defines the evidence to keep.

| Activity | Events | Elapsed | Included second-arm interval | Repair |
| --- | --- | ---: | ---: | ---: |
| Inspect both UV borders at 4× and hide the wireframe | 2–6 | 12.541 s | — | 0 s |
| First teal endpoint through acceptance | 8–14 | 10.122 s | 3.929 s (10–13) | 0 s |
| First gold endpoint through acceptance | 17–23 | 7.494 s | 4.311 s (19–22) | 0 s |

The second-arm intervals include switching UV borders, aligning the next
endpoint and drawing the other arm. They overlap the totals. The measurements
include browser control latency, automatic capture and visual inspection.
They exclude tool setup, time between phases and the later scene cooks.
A chevron already needs two directions, so these intervals cannot isolate
the extra time caused by the split. This single agent session gives no
estimate of human painting speed.

### Replay the paint and check the join

Thanks to Lee Perry-Smith for *Infinite, 3D Head Scan*, via three.js
([CC BY 3.0 and changes](fixtures/uv-paint/LICENSE.txt)). Start with
[the source files](https://github.com/The-Ludus-Project/Ludus/tree/792fc671afd20b97b905bbbd70e2d1c078b4bd81/tests/scenes/characters/infinite-head).
In a copy of `infinite-head.gltf`, replace only the `Map-COL.jpg` URI
with [initial.png](fixtures/uv-paint/initial.png) or
[revision.png](fixtures/uv-paint/revision.png). Keep the chosen PNG, mesh
buffer, normal map and notices together. Both exports cooked with
`ludus-cook gltf` (local LUSCN v7 writer) with zero warnings or errors.
Each bundle contained the corresponding decoded RGBA8 pixels unchanged.

To recreate the strokes on the 1024 × 1024 color map, use opaque round
caps and pixel coordinates from the top left. Draw the two 18 px
`#10565b` segments from (955, 810) to (1018, 838) and (6, 838) to (69, 810).
For the revision, add two 6 px `#ffc75b` segments from (59, 814) to (6, 838)
and (1018, 838) to (965, 814).

On mesh 0, primitive 0, match vertices 4067 → 4062 of triangle 7437
with 8695 → 8694 of triangle 16274 (zero-based). Their positions and normals
match. At texture row coordinate 838 the gold stripe initially stopped on
one side, giving a red-channel difference of 239. After the second stroke
both samples were (255, 199, 91). To check beyond the center, interpolate
each edge's U at the same V and sample bilinearly in 8-bit sRGB code values,
with texel centers at half integers. Across 105 pairs from row 825 to 851
inclusive in 0.25 px steps, the largest absolute RGB channel difference
was 4.18 codes or less for each accepted map.

## Compare volume-encoded UVs after retessellation

The Infinite head scan is the representative asset for this trial. The two
exports share the same authored positions, UVs, materials and base-colour
texture. The retessellation flips disjoint interior diagonals on one chart at a
time. A separate folded-panel fixture has an explicit UV seam at `x = 0`, a
sharp crease at `y = 0`, planar and mildly nonplanar authored quads, and two
surfaces 0.4 mm apart with different UVs. The control triangulations change only the
diagonal of each declared quad. [Issue #1381](https://github.com/The-Ludus-Project/Ludus/issues/1381) · [Infinite head fixture and attribution](../architecture/scene-source-format.md#character-bust)

Before comparing UVs, require a 0.1 mm bidirectional surface bound and a
one-pixel silhouette budget in the 768 × 768 fixed orthographic view. The
orthographic gap at the two diagonals' intersection bounds the maximum
separation over each replaced convex quad. Independently sample both
triangulations against the closest point on the opposite pair of triangles.
Verify that the original crease and boundary edges retain their endpoints and
connectivity. [Botsch and Kobbelt, *A Remeshing Approach to Multiresolution Modeling*, §4](https://www.graphics.rwth-aachen.de/publication/03101/) · [Khan et al., *Surface Remeshing*, TVCG 28(3)](https://naist.repo.nii.ac.jp/record/4224/files/Surface%20Remeshing.pdf) · [Panozzo, *Demystifying Quadrilateral Remeshing*](https://cims.nyu.edu/gcl/papers/Demystifying-2015.pdf)

Use source-triangle barycentrics as the independent authored UV reference.
For changed triangles, evaluate the closest point on the corresponding
retessellated quad. Probe both declared seam sides on and just inside the
cut. On the control, probe each nearby sheet and the crease independently.
Conventional reprojection retains the exact source UV at each unchanged
vertex. Interior UVs are then interpolated in each export's own triangles.
For both exports, transform UV error through the source triangle's local
UV-to-position map and project the displacement into the fixed view. Count
singular source UV triangles explicitly and record texel and level-zero
linear RGB error for those probes as well.

Cook a single sparse volume for both geometry versions. Each stored corner
uses a 32-bit key and two binary16 UVs. The sampler interpolates eight corners
from either one position-only field or a field selected by the source chart
or control sheet. The latter counts one extra byte per triangle in each
export. Each asset has the same mapping storage budget as its two conventional
float32 UV streams combined. Require complete probe coverage and projected
error at or below 1 px at the 95th percentile and 2 px at the maximum
in every reported region. A singular source UV basis uses a 1-texel maximum
instead. The experiment caps the grid at 256 samples per axis, 256 layers,
250,000 stored corners, and 8 million cook visits.
[Tarini, Yuksel and Lefebvre, *Rethinking Texture Mapping*, §7.3](https://doi.org/10.1145/3084873.3084911)

### Reproduce the UV trial

```sh
python3.12 -m venv out/volume-uv-venv
out/volume-uv-venv/bin/python -m pip install 'numpy==2.4.2' 'Pillow==12.1.1'
out/volume-uv-venv/bin/python -O -m unittest discover -s tools/volume-uv -v
out/volume-uv-venv/bin/python tools/volume-uv/compare.py out/volume-uv
```

The output directory must be new. It receives the raw per-region metrics in
`results.json`, matched base-colour PNGs, the private `.vuv` files, and the
two ordinary, lit Infinite head glTFs with their original licence. The report
includes separate absolute texture error and drift between the two exports.
Cook time includes grid construction and writing the volume. Conventional
timing covers encoding the unchanged UV streams. Sampling times are warmed
median host nanoseconds per probe for a batch of conventional interpolations
or volume lookups. They exclude the base-colour texture sample and represent
the NumPy implementation on the measured host.

Run the offscreen native World check with an Editor test build and a supported
GPU adapter. It imports both ordinary glTF versions into saved Worlds, exports
their cooked scenes, and repeats the same camera capture after reopening each
World. It checks the cooked bytes and rendered pixels against their
pre-reopen counterparts. Each PNG is written beside the generated glTFs.

```sh
LUDUS_VOLUME_UV_HEAD_DIRECTORY="$PWD/out/volume-uv/infinite-head" \
out/build/<preset>/apps/editor/ludus_editor_tests '[.volume-uv-world]'
```

### UV trial results

The Infinite head pair changed 7,503 diagonals across 17,684 triangles. The
forward and reverse sampled surface errors were both 0.0985 mm, with a
0.09995 mm conservative bound. The 2,099 tracked crease and boundary edges
retained their positions. Five silhouette pixels changed coverage, all
within one pixel of the other mask. The control changed 48 diagonals, with a
0.03663 mm bound and identical silhouette coverage.

The table shows projected error of the alternate geometry against the source
mapping. Large seam errors are local UV-to-position extrapolations and can
exceed the viewport width. Use the texel errors and linear RGB errors in the
raw report and the fixed-camera captures to inspect those failures.
Timings are from a concurrent-workload run on macOS 26.6 arm64.

| Asset and mapping | All probes p95 / max (px) | Seam sides p95 / max (px) | Mapping bytes | Cook or encode (ms) | Sample (ns/probe) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Infinite head, conventional | 0.71 / 19.93 | 0.30 / 2.17 | 148,464 | 0.034 | 68 |
| Infinite head, 4 mm position only | 598.34 / 178,790.75 | 30,777.03 / 174,994.76 | 98,416 | 1,616 | 1,754 |
| Infinite head, 4 mm chart layers | 14.27 / 1,242.77 | 362.92 / 1,242.77 | 148,000 | 3,079 | 13,290 |
| Infinite head, 2 mm position only | 197.58 / 148,342.44 | 26,399.05 / 148,342.44 | 490,232 | 7,491 | 7,609 |
| Infinite head, 2 mm chart layers | 8.82 / 853.16 | 238.69 / 853.16 | 559,976 | 2,749 | 5,699 |
| Folded panels, conventional | 1.61 / 1.71 | 0.48 / 0.51 | 1,200 | 0.001 | 24 |
| Folded panels, 2 mm position only | 330.50 / 393.70 | 281.83 / 298.73 | 22,160 | 676 | 23,928 |
| Folded panels, 2 mm chart layers | 0.20 / 0.32 | 0.15 / 0.16 | 35,672 | 157 | 1,544 |

On the Infinite head, the 2 mm chart layers reduced inter-tessellation
drift to 0.16 px at p95 while increasing absolute error to 8.82 px at p95.
The source has 204 probes at seams whose two sides belong to the same connected
chart, so the chart selector returns the same layer on both sides. At
1 mm, the head exceeded the corner cap in both configurations with 333,384
position-only corners and 344,647 layered corners.

The 2 mm chart layers distinguished the two thin control sheets. Projected
p95 error on the front and back sheets was 0.18 and 0.25 px, respectively.
The same position-only lattice measured 251.65 and 351.17 px. At 35,672
bytes, the layered mapping used 29.7 times the 1,200-byte budget. The
1 mm layered control also met the texture budget and used 170,384 bytes.

Keep the conventional UV path for these assets. The prototype remains an
offline comparison with a private cook/load format. A World or packaged app
uses ordinary per-vertex UVs, and the reference paths retain their existing
material sampling.

## Measure the black coating shortcut on Metal

[PR #1364](https://github.com/The-Ludus-Project/Ludus/pull/1364) specializes the
reference BSDF when the resolved substrate is exactly black. To isolate the
cost of the shortcut, compare its base
`d2a0868a23cd3f882f60dd8ab199f6a1fd6219ff` with its head
`42884d70baa6343a33b3128de18cb8723e0576af`. Configure both revisions in
separate worktrees using the same macOS Clang Development preset and pinned
shader tools. Build `ludus_reference_benchmark` on both and `ludus_cook` on
the head. Run the comparison from the task worktree.

```sh
python3 scripts/python/benchmark_black_coating.py \
  --base "$base_build/modules/graphics/renderer/ludus_reference_benchmark" \
  --head "$head_build/modules/graphics/renderer/ludus_reference_benchmark" \
  --cook "$head_build/modules/content/scene_cook/ludus-cook" \
  --target "Apple M5 / Metal" --blocks 8 --output out/black-coating
```

The generated PBRT fixture is a camera-filling plane under a uniform white
environment. All layouts use the same 128 strips and GGX alpha 0.1, IOR 1.5,
and optical thickness 0.01. The cooker groups strips by material. The black
substrate occupies either one contiguous region or alternating two-pixel
stripes, mirrored at the center. The control uses the
colored substrate everywhere. Captures use 256×256 pixels, 32 samples per
pixel, seed 871 and one scattering bounce. The plane gives one coating hit per
camera path. The reported black-hit proportion comes from the strip widths.
The script checks those regions against achromatic and chromatic pixels in
the exported linear image and counts ambiguities at shared strip edges.

Each process runs two warmup captures followed by three measured captures.
The script pairs independent base and head processes, alternates their order,
and rotates the three workloads. The Metal stage timestamps bracket the
compute encoder for one reference transport dispatch. Each reported capture
value is the summed transport interval divided by the number of dispatches.
The original benchmark prints each capture total to 0.1 ms.
The script requires all 32 timestamps for each capture, matching query counts,
and raw scene-linear RGB RMS at most `1e-3` using the Euclidean per-pixel
distance from the typed reference comparison. Logs, cooked fixture hashes,
paired timing values in `results.json` and raw RGB images remain in the
result directory.

### Apple M5 Metal results

On December 2, 2026, the 8-core Apple M5 GPU ran these captures on macOS 26.6
(build 25G72). Both revisions used Clang 23.1.3 Development (`-O2`), Slang
2026.1.2, and the same Metal shader settings. Eight process pairs per layout
gave 24 measured captures per revision. The table shows the median and
full range across those captures. The paired reduction uses each process's
three-capture median, with positive values meaning lower time on the head.

| Layout | Black primary hits by strip width | Base ms/dispatch | Head ms/dispatch | Paired reduction, median (range) | Pairs faster on head |
| --- | ---: | ---: | ---: | ---: | ---: |
| Coherent | ~50% | 3.402 (1.144–4.584) | 3.381 (1.863–4.478) | +1.27% (−22.26% to +46.62%) | 4/8 |
| Interleaved | ~50% | 3.995 (1.366–4.769) | 3.867 (1.275–4.447) | +4.73% (−17.63% to +64.37%) | 6/8 |
| Colored control | 0% | 4.239 (2.703–4.794) | 3.944 (1.663–5.056) | +6.95% (−21.23% to +36.47%) | 7/8 |

All paired images were bit-identical in raw linear RGB (RMS 0 against the
`1e-3` limit), with matching query counts and complete timestamps. The
interleaved layout had eight ambiguous pixels out of 65,536 at strip edges
on both revisions. The other layouts had none. Every layout produced pairs
in both directions, and the colored control's median reduction exceeded
both black-coated layouts. This run leaves the shortcut's GPU speedup
unresolved on this target.

## Glass Chandelier in a Cornell box

In the World tab choose **Import scene…** and open a file under
`tests/scenes/specular_transport/GlassChandelier/`. Both versions ship with
the checkout. Keep the PLY files and `room.pbrtinc` beside the entry files.

| File | What to measure |
| --- | --- |
| `direct.pbrt` | Start here for direct lighting. Twelve exposed bulbs share one mesh. The gold frame occludes parts of it. |
| `scene-v4.pbrt` | The same fixture with the original rough glass. Paths through glass add substantial variance. |

The adapted [Glass Chandelier scene from Yaoyi Bai](https://github.com/VElysianP/mitsuba_scenes/tree/6665a094e38eb2ba46765ee7b0bde8e39ab728cd/glassChandelier_livingroom)
uses the Cornell-box setup from the collection for [Zhu et al., *Neural Complex Luminaires*](https://doi.org/10.1145/3450626.3459798).
The exposed-bulb version is a Ludus control. See `NOTES.txt` in that folder for
source terms, the camera conversion and material approximations.

Expect a red wall on the left, green on the right and a hanging fixture above
the centre. One enabled mesh light covers 6,528 triangles. The opaque raster
viewport shows dark glass. Use **Reference** with a 4:3 frame to see transmitted
light. Keep exposure fixed and compare linear captures within each version.
The analytic panel sampler in `SliceSamplingLuminaire` cannot target a mesh directly.

To reproduce the Editor checks, set `B` to the native build directory.
The test imports both versions in fresh projects, checks presentation and
resize, and checks the walls and frame mean at 128 × 96, depth 8, seed 1.
It writes viewport PNGs, reference PNGs and linear LUHDR files when given
an output prefix. Set `LUDUS_CHANDELIER_LONG=1` for 1,024 samples per pixel
instead of 64.

```bash
export QT_QPA_PLATFORM=offscreen
LUDUS_CHANDELIER_OUTPUT="$B/cpu" "$B/apps/editor/ludus_editor_tests" '[.glass-chandelier]'
LUDUS_CHANDELIER_OUTPUT="$B/gpu" LUDUS_CHANDELIER_GPU=1 "$B/apps/editor/ludus_editor_tests" '[.glass-chandelier]'
```

### Chandelier capture checks

On 15 December 2026, a clean Apple M5 build at `a8965e618` produced these
full-frame linear RGB means. Each row uses the same imported view. The test
also checks for red and green light on the respective walls so a bright
fixture in a dark room cannot pass by itself.

| Variant | CPU, 64 spp | Metal, 64 spp | Metal, 1,024 spp | Mitsuba, 1,024 spp |
| --- | --- | --- | --- | --- |
| Direct | 0.6685, 0.5683, 0.4432 | 0.6682, 0.5680, 0.4430 | 0.6451, 0.5511, 0.4297 | 0.6123, 0.5288, 0.4113 |
| Glass | 0.2983, 0.2608, 0.2092 | 0.2983, 0.2608, 0.2092 | 0.3056, 0.2649, 0.2134 | 0.3264, 0.2887, 0.2338 |

The independent check used Mitsuba 3.9.1 scalar RGB path tracing, depth 8,
128 × 96, a box filter, the source camera and original serialized and OBJ
meshes with the same RGB wall approximations. The control omitted the
glass in both renderers. Mitsuba used its Au conductor and default rough
distributions. Ludus used RGB gold and GGX. Channel means at 1,024 spp
differ by up to 8.8% relative to Mitsuba. The glass image remains noisy.
Use these results to check scene setup. For a sampling benchmark, use the
regions with a [difficult lighting target](#difficult-lighting-targets).

## Import Rough Flower and the double-refractive slab

In **World → Import scene…**, select a file below under
`tests/scenes/specular_transport/`. Both scenes include the meshes and textures
needed for offline import from a fresh checkout. Keep each scene’s
companion files together. Use the imported camera and Reference Capture
with a black environment. Raster preview uses an opaque approximation.

| File | What to measure | Linear scale correction |
| --- | --- | --- |
| `PureLight-Flower/scene-v4.pbrt` | The [PureLight](https://github.com/pedrovfigueiredo/purelight) filament through nested shells and petals | ×64 |
| `PureLight-Flower/with-receivers.pbrt` | Illumination on an added matte floor and wall | ×64 |
| `SMS-Figure18/scene-v4.pbrt` | [SMS Figure 18](https://github.com/tizian/specular-manifold-sampling) floor caustic through two glass interfaces | ×16 |

The fixed scale fits each emitter under the 10,000-nit limit. Apply it only
when undoing that reduction. The scene folders include source credits
and conversion details in `NOTES.txt`. The Flower uses single-scattering
GGX with the six source roughness values and omits interface tint. Five of
those interfaces leave their distribution unspecified in the source.
The mesh fixture needs a transport integrator. The analytic panel graph
cannot sample it directly. Compare methods with identical converted inputs,
depth and filtering. The SMS paper's path filter is separate from its scene.
RT1 does not resolve the slab's caustic at a practical budget. See
[which sampler it needs](#which-sampler-the-sms-slab-needs) before comparing methods.

To verify the checked-in files and all five imports offline, use Python 3.10+
and a built `ludus-cook`. The optional second command recreates the assets from
pinned upstream sources in a new output directory and checks their SHA-256
digests. Omit `--download` to reuse a populated cache offline.

```bash
python3 tests/scenes/specular_transport/prepare.py --cook /path/to/ludus-cook
python3 tests/scenes/specular_transport/prepare.py --download --cache out/scene-cache --output out/scenes
```

### Check the Flower viewport and filament path

Run the opt-in Editor test from the repository root with a GPU-backed build.
Set `B` to your build directory. The output prefix is optional.

```bash
export QT_QPA_PLATFORM=offscreen
LUDUS_FLOWER_OUTPUT="$B/flower-cpu" "$B/apps/editor/ludus_editor_tests" '[.purelight-flower]'
LUDUS_FLOWER_OUTPUT="$B/flower-gpu" LUDUS_FLOWER_GPU=1 "$B/apps/editor/ludus_editor_tests" '[.purelight-flower]'
```

The test imports the bundled files into a fresh project, waits for a project
frame, checks the viewport response to Work Light and exposure, restores both
settings and resizes the view. Inspect `-inspection.png` for the petals.
The opaque raster pass can hide the enclosed filament in `-viewport.png`.
The inspection light never enters the reference capture.

The linear `.luhdr` capture uses the imported camera at 64 × 64, 64 samples
per pixel and depth 64. Seed 118453 was selected to exercise a rare filament
path at zero-based pixel (31, 33). Check that pixel for indirect radiance.
Do not use this seed to estimate brightness or compare sampling efficiency.
A separate seed 1 run at 32,768 samples per pixel returned zero throughout.
A converged image for the converted scene remains unavailable. The
[difficult lighting study](#difficult-lighting-targets) measures its escaped light
and receiver lighting separately.

## Difficult lighting targets

This study decides which parts of the [Glass Chandelier](#glass-chandelier-in-a-cornell-box)
and [Rough Flower](#import-rough-flower-and-the-double-refractive-slab) have a
reference that can judge a sampling technique. It ran on 23 December 2026 for
[#3842](https://github.com/The-Ludus-Project/Ludus/issues/3842).

| Fixture | Decision |
| --- | --- |
| Chandelier, exposed bulbs | **Use as a target.** Two different strategies agree on all five walls and the fixture. |
| Chandelier through glass, walls | **Use as a target.** Light tracing gives each wall within 0.11%. RT1 confirms them to about 1%. |
| Chandelier through glass, the fixture itself | **Unconfirmed.** RT1 repeats within 0.4%, but no second strategy can see it. |
| Flower, escaped light | **Use as an energy ledger** for this conversion at depth 64. It says nothing about an image. |
| Flower, light on the floor and wall | **Unconfirmed.** Light tracing repeats within 0.6%. RT1 finds no light to compare. |
| Flower, camera image | **Unresolved.** 134 million camera paths returned black. |
| Flower, bare filament, no light bouncing off the coil | **Use the floor and wall as a target**, since the 28 December fix. Both strategies agree within 0.02%. |
| Flower, bare filament | **RT1 is incomplete here.** It misses the light that bounces off the coil first. |

A target holds for the stated conversion, camera, box filter and depth. It
does not describe the authors' renders or the light beyond the depth limit.

### How a region qualifies

`ludus_reference_target_study` traces the same cooked scene in two ways. The
camera strategy runs RT1's own CPU paths. The light strategy starts at the
emitters, follows the light and connects each matte or metal surface to the
camera. It cannot connect a glass surface, so it leaves the fixture out when
glass is present. It is a CPU test diagnostic and does not add an estimator to
RT1. [#3760](https://github.com/The-Ludus-Project/Ludus/issues/3760) decides
whether light tracing should become one, on CPU and GPU together.

`config/reference_targets.json` fixed the inputs, seeds, regions and tolerances
before the measured runs. Every run has 32 independent batches. A region
becomes a target when it passes both checks:

- **It is precise.** The 95% interval is within 1% of the mean, no single
  contribution carries more than 1% of the region, and leaving out any batch
  moves the mean by less than the interval.
- **The other strategy agrees.** The means differ by at most 3% and 3.5
  standard errors.

The second check matters. On the bare filament RT1 repeats within 0.1% and is
still 22% too dark.

Three analysis rules were added after the first results. No tolerance or seed
changed.

- A target needs both checks. The agreement limits were already fixed.
- The single-contribution limit also applies to escaped light.
- Pixels that see the wire are kept apart in the `exposed` control as well as
  in `bare`.

### Chandelier results

Values are linear luminance means at 128 × 96 and depth 8, with 95% intervals.

| Region | Exposed, RT1 | Exposed, light | Glass, RT1 | Glass, light |
| --- | --- | --- | --- | --- |
| Ceiling | 0.4917 ±0.52% | 0.4899 ±0.06% | 0.2256 ±0.96% | 0.2250 ±0.10% |
| Floor | 0.3854 ±0.43% | 0.3838 ±0.07% | 0.1856 ±1.22% | 0.1862 ±0.11% |
| Red wall | 0.1378 ±0.43% | 0.1378 ±0.06% | 0.0606 ±0.96% | 0.0609 ±0.09% |
| Green wall | 0.2477 ±0.55% | 0.2482 ±0.06% | 0.1116 ±1.22% | 0.1115 ±0.10% |
| Back wall | 0.7711 ±0.28% | 0.7714 ±0.05% | 0.3388 ±0.50% | 0.3396 ±0.09% |
| Fixture | 4.431 ±0.55% | 4.419 ±0.06% | 2.181 ±0.39% | Not estimated |

**Light tracing is far cheaper on the walls at equal time.** Through glass, RT1
needs 142 to 711 times the CPU time for the same variance. The smallest lower
bound of the 95% intervals is 73 times. For exposed bulbs the range is 58 to
137 times. These ratios cover the walls on one CPU and leave out the fixture,
which needs camera paths.

**Turning roulette off is inconclusive.** Five of six intervals include no
difference. One wall favours no roulette by 3.1 times (1.5 to 6.0), which is weak
evidence across six regions.

Of the light launched inside the glass bulbs, 12.5% leaves the open room, 31.8%
is absorbed by the walls and 2.7% by the metal. The rough glass model discards
37.3%, because it follows a single reflection or refraction at each surface.
Another 15.4% is still travelling at depth 8. A deeper capture would be brighter.

### Flower results

The filament radius is about 3.7 µm. In 64 × 64 captures a random ray almost
never meets it, and light sampling cannot reach it through glass. A black RT1
image is therefore expected, and more samples do not fix it in practice.

The three questions have separate answers.

**How much light escapes?** This uses `scene-v4.pbrt`, with no added receivers.

| Outcome | Imported white filament | Authored filament reflectance |
| --- | --- | --- |
| Escaped | 29.9% ±0.1 | 28.0% ±0.1 |
| Discarded by the rough glass model | 41.3% | 38.6% |
| Absorbed by filament and frame | 14.5% | 20.6% |
| Lost at bent shading normals | 6.9% | 5.9% |
| Still travelling at depth 64 | 7.5% | 7.0% |

The launched power matches area × π × radiance to 2 parts in a million, and
each batch accounts for all of it within 1e-12. The last row is unresolved
light, so a deeper trace could raise the escaped share. About 0.6% of the launched
light leaves through open edges in the converted glass and counts as escaped.
The evidence file also has 32 fixed direction bins with intervals.

**How much reaches the floor and wall?** In `with-receivers.pbrt`, 12.8% of the
launched light first lands on them. Light tracing gives a mean of 1.126e-5 ±0.57%
on the wall and 1.897e-5 ±0.41% on the floor.

**What does the camera see?** Nothing usable. Light paths cannot connect
the petals to the camera, and RT1 found no contributing path.

### The importer changes the filament

The importer gives every PBRT area light a
[white surface](best-effort-scene-import.md). The Flower filament was authored
with reflectance 0.85, 0.75 and 0.6. About a quarter of the emitted light hits
the coil again, so the white surface returns too much. Using the authored
values lowers the floor and wall by about 7%. Compare methods on the same
conversion and state which one you used. Pass `emitter=0.85,0.75,0.6` to the
study tool for the authored surface.

### RT1 and the bare filament

Removing the glass and metal leaves a filament that both strategies can sample.
RT1 is still too dark there, for two reasons:

| Difference | Cause |
| --- | --- |
| Pixels that see the wire: RT1 finds 0.2% of the light | Camera rays miss a wire this thin. |
| Floor and wall: RT1 is 22% darker | Light that bounces off the coil first is never found. |

The study first found a third loss. With a black filament, where nothing bounces,
RT1 was still 1.3% to 1.8% darker because its shadow rays hit the light they aimed
at. [#4069](https://github.com/The-Ludus-Project/Ludus/issues/4069) fixed it on
28 December 2026 by
[ending shadow rays before their endpoint](../architecture/renderer-systems.md#exclude-a-shadow-rays-own-endpoint).
The `bare-black-camera` and `bare-black-light` runs now agree, with the seeds and
tolerances unchanged:

| Region | RT1 compared with light tracing, before | After | Standard errors apart, after |
| --- | --- | --- | --- |
| Wall | −1.81% | −0.02% | 0.3 |
| Floor | −1.34% | +0.02% | 0.2 |

The study's evidence file keeps the original runs.

### CPU and GPU comparison

Each pair uses seed 871 and 64 samples per pixel, or 256 for the bare filament.
The original study ran RT1's GPU compute traversal on an Intel UHD Graphics 620.

| Scene | GPU compared with CPU, before the fix | Meaning |
| --- | --- | --- |
| Exposed bulbs | −0.09% | The GPU was darker in 1,327 of the 1,335 pixels that differed by more than 0.5%. |
| Through glass | +0.6% ±0.5% | 47 of 12,288 pixels differ by more than 0.5%. A few diverging paths dominate. |
| Flower with receivers | Identical | Both images are black, so the match proves nothing about the lighting. |
| Bare filament | −26% | The GPU lost much more direct light than the CPU. |

The shadow fix was measured on llvmpipe, a software Vulkan device, with the
same captures before and after. The bare filament here has a black coil.

| Scene | Before | After |
| --- | --- | --- |
| Bare filament, wall | −21.9% | −0.02% |
| Bare filament, floor | −21.0% | +0.002% |
| Bare filament, pixels that differ by more than 0.5% | 4,096 of 4,096 | 787 of 4,096, darker in 406 |
| Exposed bulbs, whole image | −0.09% | −0.03% |
| Exposed bulbs, pixels that differ by more than 0.5% | 884 of 12,288, darker in 880 | 8 of 12,288, darker in 4 |

![Bare filament pairs before and after the fix. Before, the GPU image is darker than the CPU image everywhere, shown as solid blue. After, the comparison is almost white.](../assets/renderer/bare-filament-shadow-endpoint.png)

*Black Flower filament lighting a wall and floor, 64 × 64, 256 samples per pixel. The
right column shows where the GPU is darker (blue) or brighter (red) than the CPU;
full colour is 25%.*

The remaining filament pixels differ in both directions, so the GPU is no longer
darker overall. The Intel adapter has not rerun the fix. Metal, D3D12, WebGPU and
native ray queries have not run these pairs. The
[GPU coverage ledger](gpu-coverage-ledger.md#ledger) lists them, and
[#4399](https://github.com/The-Ludus-Project/Ludus/issues/4399) tracks the runs.

### Which sampler the SMS slab needs

The [double-refractive slab](#import-rough-flower-and-the-double-refractive-slab)
is the showcase for sampling light through smooth glass in Zeltner, Georgiev and
Jakob's *Specular Manifold Sampling* ([Figure 18 and §§5.5–5.6](https://doi.org/10.1145/3386569.3392408)).
The paper compares its method with path tracing and an earlier manifold method,
but not with tracing from the light. This check tests light tracing on the slab.

**Try light tracing first where the camera sees the floor directly.** Consider a
manifold sampler for the floor seen through the glass. That is 19% of
the frame, and light paths cannot connect to the camera there.

Values are linear luminance means of the imported scene at 128 × 128 and depth 8,
with 95% intervals. The two runs used similar CPU time.

| Region | RT1, 384 spp, 31 CPU s | Light, 4.8 million particles, 45 CPU s |
| --- | --- | --- |
| Caustic, brightest 10% of the floor | 0.0170 ±71% | 0.03132 ±0.49% |
| Rest of the floor | 0.00457 ±68% | 0.00451 ±0.40% |
| Floor seen through the glass | 0.0268 ±100% | Not estimated |

One path supplied a third of RT1's caustic light. Its error is
too uncertain to quote an exact speedup, but per-pixel variance at equal CPU time was
thousands of times higher than for light tracing.

RT1 is also too noisy here to confirm the light tracer. A control made the lamp
10 times wider and 100 times dimmer, so camera paths could find it through the
same glass:

| Region, wide lamp | RT1 | Light | Difference |
| --- | --- | --- | --- |
| Whole floor | 0.1295 ±0.95% | 0.1296 ±0.39% | 0.04% |
| Same caustic pixels | 0.0252 ±8.8% | 0.0255 ±0.88% | 1.4% |

The control supports the light tracer on this glass. It does not make the
original slab a target under the [rules above](#how-a-region-qualifies),
because RT1 never resolved the small lamp. No manifold sampler ran here, so the
check does not rank one against light tracing.
[#1956](https://github.com/The-Ludus-Project/Ludus/issues/1956) owns that comparison, and
[#3760](https://github.com/The-Ludus-Project/Ludus/issues/3760) owns light tracing in RT1.

The check ran on 23 December 2026 at `3188f779a` on an Apple M5 CPU. It is
exploratory and sits outside the frozen study. The caustic pixels came from a separate pilot
(seed 900000, 4 batches of 200,000 particles). Costs are process CPU time because
other work was running. As a tool check, two published chandelier batches
were reproduced to 1 part in 10⁸.

To repeat it, build the two tools as below, then cook the slab and run each strategy:

```bash
"$B/modules/content/scene_cook/ludus-cook" pbrt tests/scenes/specular_transport/SMS-Figure18/scene-v4.pbrt out/slab
mkdir -p out/slab-camera out/slab-light
"$B/modules/graphics/renderer/ludus_reference_target_study" out/slab out/slab-camera camera \
  width=128 height=128 depth=8 samples=24 batches=16 seed=1000
"$B/modules/graphics/renderer/ludus_reference_target_study" out/slab out/slab-light light \
  width=128 height=128 depth=8 samples=300000 batches=16 seed=2000
```

For the control, scale the four corners in `light.ply` by 10 about their centre and
set the radiance to 62.5. It used seeds 3000 and 4000 with 24 samples per pixel
and 80,000 particles per batch.

### Reproduce the study

Build `ludus_reference_target_study` and `ludus-cook` in Release and set `B` to
the build directory. The full run took over two hours on a shared
four-core laptop. It needs no GPU.

```bash
python3 scripts/python/reference_targets.py run --output out/reference-targets \
  --tool "$B/modules/graphics/renderer/ludus_reference_target_study" \
  --cook "$B/modules/content/scene_cook/ludus-cook"
python3 scripts/python/reference_targets.py analyze --output out/reference-targets
```

`run` stops if a cooked scene differs from the frozen SHA-256. Finished runs
are kept, so you can continue after an interruption. Use new seeds
when you change a tolerance or region.

The [evidence file](../assets/renderer/difficult-lighting-targets.json) records
the device, revision, settings, batch means, flux and raw file digests. The runs
used an Intel Core i5-8265U with eight threads. Other work was running on the
machine, so costs use the median batch time.

## SMS Figure 17 rough reflector

`tools/sms-benchmark` reproduces Figure 17 of Tizian Zeltner, Iliyan Georgiev and
Wenzel Jakob, *Specular Manifold Sampling for Rendering High-Frequency Caustics
and Glints*, SIGGRAPH 2020, [doi:10.1145/3386569.3392408](https://doi.org/10.1145/3386569.3392408).
The [authors' code and scenes](https://github.com/tizian/specular-manifold-sampling)
are pinned to `1f0e40342a8760450d5aa6202ea096feaa70256a`. Acquisition is explicit;
the scene descriptions, Gaussian normal map, floor texture and reference optical
data are hash checked. Preserve the upstream license and texture README.

The original scene has a small rectangular area light, a normal-mapped gold
rectangle and a diffuse tiled floor. It uses isotropic **Beckmann** roughness
`0.005`, `0.02` and `0.1`, slope-space normal interpolation, Gaussian pixel
filtering and a maximum path depth of six. Gold optical constants use the
reference renderer's spectral-data-to-RGB conversion. Replacing this material
with GGX or interpolating RGB normals changes the experiment. The public engine
reference material path does not yet represent this exact combination.

Two executions have different, explicit purposes:

- `render_original.py` runs the actual authors' scalar RGB SMS and filtered path
  tracer. It preserves geometry, materials, lighting and pixel filtering. Image
  extent, seed, sample cap, timeout and CPU thread count are recorded overrides.
  The supplied upstream `render.py` currently requests one second, whereas the
  paper's Figure 17 reports five minutes; choose the budget explicitly.
- `render_connections.py` executes sampling, connection transport, shading and
  accumulation in LUSL kernels on a physical GPU. Its declared integral is only
  **camera → diffuse floor → rough gold → area light**, with pixel-centre rays
  and level-zero bilinear textures. Camera hits on the gold are outside this
  integral and remain black. It retains every floor pixel, including contact
  regions. This is a headless research harness using Ludus's pinned shader
  compiler and FoundationMath, not an imported World/editor viewport or a full
  reference path tracer. Its images must not be treated as full-integrator
  parity with the original Mitsuba renders.

### Set up the reference and assets

Use Python 3.12 and a separate environment. The optional requirements do not
enter installed Ludus host tooling. Provide the project's prepared CMake/Ninja
and Slang tools, or equivalent declared reference-build tools.

```bash
python3 -m venv out/sms-env
source out/sms-env/bin/activate
python -m pip install -r tools/sms-benchmark/requirements-reference.txt
python tools/sms-benchmark/setup_reference.py acquire --upstream out/sms-upstream
python tools/sms-benchmark/setup_reference.py build --upstream out/sms-upstream \
  --build-directory out/sms-build --output out/sms-build-record \
  --cmake out/host-tools/venv/bin/cmake
python tools/sms-benchmark/benchmark.py prepare --upstream out/sms-upstream --output out/sms-figure17
python tools/sms-benchmark/render_original.py --original out/sms-figure17/original \
  --mitsuba out/sms-build/dist/mitsuba --output out/sms-original \
  --extent 128 --samples 16 --seconds 600 --threads 4
```

The last command is a fixed-sample reproduction, not an equal-time comparison.
For timed runs, increase the sample cap and set the timeout explicitly. A very
short timeout can leave unvisited pixels nonfinite; the wrapper rejects such an
image and retains its EXR/log. Apple Silicon compatibility changes affect
libpng headers/SIMD selection, a build-time RGB table generator's rpath, legacy
Enoki diagnostics and the debugger trap. Transport sources remain unchanged;
the build record contains the commands, dependency revisions and patches.

### Validate and compare the portable proposals

The CPU oracle preserves the original slope interpolation, shading frame,
Beckmann distribution and Smith approximation. GPU checks compare raw
intersections, normals, nonzero narrow highlights, connection contributions and
analytic derivatives. Independent central differences check the CPU derivatives.

The experimental slice proposal uses a triangulated **surrogate of the inverse
sampling map**, conditioned on the fixed receiver and light centre. It enumerates
all regular inverse triangles, selects branches with inverse-determinant weights,
keeps null outcomes, and mixes ten percent uniform reflector-area sampling for
support. Conservative seed-space bins accelerate enumeration. The physical
integrand still evaluates the original continuous normal map and Beckmann BSDF.
A minimum guide alpha broadens only the proposal to tolerate interpolation error;
it does not change physical roughness. This is not an exact nonlinear BSDF-map
inversion, nor does finite-precision replay certify its mathematical density.

Portable SMS uses offset-normal sampling, a smoothed LEAN initialization,
analytic slope-map derivatives and independent re-hit trials. It estimates its
own solver's basin probabilities. Its constraints, tolerances and UV re-hit
criterion differ from the original angle-difference solver. CPU FP64 and GPU
FP32 may reach different valid branches; constraint checks and estimator/probe
checks are distinct requirements. Report the finite Bernoulli cap and every
capped sample rather than claiming an uncapped unbiased implementation.

```bash
python -m unittest discover -s tools/sms-benchmark -v
python tools/sms-benchmark/benchmark.py validate --upstream out/sms-upstream \
  --output out/sms-material-check --compiler out/shader-tools/slang/bin/slangc
python tools/sms-benchmark/validate_affine.py --upstream out/sms-upstream \
  --output out/sms-affine-check --compiler out/shader-tools/slang/bin/slangc
python tools/sms-benchmark/validate_transport.py --upstream out/sms-upstream \
  --output out/sms-transport-check --compiler out/shader-tools/slang/bin/slangc
python tools/sms-benchmark/render_connections.py prepare --upstream out/sms-upstream \
  --output out/sms-connections --extent 32 --resolution 64
python tools/sms-benchmark/quadrature_reference.py --prepared out/sms-connections \
  --output out/sms-connection-reference --samples 1048576 --replicates 16 \
  --compiler out/shader-tools/slang/bin/slangc
python tools/sms-benchmark/render_connections.py run --prepared out/sms-connections \
  --output out/sms-connection-comparison --seconds 15 --runs 3 \
  --reference-samples 33554432 --reference-directory out/sms-connection-reference \
  --compiler out/shader-tools/slang/bin/slangc
python tools/sms-benchmark/estimate_cpu.py --upstream out/sms-upstream --output out/sms-cpu-probes
python tools/sms-benchmark/check_integral.py --upstream out/sms-upstream --output out/sms-integral-check
python tools/sms-benchmark/estimate_cpu.py --upstream out/sms-upstream \
  --output out/sms-cpu-mis --methods connection-mis --samples 65536
python tools/sms-benchmark/analyze_results.py --runs out/sms-connection-comparison \
  --reference out/sms-connection-reference --output out/sms-analysis \
  --quadrature out/sms-integral-check --cpu-probes out/sms-cpu-probes --cpu-mis out/sms-cpu-mis
```

Each output directory must be new. GPU execution requires `wgpu`, a physical
adapter and timestamp-query support; software fallback is rejected. The uniform
layout and sampler policy constants have one owner in `layout.py`, which emits
the corresponding LUSL header, `layout.luslh`. Portable methods compile into
separate entry points, avoiding unused solver code in the inexpensive baseline.

The kernels in `tools/sms-benchmark/shaders` are LUSL: a `.luslh` library per
stage and a `.lusl` file per parity or render entry point. Each GPU driver
lowers its kernel with `luslc` before compiling it with the pinned Slang
compiler (`scripts/python/lusl_compute.py`), and binds every buffer by the slot
constant the lowering writes. Pass `--luslc <path>` to choose the compiler;
without it, the driver builds the host compiler with `./scripts/bootstrap-luslc`.
The rough-pair kernels include the `rough_pair_slice` template's
`rough_pair_transport.luslh` directly.

The connection-MIS baseline combines uniform reflector-area and cosine-weighted
floor sampling. The recommended reference uses independently shifted Hammersley
points for both charts, uniform area-light endpoints and balance MIS. It uses
neither slice guides nor Newton roots. Each shift estimates a complete image;
uncertainty comes from variation across shifts, rather than treating correlated
points as independent. Increase reference samples when its empirical relative
standard error exceeds two percent. CPU tensor quadrature checks selected pixels
without either sampler and reports resolution convergence. Neither check is a
certified global error bound. The older slice/connection mixture reference remains
available for experiments, but its rare outliers made it unsuitable for this run.

Timing includes completed submission, parameter update and timestamp readback.
Compilation/warm-up and receiver-dependent table preparation are separate and
must be included when discussing cold start or motion. Methods rotate order
across independent seeds; timing-only extensions match completed wall budgets
and retain the initial arrays. Report actual time mismatch, GPU time, sample
counts, nulls, caps, memory, raw linear error and reference uncertainty. At this
small image size, per-band submission/readback overhead and GPU occupancy affect
rankings. The reference parallelizes over sample blocks; its throughput must not
be presented as a matched implementation comparison with the serial per-pixel
samplers. No denoising, outlier clamping or temporal reuse enters these measurements.

This experiment does not establish superiority over present-day SOTA. The
released [PSMS-ReSTIR](https://graphics.cs.utah.edu/research/projects/psms-restir/)
ReflectivePlane uses zero roughness and a finite-roughness port needs its own
matching-integral validation.

### Coupled two-rough-reflection sampler

Run this asset-free analytic fixture with the benchmark dependencies above.
Select a new output directory for each run.

```bash
python tools/sms-benchmark/benchmark_rough_pair.py \
  --compiler out/shader-tools/slang/bin/slangc --output out/rough-pair-gpu \
  --budget gpu --seconds 0.25 --runs 3
python tools/sms-benchmark/benchmark_rough_pair.py \
  --compiler out/shader-tools/slang/bin/slangc --output out/rough-pair-wall \
  --budget wall --seconds 0.50 --runs 3
```

The fixture isolates the transport from a fixed receiver through two rough
reflections to a fixed emitter. Two square patches face each other at a unit
separation. The endpoint-to-patch normal distances are also one unit. Every
estimator uses the same scalar, scene-linear path integral over the two
patches, including all three geometry factors and both BSDFs. The endpoint
positions index separate receiver integrals. All three segments are
unobstructed and both lobes have finite roughness.

Thanks to Shlomi Steinberg, *Slice Sampling: Importance sampling with an
auxiliary map* (University of Waterloo draft), sections 4, 6.5 and 7, for the
fresh proposal and same-seed shift. The benchmark uses a reciprocal rough
lobe: a Gaussian of the sum of the two warped slopes, with componentwise
warp `w(t) = t (1 + k |t|)`. The frozen conditional samples by subtracting the
known warped slope from a Gaussian residual and applying the inverse warp.
The conditional PDF includes the sampled slope's warp derivative. The BSDF
itself uses the symmetric Gaussian factor. Its hemispherical reflectance is
bounded by one because the warp derivative is at least one and the
projected-solid-angle measure per unit slope area is at most one.

- **Fresh slice.** Each axis couples the two patch coordinates through
  their shared segment. Eliminating the coordinates leaves a strictly
  increasing scalar equation bracketed by zero and the uncoupled separation.
  Each full-plane seed therefore has exactly one root. The finite patches
  restrict the chart, and roots outside either patch count as zero-valued
  draws. The Gaussian seed density times the full path-to-seed determinant is
  the proposal subdensity in product area measure. An unresolved numerical
  solve fails the benchmark.
- **BDPT with MIS.** The fixed-endpoint baseline uses the three ways to split
  the two internal vertices between the subpaths. It samples the two
  endpoint directions independently, or extends one cosine-sampled endpoint
  direction by one BSDF sample from either side before connecting to the
  opposite endpoint. It chooses one split uniformly per draw and evaluates
  all three PDFs in the same area measure for one-sample balance MIS. See
  [Veach, Chapters 9 and 10](https://graphics.stanford.edu/papers/veach_thesis/).
- **Same-seed shift.** Draw a source path at a receiver offset by 0.4 units
  and replay its two Gaussian residuals at the target receiver. The matched
  chart is unique. The forward area Jacobian is the ratio of source to
  target path-to-seed determinants. The shifted PDF is the source PDF
  divided by that Jacobian. Mix shifted and fresh target draws equally.
  Reverse mapping determines where the shifted proposal contributes to the
  mixture PDF. The fresh half covers paths whose reverse root lies off the
  source patch. The experiment generates source paths on demand and times
  that work. See [Lin et al., GRIS](https://research.nvidia.com/labs/rtr/publication/lin2022generalized/)
  for the support contract for shift mappings.

The float64 CPU oracle uses bracketed bisection, and the GPU kernel
uses safeguarded Newton iteration. The parity probe compares 4,096 matched
draws per method, including patch membership, positions, proposal densities
and raw contributions. It checks GPU shift round trips against the original
source positions and checks the Jacobian against a CPU finite difference.
The benchmark integrates the physical contribution directly by Gauss–Legendre
quadrature at orders 30 and 34, splitting at slope sign changes. Each
receiver estimate must agree with the refined integral within six estimated standard errors plus an absolute
tolerance of `1e-5`. `--probe-only` runs the paired checks without timing or
quadrature. The timed comparison uses physical GPU timestamps or completed
wall time, with independent seeds and rotated estimator order. Cold shader
compilation, warm-up and final output readback are outside both budgets.
Read `report.json` for actual budgets, counts, null rates and RMSE, and
`linear.npz` for raw per-receiver values and errors.

On Apple M5 Metal with Slang 2026.1.2 and wgpu 0.32.0, the two quadrature
orders differed by at most `3.22e-10` over the 8 × 8 receiver grid. The paired
probe checked 1,382 accepted shifts, with a maximum round-trip coordinate
error of `4.72e-6` world units and a maximum absolute Jacobian discrepancy of
`6.99e-6` against the CPU oracle. The probe also exercised 282 fresh draws
outside the shifted support.

| Estimator | Median RMSE at 0.25 s GPU | Median RMSE at 0.50 s wall | Approximate null rate |
| --- | ---: | ---: | ---: |
| Fresh slice | 6.93e-6 | 7.53e-6 | 13.2% |
| Fixed-endpoint BDPT with MIS | 3.78e-4 | 3.67e-4 | 90.5% |
| Same-seed shift and fresh mixture | 7.75e-6 | 7.74e-6 | 19.5% |

The medians are over three trials with seeds 1000–1002. Actual timed budgets
were 0.2501–0.2508 GPU seconds and 0.5000–0.5027 wall seconds. Fresh slice
reduced median wall-time RMSE by about 49× relative to BDPT with MIS on this
fixture. Generating source paths on demand gave the shift mixture slightly
higher median RMSE than fresh slice in both budgets.

The [rough pair render graph template](render-graph-ray-passes.md#preview-two-rough-reflections-with-slice-sampling)
shares this sampler. The equal-time measurements below use the benchmark's
workgroup cache, while the authored graph runs two passes through a graph Buffer.

#### Reproduce the RT1 regional comparison

**Prefer fresh slice for both crops in the exploratory 2.5 s comparison.**
On Apple M5 Metal, slice had lower mean RMSE, low-band RMS and p99 absolute
error in both crops. Each gap exceeded two combined run standard errors.
Completed loop wall times ranged from 2.501 to 2.579 s. All 16 timed
loops met the 5% tolerance. Including setup, warm-up and final readback
would put slice-4 and bdpt-mis-4 over the limit. Whole-frame RMSE agreed with the crops, but hid the difference
between the smooth and caustic error magnitudes.

| Crop | Method | Signed mean ± SE | Mean RMSE | Low RMS | p99 absolute |
| --- | --- | ---: | ---: | ---: | ---: |
| Smooth | slice | −6.49e−8 ± 3.16e−7 | 3.12e−6 | 1.52e−6 | 7.62e−6 |
| Smooth | bdpt-mis | 5.10e−5 ± 5.91e−5 | 4.65e−4 | 2.47e−4 | 1.15e−3 |
| Caustic | slice | −4.19e−6 ± 2.11e−6 | 2.52e−5 | 1.19e−5 | 5.46e−5 |
| Caustic | bdpt-mis | 2.22e−4 ± 1.82e−4 | 1.62e−3 | 8.70e−4 | 3.33e−3 |

The primary 0.25 s set had eight overruns. Increasing the budget to 2.5 s
was exploratory. The first longer set had one overrun (slice-3, 2.631 s).
We allowed up to three more full schedules, stopping at the first that
met the timing rule. The first repeat passed. The report links both earlier
sets and withholds their rankings. Both flagged a negative slice caustic
offset. Even in the matched set it is close to two SEs. The same seeds
recur across sets, so these are not independent confirmations. All 48
complete runs remain available. The compiled shader hashes for both methods
match across sets. The longer schedules reuse the primary independent
quadrature (maximum drift 3.20e−10).

The patch check supports the same choice. At the primary threshold, one
slice run had one bright pixel. All eight BDPT runs had multiple patches,
with up to 25 pixels in one patch. Halving the threshold raised the slice
hit count to six runs. Doubling it reduced that count to zero. BDPT had
multiple patches in all eight at both thresholds. The synthetic controls
show how identical RMSE can hide structure and identical location counts
can hide co-occurrence. One local replay of the matched archive took 0.21 s
including export, excluding interpreter startup. Limit the result to this
fixture, adapter and wall budget. The four-pixel crop width gives a coarse
frequency band and host load affects throughput. Keep the analysis offline
pending separate evidence for World or SDK workloads.

Install the [SMS benchmark dependencies](#sms-figure-17-rough-reflector).
From the repository root, rebuild the worked example without rendering or
downloading captures. Use a new output directory each time.

```bash
python tools/sms-benchmark/analyze_rough_pair.py --output out/rt1-report
python -m unittest discover -s tools/sms-benchmark -p test_rough_pair.py -v
```

Open `out/rt1-report/index.html`. The decision comes first. The report
links the exact `linear.npz` images, `report.json` schedule and `analysis.json`
measurements. Keep these files together. To repeat the experiment on a
physical adapter with timestamp queries, run both commands below. Wall
timing changes the number of samples, so compare repeated captures separately.
Substitute `--study primary` for the original 0.25 s schedule and fresh quadrature.

```bash
python tools/sms-benchmark/benchmark_rough_pair.py --study exploratory \
  --compiler out/shader-tools/slang/bin/slangc --output out/rt1
python tools/sms-benchmark/analyze_rough_pair.py --runs out/rt1 --output out/rt1-new
```

The predeclared `tools/sms-benchmark/rough_pair_plan.json` fixes the run
order, IDs, distinct seeds, metrics, thresholds and decision before capture.
The 10 × 10 grid spans −0.9 to 0.9 on each axis. The smooth control uses
columns 0–3 and rows 6–9 far from the emitter. The caustic crop uses columns
4–7 and rows 2–5 around the emitter projection. Rows increase with receiver
y, starting at the top. Neither estimator retains history. Each replicate
is one uninterrupted render with fresh accumulation, including all completed
batches. No split of a progressive run or inference about history reuse is
involved. Missing runs prevent replay. A wall overrun above 5% suppresses
ranking. Retain failed and excluded records and repeat the full schedule
in a new directory. Mark later choices exploratory.

Subtract the order-34 quadrature image from each raw render. Report the
order-30 to order-34 maximum absolute change separately as a convergence
diagnostic. The offset flag compares the absolute regional signed mean to
twice its run standard error plus this drift. The pooled image averages
eight whole runs per method before comparison to quadrature. RMS run SD
takes the square root of the spatial mean of per-pixel sample variances
(divisor seven). The SE of each regional statistic is its sample SD across
runs divided by √8. This preserves within-image correlation. Two combined
SEs are a descriptive rule for independent methods, without multiple-testing
correction or a guarantee of unbiasedness.

Use a rectangular crop without padding, subtract its mean and divide
the two-dimensional DFT by the pixel count. Low-band RMS is the square root
of summed squared magnitudes over both frequency signs at radial frequencies
in (0, 0.25] cycles/pixel. The upper tail is the linearly interpolated 99th
percentile of absolute scene-linear errors per run. Even the largest sample
enters the statistic. Positive error strictly above 0.0001 defines a bright
pixel. Four-connected patches stop at frame edges. Check half and twice
that threshold too. Every `hotspots` entry records the full pixel count map
and individual patch pixels, area and peak by archive key. Recompute a patch
value at (x, y) as `(raw[run_id] - raw['reference']).reshape(10, 10)[y, x]`
with `raw = numpy.load('out/rt1-report/linear.npz')`.

**Independent reader check.** Before inspecting the report or key, have a
second contributor open `primary/reader.html` and complete the timed lookup and
largest-run questions. The table and labeled plot use identical p99 values
for the first four runs of each method and a 4 × 4 synthetic control. Its
only nonzero residual is at local (2, 1), with amplitudes 1, 1, 8 and 2
times the primary threshold. The repeated sets alternate presentation
order. Save the displayed response summary, then check `primary/answer-key.json`.
Compare mistakes and elapsed seconds separately by task and presentation.
Repetition may help the second view. This small check concerns only this
report. Keep numeric lookup and omit the plot unless the predeclared
largest-run criterion passes. Regenerate the report from the saved runs,
check the IDs and bounds against the plan and compare both crops' signed
means and RMSE with the independent calculations in `ReplayTests`.

A second agent independently reproduced all 96 crop means and standard
errors across the three archives using direct sine and cosine sums and
the top two absolute errors for each 16-pixel p99. The largest relative
difference was below 5e−16 on this host.

A blinded agent completed the primary set through a terminal rendering of
the exercise with labeled dots. All 12 responses were correct. Total
lookup times were 19.23 s for tables and 7.56 s for plots. Largest-run
times were 8.70 s and 9.58 s respectively. The plot missed the retention
criterion, so the main report keeps the table. These times include agent
and tool latency, including a first-question delay. They do not measure
human reading speed.

#### Reuse cached paths across neighboring receivers

The optional `cached-neighbors` estimator pairs consecutive receivers
horizontally, keeping the last receiver of an odd-width row fresh. Each
receiver draws one fresh path per round. A GPU workgroup stores the solved
positions, source density and failure status in shared memory so the paired
receiver can replay that path's seed. Alternating cache slots let each round
publish with one workgroup barrier. The cache is rebuilt from independent
draws every round. The two receivers in a pair have correlated estimates.

For a target path, the shifted proposal has the fresh target density wherever
the reverse root belongs to the source patches. The same seed has the same
Gaussian density on either chart, and the area Jacobian converts between the
two. Each round sums the fresh and shifted contributions with multi-sample
balance MIS. The fresh draw gets half weight where both proposals cover it
and full weight elsewhere. An accepted shifted draw gets half weight after
division by its shifted PDF. A null source or off-patch shift contributes
zero. The GPU checks reverse support by bounding the monotone separation
equation with the four patch edges. Near a boundary it uses the ordinary
inverse solve. See [Veach, Chapter 9](https://graphics.stanford.edu/papers/veach_thesis/)
for the multi-sample balance heuristic.

```bash
python tools/sms-benchmark/benchmark_rough_pair.py \
  --compiler out/shader-tools/slang/bin/slangc --output out/rough-cache-gpu \
  --methods slice cached-neighbors --budget gpu --seconds 0.25 --runs 7
python tools/sms-benchmark/benchmark_rough_pair.py \
  --compiler out/shader-tools/slang/bin/slangc --output out/rough-cache-wall \
  --methods slice cached-neighbors --budget wall --seconds 1.00 --runs 7
```

Both budgets include fresh path generation, cache publication, shifting,
MIS and accumulation. The wall budget also includes dispatch and timestamp
readback. The report's sample counts, null rates and variance refer to whole
rounds, each of which includes one fresh draw and, where paired, one shifted
draw. The CPU cache oracle uses bisection for reverse support. The GPU parity
probe uses four consecutive rounds per lane on an odd-width grid to check
cache slot turnover, singleton receivers, null source paths, off-target
shifts, fresh-only coverage, PDFs, Jacobians and weighted contributions.

On the same Apple M5 Metal setup, the cache passed 10,368 paired CPU/GPU
rounds, including 8,470 accepted shifts and 110 draws whose support came
only from the fresh proposal. The largest absolute discrepancy was
`2.54e-6` in weighted linear radiance and `7.22e-6` in the Jacobian.
Both timed estimators agreed with independent quadrature across the 8 × 8 grid.

| Estimator | Median RMSE at 0.25 s GPU | Median RMSE at 1.00 s wall | Mean variance per round |
| --- | ---: | ---: | ---: |
| Fresh slice | 9.72e-6 | 4.97e-6 | 6.26e-5 |
| Cached neighbors | 1.13e-5 | 4.74e-6 | 4.99e-5 |

Each budget used seeds 1000–1006, rotating estimator order. Completed times
were 0.2500–0.2519 GPU seconds and 1.0001–1.0031 wall seconds. A shorter
wall-time pilot had a host scheduling overrun, so the table uses the
one-second rerun. The cache cut mean variance per round by about 20%, but
completed about 22% fewer rounds at equal GPU time. Its median RMSE was
about 17% higher at equal GPU time and 5% lower at equal wall time, where
it had lower error in five of the seven trials. These measurements give
mixed evidence for an equal-time advantage.

The benchmark covers one regular chart with a reciprocal analytic lobe.
Curved geometry and real materials still require root enumeration and a
comparison against a full scene BDPT integrator. Spatial and temporal
reservoirs would require their own reuse estimator and validation.

#### Probabilistic connections on the rough pair

Run the fixed-endpoint BDPT control and both pool variants with the same
three equiprobable splits, patch visibility and quadrature as above.

```bash
python -m unittest discover -s tools/sms-benchmark
python tools/sms-benchmark/benchmark_rough_pair.py \
  --compiler out/shader-tools/slang/bin/slangc --output out/connections-wall \
  --methods bdpt-mis pool-uniform pool-guided --batch 128 --runs 9 --budget wall --seconds 0.50
python tools/sms-benchmark/benchmark_rough_pair.py \
  --compiler out/shader-tools/slang/bin/slangc --output out/connections-gpu \
  --methods bdpt-mis pool-uniform pool-guided --batch 128 --runs 9 --budget gpu --seconds 0.25
```

We adapted the reusable light paths and discrete selection of Popov,
Ramamoorthi, Durand and Drettakis,
[*Probabilistic Connections for Bidirectional Path Tracing*](https://doi.org/10.1111/cgf.12680)
(EGSR 2015, §§4–5). Each lane draws four independent cosine-sampled
light vertices and freezes them for one batch. Only the middle split
connects to a pooled vertex. Uniform selection draws one index. Guided
selection draws two indices with replacement and takes the smaller
squared unwarped second-lobe residual, `|2 second − light − first|²`.
The left draw wins ties. Every index can win against itself, even if its
estimated importance is poor. Off-patch connections still count as zeros.

For an index with `w` worse candidates and `t` tied candidates including
itself, the realized probability `q` is `(2w + t) / 16` or `1/4` for uniform
selection. Balance MIS uses the path **and the three unused vertices**.
Any of four exchangeable slots can supply the middle connection. The
other splits insert their actual second vertex alongside three independent
pool vertices to evaluate the competing probability. Cancelling the
common density of those three vertices gives the area denominator
`(4 q p_middle + p_camera + p_light) / 3` on **every** split. Here each
`p` is the original split density. Uniform selection recovers the BDPT
denominator. A frozen pool alone need not reproduce the integral.

The counting-measure check enumerates all 16 ordered pairs. For contributions
`(1, 2, 3, 10)` the guided masses are `(7, 5, 3, 1) / 16`. With opposing
camera and light masses `(4, 3, 2, 1) / 10` and its reverse, the brightest
connection has mixture density `3/16`. Both methods recover the exact sum
of 16. The physical probe also gives the brightest connection the lowest
rank. Across 4,096 matched draws per method the GPU agreed exactly with
float64 enumeration on indices, probabilities and patch membership.
Maximum absolute density and raw contribution differences were `1.73e-6`
and `4.02e-6` respectively (tolerances `0.001` relative plus `0.000025`
absolute).

The GPU accumulates the mean and squared mean of each batch. Each receiver
has 32 independent pools per dispatch. Standard errors use the sample
variance of pool means, counting each pool once. The two pooled methods
share random addresses for matched work within a seed. New dispatches
and seeds generate fresh pools. Both budgets include generation, ranking,
selection, MIS and accumulation. Warm wall time includes submission and
timestamp readback. Total wall time also includes buffer setup, discarded
warm-up, final readback and reduction. The report lists one-time shader
compilation and pipeline setup separately. Retained bytes count the logical
FP32 vertex payload across all lanes, excluding transient registers and
common output buffers.

On Apple M5 Metal (macOS 26.6, Slang 2026.1.2, wgpu 0.32.0), all 54 images
on the 8 × 8 grid passed the quadrature check. The two orders differed by
at most `3.22e-10`. The table uses seeds 1000–1008 in rotating method order.
RMSE and timings are medians. Signed error averages the raw estimate minus
order-34 quadrature over receivers and seeds. Seed variance averages the
per-receiver sample variance of the nine images.

| Method | GPU budget RMSE | GPU budget signed error | GPU budget seed variance | Wall budget RMSE | Warm / total wall seconds at wall budget |
| --- | ---: | ---: | ---: | ---: | ---: |
| BDPT with MIS | 4.82e-4 | −2.84e-5 | 2.34e-7 | 8.26e-4 | 0.504 / 0.527 |
| Uniform pool | 5.01e-4 | −2.99e-5 | 2.47e-7 | 8.85e-4 | 0.503 / 0.522 |
| Guided pool | 5.16e-4 | −2.74e-5 | 2.77e-7 | 8.19e-4 | 0.504 / 0.519 |

At 0.2501–0.2526 GPU seconds the uniform and guided methods used a median
3,936 and 3,616 independent pools per receiver. The corresponding mean
variances of the 128-draw pool means were `1.11e-3` and `1.10e-3`.
Each retained 65,536 bytes at peak versus zero for the control.
`report.json` records counts, costs and errors per seed. `linear.npz`
stores the raw receiver estimates, standard errors and reference.

**Decision for [#2393](https://github.com/The-Ludus-Project/Ludus/issues/2393).**
Keep both proposals in the benchmark. Guidance cut nulls from 90.5% to
89.3% but completed 20% fewer draws than BDPT at equal GPU time and raised
median RMSE by 7%. The small wall-time difference changed sign in a
seven-seed pilot. Host load varied, including concurrent source checks,
and completed wall budgets ranged from 0.500 to 0.531 seconds.

This result does not justify a separate integration proposal for the
[bidirectional slit capture](wave-optics-rendering.md#bidirectional-optical-connections).
Its optical visibility cost is outside this analytic test. Revisit if a
saved World profile shows negligible connections dominate its cost and a
matched replay demonstrates an equal-time gain. The Editor's **Rough pair**
template retains its cached and fresh configurations. Any future integration
must reproduce the same raw World and installed-SDK capture with explicit
fallback to ordinary BDPT.

## Ludus integration suites

| Suite | Controlled setup | Systems and observations |
| --- | --- | --- |
| World lifecycle | Repeated bounded spawning and destruction | Entity generations, component mutation, stale handles, events and allocation behavior. |
| Transform hierarchy | Deep chains, wide trees, moving parents and reparenting | Propagation, dirty tracking, hierarchy integrity and update cost. |
| Streaming and filesystem | Traversal, reversal and teleportation | Background reads, cancellation, cache behavior and stalls; resource residency when supported. |
| Save and replay | Checkpoint, mutate, restore and repeat inputs | Serialization, restored references, version handling, RNG state and scoped reproducibility. |
| Jobs and scheduling | Independent tasks, dependency chains and uneven work | Dependency correctness, synchronization, cancellation, shutdown and load balancing. |
| Time and pacing | Pause, single-step, slow motion and injected stalls | Fixed-tick accumulation, interpolation, timers, catch-up and dropped-time policy. |
| Platform and input | Resize, focus changes, fullscreen and device reconnects | Window lifecycle, DPI, input cancellation, device state and presentation recovery. |
| Editor and content | Import, edit, undo, save, reload, build and run | Document state, dependencies, persistence, setup repair and SDK integration. |
| Sequence capture | Corridor camera traversal, 96 frames at 24 fps with an exact-frame cut, delayed preparation and readback | Rational frame times, analytic camera poses, committed-frame manifest, landmark projection across the cut and subset/full parity. `corridor_objects` adds a moving, rotating and hidden object with per-frame override digests. [Run a sequence capture](../architecture/sequencer-cinematics.md#run-a-sequence-capture). |

## Adding and running a case

1. Select one observable contract and inspect its current implementation and
   evidence. State the required backend, devices and engine features.
2. Pin the source revision and asset variant, verify license/attribution, and
   record hashes, units, coordinate conventions and import/conversion choices.
   Keep external acquisitions explicit and repeat runs independent of downloads.
3. Define initial state, ordered inputs, camera/listener trajectory, seed, tick
   policy, workload size, warm-up, measured duration and reset/termination rules.
4. Define expected observations and correctness tolerances before accepting a
   baseline. Use image comparisons, physical invariants, signal analysis or
   state checks appropriate to the tested contract. Listening/playtesting can
   supplement automated observations.
5. Build a small case using existing module boundaries and test helpers. Support
   interactive inspection and scripted execution; use headless execution where
   the contract allows it. For standalone SDK consumers, perform the project
   checks in [project setup](project-sdk-workflow.md).
6. Run supported correctness checks first, then repeated performance measurements
   with recorded build, hardware, backend and workload identity. Keep sanitizer
   measurements separate from ordinary performance baselines. Report distributions
   and workload-specific metrics rather than FPS alone.
7. Preserve failure artifacts and write an evidence record. Link it from this
   guide and the relevant implementation owner; update the case's status and
   name the next runnable case or concrete missing prerequisite.

Every evidence record should include the case/source/content identities, exact
commands, environment, expected and observed checkpoints, invariant results,
measurements, artifact paths and remaining limitations. Use ignored `out/` for
generated captures/reports; keep authored instructions and concise evidence in
`docs/`. Treat missing capabilities as unsupported/skipped, incomplete runs as
incomplete, and failed invariants as failed. Preserve the first failure before
retries. Calibrate performance thresholds on a declared runner before making
them required gates. See the owning engineering quality policy for details.

## Continuation status

| Item | Status | Next action |
| --- | --- | --- |
| Scene catalog and initial priorities | Recorded | Use this guide when selecting the next case. |
| Cornell box | [Fullscreen sample](../examples/cornell-box.md) and [chandelier study](#chandelier-results) | Select the representation that exercises the claimed path. |
| Sponza and San Miguel | Deferred | Admit a version when geometry/material import and rendering support the intended measurements. |
| Physics stack, tumbler and character course | Headless SDK | [Run the physics workloads](physics-workloads.md) for stacks, driven contact churn and walking controls. A full rotating tumbler remains a candidate. |
| Audio and world fixtures | Candidate | Reuse the existing examples and add one controlled case at a time. |
| Other catalog entries | Backlog | Select according to implemented capabilities and a concrete validation need. |

Update this table with links to evidence as cases are implemented and executed.
An external sample running in its original engine is reference behavior; a
Ludus result requires the corresponding Ludus execution and observations.

## Controlled directional luminaire room

`tools/luminaire-benchmark/benchmark.py` generates a two-metre, Y-up room with
matte floor, three walls and a raised receiver. The ceiling panel faces down;
its centre is `(0, 0.97, 0)` metres and its side is 0.7 metres. The open front
admits a camera at `(0, 0, -3.2)` looking towards `(0, -0.1, 0)`. Receivers have
unit diffuse reflectance. No other lights or environment illuminate surfaces.
This is an analytic-panel diagnostic, with no internal fixture optics.

The generator emits the same receiver vertices as PBRT triangle meshes for
Ludus import and OBJ meshes referenced by a Mitsuba XML scene. It copies the
existing [slice-sampling graph](render-graph-ray-passes.md#sample-a-directional-luminaire-with-slice-sampling)
without changing its shader implementation. The scene files contain receiver
geometry only; in Ludus the World's luminaire supplies the panel. The XML alone
therefore renders black until a luminaire estimator is attached. The panel is not
camera-visible.

Requires Python 3.10 or newer and NumPy in a separate benchmark environment;
this optional research tool adds no dependency to installed Ludus host tooling.
From the checkout root:

```bash
python tools/luminaire-benchmark/benchmark.py prepare --output out/luminaire-room
ludus-cook pbrt out/luminaire-room/scene-v4.pbrt out/luminaire-cooked
python tools/luminaire-benchmark/benchmark.py run --output out/luminaire-cpu --samples 131072
python -m unittest discover -s tools/luminaire-benchmark -v
```

Use a fresh output directory for each run; existing data is never overwritten.
To inspect the room in an existing configured Ludus project, import
`scene-v4.pbrt`, add the generated `graph` package, and route its
`SliceSamplingLuminaire` configuration to the viewport. The configuration exposes
`color` (defensive slice sampling), `sliceSampling`, and `uniformArea` outputs.
Add the room's panel with **Add World Preset → Luminaire** and set its
Transform to position `(0, 0.97, 0)` and rotation `(-90, 0, 0)`, keeping the
default half extent `0.35` and beam profile; the headless kernels in
`tools/luminaire-benchmark/shaders` use the same panel. Follow the linked graph guide for
native compilation, output selection and raw linear frame capture. Camera and
visibility rays execute in the existing GPU compute-BVH implementation.

### Shared radiance and CPU diagnostic

The CPU evaluator reads the GPU-owned steering, width, strength and tint tables
from `luminaire.slang`; it implements that file's affine Gaussian radiance with
a new World luminaire's default profile. Both CPU proposal paths call this one evaluator.
The fixture fingerprint covers the tables, profile, placement and radiance scale.
A checkpoint from another profile is rejected rather than silently compared.

`run` evaluates eight fixed receivers, including overlapping beams and far tails.
It reports RGB means, sample variance, standard errors, null rate and wall time.
Independent tensor-product Gauss-Legendre integration on each tile supplies the
reference; orders 128 and 256 must agree within the declared tolerance before
measurements are written. The CPU point diagnostic is **unoccluded**; it does not
replace room image comparisons or visibility tests. The generated GPU graph
traces the room's actual shadows. The Python reference does not add a new engine
transport mode; the existing production GPU proposal is retained unchanged.

Null draws count in the requested sample budget. The defensive mixture retains
10% uniform-area sampling. The normalization regression integrates a constant
through the actual mixture, including null outcomes. Area-to-solid-angle
conversion is checked independently against the geometric cosine/distance law.

### PureLight receiver-flow comparison

Thanks to Pedro Figueiredo, Zixuan Li, Beibei Wang, Miloš Hašan and Nima Khademi
Kalantari, *PureLight: Learning Complex Luminaires with Light Tracing*, SIGGRAPH
Asia 2026, [section 3.4](https://arxiv.org/abs/2606.04319), for the released
conditional receiver-flow architecture and spherical-cap maps. Thanks to Shlomi
Steinberg, *Slice Sampling: Importance sampling with an auxiliary map* (draft),
sections 6.2 and 6.4, for the analytic panel and branch construction. The GPU
source preserves its original attribution.

The optional `purelight_adapter.py` imports the **official implementation** at
commit `d0969834eef28f1453056508ba39eaef0471a5a2` from a separate checkout. Set up
its documented CUDA, PyTorch and tiny-cuda-nn environment first. Nothing downloads
or installs implicitly when a benchmark runs.

```bash
git clone https://github.com/pedrovfigueiredo/purelight.git out/purelight-upstream
git -C out/purelight-upstream checkout d0969834eef28f1453056508ba39eaef0471a5a2
python tools/luminaire-benchmark/purelight_adapter.py --upstream out/purelight-upstream --output out/luminaire-training --steps 10000
python tools/luminaire-benchmark/benchmark.py run --output out/luminaire-comparison --upstream out/purelight-upstream --purelight out/luminaire-training/receiver-flow.pt --samples 131072
```

The adapter uses the released TCNN model dimensions and encodings (four coupling
layers, five hidden layers of width 128, 32 bins), and the released concentric-disk
spherical-cap mapping. It retrains a grayscale radiance guide on the analytic
panel's eight receivers with forward KL. Exact panel radiance and the defensive
proposal supply importance-weighted training examples. Both comparison estimators
then evaluate **the same analytic RGB radiance**, receiver cosine and Lambertian
BSDF. PureLight proposal directions missing the panel remain null draws. Its
PDF is converted from cap coordinates to solid angle, then to panel area.

This is a controlled adaptation of the receiver sampler, not reproduction of the
full PureLight system, its original training distribution/schedule, or its Fast
radiance estimator. Training on fixed probes establishes no unseen-position
performance. Training duration is saved separately. CPU reports include NumPy
physical evaluation and GPU-to-CPU adapter transfers; they are not a fair native
GPU speed comparison. Repeat seeds and use matched implementations/hardware for
equal-time claims. Missing CUDA or dependencies is an explicit failure; no
histogram is labelled PureLight and no absent result is reported as measured.

### CUDA-free portable compute implementation

CUDA is a dependency of the released implementation, not of the sampling
construction. `portable_flow.py` trains the receiver flow on the CPU and
`export_compute.py` emits a Ludus package whose Slang compute shader executes the
encodings, MLPs, inverse splines, spherical-cap mapping and PDF on the GPU.
Both proposals retain the original analytic panel radiance. The generated shader
specializes the shared receiver BSDF to unit Lambertian, matching this room and
its CPU oracle. Use this package only with the declared matte benchmark geometry.

The portable model keeps four coupling layers, five hidden layers of width 128,
32 spline bins, periodic quartic OneBlob encoding and eight smoothstep dense-grid
levels with eight features each. It uses explicit MLP biases and zero-initialized
grid nodes, stores only trained grid vertices, and treats absent vertices as zero.
These training/implementation differences must be reported when discussing
PureLight; this is a portable adaptation rather than an official checkpoint port.

The exporter stores weights as per-layer signed bytes and evaluates in float32.
It also exports the exact decoded CPU model as `portable-model.npz`, so CPU/GPU
parity compares the same quantized function. This changes the learned proposal;
it does not quantize physical radiance or replace the actual proposal PDF.
Weight quantization is a benchmark variable, not evidence of equivalence to the
released CUDA implementation. A float32 parameter-buffer implementation remains
useful future work for a stronger baseline. Emission settings are frozen in the
exported package; retrain and re-export after profile edits.

For an isolated local environment, use Python 3.12 and the recorded dependencies:

```bash
python3.12 -m venv out/luminaire-env
out/luminaire-env/bin/python -m pip install -r tools/luminaire-benchmark/requirements-portable.txt
out/luminaire-env/bin/python tools/luminaire-benchmark/portable_flow.py --upstream out/purelight-upstream --output out/portable-training --steps 1000
out/luminaire-env/bin/python tools/luminaire-benchmark/export_compute.py --model out/portable-training/flow.npz --room out/luminaire-room --output out/portable-room-graph
out/luminaire-env/bin/python tools/luminaire-benchmark/benchmark.py run --room out/luminaire-room --output out/portable-cpu-comparison --portable out/portable-room-graph/portable-model.npz --samples 131072
```

Acquire the pinned PureLight checkout as above. Only its differentiable spline
reference is imported by the CPU trainer; CUDA, tiny-cuda-nn and Mitsuba are not
needed for this route. The initial training uses eight fixed receivers and a
finite frozen training dataset; it establishes no unseen-position performance.
Use a fresh output directory for every command that writes artifacts.

Build the exported `main.lushader.json` through the same Ludus graph workflow.
Its outputs are `color` (defensive slice), `sliceSampling` (raw slice), and
`portablePureLight` (portable learned proposal); the root exports the latter as
`portablePureLightOutput`. The original room package retains the uniform-area
control. Generated Metal indentation is compacted at the shader-helper boundary
without changing tokens, literals, comments, continuations, or line numbers.
This keeps the combined shader inside the existing artifact budget; no source,
package or artifact capacity is raised.

For raw GPU parity, with the pinned Slang compiler selected:

```bash
out/luminaire-env/bin/python tools/luminaire-benchmark/validate_compute.py --graph out/portable-room-graph --compiler /path/to/pinned/slangc --output out/portable-parity
```

This uses wgpu solely as a verification driver for the same exported Slang code.
The kernels in `tools/luminaire-benchmark/shaders` are LUSL and call the exported
graph's `slice_sampling.slang` and `portable_flow.slang` through `extern slang`
(`luminaire_flow.luslh`). `portable_flow.slang` stays Slang because
`export_compute.py` splices it into the template's Slang shading. Both drivers
lower their kernel with `luslc` first, as the SMS drivers do, and take the same
optional `--luslc`.
A physical GPU is required; software adapters are rejected. It saves raw inputs,
CPU expectations, GPU outputs, tolerances and model/shader identities. The final
Metal run on Apple M5 checked 256 draws across eight receivers and passed all five
records: transformed coordinates/PDF, inverse replay, cap direction/PDF, and
physical radiance weights and incoming light directions. The endpoint-derived
incoming direction avoids a pinned Slang WGSL code-generation error for unary
negation of a sum of vector products; checking radiance alone misses that error.
The exported graph also compiled to Metal and WGSL
and cooked into a native runtime package. This is execution evidence for compute
inference, not a complete Ludus room image benchmark or an equal-time claim.

### Headless equal-time room images

`render_comparison.py` runs the generated room triangles and both exported
sampling shaders on a physical GPU through wgpu. Both methods execute primary
intersection, direct lighting, receiver shading, shadow intersection and
accumulation on the GPU, with the same analytic radiance and unit Lambertian
BSDF. This is a standalone research driver with linear triangle traversal;
its timings do not measure the Ludus editor or the native compute-BVH renderer.
The CPU oracle independently implements geometry, visibility and tile-area
quadrature. This harness does not introduce a new native reference transport mode.

```bash
out/luminaire-env/bin/python tools/luminaire-benchmark/render_comparison.py --graph out/portable-room-graph --room out/luminaire-room --compiler /path/to/pinned/slangc --output out/room-equal-time --extent 128 --seconds 25 --runs 3 --reference-samples 65536
out/luminaire-env/bin/python tools/luminaire-benchmark/check_room_reference.py --room out/luminaire-room --results out/room-equal-time
python tools/luminaire-benchmark/show_comparison.py out/room-equal-time
```

The last command additionally requires Pillow. Both estimators use fixed pixel
centres without antialiasing, indirect illumination, denoising or temporal reuse.
Null draws count in samples per pixel. Each dispatch shades one sample over an
eight-row band; band order is shuffled per sweep. Completed rendering wall time
includes uniform updates, command encoding/submission, GPU completion and
timestamp readback. Compilation, warmup, training, final image readback and
reference construction are excluded and reported separately. Host synchronization
can dominate slice timings; GPU timestamp totals are recorded separately.

Trials alternate method order and share independent seeds. The budget is at
least twice the slower full-frame warmup. The faster method is extended to match
the slower method's actual completed time, without consulting image error; a
remaining mismatch above 1% is rejected. Samples per pixel can differ by one
between bands. Raw linear RGB, sample counts, source/model/geometry hashes and
per-trial metrics are retained. The reference averages two independent defensive
slice runs, each at least the requested sample count and eight times the largest
measured per-pixel count. Their difference estimates reference noise.

The independent CPU check compares eight selected lit pixels against per-tile
Gauss-Legendre quadrature with shadows, split at the horizontal rectangular
occluder's projected silhouette: orders 128/256 must change by at most
0.1%, and the GPU reference must agree within 3%. Failed checks preserve evidence
and block preview generation. This spot check complements the raw direction/PDF
parity test; it does not prove every pixel or the full native renderer correct.
The preview uses one exposure for all images, the middle trial by run order,
and a common logarithmic error scale. MSE and NRMSE are computed before display
conversion across the whole image; NRMSE is the ratio of RGB error and reference
L2 norms, including black pixels.

The November 2, 2026 Apple M5/Metal run used 128 by 128 pixels, three paired
seeds and two independent 65,536-sample-per-pixel references. Actual paired wall
times differed by at most 0.053%. Medians (ranges across three trials) were:

| Measurement | Defensive slice | Portable receiver flow |
| --- | --- | --- |
| Completed rendering wall time | 25.467 s (25.155–25.601) | 25.456 s (25.155–25.588) |
| Mean samples per pixel | 184.06 (162.44–258.00) | 2.50 (2.50–2.56) |
| Pixel samples per wall second | 119,885 (104,501–165,113) | 1,628 (1,609–1,641) |
| Linear RGB MSE | 0.00003816 (0.00003015–0.00004781) | 1.3724 (0.6702–4.0874) |
| Linear RGB NRMSE | 4.82% (4.29–5.40%) | 914.32% (638.93–1577.91%) |
| GPU timestamp total | 2.173 s (1.324–2.298) | 23.840 s (23.043–23.915) |

The reference's estimated NRMSE was 0.182%; eight CPU quadrature spot checks
agreed within 1.125%, with quadrature orders converged. The 256-draw GPU/CPU
inference and incoming-direction check passed. The flow used 1,000 CPU training
steps on eight fixed receivers (450.6 seconds), int8 weights and float32
evaluation. Training and compilation were excluded from the matched budgets.
The learned proposal produced sparse bright outliers at these sample counts.
This records the current portable implementation, including substantial host
synchronization overhead for slice sampling and an unoptimized neural shader.
It does not measure the official PureLight model or establish a SOTA advantage.

### Qualify near-field and occlusion results

The controlled comparison keeps one 0.7 m panel at `(0, 0.97, 0)` and uses the
original horizontal blocker. It sweeps the left blocker edge at 1.47 m and
1.97 m below the panel, or 2.10 and 2.81 panel widths. Each probe row centres
the projected panel along the blocker’s Z interval. The apparent geometric
coverage determines fully lit, penumbra and fully blocked strata before either
estimator is run. Brightness does not determine stratum membership. The
near-field sweep follows [Deville and Paul’s fixture emission study](https://doi.org/10.1007/978-3-7091-9430-0_15)
and the edge checks follow [Collins’ area luminaire reconstruction study](https://doi.org/10.1007/978-3-7091-9430-0_26).

```bash
python tools/luminaire-benchmark/qualify_room.py profile \
  --room out/luminaire-room --output out/luminaire-shadow
python tools/luminaire-benchmark/qualify_room.py train \
  --room out/luminaire-room --upstream out/purelight-upstream --output out/luminaire-sweep
python tools/luminaire-benchmark/emission_comparison.py \
  --room out/luminaire-room --output out/luminaire-emission
python tools/luminaire-benchmark/polygon_comparison.py \
  --room out/luminaire-room --output out/luminaire-polygon --probes 17
```

The shadow report retains raw linear outgoing RGB from unit diffuse receivers.
It includes the reference, absolute change between independent quadrature
orders 48 and 96, sampled means and within-run Monte Carlo standard errors.
The recorded quadrature order difference indicates numerical sensitivity. The
standard error indicates sampling variation. A discrepancy requires both to
be considered before attributing bias. Error is absolute in RGB L2 units for
every probe and relative only when the reference is above 0.1% of the strongest
unoccluded probe. The penumbra position is the 50% crossing of the unoccluded
profile. Width is the distance from 90% to 10% after linear interpolation across
adjacent samples. Profiles with ambiguous crossings retain their raw values
and state why a width could not be resolved.

The paired report retains signed candidate-minus-baseline changes in absolute
error for every probe, the mean for each distance/visibility stratum and the
pooled mean. A probe is flagged when its deterioration exceeds the declared
limit after allowing twice the reference sensitivity in RGB L2 units. This is
a regression screen. The synthetic report fixtures share a pooled improvement
of 0.25 linear units, yet one has a 1.0-unit near-penumbra regression that can be
traced to its probe, raw capture and pixel. The report design follows
[Gelman, Hullman and Kennedy’s Causal Quartets](https://doi.org/10.1080/00031305.2023.2267597).

The December 2 Apple M5 CPU run used 33 probes at each distance. Orders 48 and
96 passed the 0.1%-of-peak convergence check. The reference 90–10% widths were
7.90 mm and 27.84 mm, with 50% crossings at X = −0.20576 m and −0.21939 m.
Across the three paired seeds, defensive slice reduced pooled RGB L2 error by
0.144–0.213 at 1,024 draws and by 0.057–0.074 at 8,192 draws compared with
uniform panel area. This run samples fixed receiver points, including the
virtual near receiver. The native fixture moves the floor to make that plane
visible to the camera.

The portable training sweep uses seeds 871–873 at 32, 128 and 512 optimizer
steps and measures 1,024 and 8,192 draws against the same unoccluded eight
receivers. `sweep.json` records fit-loop, end-to-end training and export wall
times separately from sampling. It identifies the checkpoints and CPU probe
reports. For seed 871, measured training-loop time was 9.6 s, 74.1 s and
346.7 s. At 8,192 draws the decoded int8 model reached 5.57%, 2.21% and 2.25%
RGB NRMSE against quadrature, while defensive slice reached 0.58%. More
training did not improve this seed from 128 to 512 steps at that draw budget.
The wall times include competing host work and describe the runs on this Mac.
All five raw GPU inference records passed their CPU tolerances at each of
the three training budgets for seed 871.

### Native World and standalone captures

Create the near and far PBRT variants in a fresh directory. Each uses the same
panel placement, blocker and room bounds. The near variant raises the floor.
The downward camera sits underneath the blocker to view the receiver directly.
The fixture backs the camera away as needed to keep the full probe row inside
the Editor lens range while preserving the receiver and blocker positions.

```bash
python tools/luminaire-benchmark/qualify_room.py prepare-native \
  --room out/luminaire-room --output out/luminaire-native
```

Build the portable exported graph as described above. Its `output` and
`portablePureLightOutput` exports share the same unit Lambertian shading and
emission. For the separate uniform-area control, build the original room
graph and select `uniformAreaOutput`. Its normal World shading uses the
standard material evaluation. The standalone `render_comparison.py` uses a
unit Lambertian receiver and fixed pixel centres. Native World graph captures
use subpixel jitter. Compare native outputs from the same frozen camera and
account for that pixel footprint in the uncertainty used with point quadrature.

Use the Editor’s [raw render graph capture](editor-workspace.md#capture-the-render-graph)
or the hidden `[.supplied-luminaire-capture]` Editor test. To prepare each
isolated project, pass its directory as `LUDUS_LUMINAIRE_TEST_PROJECT`, set
`LUDUS_LUMINAIRE_TEST_WORLD=room.world.json` and pass the absolute PBRT variant
path as `LUDUS_LUMINAIRE_TEST_PBRT` on the first invocation. This imports and
saves the World with the frozen panel. Reopen the saved World for every paired
capture after that, leaving the PBRT variable unset. In both invocations set
`LUDUS_LUMINAIRE_TEST_RUNTIME` to the cooked `.lurgrt`,
`LUDUS_LUMINAIRE_TEST_EXPORT` to the complete ID from its resource sidecar,
`LUDUS_LUMINAIRE_TEST_RAW` to a fresh absolute capture path and
`LUDUS_LUMINAIRE_TEST_SAMPLES` to the common completed sample count.
`LUDUS_LUMINAIRE_TEST_SIDE` defaults to 128. The test logs elapsed completion
time including preparation and readback. Save its log with each capture.

`native_report.py --manifest <json> --output <directory>` validates two
native routes per distance. The manifest names `fixture_sha256`,
`quadrature_report` and `quadrature_sha256`, `target_samples`,
`dark_reference_floor`, `absolute_regression_limit`, `parity_relative_limit`,
`parity_absolute_limit`, `uncertainty_source` and
`additional_uncertainty_rgb` keyed by quadrature probe ID. The `captures` map
contains `near` and `far`, each with `baseline` and `candidate` records
containing `path`, `sha256`, `scene_identity`, `package_identity`,
`output_resource` and `accumulation_pass`. Read the actual capture identities with `native_report.py --describe <capture>`
and verify the named exports against the cooked package’s resource sidecar.
The Editor raw graph capture records the frozen scene’s existing SHA-256 identity.
Paths are relative to the manifest. It rejects mismatched World, view, extent
or sample budget, projects each probe to its unique pixel and retains route
identity and raw RGB for each reported comparison. Set the tolerances before
comparing results. Additional uncertainty must have a measured source, such as
variation across the pixel footprint or independent runs. A failed parity or
regression check preserves the report.

A standalone Apple M5 Metal trial used a 32-step int8 portable receiver flow,
three 32 × 32 image pairs and median completed budgets of about 25.3 s. The
largest paired mismatch was 0.203%. Defensive slice used a median 478.25 spp
and reached 2.63% linear RGB NRMSE. The learned proposal used 10.5 spp and
reached 167.70%. The 4,480-spp reference halves estimated 0.663% reference
NRMSE. The separate check passed at all eight lit CPU quadrature probes
with a maximum relative discrepancy of 2.05%. Slang and
wgpu execute different runtime paths from the Editor; these are standalone
measurements.

An installed-SDK Apple M5 Metal run captured the original graph's
uniform-area and defensive-slice routes at 128 × 128 and 512 spp per pixel
for both distances. Each pair shared its package, cooked probe geometry,
panel, and camera. This run supplied the cooked scene and panel to the native
SDK capture directly. The Editor World capture path remains a separate check.
Defensive slice resolved 7.76/27.24 mm penumbrae, with 50% crossings at
X = −0.20531/−0.21816 m. Uniform sampling had multiple 90% crossings at the
same budget, so the report leaves its width unresolved. Defensive slice
reduced pooled RGB L2 error by 0.264 relative to uniform area.

| Distance | Fully lit | Penumbra | Fully blocked |
| --- | --- | --- | --- |
| Near | −0.730 | −0.379 | 0 |
| Far | −0.074 | −0.190 | 0 |

The table shows signed defensive-minus-uniform changes in mean absolute
RGB L2 error, using one raw capture per route. The matched blocked probes
had zero absolute RGB error for both routes. This is a one-seed comparison
against point quadrature. Pixel footprint, sampling uncertainty and eventual
Editor/SDK parity are tracked separately.

### Compare emitted-light representations

The small table addresses position within each panel tile and two outgoing
slope coordinates. It uses multilinear interpolation, no cross-tile blending
and zero outside the declared square slope range ±0.375. The angular-only
control averages over source positions. The structured panel uses the same
proxy shape, a narrow displaced bright region and an authored dark slope
region. See [Heidrich et al., Canned Lightsources](https://vccimaging.org/Publications/Heidrich1998CL/Heidrich1998CL.pdf)
and [Condor and Jarabo, A Learned Radiance-Field Representation for Complex Luminaires](https://arcanous98.github.io/projectPages/complexLum.html).

The sparse fit stores a coarse ancestor table plus indexed residuals. The
wavelet fit centres each tile's slope coordinates on the analytic panel's
affine beam. It keeps the strongest indexed separable Haar coefficients and
encodes the authored dark cutoff with the coordinate transform. The dense
table, sparse fit and wavelet fit each use 27,648 bytes of little-endian
payload, including the wavelet warp. The reports give decoded resident bytes
separately. Fit, decode and CPU lookup are timed separately. Independent
held-out positions and directions evaluate interpolation, flux and dark
leakage. Fixed-area quadrature compares scene-linear receiver profiles, with
and without the blocker, independently of the sampling proposals.

In the 17-probe-per-distance run, the analytic table had 82.16% joint
held-out RGB NRMSE and 64.51% relative RGB flux error over the admitted slopes.
The angular-only control had 98.30% NRMSE and gave a near/far penumbra width of
51.8/177.2 mm. The full table measured 18.3/80.6 mm on the same grid, compared
with a measured reference of 13.8/48.4 mm. These width estimates are sensitive
to probe spacing. The 33-probe sweep above resolves the edges more finely.

| Structured field | Joint held-out NRMSE | Relative RGB flux error | Near / far width | CPU fit / decode |
| --- | --- | --- | --- | --- |
| Analytic reference | — | — | 14.3 / 54.0 mm | — |
| Table | 81.76% | 58.20% | 26.8 / 93.0 mm | 4.8 / 0 ms |
| Sparse | 46.51% | 0.83% | 15.9 / 56.6 mm | 71.4 / 0.5 ms |
| Wavelet | 46.98% | 11.81% | 15.9 / 56.5 mm | 70.9 / 4.5 ms |

All three initial structured representations exceeded the 25% joint held-out
error limit. The table and the initial wavelet also exceeded the 10% flux
limit. The sparse fit needs to meet both limits before its native query
timing and SDK run. The decoded sparse and wavelet grids each occupied
442,368 bytes. Mean lookup
cost for a 65,536-query NumPy batch was 2.79, 3.60 and 3.34 µs per query for
table, sparse and wavelet. The absolute RGB RMSE on dark emission samples
was 15.06, 9.97 and 10.52, respectively.

The earlier unwarped wavelet missed both limits in the table above. The warped
fit measured 24.08% joint held-out RGB NRMSE and 1.49% relative RGB flux error
at the same byte budget. The sparse result still needs fit work before native
qualification.

The CPU proposal experiment holds reconstructed radiance fixed, checks
normalization and sample/PDF replay, then compares uniform and decoded
importance sampling at a paired 0.25 s CPU budget. The measured budget
includes amortized decode, proposal build, sampling and integrand evaluation.
The joint emitter density is expressed in normalized panel area and outgoing
slope area. The receiver proposal is a separate area density evaluated at the
direction to each receiver. The experiment adapts the representation and
sampling comparison in [Atanasov and Koylazov’s wavelet study](https://www.chaos.com/papers/wavelet-representation-and-sampling-of-complex-luminaires).

All 8,192 joint samples replayed their densities within 1.5e−14.
The three nonzero receiver pairs that matched wall time within 5% had
11–241 times lower estimated variance with the decoded proposal. Two
fully blocked pairs had zero variance, and one lit pair exceeded the
wall-time tolerance. The report preserves the unmatched pair.

#### Capture the structured wavelet on Metal

Generate and cook a benchmark graph from the same frozen room. The exporter
decodes the saved wavelet once and embeds a binary16 lattice. Report the
compressed payload, decoded shader lattice and cooked package sizes separately.
The GPU guide is the reconstructed joint emission's area marginal with
defensive uniform probability in every cell. Sampling and weight evaluation
read the same stored CDF. The benchmark keeps the panel, unit Lambertian
receiver, camera and shadow query fixed. [Wavelet light-field study](https://www.chaos.com/papers/wavelet-representation-and-sampling-of-complex-luminaires)

```sh
python tools/luminaire-benchmark/emission_comparison.py \
  --room out/luminaire-room --output out/structured-cpu
python tools/luminaire-benchmark/export_wavelet.py --room out/luminaire-room \
  --wavelet out/structured-cpu/wavelet.bin --output out/structured-graph
./scripts/ludus render-graph build out/structured-graph/main.lushader.json \
  out/structured-build --helper "$SDK/lib/cmake/Ludus/shaders" \
  --compiler "$SLANGC" --spirv-cross "$SPIRV_CROSS" \
  --runtime-package out/structured-build/room.lurgrt
```

Capture the same near and far Worlds at 128 × 128 and 512 samples per pixel on both the
Editor and standalone installed SDK, using the camera and capture procedure
above. Use the resource sidecar to match `waveletUniformOutput`,
`waveletGuidedOutput` and `structuredReferenceOutput` to the actual package.
Save each host's near and far captures as `uniform.lurgcap`, `guided.lurgcap`
and `reference.lurgcap` in separate `near` and `far` directories.

```sh
python tools/luminaire-benchmark/wavelet_native_report.py \
  --room out/luminaire-room --wavelet out/structured-cpu/wavelet.bin \
  --package out/structured-build/room.lurgrt \
  --editor out/structured-editor --sdk out/structured-sdk --output out/structured-report
```

The report validates identities and the full-image replay, then checks each
route against independently sampled CPU pixel footprints and rectangle
visibility. Its uncertainty covers the CPU oracle and the completed native
sample count. The uniform structured reference and uniform wavelet isolate
reconstruction error. The two wavelet outputs hold reconstructed radiance
fixed and change the area proposal. In a six-probe comparison at 0.25 s of
process CPU time, including amortized decode and guide construction, the
area marginal reduced summed RGB estimator variance by 33.5% and 42.6% at the
two nonzero near probes and increased it by 8.5% at the nonzero far probe.
Three probes had zero variance for both routes. Process CPU time matched
within 0.45%; host wall time varied during the run. The full native captures
use a matched sample budget.

The Apple M5 Metal qualification used six matched World and installed-SDK
image pairs. They passed all 66 probes against the independent CPU oracle and
agreed within 0.000062% scene-linear RGB NRMSE. CPU pixel averages put the
wavelet's 90–10% widths at 15.02 mm near and 56.26 mm far, compared with
12.57 mm and 50.50 mm for the authored field. The 50% crossings were
−194.41 mm and −179.60 mm for the wavelet and −194.12 mm and −179.53 mm for
the authored field. At 512 samples per pixel, the raw native routes had
multiple 90% crossings, so the report preserves their profiles without a
native width estimate. [Qualification record](https://github.com/The-Ludus-Project/Ludus/pull/3129)

#### Polygonal control

The polygonal control fits an angular Gaussian to each of the panel’s 18
triangles and normalizes the substitute to the same independently integrated
RGB flux. It approximates each triangle’s surface integral with one centroid.
Held-out directions give the angular profile. Near/far diffuse and GGX
rough-specular comparisons distinguish emitter substitution from the
simplified specular term. The blocker pass tests the effect of using
centroid visibility. The comparison is inspired by [Luksch, Prost and
Wimmer’s photometric polygonal lights](https://doi.org/10.1145/3384537).
The 17-probe-per-distance run had 11.2% angular NRMSE, 271.2% open diffuse NRMSE
and 69.6% open specular NRMSE from substituting the emitter. The simplified
specular term changed the result by 0.019% of the reference L2 norm. The
substitute exceeded the 10% diffuse and specular qualification limit, so the
raster timing was skipped.

### Qualification still required

The setup does not establish a state-of-the-art advantage. The released
rough-flower receiver checkpoints represent a different luminaire and are
rejected for this panel experiment. A complex-fixture comparison additionally
needs its invertible emission teacher, radiance evaluator, compatible geometry
and complete inverse branch handling. The release documents pretrained
distilled appearance and receiver proposals. Its teacher must be acquired or
trained separately.

The native World image parity and installed SDK replay use the fixed room
and the stated Metal capture budget. The sparse proxy needs further fit work
before native query timing or SDK capture. Official retrained PureLight performance and Fast-system bias need the
original CUDA path. Keep training time separate from steady-state sampling
time and report the portable model and arithmetic actually exercised.

## Measure raster eyes against PBR

The [Open Eye Bust](../architecture/scene-source-format.md#character-bust) eye
comparison uses the same geometry, textures, lighting and camera for both
variants. The control uses the imported metallic/roughness material on both
eyes. GPU timing alternates the variants in one process. The memory report
compares peak live logical deferred attachment bytes observed after the warmed
frames. It excludes native allocation padding, textures shared between variants
and one-time scene publication. The eye adds no transient attachment or pass.

Use a preview-enabled native `ludus_editor_tests` build:

```bash
build=out/build/linux-clang-development
mkdir -p out/eye-bust
export QT_QPA_PLATFORM=offscreen
LUDUS_EYE_BUST_PROJECTS="$PWD/out/eye-bust" \
    "$build/apps/editor/ludus_editor_tests" '[eye][world]~[render-graph]'
cat > out/eye-bust/navigation.json <<'JSON'
{"x": 0, "y": 0.22, "z": 0.04, "radius": 0.16, "yaw": 25, "pitch": 0, "zoom": 2.2}
JSON
LUDUS_RASTER_BENCHMARK_PROJECT="$(ls -dt out/eye-bust/eye-bust-* | head -1)" \
LUDUS_RASTER_BENCHMARK_WORLD=../authoring/starter.world.json \
LUDUS_RASTER_BENCHMARK_NAVIGATION=out/eye-bust/navigation.json \
LUDUS_RASTER_BENCHMARK_EYE_CONTROL=1 \
LUDUS_RASTER_BENCHMARK_OUTPUT=out/eye-bust/timing.json \
LUDUS_RASTER_BENCHMARK_IMAGE=out/eye-bust/eye.png \
    "$build/apps/editor/ludus_editor_tests" '[.raster-mesh-light-benchmark]'
```

The report records the device, resolution and render profile, the paired
`eye_control` timing blocks, and both variants' peak deferred attachment bytes.
The image files show the typed and PBR versions at the same view angle.

A material-pass measurement on Intel UHD Graphics 620 (Mesa 26.0.8, Vulkan
through WebGPU) used the clustered deferred G-buffer fragment at 640×384 with
one fixture eyeball, 40 alternating draws and five warm-up pairs. The median
GPU scope took about 0.013 ms for PBR and 0.018 ms for Eye. Both had 6,881,280
logical attachment bytes (three RGBA16F targets and one 32-bit depth target).
The timings cover the G-buffer pass in isolation. At the same 30° view angle
the index-one iris occupied the same pupil columns as PBR, while the default
cornea shifted the pupil towards the left of the image. The separate GPU
projection check measured a maximum UV error of `9.54e-9` across its 14 rays.

The native Editor benchmark on the same Intel UHD Graphics 620 used the Vulkan
clustered deferred World at 1600×1080 with one bust and both authored eyes.
Across 160 timed frames per variant, the median GPU frame was 74.58 ms for PBR
and 74.04 ms for Eye. The median of the eight paired block differences (Eye
minus PBR) was −0.73 ms, with a range from −1.22 to +6.03 ms. Both variants
peaked at 62,208,000 logical deferred attachment bytes.

To isolate the lid shadow, compare two captures with the same camera, materials
and illumination, temporarily disabling only the directional key's raster shadow
map. The shadow follows the upper lid across the iris and sclera. In the two
eye regions, 174 iris-coloured and 179 sclera-coloured pixels brightened by more
than six summed 8-bit RGB codes when the key's shadow map was disabled.

For a boundary check at the same camera, enable the skin slot at the default
RGB scattering distances. On the two iris regions, enabling skin changed the
1,105 sampled iris-coloured pixels by at most one 8-bit RGB code. With skin
enabled, switching the eyes to PBR left all 23,345 sampled skin-coloured
pixels around the lids unchanged. These display checks allow for rounding
in the separate diffuse and specular targets.

## Crossing Sheets transparency trial

[Issue #1914](https://github.com/The-Ludus-Project/Ludus/issues/1914) asks
whether a small fragment budget can fix object ordering. **Crossing Sheets**
is an opt-in Linux Vulkan experiment. From a Development build configured
with tests, the pinned Slang compiler and SPIR-V validator, run

```bash
build=out/build/linux-clang-development
cmake --build "$build" --target ludus_transparency_trial_tests
python3 scripts/python/test_benchmark_transparency.py
python3 scripts/python/benchmark_transparency.py \
  "$build/modules/graphics/renderer/ludus_transparency_trial_tests" out/transparency.json
```

The driver requires a physical adapter with [R12b fragment storage](fullscreen-rendering.md#raster-stage-storage-buffers-and-textures-r12b),
two fragment buffers, sampled and blendable RGBA16F, four-sample depth and
resolve, and frame and pass timestamps. Each invocation gets a fresh device.
A missing readback or timing fails the run. The JSON reports scene-linear
errors, retained-ID changes, overflow, memory and nearest-rank p95 in ms.
Each region lists pixel count, overflowing pixel count and maximum RGB error.
The driver also renders a background control, a 64×40 resize and a repeat
at 96×56. These are cold starts, outside the Editor.

### Shot and admission rule

The 96×56 orthographic shot uses pixel-center coverage and positive camera
depth in metres. Two half-alpha planes cross over black. An opaque rectangle
at 3 m rejects fragments at or behind it. Two coplanar sheets overlap only
partially. Sorting by increasing depth then stable sheet index puts red in
front of blue. The overlap must give (0.5, 0, 0.25), and K=1 must retain red
and report one loss. The two dense areas cover 32 pixels each. One contains
a nearly opaque green sheet and the other moves one pixel before a cut.
A thin HDR layer moves from 12 to 3 to 1 m. Two other patches reverse the
order of equally opaque RGB tails under three identical pale layers.

The budgets were fixed before measurement. Require maximum absolute RGB
channel error ≤0.002 against the full sort, whole-frame GPU p95 ≤1 ms and
≤786,432 bytes with two live generations. Compare raw RGB before the single
display mapping `c / (1 + c)`. The independent Python oracle enumerates every
covered sheet and integrates front to back in double precision. The native
resolve walks retained IDs back to front. Check actual ranges, counts, IDs,
FP16 storage rounding and displayed pixels separately from admission.
Submission uses center-depth order, its reverse and an odd/even permutation.

### What the GPU measures

The baseline draws one indexed triangle per analytic sheet with premultiplied
source-over into RGBA16F. For collection, one fullscreen raster invocation
owns each pixel and enumerates the same planes. This isolates capacity and
sorting without requiring fragment interlock. A record is a four-byte ID.
Immutable planes provide depth and color on replay. Count, offset and retained
length cost 12 bytes per pixel. The [ordered graph](fullscreen-rendering.md)
publishes storage writes between passes. Fixed K inserts in sorted order
during build and drops the tail. The pool counts first and grants slots in
raster order within eight-pixel row tiles. An exhausted grant keeps the
submitted prefix and sorts it in a separate pass. Its visible dependence on
order under overflow is a failure control. Variable K uses the same counts
and arena, granting one slot per nonempty pixel per round before nearest
insertion. Both count and allocation run every frame.

Weighted blending accumulates premultiplied RGBA with weight `2 − z/16` and
multiplies uncovered fractions. The hybrid spends five of eight words on
that aggregate behind the nearest three. Moment capture stores optical depth
and its first four power sums at `z/8 − 1`. Resolve replays the planes using
a three-node quadrature constrained at the query, with 0.0005 uniform bias.
The driver compares sums with double precision and isolates reconstruction
and storage effects on front transmittance. R10 exposes premultiplied over
and backend-selected alpha-to-coverage. Independent additive and multiplicative
blend factors, signed MIN on a second target and RG16F are absent. The weighted
and moment cases use FP32 storage and explicit ordered reads. A particle depth
proxy would need separate reduction or additional blend state. The
[Spawn dust fixture](../examples/world-demo.md#spawn-dust-fixture) has no
particle/mesh crossing to trigger that experiment.

After eight warmups each case measures 40 completed frames. The GPU frame
includes attachment clears, synchronization, resolve, copying linear pixels
to FP32 storage in the display pass and the RGBA8 display write. Host readback,
process startup and compilation are outside the interval. Memory uses RHI
peak observed allocation spans with a second full generation alive, including
private depth, padded images, both input buffers and instrumentation. Transfer
rings, allocator slack and driver-private memory are outside that accounting.
The timings apply to these analytic triangles on this small target.

### Vulkan results on Intel UHD Graphics 620

On 2026-12-13, Ubuntu 26.04.1 with Mesa 26.2.4, the opening frame gave the
following results. GPU columns are independent p95s in ms. Build includes
insertion for nearest K and allocation for both tiled methods. An em dash
means there is no separate pass. The last column counts visible records
outside the retained list, including records sent to a tail.

| Method | Count | Build or draw | Sort | Resolve | Frame | Peak bytes | Max RGB error | Overflow |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Object | — | 0.265 | — | — | 0.437 | 454,060 | 0.250 | — |
| Fixed 4 | — | 0.245 | — | 0.065 | 0.529 | 755,116 | 0.291 | 656 |
| Pool 4 | 0.142 | 0.212 | 0.143 | 0.055 | 0.748 | 755,116 | 0.998 | 400 |
| Variable 4 | 0.148 | 0.394 | — | 0.082 | 0.809 | 755,116 | 0.217 | 400 |
| Pool 7 | 0.146 | 0.235 | 0.209 | 0.057 | 0.841 | 884,140 | 0.000441 | 0 |
| Fixed 8 | — | 0.230 | — | 0.065 | 0.455 | 927,148 | 0.271 | 144 |
| Nearest 3 plus tail | — | 0.320 | — | 0.058 | 0.569 | 927,148 | 0.531 | 848 |
| Weighted | — | 0.323 | — | 0.053 | 0.545 | 798,124 | 0.991 | — |
| Four moments | — | 0.330 | — | 0.145 | 0.640 | 798,124 | 0.358 | — |

**No candidate qualified.** K=4 was the largest affordable cap in the 1–8
sweep. Variable 4 overflowed on 32 pixels in the first pile, eight in the
second and 128 in the RGB tail patches. Its peak channel error in those
regions was 0.00106, 0.217 and 0.206 respectively. Reversing submission
changed 32 sets of retained IDs and up to 0.634 RGB for pool 4. Fixed and
variable retention reproduced IDs and RGB exactly. Pool 7 captured everything
on the opening frame but exceeded memory. Even complete pool 8 reached
0.00383 error after the cut when the bright sheet moved forward.

The weighted method preserved the opening frame's background coefficient
but bled through the nearly opaque green foreground. With 32 layers of
alpha 31/32, FP32 lost the remaining background fraction of 2⁻¹⁶⁰. The
hybrid's signed mean channel error was +0.00034, yet its largest change in
error when the bright layer moved was 1.326. The four-moment sums differed
from double precision by at most 3.46×10⁻⁷. Reconstructing front transmittance
from exact sums missed by 0.996 versus a further 7.21×10⁻⁶ change from
stored sums. A separate 11-coefficient linear fit on depth stacks of two
through six layers needed 12 extra bytes per pixel for count and range, plus
44 bytes of FP32 coefficients. Its held-out bright rear error was 0.916
versus 0.255 for the analytical reconstruction.

Four-sample color, depth and resolve raised peak bytes to 1,019,308.
Hardware alpha-to-coverage took 0.673 ms per frame. Explicit independent,
shared and cyclically stratified coverage masks took 0.768, 0.774 and
0.727 ms. Over seeds 0–15, worst absolute mean bias on the crossing row
was 0.156, 0.250 and 0.109, with mean per-channel variance 0.0341, 0.0201
and 0.00981. Distinct depths were invariant to reversal. Strict less-than
depth testing lets the first covered sample win a tie, so reversing coplanar
draws changed RGB by up to 1. The JSON separates these probes from the moving
edge, stepped alpha ramp and stacked interior.

The additional `layered` GPU sweep stores one winning tail ID per stochastic
sample. A miss contributes the opaque background. Average those samples,
then composite exact front layers over that estimate. The first sweep holds
four ID slots fixed and varies exact layers from zero to three. The second
holds two stochastic samples fixed and varies the number of exact layers.
Each record reports peak allocation, GPU p95 including the second enumeration
of the planes, maximum seed-mean bias and average variance across seeds 0–7,
and the largest change in error as the bright layer crosses the boundary.
Reversal must preserve both exact and sampled IDs.

The offline controls isolate three additional failure modes.

- At distinct depths, collapsing red, green and blue into two RGBA32F
  batches (32 bytes per pixel) preserved transmission. A disjoint A–A–B
  split reproduced the exact color in front-to-back batch order. A–B–A
  missed by 0.125 even in that order.
- Under the K=8 allowance of 44 bytes per pixel including insertion scratch,
  two adjacent-merge records with half-float color missed by up to 0.857.
  Four FP32 visibility knots with a second color replay missed by 0.369.
  Both missed quality before a GPU trial.
- Across 64 randomizations, the four-ray cyclic dither reduced mean absolute
  change in crossing error from 0.329 to 0.0831. Its worst seed-mean bias
  was still 0.0234. The offline sweep varies rays and exact front layers
  separately, including a moving thin edge and camera cut. These CPU controls
  establish neither native ray costs nor a production shading path.

Keep the object-sorted control for this fixture. World preview, hosted Play
and relocated SDK activation are conditional on a qualifying result. The
[scene importer](best-effort-scene-import.md) still approximates glTF BLEND
as opaque. Admitting translucent materials, stable identities, depth policy
and an authored graph fallback requires separate content work.
