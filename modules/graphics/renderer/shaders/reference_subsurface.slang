// GPU twin of reference_subsurface.cpp: subsurface scattering of positive-distance Skin materials in the RT1 reference
// kernels. Every function repeats the CPU oracle's binary32 operations in the same order (the oracle evaluates exp and
// log in binary64 and rounds); renderer-systems.md, "Reference skin subsurface scattering", declares the integral.
// Thanks to Per H. Christensen and Brent Burley, "Approximate Reflectance Profiles for Efficient Subsurface
// Scattering", Pixar Technical Memo 15-04 (2015), https://www.seanet.com/~myandper/abstract/memo1504.htm, sections
// 2-4, for the normalized diffusion profile; to Alan King, Christopher Kulla, Alejandro Conty and Marcos Fajardo,
// "BSSRDF Importance Sampling", SIGGRAPH 2013 Talks, article 48, https://doi.org/10.1145/2504459.2504520, for probing
// along three axes combined by multiple importance sampling; and to Matt Pharr, Wenzel Jakob and Greg Humphreys,
// "Physically Based Rendering", 3rd edition, section 15.4,
// https://pbr-book.org/3ed-2018/Light_Transport_II_Volume_Rendering/Sampling_Subsurface_Reflection_Functions, for the
// probe chord and its area density. reference_subsurface.cpp records Ludus's departures.
//
// The including kernel supplies SceneValue, the Parameters fields BoundsMinimumWorld (w: one-based subsurface block
// start), Options (z: instance count bits), Offsets and Counts, and the walk of ray_bvh_traversal.slang.

static const float SUBSURFACE_RADIUS_SCALE = LUDUS_REFERENCE_SUBSURFACE_RADIUS_SCALE;
static const float SUBSURFACE_NEAR_WEIGHT = LUDUS_REFERENCE_SUBSURFACE_NEAR_WEIGHT;
static const float SUBSURFACE_NEAR_CAPTURED = LUDUS_REFERENCE_SUBSURFACE_NEAR_CAPTURED;
static const float SUBSURFACE_FAR_CAPTURED = LUDUS_REFERENCE_SUBSURFACE_FAR_CAPTURED;
static const float SUBSURFACE_NORMAL_AXIS_PROBABILITY = LUDUS_REFERENCE_SUBSURFACE_NORMAL_AXIS_PROBABILITY;
static const float SUBSURFACE_TANGENT_AXIS_PROBABILITY = LUDUS_REFERENCE_SUBSURFACE_TANGENT_AXIS_PROBABILITY;
// Ratio of the far component's decay length to the scattering distance, and the profile's 8 pi d r denominator.
static const float SUBSURFACE_FAR_DISTANCE_SCALE = 3;
static const float SUBSURFACE_PROFILE_DENOMINATOR_SCALE = 8;
static const float SUBSURFACE_DIELECTRIC_REFLECTANCE = .04;
static const float SUBSURFACE_BASIS_POLE_COSINE = .999;
static const uint SUBSURFACE_AXES = 3;
enum SubsurfaceProbeMode : uint
{
    Count,
    Select,
    FindNearest,
};

/// SubsurfaceExit.Outcome, ReferenceSubsurfaceOutcome's values.
static const uint SUBSURFACE_EXIT = 0;
static const uint SUBSURFACE_NULL = 1;
static const uint SUBSURFACE_CAPACITY_EXCEEDED = 2;
static const uint SUBSURFACE_INVALID = 3;

/// ReferenceSubsurfaceExit: the outcome, the exit triangle and barycentrics, its position and the weight.
struct SubsurfaceExit
{
    uint Outcome;
    uint Triangle;
    float2 Barycentric;
    float3 PositionWorld;
    float3 Weight;
};

