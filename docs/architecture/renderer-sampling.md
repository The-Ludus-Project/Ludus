# Renderer Sampling Architecture

The Veach–Guibas MIS render graph exposes a project-authored continuous
continuation proposal. The other proposal roles and sample-pattern
experiments below describe future work.

Sampling has three independently useful controls. A sample pattern determines
how coordinates are distributed across pixels, samples, and dimensions. A
proposal maps those coordinates to an outcome and provides its probability.
An estimator uses that probability to weight the outcome's contribution.
Render-graph templates expose a named proposal where changing it can improve
variance while preserving the integral. Authors can also experiment with
sample patterns and estimators at their respective boundaries.

## Ownership

| Responsibility | Owner | Examples |
| --- | --- | --- |
| Random words, addresses, and unit coordinates | FoundationMath | Existing PCG32 stream and Philox addressed sampling |
| General distributions and geometric mappings | FoundationMath | Bounded integers, uniform disk area, normal pairs, prepared weighted categorical selection |
| Relationships among pixel, path, and frame samples | Renderer | Independent Philox baseline, stratification, scrambled Sobol, spatiotemporal blue noise |
| Scene-dependent proposals | Renderer and project shaders | Continuation directions, BxDF lobes, light selection, emitter points, environment directions |
| Estimation and reuse | Integrator or render-graph passes | Throughput, MIS, RIS, ReSTIR, visibility, and history |

```text
Sample identity → sample pattern → unit coordinates
                                           ↓
Shading context and parameters  →  proposal draw and probability
                                           ↓
                                   estimator or resampling
```

