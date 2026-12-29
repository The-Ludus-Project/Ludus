# RT1 reference renderer architecture and qualification

RT1 estimates scene-linear radiance for a frozen scene and a specified transport
model. Use it to judge a lighting or material change only after checking three
things. Does the model represent the effect? Do the implementations agree on
the same inputs? Is the sampling error small enough to resolve the change?

For example, a selected seed found the filament in
[Rough Flower](../development/benchmark-scenes.md#check-the-flower-viewport-and-filament-path).
That proves a path reaches the light. It tells us little about the brightness
of the lamp. The [neutral room](../examples/reference-scene.md#neutral-room-results)
has a stronger result for a narrower question. Independent renders at two
depths test regional means for matched materials.

## From a World to a capture

1. **Admit the scene.** The [World capture window](../development/editor-workspace.md#reference-capture-of-the-viewport)
   supplies the camera and extracted scene. An [SDK consumer](../examples/reference-scene.md#prepare-the-sdk-and-tools)
   can supply a cooked scene. Enable reference rendering before creating meshes
   and materials so the renderer retains the inputs for the selected traversal.
   Check resource readiness, memory budgets and the
   [frozen profile](renderer-systems.md#reference-workflow-and-frozen-profile).
2. **Freeze the integral.** `BeginReferenceCapture` retains the snapshot and
   copies settings. Keep the original assets, light inputs and camera with the
   scene digest. Record the profile, sampler, mip, depth, roulette, range, seed,
   extent and sample target. A digest alone cannot reconstruct the scene.
3. **Advance the job.** Call `AdvanceReferenceCapture` between frames. Setup
   may finish before any sample commits. At a surface the
   [integrator](renderer-systems.md#progressive-reference-integrator) accounts
   for emission, estimates incident light with visibility, then samples a
   continuation. [Random coordinates](renderer-sampling.md#random-coordinates-and-sample-patterns)
   bind draws to the pixel, sample and dimension across schedules.
4. **Read committed results.** Poll progress with `GetReferenceCaptureInfo`.
   GPU pixel readback can trail device progress. Check the final counts from
   `CopyReferencePixels` before comparing images. Keep the raw component
   outputs for diagnosis. The [LUHDR export](renderer-systems.md#raw-capture-and-installed-sdk)
   stores total RGB means and counts. Exposure and denoising belong to display.
5. **Continue or replace.** Raising only the target continues accumulation.
   Changing the camera, snapshot or integrator resets it on an accepted
   update. A rejected update preserves the job. Release stops future work.
   The RHI retains submitted work through completion.

| Traversal | Intersection and visibility | Transport and accumulation | What a comparison with the CPU oracle tests |
| --- | --- | --- | --- |
| `CpuOracle` | CPU world-space bounding volume hierarchy and double-precision triangle edge tests | CPU | Repeatability, schedule independence and continuation |
| `NativeQueries` | Optional hardware queries over native acceleration structures, with batched results read back | CPU | Whether changing traversal changes the CPU paths |
| `GpuCompute` | Compute shader walks a packed hierarchy | GPU trace and reduction passes, explicit readback | The paired implementation including device traversal, shading and accumulation |

A caller explicitly selects a supported traversal. Compute needs storage and
the [cooked kernels](renderer-systems.md#gpu-compute-reference) even on a
device with native rays. Capability rejection must be visible. Preserve the
[CPU and GPU acceptance contract](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement)
for every transport change. The interactive viewport, GPU preview, authored
render graphs and Play have their own rendering paths. A successful RT1 export
qualifies only the capture.

## Choose a comparator

| Question | Existing check | Limit on the conclusion |
| --- | --- | --- |
| Does a bounce carry the expected energy? | [Closed enclosure](renderer-systems.md#successive-diffuse-bounces-in-a-closed-enclosure) and [GGX furnace](renderer-systems.md#multiple-scattering-ggx-profile) | Match the depth and scattering profile. Single and compensated GGX have different targets. |
| Do CPU and GPU implement the same estimator? | [Raw component comparisons](renderer-systems.md#gpu-compute-reference) with matched inputs and multiple seeds and depths | Matching implementations can share a model error. |
| Does the model agree with an independent calculation? | [pbrt-v4 room](../examples/reference-scene.md#match-the-conventions) and [slab comparator](renderer-systems.md#plane-parallel-slab-comparison) | State conversion choices, boundary conditions and the range tested. |
| Is the result stable enough to compare? | [Independent runs and receiver bias](renderer-systems.md#advisory-rt1-receiver-bias-trial) | Report regional uncertainty and outliers. A low whole-image error can hide missed contributions. Repeated runs can agree and still miss light, so [confirm a region with a second strategy](../development/benchmark-scenes.md#how-a-region-qualifies). |
| Can the installed app reproduce the result? | [Prepared scene acceptance](../examples/reference-scene.md#full-prepared-scene-renderer-acceptance) and [device ledger](../development/gpu-coverage-ledger.md#ledger) | Record the binary and bundle, adapter, driver, backend and capability. A software run covers only that adapter. |

## Feature boundaries

| Input | What RT1 can evaluate | Where the comparison stops |
| --- | --- | --- |
| Geometry and textures | Frozen triangle instances with retained texture data and a [fixed capture mip](renderer-systems.md#reference-workflow-and-frozen-profile) | No per-ray footprint selection. The [footprint probes](renderer-systems.md#fixed-mip-footprint-probes) found no lasting error at mip 0 and defer it. A static capture cannot qualify animated refits. |
| Sky lighting | [Resolved sky and attenuated sunlight](renderer-systems.md#reference-capture-of-an-atmosphere) at the observer | Celestial disks appear on primary misses. Aerial perspective along scene segments and disk images through glass remain outside this model. |
| Glass | [Smooth interfaces](renderer-systems.md#smooth-dielectric-reference) and [isotropic rough solid glass](renderer-systems.md#rough-solid-glass) | Excludes rough thin sheets and anisotropic rough transmission. |
| Skin | [Diffusion with a finite-slab correction](renderer-systems.md#finite-slab-correction) | Transmission above base colour 0.79 and curved or folded features. See the [support decision](#material-support-decision). |
| Participating media | [One homogeneous medium](renderer-systems.md#homogeneous-single-scattering-medium-reference) with absorption and single scattering on CPU and GPU compute | No overlapping media, density field or continuation from a scattering event. Check [optical restrictions](renderer-systems.md#polarized-medium-scattering-in-optical-captures) separately. |
| Complex emitters | [Converted glass fixtures](../development/benchmark-scenes.md#glass-chandelier-in-a-cornell-box) with direct controls and [regional targets](../development/benchmark-scenes.md#difficult-lighting-targets) | Keep the converted material and emitter scale fixed. The Flower camera image is unresolved. RT1 does not resolve the [SMS slab caustic](../development/benchmark-scenes.md#which-sampler-the-sms-slab-needs). Shadow rays still [lose light from micrometre-scale emitters far from the world origin](renderer-systems.md#exclude-a-shadow-rays-own-endpoint). A published image with different materials is a visual comparison only. |

## Material support decision

Use this table to decide whether the paired reference can judge a material edit.
**Judge** means that a capture of the declared model can decide an edit in the
stated range. The linked section records the checks behind it. The skin, texture,
medium and coated-diffuse rows compare with an independent result. The coated
conductor and rough glass rest on matched CPU and GPU paths and on consistency
checks, so treat a surprising result there as a reason to check the model. The physical evidence is from Apple M5 Metal unless the linked section
names another device. Other backends are listed in the
[GPU ledger](../development/gpu-coverage-ledger.md#ledger).

| Profile | Decision | Do not judge | Refused at admission |
| --- | --- | --- | --- |
| [Metallic/roughness and conductors](renderer-systems.md#typed-diffuse-and-conductor-reference-materials) | Judge under the profile named in the capture. | Rough metal brightness under single scattering, which loses energy. Use the [compensated profile](renderer-systems.md#multiple-scattering-ggx-profile). | GPU previews with the compensated profile |
| [Project BRDF](renderer-systems.md#project-brdf-programs) | Judge the version 1 cosine-power program. [#1310](https://github.com/The-Ludus-Project/Ludus/issues/1310) owns the remaining Editor evidence. | Fit to a measured material | Programs outside the versioned schema |
| [Coated diffuse](renderer-systems.md#non-scattering-coated-diffuse-reference) and [coated conductor](renderer-systems.md#coated-conductor-layer) | Judge the ten-event layer model with a non-scattering coat. | Deeper interreflection in the coat, or refraction displaced across the surface | A scattering coat, which has no parameter |
| [Smooth glass](renderer-systems.md#smooth-dielectric-reference) and [isotropic rough solid glass](renderer-systems.md#rough-solid-glass) | Judge closed solids and smooth thin sheets. | Efficiency of small lights behind rough glass, which only continuation finds | Rough thin sheets, anisotropic rough transmission, absorption inside the material |
| [Skin, reflection](renderer-systems.md#finite-slab-correction) | Judge flat slabs of any thickness at every tested base colour (0.014–1): error at most 0.0029 in `πL/E`. | Curvature, folds and grazing views, which the slab fit does not cover. Human skin, which needs measured coefficients. | A medium, resampled light estimators, optical wavelengths and native ray queries |
| [Skin, transmission](renderer-systems.md#finite-slab-correction) | Judge flat slabs up to base colour 0.79: error at most 0.0027. | Base colours above 0.79. At 0.85–1 the far face is up to 0.076 too dark at intermediate depths. | As for reflection |
| [Textured base colour](renderer-systems.md#fixed-mip-footprint-probes) | Judge at mip 0 with jittered pixels, near, far and at grazing angles. | A coarser `TextureMip` or `CenterRays`, which change the integral. Filtered normal or roughness maps. | A mip without retained CPU texels |
| [Homogeneous medium](renderer-systems.md#homogeneous-single-scattering-medium-reference) | Judge absorption and single scattering in one closed region. [#1395](https://github.com/The-Ludus-Project/Ludus/issues/1395) owns further work. | Dense media, where multiple scattering matters | Open or inconsistently wound boundaries, and skin in the same capture |

Exploratory [polarized media](renderer-systems.md#polarized-medium-scattering-in-optical-captures),
wave transport and birefringent plates have their own sections and do not extend
these decisions.

The slab and texture rows are the ones that
[REF4](https://github.com/The-Ludus-Project/Ludus/issues/3841) changed. Their evidence is:

| Profile | Independent result | Paired CPU and GPU | Negative admission test in `ludus_renderer_render_tests` or `ludus_renderer_tests` |
| --- | --- | --- | --- |
| Skin | [Sweep of 156 albedo and thickness cells](../assets/renderer/reference-skin-slab-sweep.json) | [Six slabs in RGB](renderer-systems.md#metal-finite-slab-validation), CPU/Metal means within 0.000026 and [CPU/Vulkan](renderer-systems.md#vulkan-finite-slab-validation) within 0.000029 | "Reference skin rejects unsupported profiles and preserves the active capture" and "Native reference queries admit zero-distance skin and reject subsurface skin" |
| Texture | [Image-space integral of each pixel](renderer-systems.md#fixed-mip-footprint-probes) | Near, far and two grazing probes at five settings | "RT1 fixed-mip opacity retains texture views and refuses unavailable content", which rejects a missing mip and keeps the completed capture |

## Diagnose traversal disagreement

Start with the [installed Staircase2 procedure](../examples/reference-scene.md#full-prepared-scene-renderer-acceptance).
The [recorded dense runs](../examples/reference-scene.md#recorded-acceptance-and-remaining-gap)
show how to separate a self-hit from different shading on coincident faces.
The driver retains the eight largest errors in `native-parity.json`. When more
pixels fail, compare every pair of raw LUHDR pixels with the same tolerance.
The [installed regression report](../examples/reference-scene.md#reproduce-an-rt1-regression)
identifies the first failing running mean for a mismatched pair. To isolate the
underlying ray and bounce, continue with the following investigation.

1. Confirm matching scene and sample identities. Reproduce the small control
   and the dense case. Preserve both attempts and the original tolerance.
2. For each outlier, find the first sample and bounce where the paths differ.
   Feed both traversals the same incoming ray, including the origin offset,
   direction, interval and ray kind. Once directions diverge, later hit
   differences cannot isolate traversal.
3. Compare visibility, instance and primitive, distance, barycentrics and
   opacity. For coincident candidates, check whether the chosen surface changes
   the normal, material or next ray. If hits agree, compare random dimensions,
   proposal densities, weights and the first differing radiance component.
4. Reduce each cause to a regression with an independently known answer.
   Recheck both sizes, all committed counts and invalid contributions.
   Leave unresolved cases visible. Repeat paired CPU and GPU compute tests
   for any shared change.

## Qualification roadmap

[REF0](https://github.com/The-Ludus-Project/Ludus/issues/3836) defines this
plan. The rows group work by decision. [Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1)
owns status, priority and prerequisites. The [RT0–RT4 renderer milestones](renderer-systems.md#ray-milestones-and-evidence)
retain their existing scope.

| Work | Evidence needed to close the question |
| --- | --- |
| [REF1 · Native traversal](https://github.com/The-Ludus-Project/Ludus/issues/3838) | Explain the dense Staircase2 failures and pass the original installed comparison with reduced regressions. |
| [REF2 · Diagnostics and regressions](https://github.com/The-Ludus-Project/Ludus/issues/3839) | Reproduce a failed fixture from its report, including a negative control. [Selected-path inspection](https://github.com/The-Ludus-Project/Ludus/issues/2355) can proceed independently of the repair. |
| [REF3 · Capture reliability](https://github.com/The-Ludus-Project/Ludus/issues/3840) | Use the [World and installed SDK replay](../examples/reference-scene.md#replay-a-saved-world-after-cancellation) to exercise [dispatch budgets](https://github.com/The-Ludus-Project/Ludus/issues/3256), cancellation, reset and publication in the Editor and SDK. Report [physical coverage](../development/gpu-coverage-ledger.md#ledger) by fixture. |
| [REF4 · Material fidelity](https://github.com/The-Ludus-Project/Ludus/issues/3841) | Recorded in the [support decision](#material-support-decision). The [slab fit](https://github.com/The-Ludus-Project/Ludus/issues/3793) is recalibrated, and [footprint filtering](https://github.com/The-Ludus-Project/Ludus/issues/1430) is deferred until a World capture needs it. The new fit also passed on [physical Vulkan](renderer-systems.md#vulkan-finite-slab-validation); [Direct3D 12 and WebGPU](https://github.com/The-Ludus-Project/Ludus/issues/4325) remain. |
| [REF5 · Difficult lighting](https://github.com/The-Ludus-Project/Ludus/issues/3842) | [Decisions published](../development/benchmark-scenes.md#difficult-lighting-targets). The [Chandelier](https://github.com/The-Ludus-Project/Ludus/issues/3760) walls have targets. [Flower escape](https://github.com/The-Ludus-Project/Ludus/issues/3779) is measured separately from receiver and image accuracy. |
| REF6 · [Dynamic scenes under RT3](https://github.com/The-Ludus-Project/Ludus/issues/1249) | Compare pose updates with full rebuilds and measure peak overlap memory. [Instanced foliage](https://github.com/The-Ludus-Project/Ludus/issues/3027) has its own capacity test. |

Publish results for the exact fixture and revision. Record capability gaps and
follow-ups in the [GPU coverage ledger](../development/gpu-coverage-ledger.md#accept-gpu-work-per-backend-and-capability).
A pass at one size, depth or device leaves the other cases open.
