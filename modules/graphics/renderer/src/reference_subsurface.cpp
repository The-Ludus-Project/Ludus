#include "internal/reference_subsurface.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <cstring>

// Subsurface scattering of the RT1 CPU oracle; shaders/reference_subsurface.slang is the GPU twin and repeats these
// binary32 operations in the same order, except that this file evaluates exp and log in binary64 and rounds.
// Thanks to Per H. Christensen and Brent Burley, "Approximate Reflectance Profiles for Efficient Subsurface
// Scattering", Pixar Technical Memo 15-04 (2015), https://www.seanet.com/~myandper/abstract/memo1504.htm , sections
// 2-4, for the normalized diffusion profile R(r) = (exp(-r / d) + exp(-r / 3d)) / (8 pi d r) with its own scattering
// distance d. Its radial density is an exact mixture of two exponentials with weights 1/4 and 3/4, which this file
// samples by inversion after truncating both at LUDUS_REFERENCE_SUBSURFACE_RADIUS_SCALE distances.
// Thanks to Alan King, Christopher Kulla, Alejandro Conty and Marcos Fajardo, "BSSRDF Importance Sampling", SIGGRAPH
// 2013 Talks, article 48, https://doi.org/10.1145/2504459.2504520 , for probing a disk of sampled radius along the
// normal and two tangent axes and combining the three axes with multiple importance sampling, and to Matt Pharr, Wenzel
// Jakob and Greg Humphreys, "Physically Based Rendering", 3rd edition, sections 15.4-15.5,
// https://pbr-book.org/3ed-2018/Light_Transport_II_Volume_Rendering/Sampling_Subsurface_Reflection_Functions , for the
// chord of the truncation sphere, the uniform choice among the probe's hits and the area density of Pdf_Sp. Ludus
// departs from pbrt-v3 by counting each axis's hits on that axis's own chord through the exit point, so the combined
// density is the exact one-sample balance heuristic, by confining the probe to the entry's connected region, and by
// keeping the metallic/roughness diffuse term's Fresnel factor, read at the exit with the entry view rotated into the
// exit's frame (TransportReferenceSubsurfaceView), instead of pbrt-v3's normalized Fresnel moment.
namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace math = foundation::math;
using Status = rhi::RasterStatus;
namespace
{
constexpr usize TRIANGLE_CORNERS = 3;
constexpr usize CHANNELS = 3;
constexpr usize AXES = 3;
constexpr float32 RADIUS_SCALE = LUDUS_REFERENCE_SUBSURFACE_RADIUS_SCALE;
constexpr float32 NEAR_WEIGHT = static_cast<float32>(LUDUS_REFERENCE_SUBSURFACE_NEAR_WEIGHT);
constexpr float32 NEAR_CAPTURED = static_cast<float32>(LUDUS_REFERENCE_SUBSURFACE_NEAR_CAPTURED);
constexpr float32 FAR_CAPTURED = static_cast<float32>(LUDUS_REFERENCE_SUBSURFACE_FAR_CAPTURED);
constexpr float32 NORMAL_AXIS_PROBABILITY = static_cast<float32>(LUDUS_REFERENCE_SUBSURFACE_NORMAL_AXIS_PROBABILITY);
constexpr float32 TANGENT_AXIS_PROBABILITY = static_cast<float32>(LUDUS_REFERENCE_SUBSURFACE_TANGENT_AXIS_PROBABILITY);
/// Ratio of the far component's decay length to the scattering distance.
constexpr float32 FAR_DISTANCE_SCALE = 3;
/// 8 pi d r is the profile's denominator.
constexpr float32 PROFILE_DENOMINATOR_SCALE = 8;
/// Reflectance at normal incidence of the metallic/roughness dielectric (reference_bsdf.cpp's f0 at zero metallic).
constexpr float32 DIELECTRIC_REFLECTANCE = 0.04F;
/// Below this absolute normal component, the frame's first tangent starts from the world Z axis; otherwise from Y.
constexpr float32 BASIS_POLE_COSINE = 0.999F;

float32 Exp(float32 value) noexcept
{
    return static_cast<float32>(math::Exp(static_cast<float64>(value)));
}
float32 Log(float32 value) noexcept
{
    return static_cast<float32>(math::Log(static_cast<float64>(value)));
}
/// Energy of the truncated profile, NEAR_WEIGHT * NEAR_CAPTURED + (1 - NEAR_WEIGHT) * FAR_CAPTURED.
float32 GetCapturedEnergy() noexcept
{
    return NEAR_WEIGHT * NEAR_CAPTURED + (1 - NEAR_WEIGHT) * FAR_CAPTURED;
}
float32 GetComponent(math::Vector3 value, usize channel) noexcept
{
    return channel == 0 ? value.X : (channel == 1 ? value.Y : value.Z);
}
float32 EvaluateChannelProfile(float32 distanceWorld, float32 radiusWorld) noexcept
{
    if (distanceWorld <= 0 || radiusWorld <= 0 || radiusWorld >= RADIUS_SCALE * distanceWorld)
    {
        return 0;
    }
    return (Exp(-radiusWorld / distanceWorld) + Exp(-radiusWorld / (FAR_DISTANCE_SCALE * distanceWorld))) /
           (PROFILE_DENOMINATOR_SCALE * math::kPiF * distanceWorld * radiusWorld * GetCapturedEnergy());
}
struct SubsurfaceSlab final
{
    float32 ThicknessWorld;
    float32 ScaledThickness;
    bool IsTransmission;
};
/// The factor of one channel's half-space profile at an exit on the entry's side or, with IsTransmission, on the
/// opposite face. The profile integrates to one over the near plane and to its tail beyond the thickness over the far
/// one, so the far factor divides the slab's transmitted fraction by that tail.
float32
ComputeSlabProfileScale(const ReferenceSubsurfaceEntry& entry, usize channel, const SubsurfaceSlab& slab) noexcept
{
    const float32 distanceWorld = GetComponent(entry.DistanceWorld, channel);
    if (slab.ThicknessWorld <= 0 || distanceWorld <= 0)
    {
        return slab.IsTransmission == true ? 0.0F : 1.0F;
    }
    const ReferenceSubsurfaceSlabFractions fractions =
        EvaluateReferenceSubsurfaceSlab(GetComponent(entry.Albedo, channel), slab.ScaledThickness);
    if (slab.IsTransmission == false)
    {
        return fractions.Reflected;
    }
    const float32 radialThickness = slab.ThicknessWorld / distanceWorld;
    if (radialThickness >= RADIUS_SCALE)
    {
        return 0;
    }
    const float32 nearTail = Exp(-radialThickness) - (1 - NEAR_CAPTURED);
    const float32 farTail = Exp(-radialThickness / FAR_DISTANCE_SCALE) - (1 - FAR_CAPTURED);
    const float32 tail = (NEAR_WEIGHT * nearTail + (1 - NEAR_WEIGHT) * farTail) / GetCapturedEnergy();
    return tail > 0 ? math::Min(tail, fractions.Transmitted) / tail : 0.0F;
}
/// The probe frame of an entry normal: the normal, then the two tangents of the reference BSDF's basis.
struct SubsurfaceFrame final
{
    StaticArray<math::Vector3, AXES> Axes{};
};
SubsurfaceFrame MakeFrame(math::Vector3 normalWorld) noexcept
{
    SubsurfaceFrame frame;
    const math::Vector3 tangent = ReferenceNormalize(
        math::Cross(math::Abs(normalWorld.Z) < BASIS_POLE_COSINE ? math::Vector3{0, 0, 1} : math::Vector3{0, 1, 0},
                    normalWorld));
    frame.Axes[0] = normalWorld;
    frame.Axes[1] = tangent;
    frame.Axes[2] = math::Cross(normalWorld, tangent);
    return frame;
}
float32 GetAxisProbability(usize axis) noexcept
{
    return axis == 0 ? NORMAL_AXIS_PROBABILITY : TANGENT_AXIS_PROBABILITY;
}
/// The chord of the truncation sphere about entryWorld parallel to `axis` through the point at radial offset
/// `radialWorld` from the entry, traced against the axis.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the sphere's radius in metres, then the probe's region identity.
ReferenceSubsurfaceProbe MakeChord(math::Vector3 entryWorld,
                                   math::Vector3 radialWorld,
                                   math::Vector3 axisWorld,
                                   float32 sphereRadiusWorld,
                                   uint32 region) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float32 radiusSquared = math::Dot(radialWorld, radialWorld);
    const float32 halfLength = math::Sqrt(math::Max(0.0F, sphereRadiusWorld * sphereRadiusWorld - radiusSquared));
    return
    {
        .OriginWorld = entryWorld + radialWorld + axisWorld * halfLength,
        .DirectionWorld = -axisWorld,
        .LengthWorld = 2 * halfLength,
        .Region = region,
    };
}
struct SubsurfaceCorner final
{
    uint32 Instance = 0;
    StaticArray<uint32, CHANNELS> Bits{};
    uint32 Triangle = 0;
};
bool IsSamePosition(const SubsurfaceCorner& left, const SubsurfaceCorner& right) noexcept
{
    return left.Instance == right.Instance && left.Bits == right.Bits;
}
bool IsCornerLess(const SubsurfaceCorner& left, const SubsurfaceCorner& right) noexcept
{
    if (left.Instance != right.Instance)
    {
        return left.Instance < right.Instance;
    }
    for (usize axis = 0; axis < CHANNELS; ++axis)
    {
        if (left.Bits[axis] != right.Bits[axis])
        {
            return left.Bits[axis] < right.Bits[axis];
        }
    }
    return left.Triangle < right.Triangle;
}
uint32 FindRoot(Array<uint32>& inoutParents, uint32 triangle) noexcept
{
    while (inoutParents[triangle] != triangle)
    {
        inoutParents[triangle] = inoutParents[inoutParents[triangle]];
        triangle = inoutParents[triangle];
    }
    return triangle;
}
bool IsSubsurfaceTriangle(const ReferenceSceneData& scene, const ReferenceTriangle& triangle) noexcept
{
    return triangle.Area > 0 && triangle.Instance < scene.InstanceCount &&
           HasReferenceSubsurface(*scene.Instances[triangle.Instance].Surface) == true;
}
} // namespace

