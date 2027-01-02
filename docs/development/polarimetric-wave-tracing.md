# Polarimetric wave tracing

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

## Representation

Light is described by Stokes vectors `S = (S0, S1, S2, S3)` and scattering by Mueller
matrices, as in the
[`steinberg-physical-optics` template](render-graph-diffraction-templates.md#render-practical-physical-optics), whose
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

## Frames and the rotation between vertices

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

## Mueller matrices of the events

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

## Phase matrices of volume events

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

## Smooth conductors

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

## Spectral conductor indices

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

## Sources and sensor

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

## Circular and elliptical polarization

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

## Birefringent plate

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

## Connection operators and polarization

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
the light. A light vertex of a [bidirectional connection](wave-optics-rendering.md#bidirectional-optical-connections)
scatters it at the receiver towards the vertex, then at the vertex towards its
light. [Wave-aware light sampling](wave-optics-rendering.md#wave-aware-light-sampling) draws the light point
from the scalar interference proposal; the polarization factor is part of the
integrand, and the estimator divides by the proposal's exact density, so the
estimate stays unbiased.

## Conducting edges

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

## Evidence for conducting edges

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

## Frame and grazing singularities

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
  [astigmatic](wave-optics-rendering.md#astigmatic-relays), is exactly isotropic in binary32. The envelope cone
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

## Approximations and omissions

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

## Evidence for polarimetric wave tracing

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
- The [wave-aware light sampling](wave-optics-rendering.md#wave-aware-light-sampling) double slit, repeated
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
