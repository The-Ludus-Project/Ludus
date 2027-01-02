# Trace scene optical connections

The **Wave tracing — scene optical transport** template (`wave-tracing`) uses the
selected World's camera, geometry, lights, emissive meshes, textures and supported
materials. It samples truncated spectral surface paths, with coherent scalar
connections to every light at each path's wavelength
([spectral optical connections](#spectral-optical-connections)); directional lights and
the environment connect from a [virtual source plane](#distant-and-environment-emission). Glass reflection and refraction carry a connection on instead of ending
it ([relayed connections](#relayed-connections-through-glass)). `WT_BIDIRECTIONAL` `1` adds light subpaths
that connect to the camera subpaths ([bidirectional connections](#bidirectional-optical-connections)).
`WT_WAVE_SAMPLING` `1` draws next-event estimation's point on an emissive triangle from
the interference of the connection's coherent terms ([wave-aware light sampling](#wave-aware-light-sampling)).
`WT_POLARIZATION` `1` (the default) carries polarization along every path, with optional
polarizers at the camera and the lights ([polarimetric wave tracing](#polarimetric-wave-tracing)).
`WT_OPTICAL_CONNECTION` selects the connection
operator: `0` (the default) propagates a Gaussian mode through an angular-spectrum
lattice, `1` adds [UTD edge diffraction](#utd-edge-diffraction-connections) to the
straight ray, `2` adds
[Fraunhofer edge diffraction](#fraunhofer-edge-diffraction-connections), and `3`
adds UTD diffraction by [several edges in a row](#multiple-edge-diffraction) to `1`. Its CPU
oracle and GPU implementation estimate the same declared integral for each
operator; transport, shading and accumulation execute on the GPU when GPU compute
is selected.

The design adopts scene interaction regions and coherent field sums from Shlomi
Steinberg and Matt Pharr,
[Wave Tracing: Generalizing The Path Integral To Wave Optics](https://doi.org/10.1111/cgf.70322),
Computer Graphics Forum 45(2), e70322 (2026), Sections 3.1 and 4.2, the free-space
elliptical cone of Section 5.1 (Eq. 12), and its UTD-based and Fraunhofer edge-based
free-space diffraction from Section 5.2.2. Thank you to the
authors; to Shlomi Steinberg, Ravi Ramamoorthi, Benedikt Bitterli, Arshiya
Mollazainali, Eugene d'Eon and Matt Pharr,
[A Free-Space Diffraction BSDF](https://doi.org/10.1145/3658166), ACM Transactions on
Graphics 43(4), Article 113 (2024), for the edge-based formulation of Fraunhofer
diffraction; to Robert G.
Kouyoumjian and Prabhakar H. Pathak,
[A Uniform Geometrical Theory of Diffraction for an Edge in a Perfectly Conducting Surface](https://doi.org/10.1109/PROC.1974.9651),
Proceedings of the IEEE 62(11), 1448–1461 (1974), for the wedge coefficient and its
transition function; and to Umut Emre, Aryan Kanak and Shlomi Steinberg,
[High-Performance Elliptical Cone Tracing](https://doi.org/10.1111/cgf.70230),
Computer Graphics Forum 44(7), e70230 (2025), for the cone/triangle geometric
formulation. These implementations are original; no noncommercial reference
implementation code is incorporated.

```sh
ludus render-graph new graphs/Waves --template wave-tracing \
  --renderer-static --output offscreen --profiles metal
```

Choose `spirv` for Vulkan. The Renderer canvas template picker and **Add
configuration** menu create the same editable package; Graph settings are
available on the canvas and in Properties. Hardware ray tracing is not required.
The template uses the renderer's packed scene BVH, including geometry that a
beam's centre ray misses. It does not require a manually positioned screen or a
replacement light source.

- **Optical** renders surface emission and next-event lighting through the optical
  connection operator. `WT_SPECTRUM` `1` (the default) samples one wavelength per
  path over 380–780 nm and integrates the result against the camera's CIE 1931
  sensor, so diffraction separates colours. `WT_WAVELENGTH_NANOMETERS` (550 by
  default) is the optical wavelength of 550 nm light; each path scales it by its
  sampled wavelength. `WT_SPECTRUM` `0` evaluates `WT_WAVELENGTH_NANOMETERS` alone,
  and its scalar transmission multiplies the authored RGB light.
- **Geometric** traces matching surface paths and light proposals with ordinary
  binary visibility. At rough vertices both paths use next-event estimation for light
  endpoints (Optical also uses light vertices with `WT_BIDIRECTIONAL` `1`), and
  emitter/environment hits after a rough vertex are omitted to
  avoid inconsistent MIS weights when optical and geometric visibility differ.
  Emitter and environment hits after a glass event keep full weight, because no
  light sample reaches a delta direction. Optical weights the emitter by its relayed
  connection; Geometric weights it by one.
- **Transmission** shows the first receiver's sampled light-connection power,
  relative to the unobstructed Gaussian mode, at the path's wavelength, without
  tone mapping. It is zero
  without a contributing light sample. Diffraction can redistribute power above
  one locally. Linear capture data retains that range; RGBA8 presentation clips
  values above one.

## In-focus camera aperture diffraction

The Wave Tracing graph keeps its default **Optical**, **Geometric** and
**Transmission** outputs unchanged and adds an opt-in sensor stage
(`CameraApertureGpuSession`, declared in
`ludus/graphics/renderer/wave_camera_aperture.hpp`) for a single in-focus plane
under monochromatic, spatially incoherent illumination (design
[#3802](https://github.com/The-Ludus-Project/Ludus/issues/3802), implementation
[#3803](https://github.com/The-Ludus-Project/Ludus/issues/3803)). Scene-side
diffraction stays in the transport stage (`WT_OPTICAL_CONNECTION`).

- **Physical camera inputs.** Populate `CameraApertureSettings` from
  `CameraOptics` (via `MakeCameraApertureSettings` in the Editor), converting
  millimetres to metres without declaring separate lens parameters.
  `SensorWavelengthMetres` is always the physical sensor wavelength in metres
  (100 nm–10 µm), recorded separately from any scaled
  `SceneComparisonWavelengthMetres` used by scene edge diffraction.
- **Admitted profile.** `CameraApertureMode::Bypass` (default, zero aperture
  diameter) copies pre-exposure linear pixels through untouched. Active modes
  admit circular (`BladeCount == 0`) and inscribed regular hexagonal
  (`BladeCount == 6`, rotated by `BladeRotationRadians` from camera `+X` toward
  `+Y`) pupils only. Unsupported blade counts, nonpositive focal length or gate
  dimensions, out-of-range wavelengths, phase undersampling (pupil cell advance
  exceeding π/2 at the kernel corner), sensor subpixel spacing exceeding the
  optical intensity Nyquist limit (`λ * N / 2`), `PixelSubsamples > 1` with
  ensemble or equal-phase modes, and scratch-budget overruns return an
  explicit `CameraApertureProblem` with a concrete repair message while
  `CameraApertureGpuSession` retains its prior accepted output intact.
- **Radiometric measure and normalization.** Input pixels are pre-exposure,
  pre-`ToneMap` scene-linear RGB radiance (for example from
  `RenderGraphCapture::GetPixels()`). The PSF shader
  (`wave_camera_aperture_psf.lusl`) integrates complex pupil amplitudes by
  midpoint quadrature, squares the magnitude and divides by Parseval's exact
  uncropped energy `PupilArea * (wavelength * focalLength)^2` before cropping.
  Multiplying by the physical pixel area `PixelPitchX * PixelPitchY`
  (`GateWidth / Width` by `GateHeight / Height`) produces dimensionless kernel
  tap weights. Resizing changes pixel pitch against a fixed optical pattern;
  changing the f-number changes the pattern itself.
- **Linear convolution and edge loss.** `wave_camera_aperture_convolve.lusl`
  applies zero-padded linear 2D convolution into a separate output buffer
  without circular wraparound and records per-pixel energy falling outside the
  frame (`FrameEdgeLossEnergy`, `FrameEdgeLossFraction`) alongside kernel
  truncation loss (`KernelTruncatedEnergy`). Apply linear exposure and
  `ToneMap` exactly once afterwards.
- **Ensemble and negative control.** `wave_camera_aperture_ensemble.lusl`
  propagates the identical frozen linear input through the complex amplitude PSF
  using Philox4x32-10 (`SampleRandomFloat01`, matching the CPU oracle in
  `EvaluateCameraApertureEnsembleCpu`). `RandomizedPhaseEnsemble` averages
  squared magnitudes across independent random phases; `EqualPhaseControl`
  assigns zero phase to verify that coherent addition fails incoherent
  additivity.
- **History reset and caching.** `ShouldResetCameraApertureHistory` compares
  `CameraApertureHistoryKey` (settings, width and height). Any pupil edit,
  rotation, wavelength, sampling change or resize invalidates and rebuilds the
  GPU PSF cache; repeated runs with unchanged parameters reuse it.
- **Shader recipes and SDK.** Compile `wave_camera_aperture_psf`,
  `wave_camera_aperture_convolve` and `wave_camera_aperture_ensemble` through
  `ludus_compile_renderer_shaders`. No CPU fallback is ever selected on GPU
  failure.

![In-focus camera aperture diffraction on Apple M5 Metal](../assets/renderer/camera-aperture-diffraction.png)

*Apple M5 Metal output (`64×64`, `f = 50 mm`, `120 µm` gate, `550 nm` sensor
wavelength, `log10` stretch over 4 decades): circular Airy responses at `f/8`
and `f/16`, regular hexagonal spikes at `0°` and rotated `30°`, two unequal
point sources under incoherent intensity mean, equal-phase negative control
showing interference fringes, 256-realization Philox4x32-10 randomized-phase
ensemble (`seed = 3803`), and the square-root magnitude of
`|equal phase − mean|` (`max 2.8041e-2` versus `8.1841e-4` for the ensemble).*

`WT_PATH_VERTICES` defaults to three surface scattering vertices, with a maximum
of eight. Every vertex uses the current material's scattering model, including
normal maps, diffuse, rough conductor, coated diffuse and glass inputs. Finite point,
spot and mesh-light connections use the optical operator over the light-to-receiver
length. Directional lights and the environment use the same operators from a
[distant-source plane](#distant-and-environment-emission) beyond the scene, so an
outdoor scene lit by the sun or the sky also diffracts. Directional lights and the
environment source no [light subpaths](#bidirectional-optical-connections).

## Switch between RGB and wave rendering

In the World viewport, the **Render mode** menu offers **RGB** and **Wave** when
the active graph declares both modes. The selection renders the current World
with that graph's corresponding configuration. Graphs without this declaration
use their ordinary configuration menu.

The **Ray tracing with wave optics** template (`wave-ray-tracing` in the CLI)
provides both modes for the same camera, lights and materials:

- **RGB** uses straight-ray visibility and authored RGB light and material values.
- **Wave** evaluates each optical connection at `WT_WAVELENGTH_NANOMETERS`. The
  selected operator adds the fields for the connection before computing its
  power, which scales the authored RGB shading.

RGB and Wave are two modes of one graph, not two renderers. Both configurations
normally run the same passes and the same geometric ray traversal; they differ
only in what each ray carries: RGB radiance, or a wavelength and a complex
amplitude whose fields add before squaring. A common setup calls the same
Subgraph configuration from both and sets a different value for its transport
option in each node's `overrides` (see
[Expose finite choices on reusable nodes](render-graph-authoring.md#expose-finite-choices-on-reusable-nodes)).

To add the same control to an existing graph, choose its render modes in the
Renderer workspace. The graph needs at least two configurations in its root
graph file. If it has one, use **Configurations > Duplicate Configuration...**
to copy it, then change the copy's transport option.

- **Canvas:** open one of the root graph's configurations, right-click the canvas
  background or the configuration in the graph tree, and choose **Configurations
  > Use as RGB Mode** or **Use as Wave Mode**. If the other mode has no
  configuration yet, the **Render Modes** dialog opens with your choice made; pick
  the other configuration there. **Configurations > Render Modes...** chooses both
  at once, and **Clear Render Modes** removes them.
- **Properties:** with no node selected, the **Render modes** section offers an
  **RGB** and a **Wave** choice. The same controls appear in the canvas dialog.

Each change is one undoable edit, and **Save** publishes it. The World viewport's
**Render mode** menu updates as soon as both modes are set. Choosing **None**
for either mode clears both, because the declaration needs a pair. Choosing the
configuration the other mode already uses swaps the two. A half-chosen pair stays
in the controls, with a hint, until you pick the other configuration. When the
draft rejects a choice, for example because the configuration was deleted, the
dialog or Properties section shows the reason and the configurations you can
choose.

Configuration edits keep the declaration valid:

- **Delete Configuration** on a mapped configuration clears both modes in the
  same undoable edit, and the status line says so. Undo restores both.
- **Rename Configuration** on a mapped configuration updates the declaration in
  the same undoable edit, so the mode keeps its configuration under the new name.
- **Duplicate Configuration** leaves the modes on the original configurations;
  the copy is not mapped.
- **Duplicate Graph** keeps the declaration in the copy, where it names the
  copied configurations. It takes effect only if that copy becomes a root graph.

Render modes belong to the root graph. The actions are disabled, with the reason
in their tooltip, while a library graph file is open.

The Editor stores the choice as a `light_transport` object in the root
`.lurender.json`. Both names are required, must differ and must be configurations
of the same file; the CLI validator rejects anything else. The names below are
examples.

```json
"light_transport": {
  "rgb": "DirectLighting",
  "wave": "CoherentLighting"
}
```

Each configuration selects its transport. If you import a Wave Tracing
subgraph, its **Light transport** option offers `ShadeGeometricRgb` and
`ShadeSingleWavelengthWave` for those configurations. `ShadeWave` follows
`WT_SPECTRUM`. The editor prefixes imported program names to fit the destination
package.

## Write wave shading in a custom graph

Your own compute or ray-tracing graph can render RGB and Wave modes from one graph:
the same passes, the same ray generation and the same geometric traversal. Rays stay
rays in both modes, including primary hits, shadow and visibility rays and edge
sampling. The mode changes only what each path carries and how contributions combine:

- **RGB.** A path carries linear RGB radiance or throughput, and contributions add as
  powers.
- **Wave.** A path carries a wavelength, and each light connection carries a complex
  field whose phase advances with path length (`k = 2*pi/lambda`). Emission and
  material factors are evaluated at the wavelength. The connection's direct
  (geometric-optics) field and its edge-diffracted fields add as complex values
  before squaring, so they interfere and the shadow boundary is counted once. The
  power is then resolved to RGB.

Scene shaders reach these helpers through `scene_shader.slang`, which generated
wrappers include. LUSL programs include `scene_shader.luslh`. They are defined in
`wave_field.slang`, `wave_utd_edge.slang`, `scene_edge_hit.slang`,
`scene_edge_visibility.slang`, `wave_sampling.slang`,
`wave_polarization.slang` and `spectral_sensor.slang`, which the Editor's Shader API
panel lists.
[Wave-aware light sampling](#wave-aware-light-sampling) lists the light-point proposal's
helpers.

| Operation | Meaning |
| --- | --- |
| `MultiplyWaveField`, `DivideWaveField`, `MakeWavePhase` | Complex arithmetic on `float2` (real, imaginary) fields. Add and scale fields with `float2` arithmetic, and take a field's power with `dot(field, field)`. `MakeWavePhase(phase)` is `exp(i*phase)` |
| `ScaleWaveWavelengthWorld(designWavelengthWorld, nanometres)` | Optical wavelength in metres of light of the given vacuum wavelength, when `designWavelengthWorld` belongs to 550 nm light |
| `TryMakeUtdEdge(begin, end, firstOpposite, secondOpposite, faceCount, out edge)` | A `UtdEdge` from a mesh edge and the third corner of each triangle that has it: one face for a boundary edge (a half-plane), two for a shared edge (a wedge). Returns false for a zero-length edge, a degenerate triangle or another face count |
| `EvaluateUtdEdgeField(edge, source, receiver, wavelengthWorld)` | One edge's diffracted field for a point source, relative to the unobstructed field, and its diffraction point |
| `BeginWaveConnectionField(source, receiver, wavelengthWorld, isVisible)` / `BeginDistantWaveConnectionField(propagation, receiver, wavelengthWorld, isVisible)` | A connection holding its direct field: `(1, 0)` when the straight connection is visible, otherwise zero. The distant form takes a directional light's unit propagation direction |
| `AddUtdEdgeToWaveConnectionField(inout connection, edge)` | Add one edge's diffracted field. Returns whether the edge diffracts this connection |
| `MakeEdgeHit(scene, triangleIndex, beginCorner, endCorner, point, out edgeHit)`, `IsEdgeHitCurrent(scene, edgeHit)` | [Check a diffraction point](#check-a-diffraction-point-on-a-mesh-edge) against the mesh edge it lies on and name the triangles that meet there, without a ray query |
| `TestVisibility(scene, inout queries, edgeHit, light)`, `TestVisibilityToEdge(scene, inout queries, receiver, edgeHit)` | [Test the two legs](#test-visibility-at-a-diffraction-point) of a diffraction path, from the edge to a light sample and from a surface hit to the edge |
| `GetWaveConnectionPower(connection)` | The squared magnitude of the field: the factor that multiplies the connection's unshadowed contribution |
| `EvaluateWaveFreeSpaceField(source, receiver, wavelengthWorld)` | `exp(-i*k*r)/r`, the unobstructed field of a unit point source: the reference that every relative field above is divided by |
| `EvaluateWaveFreeSpaceFieldDoubleFloat(source, receiver, wavelengthWorld)` | `DoubleFloat` counterpart of `EvaluateWaveFreeSpaceField` for compute and ray passes: computes distance and fractional cycles in ~48-bit precision from `float32` positions so propagation phase stays accurate over thousands of wavelengths on Metal and WebGPU |
| `SampleWavelengthNanometers`, `EvaluateUpliftedSpectrum`, `ConvertSpectralRadiance`, `EvaluateSensorSensitivity` | The [spectral camera](#spectral-optical-connections): a uniform wavelength draw, the spectral value of an authored RGB colour and the RGB estimate of a spectral radiance |
| `MakeWaveSensorPolarization(propagation, analyzerAxis, hasAnalyzer)` | A camera path's [polarization state](#polarimetric-wave-tracing): the measurement's Stokes covector for light travelling along `propagation`, through an ideal analyzer when `hasAnalyzer` |
| `ScatterWavePolarization(inout state, incident, normal, mueller, polarizingWeight)` | Scatter the state back through an event: rotate into its s/p frame, apply the normalized Mueller matrix with weight `polarizingWeight` and depolarize the rest |
| `EvaluateWavePhase`, `MakeWavePhaseMueller`, `ScatterWavePhasePolarization` | The same for a volume event's declared [phase model](#phase-matrices-of-volume-events): its phase function, its normalized matrix in the scattering-plane frames, and the scatter itself |
| `MakeWaveConductorMueller(cosine, eta)`, `MakeWaveDielectricMueller(cosine, eta, isThin, isViewerInside, isReflected)` | Normalized Mueller matrices of Fresnel reflection by a complex index, and of solid and thin glass events |
| `ScatterStandardBsdfSpectralPolarization`, `ScatterDielectricPolarization`, `ScatterSmoothConductorPolarization` | The same for a `MaterialSample`'s rough event, glass event or [smooth conductor](#smooth-conductors) mirror, each at the path's wavelength in nanometres (zero for RGB transport). `ScatterStandardBsdfPolarization` is the rough event without a wavelength, kept for templates copied before [spectral conductor indices](#spectral-conductor-indices) |
| `ComputeConductorSpectrumIndex(spectrum, wavelength)`, `SelectConductorSpectrumIndex(spectrum, wavelength, eta, k)` | A [measured conductor](#spectral-conductor-indices)'s complex index at a wavelength, and the index a rough conductor uses: the measured one at a positive wavelength, otherwise the channel means of `eta` and `k` |
| `MeasureWaveUnpolarized(state)`, `MeasureWaveLinearPolarizer(state, axis)` | The measured fraction of natural light, or of light that left an ideal linear polarizer along `axis` |
| `MakeWaveEllipticalSensorPolarization(propagation, analyzerAxis, ellipticity)`, `MeasureWaveEllipticalPolarizer(state, axis, ellipticity)` | The same through an ideal [elliptical or circular](#circular-and-elliptical-polarization) analyzer (a quarter-wave retarder and a linear polarizer), and from an ideal elliptical polarizer; ellipticity is the angle `chi` in radians, positive right-handed, `+-pi/4` circular |
| `MakeWaveEllipticalStokes(ellipticity)`, `ApplyWaveQuarterWaveRetarder(stokes)`, `ApplyWaveQuarterWaveRetarderToCovector(covector)` | The unit elliptical Stokes vector `(1, cos 2chi, 0, sin 2chi)`, and an ideal quarter-wave retarder with its fast axis along `x` applied to a Stokes vector or, transposed, to a measurement covector |
| `ComputeWaveFresnelCoefficients`, `ApplyWaveFresnelMueller`, `RotateWaveStokes`, `ApplyWaveLinearPolarizer`, `ConvertWaveReflectanceToIndex` | Complex Fresnel coefficients `(f_ss, f_pp)`, Eq. (29)'s Mueller matrix, a Stokes frame rotation, an ideal polarizer's intensity and Gulbrandsen's index of a reflectance, shared with the `steinberg-physical-optics` template |

### Fields, phases and wavelengths

Every field is relative to the unobstructed free-space field of the connection's
source at the receiver: `exp(-i*k*r)/r` for a point source at distance `r`, or the
plane wave's value for a distant source. In that normalization the direct field is
one or zero, and `EvaluateUtdEdgeField` returns the diffracted field `u_e(R)` of
[UTD edge diffraction](#utd-edge-diffraction-connections). Its phase is the delay of
the longer path `s' + s - r` through the diffraction point, with the `exp(-i*k*r)`
convention: a path `d` metres longer carries `MakeWavePhase(-2*pi*d/lambda)` relative
to the direct path. The connection's power relative to the unshadowed light is
therefore

```text
P = |V + sum over edges e of u_e(R)|^2
```

where `V` is the binary visibility of the straight connection. Multiply the
connection's ordinary unshadowed contribution by `P`: for example, the light sample's
incident coefficient times the BSDF and the receiver cosine, divided by the sample's
probabilities.

Written out for a point source `y`, a diffraction point `Q` and a receiver `x`, with
`s' = |Q - y|`, `s = |x - Q|` and `r = |x - y|`, the relative edge field is

```text
u_e(x) = E_d(x) / E_free(x),    E_free(x) = exp(-i*k*r) / r
       = (r / s') * D * A(s', s) * exp(-i*k*(s' + s - r))
A(s', s) = sqrt(s' / (s * (s' + s)))
```

`D` is the wedge coefficient (its incident terms) with distance parameter
`L = s*s'*sin^2(beta0)/(s + s')`. The coefficient's `1/sin(beta0)` cancels against
`sqrt(L)`, so the product reduces to `r/(s' + s)` times the coefficient's bracket:
the spreading factor of the formula in [UTD edge diffraction](#utd-edge-diffraction-connections). A light-tracing
(splat) estimator can store this relative value directly. It samples `Q` and a
diffracted direction on Keller's cone, traces to a landing point `x`, and adds
`EvaluateUtdEdgeField(edge, y, x, lambda).Field`, divided by its sampling densities,
to the texel of `x`. The landing point satisfies Keller's law for `Q` by
construction, so the helper's diffraction point equals the sampled one. A shade pass
then multiplies the unshadowed contribution by `|V + T|^2`, where `T` is the texel's
sum.

Relative fields from different source points have different references, so how they
combine is the caller's choice of source coherence:

- **Incoherent source.** Fields add only within one source point. Different source
  points, such as an area light's samples, add powers. The wave-tracing template and
  its CPU oracle assume this: they square each light sample's connection before
  adding.
- **Coherent source.** Fields add across source points. Convert each relative field
  to an absolute one with `MultiplyWaveField(relative, EvaluateWaveFreeSpaceField(y, x,
  lambda))`, multiply by the source's amplitude and phase at `y`, `exp(i*Phi0(y))`,
  and add. The power of the absolute sum is then an irradiance, not a factor on the
  unshadowed light. The wave-tracing template renders no coherent extended sources.

Wavelengths are lengths in the scene's world units (metres). The phases are exact
in binary32 only while the wavelength is a reasonable fraction of the geometry: a
physical 550 nm wavelength across a metre-scale scene loses the phase. Choose a
design wavelength in world units, as `WT_WAVELENGTH_NANOMETERS` does (5 mm in the
UTD checks below). The scalar wave equation is unchanged when every length and the
wavelength scale together, so a 5 mm design wavelength renders the diffraction of
the scene shrunk by `550 nm / 5 mm`.

### Build edges from your mesh data

`UtdEdge` stores the edge segment and, for each face, the unit direction that lies
in the face and points away from the edge. Pass `TryMakeUtdEdge` the edge's two
corners and the third corner of each triangle that has the edge. The faces need no
winding or outward normal: the operator treats the angular sector between them that
holds the source as the exterior. Two coplanar faces form a flat edge, which never
diffracts. The engine's own connection operators treat triangles as sharing an edge
when their corner positions are bit-for-bit equal.

`AddUtdEdgeToWaveConnectionField` evaluates an unoccluded edge. It does not trace
the diffracted path from the source through the diffraction point to the receiver.
When other geometry may block it, [test both legs](#test-visibility-at-a-diffraction-point)
and add the field only when they are clear.

### Check a diffraction point on a mesh edge

`UtdEdge` and `UtdEdgeField` carry geometry only: they do not say which triangles
own the edge. `MakeEdgeHit` attaches those identities to a diffraction point, so
later visibility tests can treat the edge's own faces as the point's surface
instead of as blockers. Pass the packed `GetTriangle` index you built the edge from,
the two local corners (0 to 2) of its endpoints and the unshifted `PointWorld` of a
diffracting `EvaluateUtdEdgeField` result:

```slang
EdgeHit edgeHit;
WaveQuery status = MakeEdgeHit(scene, triangleIndex, beginCorner, endCorner, field.PointWorld, edgeHit);
if (status == WaveQuery::Ready)
{
    // edgeHit.TriangleIndices: one face (knife edge) or two (wedge), ascending.
}
```

The function walks the scene's geometry hierarchy, so it finds faces anywhere in
the scene, not only near the current interaction. A face belongs to the edge when
both of its corners equal the edge's corners bit for bit, in either order, and it
belongs to the seed triangle's graph instance. A coincident face of another
instance stays an ordinary occluder. The function never welds nearby positions and
never moves the point.

| Result | When |
| --- | --- |
| `Ready` | One opaque face (knife edge) or two faces at a real angle (wedge). `PositionWorld` is your point, unchanged; `PositionErrorWorld` bounds its binary32 reconstruction error per component, in metres |
| `Invalid` | Bad input or scene data: a triangle or corner out of range, equal corners, a non-finite or degenerate triangle, or a point off the edge line or past an end by more than its error bound |
| `Unsupported` | Outside this profile: a point whose error interval reaches a vertex (corner diffraction), three or more faces, a duplicate or coplanar pair, a zero-angle fin, an alpha-masked face, or a query view with representations other than triangles |
| `Capacity` | The hierarchy walk needed more than `LUDUS_REFERENCE_STACK_SIZE` stack entries |

Every outcome other than `Ready` clears `edgeHit`. Construction spends no surface or
visibility query; its cost is one bounded hierarchy walk, at most one visit per
node. An `EdgeHit` belongs to one scene generation. Before using one that another
pass stored, call `IsEdgeHitCurrent`: it rejects another generation and faces that
no longer have the stored instance and corners. It reads only the named triangles,
so it cannot notice a new face joining the edge.

Admitting the edge as a silhouette of the source's exterior sector stays with the
UTD solver. The CPU twin (`scene_edge_hit.h`) and the `edge_hit` fixture's GPU
records agree on every classification, face, instance, generation and hierarchy
cost; the [GPU coverage ledger](gpu-coverage-ledger.md) lists the backends where
that parity has run. The fixture's `Records` configuration passes the records
through an ordered structured Buffer, the form WebGPU and Direct3D 12 can cook.

### Test visibility at a diffraction point

A diffraction path has two legs: from the light to the edge point and from the edge
point to the receiver. Trace each one with the checked `EdgeHit`:

```slang
bool isPathClear =
    TestVisibility(scene, queries, edgeHit, light) == SceneQuery::Miss &&
    TestVisibilityToEdge(scene, queries, hit, edgeHit) == SceneQuery::Miss;
if (queries.HasFailed == false && isPathClear == true)
    AddUtdEdgeToWaveConnectionField(connection, edge);
```

In LUSL, name the arguments: `TestVisibility(scene = scene, queries <=> queries,
receiver = edgeHit, light = light)` and `TestVisibilityToEdge(scene = scene, queries
<=> queries, receiver = hit, edge = edgeHit)`.

- `light` is the same `IncidentLightSample` or `LightSample` you use for the direct
  path. For a point light or a mesh sample only its endpoint is read, so a sample
  drawn at the receiver can be reused here. An infinite light uses its direction.
- `receiver` in `TestVisibilityToEdge` is a `SurfaceHit`; the ray starts at
  `SpawnSurfaceRay`'s offset. It needs no light sample or PDF.
- `Miss` means clear, `Surface` means blocked. Each traced leg spends one visibility
  query, so allow two per edge in `scene_interface.visibility_queries`.
- The edge point never moves. Keep using the geometric source, edge point and receiver
  for the field's phase and distances.

The edge's own faces cannot block a leg that only touches them at the edge. The query
proves that from error bounds before it skips them, and every other triangle still
blocks, including alpha-masked surfaces, other instances and a sheet close to a face.
When it cannot decide, it returns `Failure` and the pixel names the reason:

| Reason | Cause | Repair |
| --- | --- | --- |
| Invalid ray | The leg runs along the edge, into the plane of one of its faces, or so close to that plane that contact extends to a vertex or to the other endpoint; the endpoints coincide; or another surface touches the edge point, such as a coincident instance or a T-junction | Skip this edge for that light or receiver. Weld meshes that share the edge, or separate surfaces that only touch it |
| Hit record | The `EdgeHit` is from another scene generation, was edited or no longer names every face of the edge | Call `MakeEdgeHit` again in the current scene and pass its `Ready` result unchanged |
| Invalid argument | The `EdgeHit` or `SurfaceHit` is not valid, or a light's triangle is out of range | Check for `WaveQuery::Ready` and `SceneQuery::Surface` first |
| Traversal | The hierarchy walk filled its stack | Reduce the scene's hierarchy depth, for example by splitting very large meshes |

A failed leg is not a shadow: discard the sample instead of treating it as blocked.
The bounds grow with distance from the world origin, because `float32` positions are
coarser there. Corner diffraction, analytic shapes and paths over several edges are
not supported.

The `edge_visibility` fixture runs 61 cases at four scales and positions through the
compute BVH, triangle loop and native traversals. Its records match an independent
CPU scan of every triangle; the [GPU coverage ledger](gpu-coverage-ledger.md) lists
the backends. The `Records` and `RecordsLoop` configurations use an ordered
structured Buffer for WebGPU and Direct3D 12, and a
[browser probe](tools/web-browser-tests.md#edge-record-parity-on-webgpu) runs them on
WebGPU. The [scene shader contract](../architecture/shared-scene-shader-contract.md#edge-visibility-for-diffraction)
has the full rules.

### Regress the single-slit visibility fix and both UTD legs

The `single_slit_visibility` fixture (`tests/sdk_consumer/rg2/single_slit_visibility`)
exercises the `LUSL0561` quick fix and both diffraction legs together on
`tests/scenes/diffraction/single-slit.luscene.json` (shipped point light at `(0, 0, 0.5)`,
5 cm slit opening, 5 mm design wavelength, white wall at `z = -1`, and shipped camera):

1. **Quick fix from the real language server.** At build time,
   `scripts/python/apply_visibility_fix.py` opens `raw_named.lusl` in `luslc lsp`,
   requires exactly one `LUSL0561` warning on `hit.PositionWorld`, requests the
   `Use surface hit as visibility receiver` quick fix with `needsConfirmation: true`,
   applies the returned UTF-16 LSP `documentChanges` edits, confirms zero diagnostics
   and zero quick fixes remain, asserts byte equality with `handwritten_named.lusl`,
   and emits `fixed_named.lusl`.
2. **Visibility mask comparison.** The graph runs `raw_named.lusl`, `fixed_named.lusl`
   and `handwritten_named.lusl` against the same `LoadVisibilitySurface` wall hit. Away
   from the geometric shadow boundary (`|x| = 0.075 m ± 0.015 m`), the fixed and
   handwritten calls must match the geometric direct mask (`Miss` inside, `Surface`
   outside). Raw self-hits inside the lit strip are recorded without assuming every
   backend reproduces shadow acne.
3. **Independent legs, occlusion, offset invariance and failures.** For the same wall
   hit and fixed point source `S`, the graph traces direct `S–R`, left and right
   incident legs `S–Q`, and left and right sensor legs `Q–R` via `TestVisibility` and
   `TestVisibilityToEdge`. Separate blocker scenes occlude each of the five legs alone
   and verify only admitted fields survive. Fixed-geometry runs vary `SpawnSurfaceRay`
   offsets (`0`, `1e-5`, `1e-4`, `1e-3 m`) and verify relative phase, complex field and
   power stay invariant within `1e-5 rad`. Exhausted-budget, stale-generation, cleared
   `EdgeHit` and pre-failed contexts verify `SceneQuery::Failure` with explicit reason
   and zero extra query charge, never substituting shadow.
4. **Declared CPU/GPU tolerances.** Complex field components match the binary64 CPU
   oracle within `5e-4`, linear power within `1e-3`, and geometric-shadow diffraction
   remains at least `1e-3`.

Headless recipe from a configured source build:

```bash
python3 scripts/python/test_apply_visibility_fix.py -v
./out/build/macos-clang-development/modules/graphics/renderer/ludus_renderer_tests "[single-slit]"
./out/build/macos-clang-development/modules/graphics/renderer/ludus_render_graph_ray_tests "[single-slit]"
```

From a clean installed SDK, `tests/sdk_consumer/renderer` runs
`scripts/python/apply_visibility_fix.py` with `<sdk>/bin/luslc` and
`<sdk>/lib/cmake/Ludus/shaders`, verifies byte equality with `handwritten_named.lusl`,
and cooks `rg2_single_slit_visibility` through `ludus_compile_render_graph`.

In the Editor, import `tests/scenes/diffraction/single-slit.luscene.json`, open a
visibility-buffer graph shader calling `TestVisibility` with `originWorld = hit.PositionWorld`,
inspect the `LUSL0561` warning in the editor and Error List, trigger the
**Use surface hit as visibility receiver** quick fix (Cancel is the default button in the
preview dialog), accept to apply it as one undoable edit, and confirm the warning clears.
The `[visibility-origin]` and `[visibility-fix]` cases in `ludus_editor_tests` cover this
journey, and the `[aperture]` cases preserve the imported slit.

### Toggle RGB and Wave with a Graph setting

Write one shader source whose sampling and visibility code both modes share. Keep
the carried quantity behind a small set of functions: how a path starts, how an
authored RGB factor becomes the carried value, how a light connection combines, and
how the result becomes RGB. A Graph setting then chooses the mode, so the graph keeps
one configuration, one pipeline node and one entry function.

Declare the settings in the package's build manifest (`main.lushader.json`):

```json
"settings": [
  {
    "id": "UTD_LIGHT_TRANSPORT",
    "label": "Light transport: 0 RGB, 1 Wave",
    "type": "UInt32",
    "value": 0,
    "minimum": 0,
    "maximum": 1
  },
  {
    "id": "UTD_WAVELENGTH_NANOMETERS",
    "label": "Wave wavelength (nm)",
    "type": "Float32",
    "value": 550,
    "minimum": 380,
    "maximum": 780
  },
  {
    "id": "UTD_DESIGN_WAVELENGTH_WORLD",
    "label": "Optical wavelength of 550 nm light (m)",
    "type": "Float32",
    "value": 0.005,
    "minimum": 0.000001,
    "maximum": 1
  }
]
```

The build declares each setting as a constant at the top of every program in the
package, including the ray kernel that runs your ray-generation callback, so the
shader below reads `UTD_LIGHT_TRANSPORT` directly. The other graphs that share the
manifest see the same settings; only shaders that read them change.

```slang
// UTD_LIGHT_TRANSPORT, UTD_WAVELENGTH_NANOMETERS and UTD_DESIGN_WAVELENGTH_WORLD are
// Graph settings; the build declares them as constants before this source.
static const uint UTD_LIGHT_TRANSPORT_RGB = 0;
static const uint UTD_LIGHT_TRANSPORT_WAVE = 1;

/// What one camera path carries. Both modes trace the same rays; only these values and the
/// functions below differ.
struct UtdCarrier
{
    bool IsWave;
    float WavelengthNanometers;
    float WavelengthWorld;
};
UtdCarrier BeginUtdCarrier(bool isWave)
{
    UtdCarrier carrier = (UtdCarrier)0;
    carrier.IsWave = isWave;
    // A fixed wavelength; or draw one per path with SampleWavelengthNanometers.
    carrier.WavelengthNanometers = UTD_WAVELENGTH_NANOMETERS;
    carrier.WavelengthWorld = ScaleWaveWavelengthWorld(UTD_DESIGN_WAVELENGTH_WORLD, carrier.WavelengthNanometers);
    return carrier;
}
/// An authored RGB factor (emission, albedo, BSDF value) as the carried quantity: RGB as is,
/// or its spectral value at the path's wavelength in every channel.
float3 CarryUtdFactor(UtdCarrier carrier, float3 linearRgb)
{
    return carrier.IsWave == true ? float3(EvaluateUpliftedSpectrum(linearRgb, carrier.WavelengthNanometers))
                                  : linearRgb;
}
/// One light connection's power relative to its unshadowed power. RGB adds the direct
/// visibility and each edge's diffracted power; Wave adds the direct field and each edge's
/// field, then squares once.
float CombineUtdConnection(UtdCarrier carrier, float3 lightWorld, float3 receiverWorld, bool isVisible)
{
    WaveConnectionField connection =
        BeginWaveConnectionField(lightWorld, receiverWorld, carrier.WavelengthWorld, isVisible);
    float power = isVisible == true ? 1 : 0;
    for (uint index = 0; index < GetMeshEdgeCount(); ++index)
    {
        MeshEdge mesh = LoadMeshEdge(index); // Your graph's edge buffer.
        UtdEdge edge;
        if (TryMakeUtdEdge(mesh.BeginWorld,
                           mesh.EndWorld,
                           mesh.FirstOppositeWorld,
                           mesh.SecondOppositeWorld,
                           mesh.FaceCount,
                           edge) == false)
            continue;
        if (carrier.IsWave == true)
        {
            AddUtdEdgeToWaveConnectionField(connection, edge);
        }
        else
        {
            UtdEdgeField diffracted = EvaluateUtdEdgeField(edge, lightWorld, receiverWorld, carrier.WavelengthWorld);
            power += dot(diffracted.Field, diffracted.Field);
        }
    }
    return carrier.IsWave == true ? GetWaveConnectionPower(connection) : power;
}
/// The carried value as linear RGB.
float3 ResolveUtdCarrier(UtdCarrier carrier, float3 value)
{
    return carrier.IsWave == true ? ConvertSpectralRadiance(value.x, carrier.WavelengthNanometers) : value;
}
float3 ShadeUtd(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, bool isWave)
{
    UtdCarrier carrier = BeginUtdCarrier(isWave);
    // Shared by both modes: trace the camera ray, sample a light and test the straight
    // connection. lightWorld is Incident.PositionWorld of the light sample.
    ...
    float3 unshadowed =
        CarryUtdFactor(carrier, lightRgb) * CarryUtdFactor(carrier, bsdfRgb) * cosine / probability;
    return ResolveUtdCarrier(carrier,
                             unshadowed * CombineUtdConnection(carrier, lightWorld, hit.PositionWorld, isVisible));
}
float3 GenerateUtd(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
{
    return ShadeUtd(scene, launch, queries, UTD_LIGHT_TRANSPORT == UTD_LIGHT_TRANSPORT_WAVE);
}
```

`UTD_LIGHT_TRANSPORT` is a compile-time constant, so the compiler removes the other
mode's branches. The RGB branch above keeps an incoherent diffraction term. It counts
the shadow boundary twice: the binary visibility drops there, and the edge's power
adds a quarter of the unshadowed power on both sides. Return `power` without the edge
loop for plain geometric shadows.
`GetMeshEdgeCount`, `LoadMeshEdge` and `MeshEdge` stand for your graph's own edge
records. For a directional light, begin with `BeginDistantWaveConnectionField` and
the light's propagation direction (the negated direction towards the light).

To switch modes, change **Light transport** in **Graph settings** (Properties, or
right-click the canvas and choose **Edit Graph Settings...**), save, and rebuild, or
let Live Preview rebuild the saved graph. Settings are
[compile-time](render-graph-authoring.md#use-the-built-in-restir-di-template): each change rebuilds the
shaders and starts a new runtime generation, so accumulated samples restart.

Two other ways to select the mode trade the rebuild for a second configuration:

- **An option on the program.** Write `GenerateUtdRgb` and `GenerateUtdWave` entry
  functions, and declare an Enum option that targets the ray-generation program,
  for example `"target": "shaders.raygen.program"` with values
  `["UtdRaygenRgb", "UtdRaygenWave"]`. Options are build-time choices of a
  configuration or a Subgraph use ([Expose finite choices on reusable nodes](render-graph-authoring.md#expose-finite-choices-on-reusable-nodes)),
  so each mode is a configuration with its own `overrides`. They work on
  `RayTracingPipeline` ray-generation stages and on `ComputePipeline` programs.
- **The viewport's Render mode menu.** Map those two configurations with
  `light_transport` ([Switch between RGB and wave rendering](#switch-between-rgb-and-wave-rendering)).
  The package cooks both, so the menu switches without a rebuild. The
  wave-ray-tracing template composes its `transport.lurender.json` this way.

### Resolve the wavelength to RGB

In Wave mode the path carries a spectral value at its wavelength.
`ConvertSpectralRadiance(value, lambda)` returns the camera sensor's linear RGB
response to it, scaled by the 400 nm range:

- **A sampled wavelength.** Draw `lambda = SampleWavelengthNanometers(u, 0)` from one
  of your random dimensions, and use
  `ScaleWaveWavelengthWorld(UTD_DESIGN_WAVELENGTH_WORLD, lambda)` as the connection's
  wavelength. The conversion is then an unbiased one-sample estimate. Its average over
  samples is the [spectral integral](#spectral-optical-connections), so white light
  separates into coloured fringes.
- **One fixed wavelength**, for example from a graph option. The image shows that
  spectral line in its own hue: one term of the spectral integral, not an estimate of
  the full-colour image. A white surface under white light renders in the line's
  colour.

The wave-ray-tracing template's `ShadeSingleWavelengthWave` (`WT_SPECTRUM` `0`) takes
a third choice: it keeps the authored RGB factors and multiplies the RGB
contribution by the connection power at one wavelength. Diffraction then does not
separate colours.

The UTD field keeps the incident shadow-boundary terms of Kouyoumjian and Pathak's
wedge coefficient. Each edge acts as an absorbing (Kirchhoff) edge, and corner
diffraction at edge endpoints is omitted. `AddUtdEdgeToWaveConnectionField` adds
single diffraction by each edge. Diffraction by several edges in a row needs the
engine's [multiple edge diffraction](#multiple-edge-diffraction) operator.
Thank you to Robert G. Kouyoumjian and Prabhakar H. Pathak,
[A Uniform Geometrical Theory of Diffraction for an Edge in a Perfectly Conducting Surface](https://doi.org/10.1109/PROC.1974.9651),
Proceedings of the IEEE 62(11), 1448–1461 (1974), for the coefficient; to Joseph B.
Keller, [Geometrical Theory of Diffraction](https://doi.org/10.1364/JOSA.52.000116),
Journal of the Optical Society of America 52(2), 116–130 (1962), for the diffraction
point; and to Shlomi Steinberg and Matt Pharr,
[Wave Tracing: Generalizing The Path Integral To Wave Optics](https://doi.org/10.1111/cgf.70322),
Computer Graphics Forum 45(2), e70322 (2026), Section 5.2.2, for summing the
free-space and edge fields coherently. The spectral camera's sources are cited under
[spectral optical connections](#spectral-optical-connections).

Evidence, on an Apple M5 with Metal:

- `wave_edge_diffraction_tests.cpp` (`[wave-utd]`) checks the CPU twins:
  a knife-edge mesh triangle's connection power matches Fresnel–Kirchhoff diffraction,
  with one quarter of the power at the shadow boundary; a wedge gives the same field
  for either face order; flat, zero-length and degenerate edges are rejected or never
  diffract; the distant form equals the plane-wave field plus the direct term; and
  the free-space field has zero phase at whole wavelengths and inverse-square power.
- `wave_tracing_parity_tests.cpp` (`[wave-utd][wave-analytic]`) builds the edge on the
  GPU with `TryMakeUtdEdge` and sums the connection with `WaveConnectionField`. It
  matches Sommerfeld's half-plane and the conducting right-angle wedge within the
  `5e-4` GPU bound of the [analytic validation](#analytic-validation-of-the-utd-operator).
  The GPU's `EvaluateWaveFreeSpaceField` matches its CPU twin to within the binary32
  distance error times `2*pi*r/lambda`. The phase of an absolute field degrades with the
  number of wavelengths; relative fields take theirs from path differences and keep it.
  The `[wave-spectral]` case checks `ScaleWaveWavelengthWorld` against its CPU twin.
- `test_render_graph_ray.py` checks that a Graph setting reaches the ray kernel that
  runs a ray-generation callback, ahead of the callbacks, and that a new value builds
  a different kernel. It also checks that an option on a ray-generation program
  selects each configuration's callbacks, and that the package cooks both sets.

## Polarimetric wave tracing

`WT_POLARIZATION` `1` (the default) carries polarization along every path of the
`wave-tracing` template, as Section 3 of Steinberg and Pharr's Wave Tracing does for
its fields. A reference capture selects the same transport with
`ReferenceOpticalPolarization::Polarimetric` (issue #2282). `WT_POLARIZATION` `0`
and `ReferenceOpticalPolarization::Scalar` keep the intensity transport described in
the rest of this section. Both settings, and the polarizers below, are Graph settings
that recompile the graph.

| Graph setting | Reference capture field | Meaning |
| --- | --- | --- |
| `WT_POLARIZATION` | `OpticalPolarization` | `0` scalar intensity, `1` polarimetric Stokes transport |
| `WT_CAMERA_POLARIZER` | `HasOpticalAnalyzer` | Put an ideal analyzer in front of the camera |
| `WT_CAMERA_POLARIZER_DEGREES` | `OpticalAnalyzerAxisWorld` | Analyzer axis: degrees from the image's right towards its up, or a world axis |
| `WT_CAMERA_POLARIZER_ELLIPTICITY_DEGREES` | `OpticalAnalyzerEllipticity` (radians) | `0` linear, `45` right-circular, `-45` left-circular analyzer |
| `WT_LIGHT_POLARIZER` | `HasOpticalLightPolarizer` | Put an ideal polarizer in front of every light |
| `WT_LIGHT_POLARIZER_DEGREES` | `OpticalLightPolarizerAxisWorld` | Light polarizer axis: degrees from world +X towards +Y, or a world axis |
| `WT_LIGHT_POLARIZER_ELLIPTICITY_DEGREES` | `OpticalLightPolarizerEllipticity` (radians) | `0` linear, `45` right-circular, `-45` left-circular light |
| `WT_PLATE` | `HasOpticalPlate` | Put a [birefringent plate](#birefringent-plate) between the scene and the camera's analyzer |
| `WT_PLATE_ORDINARY_INDEX`, `WT_PLATE_EXTRAORDINARY_INDEX` | `OpticalPlateOrdinaryIndex`, `OpticalPlateExtraordinaryIndex` | The plate's ordinary and extraordinary refractive indices |
| `WT_PLATE_THICKNESS_MICROMETERS` | `OpticalPlateThicknessWorld` | Plate thickness, on the scale of the optical wavelength |
| `WT_PLATE_AXIS_DEGREES`, `WT_PLATE_AXIS_TILT_DEGREES` | `OpticalPlateAxisWorld` | Optic axis: degrees from the image's right towards its up and tilt towards the view axis, or a world axis |

A reference capture rejects a polarizer or plate without `Polarimetric`,
`Polarimetric` without an optical wavelength, an axis or plate normal that is
zero or not finite, an ellipticity outside `[-pi/4, pi/4]` or not finite, a
plate index below one and a negative or nonfinite thickness. The ellipticity
settings default to `0`, the linear polarizers of issue #2282; see
[Circular and elliptical polarization](#circular-and-elliptical-polarization).

### Representation

Light is described by Stokes vectors `S = (S0, S1, S2, S3)` and scattering by Mueller
matrices, as in the
[`steinberg-physical-optics` template](render-graph-authoring.md#render-practical-physical-optics), whose
conventions these are. A camera path does not carry a Stokes vector: it starts at
the sensor, where the light it will meet is not yet known. It carries the sensor's
**adjoint Stokes covector** `c` instead. The measured intensity of light `S`
arriving along the path is `c·S`, and an event with Mueller matrix `M` turns the
covector into `M^T c`, so the path keeps four numbers rather than a product of
matrices. Each light's natural, unpolarized emission `L (1, 0, 0, 0)` then gives the
measurement `c0 L`. The covector, its frame and its propagation direction are
`WavePolarization` in the engine helper `wave_polarization.slang`; the CPU oracle
uses the binary32 twin `wave_polarization.cpp` with the same operation order.

The classical throughput of a path keeps the unpolarized value of every event. The
Mueller matrices are normalized so that their `m00` is one, and the covector supplies
only the polarization-dependent factor. A path whose events do not polarize light,
and a path with one event seen by an unpolarized sensor, therefore measure what the
scalar transport measures.

### Frames and the rotation between vertices

A covector is expressed in the frame `(x, y, P)`, where `P` is the direction in which
the measured light travels and `y = P × x`. At each scattering event of a path:

1. The **plane of incidence** contains the incident light direction `i` and the
   event's normal `n` (the half vector of a rough lobe, the oriented shading normal of
   glass). Its normal is `s = normalize(i × n)`. At normal incidence, where `i × n`
   vanishes, the event uses `i × P`, and for exact backscatter the frame's current
   `y`; any `s` across the normal gives the same Mueller matrix there. The
   [sweep below](#frame-and-grazing-singularities) shows that the switches between
   these choices leave no discontinuity.
2. The covector **rotates** into the outgoing s/p frame, `x = p = s × P`, `y = s`.
   The angle `phi` from the current `x` to `p` enters only as `cos 2phi = px^2 - py^2`
   and `sin 2phi = 2 px py`, where `(px, py)` are `p`'s components in the current
   frame, so no inverse trigonometric function is evaluated.
3. The event's Mueller matrix applies, and the frame becomes the incident light's
   s/p frame, `x = s × i`, `y = s`, `P = i`.

`x` is the p axis, as in the `steinberg-physical-optics` template: `S1 > 0` is light
polarized in the plane of incidence.

### Mueller matrices of the events

Every event's matrix has the form `[[a, b, 0, 0], [b, a, 0, 0], [0, 0, c, d],
[0, 0, -d, c]]` of an isotropic interface in its s/p frame, normalized by `a`.

- **Fresnel reflection** uses Eq. (29) of Steinberg, Sen and Yan's
  [Towards Practical Physical-Optics Rendering](https://doi.org/10.1145/3528223.3530119),
  ACM Transactions on Graphics 41(4), Article 132 (2022), as the
  `steinberg-physical-optics` template does:
  `a = (|f_pp|^2 + |f_ss|^2)/2`, `b = (|f_pp|^2 - |f_ss|^2)/2` and
  `c + i d = f_ss conj(f_pp)`, with the complex amplitude coefficients
  `f_ss = (cos_i - eta cos_t)/(cos_i + eta cos_t)` and
  `f_pp = (eta cos_i - cos_t)/(eta cos_i + cos_t)`. `cos_t` is the principal square
  root of `1 - sin_i^2/eta^2` with a nonnegative real part, so total internal
  reflection and conductors take the decaying branch.
- **Solid glass** (`Dielectric`) reflects with the Fresnel matrix of its relative
  index, inverted inside the glass, and transmits with
  `((T_s + T_p)/2, (T_p - T_s)/2, sqrt(T_s T_p), 0)`.
- **Thin glass** (`ThinDielectric`) sums its incoherent internal reflections per
  polarization: `2R/(1 + R)` reflects and `(1 - R)/(1 + R)` transmits. Its cross term
  is `f_ss conj(f_pp) [1 + T_s T_p/(1 - R_s R_p)]` for reflection and
  `T_s T_p/(1 - R_s R_p)` for transmission.
- **Rough events** are a mix. The single-scattering GGX lobe's share `w` of the
  event's value has the Fresnel matrix at its half vector; the rest (diffuse and
  multiple-scattering compensation) is an ideal depolarizer:
  `M = w M_Fresnel + (1 - w) diag(1, 0, 0, 0)`. Conductor lobes use the channel means
  of their `Eta` and `K`. Metallic-roughness and anisotropic-metal lobes use the
  index of the channel mean of their normal reflectance (the base color for
  anisotropic metal, `0.04 (1 - Metallic) + BaseColor Metallic` otherwise) through
  Ole Gulbrandsen's [artist-friendly metallic Fresnel](https://jcgt.org/published/0003/04/03/)
  with the edge tint equal to the reflectance, as the `steinberg-physical-optics`
  template does. Coated, project-BRDF, diffuse and closure-program events depolarize.

### Phase matrices of volume events

A volume scattering event, in a medium or along a subsurface path, scatters the
covector through the phase matrix of a declared `WavePhaseModel`
(`wave_polarization_layout.h`). The phase function, the matrix's first element, is
the event's unpolarized value and belongs in the scalar throughput, as a surface
event's value does.

- **Frames.** The scattering plane holds the incident propagation `i` and the
  scattered propagation `o`. Its normal is `s = normalize(i × o)`, and the p axes are
  `s × o` after the event and `s × i` before it, as at a surface event. Exact forward
  and backward scattering have no plane: the covector's current `y` axis is used as
  `s`. The Rayleigh matrix is the same for every `s` there.
- **`Depolarizing`** is the isotropic phase function `1/(4 pi)` and an ideal
  depolarizer: the covector becomes `(c0, 0, 0, 0)`, the transport's existing
  treatment of a surface event's depolarized share.
- **`Rayleigh`** is scattering by small, optically isotropic spheres, after Hansen
  and Travis, [Light Scattering in Planetary Atmospheres](https://doi.org/10.1007/BF00168069),
  Space Science Reviews 16 (1974), Section 2. With `mu = cos theta`, the phase
  function is `3 (1 + mu^2) / (16 pi)`. The normalized matrix has the interface form
  with `b = (mu^2 - 1)/(1 + mu^2)`, `c = 2 mu/(1 + mu^2)` and `d = 0`. It is the
  identity forward and a mirror's `diag(1, 1, -1, -1)` backward, and at 90 degrees it
  polarizes natural light completely across the scattering plane. The degree of
  polarization of single-scattered natural light is
  `(1 - mu^2)/(1 + mu^2) = sin^2 theta / (1 + cos^2 theta)`. Molecular anisotropy
  (a depolarization factor) is not modelled.

| Operation | Meaning |
| --- | --- |
| `EvaluateWavePhase(model, cosine)` | The phase function per steradian at the cosine of the scattering angle, normalized over the sphere |
| `MakeWavePhaseMueller(model, cosine)` | The normalized `(1, b, c, d)` matrix in the scattering-plane frames; the identity for `Depolarizing`, which has no polarizing part |
| `ScatterWavePhasePolarization(inout state, incident, model)` | Scatter the covector backward through a volume event at which light arriving along `incident` leaves along the state's propagation |

Reference captures apply these matrices at the single-scattering events of their
homogeneous medium: see
[Polarized medium scattering in optical captures](../architecture/renderer-systems.md#polarized-medium-scattering-in-optical-captures).
The `wave-tracing` template has no volume events, and skin subsurface scattering is
rejected for optical captures (issue #3525). Absorption scales both polarizations
alike and keeps the covector.

### Smooth conductors

A `Conductor` whose GGX widths `AlphaU` and `AlphaV` both lie below
`LUDUS_SMOOTH_INTERFACE_ALPHA` (`0.001`, pbrt-v4's
`TrowbridgeReitzDistribution::EffectivelySmooth`) is a **delta mirror** in optical
transport (issue #2953): the `wave-tracing` template in every export, and a
reference capture with an `OpticalWavelengthWorld`. Its sample is the mirror
direction about the shading normal, weighted per channel by the unpolarized
conductor Fresnel reflectance `(|r_s|^2 + |r_p|^2)/2` of that channel's `Eta` and
`K`, with density one. The event applies the Fresnel Mueller matrix of the channel
means of `Eta` and `K` at the shading normal, like a rough conductor lobe's
Fresnel part, and the coherent chain relays through it as through a thin pane's
reflection: emission found by the mirror's continuation keeps its field ratio.
Like glass, a smooth conductor takes no next-event estimate, directional light,
bidirectional light vertex or wave-aware light point; the camera strategy owns its
paths. Other captures and templates keep the GGX lobe at its authored width.

Optical captures count no emission found by a rough vertex's continuation, so a
polished metal at the importers' alpha floor (`MIN_MATERIAL_ALPHA`, `1e-4`) relays
almost nothing through a GGX lobe: next-event estimation rarely meets so narrow a
lobe. The mirror delivers what the lobe's limit does.

The copper control after Kai Berger, Andrea Weidlich, Alexander Wilkie and Marcus
Magnor, "Verifying and Modeling the Polarizing Reflectance of Real-World Metallic
Surfaces", IEEE Computer Graphics and Applications 32(2), 2012, Section 3.2,
Eq. (1), checks the ellipsometric ratio `r_p/r_s = tan(Psi) exp(i Delta)`:

- **Setup.** Monochromatic 633 nm light, from an unpolarized emitting panel through
  a linear polarizer at 45 degrees between `p` and `s`, reflects once from a smooth
  conductor of index `0.27 + 3.41i` at 45 and 70 degrees of incidence. Ludus
  conductors carry one index at every wavelength, so the control declares this
  index rather than copper's dispersion; Berger et al.'s Fig. 5 (copper at 70
  degrees) is only a qualitative check that `|r_p/r_s|` and `Delta` lie in the
  measured range.
- **Bases.** The plane of incidence holds the camera's view and the normal;
  `s = normalize(i × n)` is shared by both waves and `p = s × k` for the incident
  and the reflected wave, so `(p, s, k)` is right-handed for each. In this basis
  Born and Wolf's `r_p` maps the incident field `(E_p, E_s)` to `(r_p E_p, r_s E_s)`
  and equals `-r_s` at normal incidence. The binary64 reference is
  `tests/fresnel_reference.h`.
- **Observables.** Analyzers at `theta` from `p` towards `s` measure
  `I(theta) = |cos(theta) r_p + sin(theta) r_s|^2/4`; four of them give
  `tan(Psi) = sqrt(I(0)/I(90))` and `cos(Delta) = (I(45) - I(135))/(2 sqrt(I(0) I(90)))`.
  Linear analyzers see only `|Delta|`, compared with `|arg(r_p/r_s)|` after wrapping
  into `[-pi, pi]`; its sign needs a circular analyzer (issue #2957). A reflected
  basis with the wrong handedness flips `cos(Delta)` while total power stays the
  same, so the control detects it.
- **Frame.** The analyzers are repeated in a frame rotated by 30 degrees while the
  physical setup stays fixed; rotating their Stokes parameters back reproduces the
  same `Psi` and `Delta`.
- **Unpolarized control.** Without polarizers the polarimetric capture reproduces
  the scalar capture, whose mirror reflects the analytic `(|r_s|^2 + |r_p|^2)/2`.

### Spectral conductor indices

A rough conductor lobe (`Conductor` and `DiffuseConductorMix`) may name a
measured complex index spectrum `n(lambda) + i k(lambda)` instead of only RGB
constants (issue #2955). Its polarimetric Fresnel term then uses that metal's
index at a path's vacuum wavelength: in the `wave-tracing` template, the
wavelength each path samples (`WT_SPECTRUM` `1`) or `WT_WAVELENGTH_NANOMETERS`
(`WT_SPECTRUM` `0`), and in a reference capture with
`ReferenceOpticalSpectrum::Visible`, each path's sampled wavelength. The template's
rough and mirror events (`ScatterStandardBsdfSpectralPolarization` and
`ScatterSmoothConductorPolarization`) pass that wavelength to
`SelectConductorSpectrumIndex`. The reference oracle and the GPU reference
kernel read the same table through `GetReferenceWaveIndex`, for rough lobes and
[smooth conductor](#smooth-conductors) mirrors alike.

| Spectrum | Table | Source |
| --- | --- | --- |
| `silver` | Ag | P. B. Johnson and R. W. Christy, "Optical Constants of the Noble Metals", Phys. Rev. B 6(12), 4370, 1972 |
| `gold` | Au | Johnson and Christy 1972 |
| `copper` | Cu | Johnson and Christy 1972 |
| `aluminium` | Al | A. D. Rakić, "Algorithm for the determination of intrinsic optical constants of metal films: application to aluminum", Applied Optics 34(22), 4755, 1995 |

The samples are those of refractiveindex.info (CC0) between 380 and 780 nm,
held in `ludus/content/scene_format/conductor_spectrum.h` for C++, Slang and
LUSL. The index is interpolated linearly in wavelength, and the end samples
are held outside the table. Gulbrandsen's artist-friendly mapping (JCGT 3(4),
2014) still gives the index of non-conductor lobes. The wavelength-dependent
polarimetric Fresnel follows Steinberg and Pharr's Wave Tracing (CGF 45(2),
2026). Ludus consulted only the papers, not wave_tracer's code.

**Declared fallback.** Without a spectrum, or on a path without a physical
wavelength (RGB transport, monochromatic reference captures), the index is the channel
mean of the record's `Eta` and `K`, as before this change. A spectrum's
record stores the table at 630, 532 and 465 nm as its RGB `Eta` and `K`, so
RGB transport and raster previews use that RGB fit. A path's scalar
throughput keeps the RGB-uplifted Fresnel reflectance. The measured index
changes the Mueller matrix, and so the polarization state and what an analyzer
passes, not the unpolarized reflectance of RGB transport.

**Authoring.** In a scene source, a Mix's `conductor` names
`"index_spectrum": "copper"` with only `alpha`. The pbrt importer maps
`"spectrum eta" "metal-Cu-eta"` with `"spectrum k" "metal-Cu-k"` (and the Ag,
Al and Au pairs) on a `conductor` to the same spectrum. The two names must name
one metal, and RGB `eta` or `k` cannot accompany them. The Editor's material
inspector shows the spectrum in its **Index spectrum** row. A coated conductor
and a medium interface keep RGB constants.

**Validation.** `wave_polarization_tests.cpp` compares `|r_s|^2`, `|r_p|^2` and
`r_p/r_s` (Psi and Delta) in binary64 against the tables at every tabulated
wavelength and between samples, at normal incidence and at 30, 60 and 75
degrees. Reflectances agree within `2e-5` and phases within `1e-4` rad, the
binary32 evaluation's error. The paired reference captures of
`reference_compute_tests.cpp` compare the CPU oracle and the GPU kernel on a
copper scene with matched inputs.

### Sources and sensor

- **Lights** emit natural, unpolarized light. With `WT_LIGHT_POLARIZER` `1`, light
  leaves every light through an ideal linear polarizer whose axis is the setting's
  world axis projected across the light's direction: the measurement becomes
  `(c0 + c1 cos 2theta + c2 sin 2theta)/2`. A direction along the axis has no
  transverse orientation; it measures the average over the polarizer's orientations,
  `c0/2`, which is the limit of the nearby directions for every measurement without a
  linear part.
- **The camera** measures the intensity, covector `(1, 0, 0, 0)`. With
  `WT_CAMERA_POLARIZER` `1`, an ideal linear analyzer at the setting's angle from the
  image's right towards its up measures `(1/2, 1/2, 0, 0)` in a frame whose `x` is
  the analyzer axis. A reference capture's analyzer is a world axis, projected
  across each camera ray. A camera ray along that axis measures the average over the
  analyzer's orientations, `(1/2, 0, 0, 0)`.

### Circular and elliptical polarization

Both polarizers transmit a fully polarized **elliptical** state (issue #2957). Its
ellipse has its major axis along the polarizer's axis, projected across the
propagation, and its **ellipticity angle** `chi` in `[-45, 45]` degrees: the ratio
of its minor to its major axis is `|tan chi|`. In the frame `(x, y, P)` whose `x` is
the axis, the transmitted state is `S = (1, cos 2chi, 0, sin 2chi)`. `chi = 0` is
the linear polarizer described above, and `chi = +-45` degrees is circular, whatever
the axis.

**Handedness.** The Fresnel coefficients describe the field `E e^{i(kz - wt)}`
(an absorbing index `n + i kappa` has `kappa > 0`). With that convention
`S3 = 2 Im(E_x conj(E_y))`, which is the `d` term of the Fresnel Mueller matrix
above. `S3 > 0`, and a positive `chi`, is **right-handed** light: right-circular
light is `(1, -i)/sqrt(2)`, and its field turns clockwise as seen by an observer
who looks toward the source. This is the optics convention of Born and Wolf and of
Chipman, Lam and Young's *Polarized Light and Optical Systems* (2018). The IEEE
convention names the same light left-handed. Seen through the camera, the observer
looks toward the source, so a right-handed field turns clockwise on the image.

- **Light polarizer.** Each light's emission passes an ideal elliptical polarizer.
  The measurement is `(1/2) c' . (1, cos 2chi, 0, sin 2chi)`, where `c'` is the
  path's covector turned into the polarizer's frame. `P` is the emitted direction,
  so the handedness is that of the emitted light. Like the linear polarizer, it
  halves unpolarized emission.
- **Camera analyzer.** The analyzer is an ideal **quarter-wave retarder** whose fast
  axis is the analyzer axis, followed by an ideal **linear polarizer** turned by
  `chi` from that axis toward `P x axis` (the image's up for an axis along the
  image's right). The retarder delays `E_y` by a quarter
  wave: Jones `diag(1, i)` and Mueller `S -> (S0, S1, S3, -S2)`. The covector is
  therefore `Q^T (1/2)(1, cos 2chi, sin 2chi, 0) = (1/2)(1, cos 2chi, 0, sin 2chi)`.
  It passes the state of the same `chi` fully and the orthogonal state
  (axis turned by 90 degrees, `-chi`) not at all. `chi = 45` degrees is a
  right-circular analyzer: the retarder turns right-circular light into linear light
  at 45 degrees, which the polarizer passes.
- **Axis along the propagation.** As for the linear polarizers (issue #2954), a
  polarizer or analyzer with no transverse axis measures the average over its
  orientations. Only the circular part survives that average: the analyzer's
  covector is `(1/2)(1, 0, 0, sin 2chi)`, and the light polarizer measures
  `(1/2)(c0 + sin 2chi c3)`.

`wave_polarization.slang` provides `MakeWaveEllipticalStokes`,
`ApplyWaveQuarterWaveRetarder`, `ApplyWaveQuarterWaveRetarderToCovector`,
`MakeWaveEllipticalSensorPolarization` and `MeasureWaveEllipticalPolarizer`, with
`wave_polarization.cpp` as their CPU twin. Graphs that copied the template before
this change keep calling `MakeWaveSensorPolarization` and
`MeasureWaveLinearPolarizer`, which are unchanged. Mueller matrices already carry
`S3` through every event: a reflection's retardance `d` mixes `S2` and `S3`, and at
normal incidence `c = -1` reverses `S2` and `S3`, so a mirror flips the handedness.
The sources remain fully polarized behind ideal polarizers. Partially polarized
emission and a sensor with a polarization-dependent response are still not
available.

### Birefringent plate

`WT_PLATE` `1` (or a reference capture's `HasOpticalPlate`) puts a uniform plate of
a uniaxial crystal between the scene and the camera's analyzer, as in Shlomi
Steinberg's
[Analytic Spectral Integration of Birefringence-Induced Iridescence](https://ssteinberg.xyz/analytic_spectral_integration_of_birefringence_induced_iridescence.pdf),
Computer Graphics Forum 38(4) (EGSR 2019). Between crossed polarizers it shows the
interference colours of a polariscope. Every camera ray crosses the plate at its own
incidence, so a perspective camera sees the plate's conoscopic figure. In the
template the plate's normal is the view axis and its optic axis is set in degrees
from the image's right towards its up, tilted towards the view axis; a reference
capture gives the normal and the optic axis as world vectors.

The plate is an ideal linear retarder. Light travelling along `P` through a plate of
normal `N`, optic axis `A`, ordinary index `n_o`, extraordinary index `n_e` and
thickness `d` splits into its two normal modes. The ordinary eigenpolarization is
across `P` and `A`, `e_o = normalize(P × A)`, and the extraordinary one is
`P × e_o`. The tangential part `t = P - (P·N')N'` of the direction (with `N'` the
normal facing along `P`) is conserved, and the modes' normal wave-vector components,
in units of the vacuum wavenumber `k`, are

- `q_o = sqrt(n_o^2 - |t|^2)`;
- `q_e = (sqrt(n_o^2 [(n_e^2 - |t|^2)(n_o^2 + Δ a^2) - Δ s^2]) - Δ a s) / (n_o^2 + Δ a^2)`,
  with `Δ = n_e^2 - n_o^2`, `a = A·N'` and `s = A·t`. This is the positive root of
  the uniaxial dispersion relation; the paper's Eq. (2) is its special case of an
  axis in the plane of incidence.

The retardance is the phase difference of the two order-0 paths at a common exit
point, `δ = k d (q_e - q_o)`, the optical path difference of the paper's Eq. (24).
In the eigenframe the plate's normalized Mueller matrix is `(1, 0, cos δ, sin δ)`,
and the camera path's covector rotates into it and back like any event. The helpers
are `ComputeWavePlateRetardance` and `ApplyWaveBirefringentPlate` in
`wave_polarization.slang`, with binary32 twins in `wave_polarization.cpp`.

The plate is evaluated at each path's own wavelength, so `WT_SPECTRUM` `1` (or
`ReferenceOpticalSpectrum::Visible`) integrates its interference colour by sampling
wavelengths. Its thickness is on the scale of the optical wavelength: micrometres
of light whose 550 nm wavelength is `WT_WAVELENGTH_NANOMETERS`, or world metres of
a reference capture's `OpticalWavelengthWorld`.

The model keeps the following approximations, as the paper's control does or
beyond it:

- Only the two order-0 paths interfere. Internal reflections inside the plate, the
  higher orders of the paper's Eq. (26), are omitted.
- The faces transmit fully: there is no Fresnel loss or polarization at the faces.
- The eigenpolarizations are those of the outside direction `P`, not of the
  refracted ordinary and extraordinary rays.
- The indices do not disperse. The paper makes the same assumption.
- The plate's lateral walk-off is omitted: both modes leave at the same point.

**Analytic control.** The paper integrates a band's response to the plate in
closed form instead of sampling wavelengths. `birefringent_plate_reference.h`
evaluates that integral analytically for detector functions that are sums of
piecewise Gaussian lobes: the CIE 1931 functions of the spectral camera (Wyman,
Sloan and Shirley's fit) and single Gaussian bands. Unpolarized white light passes a
polarizer at 0 degrees, the plate and an analyzer at `θ`. The Jones intensity is
`C + S cos(2π Γ / λ)`, where `Γ = d (q_e - q_o)` is the optical path difference. On
each half lobe of a band, the phase `2π Γ / λ` is expanded to fourth order about the
lobe's mean. The quadratic part is integrated exactly with the Faddeeva function, and
the cubic and quartic parts with half-line Gaussian moments.
`wave_birefringent_plate_tests.cpp` compares the result with dense Simpson
quadrature of the Jones intensity itself (0.1 nm steps, 250 to 1050 nm). The
comparison covers six plates (equal indices, then quartz from 2 µm to 1 mm,
`Γ` up to about 9 µm), optic axes at 0, 22.5, 45 and 67.5 degrees tilted by 15
degrees, oblique light, and parallel, crossed and 30-degree analyzers:

| Detector | Largest difference, relative to the band's unpolarized integral |
| --- | --- |
| CIE x | `2.8e-6` |
| CIE y | `7.1e-6` |
| CIE z | `3.2e-5` |
| Gaussian, 450 nm, deviation 10 nm | `2.2e-7` |
| Gaussian, 550 nm, deviation 40 nm | `1.0e-5` |
| Gaussian, 650 nm, deviation 25 nm | `1.4e-6` |

The test fails above `5e-4`. Equal indices give zero optical path difference, where
the analytic integral is the band's total. On an Apple M5, a band integral costs
about 8 µs analytically and 3.5 ms by the dense quadrature, in a debug build. The
paper ignores dispersion as these references do, so both integrate the same
spectrum.

**Evidence for the birefringent plate.** On an Apple M5 with Metal:

- `wave_birefringent_plate_tests.cpp` (`[birefringent-plate]`, CPU) checks the
  retardance against the bisected normal modes of quartz, calcite and equal indices
  over oblique directions and tilted axes (within `2e-6` of `q_e - q_o`), the binary32
  polariscope against Jones vectors over axes, parallel, crossed and rotated
  analyzers and half-wave plates (within `2e-5`), the measurement's independence
  of the covector's frame, and the analytic control above.
- `reference_compute_tests.cpp` renders the plate in reference captures on the CPU
  oracle and the GPU. Monochromatic captures keep the Jones fraction of the scalar
  capture within `5e-5` per pixel for a calcite half-wave plate between crossed
  polarizers, the same plate without an analyzer, equal indices, and tilted quartz
  plates with tilted axes and a 60-degree analyzer. A Visible capture of a 20 µm
  quartz plate between crossed polarizers matches between CPU and GPU within
  `1e-4` per pixel, and both images converge to the sensor-weighted spectral
  integral of the polariscope within four standard errors.
- `wave_scene_graph_tests.cpp` cooks the template between crossed polarizers with a
  1 mm quartz plate at 45 degrees. A diffuse receiver still measures a quarter of the
  shipped cook at every pixel, and a polished metal passes more than twice what the
  crossed polarizers alone pass.
- With `WT_PLATE` `1`, the largest per-program SPIR-V kernel, multiple-edge UTD with
  bidirectional connections and wave-aware light points between both polarizers,
  grows from 1,736,720 to 1,744,968 bytes, within the 2 MiB limit.
  `WT_PLATE` `0` compiles the plate away. The plate adds no out-of-line helper, and
  "Scene wave graph repeats its wave and closure-program exports bit for bit"
  passed 60 of 60 runs on Metal with it.

### Connection operators and polarization

The polarization factor multiplies a connection's scalar transmission. Each operator
treats polarization as follows:

- **Angular-spectrum lattice** (`0`) and **Fraunhofer edge diffraction** (`2`) remain
  scalar. In the paraxial approximation both transverse field components propagate
  with the same scalar kernel, so the connection keeps the polarization state that
  enters it. This approximation omits the vector coupling of order `theta^2` at the
  connection's diffraction angles `theta`. The polarization dependence of the
  diffracted edge field is also omitted: Steinberg et al.'s free-space diffraction
  BSDF is a scalar formulation.
- **UTD** (`1`) and **multiple-edge UTD** (`3`) treat every edge as an absorbing
  edge by default, whose coefficient is the mean of the soft and hard coefficients and
  is the same for both polarizations. The connection then multiplies the Stokes vector
  by `|u|^2` and leaves its polarization unchanged. With
  [conducting edges](#conducting-edges), an edge whose faces are all conductors
  diffracts the two polarizations by their own coefficients.
- **Relays through glass** apply each glass event's Mueller matrix to the camera
  path's covector. The coherent chain's field ratio is a scalar common to both
  polarizations, so a relayed emitter's measurement factors into
  `T_path * L_e * |u_chain|^2` times the covector's measurement of the light at the
  emitter.

Next-event estimation scatters a copy of the path's covector at the receiver towards
the light. A light vertex of a [bidirectional connection](#bidirectional-optical-connections)
scatters it at the receiver towards the vertex, then at the vertex towards its
light. [Wave-aware light sampling](#wave-aware-light-sampling) draws the light point
from the scalar interference proposal; the polarization factor is part of the
integrand, and the estimator divides by the proposal's exact density, so the
estimate stays unbiased.

### Conducting edges

`WT_EDGE_BOUNDARY` `1` and `ReferenceOpticalEdgeBoundary::Conducting` (issue #2956)
select Kouyoumjian and Pathak's perfectly conducting edge for the UTD operators
(`WT_OPTICAL_CONNECTION` `1` and `3`). `0` and `Absorbing`, the defaults, keep every
edge absorbing and reproduce earlier results bit for bit. The other operators, and
light subpaths (`WT_BIDIRECTIONAL` `2`, `BidirectionalLightSubpaths`), reject the
conducting model: a reference capture returns `InvalidDescription`, and the template
reports `SCENE_FAILURE_WAVE_OPERATOR_SETTINGS`.

| Graph setting | Reference capture field | Meaning |
| --- | --- | --- |
| `WT_EDGE_BOUNDARY` | `OpticalEdgeBoundary` | `0` absorbing edges, `1` conducting edges |

**Boundary condition per material class.** An edge conducts when every face that
meets along it is a `Conductor` or `AnisotropicMetal` material; its faces are then
treated as perfect conductors. Edges with any other face (diffuse, glossy, coated,
glass, skin, programs) and scenes without materials stay absorbing.

**Coefficients.** Kouyoumjian and Pathak's coefficients are
`D_s,h = D_incident -/+ D_reflection`. The absorbing coefficient keeps only the
incident shadow-boundary terms `D_incident`, the mean of the two. A conducting edge
adds the reflection shadow-boundary terms `R`, which have the same form as the incident
terms with the angle sum `phi + phi'` in place of the difference. Its soft (Dirichlet)
field is `F - R` and its hard (Neumann) field `F + R`. The operator carries no
reflected geometric-optics wave, because path tracing reflects from the conducting
faces. Each reflection term is therefore tapered by `1 - exp(-X)`, where `X` is its
transition-function argument (`LUDUS_WAVE_UTD_REFLECTION_TAPER_ARGUMENT` is `1`). The
taper falls to zero on the reflection boundary, where the omitted reflected wave would
appear, so each polarization stays continuous there. Once `X` exceeds 28, the taper
differs from one by less than `1e-12`.

**Edge-fixed frames.** The soft field belongs to the polarization component along the
edge's tangent (Kouyoumjian and Pathak's `beta` component) and the hard field to the
component across it. With the edge tangent at angle `psi` in a leg's transverse frame,
the edge's Jones matrix is `F I - R (cos 2psi Z + sin 2psi X)`, where `Z` and `X` are
the Pauli matrices of the linear components. A multiple-edge chain multiplies these
matrices in order from the light. A slope term of a grazing pair replaces both of its
edges by their slope matrices. Later legs of a relay take their frames from the
carried polarization frames. The connection reports the isotropic part, which is the
scalar operator's field for a single edge, and the anisotropic parts in the frame of
its first leg.

**Measurement.** A polarimetric path measures the light after the connection: the
covector `c` becomes `J^H Gamma(c) J` normalized by the unpolarized power
`|I|^2 + |L|^2 + |D|^2 + |R|^2` of `J = I + L Z + D X + R i Y`, and that power is the
connection's scalar transmission. Scalar transport uses the power alone.

**Declared approximations.**

- The Fraunhofer and angular-spectrum lattice operators stay scalar, as above.
- A relay's anisotropy is applied at the light end of its chain, after the glass
  events' Mueller matrices.
- Wave-aware light sampling records the isotropic field only. The polarization factor
  is part of the integrand, so the estimate stays unbiased.
- Conductor faces are perfect conductors for diffraction, whatever their complex
  index. Their reflection keeps the Fresnel Mueller matrices of the material.

### Evidence for conducting edges

On an Apple M5 with Metal:

- `wave_edge_diffraction_tests.cpp` (`[wave-conducting]`, CPU) compares the
  conducting operator with analytic wedge results for both polarizations. At 40
  receivers around a right-angle wedge lit by a point source, the soft and hard
  fields equal Kouyoumjian and Pathak's coefficients, less the geometric-optics
  reflected wave the operator omits, within `1e-7` of the unit field outside the
  taper's window. Both fields stay continuous within `2e-4` across the reflection
  boundary, where `|R|^2` falls below `1e-5`. A half-plane 100 wavelengths from 48
  receivers at three incidences reproduces Sommerfeld's exact soft and hard
  solutions within `1e-7`. A conductor knife-edge screen in a scene diffracts the
  polarization along its edge like Sommerfeld's soft solution and the one across it
  like the hard solution. The off-diagonal and rotation parts of its Jones matrix
  vanish. A diffuse screen keeps an isotropic connection. Every absorbing edge
  returns the earlier field bit for bit.
- `wave_polarization_tests.cpp` checks the Jones measurement against ideal optics:
  Malus's law through an isotropic connection, a linear polarizer and a quarter-turn
  rotator, at analyzer and light angles from 0 to 180 degrees.
- `reference_compute_tests.cpp` adds two raw-AOV cases through polarizers with
  conducting edges: single-edge UTD, and bidirectional multiple-edge UTD with an
  environment map. Both match the CPU oracle within the existing per-pixel bounds,
  and the LUSL kernel commits the same bytes as its Slang original. Every earlier
  raw-AOV case is unchanged. A capture that sets `Conducting` without an optical
  wavelength, or with a Fraunhofer or angular-spectrum operator, or that sets an
  out-of-range value, returns `InvalidDescription`.
- `wave_scene_graph_tests.cpp` cooks the template with `WT_EDGE_BOUNDARY` `1`. A
  screen with the default material reproduces the absorbing UTD cook bit for bit.
  A conductor screen transmits at least the absorbing power at every pixel, and at
  most `1e-5` more near the shadow boundary, where the soft and hard fields agree.
- The largest per-program SPIR-V kernel, multiple-edge UTD with bidirectional
  connections, measures 1,747,680 bytes with `WT_EDGE_BOUNDARY` `1` and 1,736,376
  with `0`, within the 2 MiB limit. The UTD cook measures 1,024,404 and 1,012,864
  bytes. The change adds no `[noinline]` function.
- The Metal repeat-export check, "Scene wave graph repeats its wave and
  closure-program exports bit for bit", passed 64 of 64 runs.

### Frame and grazing singularities

The frames and Mueller matrices above have singular configurations: normal
incidence and exact backscatter, where the plane of incidence is undefined; grazing
incidence, where transmission vanishes; and polarizer axes along the propagation.
Issue #2954 sweeps them. `wave_polarization_sweep.h` builds 41,937 cases:

- **Events:** conductor and rough (half-vector) reflection, solid glass reflected and
  refracted from either side, thin glass reflected and transmitted, a relay through a
  slab, and total internal reflection followed by a conductor.
- **Angles:** 23 incidence angles from 0 to 90 degrees, with pairs on both sides of
  each frame switch: `|i × n|^2 = 1e-10` at sine `1e-5`, and `|i × P|^2 = 1e-10` at
  sine `5e-6` for a mirror (`1e-5` for a rough event).
- **Normals and azimuths:** a generic normal, the `z` axis (where binary32 directions
  near the normal are exact) and the `y` axis (where `MakeWavePolarizationAxis` changes
  its helper), at three azimuths of the plane of incidence.
- **Polarizers:** crossed polarizers at three analyzer angles, an analyzer or light
  polarizer along its propagation, and each polarizer alone. Each arrangement runs
  linear, right-circular, and with a left-circular analyzer and a right-handed
  elliptical light (`chi = 0.3`); see
  [Circular and elliptical polarization](#circular-and-elliptical-polarization).

The reference transports the light's Stokes vector forward in binary64, with explicit
s/p frames, `atan2` frame angles and the glass transmittances of the textbook
amplitude transmission coefficients. The helpers carry the camera's covector backward
in binary32. The sweep found two discontinuities in the polarization helpers and no
frame error, and its capture found a third in the GPU's astigmatic relay:

- **Grazing transmission.** Glass transmission took `T = 1 - R`, which cancels
  towards grazing incidence: at `cos_i = 1e-7` solid glass gave `b = 0.29` instead
  of `0.385`, and below `1e-8` the identity. Both `T_s` and `T_p` vanish like `cos_i`
  with `T_p/T_s -> eta^2`. The helpers now take `T = 4 cos_i Re(u conj(v))/|u + v|^2`
  from each coefficient `r = (u - v)/(u + v)` and divide out `4 cos_i`. Transmission
  then reaches its limit, `b = (eta^2 - 1)/(eta^2 + 1)` and `c = 2 eta/(eta^2 + 1)` for
  solid glass, at grazing incidence itself. Glass sampling picks transmission with a
  probability proportional to `T`, so these paths carry ordinary weight. A
  transmission without a transmitted wave (total internal reflection) keeps the
  identity, which no path samples.
- **Axes along the propagation.** A light polarizer whose axis lay within `1e-5` of the
  light's direction passed nothing, although every nearby direction passes half of
  unpolarized light. An analyzer there took an arbitrary helper axis. Both now measure
  the average over their orientations, as described under
  [Sources and sensor](#sources-and-sensor).
- **Nearly normal relays on Metal.** A slab tilted by `1e-4` radians or less turns its
  legs so little that the relay's footprint, although
  [astigmatic](#astigmatic-relays), is exactly isotropic in binary32. The envelope cone
  took its axis from `atan2(D_xy, (D_xx - D_yy)/2)`, which Metal evaluates to NaN for
  `atan2(0, 0)`; its cosine and sine then collapsed the cone's axis, and the GPU
  rejected the relay as an invalid shadow segment, while the binary64 CPU oracle
  accepted it. Both implementations now resolve a zero half difference without
  `atan2`: an isotropic footprint keeps the leg's first axis. Exact normal incidence was
  unaffected, because its legs are parallel and stay stigmatic.

After these fixes, on an Apple M5:

- **CPU oracle** (`wave_polarization_tests.cpp`, `[wave-polarization]`): every
  measurement is within `2e-6` of the reference (worst `2.0e-7`), as is every Mueller
  element (worst `3.5e-7`). Steps between neighbouring angles match the reference's
  steps within twice the tolerance. Turning the sensor's frame changes no measurement by
  more than `2.4e-7`; rotating the whole setup rigidly, which moves the world helper
  axis, by more than `6.0e-7`. Glass transmission matches its analytic grazing limit
  within `2e-6` for `cos_i` from 0 to `1e-6`. No case produces a NaN.
- **GPU** (`wave_polarization_sweep_gpu_tests.cpp`, `[reference-compute]`): the
  test-only kernel `wave_polarization_sweep_gpu.slang` runs `wave_polarization.slang` on
  every case, with the sensor frame turned by a different angle per case. Its Mueller
  matrices, light propagation and measurements equal the CPU oracle's within `2e-6`
  (on Metal they are bit for bit equal), and its frame is unit and transverse. Its
  covector, expressed in the CPU's frame, matches as well: near a frame switch one
  rounding may choose a different `s` axis. Measurements lie within `2e-6` of the
  binary64 reference (worst `2.2e-7`). The kernel dispatches 1,024 cases at a time,
  within the RHI's default 256 KiB readback.
- **Transport** (`reference_compute_tests.cpp`): reference captures of Malus's law
  through a glass slab and by glass reflection, at tilts of 0, `4.9e-6`, `5.1e-6`,
  `9.9e-6`, `1.01e-5` and `1e-3` radians, read `(1/2) cos^2(theta)` of the scalar capture
  within `2e-5` per pixel on the CPU oracle and the GPU for analyzers at 0, 60 and
  90 degrees. Before the relay fix the GPU rejected every tilt from `4.9e-6` to `1e-4`.
  `wave_astigmatism_tests.cpp` checks the decomposition of isotropic and equal-diagonal
  footprints, including a negative-zero half difference.
- **Kernel sizes:** the fixes add no `[noinline]` helper. Cooked to SPIR-V, the largest
  per-program kernel, ShadeWave of multiple-edge UTD with bidirectional light
  vertices and polarization, grows from 1,666,732 to 1,669,804 bytes, 427,348 under
  the 2 MiB artifact limit. With wave-aware light points it grows from 1,033,304 to
  1,036,356 bytes. The Metal check "Scene wave graph repeats its wave and
  closure-program exports bit for bit" passed 64 of 64 runs.

Near the critical angle `cos_t = sqrt(1 - sin_i^2/eta^2)` is ill-conditioned:
binary32 resolves `cos_t^2` only to about its unit roundoff `epsilon`, so `cos_t` and
the Mueller matrix only to about `epsilon/cos_t`. The sweep widens its tolerance by
that amount for each solid-glass event; this matters only for a relay that enters at
grazing incidence and so leaves at the critical angle.

Edge operators (UTD, multiple-edge UTD and Fraunhofer) build no frame: their
coefficients are equal for both polarizations, so they leave the covector unchanged,
and the sweep covers the receiver and light-vertex events around them.

### Approximations and omissions

- One wavelength-independent index per rough lobe: the channel means of the RGB
  conductor data or of the normal reflectance. Spectral conductor data would remove
  this approximation.
- A smooth conductor is a mirror only in optical transport, and only below
  `LUDUS_SMOOTH_INTERFACE_ALPHA`; a conductor just above it is a GGX lobe that
  optical captures relay poorly ([Smooth conductors](#smooth-conductors)). Other
  smooth reflectors, such as a coated or metallic-roughness material at its
  roughness floor, stay GGX lobes.
- Scene media are isotropic. The only anisotropic dielectric is the
  [birefringent plate](#birefringent-plate) in front of the camera; a birefringent
  scene material is not available.
- Partially polarized or coherent sources and a sensor with a polarization-dependent
  response are not available. Polarizers and analyzers are ideal, linear or
  elliptical (issue #2957). The retarders are the analyzer's ideal quarter-wave
  plate and the birefringent plate.
- Subsurface scattering does not combine with optical captures; skin materials are
  rejected as before (issue #3525). Reference captures apply the Rayleigh and
  depolarizing [phase matrices of volume events](#phase-matrices-of-volume-events)
  at medium events; the `wave-tracing` template has none.

### Evidence for polarimetric wave tracing

On an Apple M5 with Metal:

- `wave_polarization_tests.cpp` (`[wave-polarization]`, CPU) checks the helpers
  against binary64 references: Malus's law through two polarizers from 0 to 180
  degrees, Brewster's angle (the in-plane analyzer reads at most `2e-5` of the
  unpolarized reflection) and the s and p fractions at 10, 30, 70 and 85 degrees, a
  copper-like index's `|r_p/r_s|` and relative phase at 45 and 70 degrees, solid and
  thin glass, total internal reflection, the frame independence of a measurement
  over two events, Malus's law through a mirror at normal incidence (the frame
  fallbacks), and Gulbrandsen's index.
- `reference_compute_tests.cpp` renders the same controls with reference captures
  on the CPU oracle and the GPU: Malus's law at four analyzer angles and Brewster
  reflection by glass at Brewster's angle and at 30 degrees match the analytic
  fraction of the scalar capture within `2e-5` per pixel, and every capture without
  polarizers reproduces the scalar capture. Two raw-AOV cases through polarizers, one
  of them bidirectional with wave-aware light points and multiple-edge UTD, match the
  CPU oracle within the existing per-pixel bounds, and the LUSL kernel commits the
  same bytes as its Slang original.
- The [wave-aware light sampling](#wave-aware-light-sampling) double slit, repeated
  with a glossy metal wall between a light polarizer and a diagonal analyzer, keeps
  the classical and wave-aware estimates within four standard errors of each other:
  differences of `-5.8e-5 ± 5.0e-4` on the CPU oracle and `8.0e-5 ± 1.8e-4` on the GPU,
  for an image mean of 0.117.
- The [volume phase matrices](#phase-matrices-of-volume-events) are checked on the CPU
  (`wave_polarization_tests.cpp`) and the GPU (`wave_polarization_parity_tests.cpp`,
  `[wave-polarization][parity]`). The checks cover the analytic degree of
  polarization of Rayleigh single scattering from 0 to 180 degrees. They also compare
  random three-dimensional geometries, over one and two events, against the radiation
  of the induced dipole (`wave_rayleigh_reference.h`), which uses no Stokes algebra.
  The phase functions integrate to one, and the `Depolarizing` model reproduces the
  depolarized covector bit for bit. On an Apple M5 (Metal), the GPU kernel agrees
  with its CPU twin and with the dipole to within 1e-5 over 16 geometries, both
  analyzer settings and both models. The template's kernels do not call these
  helpers, so their sizes are unchanged.
- `wave_scene_graph_tests.cpp` cooks the template between crossed polarizers: a
  diffuse receiver measures a quarter of the shipped cook's light at every pixel,
  and a polished metal seen at normal incidence keeps less than a tenth.
- The largest per-program SPIR-V kernel, multiple-edge UTD with bidirectional
  connections and wave-aware light points, grows from 1,586,868 to 1,689,632 bytes
  with `WT_POLARIZATION` `1`, within the 2 MiB limit.
- [Smooth conductors](#smooth-conductors) (issue #2953): `wave_polarization_tests.cpp`
  checks the mirror sample's direction and per-channel reflectance against the
  binary64 Fresnel equations at 0, 45, 70 and 85 degrees, and the
  `LUDUS_SMOOTH_INTERFACE_ALPHA` threshold. `reference_compute_tests.cpp` renders
  the copper control on the CPU oracle and the GPU: every pixel of 10 captures per
  angle matches the other implementation within `2e-5` and its analytic analyzer
  ratio within `2e-5`. `tan(Psi)` (0.970966 at 45 degrees, 0.932405 at 70) and
  `|Delta|` (2.74305 and 1.88372 radians) match the binary64 reference within
  `1.5e-7` relative and `5e-7` radians in both analyzer frames, and the scalar
  capture's mean matches `(|r_s|^2 + |r_p|^2)/2` within `2e-7`.
  `wave_scene_graph_tests.cpp` cooks the template with a copper mirror at 45
  degrees: every pixel sees the lamp at `0.915801` of its direct radiance, the
  optical and geometric exports agree, and between crossed polarizers every pixel
  measures `|r_s|^2/(4R) = 0.257364` of the unpolarized cook. The largest
  per-program SPIR-V kernel grows from 1,719,052 to 1,731,820 bytes, and
  "Scene wave graph repeats its wave and closure-program exports bit for bit"
  passed 64 of 64 runs on Metal.

## Declared scalar connection integral

For a finite light-to-surface connection of length `L`, wavelength `lambda` and
wavenumber `k = 2*pi/lambda`, the source mode is a circular Gaussian waist with
`Sigma = L/k`. Its free-space field, with the common axial phase omitted, is

```text
psi(x,y,z) = Sigma/(Sigma + i*z/k)
             * exp(-(x*x + y*y)/(2*(Sigma + i*z/k))).
```

The connection measures the field on the mean axis at `z=L`, divided by the
unobstructed analytic field. Its power is the squared magnitude of this ratio.
Distinct light/path samples add powers; open parts of one connection add complex
fields before squaring, preserving cross-opening interference.

An elliptical cone of Section 5.1's free-space form (Eq. 12) encloses the mode
over the connection. The mode's amplitude radius at depth `z` is
`w(z) = w0*sqrt(1 + (z/L)^2)`, with waist `w0 = sqrt(Sigma)` (the Rayleigh range
is `L`). The cone's footprint and opening angle are declared from it:

```text
radius(z) = 3*w0 + z*tan(alpha),    tan(alpha) = 3*w0/L = 3/(k*w0)
w0        = sqrt(L*lambda/(2*pi))
```

The footprint is three amplitude radii of the waist, and the opening slope is three
times the mode's far-field divergence `1/(k*w0)`, the diffraction-limited spread of
that waist. Because `sqrt(1 + t*t) <= 1 + t`, the cone holds three amplitude radii
at every depth, where the mode's amplitude is at most `exp(-4.5)` (about 1.1%) of
its axis value. The footprint grows from `3*w0` at the light to `6*w0` at the
receiver, so it scales with `sqrt(lambda*L)` and its slope with
`sqrt(lambda/L)`; each path's wavelength sets both
([spectral connections](#spectral-optical-connections)). The cone is circular for
a straight connection, because the scalar mode is circular, and its major axis is the
connection's transverse frame. A [relay](#relayed-connections-through-glass) continues the cone
across each glass event; oblique refraction makes it an elliptical cone whose
axes turn from leg to leg ([astigmatic relays](#astigmatic-relays)). The profile previously used a cylinder of radius
`3*sqrt(2)*w0`: it was wider than the cone over the first 41% of the connection
and narrower beyond. The staircase2 and glass-sphere CPU/GPU differences quoted
in the evidence below were measured with that cylinder. Their tests pass with the
cone, within the same bounds.

BVH traversal of the cone (Emre, Kanak and Steinberg's cone/triangle formulation)
finds the nearest axial intersection, then gathers every intersecting triangle in a
frustum of depth twice the cone's radius at that intersection. Probes from the
receiver end use a cylinder of the cone's receiver radius, which encloses the
narrowing cone. Distances have working-precision axial padding
so a second gather cannot lose the triangle that established the nearest hit.
Each region projects its triangle union along propagation onto its midpoint
plane. Coverage is evaluated directly in transverse coordinates, avoiding
reconstruction of tiny samples in large world coordinates; fixed-mip texture and vertex alpha determine coverage. Successive masks
multiply the complex field, with propagation between them.

The propagation lattice has 16 by 16 complex samples over a half-width of
`3*sqrt(2)*w0`, three amplitude radii of the mode where it is widest (at the
receiver), with four coverage samples per cell. The window is narrower than the
cone near the receiver; geometry outside it is not sampled. Separable FFTs apply the
paraxial angular-spectrum transfer function
`exp(-i*pi*lambda*dz*(fx*fx + fy*fy))`. The finite periodic window and spatial
sampling are part of the declared approximation. More camera samples do not
refine this lattice. Very fine apertures and near-grazing geometry need independent
spatial convergence studies before making quantitative optical claims.

Ballistic escape starts at the larger of two wavelengths and eight binary32
epsilons times the connection's world-coordinate scale. It grows by four up to
65536 wavelengths (or the initial rounding guard, if larger), checking the
centre-ray segment while seeking a clear, finite-thickness beam probe. The probe
thickness is the initial rounding guard, avoiding numerically degenerate
zero-thickness intersections. Both offset endpoints are retained explicitly. Escape is applied at the source,
receiver and after interactions to
avoid repeated self-intersections. At the escape cap this scalar profile retains
a ballistic connection through the remaining interval; it does not simulate
near-wall guided modes. The optical kernel requires positive finite distances,
unit directions and `lambda/L <= 1/32`. Invalid inputs and exhaustion of the
256-triangle region or 64-region connection limit reject the contribution
with an actionable diagnostic, preserving the last accepted image. The escape
adapts the ballistic propagation of Steinberg and Pharr's Section 5.1, whose
renderer starts at 10 wavelengths and doubles up to 2^10 wavelengths each time the
cone meets geometry at once. This profile starts at two wavelengths, grows by four
and stops at 65536.

This is a scene-capable **scalar paraxial connection profile**, with classical
scattering of uplifted spectra at rough surfaces and coherent relays through glass.
[Polarimetric wave tracing](#polarimetric-wave-tracing) adds Stokes transport through
the surface events and keeps this scalar connection for both polarizations. Compared
with the paper's cone path tracer:

- **Implemented.** An elliptical cone around every optical connection, including
  [astigmatic relays](#astigmatic-relays) through glass; other path segments carry
  binary visibility. [Bidirectional connections](#bidirectional-optical-connections)
  and [deeper light subpaths](#deeper-light-subpaths) under one declared integral.
  Single-edge [UTD](#utd-edge-diffraction-connections) and
  [Fraunhofer](#fraunhofer-edge-diffraction-connections) diffraction, and UTD
  diffraction by [two or three edges in a row](#multiple-edge-diffraction).
  [Conducting edges](#conducting-edges), whose UTD diffraction depends on
  polarization at conductor edges, mirrors included. Section 5.2.1's
  interference-aware rejection sampling, applied to next-event estimation's point on
  the light ([wave-aware light sampling](#wave-aware-light-sampling)).
- **Not implemented.** UTD corner diffraction at edge endpoints; diffraction by glass
  edges, which stay absorbing; polarization in the Fraunhofer and angular-spectrum
  lattice operators; and absorbing glass. Rough materials scatter through their
  classical BSDFs, as Section 3 admits for statistically stationary surfaces, so
  coherence ends at a rough vertex and continuation directions keep the material's
  BSDF proposal instead of Section 5.2.1's rejection sampling.

## Qualify the angular-spectrum FFT

The renderer's `[wave-fft]` fixtures use a binary64 direct DFT on the admitted
16 by 16 periodic lattice. The array is row-major, with x changing within each
row and y between rows. The axis spacing is `2*halfWidth/16`, and the period
is `2*halfWidth`. For an aperture the spatial origin is at sample `(8,8)`.
Unshifted frequency bins on each axis are `0…8, -7…-1`, in units of one over
the period. The forward exponent is `-2*pi*i*(kx*x+ky*y)/16`. The inverse
reverses the sign and divides by 256. The test sums those definitions and uses
the same unit-modulus paraxial transfer function as the production propagator.

The tests compare the actual CPU and device-computed forward spectra and
propagated fields for an off-centre impulse, a constant, modes on both axes
(including bin 7), an asymmetric field and coherent superpositions. A
forward-spectrum check exposes sign and indexing errors even when the
propagation operator is invariant under simultaneous reversal of the forward
and inverse signs. The fixtures also check zero distance, distances 0.375 m
then 0.625 m against 1 m, and power conservation. Each backend receives the
same representable binary32 inputs.

For each component, the propagated-field error budget is `A*S + R*abs(ref)`,
where `S` is the peak input amplitude. `(A,R)` is `(2e-13,2e-13)` for binary64
CPU FFT and `(4e-6,8e-6)` for binary32 GPU FFT. Forward spectra scale the
absolute budget and phase floor by 256 for the unnormalized transform. Below
`0.001*S` the fixtures use the absolute term and mark phase unresolved.
Above that floor they also check wrapped phase. One coherent input pair nearly
cancels at `(8,8)`, and a comparable pair adds constructively. A fixture-only
real residual of `5e-5*S` must exceed the near-null budget. The replay records
real, imaginary and power errors independently for each backend.

The asymmetric screen covers `x >= 0.047 m, y >= -0.071 m` within its
finite rectangular bounds at `z=2 m`. The straight connection travels 4 m at
wavelength 1/64 m. The independent control evaluates the Gaussian at the
declared interaction midpoint, classifies the four subcell samples against
the rectangle and propagates the masked grid by direct DFT. At the receiver the
normalized field is approximately `0.78368455 - 0.10882391i`, with power
`0.62600412`. CPU and GPU scene-query tests compare their raw complex result
and power with this control. Their agreement qualifies the numerical transform
for this discrete mask and periodic model. Window truncation, cell coverage,
spatial aliasing and the paraxial approximation require their own
convergence and physical-model studies. The existing Gaussian and diffraction
tests cover independent physical controls.

On macOS, the **Metal Editor reference capture resolves the optical FFT aperture
and its replacement** test runs the same authored test graph as the detached
`tests/sdk_consumer/wave_fft` CMake project. The SDK project builds and loads its
own cooked graph through `find_package(Ludus)`. One sample stores the encoded
real and imaginary components and unencoded power in the linear Accumulate
buffer. Both captures compare against the direct DFT and repeat with the screen
translated away from the connection, where field and power are exactly one.
An out-of-profile wavelength exercises the capture failure; the SDK checks the
latched optical connection reason. The device executes the scene queries,
propagation and accumulation. Reading the buffer back occurs during validation
and is outside the runtime propagation cost.

Set `LUDUS_WAVE_FFT_EDITOR_EVIDENCE` to an existing directory to save the named
Editor captures. Run the **GPU optical FFT matches the independent binary64
DFT** case with `LUDUS_WAVE_FFT_REPLAY` set to a fresh CSV path, then generate
the offline diagnostic image and numeric report.

```bash
python3 tests/sdk_consumer/wave_fft/replay.py fields.csv phase.svg errors.json
```

The diagnostic uses cyclic hue for phase and a common amplitude scale across
panels. Unresolved cells are gray. The script checks the wrapped differences
at sample `(1,0)` after deliberate phase-sign reversal and transposition of
the single mode. Both edits retain the power while changing the phase. The
numeric checks determine acceptance.

![Native Metal and CPU FFT phase replay with direct DFT and injected faults](images/optical-fft-phase-replay.svg)

On Apple M5 Metal (macOS 26.6, Clang 23.1.3), the direct near-null amplitude was about
`1.13e-9`, below the `1.12e-3` phase floor. The signed component and power
errors below use the direct DFT as the reference.

| Receiver control | Backend | Real error | Imaginary error | Power error |
| --- | --- | ---: | ---: | ---: |
| Near null | CPU | -2.28e-17 | -9.45e-17 | +1.53e-25 |
| Near null | Metal | +6.56e-9 | -2.22e-9 | +3.78e-17 |
| Constructive | CPU | -2.08e-17 | -9.37e-17 | +3.31e-19 |
| Constructive | Metal | +2.51e-9 | -1.45e-9 | -6.30e-12 |

The phase faults measured `-0.6872234 rad` for sign reversal and
`-2.7488936 rad` for the axis swap at `(1,0)`. The Metal aperture result
differed from the direct DFT by `(-1.77e-7, +2.18e-7)` in the complex field
and `-3.14e-7` in power. The detached Metal capture reproduced that field
to the capture's tolerance using installed SDK revision `38be182fb`.
The displaced screen gave `(1,0)` and power
`1`. The qualification dispatch readbacks took about 11 ms for the grid suite
and 18 ms for the aperture on this run, including host polling and copy.

The Fourier transform and transfer pipeline follow the terminology of
[Moreland and Angel, *The FFT on a GPU*, §§2–4](https://www.kennethmoreland.com/fftgpu/fftgpu.pdf).
The near-null checks draw on
[Darulova and Kuncak, *Trustworthy Numerical Computation in Scala*, §§1–2](https://lara.epfl.ch/~kuncak/papers/DarulovaKuncak11TrustworthyNumericalComputationinScala.pdf).
The diagnostic uses phase coloring from
[Poelke and Polthier, *Domain Coloring of Complex Functions*, §3](https://www.mi.fu-berlin.de/en/math/groups/ag-geom/publications/db/ieee_article_old_low_v3_1.pdf).

## UTD edge diffraction connections

Set `WT_OPTICAL_CONNECTION` to `1` to replace the angular-spectrum lattice with the paper's
UTD-based free-space diffraction (Section 5.2.2). A finite light connection from
source `S` to receiver `R`, of length `r`, then has the field, relative to the
unobstructed free-space field `exp(-i*k*r)/r`,

```text
u(R) = U_ballistic + sum over diffracting edges e of u_e(R)
u_e(R) = -exp(-i*pi/4) * r / (s' + s) * [c+ G(k*L*a+) + c- G(k*L*a-)] / (2*n*sqrt(2*pi))
         * exp(-i*k*(s' + s - r))
```

`U_ballistic` is one when the straight segment is clear and zero when it is
blocked, using the same fixed-mip coverage as ordinary visibility. Each edge
contributes at its diffraction point `Q`, where incident and diffracted rays make
equal angles with the edge (Keller's law), with `s' = |Q - S|` and `s = |R - Q|`.
The bracket is the incident shadow-boundary half of Kouyoumjian and Pathak's wedge
coefficient for exterior wedge angle `n*pi`, with their distance parameter
`L = s*s'*sin^2(beta0)/(s + s')`. `G(X) = F(X)/sqrt(X)` is their transition
function divided by `sqrt(X)`. Each `c` is `cot((pi ± beta)/(2n))*sqrt(a)`, which
stays finite at the shadow boundary, so the edge supplies exactly minus half the
ballistic field there. The total is continuous, and the power is one quarter on
the boundary of a straight edge. Distinct light samples add powers; the edges of
one connection add fields before squaring, so slit and aperture fringes interfere.

The operator treats every opaque edge as an absorbing (Kirchhoff) edge. Ludus
surfaces scatter through their classical BSDFs, so there is no coherent reflected
field for the coefficient's reflection-boundary terms to complete. Both
polarizations then share the same coefficient, and near the shadow boundary the
result reduces to Fresnel knife-edge diffraction. Edges are admitted per
connection:

- Edges come from the triangles that the connection's envelope cone gathers in
  each interaction region. That is the same cone as the lattice operator's. A
  diffraction point must lie inside its region and inside the cone at the point's
  own depth. Diffraction from farther edges is omitted. Near the light the cone is
  narrower than the earlier cylinder (`3*w0` against `4.24*w0` at the light), so
  edges between those radii there no longer diffract. Near the receiver it is wider
  and admits edges up to `6*w0` off the axis.
- Triangles share an edge when their corner positions are bit-for-bit equal. One
  face makes a thin half-plane (`n = 2`), and two faces make a wedge whose exterior
  is the angular sector holding the source. An edge with three or more faces is not
  diffracted. Faces that are transparent at the diffraction point do not bound the
  edge.
- The receiver must lie in the same exterior. The edge must be a silhouette seen
  from the source or the receiver, with exactly one face front-facing. Flat edges
  between coplanar triangles and concave edges therefore never diffract.
- The diffraction point must lie strictly inside the edge segment. Diffraction by
  edge endpoints (corner diffraction) is omitted.
- The incident ray `S` to `Q` and the diffracted ray `Q` to `R` must both be clear,
  ignoring the edge's own faces.
- With `WT_OPTICAL_CONNECTION` `1`, each connection takes at most one diffraction;
  `3` adds chains of edges in successive regions
  ([multiple edge diffraction](#multiple-edge-diffraction)). Edges inside the
  endpoints' escape distances, or inside spans that the region walk skips past
  grazing geometry, do not diffract.

The GPU evaluates the same formula in binary32. The path difference `s' + s - r`
is computed from the unfolded geometry as `2*rho*rho'*(1 + cos(phi - phi'))/(s' + s + r)`,
so its relative error stays near binary32 precision. At visible wavelengths and
metre-scale distances from the shadow boundary, an absolute phase error of about
`k * 1e-7 m` remains. Fringes between several distant edges are therefore
qualified at the 5 mm design wavelength, and near the shadow boundary at 550 nm.
The same input admission, region capacity and propagation limits apply as for
the lattice operator.

Evidence for the UTD connection, on an Apple M5 with Metal:

- `wave_edge_diffraction_tests.cpp` (`[wave-cone]`) checks that the envelope cone's
  growth changes UTD connections measurably. At 5 mm over 1.5 m, a knife edge
  0.165 m off the axis, 80% of the way to the receiver, lies inside the cone
  (radius 0.187 m) and outside the earlier cylinder (0.147 m). It diffracts and
  changes the power by more than 0.02, matching the synthetic edge's UTD field
  within `1e-12`. An edge 0.135 m off the axis, 20% of the way, lies outside the
  cone (0.124 m) and inside the cylinder. Its connection is exactly the ballistic
  field, where the cylinder's would have differed by more than 0.02.
- `wave_edge_diffraction_tests.cpp` (`[wave-utd]`, CPU only) checks the transition
  function against an independent quadrature (within `1e-8`). It checks the knife
  edge against Fresnel–Kirchhoff diffraction: within 1.5% of the power from 3.5
  Fresnel units inside the shadow to 1.2 units into the lit side, and one quarter on
  the boundary. It checks a right-angle wedge for continuity and reciprocity across
  its shadow boundary, the admission rules, and the double-slit scene against the
  Fresnel–Kirchhoff two-slit pattern (within 0.01 of the unobstructed power, with
  25 mm fringes). It also checks a blocked diffracted ray.
- `wave_tracing_parity_tests.cpp` (`[wave-utd][parity]`) runs the production kernel
  on the GPU for the double slit and the wedge at 5 mm, and for a knife edge at
  550 nm. Its largest field-component differences from the float64 oracle are
  `2.3e-6` and `6.7e-5`; the test admits `5e-4`.
- The `[wave-utd]` raw-AOV case of `reference_compute_tests.cpp` meets the same CPU
  oracle and GPU compute bounds as the lattice operator's optical case.
- `wave_scene_graph_tests.cpp` cooks the template with `WT_OPTICAL_CONNECTION` `1` and
  renders the open, blocked and half-screen Worlds. On the half screen it checks
  transmission between 0.15 and 0.25 on the shadowed side and between 0.25 and 0.4
  on the lit side.
- On staircase2 (33,447 triangles, 64 × 32, 16 spp, 3 vertices, 550 nm), UTD CPU and
  GPU captures differ by RGB RMSE 0.0167. In the same build, the lattice operator
  differs by 0.0167. In both, one pixel takes a different surface-path branch in
  float32 (one closest query more on the CPU). Without that pixel the RMSE is
  0.00128 for UTD and 0.00110 for the lattice, with largest component differences
  of 0.032. The two operators' mean radiances differ by 0.006%.

### Analytic validation of the UTD operator

The [diffraction reference scenes](../architecture/scene-source-format.md#diffraction-reference-scenes)
fix the geometry of these comparisons (issue #1612). The comparison itself is frozen
as follows:

- **Wavelength.** The scenes' 5 mm design wavelength. The knife-edge scene is also
  checked at 550 nm. Fields depend only on `k*rho` and the angles, so other
  wavelengths are the same comparisons at scaled distances.
- **Boundary conditions.** The faces are perfect conductors. The scalar operator keeps
  only the incident shadow-boundary terms, and these are the same for both
  polarizations. It therefore equals the mean of the soft (Dirichlet) and hard
  (Neumann) solutions. In that mean, the reflected geometric-optics waves and the
  reflection-boundary terms cancel exactly. Each reference is evaluated for both
  conductors, and the operator is compared with their mean.
- **Illumination.** A unit plane wave, or the fixtures' point source, with the field
  taken relative to the incident field at the receiver. For the knife edge, a
  directional light gives illumination matched to Sommerfeld's plane-wave solution.
  For the wedge, the fixture's source at (−0.5, 0, 0.5) m is used, with virtual
  receivers on an arc about the edge.
- **References.** All are original test code with no production code in common
  (`wave_diffraction_reference.h`):
  - Sommerfeld's exact half-plane solution, following Mielenz's 2003 comparison of
    half-plane theories (Appendix A).
  - Kouyoumjian and Pathak's conducting-wedge coefficient (Eq. 25), written in its
    four-cotangent textbook form and including the reflected waves.
  - The right-angle wedge's exact eigenfunction series (Macdonald's solution, as
    collected by Bowman, Senior and Uslenghi, Chapter 6). Bessel functions come from
    Schläfli's integral.
  - Fresnel integrals use the Simpson quadrature of `wave_fresnel_reference.h`.

Limitations:

- No coherent reflected field. The operator cannot reproduce either conductor on its
  own. On the reflection boundary, each conductor differs from the operator by half
  of its reflected wave (0.36 at the 0.5 m arc).
- Silhouette edges only. An edge diffracts only when the source or the receiver sees
  it as a silhouette. When both faces of a convex wedge are front-facing from both
  ends, the operator drops the smooth incident terms. For the right-angle wedge lit
  from 3π/4, with receivers between π/2 and π, these terms reach 0.021 of the field at
  10 wavelengths.
- Asymptotic accuracy. UTD is the high-frequency asymptote of the exact wedge
  solution. The difference falls roughly as `1/(k*rho)`.
- Reflection boundaries at the coefficient level. Receivers on the reflection
  boundary are checked against the edge field directly. Whole connections cannot
  reach them, because the connection envelope excludes edges far from the straight
  connection.

Evidence on an Apple M5 with Metal. `wave_edge_diffraction_tests.cpp`
(`[wave-analytic]`) holds the CPU oracle:

| Comparison | Reference | CPU oracle (binary64) | Bound |
| --- | --- | --- | --- |
| Half-plane, plane wave at normal, tilted and edge-oblique incidence; 24 receivers on a 10 λ circle | Sommerfeld (mean of soft and hard) | below 1e-10 | `1e-7` |
| Knife-edge scene, directional light, wall at z = −1 (±10 cm at 5 mm, ±2 mm at 550 nm) | Sommerfeld | 7e-10 | `1e-7` |
| Right-angle wedge, fixture point source, 40 receivers on a 0.5 m arc plus both boundaries | Kouyoumjian–Pathak mean | 6e-10 | `1e-7` |
| Reflection boundary (3π/4) and incident boundary (5π/4), ±1e-7 rad | continuity of soft, hard and operator fields | jumps 3.7e-5, 3.6e-5 and 1.5e-6 | `2e-4` |
| Right-angle wedge, plane wave, 36 receivers at 5, 10 and 20 λ | exact eigenfunction series | 4.3e-4, 2.1e-4, 9.7e-5 (decreasing) | `6e-4`, `3e-4`, `1.5e-4` |
| The series for n = 2 | Sommerfeld, soft and hard | 7.6e-9 | `1e-6` |
| Wedge lit on both faces (declared omission) | Kouyoumjian–Pathak mean | 0.021 | between 0.01 and 0.025 |
| Double slit near the axis (existing case) | Fresnel–Kirchhoff two-slit pattern | within 0.01 of the power | `0.01` |

The GPU path is checked by `wave_tracing_parity_tests.cpp` (`[wave-analytic][parity]`).
Its edge-field mode runs `EvaluateUtdIncidentEdgeField` on the GPU, and its scene
modes run whole UTD connections. Both GPU and CPU-oracle fields come from the same
binary32 inputs and are compared with the same references:

| GPU comparison (16 cases each) | Largest GPU difference | Bound |
| --- | --- | --- |
| Half-plane, normal plane wave, 10 λ circle (Sommerfeld) | 5.0e-7 | `5e-4` |
| Half-plane, plane wave oblique to the screen and edge (Sommerfeld) | 3.0e-7 | `5e-4` |
| Wedge point source on the 0.5 m arc, including ±1e-4 rad at both boundaries (Kouyoumjian–Pathak mean) | 3.2e-6 | `5e-4` |
| Wedge plane wave at 10 λ (Kouyoumjian–Pathak mean; exact series) | 8.7e-7 | `5e-4`; series `8e-4` |
| Knife-edge scene, directional light, 5 mm and 550 nm (Sommerfeld) | 1.7e-6 and 7.3e-5 | `5e-4` |
| Wedge scene, directional light across the incident boundary (Kouyoumjian–Pathak mean) | 1.3e-6 | `5e-4` |
| Double-slit scene, ±5 cm about the axis (Fresnel–Kirchhoff power; mirror symmetry) | 0.0046 power | `0.01`; symmetry `1e-4` |

The `5e-4` GPU bound is the operator's existing CPU-oracle parity budget for binary32
geometry and phases. In every case the CPU oracle meets the reference within `1e-7`.

## Multiple edge diffraction

Set `WT_OPTICAL_CONNECTION` to `3`, or `ReferenceOpticalConnection::UtdMultipleEdgeDiffraction`
for a reference capture, to diffract a connection at several edges in a row (issue #2579).
This is the case shown in the paper's Figure 3 (Section 5.1), where light diffracts over the
slits and then over the reflectors. The operator keeps every term of
[UTD edge diffraction](#utd-edge-diffraction-connections) and adds, coherently, the field of
every chain of two or three edges. Each edge of a chain lies in a later interaction region of
the same leg than the edge before it. This follows Section 4.2's chained region operators
(Eq. 9): an edge in region `j` joins the source, or the previous edge, to an edge in a later
region, or to the receiver. A receiver behind two screens, each of which blocks the other's
single-diffraction path, gets no field from operator `1`. It gets the double-diffraction
field from operator `3`.

```text
u(R) = u_UTD(R) + sum over chains (e_1, ..., e_m), m = 2 or 3, of u_chain(R)
u_chain(R) = (r / s_0) * [prod_j C_j + sum_j sigma_j] * prod_j 1/sqrt((1 + kappa1_j s_j)(1 + kappa2_j s_j))
             * exp(-i*k*(s_0 + s_1 + ... + s_m - r))
```

- **Diffraction points.** The points `Q_j` on the edges are found jointly. They are the
  stationary point of the path length `|Q_1 - S| + |Q_2 - Q_1| + ... + |R - Q_m|`, which
  is Keller's law at every edge. The path length is convex in the points' coordinates
  along their edge lines, so Newton's method converges from the points nearest the
  source-receiver line. The Hessian is tridiagonal. The method stops when a step moves
  every point by less than `LUDUS_WAVE_UTD_CHAIN_STEP_WAVELENGTHS` (1/16) wavelengths or
  the connection's coordinate roundoff, after at most
  `LUDUS_WAVE_UTD_CHAIN_NEWTON_STEPS` (16) steps. A chain that does not converge, or whose
  points fall outside their segments, contributes nothing.
- **Edge coefficients.** `C_j` is the operator's incident shadow-boundary coefficient
  for edge `j`, with `s_j` the distance from `Q_j` to the next point (or to `R`).
- **Incident wave at each edge.** Edge `j` sees the astigmatic wave that edge `j - 1`
  diffracts, or the spherical wave of the source. That wave has one caustic on the
  previous edge (curvature `1/s_{j-1}` across its Keller cone) and one at the previous
  incident caustic in the edge-fixed plane (curvature `kappa_e/(1 + kappa_e s_{j-1})`).
  Its principal curvatures are `kappa1_j` and `kappa2_j`, and `kappa_e` is its curvature in
  the plane that holds the incident ray and edge `j`. Kouyoumjian and Pathak's general
  distance parameter `L_j = s_j sin^2(beta_j)(1 + kappa_e s_j)/((1 + kappa1_j s_j)(1 + kappa2_j s_j))`
  then enters `C_j`, and their straight-edge spreading reduces to the last product above.
  Curvatures rather than radii keep a plane wave finite.
- **Slope diffraction.** The field that edge `j` diffracts varies across edge `j + 1`.
  Each adjacent pair therefore adds
  `sigma_j = -(s_j/(i*k)) (dC_j/d delta)(dC_{j+1}/d delta) * prod_{other} C`. Here `delta`
  displaces `Q_{j+1}` across the ray and the edge. This is the next term of the
  edge-endpoint expansion of the half-line integral at edge `j + 1`. The derivative of
  each incident term is analytic. Its cotangent factor takes a Taylor series within
  `LUDUS_WAVE_UTD_SLOPE_SERIES_LIMIT` (0.125 rad) of the shadow boundary, where the direct
  form cancels. Slope diffraction cuts the error against the double Fresnel integral
  from 2.6% to 0.23% in the two-screen double shadow.
- **Admission.** Every point must lie inside the envelope cone at its depth, with depths
  increasing along the chain. Every face that an edge needs must be covered at its point,
  as for single edges. Each edge must diffract its neighbours as an exterior silhouette,
  which rejects flat edges. The incident ray, the rays between points and the final ray
  must be clear. Each ray between two points is tested in two halves, so that each half
  ignores the faces of the edge it touches. Distant sources take a plane wave at the
  first edge, and relayed legs test their outer rays within the leg, as single edges do.

**Limits and failure.** At most `LUDUS_WAVE_UTD_MAX_CHAIN_EDGES` (3) edges diffract in a row.
The limit applies to each leg, which may hold at most `LUDUS_WAVE_UTD_CHAIN_CANDIDATES` (8)
candidate edges: manifold, not flat, and crossing the envelope within their region's slab.
An edge that continues through several regions counts once. A leg with more candidates,
or with candidates in more than three successive regions, fails with `CapacityExceeded`
(GPU `WaveQuery::Capacity`). Reference captures then record `OpticalRegionCapacity`, and
the template records `WaveCapacity`. Both messages name the repair: select single-edge UTD,
or narrow the beam by reducing the wavelength. No chain is truncated silently: a receiver
that needs more edges than the operator models is reported, not darkened. The single-edge
field stays exactly the one-edge case; a connection with one screen returns the operator-`1`
field bit for bit.

Declared departures:

- **Overlapping transition regions.** The cascade treats the wave that one edge diffracts
  as a ray field at the next edge. When the next edge lies in the previous edge's
  transition region, near the shadow boundary of the source's ray, the transition terms
  of the uniform multiple-edge solutions are omitted. Those solutions are J. B. Andersen,
  [UTD multiple-edge transition zone diffraction](https://doi.org/10.1109/8.596898), IEEE
  Transactions on Antennas and Propagation 45(7), 1093–1097 (1997), and C. Tzaras and
  S. R. Saunders,
  [An improved heuristic UTD solution for multiple-edge transition zone diffraction](https://doi.org/10.1109/8.982446),
  IEEE Transactions on Antennas and Propagation 49(12), 1678–1682 (2001).
  A fixture with the second edge 1 mm above that ray (Fresnel number 0.4) differs from
  the double Fresnel integral by up to 9.7%. A test freezes that error rather than
  fixing it.
- **Chains within one leg.** Within a glass relay, edges chain within one leg, and the
  legs still combine by single diffraction.
- **No same-region chains.** Edges that diffract into each other inside one region, such
  as the two edges of one slit, are not chained.
- **No corner diffraction.** Corner diffraction is omitted, as for single edges.

References: Steinberg and Pharr's Sections 4.2, 5.1 and 5.2.2. Kouyoumjian and Pathak (1974)
for the coefficient, its general distance parameter and the straight-edge caustic. Joseph B.
Keller, [Geometrical Theory of Diffraction](https://doi.org/10.1364/JOSA.52.000116), Journal of
the Optical Society of America 52(2), 116–130 (1962), for the generalized Fermat principle of
multiply diffracted rays. Lewis E. Vogler,
[An attenuation function for multiple knife-edge diffraction](https://doi.org/10.1029/RS017i006p01541),
Radio Science 17(6), 1541–1546 (1982), for the multiple knife-edge integral and its
evaluation on rotated contours, which the test reference uses. The implementation is
original.

Evidence on an Apple M5 with Metal. `wave_multiple_diffraction_tests.cpp`
(`[wave-utd-multiple]`, CPU oracle) compares chains with the paraxial n-fold Fresnel
integrals of `wave_knife_edge_reference.h`. That reference shares no code with the
operator. It integrates free coordinates analytically and evaluates the rest on contours
rotated by π/4 with Simpson quadrature, and it reduces to Fresnel's single edge within
`2e-5`. The fixtures use screens 1 m apart at 25 µm wavelength, with edge angles below
0.03 rad, so the paraxial reference is accurate well below the bounds:

| CPU comparison | Largest relative field error | Bound |
| --- | --- | --- |
| Two equal knife edges, receiver on the axis (single diffraction gives exactly 0; chain power 5e-5) | 0.0023 | `0.005` |
| Two-edge chain alone in the double shadow, edges at 12.5 and 20 mm, 4 receivers each | 0.023 | `0.035` |
| Two-screen scene, 37 receivers from the double shadow into the lit region, equal edges and a 2 mm/16 mm pair | 0.013 | `0.02` |
| Three screens (11, 15, 11 mm), receiver on the axis, triple Fresnel integral | 0.021 | `0.03` |
| Plane wave over two edges (rising 12.5 mm per metre) | 0.0089 | `0.015` |
| Second edge in the first edge's transition region (declared departure) | 0.097 | `0.12` |

Further CPU checks: the scene field equals the single-edge field plus the chain field
within `1e-12`. One screen reproduces operator `1` exactly. Four screens, or nine
candidate edges, report `CapacityExceeded`; the single-edge operator accepts both.

The GPU evaluates the same cascade in binary32: Newton solve, curvatures, coefficients,
slope terms, coverage and segment tests. Transport and accumulation stay on the GPU
(`AddUtdChainSequenceField` in `wave_edge_diffraction.slang`). The candidate table holds
each edge's face triangles and packed corners (three words per edge), and the edge is
rebuilt where it is used, so the per-thread table stays small. GPU evidence:

- `wave_tracing_parity_tests.cpp` (`[wave-utd-multiple][parity]`) runs whole connections
  on the GPU past two knife edges (0.15 m at 1 and 2 m) and three (0.13, 0.18 and 0.13 m)
  at the 5 mm design wavelength. Each sweep has 16 cases, from the double shadow into
  the lit region. Against the float64 oracle on the same binary32 inputs, the largest
  difference is `8.4e-6` relative to the field (`3.8e-6` absolute). The test admits
  `2e-3` relative plus `2e-6`, besides the operators' shared `5e-4` absolute bound. The
  relayed mirror and glass-slab sweeps also run the new operator, with one edge per leg.
- `reference_compute_tests.cpp` (`[wave-utd-multiple]`) checks the raw AOVs of a
  multiple-edge reference capture against the CPU oracle, with the same bounds as the
  single-edge UTD case.
- `wave_scene_graph_tests.cpp` cooks the template with `WT_OPTICAL_CONNECTION` `3`:
  - The open, blocked and half-screen Worlds meet the single-edge bounds.
  - Behind two half screens (edges 0.5 mm past the axis, at z = 2.6 and 1.8 m between
    the light at 3 m and the receiver at 1 m), the single-edge cook transmits exactly
    zero. The chained cook transmits `1.0e-3` to `3.0e-3` of the unobstructed power.
    The double Fresnel integral gives `6.8e-4` to `3.6e-3` over that receiver span
    and 380–780 nm; the test admits `5e-4` to `5e-3`.
  - Cooked with `WT_BIDIRECTIONAL` `1`, the double-shadow transmission matches the
    camera-subpath cook within `1e-6`, and the lit corner's bidirectional estimate agrees
    with the camera-subpath estimate within four standard errors, for a lamp and a
    directional light (`[wave-utd-multiple][wave-bidirectional]`).

**Kernel size.** `WT_OPTICAL_CONNECTION` `3` with `WT_BIDIRECTIONAL` `1` was not compiled
at first: its merged ray kernel exceeded the runtime package's 2 MiB artifact limit, and
out-of-line helpers made Metal graph kernels nondeterministic (PR #2460), so the
combination reported `WaveOperatorSettings`. The template now cooks
[one kernel per ray program](render-graph-authoring.md#link-one-kernel-per-ray-program), where that combination's
largest kernel fits, and it compiles and traces light subpaths with the chained operator
([issue 2283](https://github.com/The-Ludus-Project/Ludus/issues/2283)). Its current
per-program sizes are in that section. The merged ray kernel's sizes in bytes when the
operator was added (SPIR-V cooked from a scratch copy, since Linux cooks `spirv`; Metal
from the Mac cook), against origin/develop:

| Cook | SPIR-V (develop) | SPIR-V (this change) | Metal (develop) | Metal (this change) |
| --- | --- | --- | --- | --- |
| Default (`0`, lattice) | 1,309,180 | 1,309,544 | 819,491 | 819,633 |
| `1` (UTD) | 1,407,616 | 1,427,872 | 894,231 | 908,095 |
| `2` (Fraunhofer) | 1,367,752 | 1,368,164 | 866,008 | 866,197 |
| `3` (multiple-edge UTD) | — | 1,587,552 | — | 1,009,205 |
| `WT_BIDIRECTIONAL` `1` | 1,902,684 | 1,903,164 | 1,209,225 | 1,209,437 |
| `WT_BIDIRECTIONAL` `1`, `1` (UTD) | 2,039,328 | 2,066,304 | 1,311,099 | 1,329,402 |
| `WT_BIDIRECTIONAL` `1`, `2` (Fraunhofer) | 1,986,232 | 1,986,776 | 1,273,103 | 1,273,311 |
| `WT_BIDIRECTIONAL` `1`, `3` (then gated, reporting `WaveOperatorSettings`) | — | 1,487,472 | — | 941,815 |

The limit is 2,097,152 bytes. Ungated, the bidirectional multiple-edge cook exceeded it.
The UTD cook grows by about 20 KB, because the shared edge driver carries the candidate
bookkeeping. The largest shipped combination, bidirectional UTD, kept 30,848 bytes of
headroom in the merged kernel. The table records the merged kernels of that change;
[Link one kernel per ray program](render-graph-authoring.md#link-one-kernel-per-ray-program) gives the current
per-program sizes.

## Fraunhofer edge diffraction connections

Set `WT_OPTICAL_CONNECTION` to `2` to replace the angular-spectrum lattice with the
paper's Fraunhofer edge-based free-space diffraction (Section 5.2.2), which follows
Steinberg et al.'s free-space diffraction BSDF. The connection keeps the lattice
operator's Gaussian mode. For a receiver on the axis at `z = L`, a point at depth
`z` and transverse position `rho` couples through the kernel
`exp(-beta(z)*rho*rho/2)`, the mode at that depth followed by Fresnel propagation to
the receiver:

```text
beta(z) = 1/(Sigma + i*z/k) - i*k/(L - z)
u(R)    = U_ballistic + sum over boundary edges e of
          (1/(2*pi)) * integral along e of exp(-beta(z)*rho*rho/2) * dot(rho, m)/dot(rho, rho) ds
```

`U_ballistic` is the same binary straight-ray term as the UTD connection. The
obstacle is the union of the interaction region's triangles projected along the
connection axis, and `m` is the unit normal of a projected edge, pointing away from
the obstacle. For a thin screen at one depth, the divergence theorem makes this
exact: Kirchhoff's obstacle integral of the Gaussian kernel equals the ballistic
step plus this boundary-diffraction wave (the Maggi–Rubinowicz decomposition).
Each edge diffracts exactly half the ballistic field where it crosses the axis, so
the field is continuous across shadow boundaries. A straight knife edge gives one
quarter of the power on its boundary.

The edge integral is the paper's Fraunhofer edge-diffracted wave (Steinberg et al.,
Eqs. 22, 23, 26 and 27). Each edge is cut into segments. On each segment the kernel's
amplitude is linear between its ends and its phase is linear, the Fraunhofer
approximation. The segment then integrates in closed form to
`exp(i*phi_mid)*(mean*sinc(x) - i*change*(cos(x) - sinc(x))/(2*x))`, where `x` is
half the phase change along the segment. That closed form is multiplied by the exact
segment average of `dot(rho, m)/dot(rho, rho)`, the angle the segment subtends at
the axis divided by its length. Segments start at `0.2/sqrt(|beta|)` at the edge's
stationary point, its closest point to the axis. They lengthen by a tenth of their
distance from that point, with at most 160 segments on each side. Edges are clipped
to the envelope cone's radius at the edge's deeper end, its largest along the edge.

This connection departs from the BSDF paper in two ways:

- **Coherent sum instead of the clamped term.** The paper renders a clamped
  diffracted term (its Eqs. 28–30) that removes each edge wave's central lobe. A
  point-to-point connection always observes inside the beam's central lobe, so that
  term removes nearly all of the diffraction. In a prototype of the knife edge, at
  one Fresnel unit into the shadow, the clamped term carried 12% of the Kirchhoff
  power with 16 segments and 0.5% with 79. The connection instead adds the
  unclamped edge waves coherently to the ballistic term.
- **Exact segment weights.** The paper evaluates `dot(m, xi)/dot(xi, xi)` at a point
  of each edge. The connection uses the segment average instead, because the point
  value diverges as an edge approaches the axis.

Edges are admitted per connection:

- Triangles share an edge when their corner positions are bit-for-bit equal, and
  each shared edge is evaluated once. An edge with three or more faces is skipped.
- A segment bounds the obstacle when the edge's own faces cover exactly one side
  of it. Coverage is tested at the segment midpoint, with fixed-mip texture and
  vertex alpha. The open side must also be uncovered by every projected triangle
  in the region, sampled 1/64 of the segment length away (at least the
  connection's rounding guard). Interior and flat edges therefore cancel, and back
  faces bound the obstacle just as front faces do. Partly covered edges diffract
  only along their open parts. Polygon corners are included.
- Each point uses the kernel at its own depth. Edges with an end outside the
  connection, or inside the endpoints' escape distances, are skipped.
- Single diffraction. The source must see an edge's stationary point up to the
  region's near plane, and the receiver must see it past the far plane, ignoring the
  edge's faces. Otherwise the whole edge is dropped. Edges of different regions
  add coherently. One edge's wave is never diffracted by another edge.
- The screen is absorbing (Kirchhoff). Section 5.2.2 notes that Fraunhofer
  diffraction ignores wedge geometry and boundary conditions; use the UTD
  connection for wedges. Coincident edges of separate meshes that do not share
  corners may be counted twice. Alpha-tested holes inside a triangle are not edges.

The GPU evaluates the same segments in binary32. Edge-phase magnitudes stay near
`9*L/(L - z)` radians, so the phase error is roughly `1e-7` of that.
The same input admission, region capacity and propagation limits apply as for the
lattice operator. Too many segments report a propagation capacity failure.

Evidence for the Fraunhofer connection, on an Apple M5 with Metal:

- `wave_fraunhofer_diffraction_tests.cpp` (`[wave-fraunhofer]`, CPU only) compares
  the operator with the Kirchhoff area integral of the same Gaussian beam, evaluated
  by separable Simpson quadrature with no shared code. The cases are a knife-edge
  sweep across its shadow boundary (exactly one half on the boundary), five
  rectangles with corners (blocking and clearing the axis), and the knife-edge and
  double-slit screens as scene connections. The largest field-component difference
  is 0.0018; the test admits 0.003. A screen wound the other way agrees to `1e-12`.
  The test also checks the rejection of depths outside the connection and of an
  invalid beam.
- `wave_tracing_parity_tests.cpp` (`[wave-fraunhofer][parity]`) runs the production
  kernel on the GPU for the double slit and the wedge at 5 mm, and for a knife edge
  at 550 nm. Its largest field-component differences from the float64 oracle are
  `1.2e-7`, `1.0e-7` and `5.5e-8`; the test admits `5e-4`.
- The `[wave-fraunhofer]` raw-AOV case of `reference_compute_tests.cpp` meets the
  same CPU oracle and GPU compute bounds as the lattice operator's optical case.
- `wave_scene_graph_tests.cpp` cooks the template with `WT_OPTICAL_CONNECTION` `2`
  and renders the open, blocked and half-screen Worlds. On the half screen,
  transmission is 0.203 to 0.245 on the shadowed side and 0.255 to 0.305 on the lit
  side, inside the same bounds as the UTD case.
- On staircase2 (64 × 32, 16 spp, 3 vertices, 550 nm), the Fraunhofer CPU and GPU
  captures differ by RGB RMSE 0.0167, with the same float32 path-branch pixel as the
  other operators. Without that pixel the RMSE is 0.00125, with a largest component
  difference of 0.032. The mean radiance differs from the lattice operator's by
  0.008%.

## Relayed connections through glass

Steinberg and Pharr's region-to-region operator `T` (Section 4.2) generalizes the
BSDF, and Section 5.2 applies it at every interaction. Section 3 admits materials
whose scattering is specified in expectation by a statistically stationary process,
over a region large compared with its correlation length. A smooth Fresnel
interface carries the incident field on as reflected and transmitted fields. A rough
statistical surface scatters incoherently in expectation, and its classical BSDF is
that expectation, the point limit of `T`. The profile therefore admits two classes of
interaction:

- **Coherent relays.** Glass events, the delta reflection and transmission of the
  `Dielectric` and `ThinDielectric` models, relay a connection. These are the only
  delta lobes of the standard materials.
- **Incoherent scattering.** Diffuse, rough conductor, their Mix, metallic-roughness,
  coated diffuse (a thin layer), project BRDF and closure-program materials scatter
  through their classical BSDFs. Each one squares the field it receives, as before.

No light sample reaches a delta direction, so a path that leaves a rough vertex (or
the camera) through glass events reaches finite emitters only by hitting them. Such
a hit keeps full weight. Its field is the light's connection relayed back through
the glass events to that vertex, divided by the unobstructed field of the same chain:

```text
L_relayed = T_path * L_e * |u_chain|^2
```

`T_path` is the path's classical throughput, including each glass event's Fresnel
weight and the radiance scaling of refraction. `u_chain` is the field ratio that the
selected operator evaluates along the chain of straight legs. The legs run from the
emitter, through the glass events in reverse, to the receiver:

- Each leg of geometric length `l` in a medium of index `n` propagates paraxially as
  `l/n` in vacuum at the vacuum wavelength (its reduced length). One Gaussian mode
  with `Sigma = L/k` spans the chain, where `L` is the sum of the reduced lengths.
  So does its envelope cone, as a function of reduced depth. On a leg of index `n`
  the cone's radius grows by `tan(alpha)/n` per metre of geometric length, and the
  edge operators' virtual connection sees the same cone at apparent depth.
  Reflections and normal incidence keep transverse coordinates. Oblique refraction
  magnifies them anamorphically, which makes the mode astigmatic: see
  [astigmatic relays](#astigmatic-relays).
- The lattice carries its field across the legs. Its transverse frame is mirrored by
  each reflection, a Householder transform about the difference of the two
  directions that reverses the handedness, and rotated by each transmission. Each
  region is projected onto the midpoint of its slab in reduced depth, as the
  unfolded straight connection would project it.
- The edge operators evaluate each leg as the virtual straight connection that a
  paraxial observer in its medium sees. The source and receiver sit at apparent
  depths, `n` times their reduced distances along the leg, with wavenumber `n*k`.
  This connection has the reduced chain's Gaussian kernel. Each leg visits only its
  own interaction regions, and diffracted rays are tested for clearance only within
  their leg. Legs combine by single diffraction: the product of the legs' ballistic
  fields, plus each leg's diffracted field times the other legs' ballistic fields.
- A mirror reflection is an isometry, so a relay through it equals the straight
  connection to the light's mirror image.

A glass event infers the medium on each of its sides by the dielectric's own
convention. A solid dielectric fills the viewer's side when the viewer is behind its
front face, a reflection stays on that side and a transmission crosses it. A thin
dielectric has air on both sides. Legs shorter than twice the endpoint escape
propagate without interaction regions, because the camera path traced them clear.
Interfaces near the ends of a leg are escaped, as endpoint surfaces are.

The profile rejects the rest explicitly with `WaveInterface`
(`ReferenceFailure::OpticalInterface` in reference captures):

- a leg that two glass events infer differently, such as touching or nested glass of
  different indices;
- a chain of more than eight glass events (`LUDUS_WAVE_CONNECTION_LEGS` is nine).

The region, propagation and wavelength limits of the selected operator apply to the
whole chain, with its 64 regions shared by all legs. The relay has these
limitations:

- Coherence ends at every rough vertex. Its scattered field is not relayed further.
- Interfaces are locally planar and unbounded. The focusing of curved glass and
  diffraction by the edges of a glass pane are not modelled, so a pane's rim casts a
  ray-optical boundary.
- Other glass that a leg's envelope gathers obstructs like opaque geometry. Only the
  chain's own events transmit.
- Point and spot lights are not relayed through glass. Their delta positions cannot
  be hit, so light from them that is refracted or reflected by glass (caustics) is
  absent. Relays reach emissive meshes and the environment, whose
  [distant connection](#distant-and-environment-emission) starts beyond the last glass
  event.
- The interface coefficient's magnitude stays in the classical throughput, and its
  uniform phase cancels in `u_chain`. With `WT_POLARIZATION` `1` each glass event's
  [Mueller matrix](#polarimetric-wave-tracing) scatters the path's Stokes covector.
  Thin-film interference and the phase of a slab's internal reflections are not
  modelled.

Evidence for relayed connections, on an Apple M5 with Metal:

- `wave_relay_tests.cpp` (`[wave-relay]`, CPU only) checks the transported frames
  and the media inference, including the rejection of touching glass and of a
  chain that is too long. A mirror relay equals the straight connection to the
  light's mirror image within `1e-9`, for all three operators. The fixture is a slit
  whose two edges lie on opposite legs, and its power differs from the classical step
  by more than 0.02. Off-axis squares, one on each leg, check the lattice's mirrored
  handedness: the wrong handedness would change the power by more than 0.02.
  A UTD knife edge before the mirror matches Fresnel–Kirchhoff diffraction at the
  unfolded distance within 1.5% of the power. A knife edge before, inside and behind a
  2 m slab of index 1.5 equals the straight connection with the slab shortened to its
  reduced thickness. The bound is `1e-6` for the lattice and Fraunhofer, limited by
  binary32 scene depths, and `2e-3` for UTD, which evaluates exact geometry around
  its apparent-depth endpoints. Inside the glass, the edge operators' powers differ
  from a relay that ignores the index by more than 0.02. A UTD knife edge inside the
  glass matches Fresnel–Kirchhoff diffraction at reduced distances within 1.5%.
- `wave_tracing_parity_tests.cpp` (`[wave-relay][parity]`) runs the production chain
  kernels on the GPU for the mirror slit and the knife edge in glass, with all three
  operators and 16 shifted chains each. The largest field-component difference from
  the float64 oracle is `4e-6`; the test admits `5e-4`.
- `reference_compute_tests.cpp` (`[wave-relay]`) renders the glass-sphere scene at
  550 nm with each operator. The GPU compute raw radiance differs from the CPU oracle
  by RMSE `2.4e-8` (lattice), `4.8e-8` (UTD) and `8.6e-6` (Fraunhofer). The optical
  capture issues more visibility queries than the geometric one (10,285 against
  10,273), so relays are exercised, if sparsely.
- `wave_scene_graph_tests.cpp` (`[wave-relay]`) cooks the template with each operator
  and renders a lamp seen through a thin glass pane. The template previously omitted
  that emission. Unobstructed, the Optical and Geometric outputs agree within 1%. A
  half screen below the pane leaves the lit pixels 0 to 0.7 Fresnel units from its
  shadow boundary, at 0.33–0.46 (lattice), 0.38–0.66 (UTD) and 0.32–0.45 (Fraunhofer)
  of the Geometric output. The test admits 0.25 to 0.75. Classical scattering at the
  pane would give one.

## Astigmatic relays

Refraction at an oblique planar interface compresses or stretches a beam in its plane
of incidence. Paraxial matrix optics gives the magnification

```text
m = cos(theta_t) / cos(theta_i)
```

of transverse coordinates in that plane, and `1/m` of reduced angles. The
perpendicular (sagittal) plane is unchanged. Reflections and normal incidence have
`m = 1`. Successive planes of incidence can turn, so the beam becomes a general
astigmatic Gaussian beam: its footprint is an ellipse that grows, turns and shears.
The relay declares that mode for every operator, on the CPU oracle and the GPU,
including the template.

**The astigmatic mode.** Let `M` be the product of the interface magnifications
before a leg, mapping the first leg's transverse coordinates to the leg's carried
frame. In the first leg's coordinates the chain is free propagation over a matrix
reduced distance `D(s)`, which grows by `(l/n) * M^-1 * M^-T` over a leg of
geometric length `l` and index `n`. The mode is the Gaussian beam with the complex
symmetric 2x2 beam matrix

```text
Q(s)   = Sigma0 + i*(D(s) - W)/k
psi(x) = sqrt(det(Sigma0)/det(Q(s))) * exp(-x^T * Q(s)^-1 * x / 2)
Sigma0 = D(L)/k
```

with `W = 0` for a finite source and `W = D(L)` for a
[distant source](#distant-and-environment-emission), whose waist lies at the
receiver. In a leg's own coordinates the beam matrix is `M * Q(s) * M^T`.

- **Parameters.** `Sigma0` generalizes the matched waist `Sigma = L/k`: along each
  principal axis of `D(L)` the beam widens by `sqrt(2)` from the waist to the
  receiver, as the stigmatic mode does. Without an anamorphic interface, `D(s)` is
  the scalar reduced depth times the identity and the mode is the stigmatic one;
  such chains run the stigmatic operators unchanged.
- **Wavelength dependence.** `M` and `D(s)` depend only on the legs' directions and
  indices. A spectral path refracts at its own wavelength's index, so dispersive glass
  changes its refraction angles and with them `M` and `D(s)`
  ([spectral connections](#spectral-optical-connections)). `Sigma0`, the envelope and
  every operator scale with `1/k`, as for the stigmatic mode.
- **Interaction dependence.** Only transmissions between different indices at
  oblique incidence change `M`. Mirror and glass reflections keep it, but mirror the
  carried frame. Rough vertices end coherence; the next connection starts a new
  mode.
- **Unobstructed field.** At the receiver `sqrt(det(Sigma0)/det(Q(L)))` equals the
  stigmatic value, `1/(1 + i)` or `1`, so an unobstructed chain still has field
  ratio one.

The derivation adapts the complex beam parameter of Herwig Kogelnik and Tingye Li,
[Laser Beams and Resonators](https://doi.org/10.1364/AO.5.001550), Applied Optics
5(10), 1550–1567 (1966), and its generalization to a 2x2 complex matrix by Jacques
A. Arnaud and Herwig Kogelnik,
[Gaussian Light Beams with General Astigmatism](https://doi.org/10.1364/AO.8.001687),
Applied Optics 8(8), 1687–1693 (1969). With flat interfaces the transverse ray
matrix from the first leg to any leg is `[[M, M*D], [0, M^-T]]`, which gives the
form above. That reduction is original.

**Envelope.** The stigmatic envelope bounds three amplitude radii by
`3*(w0 + z*w0/L)`. The astigmatic envelope bounds them by the same sum, taken along
every transverse direction `v`:

```text
3*(sqrt(v^T*Sigma*v) + |Sigma^(-1/2) * (B(z) - W) * v|/(n*k))
```

Here `Sigma` is the leg's waist matrix and `B(z)` the source's apparent-depth matrix
at virtual depth `z`. At each end of a leg the sum of the two ellipses is enclosed by
`(1 + c)*A + (1 + 1/c)*G`, where `c` is the ratio of their root-mean-square radii.
This is exact when both are circles. The bound is convex in depth, so an elliptical
cone of fixed shape that encloses both ends encloses the leg. The cone takes the
shape of the leg's far end and is a cylinder where the near end is wider. A distant
source's cone is the cylinder of `sqrt(2)` times its waist ellipse. The cone/triangle
and cone/box tests of Emre, Kanak and Steinberg trace it unchanged. Its flattest
admitted cross-section has a minor/major ratio of `0.001`
(`LUDUS_WAVE_CONNECTION_MIN_MINOR_TO_MAJOR`); a flatter cone is widened to it. A
circular far end keeps the leg's first transverse axis (see
[Frame and grazing singularities](#frame-and-grazing-singularities)).

**Operators.**

- **Lattice.** The lattice keeps the first leg's coordinates. Its half width per
  axis is three amplitude radii of the bounding box of `sqrt(2)` times the waist
  ellipse; the beam stays inside it at every depth. It maps each coverage sample into
  the leg's frame by `M`. The transfer function becomes
  `exp(-i*pi*lambda * f^T*D*f)` for each step's matrix reduced distance.
- **Fraunhofer.** The kernel becomes the matrix
  `beta(z) = k*(Q(z)^-1 - i*Br(z)^-1)`, where `Br` is the receiver's apparent-depth
  matrix, in the leg's frame. The boundary-diffraction wave weighs each segment's
  subtended angle by `sqrt(det(beta)) * rho^2 / (rho^T*beta*rho)`. That weight is the
  flux of `rho * exp(-rho^T*beta*rho/2) / (rho^T*beta*rho)`, whose divergence is the
  kernel. It integrates in closed form over a segment, as a complex arctangent
  continued along it. Segments are walked from the stationary point of the kernel's
  phase, and edges are clipped to the envelope's ellipse.
- **UTD.** UTD traces rays, so each edge is diffracted by an equivalent stigmatic
  connection. For an edge with transverse direction `e`, normal `nu` and offset `c`
  from the axis, the paraxial Fresnel–Kirchhoff integral over its half plane reduces
  to one dimension across the edge. Its distance parameter is
  `nu^T * (Bs^-1 + Br^-1)^-1 * nu`, from the source's and receiver's apparent-depth
  matrices, and its stationary point moves by `-c*(e^T*P*nu)/(e^T*P*e)` along the
  edge, with `P = Bs^-1 + Br^-1`. The equivalent connection keeps the source at
  `nu^T*Bs*nu` before the edge and sets the receiver's distance to reproduce the
  parameter. Both are shifted along the edge to that stationary point. A distant
  source keeps its plane wave. A chain of edges (`WT_OPTICAL_CONNECTION` `3`) fits its
  source side to its first edge and its receiver side to its last edge, each from its
  own matrix; this is exact for edges across one principal axis.

**Limits.** The mode is paraxial and interfaces are planar, as for the stigmatic
relay; curved glass still neither focuses nor adds astigmatism of its own. UTD's
equivalent connection matches the astigmatic field to paraxial order near each
edge's shadow boundary.

**Evidence.** On an Apple M5 with Metal:

- `wave_astigmatism_tests.cpp` (`[wave-astigmatic]`, CPU) checks a plate of index 1.5 tilted
  by one radian. Its reduced-distance matrix matches the textbook tangential and
  sagittal plate distances to `1e-9`, and a normal-incidence slab stays stigmatic
  exactly. The envelope holds three amplitude radii of the exact beam at every depth
  and direction, and is `6*w0` along each principal axis at the receiver.
- The same file sweeps knife edges behind the plate, inside it, and behind two plates
  whose planes of incidence differ by 45 degrees, across and oblique to the plane of
  incidence. Each operator is compared with an independent reference built from the
  textbook plate distances:
  - UTD matches the point source's Fresnel knife edge at the astigmatic distance
    parameter within 1.5% of the power, where the stigmatic mode's prediction differs
    by 0.04–0.20.
  - Fraunhofer matches the matrix Gaussian-beam integral within `0.003`, where the
    stigmatic beam differs by `0.015`–`0.12`.
  - The lattice stays within `0.15` of that integral; on a normal-incidence slab its
    own half-cell quantization already reaches `0.125`. Inside the glass, where
    astigmatism changes the field by `0.09`–`0.12`, its squared error against the
    astigmatic reference is 5 to 18 times smaller than against the stigmatic one.
- `wave_tracing_parity_tests.cpp` (`[wave-relay][parity]`) runs the production chain
  kernels on the GPU for an oblique knife edge behind the tilted plate and an edge
  inside it, with all four operators and 16 shifted chains each. The largest
  field-component difference from the float64 oracle is `4.5e-6`; the test admits
  `5e-4`.
- The glass-sphere relays of `reference_compute_tests.cpp` and the dispersive prism, in
  reference captures and in the template (`wave_scene_graph_tests.cpp`), now take the
  astigmatic mode at their oblique refractions; their CPU/GPU and analytic bounds are
  unchanged and pass.

## Distant and environment emission

The finite connection's Gaussian mode is declared by the light-to-receiver length `L`
(`Sigma = L/k`, [declared integral](#declared-scalar-connection-integral)). A
directional light or the environment has no such length, and Section 4.2 of the
paper sources emission only from a bounded initial region `R_0` (its Eqs. 7–8,
written in Section 5 as an incoherent sum of Gaussian beams, Eq. 11). The profile
therefore declares a **distant-source operator**:

- **Source plane.** For a receiver `R` and the unit direction `t` towards the light,
  the source lies on the plane across `t` that is tangent to the sphere bounding the
  scene hierarchy's root, moved out by four endpoint escapes and at least 64
  wavelengths from `R`. Its distance is `D`. Every triangle lies beyond the plane's
  escape, so the operator's source escape never skips scene geometry.
- **One spatially coherent beam per direction.** The light is an incoherent
  superposition over directions (one for a directional light, the sampled direction
  of the environment, or a sampled point of a sun's disk). Each direction is a
  spatially coherent beam, and the receiver observes the beam whose axis passes
  through it, as the finite connection observes its own mode. That beam is the
  narrowest Gaussian beam that reaches `R` from the plane: its waist
  `w0 = sqrt(D/k)` lies **at the receiver**, and its Rayleigh range is `D`. It is the
  finite connection with its ends exchanged. At depth `z` from the plane the beam has
  the complex parameter `Sigma + i*(z - D)/k`, and the lattice and Fraunhofer
  operators propagate it exactly as they propagate the finite mode. The field is
  divided by the unobstructed beam at `R`.
- **Envelope.** The beam is widest, `sqrt(2)*w0`, on the source plane and narrows to
  `w0` at the receiver. Its envelope is therefore the cylinder of radius
  `3*sqrt(2)*w0`, which is also the lattice window, with zero slope. The elliptical
  cone of Eq. 12 has a nonnegative slope from its source, so the narrowing beam is
  enclosed by its widest radius, as the finite connection's receiver probe already is.
- **UTD takes the plane wave itself.** The UTD operator idealises its source as a
  point, so the distant source is the limit of a receding point source: a unit plane
  wave along `-t`. The distance parameter becomes `L = rho*sin(beta0)`, the path
  difference `L*|u + u'|^2/2` and the spreading factor one, where `rho` is the
  receiver's distance from the edge line and `beta0` the angle between the edge and
  the propagation direction (Keller's cone). Incident rays run parallel to the axis
  from the plane. The UTD operator ignores the beam's Gaussian taper, as it does for
  finite lights, so the envelope alone bounds which edges diffract.
- **Relays.** The environment reached through glass relays the same beam back
  through the glass events, from the source plane beyond the last event, with the
  waist at the receiver of the whole chain.

**Coherence assumptions.** The beam is fully coherent across its width, and different
directions add incoherently. For an obstacle at distance `d` from the receiver, the
beam's Fresnel kernel `1/(Sigma - i*d/k) - i*k/d` differs from the plane wave's
`-i*k/d` by a relative `d/D`, and an edge at Fresnel number `v` sees the beam's taper
`exp(-pi*v^2*d/(2*D))`. The lattice and Fraunhofer results therefore equal plane-wave
diffraction where `d << D` and the edge's Fresnel number satisfies `v^2 << D/d`; for
obstacles near the source plane they describe a beam of finite coherence width `w0`,
not an ideal plane wave. Without a declared width, the beam's coherence width grows
with the scene (`sqrt(D)`) instead of being a property of the light. A sun with a
positive angular radius samples its disk, and the incoherent sum over sampled
directions reduces fringe visibility, as the van Cittert–Zernike theorem predicts, but
the per-direction beam stays coherent over `w0`.

**Declared coherence width.** A real distant source is partially coherent: sunlight's
transverse coherence width is a few tens of micrometres
([Mashaal, Goldstein, Feuermann and Gordon, "First direct measurement of the spatial
coherence of sunlight", *Optics Letters* 37(17), 3516–3518, 2012](https://doi.org/10.1364/OL.37.003516)).
A directional light (`DirectLight::CoherenceWidthMeters`) and the environment
(`ReferenceCaptureDescription::EnvironmentCoherenceWidthMeters` for captures,
`SceneShaderInputs::EnvironmentCoherenceWidthMeters` and the scene interface's
`GetDistantCoherenceWidth` for graphs) may declare a width `l` in metres, in
`[0, MAX_DISTANT_COHERENCE_WIDTH_METERS]`. Only optical wave transport reads it.

- **Model.** A positive `l` declares a Gaussian Schell-model field across each of the
  light's directions: the degree of coherence of two points a distance `s` apart across
  the direction is `exp(-s^2 / (2*l^2))`, after Edward Collett and Emil Wolf, "Is
  complete spatial coherence necessary for the generation of highly directional light
  beams?", *Optics Letters* 2(2), 27–29 (1978),
  [doi:10.1364/OL.2.000027](https://doi.org/10.1364/OL.2.000027). Thank you to the
  authors.
- **Estimator.** A statistically homogeneous field of that degree of coherence is an
  incoherent superposition of plane waves whose transverse wavenumbers are normal with
  standard deviation `1/l`, and free propagation keeps that spectrum. Its intensity
  behind any screen is therefore the average of the coherent intensities of those plane
  waves. Each distant connection draws one of them: it tilts the sampled direction `t`
  along its two transverse axes by `sigma_theta = lambda/(2*pi*l)` times two standard
  normal deviates (Box–Muller), and every operator connects along the tilted direction.
  The lattice and Fraunhofer operators propagate the tilted beam, and UTD takes the
  tilted plane wave. The derivation and estimator are original.
- **Wavelength.** `l` belongs to the declared 550 nm optical wavelength
  (`OpticalWavelengthWorld`, `WT_WAVELENGTH_NANOMETERS`). Spectral paths keep the same
  angular spread, so their coherence width scales with their wavelength, as the van
  Cittert–Zernike theorem gives for a thermal source of fixed angular size.
- **Scope.** The tilt enters only the optical connection. Light sampling, shading and
  geometric visibility keep the sampled direction. A sun's disk (`AngularRadiusRadians`)
  already sums its directions incoherently, so declare the width that a delta light
  lacks, or only the coherence its disk does not model.
- **Default and limits.** Zero, the default, declares no width and draws nothing, so
  existing captures, cooks and their random addresses are unchanged. The model is
  paraxial: a capture rejects a positive width below `OpticalWavelengthWorld`, which
  would spread directions by more than `1/(2*pi)` radians, as `InvalidDescription`.
- **Random dimensions.** Reference captures draw each tilt from two dimensions after
  every subsurface dimension (`LUDUS_REFERENCE_COHERENCE_*` in
  `renderer_reference_layout.h`): next-event estimation, the light vertex's light segment
  and the environment relayed through glass each have their own pair per depth. The
  template draws them after its light-vertex dimensions.

Code: `ComputeDistantCoherenceDeviation` and `SampleDistantCoherenceDirection`
(`wave_connection.cpp` and `wave_connection.slang`), called by
`SampleReferenceCoherenceDirection` (`reference_path.cpp`, `renderer_reference.slang`
and `renderer_reference_transport.luslh`) and the template's
`SampleWaveCoherenceDirection` (`shade.slang`).

Evidence for declared coherence widths, on an Apple M5 with Metal. Each reference is the
field's mutual intensity propagated through the screen, or the coherent Fresnel pattern
averaged over normal tilts by quadrature; neither shares the operators' plane-wave draws:

- `wave_distant_source_tests.cpp` (`[wave-distant]`, CPU): a directional light through a
  10 cm slit 1 m above the receivers, at the 5 mm design wavelength, with widths of 5, 2
  and 1 cm. Averaged over the ensemble's draws by quadrature, UTD and the far-plane
  Fraunhofer operator match the Gaussian Schell-model slit power within `0.0023` and
  `0.0038` (bound `0.008`). The fringe contrast inside the slit's image falls with every
  narrower width, and the 1 cm width keeps less than a quarter of the coherent contrast.
  The lattice's tilted beams match the averaged beam integral within its coherent error
  plus `0.01`. A zero width returns the direction bit for bit.
- `reference_compute_tests.cpp` (`[wave-distant]`): the same slit captured with a 4 cm
  width at 64 samples per pixel. CPU oracle and GPU compute draw identical tilts and
  agree within `2.5e-6` (UTD), `1.8e-6` (Fraunhofer), `1.0e-6` (lattice) and `7.2e-7`
  (environment). The UTD capture matches the Gaussian Schell-model slit within `0.031`
  (bound `0.02` plus four standard errors of the rows), and its fringe contrast is less
  than half the coherent light's. A width below the wavelength is rejected.
- `wave_scene_graph_tests.cpp` (`[wave-distant]`): the template's UTD cook with a
  directional light of a sun-like 60 µm width past its half screen 1 m above the
  receiver. Its 1.46 mrad spread blurs the knife edge over about 2.8 Fresnel units, so
  the boundary's power rises from `0.255` (coherent) to `0.473 ± 0.009`, against
  `0.493` from the knife-edge power averaged over the tilts and the template's
  wavelength distribution. The UTD envelope, `3*sqrt(2)*w0` (about 2 mm here), omits
  edges that the largest tilts move beyond it, which accounts for part of the
  difference.

**Strategies.** Next-event estimation at a rough vertex connects a directional or
environment light through the selected operator. In the template and in captures, the
environment seen through glass relays its connection. The environment seen directly
by the camera, and after a rough vertex, keeps its existing rule: full weight from the
camera, and omitted after rough scattering (only next-event estimation reaches it).

**Distant light subpaths.** With `WT_BIDIRECTIONAL` `1` or
`ReferenceOpticalPathSampling::Bidirectional`, directional lights and the environment
also source [light vertices](#bidirectional-optical-connections):

- **Selection and direction.** The light subpath selects the light as next-event
  estimation does. Optical captures admit only `UniformArea` light sampling, whose draw
  includes the directional lights. The subpath then draws the direction `t` towards the
  light from next-event estimation's distribution: a point of a sun's disk, the delta
  direction of a directional light without a disk, or the environment's direction.
  Reference captures and the template both importance-sample an environment map
  ([Sample the environment](render-graph-authoring.md#sample-the-environment)) and sample a constant
  environment uniformly.
  These directions do not depend on the receiver, so next-event estimation at the light
  vertex `y_1` proposes the same `t` with the same density.
- **Light disk.** Let `C` and `R` be the centre and radius of the sphere bounding the
  scene hierarchy's root, the sphere that bounds the source plane above. The light ray
  starts at a uniform point of the disk of radius `R` across `t`, centred at `C + 2*R*t`,
  one radius clear of the sphere, and travels along `-t` to its first surface `y_1`.
  Every triangle's projection lies inside the disk.
- **Area density.** The disk point has density `1/(pi*R^2)`, so `y_1` has the area
  density `p_light(y_1) = |cos theta_(y_1, t)| / (pi*R^2)` under the light strategy.
  Next-event estimation's path density holds the same light selection and direction
  density, which cancel in the power heuristic, so the weights compare `p_light(y_1)`
  with the camera's `p_camera(y_1)`, as for a finite light.
- **Landing test.** The light strategy reaches a path only when the light ray lands on
  `y_1`'s triangle first. Next-event estimation at `y_1` traces the ray from `y_1`'s
  projection onto the disk, `y_1 + t * dot(C + 2*R*t - y_1, t)`, along `-t`, and takes
  its power-heuristic weight only when that ray lands on `y_1`'s triangle. Where the ray
  is blocked, for example in a diffracted shadow that only the optical connection
  lights, next-event estimation keeps weight one.
- **Light segment.** The light vertex evaluates the light segment's connection exactly
  as next-event estimation at `y_1` does: through the distant-source operator from the
  source plane, not from the disk. The disk only places light rays. Its depth and radius
  do not enter the field.

The declared integral is unchanged. The strategy, the disk and the landing test are
original. The disk and its positional density follow the distant-light emission sampling
of Matt Pharr, Wenzel Jakob and Greg Humphreys,
[*Physically Based Rendering*, 3rd edition](https://pbr-book.org/3ed-2018/Light_Transport_III_Bidirectional_Methods/The_Path-Space_Measurement_Equation#SamplingLightRays),
section 16.1.2 ("Sampling Light Rays"). Thank you to the authors. Code:
`TryPlaceDistantLightEndpoint` and `ConnectLightVertex` (`reference_path.cpp`), with their
twins in `renderer_reference.slang`, `renderer_reference_transport.luslh` and the
template's `MakeWaveDistantEndpoint` and `PrepareWaveLightVertex` (`shade.slang`).
Connection preparation retains the transport order and query charges; one shared
optical solver call site evaluates the prepared next-event, light-vertex and
specular-emitter chains without duplicating the solver across those branches.

The operator is original. Its plane-wave UTD terms are the limit of Kouyoumjian and
Pathak's spherical-wave coefficient. No noncommercial reference code is incorporated.
Code: `TryMakeDistantWaveSourceDistance`, `TryMakeDistantWaveConnectionChain` and
`TryMakeDistantWaveRelayChain` (`wave_connection.cpp`) with their Slang twins in
`wave_connection.slang` and `wave_relay.slang`, `EvaluateUtdPlaneWaveEdgeField`
(`wave_edge_diffraction.cpp`) and `EvaluateUtdIncidentEdgeField`
(`wave_edge_diffraction.slang`).

Evidence for distant emission, on an Apple M5 with Metal:

- `wave_distant_source_tests.cpp` (`[wave-distant]`, CPU only) checks the operator against
  independent references (Simpson quadrature, sharing no code with the operators):
  - The plane-wave UTD edge field is the limit of a receding point source: within
    `5.7e-5` of it at 10 km and up to `0.061` away at 10 m.
  - A directional light past a knife edge 1 m above the receivers matches plane-wave
    Fresnel–Kirchhoff diffraction with UTD within 0.33% of the power, and through a
    10 cm slit within `0.0023` of the power. A mirror relay of the same knife edge
    matches it at the unfolded distance within 0.59%.
  - The Fraunhofer operator matches the declared beam's own integral (waist at the
    receiver) within `0.0017` of the field. With a far marker that moves the source plane
    640 m away, it matches plane-wave slit diffraction within `0.0038` of the power.
  - The lattice's 2 x 2 coverage samples per cell quantize an edge to half a cell, about
    0.27 Fresnel units at the fixture's scale, so it departs from the beam's integral by
    up to `0.207`. That is within its error for a finite source with the same mode, which
    is `0.239`. Its half plane through the axis passes `0.249998` of the power.
  - The source plane lies at the bounding sphere's tangent plus four endpoint escapes.
    The envelope is the `3*sqrt(2)*w0` cylinder, and the open, opaque and empty-scene
    limits are exact.
- `wave_tracing_parity_tests.cpp` (`[wave-distant]`) builds each chain on the GPU from a
  receiver and a light direction, for an oblique light and an axis-aligned light through a
  slit and for the environment through a mirror. All three operators match the CPU oracle
  within `5e-4`. The axis-aligned case found a Metal fault: `atan2(1, -0)` returned
  `-pi/2`, which put an exactly perpendicular plane wave on the wrong side of one edge.
  `MeasureWaveAngleAbout` now resolves quarter turns itself.
- `reference_compute_tests.cpp` (`[wave-distant]`) captures a directional light through a
  10 cm slit onto a white wall with every operator. The CPU oracle and GPU compute
  captures agree within `4.3e-6` (UTD), `2.5e-6` (Fraunhofer) and `1.6e-6` (lattice). The
  UTD capture matches plane-wave Fresnel–Kirchhoff slit power within `0.011` (bound
  `0.02`), with a fringe contrast of 1.33 inside the slit's image.
- `wave_scene_graph_tests.cpp` (`[wave-distant]`) lights, blocks and diffracts the template's
  half screen with a directional light. The UTD and Fraunhofer cooks stay within the
  point-light case's knife-edge powers. The lattice only lights, blocks and diffracts,
  as for a point light: its coverage samples quantize the edge to half a cell, about
  `1e-4` m at 550 nm, wider than that receiver's whole pixel span.
- `reference_compute_tests.cpp` (`[wave-distant][wave-bidirectional]`) checks distant
  light subpaths in a 1 m scene. A directional light with a 0.05 rad disk, or a constant
  environment, shines through a 10 cm slit onto a white floor, which lights a white wall,
  with the UTD operator at the 5 mm design wavelength. The scene is small, so the light
  disk's density on the floor is comparable with the wall's BSDF density there. Paired
  with camera-subpath captures that share their samples, the Indirect differences have
  zero mean within four standard errors in every column and over the image:
  - Directional: -0.00043 ± 0.00060 of a mean of 0.052 on the CPU oracle (16 by 8
    pixels, 256 samples), and -0.00012 ± 0.00020 of 0.050 on the GPU (16 by 64 pixels).
  - Environment: -0.00087 ± 0.0025 of 0.175 on the CPU, and 0.00006 ± 0.00086 of 0.176
    on the GPU.
  - Doubling the light disk's density in the light-vertex contribution moves the CPU
    image by 11.8 (directional) and 16 (environment) standard errors, so light subpaths
    carry about a fifth and two fifths of the floor's light.
  - The Direct outputs are bit-identical. CPU oracle and GPU compute captures agree
    within `5e-6` for the directional light. The environment's Indirect outputs agree
    within `2e-3`; its Direct outputs differ by up to `3.4e-3`, as the camera-subpath
    captures do, between binary32 and float64 UTD connections past the slit edges.
- The raw-AOV scene (`[wave-bidirectional]`) runs bidirectional captures of its
  directional light and constant environment, and a second case with two directional
  lights and an importance-sampled environment map (`[wave-distant]`). CPU oracle and
  GPU compute meet the raw AOV bounds, and the LUSL kernels match their Slang original
  bit for bit.
- `wave_scene_graph_tests.cpp` (`[wave-distant][wave-bidirectional]`) renders the
  template's lit corner with a directional light and with a constant environment. The
  shipped cook and its `WT_BIDIRECTIONAL` `1` cook agree within four standard errors:
  0.00001 ± 0.0010 of a mean of 0.77 (directional) and -0.0080 ± 0.0044 of 1.06
  (environment), over 16 by 16 pixels at 64 samples. Doubling the light disk's density
  in the light-vertex contribution moves them by 18.8 and 10 standard errors.

Merged ray kernel SPIR-V of the cooked template (`spirv` profile, bytes), against the
2 MiB (2,097,152-byte) artifact limit:

| Template cook | Distant connections | Distant light subpaths |
| --- | ---: | ---: |
| Default (lattice) | 1,309,544 | 1,309,544 |
| `WT_OPTICAL_CONNECTION` `1` (UTD) | 1,427,872 | 1,427,872 |
| `WT_OPTICAL_CONNECTION` `2` (Fraunhofer) | 1,368,164 | 1,368,164 |
| `WT_OPTICAL_CONNECTION` `3` (multiple-edge UTD) | 1,587,552 | 1,587,552 |
| `WT_BIDIRECTIONAL` `1` | 1,903,164 | 1,916,616 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `1` | 2,066,304 | 2,079,756 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `2` | 1,986,776 | 2,000,228 |

The first column is develop before distant light subpaths, including the later
multiple-edge operator; the distant-source operator itself had reduced the default and
bidirectional cooks from 1,344,124 and 1,884,964 bytes. Distant light subpaths add
13,452 bytes to each bidirectional cook and nothing to the others. They reuse the light
vertex's chain, operator call and light ray, so no new operator call site is compiled.
Bidirectional UTD kept 17,396 bytes of headroom in the merged kernel; with
[one kernel per ray program](render-graph-authoring.md#link-one-kernel-per-ray-program) its largest kernel keeps
578,412.

Each light connection builds one chain and calls the out-of-line operator for
`WT_OPTICAL_CONNECTION` directly. Calling the shared `EvaluateWaveChain` dispatch, which
takes the operator as an argument, added about 0.17 MB per call site, and the first draft
of this profile exceeded the limit with `WT_BIDIRECTIONAL` `1`. No out-of-line helper was
added.

## Bidirectional optical connections

Steinberg and Pharr's Section 6.1 renders with bidirectional path tracing: each
connection strategy traces its beams from both of its path vertices. They note that
multiple importance sampling then changes, because optical occlusion can differ between
strategies, and they use classical MIS as an approximation. This profile declares its
integral so that every strategy evaluates the same integrand, and the classical weights
are then exact.

**Declared integral.** A path runs from the camera through rough vertices
`x_1 ... x_k` (with glass events between them) to a point `y_0` on a finite light.
Its contribution is the product of the classical BSDF and geometry factors. Each
segment between rough vertices, or from the camera, carries binary visibility. The
*light segment*, from `y_0` to the first rough vertex `x_k`, carries the selected
operator's connection power `|u|^2`, oriented from the light (relayed through glass when
glass events lie on it). This is the integral that the camera-subpath estimator already
estimates, so `WT_BIDIRECTIONAL` and `OpticalPathSampling` change the estimator, not the
image's expectation.

**Strategies.** Two strategies sample the light segment of a path whose last two rough
vertices are `x = x_(k-1)` and `y_1 = x_k`:

- *Next-event estimation* (the camera strategy): the camera path reaches `y_1` by BSDF
  sampling at `x`, then samples `y_0` on the light and evaluates the light segment's
  connection from `y_0` to `y_1`.
- *Light vertex*: at every rough camera vertex `x`, a light subpath samples `y_0` with
  the same light selection, samples a direction from it and traces a light ray to its
  first surface `y_1`. When `y_1` is rough, it connects `y_1` to `x` by a binary
  visibility segment and evaluates the light segment's connection exactly as
  next-event estimation at `y_1` does, with the same endpoint offsets. Light directions
  are cosine-weighted about an emissive triangle's emitting side (either side, with
  probability one half, for a two-sided emitter) and uniform over the sphere for point,
  spot and analytic area lights.

Both strategies sample `x` and `y_0` with the same densities, so their path densities
differ only in the area density of `y_1`:

```text
p_camera(y_1) = p_bsdf(x -> y_1) * |cos theta_(y_1, x)|   / |y_1 - x|^2
p_light(y_1)  = p_dir(y_0 -> y_1) * |cos theta_(y_1, y_0)| / |y_1 - y_0|^2
w_camera = p_camera^2 / (p_camera^2 + p_light^2),  w_light = 1 - w_camera
```

The cosines use `y_1`'s geometric normal. The light-vertex contribution is next-event
estimation's estimate at `y_1`, times the camera's area factor
`f(x) * cos theta_x * |cos theta_(y_1, x)| / |y_1 - x|^2`, divided by `p_light(y_1)` and
weighted by `w_light`. Glass at `y_1` (the light ray meets glass first) gives no light
vertex: those paths, and relays through glass, keep the camera strategies with their
full weight. The light strategy can produce a path only when the light ray from `y_0`
towards `y_1` lands on `y_1`'s triangle first. Next-event estimation therefore traces that
ray (one closest-hit query) before it takes `w_camera`; where the light ray is blocked,
for example in a diffracted shadow that only the optical connection lights, the camera
strategy keeps weight one. The weights ignore Russian roulette, which both strategies
compensate on their own. They need not see it to sum to one.

**Scope.** `Bidirectional` light subpaths have one rough vertex, and they connect only
to rough camera vertices, not to the camera: light tracing to the camera would splat into
other pixels. [Deeper light subpaths](#deeper-light-subpaths) add more rough vertices and
relays through glass on the light side. Directional lights and the environment start their light
subpaths on a light disk across the sampled direction
([distant emission](#distant-and-environment-emission)). The first rough vertex's
next-event estimate (the Direct output of captures) is unchanged. The strategy adds up
to three queries per rough vertex: a light ray, its connection's visibility and its
light segment's connection, plus the landing query of each later next-event estimate.
In the template only the Optical output traces light vertices; Geometric keeps
camera subpaths, which estimate the same expected image. The light-vertex code adds
about 0.4 MB to the cooked `ShadeWave` kernel. When the template merged every output's
callbacks into one kernel, a second copy would have pushed its SPIR-V artifact past the
runtime package's 2 MiB artifact limit (1.88 MB with one copy, 1.34 MB without). The template's scene interface
declares 24 surface and 16 visibility queries,
and `WT_BIDIRECTIONAL` `1` admits at most six `WT_PATH_VERTICES` (three shadow queries
per vertex), rejecting more with the visibility-budget diagnostic. Light vertices draw
their own random dimensions after the wavelength, so camera subpaths and their samples
are unchanged.

The implementation is original. It follows the combination of bidirectional strategies
in Eric Veach, [*Robust Monte Carlo Methods for Light Transport Simulation*](https://graphics.stanford.edu/papers/veach_thesis/),
PhD thesis, Stanford University (1997), Chapters 9 and 10, and Matt Pharr, Wenzel Jakob
and Greg Humphreys, [*Physically Based Rendering*, 3rd edition](https://pbr-book.org/3ed-2018/Light_Transport_III_Bidirectional_Methods/Bidirectional_Path_Tracing),
section 16.3. Thank you to the authors.

`ReferenceCaptureDescription::OpticalPathSampling` selects `CameraSubpaths` (the default)
or `Bidirectional` for reference captures; `Bidirectional` without an optical wavelength
is rejected. Raw `LUHDR01` exports set flag 16384 for it.

Evidence for bidirectional connections, on an Apple M5 with Metal:

- `reference_compute_tests.cpp` (`[wave-bidirectional]`) renders a white wall that a
  small two-sided area light lights through a white floor, past a 10 cm slit, with the
  UTD operator at the 5 mm design wavelength. Both captures share their camera subpaths,
  so the per-pixel differences of their Indirect outputs carry only the light vertices
  and the next-event weights; their means are zero within four standard errors in every
  column and over the image. Over the image, the difference is -0.00036 ± 0.0011
  (0.3 standard errors) of a mean of 0.081 on the CPU oracle (16 by 8 pixels, 256
  samples), and 0.00006 ± 0.0004 of 0.079 on the GPU (16 by 64 pixels). The Direct
  outputs are bit-identical. The light vertices lower the Indirect output's column
  standard error by 30% (CPU) and 24% (GPU), for 61% more closest-hit and 5% more
  visibility queries. Taking next-event estimation's weight as one, which double-counts
  the light vertices, moves every column by about 8 standard errors, so the check
  detects a wrong weight. The CPU oracle and GPU compute captures agree within the raw
  AOV bounds.
- The raw-AOV scene (`[wave-bidirectional]`) runs bidirectional captures with the
  lattice, spectral UTD and Fraunhofer operators. Its emissive triangle, point, spot and
  area lights source light vertices, and so do its directional light and constant
  environment, from their light disks.
  CPU oracle and GPU compute meet the bounds of the camera-subpath cases, and the LUSL
  kernels match their Slang original bit for bit.
- The glass-sphere relays (`[wave-relay][wave-bidirectional]`) run a bidirectional
  lattice capture whose light rays meet glass, within the relay cases' bounds.
- `wave_scene_graph_tests.cpp` (`[wave-bidirectional]`) cooks the template with
  `WT_BIDIRECTIONAL` `1` and renders a white wall lit by a lamp directly and through a
  white floor. Paired with the shipped camera-subpath cook, the per-pixel differences
  have zero mean within four standard errors: 0.0020 ± 0.0032 of a mean of 1.33 over
  16 by 16 pixels at 64 samples. With next-event estimation's weight taken as one, the
  difference is 0.118, 49 standard errors.

## Deeper light subpaths

`ReferenceOpticalPathSampling::BidirectionalLightSubpaths` extends the light-vertex
strategy of [bidirectional optical connections](#bidirectional-optical-connections) to
the full family of bidirectional strategies under the same declared integral. The
`wave-tracing` template selects it with `WT_BIDIRECTIONAL` `2`, for scalar transport and at
most four `WT_PATH_VERTICES`, so that every query of a sample fits the template's 24 surface
and 16 visibility queries; other settings report their limit in the graph's diagnostics.
The template's camera traces no continuation from its last surface vertex, so it finds
emission by a hit one vertex before next-event estimation's last vertex. A relayed light
segment has only that camera strategy, so a template light subpath that relays its light
segment stops one surface vertex earlier than one with a direct light segment; otherwise it
would add relayed paths that the camera's integral does not contain. The reference transport
traces the camera's last continuation and keeps both at `MaxDepth`.

**Strategies.** At every rough camera vertex `r_c` (camera depth `d`), one light subpath
starts from `y_0` with the light-vertex strategy's light selection and direction. It
scatters from rough vertex to rough vertex, through glass between them, until the path
has the capture's `MaxDepth` surface vertices, and connects each of its rough vertices
`u_m` to `r_c` by a binary visibility segment. Glass on the light subpath before its first
rough vertex `u_1` *relays* the light segment, but only from an emissive triangle, whose
light ray then reaches `u_1` through the glass as the camera's emission-through-glass
strategy does: the relay replays the glass events in the camera's order and evaluates the
selected operator's relayed connection, exactly as the camera's relay evaluates it. Glass
between later rough vertices takes binary visibility like every other link. A glass vertex
has no BSDF density, so it never ends a strategy: connections at glass vertices are the
connections of the rough vertices on either side of the glass, and the strategies that
split a path at a glass vertex are exactly those that split it at the nearest rough vertex.
A [smooth conductor](#smooth-conductors) is a mirror on the light subpath as on the camera's:
it relays like a pane's reflection, with air on both legs, and weighs the subpath by its
reciprocal Fresnel reflectance.

**Weights.** Every strategy samples the same paths, the camera from one end, the light from
the other. The power heuristic compares their area densities at each rough vertex, and the
weights use the recursions of Veach Chapter 10 and pbrt-v3 Section 16.3.4 so that each
strategy evaluates the same pseudo-densities. A link through glass carries no squared
distance and no cosine at the glass; its density is the BSDF density times the cosine at
its rough end. The camera keeps

```text
G_k = rho_k^2 * G_(k-1) + [link into r_k is direct]
```

for the light strategies that split the path before `r_k`, where `rho_k` is the ratio of
the light subpath's to the camera's density of `r_(k-1)`. Next-event estimation at `r_k`
takes `1 / (1 + (p_light(r_k) / p_camera(r_k))^2 * G_k)`, and like the light-vertex weight
counts the light strategies only when the light ray from the endpoint lands on `r_k`.
Emission that the camera finds through glass after `r_k` weighs itself against the light
strategies whose light segment reaches `r_k` through the same glass, with the emitter's area
density in place of the light ray's. A connection `u_m -> r_c` weighs
`1 / (1 + A_m + C_c)`, where `A_m` is the light subpath's own recursion,
`A_m = (p_camera(u_m) / p_light(u_m))^2 * ([link into u_(m-1) is direct] + ...)`, and `C_c`
the camera's `G` at `r_c` scaled by its density ratio there. Russian roulette stays outside
the weights, as for the light vertex.

**Scope.** Light subpaths estimate scalar transport; `Polarimetric` with
`BidirectionalLightSubpaths` is rejected, as is a capture without an optical wavelength.
Light subpaths from analytic and distant lights do not relay through glass: their glass
events end the light subpath, and those paths keep the camera strategies. Wave-aware light
points stay with next-event estimation where no light strategy competes (the first rough
vertex, or after only glass links). Each subpath vertex draws three random dimensions after
the light vertices', addressed by camera depth and light vertex, so camera subpaths and
their samples are unchanged. The strategy adds a closest-hit query per light-subpath vertex
and a visibility query per connection. Raw `LUHDR01` exports set flag 262144 for it.

Evidence, on an Apple M5 with Metal:

- `reference_compute_tests.cpp` (`[wave-light-subpaths]`) renders a white wall, floor and
  ceiling that a small two-sided area light lights beside and through a thin glass sheet,
  with the UTD operator at the 5 mm design wavelength. Camera subpaths, light vertices and
  light subpaths share their camera subpaths, so the per-pixel differences of their Indirect
  outputs carry only the strategies and their weights. On the GPU's 16 x 64 pixels at 256
  samples, light subpaths differ from camera subpaths by -0.030 +- 0.030 and from light
  vertices by -0.032 +- 0.030 over an image Indirect mean of 1.60, and lie within four
  standard errors in every column. The CPU oracle's 16 x 8 pixels at 64 samples meet the image
  bound; the camera strategies find the caustic through the sheet too rarely there for a
  column's standard error to mean much, so the CPU's columns rest on its parity with the GPU.
  The Direct outputs are bit-identical, and the CPU oracle and GPU compute captures agree
  within the raw AOV bounds.
- Variance on that caustic-through-glass scene, per pixel over 8 seeds of 32 samples: the
  Indirect variance is 7.03 with camera subpaths, 6.94 with light vertices and 0.053 with
  light subpaths on the GPU (5.78, 5.70 and 0.055 on the CPU oracle), about 130 times less.
- The raw-AOV scene (`[wave-light-subpaths]`) runs light subpaths with every light kind and
  with wave-aware light points; the glass-sphere relays (`[wave-relay][wave-light-subpaths]`)
  run light subpaths whose light rays meet glass, and a variant replaces the solid glass
  sphere with a smooth copper mirror. CPU oracle and GPU compute meet the bounds of the
  camera-subpath cases, except that the CPU oracle may count up to `MaxDepth - 1` more
  closest queries than the GPU on the UTD case, with the same radiance. The LUSL kernels
  match their Slang original bit for bit.
- The template's corner scene (`wave_scene_graph_tests.cpp`, `[wave-light-subpaths]`) cooks
  `WT_BIDIRECTIONAL` `2` and compares it with the scalar `0` and `1` cooks over 16 x 16 pixels
  at 64 samples. With the lamp, light subpaths differ by 0.0017 +- 0.0032 and -0.0003 +-
  0.0003 over a mean of 1.33; with a directional light by 0.0002 +- 0.0011 and 0.0002 +-
  0.0004 over 0.77; with the lamp under a smooth copper ceiling, which relays it, by 0.0016
  +- 0.0031 and -0.0003 +- 0.0003 over 1.73. Before relayed light subpaths stopped one
  vertex earlier, that scene showed +0.095 +- 0.004.

The implementation is original; it follows the sources cited for
[bidirectional optical connections](#bidirectional-optical-connections) and Steinberg and
Pharr's Section 6.1. Thank you to the authors.

## Wave-aware light sampling

Next-event estimation classically draws its point on an emissive triangle uniformly
by area. Through a slit, a grating or past an edge, most of a small light's
contribution comes from the interference of a few coherent terms, and the uniform
point ignores it. Steinberg and Pharr's Section 5.2.1 importance-samples an
interaction's direction from its interfering terms by rejection. With
`WT_WAVE_SAMPLING` `1`, or `ReferenceCaptureDescription::OpticalLightSampling`
`WaveTerms` in reference captures, next-event estimation redraws its light point
the same way. The selected operator still evaluates the connection, so the
proposal changes the estimator, not the declared integral.

**Which interactions are sampled.** Section 5.2.1 samples an interaction's outgoing
direction. In this profile's [declared integral](#bidirectional-optical-connections) only
the light segment carries a coherent field: segments between rough vertices carry binary
visibility, glass reflection and refraction are delta events with no direction to choose,
and a relay through glass ends on an emitter or the environment that the BSDF direction
found. The light segment's free variable is next-event estimation's point on the light,
which fixes the direction of the segment's interactions with the edges between them, so
that point is what this proposal redraws. Continuation directions keep the material's
BSDF proposal, and relayed emission keeps its full weight.

**Terms.** At a receiver `x`, next-event estimation selects a light and a triangle as
before. The straight connection from the triangle's centroid `c` to `x` then records the
UTD single-edge decomposition of the light segment
([UTD edge diffraction](#utd-edge-diffraction-connections)): the ballistic term, whose
point is `x`, and each clear diffracting edge, whose point is its diffraction point.
Every operator uses this model, including the lattice, Fraunhofer and multiple-edge
operators, because their fields have no decomposition into a few terms. At most
`LUDUS_WAVE_SAMPLING_TERMS` (8) terms are kept, the strongest when more edges diffract.
Each term `l` has its field `A_l` at `x` and the unit direction `t_l` from `c` to its
point.

**Proposal and acceptance.** Linearizing each term's path length about `c`, a source at
the triangle's barycentric point `b = (b_1, b_2)` (the weights of its second and third
corners `v_1`, `v_2`) gives the terms

```text
a_l(b) = A_l * exp(i k t_l . (v_0 - c)) * exp(i (alpha_l b_1 + beta_l b_2))
alpha_l = k t_l . (v_1 - v_0),  beta_l = k t_l . (v_2 - v_0),  k = 2 pi / lambda
```

The proposal is the classical area-uniform point. A trial at `b` is accepted with
probability

```text
a(b) = |sum_l a_l(b)|^2 / B,  B = (sum_l |A_l|)^2 <= N sum_l |A_l|^2
```

`B` bounds `|sum_l a_l|^2` everywhere by the triangle inequality, so the rule never
exceeds one. It is at most Section 5.2.1's bound `N sum |A_l|^2` (Eq. 16) for `N` terms,
which keeps the acceptance rate at least as high.

**Trial cap and density.** The first trial tests the classical point. Trials continue
with fresh area-uniform points; after `LUDUS_WAVE_SAMPLING_TRIALS` (`K` = 8) trials the
last point is taken without a test, so the cost stays bounded when the acceptance rate
is low. The drawn point's density, relative to the uniform one, is then exactly

```text
rho(b) = a(b) (1 - (1 - P)^(K - 1)) / P + (1 - P)^(K - 1),  P = mean over the triangle of a(b)
```

`P` is closed-form: each pair of terms contributes
`2 Re(A'_l conj(A'_m) F(alpha_l - alpha_m, beta_l - beta_m))`, where
`F(alpha, beta)` is the triangle's characteristic function, twice the second divided
difference of `exp` at `i {0, alpha, beta}`, evaluated by a power series when its three
phases span less than two radians and by divided differences otherwise. The estimator
divides by the classical density times `rho(b)`. The density is exact for any `K`,
including the trials that reach the cap, so the estimator stays unbiased whether or not
the model describes the true field well; a poor model only raises variance.

**Fallbacks.** The classical point, with `rho = 1`, is used when the connection records
fewer than two terms, when `B` or `P` is zero or not finite, or when recording the terms
fails. Only emissive triangles redraw their point; point, spot, directional and
environment lights keep their proposals.

**Bidirectional sampling.** The [light-vertex strategy](#bidirectional-optical-connections)
reaches `y_1` with the classical light point, and its weight against next-event
estimation compares their densities. Wave-aware points are therefore drawn only where no
light vertex competes: at the first rough vertex, after a glass event, and everywhere
without `WT_BIDIRECTIONAL` `1` or `OpticalPathSampling` `Bidirectional`. The MIS weights
stay exact.

**Random dimensions.** One light point draws `LUDUS_WAVE_SAMPLING_DIMENSIONS` (22)
dimensions per vertex: `d_0` tests the classical point, and trial `k` takes its point from
`d_(3k-2)` and `d_(3k-1)` and its test from `d_(3k)`. The reference capture places the
block at `LUDUS_REFERENCE_WAVE_SAMPLING_FIRST_DIMENSION` after every vertex's coherence
dimensions; the template places it after its own coherence dimensions. Other dimensions
are unchanged, so classical and wave-aware captures share their paths and differ only in
the redrawn points.

**Cost.** Recording the terms runs the UTD edge walk of the selected operator once per
redrawn point, before next-event estimation, through the template's single solver call
site; it charges no visibility query. The lattice operator adds the UTD edge walk to its
kernel for these terms. Raw `LUHDR01` exports set flag 65536 for `WaveTerms`, which
requires an optical wavelength.

Engine helpers, in `wave_sampling.slang` and the scene interface, let other graphs use
the same proposal:

| Operation | Meaning |
| --- | --- |
| `TryMakeWaveSamplingConnection(scene, receiver, light, out chain)` | The straight connection from the centroid of `light`'s mesh triangle to `receiver`. Evaluate it with `EvaluateWaveEdgeChain(..., isRecordingTerms = true, terms, field)` |
| `MakeWaveTriangleSamplingModel(scene, triangle, terms, wavelengthWorld)` | The triangle's model for the recorded terms; `IsWaveSamplingRejecting` is false for a fallback |
| `SampleWaveSamplingBarycentric(model, classical, draws)` | The rejection procedure over `LUDUS_WAVE_SAMPLING_DIMENSIONS` draws, starting from the classical point |
| `EvaluateWaveSamplingDensityRatio(model, barycentric)` | `rho(b)`: multiply the classical density by it |
| `EvaluateMeshIncidentLight(scene, light, triangle, barycentric, receiver)` | The classical incident proposal of a mesh light at a chosen point of its triangle |

The implementation is original; no code of the authors' noncommercial `wave_tracer`
is incorporated. It adapts the rejection sampling of Shlomi Steinberg and Matt Pharr,
[Wave Tracing: Generalizing The Path Integral To Wave Optics](https://doi.org/10.1111/cgf.70322),
Computer Graphics Forum 45(2), e70322 (2026), Section 5.2.1 (Eqs. 15 and 16), from an
interaction's outgoing direction to next-event estimation's light point, with a
tighter bound, a capped trial count with its exact density, and UTD single-edge terms
for every operator. Thank you to the authors.

Evidence, on an Apple M5 with Metal:

- `wave_sampling_tests.cpp` (`[wave-sampling]`) checks the model on the CPU: the
  characteristic function against Simpson quadrature over the triangle within 1e-10,
  the closed-form `P` against the grid mean of `a(b)` within 2e-4, the density's
  normalization, a 4 by 4 histogram of 400,000 drawn points against `rho`, an unbiased
  estimate through the density, and the classical fallback.
- `reference_compute_tests.cpp` (`[wave-sampling]`) renders the double slit of the
  [diffraction scenes](https://github.com/The-Ludus-Project/Ludus/issues/1611) at their
  5 mm design wavelength: a 4 cm two-sided light shines through two 4 cm slits 20 cm
  apart onto a white wall, with the UTD operator. Classical and wave-aware captures share
  their paths, so the per-pixel differences of their Direct outputs carry only the
  redrawn points; their means are zero within four standard errors in every column and
  over the image. Over the image the difference is -0.00046 ± 0.0012 of a mean of 0.305 on
  the CPU oracle (16 by 8 pixels, 256 samples) and 0.000015 ± 0.00045 of 0.304 on the GPU
  (16 by 64 pixels). The GPU follows the oracle's wave-aware samples within 2.6e-7
  (root mean square 6.5e-8). Over eight seeds at 32 samples, the wave-aware points lower
  the pixel variance by a factor of 1.73 on the CPU oracle and 1.59 on the GPU. They cost
  more per sample: the GPU's efficiency, variance times time, improves by a factor of
  1.39 (0.29 s against 0.25 s per capture), and the CPU oracle's falls to 0.89 (0.47 s
  against 0.24 s).
- The raw-AOV scene (`[wave-sampling]`) runs wave-aware captures with the lattice and
  Fraunhofer operators, and a bidirectional capture with multiple-edge UTD; CPU oracle
  and GPU compute meet the bounds of the classical cases.
- `wave_scene_graph_tests.cpp` (`[wave-sampling]`) cooks the template with the UTD
  operator at a 1 mm optical wavelength, with `WT_WAVE_SAMPLING` `0` and `1`, and renders
  the same double slit at a fifth of its size. Every pixel sees one wall point, so the
  pixels are independent samples. The paired differences have zero mean within four
  standard errors: 0.00017 ± 0.00021 of 0.0128 between the slits' images, which only
  diffraction lights, and -0.0004 ± 0.0046 of 1.03 inside one image, over 32 by 32 pixels
  at 4 samples. The pixel variance falls by a factor of 1.67 between the images and 1.07
  inside one.
- The template's repeated-export check passes 64 runs in a row on Metal.

**Kernel size.** The per-program `ShadeWave` SPIR-V artifact, in bytes, for each operator
(`kernel_linking` `PerProgram`; the runtime package admits at most 2,097,152 bytes per
artifact). Without `WT_WAVE_SAMPLING` the model stage folds away, and every kernel stays
within 6.2 KB of the template before this change. With it, the other optical ray kernel
grows by up to 0.11 MB, to at most 0.73 MB, and the Geometric kernel is unchanged. No
out-of-line helper was added.

| `WT_OPTICAL_CONNECTION` | `WT_BIDIRECTIONAL` | Before | `WT_WAVE_SAMPLING` `0` | `WT_WAVE_SAMPLING` `1` |
| --- | --- | ---: | ---: | ---: |
| `0` (lattice) | `0` | 827,084 | 827,788 | 1,040,668 |
| `1` (UTD) | `0` | 865,216 | 859,040 | 970,592 |
| `2` (Fraunhofer) | `0` | 855,792 | 856,512 | 1,032,712 |
| `3` (multiple-edge UTD) | `0` | 932,520 | 933,224 | 1,044,916 |
| `0` (lattice) | `1` | 1,427,024 | 1,429,308 | 1,582,400 |
| `1` (UTD) | `1` | 1,465,156 | 1,460,560 | 1,512,324 |
| `2` (Fraunhofer) | `1` | 1,455,732 | 1,458,032 | 1,574,444 |
| `3` (multiple-edge UTD) | `1` | 1,532,460 | 1,534,744 | 1,586,648 |

## Spectral optical connections

Diffraction depends on the wavelength, so a white light's fringes separate into
colours. Steinberg and Pharr's Section 3 (*Dispersion and color*) treats wave optics
as spectral rendering, with emission and sensitivity spectra and wavelength-dependent
media; this section declares the integral that the template's `WT_SPECTRUM` `1` and
`ReferenceOpticalSpectrum::Visible` estimate. Each camera channel `c` of a pixel is

```text
I_c = integral over lambda in [380, 780] nm of s_c(lambda) * L(lambda) d lambda
L(lambda) = sum over paths of (product of U[f_i](lambda)) * U[L_e](lambda) * |u(lambda)|^2
```

- `s_c` is the camera's sensitivity: the CIE 1931 2° observer, from Wyman, Sloan and
  Shirley's fit, converted to linear sRGB with negative lobes clipped and each channel
  normalized so that a unit equal-energy spectrum reads white. It is the
  [spectral camera](render-graph-authoring.md#what-the-passes-compute) of the Steinberg templates, from one
  owner (`spectral_sensor.slang`, with the CPU twin `spectral_sensor.cpp`).
- `U[x](lambda)` uplifts an authored linear RGB value `x` to a three-band spectrum.
  The sensor reads back `x` within numerical precision when all three computed band
  values are nonnegative. Uplift clips negative bands to zero, so saturated inputs
  can shift. For example, pure red reads back with some green. Each light and
  emissive surface uses the uplift of its authored RGB as its emission spectrum
  `U[L_e]`. The scene format declares no other emission spectra.
  Each `f_i` is a path vertex's classical BSDF weight or a
  glass event's Fresnel weight, evaluated in RGB and uplifted at `lambda`. Products of
  uplifted factors are spectral products, so multiple bounces between coloured
  surfaces differ from the RGB profile's channel products.
- `u(lambda)` is the selected operator's field ratio of the light connection, or of the
  [relayed chain](#relayed-connections-through-glass), evaluated at the optical
  wavelength `W * lambda / 550 nm`. `W` is `WT_WAVELENGTH_NANOMETERS` or
  `OpticalWavelengthWorld`, the optical wavelength of 550 nm light. The scalar wave
  equation is unchanged when all lengths and the wavelength scale together, so a `W`
  above 550 nm renders the colours of the scene shrunk by `550 nm / W`. The UTD
  checks below use this to keep fringe phases exact in binary32.
- Glass relays propagate each leg at `lambda/n(lambda)`, and glass reflects and
  refracts at `n(lambda)`. A `Dielectric` or `ThinDielectric` declares its index as
  `n_d` and an Abbe number, evaluated by the two-term Cauchy equation
  ([dispersive dielectrics](../architecture/renderer-systems.md#dispersive-dielectrics)).
  Glass with a zero Abbe number keeps one index, and RGB transport (`WT_SPECTRUM` `0`,
  monochromatic captures) uses `n_d`.

Each path draws one wavelength, uniform over the 400 nm range, from its own random
dimension (`LUDUS_REFERENCE_WAVELENGTH_DIMENSION` in captures; after every vertex's
dimensions in the template). The estimate is `400 nm * s_c(lambda) * L(lambda)`.
Rough vertices, the camera path, light selection and the connection operators are
unchanged. Only their inputs are spectral. Directional lights and the environment
connect at the path's wavelength too, from their
[distant-source plane](#distant-and-environment-emission). The **Geometric** output samples the same wavelengths with binary
visibility. For wavelength-independent paths and weights with a single nonwhite
factor, its expectation agrees with the RGB profile when that factor's uplift
round-trips through the sensor. The **Transmission** output averages the
connection power over the sampled wavelengths.
The implementation is original. It departs from the paper in three ways:

- **One wavelength per path.** Hero wavelength sampling would multiply the cost of
  the optical connections, which dominate a sample. Colour noise therefore converges
  at the path rate.
- **Uplifted RGB inputs.** Emission and reflection spectra come from the three-band
  uplift, not from measured or analytic spectra.
- **Catalogue dispersion.** Dielectrics declare `n_d` and an Abbe number (two Cauchy
  terms), not measured or Sellmeier spectra.

Evidence for spectral connections, on an Apple M5 with Metal:

- `wave_tracing_parity_tests.cpp` (`[wave-spectral]`) checks that the CPU twin's
  sensor reads a unit equal-energy spectrum as white and uplifted colours back
  within `1e-3`, and runs the Slang camera on the GPU at 16 wavelengths, including
  both sides of the uplift's band edges and clamped band values. The GPU sensitivity,
  colour-matching values, uplift and wavelength draw agree with the CPU twin within
  `1e-5` relative. Its UTD and Fraunhofer sweeps also run the production kernels
  on a slit at 16 wavelengths across the spectrum (scaled from 5 mm at 550 nm), within the
  same `5e-4` field bound as the other connection parity cases.
- `reference_compute_tests.cpp` (`[wave-spectral][wave-utd]`) renders a white-light
  slit fixture: a point light 0.5 m before a 10 cm slit, and a white diffuse wall 1 m
  behind it, at 5 mm for 550 nm light. Each column's RGB, divided by the unobstructed
  geometric capture, is compared with the sensor-weighted spectral integral of
  Fresnel–Kirchhoff slit diffraction. That reference uses 200 midpoint wavelengths
  and Simpson Fresnel integrals, and shares no code with the operators. The bound is four standard errors of the
  one-wavelength estimate, from the same quadrature, plus 0.02 for the UTD operator's
  agreement with Fresnel–Kirchhoff diffraction. The fringes are coloured: the
  analytic red and blue differ by up to 0.230 of the unobstructed power. At 4096
  samples per column the CPU oracle stays within 0.105 of the analytic value (52% of
  its bound). At 65,536 samples per column the GPU stays within 0.025 (39%), and its
  strongest tint is -0.230 against the analytic -0.230. CPU and GPU follow the same
  samples and agree within `2e-5`.
- The raw-AOV scene (`[wave-spectral]`) and the glass-sphere relays (`[wave-relay]`)
  run spectral captures with each operator. CPU oracle and GPU compute meet the same
  bounds as their monochromatic cases; on the raw-AOV scene every radiance component
  agreed within `1e-5`.
- Dispersion: `reference_compute_tests.cpp` and `wave_scene_graph_tests.cpp`
  (`[dispersion]`) render a white strip through a flint prism (pbrt-v4's `glass-F11`)
  with the CPU oracle, the GPU reference and the template. Each column matches the
  analytic spectral integral of the refracted rays that land on the strip within four
  standard errors plus 0.01 (captures) or 0.02 (template), and the columns sweep from
  violet to red. A nondispersive control at the same `n_d` stays white, and RGB
  captures equal the nondispersive glass's bit for bit
  ([dispersive dielectrics](../architecture/renderer-systems.md#dispersive-dielectrics)).
- `wave_scene_graph_tests.cpp` renders the spectral template. A single spectral sample can leave a channel dark where
  the sensor does not respond, so these checks use the channel sum, and the glass-relay case compares image means. The
  unobstructed Optical and Geometric outputs sample the same wavelengths and agree within 1%.

## CPU oracle and validation

Set `ReferenceCaptureDescription::OpticalWavelengthWorld` to a positive wavelength
in metres to select the same connection profile in reference captures. Zero
preserves the geometric reference profile. `ReferenceCaptureDescription::OpticalConnection`
selects `AngularSpectrum` (the default), `UtdEdgeDiffraction`,
`UtdMultipleEdgeDiffraction` or `FraunhoferEdgeDiffraction`. An edge operator
requires a positive wavelength.
`ReferenceCaptureDescription::OpticalSpectrum` selects `Monochromatic` (the
default, one wavelength) or `Visible`, the [spectral integral](#spectral-optical-connections)
of the template's `WT_SPECTRUM` `1`; `Visible` without a wavelength is rejected.
Select `CpuOracle` or `GpuCompute` and `UniformArea` light
sampling; incompatible native-query or resampled requests reject explicitly.
`GpuCompute` evaluates these connections only in the `renderer_reference_optical`
kernel: cook it beside `renderer_reference` and pass it to the four-argument
`EnableReferenceRendering`, or an optical capture reports `Unsupported`. See
[GPU-compute reference](../architecture/renderer-systems.md#gpu-compute-reference).
Changing the wavelength, operator or spectrum resets progressive accumulation.
Before comparing [bidirectional](#bidirectional-optical-connections) or
multiple-edge captures, check the [LUHDR01 settings](../architecture/renderer-systems.md#raw-capture-and-installed-sdk)
that each file records and the polarimetric ones it omits.

The existing scene benchmark accepts an optional final wavelength in nanometres:

```sh
ludus_reference_benchmark COOKED_SCENE 64 32 16 3 cpu 1 550
ludus_reference_benchmark COOKED_SCENE 64 32 16 3 gpu 1 550
```

`LUDUS_REFERENCE_BENCHMARK_OUTPUT` saves raw linear RGB for matched comparisons.
`LUDUS_REFERENCE_BENCHMARK_OPTICAL_CONNECTION=utd` selects the UTD connection and
`fraunhofer` the Fraunhofer connection; `angular-spectrum`, the default, selects the
lattice.
The benchmark retains authored analytic lights and HDR environments. It does not
add lights when the authored scene is dark.

Primitive regressions cover off-axis geometry, clipped extrema and degenerate
rays; BVH queries are compared with brute force. CPU/GPU tests compare region
membership, complex fields and raw reference AOVs. Analytic fixtures test an
unobstructed beam, an opaque screen, the quarter-power half-plane boundary,
cross-opening interference and propagation through two separated regions. A
cooked production-graph regression checks authored lighting and diffraction in
geometric shadow. The Metal compiler boundary preserves emitted SPIR-V
`DontInline` controls for the optical solver, traversal and FFT routines. Keeping
these routines isolated prevents live-state corruption in a merged ray kernel;
before MSL translation the helper gives those functions unique portable debug
names, including scoped Slang names such as `GraphSource0.ShadePolygonalLights`.
Only `OpName` strings change; function identities, controls, instructions and
resource interfaces remain intact. Other helpers retain their inline policy.
The translated helper gate and cooked staircase capture cover this path. The
former manually authored Gaussian-aperture graph remains
a test fixture, with its separate analytic Fresnel and double-slit checks.

The macOS Metal validation uses the existing cooked scenes with their authored
camera, geometry, reflection materials, alpha/normal/emission maps and lights.
Raw linear RGB comparisons at 550 nm and three surface vertices give:

| Scene | Triangles | Capture | RGB RMSE | Maximum component difference |
| --- | ---: | --- | ---: | ---: |
| staircase2 | 28,815 | 64 × 32, 16 spp | 0.000552 | 0.0324 |
| Bistro | 2,838,960 | 32 × 16, 8 spp | 0.0000256 | 0.000788 |
| Sponza | 3,747,018 | 32 × 16, 8 spp | 0.000000000813 | 0.0000000152 |

The scene checks admit RMSE below 0.001 and relative mean radiance difference
below 0.1%; these are numerical comparisons of matched inputs, without denoising
or temporal reuse. Rare float32 surface-path branch differences prevent a uniform
per-pixel bound as tight as the analytic field fixtures. Sponza's authored mean
radiance is about 0.000000882, so that capture mainly establishes geometry and
material compatibility, not a strong illuminated diffraction test. The small
analytic and authored-point-light fixtures establish nonzero diffraction and
cross-opening interference. The graph scene adapter also retains zero-area primitive diagnostics and shares
camera-relative inversion with the deferred renderer, so a distant conventional
camera is admitted without changing its authored view. Local Metal evidence does
not qualify physical Vulkan, browser or editor interaction paths.

`wave_tracing.hpp` also exposes allocation-free Gaussian moment propagation
(Eqs. 20–21) and a float64 Fresnel aperture oracle. These retain independent
numerical checks; an aperture-only result does not establish scene capability.

## Check a diffraction render's power budget

For a lossless PEC screen, use [Wave power](editor-workspace.md#measure-wave-power-around-a-pec-screen)
to integrate coherent flux on every side of the screen. A wall capture
alone cannot establish conservation when waves reflect or escape sideways.

Render an absorbing mask and an unobstructed control with the same source,
camera and uniform Lambertian receiver on a world XY plane. Use a finite beam
and frame a receiver large enough to capture it and the diffracted lobes. The
receiver must fill the image and have the same reflectance in both scenes.
Exclude other surfaces from the camera view and disable environment light,
receiver emission and indirect lighting. Choose the radiance output and turn off
debug colouring. Use the [capture workflow](editor-workspace.md#capture-the-render-graph)
to export completed scene-linear `.luhdr` or `.lurgcap` files.

Supply the fraction of incident power that passes through the mask, determined
independently from illumination on the aperture plane. Integrate the incident
irradiance over the openings and divide by its integral over the whole beam.
A straight half-plane through the centre of a symmetric beam gives 0.5. The
physical width of a slit alone does not determine this fraction.

```sh
python3 scripts/check-render-power masked.lurgcap open.luhdr \
  --receiver-z -1 --channel red --expected-fraction 0.5 --tolerance 0.01
```

The tool projects the pixel corners onto the receiver and sums scene-linear
radiance times the resulting world-space pixel area. On a uniform Lambertian
receiver, reflected radiance in a channel is incident irradiance times the same
reflectance over pi in both captures, so this factor cancels in the power ratio.
Choose a channel with signal in the open capture. The JSON report gives the measured
and expected fractions of open power and the signed residual. A tolerance of
0.01 allows one percentage point of open power on either side of the expected
fraction. Exit codes are 0 within tolerance, 1
outside it, and 2 for invalid inputs.

The border fraction reports the share of measured power in the outer 5% of rows
and columns on each side, rounded up to whole pixels. Widen the camera and
receiver until the integrated fractions stabilize, and verify convergence with
resolution and sample count. The budget covers the framed receiver and uses
one radiance value per pixel. See [Steinberg et al., *A Free-Space Diffraction BSDF*,
supplemental Eq. S1.4](https://research.nvidia.com/labs/rtr/publication/steinberg2024diffraction/steinberg2024_fsd_supplemental.pdf).

To locate excesses and deficits, add a third capture using **`--expected-capture`**.
Use an independent expected diffraction pattern for the same mask, source,
receiver, camera and resolution, exported as a completed linear capture. The
unobstructed control sets the overall scale. The expected diffraction capture
sets how the transmitted power should be distributed.

```sh
python3 -m pip install Pillow
python3 scripts/check-render-power masked.lurgcap open.luhdr \
  --receiver-z -1 --channel red --expected-fraction 0.5 --tolerance 0.01 \
  --expected-capture expected-masked.luhdr --heatmap residual.png
```

The tool scales the expected pattern to the independently supplied transmitted
fraction. Each pixel's residual is the difference from that pattern times its
receiver footprint area, divided by the open capture's integral. Orange is
excess, blue is deficit, and black is an exact match. The brightest colour in
each report uses a common scale for both signs, set by the largest absolute
pixel residual. The JSON gives this scale, the locations of the strongest
excess and deficit, and their totals across the image. Their difference is the
whole-image residual, so a passing power budget can still have visible
mismatches. The unscaled integral of the expected capture is reported for
checking its original normalization. Omit `--heatmap` to get the spatial
numbers without Pillow.