uint64 GetReferenceSubsurfaceRegionBytes(uint64 triangles, uint64 subsurfaceTriangles) noexcept
{
    return subsurfaceTriangles == 0
               ? 0
               : triangles * sizeof(uint32) + subsurfaceTriangles * TRIANGLE_CORNERS * sizeof(SubsurfaceCorner);
}
Status BuildReferenceSubsurfaceRegions(ReferenceSceneData& inoutScene) noexcept
{
    usize subsurfaceTriangles = 0;
    for (const ReferenceTriangle& triangle : inoutScene.Triangles)
    {
        subsurfaceTriangles += IsSubsurfaceTriangle(inoutScene, triangle) == true ? 1 : 0;
    }
    if (subsurfaceTriangles == 0)
    {
        return Status::Ready;
    }
    Array<uint32> parents;
    Array<SubsurfaceCorner> corners;
    if (parents.TryResize(inoutScene.Triangles.GetSize()) == false ||
        corners.TryEnsureCapacity(subsurfaceTriangles * TRIANGLE_CORNERS) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize index = 0; index < inoutScene.Triangles.GetSize(); ++index)
    {
        parents[index] = static_cast<uint32>(index);
        const ReferenceTriangle& triangle = inoutScene.Triangles[index];
        if (IsSubsurfaceTriangle(inoutScene, triangle) == false)
        {
            continue;
        }
        for (const math::Vector3& position : triangle.Positions)
        {
            SubsurfaceCorner corner;
            corner.Instance = triangle.Instance;
            std::memcpy(&corner.Bits[0], &position.X, sizeof(uint32));
            std::memcpy(&corner.Bits[1], &position.Y, sizeof(uint32));
            std::memcpy(&corner.Bits[2], &position.Z, sizeof(uint32));
            corner.Triangle = static_cast<uint32>(index);
            static_cast<void>(corners.TryAdd(corner));
        }
    }
    Sort(corners.GetData(), corners.GetSize(), IsCornerLess);
    for (usize index = 1; index < corners.GetSize(); ++index)
    {
        if (IsSamePosition(corners[index - 1], corners[index]) == false)
        {
            continue;
        }
        const uint32 first = FindRoot(parents, corners[index - 1].Triangle);
        const uint32 second = FindRoot(parents, corners[index].Triangle);
        // The lower index stays the root, so each region is named by its lowest triangle.
        if (first < second)
        {
            parents[second] = first;
        }
        else if (second < first)
        {
            parents[first] = second;
        }
    }
    for (usize index = 0; index < inoutScene.Triangles.GetSize(); ++index)
    {
        ReferenceTriangle& triangle = inoutScene.Triangles[index];
        triangle.SubsurfaceRegion = IsSubsurfaceTriangle(inoutScene, triangle) == true
                                        ? FindRoot(parents, static_cast<uint32>(index))
                                        : LUDUS_REFERENCE_SUBSURFACE_NO_REGION;
    }
    return Status::Ready;
}
// Thanks to Bruce Hapke, "Bidirectional reflectance spectroscopy: 1. Theory", JGR 86(B4), 1981, pp. 3039-3054,
// https://doi.org/10.1029/JB086iB04p03039, for approximating Chandrasekhar's H by a rational function of
// sqrt(1 - alpha), which makes the half-space reflectance invertible in closed form. This file replaces its value at
// alpha = 1 by the exact one and corrects the root. Thanks to Craig Donner and Henrik Wann Jensen, "Light Diffusion in
// Multi-Layered Translucent Materials", SIGGRAPH 2005, section 3, https://cseweb.ucsd.edu/~henrik/papers/layered/, for
// treating finite-slab reflectance and transmittance jointly. This fit keeps Ludus's existing lateral kernel and does
// not use multipoles.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the unitless base colour, then the thickness over the distance.
ReferenceSubsurfaceSlabFractions EvaluateReferenceSubsurfaceSlab(float32 albedo, float32 scaledThickness) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float32 clampedAlbedo = math::Clamp(albedo, 0.0F, 1.0F);
    const float32 opticalDepth = scaledThickness * LUDUS_REFERENCE_SUBSURFACE_SLAB_OPTICAL_DEPTH_SCALE;
    // Solve 8 (1 - F0) A = (1 - s^2) H^2 for s with H = H1 / (1 + (H1 - 1) s), a quadratic in s.
    constexpr float32 CONSERVATIVE_H = LUDUS_REFERENCE_SUBSURFACE_SLAB_CONSERVATIVE_H;
    constexpr float32 CONSERVATIVE_H_SQUARED = CONSERVATIVE_H * CONSERVATIVE_H;
    constexpr float32 H_SLOPE = CONSERVATIVE_H - 1;
    const float32 scaledAlbedo = LUDUS_REFERENCE_SUBSURFACE_SLAB_ALBEDO_SCALE * clampedAlbedo;
    const float32 root = (CONSERVATIVE_H * math::Sqrt(CONSERVATIVE_H_SQUARED + scaledAlbedo * (H_SLOPE * H_SLOPE - 1)) -
                          scaledAlbedo * H_SLOPE) /
                         (CONSERVATIVE_H_SQUARED + scaledAlbedo * H_SLOPE * H_SLOPE);
    const float32 absorption =
        root * (1 + LUDUS_REFERENCE_SUBSURFACE_SLAB_ABSORPTION_CORRECTION * (1 - root) * (1 - root));
    const float32 absorptionSquared = absorption * absorption;
    // The diffusion limit's decay rate is sqrt(3) s.
    constexpr float32 DIFFUSION_RATE_SQUARED = 3;
    const float32 decayRate = math::Min(
        1.0F,
        absorption * math::Sqrt(DIFFUSION_RATE_SQUARED -
                                absorptionSquared * (LUDUS_REFERENCE_SUBSURFACE_SLAB_DECAY_BASE +
                                                     LUDUS_REFERENCE_SUBSURFACE_SLAB_DECAY_SLOPE * absorptionSquared)));
    const float32 internalReflection = Exp(-LUDUS_REFERENCE_SUBSURFACE_SLAB_INTERNAL_REFLECTION_RATE * absorption);
    const float32 decay = Exp(-decayRate * opticalDepth);
    // Light that crosses the slab any number of times, attenuated and returned by both faces.
    const float32 crossing = decay / (1 - internalReflection * decay * decay);

    const float32 transientExcess = LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSIENT_MINIMUM +
                                    (1 - decayRate) * (LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSIENT_BASE +
                                                       LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSIENT_SLOPE * decayRate);
    const float32 transmissionAmplitude =
        decayRate *
        (LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_BASE +
         decayRate * (LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_SLOPE +
                      LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_CURVE * decayRate)) /
        transientExcess;
    const float32 transmissionTransient = Exp(-(decayRate + transientExcess) * opticalDepth) / (1 - internalReflection);
    float32 transmitted = math::Max(0.0F, transmissionAmplitude * (crossing - transmissionTransient));

    const float32 reflectionLoss =
        decayRate * (LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_BASE +
                     decayRate * (LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_SLOPE +
                                  LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_CURVE * decayRate));
    const float32 reflectionRate = LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTION_RATE_BASE +
                                   LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTION_RATE_SLOPE * decayRate;
    const float32 reflectionTransient =
        (1 - reflectionLoss / (1 - internalReflection)) * Exp(-reflectionRate * opticalDepth);
    const float32 reflected = math::Clamp(1 - reflectionLoss * decay * crossing - reflectionTransient, 0.0F, 1.0F);
    // Two Lambertian exits cannot return more than the light that entered.
    if (clampedAlbedo * (reflected + transmitted) > 1)
    {
        transmitted = 1 / clampedAlbedo - reflected;
    }

    const float32 solidBlend =
        math::Clamp((scaledThickness - LUDUS_REFERENCE_SUBSURFACE_SLAB_THIN_SCALE) /
                        (LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE - LUDUS_REFERENCE_SUBSURFACE_SLAB_THIN_SCALE),
                    0.0F,
                    1.0F);
    constexpr float32 SMOOTHSTEP_SCALE = 3;
    const float32 slabWeight = 1 - solidBlend * solidBlend * (SMOOTHSTEP_SCALE - 2 * solidBlend);
    return { .Reflected = 1 - slabWeight * (1 - reflected), .Transmitted = slabWeight * transmitted };
}
math::Vector3 EvaluateReferenceSubsurfaceProfile(math::Vector3 distanceWorld, float32 radiusWorld) noexcept
{
    return {EvaluateChannelProfile(distanceWorld.X, radiusWorld),
            EvaluateChannelProfile(distanceWorld.Y, radiusWorld),
            EvaluateChannelProfile(distanceWorld.Z, radiusWorld)};
}
namespace
{
ReferenceSubsurfaceOutcome GetProbeFailure(Status status) noexcept
{
    return status == Status::CapacityExceeded ? ReferenceSubsurfaceOutcome::CapacityExceeded
                                              : ReferenceSubsurfaceOutcome::Invalid;
}
/// The probe setup that sampling and evaluating one entry's exits share.
struct SubsurfaceProbes final
{
    SubsurfaceFrame Frame{};
    uint32 Region = LUDUS_REFERENCE_SUBSURFACE_NO_REGION;
    /// Channels with a positive scattering distance.
    uint32 Channels = 0;
    float32 LargestDistanceWorld = 0;
    float32 SphereRadiusWorld = 0;
};
/// Validate the entry and prepare its probes. False for an entry that SampleReferenceSubsurfaceExit reports Invalid.
bool PrepareProbes(const ReferenceSceneData& scene,
                   const ReferenceSubsurfaceEntry& entry,
                   SubsurfaceProbes& outProbes) noexcept
{
    if (entry.Triangle >= scene.Triangles.GetSize() || math::IsFinite(entry.PositionWorld) == false ||
        math::IsFinite(entry.NormalWorld) == false || math::IsFinite(entry.DistanceWorld) == false ||
        math::IsFinite(entry.Albedo) == false)
    {
        return false;
    }
    const uint32 region = scene.Triangles[entry.Triangle].SubsurfaceRegion;
    uint32 channels = 0;
    for (usize channel = 0; channel < CHANNELS; ++channel)
    {
        channels += GetComponent(entry.DistanceWorld, channel) > 0 ? 1 : 0;
    }
    if (region == LUDUS_REFERENCE_SUBSURFACE_NO_REGION || channels == 0)
    {
        return false;
    }
    outProbes.Frame = MakeFrame(entry.NormalWorld);
    outProbes.Region = region;
    outProbes.Channels = channels;
    outProbes.LargestDistanceWorld =
        math::Max(math::Max(entry.DistanceWorld.X, entry.DistanceWorld.Y), entry.DistanceWorld.Z);
    outProbes.SphereRadiusWorld = RADIUS_SCALE * outProbes.LargestDistanceWorld;
    return true;
}
/// Evaluate an exit hit of the probes' region. When knownAxis is below AXES, knownCount is the number of region hits
/// on that axis's chord, which the sampler has already counted through its disk point.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the known axis, then its count.
ReferenceSubsurfaceExitEvaluation EvaluateExit(const ReferenceSceneData& scene,
                                               const ReferenceSubsurfaceEntry& entry,
                                               const SubsurfaceProbes& probes,
                                               const ReferenceSubsurfaceHit& hit,
                                               usize knownAxis,
                                               uint32 knownCount) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    ReferenceSubsurfaceExitEvaluation result;
    const ReferenceTriangle& exitTriangle = scene.Triangles[hit.Triangle];
    result.PositionWorld = InterpolateReferencePosition(exitTriangle, hit.U, hit.V);
    if (exitTriangle.SubsurfaceRegion != probes.Region)
    {
        return result;
    }
    const math::Vector3 offsetWorld = result.PositionWorld - entry.PositionWorld;
    float32 density = 0;
    for (usize other = 0; other < AXES; ++other)
    {
        const math::Vector3 axisWorld = probes.Frame.Axes[other];
        const float32 cosine = math::Abs(math::Dot(exitTriangle.GeometricNormal, axisWorld));
        if (cosine == 0)
        {
            continue;
        }
        const math::Vector3 otherRadialWorld = offsetWorld - axisWorld * math::Dot(offsetWorld, axisWorld);
        const math::Vector3 profile =
            EvaluateReferenceSubsurfaceProfile(entry.DistanceWorld, math::Length(otherRadialWorld));
        const float32 channelDensity = (profile.X + profile.Y + profile.Z) / static_cast<float32>(probes.Channels);
        if (channelDensity <= 0)
        {
            continue;
        }
        uint32 otherCount = knownCount;
        if (other != knownAxis)
        {
            const Status status = CountReferenceSubsurfaceHits(
                scene,
                MakeChord(entry.PositionWorld, otherRadialWorld, axisWorld, probes.SphereRadiusWorld, probes.Region),
                otherCount);
            if (status != Status::Ready)
            {
                result.Outcome = GetProbeFailure(status);
                return result;
            }
        }
        if (otherCount != 0)
        {
            density += GetAxisProbability(other) * cosine * channelDensity / static_cast<float32>(otherCount);
        }
    }
    const math::Vector3 profile = EvaluateReferenceSubsurfaceProfile(entry.DistanceWorld, math::Length(offsetWorld));
    if (math::IsFinite(density) == false || math::IsFinite(profile) == false)
    {
        result.Outcome = ReferenceSubsurfaceOutcome::Invalid;
        return result;
    }
    if (density <= 0)
    {
        return result;
    }
    float32 thicknessWorld = 0;
    const ReferenceSubsurfaceProbe thicknessProbe
    {
        .OriginWorld = entry.PositionWorld,
        .DirectionWorld = -entry.NormalWorld,
        .LengthWorld = probes.LargestDistanceWorld * LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE,
        .Region = probes.Region,
        .MinimumDistanceWorld = probes.LargestDistanceWorld * LUDUS_REFERENCE_SUBSURFACE_SLAB_MIN_SCALE,
    };
    const Status status = MeasureReferenceSubsurfaceThickness(scene, thicknessProbe, thicknessWorld);
    if (status != Status::Ready)
    {
        result.Outcome = GetProbeFailure(status);
        return result;
    }
    const SubsurfaceSlab slab
    {
        .ThicknessWorld = thicknessWorld,
        .ScaledThickness = thicknessWorld / probes.LargestDistanceWorld,
        .IsTransmission = math::Dot(exitTriangle.GeometricNormal, entry.NormalWorld) < 0 &&
                          math::Dot(offsetWorld, entry.NormalWorld) < 0,
    };
    const math::Vector3 scale{
        ComputeSlabProfileScale(entry, 0, slab),
        ComputeSlabProfileScale(entry, 1, slab),
        ComputeSlabProfileScale(entry, 2, slab),
    };
    result.DensityArea = density;
    result.Transport = math::Hadamard(math::Hadamard(entry.Albedo, profile), scale);
    result.Outcome = result.Transport.X > 0 || result.Transport.Y > 0 || result.Transport.Z > 0
                         ? ReferenceSubsurfaceOutcome::Exit
                         : ReferenceSubsurfaceOutcome::Null;
    return result;
}
} // namespace