[Randomness](randomness.md) owns generator behavior, key/address layout,
determinism, and the shared CPU and shader primitives. Scene lookup, lights,
and query budgets come from the [scene shader contract](shared-scene-shader-contract.md).
The [renderer systems contract](renderer-systems.md) owns the reference
integrals and the GPU and CPU parity requirements. The separation between
unit coordinates and their use follows the sampling interface described by
Matt Pharr, Wenzel Jakob, and Greg Humphreys in
[*Physically Based Rendering*, 4th ed., §8.3](https://www.pbr-book.org/4ed/Sampling_and_Reconstruction/Sampling_Interface).

## Random coordinates and sample patterns

Use the existing independent Philox pattern as the baseline. A pass allocates
dimensions by purpose, such as camera jitter, light selection, emitter
coordinates, and continuation. Its schema records each block's width and
grouping. A two-dimensional request identifies coordinates used together,
which lets a pattern stratify them jointly. Pixel or work-item identity,
sample ordinal, purpose, and pass or path-event scope determine addressed
draws. Existing sequential shader draws consume a cursor in the invocation
context. Reserve disjoint addresses when a pass mixes sequential draws and
explicit blocks.

A sample pattern declares its valid sample counts and dimension groups,
randomization, table or resource requirements, and what happens when it
exhausts its range. For example, a stratified group declares the sample count
and jitter distribution. A blue-noise profile declares its spatial and
temporal indexing and repeat period. Each profile specifies the probability law
of coordinates used by the estimator, including any correlations that affect
joint or conditional proposals. Changing a pattern needs evidence that the
configured estimator still integrates the same quantity. Stratification,
importance sampling, and their separate effects on variance are described in
[*Physically Based Rendering*, 4th ed., §2.2](https://www.pbr-book.org/4ed/Monte_Carlo_Integration/Improving_Efficiency).

Changing a proposal may change the number or kinds of coordinates it needs.
Give variable-attempt transforms a bounded attempt budget within their own
address block before letting them participate in shared path dimensions.
Keep independent raw-word draws available for discrete mappings that require
more bits than a unit float provides. An addressed pass can replay the same
sample range across dispatch and tile boundaries. A new sampling configuration
starts a new accumulation and invalidates history that depends on the old
proposal or pattern. Record the proposal, parameters or table revision,
pattern, dimension schema, and seed with benchmark captures.

### Stratify a pixel at four samples

For a box-filtered pixel, divide its unit square into four equal quadrants.
Use the sample ordinal to choose the quadrant and the existing pair of
camera-jitter dimensions to jitter inside it. With coordinates `u, v` in
`[0, 1)`, sample ordinal 2 selects the quadrant with origin `(0, 0.5)`
and produces `(u / 2, 0.5 + v / 2)` in real arithmetic. The implementation
keeps rounded coordinates below the quadrant's upper edges. The mean of
one draw per quadrant estimates the same pixel average as four independent
whole-pixel draws.
Keep the BSDF and emitter draws at their original addresses. The four-sample
comparison can then isolate how the camera pattern affects the error of an
oblique silhouette or high-contrast edge.

### Pattern pixel and lens samples together

[Thin-lens capture](https://github.com/The-Ludus-Project/Ludus/issues/1423)
will add two lens coordinates to the two pixel coordinates. RT1 generates
pinhole rays today, so this rule applies when that work chooses its pattern.

A defocused surface varies with the pixel position plus the blur circle times
the lens position, so its error depends on how the two pairs are combined.
Drawing a stratified pixel pair and a stratified lens pair, then shuffling one
against the other, is often called padding. Padding keeps one-dimensional
strata across the two pairs and loses the joint ones. Variance from detail
that depends on both pairs then falls at the independent rate as samples grow.

- Declare the pixel and lens coordinates as one four-dimensional group. Compare
  a jointly randomized low-discrepancy prefix, such as Owen-scrambled Sobol,
  with padded pairs and the independent Philox baseline.
- Do not use a four-dimensional jittered grid as the default. It has two strata
  per axis at 16 samples, and its variance on in-focus pixels was about 1.9
  times that of padded jitter in the probe below.
- Do not shear samples by the blur circle at preview sample counts. Reconsider
  shearing for captures of 1,024 or more samples per pixel when textured,
  single-depth defocus dominates the remaining error.

A synthetic CPU probe tested these choices at the World capture presets of 16
and 128 samples per pixel. Each value is the mean pixel variance over 12
pattern phases and 320 randomizations, divided by the variance of padded
2 + 2 jitter. The aperture is a disk, and the blur-circle radius is in pixels.
**Sheared** is the best stratified or Sobol pattern after shifting the pixel
coordinates by the exact blur circle, which was supplied at no cost.

| Pixel | Samples | Independent | Padded multi-jitter | Joint Sobol | Sheared |
| --- | ---: | ---: | ---: | ---: | ---: |
| In focus, vertical edge | 16 | 3.84 | 0.21 | 0.22 | n/a |
| In focus, vertical edge | 128 | 17.33 | 0.12 | 0.12 | n/a |
| In focus, oblique edge | 16 | 3.92 | 0.88 | 0.87 | n/a |
| In focus, oblique edge | 128 | 13.47 | 0.97 | 0.93 | n/a |
| Blur 0.4, stripes | 16 | 1.02 | 1.02 | 0.94 | 0.71 |
| Blur 0.4, stripes | 128 | 1.09 | 0.99 | 0.40 | 0.47 |
| Blur 2, edge | 16 | 3.60 | 0.83 | 0.80 | 0.92 |
| Blur 2, edge | 128 | 5.05 | 0.94 | 0.69 | 0.87 |
| Blur 2, stripes | 16 | 1.10 | 1.04 | 1.02 | 0.94 |
| Blur 2, stripes | 128 | 1.27 | 1.04 | 0.78 | 0.92 |
| Blur 8, stripes | 16 | 1.17 | 1.08 | 1.11 | 1.03 |
| Blur 8, stripes | 128 | 2.26 | 0.96 | 0.91 | 0.88 |
| Two depths, blur 3 and 2 | 16 | 1.27 | 0.97 | 0.95 | 0.87 |
| Two depths, blur 3 and 2 | 128 | 1.55 | 0.99 | 0.76 | 0.92 |

At 16 samples, the largest sheared gain over joint Sobol is about 25%, before
paying for a depth estimate. At 128 samples, shearing loses to joint Sobol in
four of the five defocus rows. Shearing the lens coordinates instead did better
on some cases with a square aperture: at 128 samples, the blur 2 stripes fell
from 0.80 with joint Sobol to 0.31, while the blur 2 edge rose from 0.72 to
0.99. That shear translates a square lens domain. A circular aperture needs its
own area-preserving form, which the probe did not test.

The probe integrates procedural stripes and edges. It does not measure Ludus
rendering, visibility cost or GPU time. The thin-lens issue still owns that
evidence.

The analysis follows Gurprit Singh and Wojciech Jarosz,
[*Convergence Analysis for Anisotropic Monte Carlo Sampling Spectra*](https://doi.org/10.1145/3072959.3073656),
ACM Transactions on Graphics 36(4), Article 137, 2017. Section 5.2 derives the
padded rates, and sections 6 and 7 shear samples for depth of field using a
depth map traced with 64 samples per pixel. Section 8 expects no major gain at low
sample counts. Ludus adopts the dimension-grouping consequence and leaves out
the shear. Thanks to the authors.

## Distribution library

| Family | Engine library contract |
| --- | --- |
| Uniform | Half-open real intervals and bounded integer ranges with documented endpoints. Preserve the existing unit-float and unbiased integer primitives. |
| Normal | Standard normal and explicit mean and standard deviation. An initial normal-pair transform uses a documented pair of unit coordinates. |
| Poisson and binomial | Discrete count outcomes and PMFs. Validate rates, trial counts, and parameter ranges. Define overflow behavior and document any deliberate truncation and its normalization. |
| Gamma and beta | Continuous densities with documented shape, scale when applicable, support, and endpoint handling. Bound any rejection loops and report exhaustion. |
| Weighted categorical | Prepare an immutable probability table from finite nonnegative weights. Expose both sample and normalized PMF for the admitted category. Table ownership and revision follow the consumer. |
| Disk, sphere, and hemisphere | Name the measure in the API, including disk area or directional solid angle. Document coordinate space and any required transform. |

Ship new transforms with explicit parameter validation, a coordinate or
attempt budget, and independent distribution checks. The input requirements
include endpoint behavior. For example, a mapping that uses a logarithm must
define how it handles a unit draw at zero. Keep probabilities and status
semantics aligned across C++ and the shader forms an admitted consumer uses.
The [FoundationMath randomness contract](randomness.md#spread-nonuniform-distributions-and-graphics)
already specifies a normal-pair baseline and the numerical expectations for
transcendental mappings. The
[weighted selection contract](randomness.md#weighted-selection-and-authored-gameplay-policies)
owns the general prepared-selector requirements.

For example, a graph that needs two normal perturbations can request one
normal pair from two reserved unit coordinates. With standard normal
outputs `z0, z1`, `mean + standardDeviation * z0` sets the first
perturbation's location and spread. The caller owns the two dimensions and
can replay the draw without a cached spare carried between invocations.

Stratification, scrambled Sobol, and blue noise are sample-pattern families.
A renderer profile can use those coordinates with an admitted distribution
transform. Qualify each pairing for its dimensionality and workload. For
spatiotemporal masks, include spatial and temporal residual spectra and
reconstruction behavior in the comparison. Alan Wolfe, Nathan Morrical,
Tomas Akenine-Möller, and Ravi Ramamoorthi show why both axes matter in
[*Spatiotemporal Blue Noise Masks*, EGSR 2022](https://research.nvidia.com/publication/2022-07_spatiotemporal-blue-noise-masks).

## Proposal and estimator contracts

A proposal takes explicit conditioning data, such as a receiver and view
direction, plus its allocated sample coordinates or random source. An
immutable parameter or table view supplies any tunable distribution data.
For continuous continuation, the outcome is a unit world-space direction
and the probability is a PDF per steradian. The proposal can evaluate that
same PDF for an arbitrary direction from the same receiver and parameter
revision. The integrator evaluates the physical BxDF and cosine terms, applies
the proposal probability to its contribution, and uses the same proposal in
every matching MIS evaluation.

Pick a contract per outcome and measure. Distinguish selection PMFs, area
densities, solid-angle densities, and delta-event probability masses in the
result type or interface. For a sampled emitter, combine selection mass
with the conditional probability and convert to the comparison measure with
the correct Jacobian. A mixed BxDF proposal reports the probability of the
sampled event, including lobe selection and overlapping continuous lobes
where applicable. Admit support over the contributing domain of the declared
estimator. A proposal that loses support can be combined with a
positive-support proposal using the actual mixture probability.

Distinguish an ordinary null outcome from invalid inputs, exhausted
randomness, or an inconsistent probability. A documented null outcome
contributes zero. A successful draw requires an admissible outcome and finite,
positive probability in its measure. In a release implementation, route
invalid results through the owning invocation's failure contract. At cook or
test time, use sampled-versus-evaluated checks, normalization under the
declared measure, and an independent reference to catch errors that type
checking cannot detect. The [scene estimator rules](shared-scene-shader-contract.md#proposal-probabilities-and-estimator-rules)
own light-measure conversion and existing delta behavior.

### RIS and ReSTIR

Keep resampling at the estimator boundary. A candidate provider supplies an
outcome and its original proposal probability in the estimator's measure.
The integrator owns the target function, visibility policy, and contribution.
For the existing sequential RIS primitive, candidate weights use the declared
target divided by the source proposal and the reservoir retains the selected
outcome's identity, total weight, and candidate count. The integrator uses
the reservoir contribution weight. FoundationMath owns the
[sequential weighted reservoir primitive](randomness.md#sequential-weighted-reservoir).

A ReSTIR pass additionally owns temporal or spatial reuse, which receiver
and proposal produced each candidate, and the validity and normalization
rules of the selected estimator. Document any change-of-variables and
visibility or history decisions for that particular reuse algorithm. A new
candidate sampler supplies its own draw and probability together. A new
reuse algorithm changes a pass or estimator and requires its own reference
evidence. The [ReSTIR DI template](../development/render-graph-restir-templates.md#use-the-built-in-restir-di-template)
is the existing graph consumer. [Bitterli et al., *Spatiotemporal reservoir resampling for real-time
ray tracing with dynamic direct lighting*, SIGGRAPH 2020](https://research.nvidia.com/publication/2020-07_spatiotemporal-reservoir-resampling-real-time-ray-tracing-dynamic-direct)
is the reference for that distinction.

#### Prepared emitter selection in ReSTIR DI

The authored distance-weighted initial RIS selector prepares one V1
[FoundationMath categorical table](../modules/foundation/math.md#prepared-categorical-choices)
for up to 16 emitters. The invocation owns it for the eight draws at the
current receiver. Its identity includes the scene view and ordered emitter
list plus the receiver position and, when enabled, shading normal used by the
weight heuristic. The scene view supplies triangle geometry, material facing
policy and emitter identities. Every new receiver invocation prepares its own
table, so camera, geometry, material or emitter changes require no separate
cache invalidation. The table is retired at the end of the selector. Larger
emitter sets keep the shared streaming reservoir path. The capacity bounds
local storage and never truncates the emitter list.

The selector evaluates each emitter weight once, and the prepared-PMF provider
returns the ticket interval's mass for the chosen emitter index. Initial RIS
multiplies it by the conditional triangle area PDF as before. Invalid weights
latch a scene-query failure. An empty distribution consumes no selection
coordinates. A scene RNG failure rejects that invocation's sample.

The baseline at commit `b6e110bf1` used a binary32 alias table up to the same
capacity. It stored 192 bytes of weights, thresholds and alias indices at
capacity, plus a 4-byte total and 64 bytes for the setup work list. The
cumulative table carries 72 bytes into the draws and uses up to 64 bytes of
input weight scratch. These are logical array sizes before driver optimization.
Both have linear preparation. Alias lookup uses a bounded integer column
dimension and a threshold dimension with constant lookup work. The bounded
mapper usually accepts its first word and caps rejection at 65,536 attempts.
Cumulative lookup uses one unit-float dimension with no rejection, at most
four binary comparisons for 16 emitters, and at most two bounds to evaluate
the mass. Above capacity the unchanged streaming path uses one replacement
coordinate per positive emitter per candidate.

The selector-only qualification used Vulkan on Intel UHD Graphics 620 with
Mesa 26.0.8 and Slang 2026.1.2 SPIR-V. Each dispatch prepared 65,536 independent
receivers of one size, with synthetic weights
`v = (5 * emitter + receiver % 19 + round % 17) % 17`, using zero when
`v <= 2`. Five warm-up dispatches preceded 19 timed dispatches. The setup
kernel consumes the prepared entries. The combined kernel calls the production
selector and consumes all eight indices and PMFs. GPU timestamp medians are
normalized by invocation count.

| Emitters | Alias setup (ns) | Cumulative setup (ns) | Alias setup + 8 draws (ns) | Cumulative setup + 8 draws (ns) |
| --- | ---: | ---: | ---: | ---: |
| 5 | 11.38 | 9.81 | 42.52 | 34.84 |
| 16 | 36.20 | 21.28 | 67.19 | 48.17 |

The cumulative table reduced selector time by 18% and 28% in these two cases.
The measurements isolate the selector and omit triangulated weight evaluation,
traversal, visibility and shading. The smaller live table and one random
coordinate per draw justify using it for the bounded initial batch. The new
coordinate schedule changes individual results under a fixed seed.

A second dispatch compared the two production selectors with fixed weights
`[0, 1, 3, 0, 7]` and contributions `[0, 2, 5, 0, 9]`. Over 524,288 draws
per selector, the pre-visibility mean of contribution divided by selection
PMF was 16.0038 for alias and 16.0014 for cumulative, against an exact sum
of 16. The standard error was about 0.0037 for each. The installed SDK case
also measures the prepared and streaming frequency histograms against
independent normalized weights, checks invalid and empty distributions, and
verifies exact selection and PMF from CPU-uploaded words on Vulkan.

#### Amortize emitter selection across receivers

Above the prepared capacity, the receiver pays for selection. Every receiver
evaluates the distance-weighted weight of every emitter triangle. It also draws
one replacement coordinate per initial candidate for each positive emitter. The
streaming path therefore scales with the World's emitter triangles: Sponza
authors 8,098 emissive light-bulb triangles. Production avoids the scan only by
drawing from uniform presampled pools, which drops the receiver-dependent
weights.

Lauri Aho (Remedy), *Ray Traced Direct Lighting in CONTROL Resonant*, Graphics
Programming Conference 2026, amortizes the weights over space instead.
Northlight's ReSTIR DI builds a CDF of up to 1,024 lights per froxel from each
light's conservative power and a distance heuristic. Wave operations and an
indirect compute pass build the CDF, and each of eight initial candidates is
drawn with one binary search (slides 25–27). The design follows Jarkko Lempiäinen,
[*Stochastic Tile-Based Lighting in HypeHype*](https://doi.org/10.1145/3721241.3744991),
SIGGRAPH 2025 Advances in Real-Time Rendering. Ludus's
[tiled vbuffer NEE](../development/render-graph-ray-passes.md#select-emitters-per-screen-tile-tiled-vbuffer-nee)
already builds an exact per-tile emitter CDF with support floors, but only its
own estimator reads it. The per-receiver
[proposal binding](#bind-restir-dis-initial-candidate-proposal) cannot add
the passes that build the table. Sharing the table with ReSTIR DI's initial
candidates is tracked in
[#3731](https://github.com/The-Ludus-Project/Ludus/issues/3731), which first
measures the current initial pass on a many-emitter World. A candidate's joint
area density must come from the table that drew it: the tile bin's mass times
the conditional triangle-area density.

Other ideas from the talk already have owners. Its LTC importance sampling
of rectangular lights (slides 28–29) follows the Peters paper behind the
[polygonal-light comparison template](../development/render-graph-ray-passes.md#compare-brdf-importance-sampling-for-polygonal-lights).
For ReSTIR, the same proposal can be supplied as a project provider through
the binding. Its directional-light visibility guide (slides 30–31) reprojects
last frame's visibility and averages it across a wave. It belongs to stochastic
analytic-light selection in
[#3719](https://github.com/The-Ludus-Project/Ludus/issues/3719). Its pipeline
traces visibility for initial candidates before sharing them (slide 23).
Ludus's Production configuration likewise lets only fresh-candidate visibility
affect resampling weights.

#### Weight ReSTIR's initial light candidates

Consider an initial RIS pass with two discrete lights, A and B. At the
current receiver the target values are 1 and 3. The project chooses each
candidate from a weighted categorical proposal with masses `1/4` and
`3/4`. The candidate provider reports its selected light's mass. The pass
divides the target by that mass and sends the resulting weight to the
reservoir.

| Candidate | Source PMF | Target value | Candidate weight |
| --- | --- | --- | --- |
| A | `1/4` | `1` | `1 / (1/4) = 4` |
| B | `3/4` | `3` | `3 / (3/4) = 4` |

If the stream draws A then B and the reservoir selects B, the total weight
is 8, the candidate count is 2, and the integration multiplier for B is
`8 / (2 × 3) = 4/3`. A uniform source proposal would instead report `1/2`
for either light and give candidate weights 2 and 6. In a ReSTIR pass that
also samples points on an emitter, include the emitter-point PDF with the
light PMF in the measure used by its estimator.

Give the two lights area to see that coupling. A and B are disjoint uniform
emitter patches of 1 and 4 square world units. The proposal keeps the masses
`1/4` and `3/4` and draws a uniform point on the chosen patch, so the
conditional point densities are `1` and `1/4` per square world unit. The
target densities stay 1 on A and 3 on B, and the target integrates to
`1 × 1 + 3 × 4 = 13`.

| Candidate | Emitter PMF | Point PDF (per world unit²) | Joint area density | Target density | Candidate weight |
| --- | --- | --- | --- | --- | --- |
| A | `1/4` | `1` | `1/4` | `1` | `1 / (1/4) = 4` |
| B | `3/4` | `1/4` | `3/16` | `3` | `3 / (3/16) = 16` |

One draw from each patch has total weight 20. The reservoir keeps A with
probability `4/20 = 1/5` and B with `4/5`. When B wins, its multiplier is
`20 / (2 × 3) = 10/3`. The expected candidate weight is
`1/4 × 4 + 3/4 × 16 = 13`, the integral. A provider that reported the
emitter PMF alone would weight both candidates 4 and estimate 4. The
[initial candidate oracle](#initial-candidate-proposal-qualification) runs
this case on the GPU. Both examples end at initialization. Temporal and
spatial passes consume the reservoir under their own reuse contracts.

## Project-authored proposals

The [Veach–Guibas MIS template](../development/render-graph-ray-passes.md#compare-light-and-bsdf-sampling-with-mis)
ships a binding in `main_shaders/continuation_proposal.slang`. Its LUSL
integrator imports the binding through `extern slang`. Add a project shader
include that implements `DirectionProposal` and point the
`ContinuationProposal` type alias at it. The Slang compiler checks the
provider's conformance at the binding.

| Method | Contract |
| --- | --- |
| `TrySampleDirection` | Read a `PrimaryShadingPoint` and a three-coordinate block in `[0, 1)`. Write a unit world-space direction on success. Return false to reject the draw. |
| `EvaluatePdfSolidAngle` | Read the same shading point and a unit world-space direction. Return the proposal's density per steradian, or zero outside its support. |

The default uses the standard BSDF sampler and its matching density. The
integrator obtains the three coordinates with
`SampleUniformFloat01(launch, dimension)` at the original addresses.
It evaluates the bound proposal PDF for the sampled continuation and for the
competing direction in light-sampled MIS. The material evaluation, light
proposal and transport stay in the integrator.

Use the same probability law for the draw and its PDF, including any
rejection probability. An estimator using this proposal alone needs support
wherever the integrand can contribute. MIS needs the combined proposals to
cover the contributing continuous directions. This slot takes its inputs
from the shading point and reserved dimensions. Delta and other discrete
outcomes require a measure-aware contract.

### Substitute cosine-weighted continuation

For a diffuse reflective scene, put this provider in
`main_shaders/cosine_hemisphere_proposal.slang`. The scene shader interface
supplies `PrimaryShadingPoint`, `MakeOrthonormalBasis` and `PI`.

```slang
struct CosineHemisphereProposal : DirectionProposal
{
    static bool TrySampleDirection(PrimaryShadingPoint shadingPoint, float3 coordinates, out float3 outDirectionWorld)
    {
        float3 normalWorld = shadingPoint.Material.ShadingNormalWorld;
        float3 tangentWorld;
        float3 bitangentWorld;
        MakeOrthonormalBasis(normalWorld, tangentWorld, bitangentWorld);
        float radius = sqrt(coordinates.x);
        float azimuth = 2 * PI * coordinates.y;
        float cosine = sqrt(1 - coordinates.x);
        outDirectionWorld =
            tangentWorld * (radius * cos(azimuth)) + bitangentWorld * (radius * sin(azimuth)) + normalWorld * cosine;
        return true;
    }

    static float EvaluatePdfSolidAngle(PrimaryShadingPoint shadingPoint, float3 directionWorld)
    {
        return max(0, dot(shadingPoint.Material.ShadingNormalWorld, directionWorld)) / PI;
    }
};
```

Add the provider include after the standard provider include, and replace
the existing alias in `main_shaders/continuation_proposal.slang`.

```slang
#include "cosine_hemisphere_proposal.slang"
typealias ContinuationProposal = CosineHemisphereProposal;
```

The draw uses the first two coordinates in the reserved block and the
receiver's unit shading normal. The first coordinate makes
`cos²(θ) = 1 − u` uniform, so the cosine has density `2 cos(θ)`.
The other coordinate makes azimuth uniform over `2π`. Together these give
`cos(θ) / π` per steradian with total mass one over the hemisphere.
At a light-sampled direction with cosine `0.5`, that same PDF returns
`1 / (2π)` per steradian. The ordinary uniform hemisphere proposal has that PDF at every
direction in its support. With a uniform hemisphere as an independent
analytic control for the integrand `cos(θ)`, the cosine proposal yields a constant
contribution of `π` per draw in exact arithmetic. Uniform draws have
contributions `2π cos(θ)` with the same mean. This gives the custom proposal
a reference for its draw and PDF before measuring full-graph variance.

### Continuation proposal qualification

On Apple M5 Metal (macOS 26.6, build 25G72), the installed render-graph
tools built and cooked both providers from a relocated SDK. The native
consumer used the installed renderer libraries and the rebuilt graph shaders.
Editing the alias or the provider invalidated the shade artifact. Broken
bindings reported the authored source and line and retained the published
generation.

At 16 samples per pixel, the stock binding matched the previous graph's
raw RGB output at all 6,144 pixels for each of the three views. Both
providers recovered the Lambertian control of 0.375 scene-linear radiance at
the center of a diffuse wall under a constant environment. This control
exercises the cancellation of the sampled cosine with the matching PDF.

The [renderer test suite](../development/render-graph-ray-passes.md#compare-light-and-bsdf-sampling-with-mis)
has an opt-in `[.continuation-proposal-benchmark]` case. The table records
the 96 × 64 glossy Cornell-style room with a ceiling emitter and a gray
environment. The reference is the stock MIS output at 1,024 samples per
pixel with independent seed 211600. The error is raw scene-linear RGB RMSE.
Metal's per-pass timestamps count the primary and MIS kernels. Each
time-matched run stops at the first completed frame that reaches the
corresponding stock GPU time budget.

| Seed | Stock 32 spp GPU ms | Stock RMSE | Cosine 32 spp GPU ms | Cosine RMSE | Time-matched cosine spp | Time-matched cosine GPU ms | Time-matched cosine RMSE |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 211601 | 10.46 | 0.09312 | 12.40 | 0.12441 | 29 | 11.27 | 0.12965 |
| 211602 | 13.47 | 0.08732 | 10.97 | 0.11549 | 32 | 14.48 | 0.11549 |
| 211603 | 9.99 | 0.09290 | 11.51 | 0.11131 | 27 | 9.99 | 0.12242 |
| 211604 | 16.37 | 0.09338 | 21.81 | 0.12396 | 40 | 16.44 | 0.11265 |

The stock run's scene-linear mean was 0.42348 ± 0.00059 across seeds
(mean ± standard error). The cosine run measured 0.42363 ± 0.00160 at
32 spp and 0.42313 ± 0.00161 at the time-matched checkpoints. Cosine
sampling had higher RMSE in all four equal-sample and time-matched
comparisons on this scene. The time-matched runs overshot the recorded
budgets by 0.004–1.01 ms because they stopped on frame boundaries.

### Bind ReSTIR DI's initial candidate proposal

The [ReSTIR DI template](../development/render-graph-restir-templates.md#use-the-built-in-restir-di-template)
uses `main_shaders/initial_candidate_proposal.luslh` for Default and
StochasticPairwise. The stock `StandardEmitterProposal` keeps the
[prepared emitter selector](#prepared-emitter-selection-in-restir-di),
triangle sampling mode and draw order. Production uses its presampled pool.
Reservoir draw patterns are tracked in [#1453](https://github.com/The-Ludus-Project/Ludus/issues/1453).

To use the prepared categorical example, copy `authored_emitter_proposal.luslh`
and `authored_emitter_weights.luslh` from
`tests/sdk_consumer/rg2/restir_di_proposal/` into the project's
`main_shaders/`. In the binding, keep the standard include and the conformance
assertion. Replace the default definition with these two lines.

```c
#include "authored_emitter_proposal.luslh"
#define INITIAL_CANDIDATE_PROPOSAL AuthoredEmitterProposal
```

Implement `EmitterCandidateProposal` from `standard_emitter_proposal.luslh`
to customize the distribution. The graph calls the mutating `TryPrepare`
once per eligible receiver. Store shared state in the provider. Returning
false leaves an empty reservoir with count zero. For each requested draw,
`TrySample` consumes the invocation's random stream and writes
`drawnCandidate`, an `EmitterCandidate` with triangle index, barycentrics and joint density per
unit world area. A rejected draw counts once at zero weight. Latch invalid
inputs with `FailSceneQuery`.

Use `TryDrawEmitterPoint` to combine the actual emitter PMF with the
conditional point density. The graph checks the point and finite positive
density, evaluates the target and streams the weight `target / PdfArea`.
Visibility, normalization and both reuse passes remain graph operations.
Every contributing point must have positive proposal density.

The example assigns weights 1 and 3 in scene emitter order and 1 to each
additional emitter. It draws tickets and reads back the represented PMF
from the same [categorical table](../modules/foundation/math.md#prepared-categorical-choices).
It rejects partial support, invalid weights and catalogs beyond the 16-entry
capacity. All-zero weights deliberately produce an empty proposal.

Rebuild after changing the binding, provider or weight source. Their contents
participate in the compiled generation identity. A failed binding identifies
the project source and line while the last accepted preview stays drawable.
An accepted replacement starts with fresh history. In the live SDK replay,
switching from stock to authored starts at two candidates. Temporal reuse
then reaches four and six. Reversing the two weights starts at two again
with the new distribution. The empty replacement starts at zero.

### Initial candidate proposal qualification

The installed-SDK consumer stages project copies, selects the provider and
builds runtime packages with `ludus_compile_render_graph`. Use the SDK's
matching C++ toolchain, Conan dependency prefix (including Catch2), Slang
and SPIRV-Cross. The `restir-proposal-sdk` step in `scripts/ci/macos_native.py`
gives the complete macOS toolchain flags. With those tools configured, run

```bash
cmake -S tests/sdk_consumer/rg2/restir_di_proposal -B out/replay -G Ninja \
  -DCMAKE_PREFIX_PATH="$SDK;$CONAN_PREFIX"
cmake --build out/replay
ctest --test-dir out/replay --output-on-failure
out/replay/restir_replay '[.initial-proposal-benchmark],[.cell-benchmark]'
```

The following measurements used a physical Apple M5 on Metal, macOS 26.6
(25G72), on 2026-12-12. The Vulkan run of this replay is tracked in
[#3319](https://github.com/The-Ludus-Project/Ludus/issues/3319). The stock oracle checks each pixel against the two
triangle-centroid distances per patch. For the authored table, forcing one draw from
each patch gave weights 4 and 16, count two and multipliers 10 and 10/3.
With random draws and reuse disabled on the first frame, patch B won
14,780 of 18,380 mixed pairs (expected 80%). Eight seeds of 6,144 pixels
gave a mean of 12.9951 with standard error 0.0166 (expected 13).
A third patch exercised positive fallback and the integral 31.

The fixed `ManyEmitterRoom` has 16 equal-area lights. Both estimates used
96 × 64 pixel-center rays, eight initial draws, no temporal or spatial reuse
and raw scene-linear RGB before denoising. An independent Veach–Guibas MIS
estimate with the same camera averaged 0.113097 at 4,096 samples per pixel
(standard error 0.00000591 across four disjoint 1,024-frame blocks).
The table reports sample variance and standard error of the whole-image
RGB mean across seeds 211901 through 211904. The power table uses each
tile's authored intensity and tint. Equal time stops at the first whole
frame reaching that seed's stock GPU budget across all three passes.

| Proposal | Frames | GPU ms | Mean | Variance | Standard error | RGB RMSE range |
| --- | --- | --- | --- | --- | --- | --- |
| Stock | 64 | 90.26–91.35 | 0.113090 | 2.905e-9 | 2.695e-5 | 0.00616–0.00628 |
| Power | 64 | 70.40–70.61 | 0.113100 | 6.540e-10 | 1.279e-5 | 0.00502–0.00542 |
| Power, equal time | 82–84 | 90.52–92.36 | 0.113079 | 3.979e-10 | 9.974e-6 | 0.00458–0.00477 |

First setup including pipeline preparation took 2,141 ms for stock and
1,775 ms for power. Subsequent 64-frame runs took 36–40 ms and 35–37 ms
to set up. Per-receiver preparation is timed in the initial pass. Across
64 frames that pass took 68–69 ms and 49–50 ms respectively. Both graphs
used 4,133,464 logical RHI resource bytes. The native ray counter reported
13,440 resident bytes for buffers and acceleration structures. These are
separate counters. Driver, pipeline and backing-page overhead are unknown.
The invocation-local table adds no persistent allocation. Timings and
variance describe this scene and device with four seeds.

#### Frozen world cells

The offline example in `cell_weights.luslh` uses two four-index lists
(32 bytes of literal indices), inspired by
[Jukarainen, Boksansky and Wyman's I3D 2021 poster](https://i3dsymposium.org/2021/posters/jukarainen2021_rendering_of_many_lights_with_regir_poster.pdf).
These are fixed categorical inputs without a prior resampling step.
Each registered emitter gets one vote plus four per occurrence. For scene
revision 211901, the lists are `[1,1,9,13]` for world x in [−0.6, −0.2)
and `[5,9,9,13]` for [−0.2, 0.2). The measured masses of emitters 1, 9
and 0 were (9, 5, 1)/32 and (1, 9, 1)/32 respectively. Missing cells,
stale revisions and mismatched catalogs revert to uniform weights over
the current emitters (1/16, then 1/15 after removal within ticket precision).

The camera moved the center receiver across the boundary near bright tile
9. The next accepted scene revision removed its emission. Each row uses
128 raw center-pixel RGB averages with reuse disabled. Setup includes the
first pipeline build on the left and the scene update on the last row.

| Receiver x | Mean | Frame variance | Setup or update ms | Logical bytes | Resident ray bytes |
| --- | --- | --- | --- | --- | --- |
| −0.3 | 0.162155 | 0.00522948 | 5,486.27 | 4,133,464 | 13,440 |
| −0.1 | 0.162389 | 0.00411661 | 34.06 | 4,133,464 | 13,440 |
| −0.1 after removal | 0.134060 | 0.00358927 | 13.27 | 4,133,208 | 13,440 |

## Delivery and acceptance

1. **Project override.** The Veach–Guibas template exposes its continuous
   continuation proposal through the project binding. The
   [qualification above](#continuation-proposal-qualification) records the
   installed-SDK build, numerical checks, and timing comparison for the
   stock and cosine providers. The ReSTIR DI template exposes its
   [initial emitter candidates](#bind-restir-dis-initial-candidate-proposal)
   the same way, with its own
   [qualification](#initial-candidate-proposal-qualification).
2. **Qualify sample patterns independently.** Use the [RT1 stratified pixel
   benchmark](https://github.com/The-Ludus-Project/Ludus/issues/1431) with
   the same pixel integral, reconstruction, and non-camera dimension addresses.
   Compare raw average error, spatial structure, and cost. Carry approved
   reference profiles through both the CPU oracle and GPU tracer under the
   [reference parity contract](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement).
   Treat scrambled Sobol and spatiotemporal blue noise as separate candidates
   with their own sample-count and artifact qualification.
3. **Grow the engine distribution library.** Reuse the existing uniform,
   bounded integer, and reservoir code. Qualify a normal pair and a prepared
   weighted selector with named consumers, then add Poisson, binomial,
   gamma, and beta using algorithms qualified for each supported parameter
   range. Check PMFs or CDFs against independent references, exercise extremes
   and exhaustion, and compare CPU and GPU results with the right exact or
   statistical tolerances. [Initial persisted weighted selection](https://github.com/The-Ludus-Project/Ludus/issues/1297).
4. **Expand measured proposal roles.** Add emitter and environment candidates
   and ReSTIR initial proposals where templates can show the same estimator
   with two viable providers. Use the [measured BRDF proposal
   benchmark](https://github.com/The-Ludus-Project/Ludus/issues/1817) for
   a table-backed BxDF candidate. Record setup and memory cost as well as
   render time. Validate reuse variants independently, including known
   invalidation cases and bias under their declared policy.

For techniques from SIGGRAPH, Eurographics, or EGSR, record the paper and
the exact workload, estimator, measure, state requirements, and adopted
algorithm. Add the implementation at its owning boundary once its comparison
establishes a benefit for a supported workload.
