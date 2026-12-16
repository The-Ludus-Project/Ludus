# ADR 0030: Share atmospheric lighting in the default raster renderer

## Status

Proposed for [#3568](https://github.com/The-Ludus-Project/Ludus/issues/3568).
The [current atmosphere design](../architecture/renderer-systems.md#clear-sky-atmosphere-design)
remains the baseline until each replacement qualifies. This decision covers
the default raster renderer in the Editor and runtime. It leaves the CPU and
GPU reference integrals and authored World data unchanged.

## Context

The Lagazuoi trail has large areas of exposed rock. Two nearby points can see
nearly the same sky. A point just inside a hut can see a very different part of
that same sky. We need to reuse sky radiance without letting light through a roof.

[The shared direction table](https://github.com/The-Ludus-Project/Ludus/pull/3565)
already computes radiance once per view for 64 directions. The reduced grid
still tests visibility per receiver. Pixels that cannot reuse a grid estimate
repeat that work at full resolution. Surface shading also filters reflections
and integrates the air between the camera and the surface. Counting triangles
or timing the grid alone misses those costs.

## Decision

Use dynamic image-based lighting. Separate incident sky radiance, local
visibility and transport along the camera ray. For diffuse irradiance at a
surface, the integrand is sky radiance times directional visibility times the
positive cosine with the surface normal. Only the first factor is shared
across the view under the current observer approximation.

| Resource | Rebuild or update when | Consumer |
| --- | --- | --- |
| HDR lighting environment | Observer altitude or local up, atmospheric state, celestial illumination or effective cloud inputs change | Diffuse and specular filters |
| Diffuse coefficients and specular mip chain | Environment generation or filter parameters change | Surface lighting |
| Material integration table | BRDF definition or parameterization changes | Specular lighting |
| World-space directional visibility | Caster coverage, mesh, transform, opacity or residency changes | Diffuse and specular visibility |
| Aerial perspective volume | Camera, projection, depth distribution or contributing medium and light inputs change | Composition at surface depth |

### Share the incident light

Build a linear HDR environment from the sky-view table and the existing
[cloud lighting model](../architecture/world-environment.md#light-under-clouds).
Keep each authored Sun and Moon as a separate analytic direct light with its
own visibility. Exclude disks accounted for by direct lights from the lighting
environment. Retain the visible disks in the sky draw. Preserve the existing
environment path in Worlds without an Atmosphere.

Key reuse by evaluated inputs. Turning the camera in place can reuse the
world-oriented environment. Two views at different altitudes may need separate
environments. A changing sky may require a rebuild every frame. Publish the
source and its filters as one complete generation, track GPU readers through
retirement and use the current evaluator when a matching generation is missing.
Account for simultaneous generations, rebuild work and fallback use. Any
quantization or delayed update needs measured error bounds under motion.

### Filter once for exposed surfaces

Project the environment into nine RGB spherical harmonic coefficients through
degree two. Apply the diffuse cosine convolution once and evaluate irradiance
with the world normal. Apply the material's diffuse response once. For
reflections, prefilter a GGX environment mip chain and combine a lookup by
reflection direction and roughness with a BRDF table indexed by view cosine
and roughness. Match the material's roughness convention and sharp reflection
limit. Validate grazing views and bright horizon features separately.

### Preserve directional occlusion

Use the exposed result only where coverage establishes an open sky. A scalar
ambient occlusion factor cannot distinguish a doorway facing the bright sky
from one facing away. Nine coefficients for smooth irradiance do not bound the
error of a narrow opening.

Prototype a bounded world-space cache of directional masks or transfer
coefficients. Retain distant terrain blockers and refine near structures.
For partial coverage, combine visibility with incident directions before
diffuse integration and account for occlusion over the reflection lobe
separately. Do not attenuate an already masked result twice. Keep direct
shadows, sky terms and bounce independently inspectable.

A Sun change reuses visibility. A moving shutter invalidates affected receivers,
including those outside its own bounds. Camera movement can request new regions.
Use the existing directional evaluator at uncertain boundaries, on misses and
while invalidated regions rebuild. Count these pixels and time the fallback.
Choose the representation and resolution using the
[large-world visibility tests](../architecture/renderer-systems.md#diffuse-sky-visibility).

### Composite the air once

Integrate transmittance and in-scattered radiance into a camera-aligned 3D
volume with denser sampling near the eye. At the surface depth, multiply
surface radiance by transmittance and add in-scattering. Respect ground and
shell intersections, cloud ordering and transparent surface depth. Keep sky
pixels on the sky path. Use direct integration where interpolation exceeds
the accepted error, including near the horizon.

## Consequences and alternatives

A constant ambient term loses time-of-day colour and directionality. A skybox
alone supplies neither roughness filtering nor local occlusion. Repeating
directional integration everywhere provides a useful comparison path but
couples cost to screen coverage. Caching adds memory, synchronization and
refresh spikes. A compact visibility representation and split-sum reflections
are approximations. Retain the baseline until comparisons justify each switch.

## Rollout and acceptance

1. Instrument a pure raster baseline, then add direct shadows, sky visibility,
   diffuse, specular, aerial perspective, post-processing and Editor overlays
   separately. Use controlled toggles for diagnosis only. Report GPU intervals
   without summing overlapping scopes.
2. Implement the [shared environment](https://github.com/The-Ludus-Project/Ludus/issues/3569)
   before [surface filters](https://github.com/The-Ludus-Project/Ludus/issues/3570).
   [Visibility](https://github.com/The-Ludus-Project/Ludus/issues/3571) and
   [aerial perspective](https://github.com/The-Ludus-Project/Ludus/issues/3572)
   can be evaluated independently against the existing paths.
3. Set linear error and temporal stability tolerances before tuning. Compare
   matched captures with the baseline and converged controls. Use independent
   geometry rays at the same 64 directions to isolate spatial errors. Test
   noon, sunset, overcast, roughness sweeps, roof edges, moving shutters and
   camera cuts. Check [shadowed terrain](https://github.com/The-Ludus-Project/Ludus/issues/3537).
   Reject visible leaks, lag, popping or lost reflection detail.
4. For [#3555](https://github.com/The-Ludus-Project/Ludus/issues/3555), require
   whole-frame GPU p95 **below 16.67 ms** on Apple M5 Metal at native
   1868 × 1534 with the saved Lagazuoi camera, selection, lights, Fast AA and
   overlays intact. Record repeatable before/after distributions including
   refresh frames, slow-frame pass breakdowns and memory. A steady-state
   average or an isolated pass improvement cannot qualify the change.
   Record backend and capability evidence in the
   [GPU coverage ledger](../development/gpu-coverage-ledger.md).

## References

- Ramamoorthi and Hanrahan, [An Efficient Representation for Irradiance Environment Maps](https://graphics.stanford.edu/papers/envmap/) (2001).
- Karis, [Real Shading in Unreal Engine 4](https://blog.selfshadow.com/publications/s2013-shading-course/karis/s2013_pbs_epic_slides.pdf) (2013).
- Hillaire, [A Scalable and Production Ready Sky and Atmosphere Rendering Technique](https://sebh.github.io/publications/egsr2020.pdf) (2020).