ReferenceSubsurfaceExit SampleReferenceSubsurfaceExit(const ReferenceSceneData& scene,
                                                      const ReferenceSubsurfaceEntry& entry,
                                                      const ReferenceSubsurfaceRandom& random) noexcept
{
    ReferenceSubsurfaceExit result;
    SubsurfaceProbes probes;
    if (PrepareProbes(scene, entry, probes) == false)
    {
        result.Outcome = ReferenceSubsurfaceOutcome::Invalid;
        return result;
    }
    const SubsurfaceFrame& frame = probes.Frame;
    const usize axis = random.Axis < NORMAL_AXIS_PROBABILITY                              ? 0
                       : random.Axis < NORMAL_AXIS_PROBABILITY + TANGENT_AXIS_PROBABILITY ? 1
                                                                                          : 2;
    // The disk spans the two frame axes after the probe axis, in cyclic order.
    const math::Vector3 first = frame.Axes[(axis + 1) % AXES];
    const math::Vector3 second = frame.Axes[(axis + 2) % AXES];
    const uint32 selected =
        math::Min(static_cast<uint32>(random.Channel * static_cast<float32>(probes.Channels)), probes.Channels - 1);
    float32 distanceWorld = 0;
    uint32 seen = 0;
    for (usize channel = 0; channel < CHANNELS; ++channel)
    {
        const float32 value = GetComponent(entry.DistanceWorld, channel);
        if (value > 0)
        {
            if (seen == selected)
            {
                distanceWorld = value;
            }
            ++seen;
        }
    }
    const float32 nearProbability = NEAR_WEIGHT * NEAR_CAPTURED / GetCapturedEnergy();
    const bool isNear = random.Component < nearProbability;
    const float32 decayWorld = isNear == true ? distanceWorld : FAR_DISTANCE_SCALE * distanceWorld;
    const float32 captured = isNear == true ? NEAR_CAPTURED : FAR_CAPTURED;
    const float32 radiusWorld = -decayWorld * Log(1 - random.Radius * captured);
    const float32 angle = math::kTauF * random.Angle;
    const math::Vector3 radialWorld = (first * math::Cos(angle) + second * math::Sin(angle)) * radiusWorld;
    const ReferenceSubsurfaceProbe probe =
        MakeChord(entry.PositionWorld, radialWorld, frame.Axes[axis], probes.SphereRadiusWorld, probes.Region);
    uint32 count = 0;
    Status status = CountReferenceSubsurfaceHits(scene, probe, count);
    if (status != Status::Ready)
    {
        result.Outcome = GetProbeFailure(status);
        return result;
    }
    if (count == 0)
    {
        return result;
    }
    const uint32 chosen = math::Min(static_cast<uint32>(random.Hit * static_cast<float32>(count)), count - 1);
    status = FindReferenceSubsurfaceHit(scene, probe, chosen, result.Hit);
    if (status != Status::Ready)
    {
        result.Outcome = GetProbeFailure(status);
        return result;
    }
    const ReferenceSubsurfaceExitEvaluation evaluation = EvaluateExit(scene, entry, probes, result.Hit, axis, count);
    result.PositionWorld = evaluation.PositionWorld;
    if (evaluation.Outcome == ReferenceSubsurfaceOutcome::CapacityExceeded ||
        evaluation.Outcome == ReferenceSubsurfaceOutcome::Invalid)
    {
        result.Outcome = evaluation.Outcome;
        return result;
    }
    if (evaluation.DensityArea <= 0)
    {
        return result;
    }
    result.Weight = evaluation.Transport / evaluation.DensityArea;
    if (math::IsFinite(result.Weight) == false)
    {
        result.Outcome = ReferenceSubsurfaceOutcome::Invalid;
        return result;
    }
    result.Outcome = result.Weight.X > 0 || result.Weight.Y > 0 || result.Weight.Z > 0
                         ? ReferenceSubsurfaceOutcome::Exit
                         : ReferenceSubsurfaceOutcome::Null;
    return result;
}
ReferenceSubsurfaceExitEvaluation EvaluateReferenceSubsurfaceExit(const ReferenceSceneData& scene,
                                                                  const ReferenceSubsurfaceEntry& entry,
                                                                  const ReferenceSubsurfaceHit& hit) noexcept
{
    ReferenceSubsurfaceExitEvaluation result;
    SubsurfaceProbes probes;
    if (PrepareProbes(scene, entry, probes) == false || hit.Triangle >= scene.Triangles.GetSize())
    {
        result.Outcome = ReferenceSubsurfaceOutcome::Invalid;
        return result;
    }
    return EvaluateExit(scene, entry, probes, hit, AXES, 0);
}
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the view, then the entry's and the exit's normals.
math::Vector3 TransportReferenceSubsurfaceView(math::Vector3 entryViewWorld,
                                               math::Vector3 entryNormalWorld,
                                               math::Vector3 exitNormalWorld) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    constexpr float32 OPPOSED_TOLERANCE = static_cast<float32>(LUDUS_REFERENCE_SUBSURFACE_OPPOSED_NORMAL_TOLERANCE);
    const float32 cosine = math::Dot(entryNormalWorld, exitNormalWorld);
    if (1 + cosine <= OPPOSED_TOLERANCE)
    {
        const math::Vector3 tangentWorld = MakeFrame(entryNormalWorld).Axes[1];
        return tangentWorld * (2 * math::Dot(tangentWorld, entryViewWorld)) - entryViewWorld;
    }
    // Rodrigues' rotation about k = n_o x n_i by the angle between the normals: c v + k x v + k (k . v) / (1 + c).
    const math::Vector3 axisWorld = math::Cross(entryNormalWorld, exitNormalWorld);
    return entryViewWorld * cosine + math::Cross(axisWorld, entryViewWorld) +
           axisWorld * (math::Dot(axisWorld, entryViewWorld) / (1 + cosine));
}
float32 ComputeReferenceSubsurfaceTransmission(math::Vector3 entryViewWorld, math::Vector3 lightWorld) noexcept
{
    const math::Vector3 halfWorld = ReferenceNormalize(entryViewWorld + lightWorld);
    const float32 oneMinus = 1 - math::Clamp(math::Dot(entryViewWorld, halfWorld), 0.0F, 1.0F);
    const float32 square = oneMinus * oneMinus;
    const float32 fresnel = DIELECTRIC_REFLECTANCE + (1 - DIELECTRIC_REFLECTANCE) * (square * square * oneMinus);
    return 1 - fresnel;
}
} // namespace ludus::graphics::renderer::internal
