# Use diffraction templates and detectors

These templates render gratings, lenses and apertures, and measure the field or energy that reaches a detector.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## Render partially coherent diffraction

The **Steinberg — partially coherent diffraction** template
(`steinberg-plt`) renders surface diffraction of natural light with the
framework of Shlomi Steinberg and Ling-Qi Yan,
[*A Generic Framework for Physical Light Transport*, ACM TOG 40(4), article 139, SIGGRAPH 2021](https://doi.org/10.1145/3450626.3459791).
In that framework light carries two-point spatial coherence, and a light source's
size sets how coherent its light is. A diffracting surface's colors depend on that
coherence: a small source gives a sharp spectrum and a large one blurs it. The
template follows the paper's own renderings (§8.1, §8.4). Smooth metals become
sinusoidal gratings shaded with the paper's Eq. (42), and every other surface is
shaded classically. Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Plt --template steinberg-plt --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. The package requires a native Metal or Vulkan ray
profile; a `wgsl`-only package is rejected with a `Capability` diagnostic.
**Apply Configuration Template...** and Quick Add also offer the `SteinbergPlt`
configuration. It has `scene`, `view` and `color` inputs, a required `color` output
and optional `geometric` and `coherence` outputs.

A primary-hits pass records each pixel's surface in a 32-byte hit record, as in the
[MIS template](render-graph-templates.md#compare-light-and-bsdf-sampling-with-mis). Three passes then shade it
with the same random numbers:

| Pipeline node | Function in `main_shaders/shade.slang` | Image | Output |
| --- | --- | --- | --- |
| `shadeWave` | `ShadeWave` | Gratings in wave optics: Eq. (42), spectrally | `color` → `output` (Accumulate, ToneMap) |
| `shadeGeometric` | `ShadeGeometricOptics` | The same gratings in the geometric-optics limit (Appendix B) | `geometric` → `geometricOutput` (Accumulate, ToneMap) |
| `measureCoherence` | `MeasureCoherence` | Spatial coherence radius of the incident light (Definition 5.1) | `coherence` → `coherenceOutput` (Accumulate only) |

The viewport shows the wave-optics image first. Compare it with `geometricOutput`
to see what diffraction adds, as the paper's Fig. 8 compares its "wave" and
"geometric" copper bars.

### Make a grating and a natural light source

- **Gratings.** A surface is a grating when its material is a metal: the conductor
  model, or metallic-roughness with `Metallic` of at least 0.5. Its roughness must
  also be at most `PLT_GRATING_ROUGHNESS_MAXIMUM`; Ludus's smallest roughness,
  0.045, qualifies. Its height is `a sin(2πx / period)` across the grooves. The
  grooves follow the mesh tangent, or world +X projected onto the surface when the
  mesh has no tangents, or world +Z where +X is normal to the surface.
- **Natural sources.** Directional, point and spot lights are the paper's spherical
  natural sources (§5). A point or spot light has radius
  `PLT_POINT_SOURCE_RADIUS_MILLIMETERS`; a directional light has angular radius
  `PLT_DIRECTIONAL_SOURCE_ANGULAR_RADIUS`, the sun's by default. Mesh emitters and
  the environment light a grating with their actual shape.
- **Brightness.** A small source's peak radiance is very large: a 1 mm source has
  about a million times the radiance of a 1 m one of the same intensity. Its
  spectrum therefore outshines the diffusely lit walls, as a sun glint does. Lower
  the light's intensity, or the ToneMap exposure, to see the spectrum's colors.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `PLT_GRATING_PERIOD_NANOMETERS` | `740` | `400`–`8000` | Grating period, comparable to a DVD's 0.74 µm track pitch |
| `PLT_GRATING_AMPLITUDE_NANOMETERS` | `80` | `0`–`500` | Height amplitude `a`; `0` is a flat mirror |
| `PLT_GRATING_ROUGHNESS_MAXIMUM` | `0.05` | `0`–`1` | Roughest metal shaded as a grating |
| `PLT_POINT_SOURCE_RADIUS_MILLIMETERS` | `5` | `0.01`–`1000` | Natural source radius of point and spot lights; the largest of the paper's Fig. 8 sources is 1 cm across |
| `PLT_DIRECTIONAL_SOURCE_ANGULAR_RADIUS` | `0.004653` | `0.00001`–`0.5` | Angular radius of directional lights, in radians (the sun) |
| `PLT_COHERENCE_WAVELENGTH_NANOMETERS` | `550` | `380`–`780` | Wavelength of the coherence output |
| `PLT_COHERENCE_DISPLAY_MICROMETERS` | `100` | `0.1`–`1000000` | Coherence radius that the coherence output shows as white |

World units are metres. Change the settings in Properties or with the canvas's
**Edit Graph Settings...** action, as for the
[ReSTIR DI template](render-graph-restir-templates.md#use-the-built-in-restir-di-template).

### What the passes compute

The sources in `main_shaders/` cite the paper's equations at each step.

- **Coherence of natural light** (`natural_light.slang`). Definition 5.1 makes the
  degree of coherence of a sphere of radius ρ seen from distance `r` vanish first
  at `r_c = 4.4934 r / (k ρ)`. The coherence output writes this radius at each
  surface for the selected light, divided by `PLT_COHERENCE_DISPLAY_MICROMETERS`
  and averaged over light selection. It is zero where that light is occluded, and
  zero for the environment, which counts as incoherent. A mesh emitter's sphere is
  the bounding sphere of its triangles. For sunlight at 0.5 µm this gives the
  paper's 77 µm (§5.1).
- **Diffraction by the grating** (`grating.slang`). Eq. (42) convolves the
  surface's frequency response `T²` (Eq. (43)) with the Fourier transform of the
  incident light's coherence. For a sinusoid, `T²` has one peak per diffraction
  order `m`, where the grating equation `w_i,par + w_o,par = m (λ / period) g` holds.
  Its weight is `J_m(A_m)²`, with `A_m = k a (cos θ_i + cos θ_o)`; the Jacobi–Anger
  expansion gives these peaks. By the van Cittert–Zernike theorem, the coherence's
  transform is the source's angular brightness. For the uniformly radiating sphere
  it is `sqrt(1 − (q / q₀)²)` across its disk of angular radius `q₀`. So each order
  shows an image of the source at the wavelength that the grating equation sends
  toward the viewer. These closed forms are derived from the paper's equations; the
  paper does not print them.
- **Spectral camera** (the renderer's `spectral_sensor.slang`, which the
  [wave-tracing template](wave-optics-rendering.md#spectral-optical-connections) and spectral reference
  captures share; the CPU oracle reads the same constants). The full-range sampler
  draws wavelengths uniformly over 380–780 nm. Both Steinberg templates evaluate the CIE 1931 2° observer using the multi-lobe fit in
  [Wyman, Sloan and Shirley, §2.2, Eq. (4)](https://jcgt.org/published/0002/02/01/paper.pdf#page=4).
  To form the camera response, they convert XYZ to linear sRGB at each wavelength,
  clip negative channel sensitivities to zero for accumulation, and scale each channel
  so a unit equal-energy spectrum reads as white.
  Scene emissions and reflectances use a three-band spectrum. White gives a flat
  spectrum. Other linear RGB inputs round-trip within numerical precision when all
  three computed band values are nonnegative. A saturated input such as pure red
  needs a negative green-band value. The shader clips that value to zero, so the
  camera reads back some green.
- **Estimators** (`shade.slang`). For a directional, point or spot light, every
  order is integrated over the band of wavelengths in which it sees the source's
  disk, with four stratified wavelengths per band. For a 1 mm source that band is
  about a nanometre wide; drawing wavelengths across the whole range would rarely
  find it. Mesh emitters and the environment are reached by one ray along an order
  sampled near its expected efficiency. The geometric pass replaces the orders with
  mirror facets of the same sinusoid: slopes `s = (2πa / period) sin θ`, θ uniform.
  For a delta light it integrates over the slopes whose reflection can reach the
  source; for extended sources it traces one sampled facet.

Each invocation makes at most one surface query and one visibility query, so the
technique declares `surface_queries: 1` and `visibility_queries: 1`. New shader
programs have `SteinbergPlt`-prefixed IDs and sources under
`steinberg_plt/main_shaders/`. The settings join the manifest's Graph settings,
and existing values are kept.

Departures from the paper, also listed in the sources:

- Polarization is ignored. Eq. (42) applies the Church polarization factors; the
  template is scalar and multiplies each order by the material's unpolarized Fresnel
  reflectance. Orders are not renormalized, so, as in Kirchhoff scattering, their
  efficiencies sum to one only approximately.
- Only light that reaches a grating directly from a source is diffracted. The paper
  traces from the light sources with a bidirectional path tracer, so its light also
  diffracts after other bounces (§8.4); this template gathers from the camera.
  Participating media (§8.3) are not supported.
- Delta lights remain points for shadow rays and for classical surfaces; only the
  grating sees their natural-source disk.
- The geometric-optics comparison ignores shadowing and masking between facets, as
  Kirchhoff scattering does.

A small source's features can be smaller than a pixel. At the default 5 mm and
about a metre away, the mirror glint of a point light is a few milliradians
across, and pixel jitter hits it in only a few samples: such glints converge
slowly at low resolution. A larger radius gives larger, less colorful features.
The traced estimate for extended sources draws one wavelength per sample, so its
diffraction colors converge more slowly than a delta light's.

Evidence, from `ludus_render_graph_ray_tests` (`[steinberg-plt]`) on Metal, in the
Cornell room with its back wall replaced by a white-metal grating at the default
740 nm period and 80 nm amplitude:

- **Dispersion.** Under a 20 mm point source, the first diffraction order is a
  spectrum down the back wall, violet above red, with a mean saturation of 0.89
  over its bright pixels after 256 samples. Geometric optics shows a white streak
  there instead, at most 0.04 saturated.
- **Coherence.** A 200 mm source, whose light is coherent over a radius ten times
  smaller, blurs the same spectrum to a mean saturation of 0.61, as the paper's
  Fig. 8 shows for its largest source.
- **Short-wavelength consistency.** With zero amplitude, the wave and geometric
  images are byte-identical under both the ceiling area light and the point
  source. The mirrored white ceiling light reads (246, 246, 246), so the spectral
  camera and the uplift preserve white.
- **Sunlight.** Under a directional light with the sun's angular radius, the
  coherence output reads 84.5 µm at 550 nm on the back wall: the paper's 77 µm
  scaled from 500 nm. A floor parallel to the light reads zero.

Vulkan has not been run for this template.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/steinberg_plt/main.lurender.json).

## Render practical physical optics

The **Steinberg — practical physical optics** template
(`steinberg-physical-optics`) path traces with the beams of Shlomi Steinberg,
Pradeep Sen and Ling-Qi Yan,
[*Towards Practical Physical-Optics Rendering*, ACM TOG 41(4), article 132, SIGGRAPH 2022](https://doi.org/10.1145/3528223.3530119).
Each beam carries a Stokes vector (its radiance and polarization) and the
anisotropic Gaussian spatial coherence of each transverse component
(Definition 3.1). Surfaces scatter beams with the paper's wave BSDF, which
diffracts light by the surface's power spectral density, blurred by the light's
coherence. Unlike the [`steinberg-plt` template](#render-partially-coherent-diffraction),
every surface is a coherence-aware material and light is followed over several
bounces. Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Optics --template steinberg-physical-optics \
  --output offscreen --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. Every pass issues native ray queries, so the template
requires native ray tracing; a `wgsl`-only package is rejected with a `Capability`
diagnostic. **Apply Configuration Template...** and
Quick Add also offer the `SteinbergPhysicalOptics` configuration. It has `scene`,
`view` and `color` inputs, a required `color` output and optional `radiometric` and
`coherence` outputs.

A primary-hits pass records each pixel's surface in a 32-byte hit record, as in the
[MIS template](render-graph-templates.md#compare-light-and-bsdf-sampling-with-mis). Three passes then trace
the same camera paths with the same random numbers:

| Pipeline node | Function in `main_shaders/shade.slang` | Image | Output |
| --- | --- | --- | --- |
| `shadeWave` | `ShadeWave` | Paths evaluated with beams: coherence, polarization and the wave BSDF | `color` → `output` (Accumulate, ToneMap) |
| `shadeRadiometric` | `ShadeRadiometric` | The same paths evaluated classically: unpolarized, with D in its coherent limit | `radiometric` → `radiometricOutput` (Accumulate, ToneMap) |
| `measureCoherence` | `MeasureCoherence` | Characteristic coherence length of the light at the first surface | `coherence` → `coherenceOutput` (Accumulate only) |

The viewport shows the wave-optics image first. Compare it with
`radiometricOutput`, as the paper's Fig. 13 compares its renderer with a
radiometric one.

### Materials, lights and coherence

The template maps the scene's materials onto the paper's (§4.1):

- **Rough surfaces** are the Gaussian surfaces of §4.1.1, with a direct
  (specular) lobe and a scattered lobe whose D is Eq. (28). Conductors use the
  material's complex index. A metallic-roughness metal's index comes from its base
  color through Ole Gulbrandsen's
  [artist-friendly metallic Fresnel](https://jcgt.org/published/0003/04/03/), with
  the edge tint equal to the base color. Dielectrics use `PO_DIELECTRIC_ETA`, or
  the coating index of a coated-diffuse material.
- **Diffuse bases.** A dielectric's base is the perfectly diffuse surface of
  §4.1.2, weighted by the interface's transmittance. The diffuse material model has
  no interface.
- **Gratings.** Metals at or below `PO_GRATING_ROUGHNESS_MAXIMUM` are the
  sinusoidal gratings of §4.1.3, with orders `|n| ≤ PO_GRATING_ORDER_MAXIMUM`. The
  grooves follow the mesh tangent, as in the `steinberg-plt` template.
- **Roughness.** The paper parametrizes a Gaussian surface by its rms height `q`
  and correlation length `σ_s`; the scene gives a GGX alpha `α`. The template
  chooses `σ_s` so that the coherent lobe's half-vector spread is `2α` at 550 nm,
  and `q = √α · PO_RMS_HEIGHT_AT_FULL_ROUGHNESS_NANOMETERS`. Smooth surfaces keep
  most of their direct lobe; rough ones scatter it (Eq. (22)).

Light sources emit natural, unpolarized light (§4):

- **Radiators.** Mesh emitters, point and spot lights are small radiators of area
  `A` emitting into a solid angle `Ω`. By Eq. (25) their light's coherence length
  is `(r / k) √(2πΩ / A)` after a distance `r`. With the paper's `A = 1 mm²` and
  `Ω = 1 µsr`, that is about 0.2 µm per metre at 500 nm: artificial light is weakly
  coherent, and a grating's orders blur (the paper's Fig. 10).
- **Directional lights** are sunlight, coherent over `PO_SUN_COHERENCE_MICROMETERS`
  at 550 nm, about 50 µm (§4).
- **The environment** arrives with the coherence of the least coherent light the
  template renders: a radiator after `PO_ENVELOPE_DISTANCE_CENTIMETERS` at 380 nm.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `PO_RADIATOR_AREA_SQUARE_MILLIMETERS` | `1` | `0.001`–`1000` | Radiator area `A` of mesh emitters, point and spot lights |
| `PO_BEAM_SOLID_ANGLE_MICROSTERADIANS` | `1` | `0.001`–`1000000` | Beam solid angle `Ω` |
| `PO_SUN_COHERENCE_MICROMETERS` | `50` | `0.1`–`10000` | Coherence length of directional light at 550 nm |
| `PO_LONGITUDINAL_COHERENCE_MILLIMETERS` | `1` | `0.001`–`1000` | `σ_zz`, the coherence length along the beam |
| `PO_ENVELOPE_DISTANCE_CENTIMETERS` | `10` | `0.1`–`100000` | Distance that defines `σ_min`, the least coherent light (sampling envelope and environment) |
| `PO_RMS_HEIGHT_AT_FULL_ROUGHNESS_NANOMETERS` | `250` | `0`–`10000` | Rms height `q` of a surface with roughness 1 |
| `PO_DIELECTRIC_ETA` | `1.5` | `1`–`4` | Refractive index of dielectrics |
| `PO_GRATING_ROUGHNESS_MAXIMUM` | `0.05` | `0`–`1` | Roughest metal shaded as a grating |
| `PO_GRATING_PERIOD_NANOMETERS` | `740` | `400`–`8000` | Grating pitch `Λ` |
| `PO_GRATING_HEIGHT_NANOMETERS` | `160` | `0`–`1000` | Grating height `b` (Eq. (33)) |
| `PO_GRATING_ORDER_MAXIMUM` | `3` | `0`–`8` | Highest rendered order `N`; the paper renders orders up to ±3 |
| `PO_PATH_VERTICES` | `3` | `1`–`3` | Scattering events per camera path |
| `PO_CAMERA_POLARIZER` | `false` | | Put a linear polarizer in front of the camera |
| `PO_CAMERA_POLARIZER_ANGLE_DEGREES` | `0` | `0`–`180` | Polarizer axis, from the image's right towards its up |
| `PO_COHERENCE_WAVELENGTH_NANOMETERS` | `550` | `380`–`780` | Wavelength of the coherence output |
| `PO_COHERENCE_DISPLAY_MICROMETERS` | `100` | `0.001`–`1000000` | Coherence length that the coherence output shows as white |

World units are metres. Radiators give coherence lengths below a micrometre, so
lower `PO_COHERENCE_DISPLAY_MICROMETERS` to about `1` to see them in the coherence
output; at the default, only sunlight shows.

### What the passes compute

The sources in `main_shaders/` cite the paper's equations at each step;
`wave_optics.slang` holds the scene-free formalism.

- **Paths** (§4). Each pixel traces one camera path of up to `PO_PATH_VERTICES`
  scattering events. Every vertex draws one lobe of its material, connects to one
  light and continues along a direction from that lobe. Light found by the
  continuation is weighted against the connection by the power heuristic.
  Directions come from the maximally incoherent envelope of Eqs. (23), (24) and
  (31): two Gaussians in the half-vector analogue `h`, independent of the light's
  coherence. Only when a light-to-camera path is complete is it evaluated with
  beams, from the light towards the camera, as the paper does.
- **Beams** (Definition 3.1, Eq. (25)). A beam's shape matrices are
  `(r / k)² θ` across it and `σ_zz²` along it; `θ` stays constant on
  propagation, so only the distance `r` grows.
- **Scattering** (Eqs. (16), (20), (22), (29)). Each transverse component is
  diffracted by D with its own shape matrix, rotated to the surface and restricted
  to its plane. The Fresnel Mueller matrix then acts in the s/p frame. The scattered
  shapes are rotated and deformed by `U`, whose Hessians come from five extra
  Fresnel evaluations, as in the paper. A grating's D sums its orders' Gaussians,
  each weighted by `J_n(υ)²` (Eq. (34)).
- **Spectrum.** Four hero wavelengths per path, with the `steinberg-plt` camera and
  RGB uplift. A grating lit directly by a point, spot or directional light is
  integrated over each order's wavelength window instead, because a coherent order
  lights a pixel over only about a nanometre of wavelengths.

Each invocation makes at most three surface queries and three visibility queries.
New shader programs have `SteinbergPhysicalOptics`-prefixed IDs and sources under
`steinberg_physical_optics/main_shaders/`.

Departures from the paper, also listed in the sources:

- Camera paths with next-event estimation replace the paper's bidirectional
  tracer. Birefringent slabs (§4.1.4) and transmission are not rendered; glass
  (dielectric) surfaces keep their own IOR over a black base, so only their
  reflective interface appears. Four hero
  wavelengths replace the paper's 16 spectral samples.
- The paper's D scales with `q²` and its pBSDF with `1/λ²`, which do not combine
  into a dimensionless BRDF. D is normalized to a unit-integral Gaussian in `h / k`,
  so the scattered lobe carries `1 − α_direct` of the light (Fig. 5 requires energy
  to be conserved). The same normalization makes Eq. (32) the Lambertian BRDF.
- Eqs. (29), (30) and (57) give the frame's `x` component `|f_pp|²`, so `x` is the
  p axis; §4.1.1's text names the axes the other way round.
- Eq. (18) normalizes `U` by `|Ũ⁻¹|`; the template normalizes it to unit
  determinant, as the text says. Where binary32 cannot resolve the Fresnel
  intensity's curvature, the Hessian's eigenvalues are raised to the resolvable
  bound, and their ratio is capped at 100.
- Eq. (16) scales `S₂` and `S₃` by D of the ½ component, which can leave a degree
  of polarization above one. The template enforces Eq. (9) after every interaction.
- The roughness mapping, the dielectric's diffuse base, the metallic-roughness
  index and the sunlight coherence at 550 nm are the template's choices; the paper
  does not define them for these inputs.
- Point and spot lights are radiators for coherence and points for visibility.

`D` and the sampling envelope are evaluated in a basis aligned with the beam's
projected direction, where the `10⁸` longitudinal variance adds to one matrix
element only. In the surface's own axes, binary32 loses the lobe's narrow
direction to cancellation.

Expect noise. With the paper's settings, `σ_min` makes the envelope almost
uniform over the hemisphere, so glossy lobes and gratings reached by continuations
converge slowly, as the paper notes for its gratings (§5). Raise
`PO_ENVELOPE_DISTANCE_CENTIMETERS` for a narrower envelope; any value is unbiased.

Evidence, on an Apple M5 GPU with Metal:

- **Scattering core.** The CPU oracle (`steinberg_physical_optics_oracle.cpp`)
  checks Eq. (29) at Brewster's angle, the coherence of sunlight and of radiators,
  the energy of D at two coherences (within 0.1%), the conserved coherence area
  under Eq. (20), Eq. (34)'s Bessel weights and the envelope's unbiasedness. The
  template's `wave_optics.slang` matches the oracle on 64 random cases on the GPU
  (`[steinberg-physical-optics][parity]`), with radiances within 0.2%.
- **Diffuse room.** In the Cornell room with every material perfectly diffuse,
  the wave and radiometric images are byte-identical after 64 samples, as Eq. (32)
  predicts.
- **Sunlight.** The coherence output reads 127 of the expected 127.5 for 50 µm
  shown per 100 µm; a floor parallel to the light reads zero.
- **Coherence blurs a grating.** With the back wall a white-metal grating and a
  point light 1.9 m away, a radiator of 0.001 mm² (coherent over about 13 µm)
  shows the first order as a spectrum on the centre columns, violet above red,
  with only 4 bright pixels elsewhere on the wall. The paper's 1 mm² radiator
  (about 0.4 µm) spreads the orders over 88. The radiometric image shows no
  spectrum.
- **Polarization.** In a glossy room, the mean radiances behind polarizers at 0°
  and 90°, 0.129 and 0.126, add up to the unpolarized 0.252 within 1.3%. The
  radiometric images are unpolarized.

Vulkan has not been run for this template. The native ray-query traversal was not
used: on Metal, paths with several surface and visibility queries per invocation
returned non-finite radiance in many pixels, varying between identical runs, while
the compute BVH returns the same paths deterministically.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/steinberg_physical_optics/main.lurender.json).

## Read a planar mask in a graph

A **planar mask** is a thin opaque screen. For parallel strips, one ordered list
of openings decides which points are opaque and where light diffracts, so a graph's
visibility and its edges cannot disagree
([issue 4166](https://github.com/The-Ludus-Project/Ludus/issues/4166)).

| Mask | Openings along local x | Boundaries |
| --- | --- | --- |
| Knife edge | One, without an end on one side | 1 |
| Single slit | One | 2 |
| Double slit | Two, with an opaque strip between them | 4 |

The mask lies in local z = 0, and its front faces local +Z. Its openings run along
local Y without ends. Transform scale multiplies their positions and widths. The
openings are in ascending order and never touch. An opening's index is its identity,
and boundary `2 * opening + end` identifies each end: 0 for the lower, 1 for the upper.
Together with the surface's source identity it stays the same when the World is saved
or another surface is added.

**In the editor.** Follow [Place a planar mask](editor-workspace.md#place-a-planar-mask).

**In C++.** Set `AnalyticSurface::Mask` with `AnalyticSurfaceKind::PlanarMask`
(`ludus/graphics/renderer/analytic_surface.hpp`). `TryGetAnalyticEdge` and
`IsAnalyticScreenSegmentBlocked` are the binary64 references of the shader functions.

An installed host can also include `ludus/graphics/renderer/planar_screen.hpp`
and call `renderer::TryBuildPlanarMask` with a FoundationGeometry
`PlanarConstruction`, a destination mask and an optional diagnostic.
Set `MaxBytes` for scratch and result arrays. C++ operands use table indices.
The [World reader](editor-workspace.md#save-a-planar-construction) resolves the saved
IDs to those indices. Supply placement on the analytic surface.

Only the root produces a mask. For strips it must leave opaque material and one or two
openings, including any unbounded ends. Finite boundaries must stay within
±1,000,000 local metres and remain strictly ordered in binary32. Over-budget,
unsupported or collapsed results leave the destination unchanged. Publish
one surface per screen with its entity identity and a new scene revision.
Closest hit, direct visibility, both legs of an edge path and oriented edges
then read the same evaluated openings. Cutters add no blockers.

World composition uses the existing LUSCN records. An uncut root uses
an analytic plane. When a version 2 construction exceeds one mask, the
Editor partitions the evaluated material into disjoint opaque intervals,
one mask per interval. Each one is open outside its occupied interval.
The whole list is published together. The first record keeps the entity
identity. Further records use distinct IDs derived from the entity and
interval ordinal. Use the construction paths for editing across topology
changes. Installed hosts can consume all these records. The single-mask
C++ function above still reports capacity when given more than two openings.
The editable nodes stay in the World. Neither `.luscene.json` v1 nor finite
mesh apertures change.

**Rectangular cuts.** Pass the construction to `TryBuildContourMask` and put the
result on one analytic surface. Apply its frame once with `ShapeToWorld`.
`Mask.SegmentCount` counts directed sides. Use `TryGetContourEdge` with a
zero-based segment index. Its first endpoint is `PointWorld` and its second
is `PointWorld + TangentWorld * LengthWorld`. `OpaqueSideWorld` points into
the material even under mirroring. A finite side owns only its span.
Rebuild older analytic graphs to enable contour queries.

**In a shader.** `scene_shader.luslh` declares these functions for any ray graph whose
providers include `Analytic`. `SCENE_PLANAR_MASK_API_VERSION` is their version,
now 2. A half-plane answers them as a mask with one boundary.

| Function | Purpose |
| --- | --- |
| `GetAnalyticSurface(scene, index).Mask`, `IsScenePlanarMaskOpen(mask, x)` | Membership of a local x. A boundary is opaque |
| `IsSceneScreenOpen(mask, positionLocal.xy)` | Membership for both strips and contours. Exact rims are opaque |
| `GetSceneContourEdge(scene, surfaceIndex, segmentIndex)` | Finite side in World space, indexed up to `Mask.SegmentCount` exclusive |
| `GetSceneScreenEdgeCount(scene, surfaceIndex)` | Number of unbounded diffraction edges, zero for contours, spheres and planes |
| `GetSceneScreenEdge(scene, surfaceIndex, edgeIndex)` | One edge: source and boundary identities, a point, the unit tangent and the unit direction into the opaque side |
| `IsSceneScreenSegmentBlocked(scene, segment, owned)` | Whether an opaque part of any screen crosses a segment. Charges no query |
| `GetSceneDetectorCellFootprint(detector, cellIndex)` | Centre, half axes and area of a [detector](#measure-a-field-on-a-virtual-detector) cell |
| `GetSceneDetectorWindowPosition`, `TryFindSceneDetectorCell` | World position to window coordinates, and window coordinates to the cell |
| `TryIntersectSceneDetectorPlane(detector, ray, out distanceWorld, out window)` | Where a ray meets the detector's unbounded plane |

`TraceClosestInteraction` and `TestRayVisibility` also find masks, with the other
analytic surfaces.

`TryGetSceneDetector` returns the detector's frame and its light for any number of edges,
voxel grids and distance fields. Those limit only the built-in field estimator, which
reports them in `SceneDetector.Status`. The light is missing only when the scene has no
single point or directional light with zero extent.

**Test the legs of a diffracted path.** Each leg starts or ends on the screen that owns
the edge. Pass that edge as `owned`:

```c
SceneScreenEdge edge = GetSceneScreenEdge(scene, 0, 0);
bool isBlocked = IsSceneScreenSegmentBlocked(scene, sourceToEdge, edge) == true ||
                 IsSceneScreenSegmentBlocked(scene, edgeToDetector, edge) == true;
```

Leave the same margin out at both ends of a segment and store it in
`MinDistanceWorld`. The owning screen is skipped only when an end of the segment lies on
the finite span or unbounded line within that margin. Every other screen is tested, and naming an edge
never opens the mask to a segment that crosses it. Spheres, planes and meshes do not
count here. Test them with `TestRayVisibility`.

**Where masks work.**

| Consumer | Support |
| --- | --- |
| Saved Worlds and their cells | Yes. Analytic screens stay loaded in every cell |
| Cooked scenes | Intervals from v25 and contours from [LUSCN v26](../architecture/content-resources.md#typed-source-materials-luscn-v7). A scene without a mask keeps its earlier version and bytes |
| Ray graphs with the `Analytic` provider | Yes, through interface v2. Graphs built before masks refuse the World and ask for a build |
| Virtual detector, CPU and GPU | Up to four unbounded edges. Finite contours report unmodelled geometry. The detector itself exists only in the Editor and is not cooked |
| Raster passes, CPU reference capture, wave power | No, as for [every analytic surface](render-graph-scene-shaders.md#trace-analytic-spheres-and-planes) |

Limits:

- An interval mask has at most two openings. A contour mask has at most 32 directed sides.
- The screen has no thickness, and the detector treats it as absorbing.
- Boundary coordinates are at most 10<sup>6</sup> local units.

The `planar_mask` fixture (`tests/sdk_consumer/rg2/planar_mask`) is a complete graph
that uses these functions without the detector's field estimator. It writes raw records
that `render_graph_planar_mask_tests.cpp` compares with the CPU, and that the installed SDK
test `ludus_sdk_planar_mask` compares with plane geometry written out by hand. The CPU cases
(`planar_mask_tests.cpp`) compare membership, edges and sides with
[planar constructive geometry](../modules/foundation/geometry.md), which shares no code with masks,
and the field of a double slit with the sum of two Fresnel–Kirchhoff slits. The
[shipped double-slit World](../architecture/scene-source-format.md#analytic-diffraction-controls)
compares four edges with an exact solution of the same model. The
[coverage ledger](gpu-coverage-ledger.md) records the adapters.

For a detached Linux or macOS test, copy `planar_mask/`, `planar_mask.cpp`,
`planar_screen_fixture.h` and `rg2/planar_mask/` from `tests/sdk_consumer`,
preserving their relative paths. From the copy, configure against the
installed SDK with the matching toolchain and pinned shader tools.

```sh
cmake -S planar_mask -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_PREFIX_PATH="$LUDUS_PREFIX" \
  -DLUDUS_SLANG_COMPILER="$LUDUS_SLANG_COMPILER" \
  -DLUDUS_SPIRV_VALIDATOR="$LUDUS_SPIRV_VALIDATOR"
cmake --build build
ctest --test-dir build -V -R '^ludus_sdk_planar_mask$'
```

After the two slit controls, four sets of 64 rays check the plane, plate,
reversed plate and plate with a nearer half-plane. The host and shader
classify the same signed grid, including exact binary32 rims. Compare
membership, nearest identity, hit distance, facing, decoded hit, visibility
and endpoint ownership exactly. The fixture compares positions and lengths
within 2 µm and unit vector components within 0.000002. A capability skip
leaves the backend unverified.

## Measure a field on a virtual detector

A **virtual detector** is a passive rectangle in the scene. Each of its cells stores
the complex field of one coherent light behind opaque half-planes or a
[planar mask](#read-a-planar-mask-in-a-graph), and the field's relative power. It is a measurement, separate from the picture: no camera, exposure
or colour enters it ([issue 3689](https://github.com/The-Ludus-Project/Ludus/issues/3689)).

**In the editor.** Follow
[Measure a field on a virtual detector](editor-workspace.md#measure-a-field-on-a-virtual-detector)
to set up a knife edge and read the result. The **Virtual detector — field behind
half-planes** graph template (`virtual-detector`) measures on the GPU, and the
Detector tab compares its cells with the CPU reference.

**In C++.** Point `SceneShaderInputs::DetectorOrNull` at a `VirtualDetector`
(`ludus/graphics/renderer/virtual_detector.hpp`). It sets the window's centre, two
unit axes, size in metres, columns and rows, footprint samples, response and wavelength.
`MeasureVirtualDetector` is the binary64 CPU reference.
`MeasureVirtualDetectorPaths` can also write one `DetectorPaths` per cell.
It records the existing centre queries in order, including untested legs after
an early exit. An edge field is the candidate before visibility. Both legs
must pass for it to contribute. These optional CPU diagnostics leave the GPU
record layout and the power quadrature unchanged. See
[Inspect a detector row](editor-workspace.md#inspect-a-detector-row-and-sweep-the-opening).

**In a shader.** `scene_shader.luslh` declares the same measurement for any ray graph
whose providers include `Analytic`:

| Function | Purpose |
| --- | --- |
| `TryGetSceneDetector(scene, out detector)` | The scene's detector; false without one |
| `GetSceneDetectorCellCount`, `GetSceneDetectorCellSampleCount`, `GetSceneDetectorSamplePosition` | The sampling: cells, samples per cell and a sample's world position |
| `GetSceneDetectorSensitivity(detector, cellIndex, cellSample)` | Dimensionless weight at that position, before normalization |
| `MeasureSceneDetectorSample(scene, inout queries, sampleIndex)` | Measure one sample. Launch a buffer-only pass of `LUDUS_DETECTOR_MAX_SAMPLES` work items |
| `AddSceneDetectorSample(inout sum, sample)`, `FinishSceneDetectorCell(scene, detector, cellIndex, sum)` | Resolve a cell's samples into its record |
| `GetSceneDetectorStatus(header)` | Whether a record holds a measurement, or why not |
| `TrySelectDetectorKnife` | Match one three-vector record to a unique unbounded edge of a half-plane or planar mask. Start with a zero mask for each scene. An absent, ambiguous or repeated edge fails. See the [mapped slit example](../architecture/rendering-workflows.md#send-the-double-slit-from-csg-to-lusl). |
| `MeasureSelectedDetectorPoint` | As `MeasureSceneDetectorPoint`, with a final `edgeMask` argument. Bits count boundaries in surface order then local boundary order. All screens still block. |
| `ApplySceneDetectorResponse` | After a custom point estimate, pass the detector, cell index, sample index within the cell and the sample by `inout` before accumulating. This preserves the calibrated response, including for unresolved cells. |
| `HasOmittedDetectorEdges(header)` | Whether a measured result left out diffraction terms. The CPU cell and decoded GPU record expose `HasOmittedEdges`. |
| `TryIntersectSceneDetector(detector, ray, out distanceWorld, out cellIndex)` | Find the cell under an inspection ray, for display |

### What a cell holds

| Value | Meaning | Unit |
| --- | --- | --- |
| Field | Total field at the cell's centre, divided by the field that the unobstructed light would give there. Phase follows exp(−ikr), with k = 2π/λ | 1 |
| Diffracted field | The edges' part of that field. The rest is the direct field, one or zero | 1 |
| Relative power | Sensitivity-weighted mean \|field\|² over the cell's footprint | 1 |
| Position | World position of the cell's centre | m |
| Status | **Measured**, or the reason that the cell is unresolved | |

One footprint sample measures the power at the centre. With N > 1, only the
N × N midpoints contribute to power. The separate centre sample supplies the
complex field. Averaging fields across the footprint would cancel phase.

The field at a sample is

```text
u = V + sum over screen edges h of u_h        relative power = |u|^2
```

`V` is one when no screen crosses the straight path and zero otherwise. `u_h` is
the [UTD edge field](wave-optics-rendering.md#utd-edge-diffraction-connections) of edge `h` of a half-plane or
planar mask, evaluated on its unbounded line. The same boundaries decide the straight
path and both legs of every diffracted path. The terms add as complex numbers before squaring, so
the field stays continuous where the straight path disappears.

The screens are **absorbing**: `u_h` is the mean of the soft and hard perfect
conductors' fields, in which the reflected terms cancel. On the shadow boundary of
one half-plane a plane wave leaves one half of the field, so the relative power is
one quarter.

### Calibrate a planar detector

Keep the [saved slit](editor-workspace.md#measure-the-shipped-knife-edge-and-slit)
and switch only `VirtualDetector::Response`. Write `u` for distance along local X
from the left edge divided by window width. Both responses have support on
the window alone and unit mean sensitivity. `UniformV1` uses `s = 1`.
`LinearXV1` uses `s = 2u`, a synthetic calibration fixed to the detector,
independent of row, frame, wavelength and field. The dark edge has zero area.
Moving or rotating the window carries the ramp with it. Curved sensors need
a different position map, normals, area measure and inverse mapping.

For cell area `A = width × height / (columns × rows)` in m², midpoint k
represents `A/N²` m². At the point setting use N = 1. Obtain each position
and sensitivity with `GetVirtualDetectorSamplePosition` and
`GetVirtualDetectorSensitivity` before applying the response.

```text
P_cell = sum(s_k × |field_k|²) / sum(s_k)
A_effective = A × sum(s_k) / N²
integrated relative power = sum over included cells of A_effective × P_cell
weighted mean = integrated relative power / sum of included A_effective
```

The cell centre gives the exact average sensitivity for both linear laws.
`IntegrateVirtualDetectorPower` therefore works on raw CPU or decoded GPU
cells without resampling. The integral has units of m² because the input is
relative power. The mean has unit 1. Neither gives watts or intercepted flux.
A constant input of one gives 0.64 m² and 1 respectively on the full control.
For input power `u`, the uniform mean is 1/2. The ramp gives 2/3 with midpoint
error `1/(6 M²)` for M equally spaced samples across the window.

One unresolved sample invalidates the cell, including an unresolved centre.
Nonzero mask bytes exclude whole cells from the SDK integral. Only measured,
unmasked cells contribute to either sum. Report their count and effective
area, and leave the mean undefined with zero coverage. Never extrapolate
partial coverage to the full window. A blocked path under **Block Only**
still contributes its modelled power.

Preserve the entire sample header between passes. Bit 18 identifies the
ramp and the second header lane carries its binary32 sensitivity. The cell
header retains the response bit even on failure. Rebuild an older graph if
its records identify a different response. The shipped graph uses the same
field solver and record sizes for both settings.

**Measured on Apple M5 Metal, macOS 26.6, revision `f60e56e90`.** The
[Editor and installed SDK](gpu-coverage-ledger.md) each measured the same
25 cells behind the saved single slit with 4 × 4 midpoints per cell.
The table gives maximum absolute differences from each program's binary64
reference before display, rounded up. Limits are 0.0015 for the complex
field difference, 0.004 for relative power and 1 µm for position.

| Response and window centre X | Editor field | Editor power | SDK field | SDK power |
| --- | ---: | ---: | ---: | ---: |
| Uniform, 0 m | 5.36e-7 | 4.76e-7 | 5.69e-7 | 1.92e-7 |
| Linear X, 0 m | 5.36e-7 | 3.79e-7 | 5.69e-7 | 3.37e-7 |
| Linear X, 0.1 m | 1.36e-6 | 3.22e-7 | 1.01e-6 | 1.44e-7 |

Every cell passed the position check. There were no status disagreements
or phase-precision exclusions. Camera changes left values unchanged.
The Editor refused linear records paired with uniform metadata and
recommended rebuilding the graph. The separate blocked-footprint test
rejected a missing path and measured 0.75 under **Block Only**, compared
with 0.5 for the uniform response.

### Unresolved cells

A cell outside the model stores its reason and zero values. The template draws it
magenta. Nothing replaces it with an RGB estimate.

| Reason | Repair |
| --- | --- |
| Not exactly one lit light | Keep one light with a positive intensity |
| The light is a spotlight, or has an angular radius or coherence width | Use a Point Light, or a Directional Light with both set to zero |
| More than 4 screen edges: one for each half-plane and one at each end of a mask's openings | Remove or disable half-planes or masks |
| A voxel grid in the scene | Disable it: no path tests voxels |
| A distance field in the scene | Disable it: no path tests distance fields |
| A mesh, sphere or plane meets a path | Move it, or set **Other geometry** to **Block Only** (`VirtualDetectorGeometry::BlockOnly`). The path is then blocked without an edge field of its own, and the cell is marked |
| Another screen blocks one leg | Separate the screens: the field needs diffraction by two edges in a row |
| The light or the cell lies in the plane of a screen or on its edge | Move the detector or the light |
| The light or the cell is too few wavelengths from an edge (kL < 10, point lights) | Move away from the edge or use a shorter wavelength |
| Single-precision phase (GPU only) | Read the CPU value, move the scene closer to the origin or use a longer wavelength |

A mesh blocks a path wherever it is, including outside the detector's outline and the
inspection camera's view.

### Virtual detector limits

- Half-planes and masks are absorbing and thin. Conducting screens, wedges and reflected
  fields are not measured.
- Each path diffracts once, at half-planes and masks only. The sum leaves out light
  that diffracts at one end of an opening and then at the other, so openings only a few
  wavelengths wide are outside the model. Mesh edges block or reject; they add no field. [Wave tracing](wave-optics-rendering.md#utd-edge-diffraction-connections) diffracts at
  finite mesh edges, with its adjacency and endpoint tests.
- One detector and one coherent light per scene, at most 16,384 cells and 65,536
  samples. The light's colour, intensity and range do not change relative values.
  Emissive surfaces and the environment are not measured.
- Do not add relative power to camera radiance. They have different units.
- A detector is an editing and research tool. It is not cooked into games.

### Qualify an incoherent source at a knife edge

The optical slice experiment selects the detector centre R. Its emitter A is a
uniform 0.125 m × 0.0625 m rectangle in XY centred on the bench point light.
The light marks the centre only. For source point S, let V be straight visibility
and D the complex single-edge field, both relative to the unobstructed field
from S to R. Measure the dimensionless mean

    P(R) = ∫_A |V(S,R) + D(S,R)|² dA(S) / area(A).

Each point is its own coherence group. Sum amplitudes within that group,
then average powers across points. This normalization gives each point equal
weight even when distances differ. There is no receiver cosine, camera
response or conversion to radiance.

Use one absorbing half-plane at z = 0 with edge along Y at x = 0. Source and
receiver centres have x = 0, on the positive and negative Z sides respectively.
The straight ray's absolute X crossing on the screen, divided by the crossing
for the source rim, is r = |S.x| / a with a the half width. With b the source
height, use the auxiliary coordinate r to fold the two sides into the seed map

    u = r − r²/4,   v = (S.y − centre.y)/b + 1/2.

For uniform u,v in [0,1), u ≥ 3/4 is a null of mass 1/4. Keep it in the mean
with value zero. Otherwise invert on [0,1], choose either signed root with
probability 1/2 and use J = (1 − r/2)/(a b) per square metre. The seam has
zero area and uses the limiting density. The output density q = J/2 integrates
to 3/4 and is positive throughout the source interior. Score a draw as
|V + D|² / (area(A) q). A failed solve or unsupported scene invalidates the
experiment. Never turn it into a null.

Use `ValidateOpticalSlice` before replaying `DrawOpticalSlice` and
`EvaluateOpticalSliceDensity`. Use `MeasureOpticalPower` for a full CPU
estimate. The detector must have footprint 1. A mesh remains in every
visibility query. **Block Only** omits its own diffraction. Multiple screens,
a tilted or displaced edge, a directional light or a different detector
domain have no qualified map. The normal coherent graph is unchanged.

The `[optical-slice]` renderer tests use a mixed bench with a partial mesh
blocker. The installed `tests/sdk_consumer/diffraction_worlds` project adds
the mirrored blocker to the saved knife-edge World and runs
`ctest -R ludus_sdk_diffraction_optical_slice -V`. Its two qualification kernels replace
the installed template's measure and resolve passes for this test only.
They generate and trace one connection per non-null draw on the GPU, then
reduce three raw powers at the same receiver. Read records 0, 1 and 2 as
slice, uniform and midpoint power respectively. The first pair of field
lanes holds the complex probe for draw zero, or zero for a null. The
project uses the diffracted pair for the power second moment and the
mean without interference. There is no complex field for the whole source.

Each estimator uses 16,384 draws. Addressed key 3690, scope zero, event
equal to the draw index and dimensions 0–2 reproduce the slice draws.
Uniform area uses dimensions 3–4. Require agreement with 128 × 128 midpoint
quadrature within five sample standard errors plus 0.005 absolute for the
discretized blocker boundary. The negative control |V|² + |D|² must fall
outside that interval. Require GPU means within 0.004 absolute of their
matched CPU estimates before display conversion. There is no claim that
the folded map reduces variance. It spends a quarter of its seeds on nulls
and samples both the illuminated and shadowed sides equally.

The installed SDK run on Apple M5 Metal at `15b209492` produced these
dimensionless powers for the saved World with the partial blocker.

| Method | CPU | Metal |
| --- | ---: | ---: |
| Folded slice, 4,114 nulls retained | 0.25589874 | 0.25589901 |
| Uniform area | 0.25333119 | 0.25333136 |
| Midpoint quadrature | 0.25868566 | 0.25868613 |

Dropping the interference term raised CPU midpoint power to 0.40502495.
See the [GPU coverage ledger](gpu-coverage-ledger.md) for physical backend gaps.

### Bind a straight diffraction boundary

Use `OpticalBoundary` in `<ludus/graphics/renderer/optical_slice.hpp>`
for the single-edge experiment in [#4711](https://github.com/The-Ludus-Project/Ludus/issues/4711).
Choose **Block Only**, keep the detector footprint at one and provide the
World source ID and its current nonzero publication generation. Rebind
after an edit. Call `ValidateOpticalBoundary` before publishing the graph.
On failure, show `DescribeOpticalBoundary` and retain the previous measurement.
`MeasureBoundaryPower` revalidates the binding before freezing the CPU scene.

| Boundary model | Admitted geometry | Proposal support |
| --- | --- | --- |
| `AnalyticLine` | One rigid half-plane with its edge on the world Y axis. Mesh blockers are allowed. | The line has no endpoints. Every signed root in the rectangle is eligible. |
| `MeshSegment` | One static opaque triangle in the Z = 0 plane. Exactly two corners lie on the Y axis. Their order is increasing Y, independent of index order. The third determines the opaque side. | The entire stationary interval must lie strictly between those endpoints. The opaque part of the direct crossing must fit on the face. |

Both use the absorbing straight-edge coefficient of the
[#3689 detector](https://github.com/The-Ludus-Project/Ludus/issues/3689).
For source height s, receiver height t and transverse distances p and q
to the line, the stationary height is (q s + p t)/(p + q). Its extrema
over the source occur at the two limiting heights and the minimum and
maximum p. Check those four combinations and the projected face width
before sampling. A clipped domain fails the experiment. An endpoint hit
or an explicit `FiniteTip` request reports `UnsupportedTip`. This model
omits corner diffraction, additional edges of the triangle, shared
wedges and multiple scattering.

After admission, both adapters use the [#3690](https://github.com/The-Ludus-Project/Ludus/issues/3690)
two-root area map above. Replay a draw with `DrawOpticalSlice({key, index})`
and check its density with `EvaluateOpticalSliceDensity(draw.OffsetWorld)`
for a sample. The segment test never renormalizes the density or adds
nulls. The source tests repeat the comparison with keys 3690 and 4711.
For N independent draws the estimated standard error is
sqrt((second moment − mean²)/(N − 1)). Midpoints are deterministic.

A Field without a feature adapter fails at
`Bench / Optical / Connections → boundary → Field → enumerate edges`.
Set `BoundedField::IsBoundaryExcluded` explicitly to omit its diffraction.
The installed graph still selects TriangleBvh, Analytic and Field for
both nearest surface and any blocker. Test the direct ray and both edge
legs with those blockers. A failed march leaves the result unresolved.
The standard coherent detector keeps its previous Field restriction.

In the installed test, `GetSliceBoundary` reads the active screen or
constructs the ordered edge from the triangle. `MeasureSceneBoundaryPoint`
clips the stationary point again before accumulating the field. Move the
same Field into the beam and repeat both representations. Require matched
CPU probes and means within 1e-10, GPU complex distance at most 0.0015
and absolute errors at most 0.004 for power, second moment and
power without interference. These are raw linear values.

On Apple M5 Metal at `a9f7d6cc2`, midpoint power for the line and
segment agreed to 1e-10. Both changed from 0.48703441 to 0.25821763
when the Field entered the beam. Across the original mesh blocker
and all four line/segment and Field placements, the largest absolute
differences from the CPU were 1.25e-6 for the complex probe, 7.74e-5
for the mean, 9.96e-5 for the second moment and 6.20e-5 for the
no-interference control, rounded up.

### Audit measurement ownership

Use `<ludus/graphics/renderer/measurement.hpp>` to check a finite set of
raw estimates on the host before accepting a replacement. Call
`ComposeMeasurement` once per linear channel or separate detector output.
It returns a `MeasurementStatus` and updates the scalar output only on
`Ready`. Keep the accepted camera estimate and sampling routes until all
requested channels pass. This audit leaves the reference tracers unchanged.

1. Declare one `MeasurementDomain` for the output. Give the spatial
   footprint, exposure interval, response and coherence partition nonzero
   identities. Change an identity when the normalization, calibration,
   spectral weights or group membership changes. These are experiment
   contracts supplied by the caller. The audit cannot infer them from
   pixels or reconstruct missing phases.
2. Enumerate the required connections independently of the observed draws.
   Use one `MeasurementAssignment` per receiver, emitter, path event and
   scattering vertex. A continuation hit refers back to the vertex that
   launched it. Keep different lobes or supports in distinct events.
3. Supply `MeasurementContribution` rows with their actual domain, event,
   route, raw estimate and weight. Estimates include the proposal density
   correction. Include zero draws. For each pair evaluate both MIS weights
   on the **same connection**. They must be finite, in [0, 1] and sum to
   one within an absolute tolerance of 1e-12 at that vertex.
4. Publish the returned sum only after success. The bounded check accepts
   up to `MAX_MEASUREMENT_ROWS` connections and three routes per connection.
   Input views are borrowed for the call. It performs no tracing or allocation.

| Owner | Camera fraction | Required routes |
| --- | --- | --- |
| `Camera` | 1 | Next event and continuation, combined with their MIS weights |
| `Replacement` | 0 | One complete independent estimate of weight one, both camera routes removed |
| `Mixture` | Strictly between 0 and 1 | Both camera routes and one independent estimate. Apply the fraction to the complete camera estimate and its complement to the independent estimate. |

A missing route is a `Gap`. A duplicate event, duplicate route or surviving
camera route under a replacement is an `Overlap`. Correct the partition
before changing weights. For `OutsideSupport` check event identities and
vertex numbering. Match the integration domains or keep separate outputs
on `IncompatibleDomain`. The [knife-edge slice](#qualify-an-incoherent-source-at-a-knife-edge)
reports `RelativePower`. Passing it to a `LinearChannel` returns
`IncompatibleUnits` even when ownership is disjoint. A single
`BandPower` needs a sensor integration (`MissingConversion`).

For a calibrated replacement call `IntegrateSensorChannel` with a linear
target, an event, one `SensorBand` per wavelength and all `SensorField`
terms for that event. Both tables have the same row limit as the partition.
For each wavelength, sum complex amplitudes within each group, square the
magnitude, then add powers across independent groups. Multiply once by the
positive field-to-power scale and the response times quadrature weight.
The resulting independent contribution can enter the partition. A measured
relative power with unknown phase or calibration cannot supply these terms.

The renderer `[measurement]` cases use unit power scales and effective
weights 0.25 at 450 nm and 0.75 at 650 nm. Two independent fields +1 and
−1 in the first band always give power 2. The values below are exact
before any display conversion.

| Second band | Power at 650 nm | Linear channel |
| --- | ---: | ---: |
| Two matching unit amplitudes | 4 | 3.5 |
| Opposite phases in the same group | 0 | 0.5 |
| Opposite phases in independent groups | 2 | 2 |

The paired camera estimates at vertex zero are 2 and 4 with weights
0.25 and 0.75. At vertex one they are 8 and 4 with weights 0.75 and
0.25. Replacing only the first pair with the calibrated 3.5 preserves
the total 10.5. A separate mixture control gives 4.5 from one quarter of
the camera estimate 3 and three quarters of the independent estimate 5.
The installed `ludus_sdk_diffraction_optical_slice` test also checks that
the measured relative power remains available separately and rejection
leaves the calibrated camera value at 3.5. On Apple M5 Metal at `389b24ffa`,
the slice returned 0.25589874 on CPU and 0.25589901 on GPU. The largest
absolute difference across all three power estimates was below 5e-7
against the 0.004 limit. See the [backend ledger](gpu-coverage-ledger.md)
for the remaining physical adapter gaps.

### Evidence for the virtual detector

The CPU cases (`virtual_detector_tests.cpp`, `[virtual-detector]`) compare complex
fields and powers with references that share no code with the renderer:

- Sommerfeld's exact plane-wave solution, at four orientations of the edge, on both
  sides of the shadow boundary, with one-quarter power on it.
- Macdonald's exact point-source solution, within 0.012/(kL) of the field, where L
  is the UTD distance parameter.
- The Fresnel–Kirchhoff field of finite screens and of a slit. A screen's field
  approaches the unbounded half-plane's as the screen grows.
- The coherent sum of two Fresnel–Kirchhoff slits for a mask with two openings, and two
  half-planes for a mask with one (`planar_mask_tests.cpp`).
- The finite-edge operator that wave tracing uses, for a long mesh edge on the same
  line.

The GPU cases (`render_graph_virtual_detector_tests.cpp`) compare every cell of the
installed template with the CPU reference, and repeat the measurement from another
inspection camera, which must reproduce every record bit for bit. The
[shipped knife-edge, slit and double-slit Worlds](../architecture/scene-source-format.md#analytic-diffraction-controls)
repeat the comparison from saved files, in the Editor and in an installed SDK program.
The [coverage ledger](gpu-coverage-ledger.md) records the adapters.

The model follows Kouyoumjian and Pathak,
[A Uniform Geometrical Theory of Diffraction for an Edge in a Perfectly Conducting Surface](https://doi.org/10.1109/PROC.1974.9651)
(1974). [Analytic validation of the UTD operator](wave-optics-rendering.md#analytic-validation-of-the-utd-operator)
lists the sources of the exact solutions.