uint GetSubsurfaceBlock()
{
    return asuint(BoundsMinimumWorld.w);
}
/// The scattering distance of `instance` in world metres; zero for any instance without subsurface transport.
float3 GetSubsurfaceDistanceWorld(uint instance)
{
    uint block = GetSubsurfaceBlock();
    return block == 0 ? float3(0) : SceneValue(block - 1 + instance).xyz;
}
uint GetSubsurfaceRegion(uint triangle)
{
    uint block = GetSubsurfaceBlock();
    if (block == 0)
        return LUDUS_REFERENCE_SUBSURFACE_NO_REGION;
    uint word = block - 1 + asuint(Options.z) + triangle / LUDUS_REFERENCE_SUBSURFACE_REGIONS_PER_WORD;
    return asuint(SceneValue(word)[triangle % LUDUS_REFERENCE_SUBSURFACE_REGIONS_PER_WORD]);
}
float GetSubsurfaceCapturedEnergy()
{
    return SUBSURFACE_NEAR_WEIGHT * SUBSURFACE_NEAR_CAPTURED + (1 - SUBSURFACE_NEAR_WEIGHT) * SUBSURFACE_FAR_CAPTURED;
}
float EvaluateSubsurfaceChannelProfile(float distanceWorld, float radiusWorld)
{
    if (distanceWorld <= 0 || radiusWorld <= 0 || radiusWorld >= SUBSURFACE_RADIUS_SCALE * distanceWorld)
        return 0;
    return (exp(-radiusWorld / distanceWorld) + exp(-radiusWorld / (SUBSURFACE_FAR_DISTANCE_SCALE * distanceWorld))) /
           (SUBSURFACE_PROFILE_DENOMINATOR_SCALE * PI * distanceWorld * radiusWorld * GetSubsurfaceCapturedEnergy());
}
/// EvaluateReferenceSubsurfaceProfile: each channel's truncated, renormalized profile per square world metre.
float3 EvaluateSubsurfaceProfile(float3 distanceWorld, float radiusWorld)
{
    return float3(EvaluateSubsurfaceChannelProfile(distanceWorld.x, radiusWorld),
                  EvaluateSubsurfaceChannelProfile(distanceWorld.y, radiusWorld),
                  EvaluateSubsurfaceChannelProfile(distanceWorld.z, radiusWorld));
}
/// ReferenceSubsurfaceSlabFractions: a slab's reflected and transmitted diffuse light in units of the base colour.
struct SubsurfaceSlabFractions
{
    float Reflected;
    float Transmitted;
};
/// EvaluateReferenceSubsurfaceSlab, with the same operations. See reference_subsurface.cpp for the attribution.
SubsurfaceSlabFractions EvaluateSubsurfaceSlab(float albedo, float scaledThickness)
{
    const float clampedAlbedo = clamp(albedo, 0.0, 1.0);
    const float opticalDepth = scaledThickness * LUDUS_REFERENCE_SUBSURFACE_SLAB_OPTICAL_DEPTH_SCALE;
    // Solve 8 (1 - F0) A = (1 - s^2) H^2 for s with H = H1 / (1 + (H1 - 1) s), a quadratic in s.
    static const float CONSERVATIVE_H = LUDUS_REFERENCE_SUBSURFACE_SLAB_CONSERVATIVE_H;
    static const float CONSERVATIVE_H_SQUARED = CONSERVATIVE_H * CONSERVATIVE_H;
    static const float H_SLOPE = CONSERVATIVE_H - 1;
    const float scaledAlbedo = LUDUS_REFERENCE_SUBSURFACE_SLAB_ALBEDO_SCALE * clampedAlbedo;
    const float root = (CONSERVATIVE_H * sqrt(CONSERVATIVE_H_SQUARED + scaledAlbedo * (H_SLOPE * H_SLOPE - 1)) -
                        scaledAlbedo * H_SLOPE) /
                       (CONSERVATIVE_H_SQUARED + scaledAlbedo * H_SLOPE * H_SLOPE);
    const float absorption =
        root * (1 + LUDUS_REFERENCE_SUBSURFACE_SLAB_ABSORPTION_CORRECTION * (1 - root) * (1 - root));
    const float absorptionSquared = absorption * absorption;
    // The diffusion limit's decay rate is sqrt(3) s.
    static const float DIFFUSION_RATE_SQUARED = 3;
    const float decayRate =
        min(1.0,
            absorption * sqrt(DIFFUSION_RATE_SQUARED -
                              absorptionSquared * (LUDUS_REFERENCE_SUBSURFACE_SLAB_DECAY_BASE +
                                                   LUDUS_REFERENCE_SUBSURFACE_SLAB_DECAY_SLOPE * absorptionSquared)));
    const float internalReflection = exp(-LUDUS_REFERENCE_SUBSURFACE_SLAB_INTERNAL_REFLECTION_RATE * absorption);
    const float decay = exp(-decayRate * opticalDepth);
    // Light that crosses the slab any number of times, attenuated and returned by both faces.
    const float crossing = decay / (1 - internalReflection * decay * decay);

    const float transientExcess = LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSIENT_MINIMUM +
                                  (1 - decayRate) * (LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSIENT_BASE +
                                                     LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSIENT_SLOPE * decayRate);
    const float transmissionAmplitude =
        decayRate *
        (LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_BASE +
         decayRate * (LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_SLOPE +
                      LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_CURVE * decayRate)) /
        transientExcess;
    const float transmissionTransient = exp(-(decayRate + transientExcess) * opticalDepth) / (1 - internalReflection);
    float transmitted = max(0.0, transmissionAmplitude * (crossing - transmissionTransient));

    const float reflectionLoss =
        decayRate * (LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_BASE +
                     decayRate * (LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_SLOPE +
                                  LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_CURVE * decayRate));
    const float reflectionRate = LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTION_RATE_BASE +
                                 LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTION_RATE_SLOPE * decayRate;
    const float reflectionTransient =
        (1 - reflectionLoss / (1 - internalReflection)) * exp(-reflectionRate * opticalDepth);
    const float reflected = clamp(1 - reflectionLoss * decay * crossing - reflectionTransient, 0.0, 1.0);
    // Two Lambertian exits cannot return more than the light that entered.
    if (clampedAlbedo * (reflected + transmitted) > 1)
    {
        transmitted = 1 / clampedAlbedo - reflected;
    }

    const float solidBlend =
        clamp((scaledThickness - LUDUS_REFERENCE_SUBSURFACE_SLAB_THIN_SCALE) /
                  (LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE - LUDUS_REFERENCE_SUBSURFACE_SLAB_THIN_SCALE),
              0.0,
              1.0);
    static const float SMOOTHSTEP_SCALE = 3;
    const float slabWeight = 1 - solidBlend * solidBlend * (SMOOTHSTEP_SCALE - 2 * solidBlend);
    SubsurfaceSlabFractions fractions;
    fractions.Reflected = 1 - slabWeight * (1 - reflected);
    fractions.Transmitted = slabWeight * transmitted;
    return fractions;
}
/// ComputeSlabProfileScale: the factor of one channel's half-space profile on the entry's or the opposite face.
float ComputeSlabProfileScale(float albedo,
                              float thicknessWorld,
                              float distanceWorld,
                              float scaledThickness,
                              bool isTransmission)
{
    if (thicknessWorld <= 0 || distanceWorld <= 0)
    {
        return isTransmission == true ? 0.0 : 1.0;
    }
    const SubsurfaceSlabFractions fractions = EvaluateSubsurfaceSlab(albedo, scaledThickness);
    if (isTransmission == false)
    {
        return fractions.Reflected;
    }
    const float radialThickness = thicknessWorld / distanceWorld;
    if (radialThickness >= SUBSURFACE_RADIUS_SCALE)
    {
        return 0;
    }
    const float nearTail = exp(-radialThickness) - (1 - SUBSURFACE_NEAR_CAPTURED);
    const float farTail = exp(-radialThickness / SUBSURFACE_FAR_DISTANCE_SCALE) - (1 - SUBSURFACE_FAR_CAPTURED);
    const float tail =
        (SUBSURFACE_NEAR_WEIGHT * nearTail + (1 - SUBSURFACE_NEAR_WEIGHT) * farTail) / GetSubsurfaceCapturedEnergy();
    return tail > 0 ? min(tail, fractions.Transmitted) / tail : 0.0;
}
/// Visit the region's hits in the near-child-first order of TraceBvh. Return the count and write either the
/// requested hit by index or the nearest hit of the segment.
uint VisitSubsurfaceHits(BvhRay ray, uint region, SubsurfaceProbeMode mode, uint stopIndex, out BvhHit outHit)
{
    outHit.Triangle = LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    outHit.DistanceWorld = mode == SubsurfaceProbeMode::FindNearest ? ray.MaximumDistanceWorld : 0;
    outHit.Barycentric = 0;
    outHit.HasExceededStack = false;
    uint visited = 0;
    if (Counts.y == 0 || ray.MaximumDistanceWorld <= 0)
        return visited;
    uint stack[LUDUS_REFERENCE_STACK_SIZE];
    stack[0] = 0;
    uint pending = 1;
    while (pending != 0)
    {
        --pending;
        BvhNode node = LoadBvhNode(stack[pending]);
        if (IntersectBvhBox(ray, node.MinimumWorld, node.MaximumWorld, ray.MaximumDistanceWorld) == false)
            continue;
        if (node.Count == 0)
        {
            if (pending > BVH_MAXIMUM_PENDING)
            {
                outHit.HasExceededStack = true;
                return visited;
            }
            bool isReversed = ray.DirectionWorld[node.SplitAxis] < 0;
            stack[pending] = isReversed == true ? node.Left : node.Right;
            stack[pending + 1] = isReversed == true ? node.Right : node.Left;
            pending += 2;
            continue;
        }
        for (uint slot = node.First; slot < node.First + node.Count; ++slot)
        {
            uint triangle = GetBvhLeafTriangle(slot);
            float distanceWorld;
            float2 barycentric;
            if (GetSubsurfaceRegion(triangle) != region ||
                IntersectBvhTriangle(triangle, ray, ray.MaximumDistanceWorld, distanceWorld, barycentric) == false)
                continue;
            bool isIndexedHit = mode == SubsurfaceProbeMode::Select && visited == stopIndex;
            bool isNearest = mode == SubsurfaceProbeMode::FindNearest &&
                             (distanceWorld < outHit.DistanceWorld ||
                              (distanceWorld == outHit.DistanceWorld && triangle < outHit.Triangle));
            if (isIndexedHit == true || isNearest == true)
            {
                outHit.Triangle = triangle;
                outHit.DistanceWorld = distanceWorld;
                outHit.Barycentric = barycentric;
                if (isIndexedHit == true)
                    return visited;
            }
            ++visited;
        }
    }
    return visited;
}
/// MakeChord: the chord of the truncation sphere about entryWorld parallel to `axisWorld` through the point at
/// radial offset `radialWorld`, traced against the axis.
BvhRay MakeSubsurfaceChord(float3 entryWorld, float3 radialWorld, float3 axisWorld, float sphereRadiusWorld)
{
    float radiusSquared = dot(radialWorld, radialWorld);
    float halfLength = sqrt(max(0, sphereRadiusWorld * sphereRadiusWorld - radiusSquared));
    BvhRay ray;
    ray.OriginWorld = entryWorld + radialWorld + axisWorld * halfLength;
    ray.DirectionWorld = -axisWorld;
    ray.MinimumDistanceWorld = 0;
    ray.MaximumDistanceWorld = 2 * halfLength;
    return ray;
}
float3 GetSubsurfaceAxis(float3 normalWorld, uint axis)
{
    float3 tangentWorld = NormalizeOrZero(
        cross(abs(normalWorld.z) < SUBSURFACE_BASIS_POLE_COSINE ? float3(0, 0, 1) : float3(0, 1, 0), normalWorld));
    return axis == 0 ? normalWorld : (axis == 1 ? tangentWorld : cross(normalWorld, tangentWorld));
}
/// SampleReferenceSubsurfaceExit. randomsA holds the axis, channel, component and radius values, randomsB the angle
/// and hit values. The probe frame's normal is the entry's oriented geometric normal; albedo is the entry's base
/// colour.
SubsurfaceExit SampleSubsurfaceExit(uint entryTriangle,
                                    float3 entryWorld,
                                    float3 entryNormalWorld,
                                    float3 distanceWorld,
                                    float3 albedo,
                                    float4 randomsA,
                                    float2 randomsB)
{
    SubsurfaceExit result;
    result.Outcome = SUBSURFACE_NULL;
    result.Triangle = LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    result.Barycentric = 0;
    result.PositionWorld = 0;
    result.Weight = 0;
    uint region = GetSubsurfaceRegion(entryTriangle);
    uint channels = (distanceWorld.x > 0 ? 1 : 0) + (distanceWorld.y > 0 ? 1 : 0) + (distanceWorld.z > 0 ? 1 : 0);
    if (region == LUDUS_REFERENCE_SUBSURFACE_NO_REGION || channels == 0 || IsFiniteBits(entryWorld) == false ||
        IsFiniteBits(entryNormalWorld) == false || IsFiniteBits(distanceWorld) == false ||
        IsFiniteBits(albedo) == false)
    {
        result.Outcome = SUBSURFACE_INVALID;
        return result;
    }
    uint axis = randomsA.x < SUBSURFACE_NORMAL_AXIS_PROBABILITY
                    ? 0
                    : (randomsA.x < SUBSURFACE_NORMAL_AXIS_PROBABILITY + SUBSURFACE_TANGENT_AXIS_PROBABILITY ? 1 : 2);
    float3 firstWorld = GetSubsurfaceAxis(entryNormalWorld, (axis + 1) % SUBSURFACE_AXES);
    float3 secondWorld = GetSubsurfaceAxis(entryNormalWorld, (axis + 2) % SUBSURFACE_AXES);
    uint selected = min(uint(randomsA.y * float(channels)), channels - 1);
    float channelDistanceWorld = 0;
    uint seen = 0;
    for (uint channel = 0; channel < 3; ++channel)
    {
        float value = distanceWorld[channel];
        if (value > 0)
        {
            if (seen == selected)
                channelDistanceWorld = value;
            ++seen;
        }
    }
    float nearProbability = SUBSURFACE_NEAR_WEIGHT * SUBSURFACE_NEAR_CAPTURED / GetSubsurfaceCapturedEnergy();
    bool isNear = randomsA.z < nearProbability;
    float decayWorld = isNear == true ? channelDistanceWorld : SUBSURFACE_FAR_DISTANCE_SCALE * channelDistanceWorld;
    float captured = isNear == true ? SUBSURFACE_NEAR_CAPTURED : SUBSURFACE_FAR_CAPTURED;
    float radiusWorld = -decayWorld * log(1 - randomsA.w * captured);
    float angle = 2 * PI * randomsB.x;
    float largestDistanceWorld = max(max(distanceWorld.x, distanceWorld.y), distanceWorld.z);
    float sphereRadiusWorld = SUBSURFACE_RADIUS_SCALE * largestDistanceWorld;
    float3 radialWorld = (firstWorld * cos(angle) + secondWorld * sin(angle)) * radiusWorld;
    BvhRay probe =
        MakeSubsurfaceChord(entryWorld, radialWorld, GetSubsurfaceAxis(entryNormalWorld, axis), sphereRadiusWorld);
    BvhHit hit;
    uint count = VisitSubsurfaceHits(probe, region, SubsurfaceProbeMode::Count, 0, hit);
    if (hit.HasExceededStack == true)
    {
        result.Outcome = SUBSURFACE_CAPACITY_EXCEEDED;
        return result;
    }
    if (count == 0)
        return result;
    uint chosen = min(uint(randomsB.y * float(count)), count - 1);
    VisitSubsurfaceHits(probe, region, SubsurfaceProbeMode::Select, chosen, hit);
    if (hit.HasExceededStack == true || hit.Triangle == LUDUS_GPU_PREVIEW_INVALID_TRIANGLE)
    {
        result.Outcome = hit.HasExceededStack == true ? SUBSURFACE_CAPACITY_EXCEEDED : SUBSURFACE_INVALID;
        return result;
    }
    result.Triangle = hit.Triangle;
    result.Barycentric = hit.Barycentric;
    float u = hit.Barycentric.x;
    float v = hit.Barycentric.y;
    result.PositionWorld = SceneValue(hit.Triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS).xyz * (1 - u - v) +
                           SceneValue(hit.Triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 1).xyz * u +
                           SceneValue(hit.Triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 2).xyz * v;
    float3 exitNormalWorld =
        SceneValue(hit.Triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + LUDUS_GPU_PREVIEW_GEOMETRIC_NORMAL_WORD).xyz;
    float3 offsetWorld = result.PositionWorld - entryWorld;
    float density = 0;
    for (uint other = 0; other < SUBSURFACE_AXES; ++other)
    {
        float3 axisWorld = GetSubsurfaceAxis(entryNormalWorld, other);
        float cosine = abs(dot(exitNormalWorld, axisWorld));
        if (cosine == 0)
            continue;
        float3 otherRadialWorld = offsetWorld - axisWorld * dot(offsetWorld, axisWorld);
        float3 profile = EvaluateSubsurfaceProfile(distanceWorld, length(otherRadialWorld));
        float channelDensity = (profile.x + profile.y + profile.z) / float(channels);
        if (channelDensity <= 0)
            continue;
        uint otherCount = count;
        if (other != axis)
        {
            BvhHit counted;
            otherCount =
                VisitSubsurfaceHits(MakeSubsurfaceChord(entryWorld, otherRadialWorld, axisWorld, sphereRadiusWorld),
                                    region,
                                    SubsurfaceProbeMode::Count,
                                    0,
                                    counted);
            if (counted.HasExceededStack == true)
            {
                result.Outcome = SUBSURFACE_CAPACITY_EXCEEDED;
                return result;
            }
        }
        if (otherCount != 0)
            density += (other == 0 ? SUBSURFACE_NORMAL_AXIS_PROBABILITY : SUBSURFACE_TANGENT_AXIS_PROBABILITY) *
                       cosine * channelDensity / float(otherCount);
    }
    float3 profile = EvaluateSubsurfaceProfile(distanceWorld, length(offsetWorld));
    if (IsFiniteBits(density) == false || IsFiniteBits(profile) == false)
    {
        result.Outcome = SUBSURFACE_INVALID;
        return result;
    }
    if (density <= 0)
        return result;
    BvhRay thicknessProbe;
    thicknessProbe.OriginWorld = entryWorld;
    thicknessProbe.DirectionWorld = -entryNormalWorld;
    thicknessProbe.MaximumDistanceWorld = largestDistanceWorld * LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE;
    thicknessProbe.MinimumDistanceWorld = largestDistanceWorld * LUDUS_REFERENCE_SUBSURFACE_SLAB_MIN_SCALE;
    BvhHit opposite;
    VisitSubsurfaceHits(thicknessProbe, region, SubsurfaceProbeMode::FindNearest, 0, opposite);
    if (opposite.HasExceededStack == true)
    {
        result.Outcome = SUBSURFACE_CAPACITY_EXCEEDED;
        return result;
    }
    float thicknessWorld = 0;
    if (opposite.Triangle != LUDUS_GPU_PREVIEW_INVALID_TRIANGLE)
    {
        float3 oppositeNormalWorld =
            SceneValue(opposite.Triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + LUDUS_GPU_PREVIEW_GEOMETRIC_NORMAL_WORD)
                .xyz;
        if (dot(oppositeNormalWorld, thicknessProbe.DirectionWorld) > LUDUS_REFERENCE_SUBSURFACE_SLAB_NORMAL_COSINE)
            thicknessWorld = opposite.DistanceWorld;
    }
    bool isTransmission = dot(exitNormalWorld, entryNormalWorld) < 0 && dot(offsetWorld, entryNormalWorld) < 0;
    float scaledThickness = thicknessWorld / largestDistanceWorld;
    float3 scale =
        float3(ComputeSlabProfileScale(albedo.x, thicknessWorld, distanceWorld.x, scaledThickness, isTransmission),
               ComputeSlabProfileScale(albedo.y, thicknessWorld, distanceWorld.y, scaledThickness, isTransmission),
               ComputeSlabProfileScale(albedo.z, thicknessWorld, distanceWorld.z, scaledThickness, isTransmission));
    result.Weight = albedo * profile * scale / density;
    if (IsFiniteBits(result.Weight) == false)
    {
        result.Outcome = SUBSURFACE_INVALID;
        return result;
    }
    result.Outcome = any(result.Weight > 0) == true ? SUBSURFACE_EXIT : SUBSURFACE_NULL;
    return result;
}
/// TransportReferenceSubsurfaceView: the entry view rotated into the exit's frame.
float3 TransportSubsurfaceView(float3 entryViewWorld, float3 entryNormalWorld, float3 exitNormalWorld)
{
    float cosine = dot(entryNormalWorld, exitNormalWorld);
    if (1 + cosine <= LUDUS_REFERENCE_SUBSURFACE_OPPOSED_NORMAL_TOLERANCE)
    {
        float3 tangentWorld = GetSubsurfaceAxis(entryNormalWorld, 1);
        return tangentWorld * (2 * dot(tangentWorld, entryViewWorld)) - entryViewWorld;
    }
    float3 axisWorld = cross(entryNormalWorld, exitNormalWorld);
    return entryViewWorld * cosine + cross(axisWorld, entryViewWorld) +
           axisWorld * (dot(axisWorld, entryViewWorld) / (1 + cosine));
}
/// ComputeReferenceSubsurfaceTransmission: 1 - F of the metallic/roughness dielectric at the half vector of the entry
/// view and the exit light directions.
float ComputeSubsurfaceTransmission(float3 entryViewWorld, float3 lightWorld)
{
    float3 halfWorld = NormalizeOrZero(entryViewWorld + lightWorld);
    float oneMinus = 1 - clamp(dot(entryViewWorld, halfWorld), 0, 1);
    float square = oneMinus * oneMinus;
    float fresnel =
        SUBSURFACE_DIELECTRIC_REFLECTANCE + (1 - SUBSURFACE_DIELECTRIC_REFLECTANCE) * (square * square * oneMinus);
    return 1 - fresnel;
}
