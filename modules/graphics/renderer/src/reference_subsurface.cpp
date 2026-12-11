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
// The two planar faces share one diffuse albedo budget. This is a fit to the all-order slab comparator's axial
// diffuse data. Thanks to Craig Donner and Henrik Wann Jensen, "Light Diffusion in Multi-Layered Translucent
// Materials", SIGGRAPH 2005, section 3, https://cseweb.ucsd.edu/~henrik/papers/layered/, for treating finite-slab
// reflectance and transmittance jointly. This fit keeps Ludus's existing lateral kernel and does not use multipoles.
float32 ComputeSlabProfileScale(float32 albedo,
                                float32 thicknessWorld,
                                float32 distanceWorld,
                                float32 scaledThickness,
                                bool isTransmission) noexcept
{
    if (thicknessWorld <= 0 || distanceWorld <= 0)
    {
        return isTransmission == true ? 0.0F : 1.0F;
    }
    const float32 solidBlend =
        math::Clamp((scaledThickness - LUDUS_REFERENCE_SUBSURFACE_SLAB_THIN_SCALE) /
                        (LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE - LUDUS_REFERENCE_SUBSURFACE_SLAB_THIN_SCALE),
                    0.0F,
                    1.0F);
    constexpr float32 SMOOTHSTEP_SCALE = 3;
    const float32 thinWeight = 1 - solidBlend * solidBlend * (SMOOTHSTEP_SCALE - 2 * solidBlend);
    const float32 singleScatterAlbedo = math::Clamp(albedo, 0.0F, 1.0F);
    const float32 opticalDepth = scaledThickness * LUDUS_REFERENCE_SUBSURFACE_SLAB_OPTICAL_DEPTH_SCALE;
    const float32 root = 1 + math::Sqrt(1 - singleScatterAlbedo);
    const float32 reflectionRate = LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTION_RATE_BASE -
                                   LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTION_RATE_SLOPE * singleScatterAlbedo;
    const float32 reflection = (LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_BASE +
                                LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_SLOPE * singleScatterAlbedo) *
                               (1 - Exp(-reflectionRate * opticalDepth)) / (root * root);
    if (isTransmission == false)
    {
        return 1 - thinWeight * (1 - reflection);
    }

    const float32 radialThickness = thicknessWorld / distanceWorld;
    if (radialThickness >= RADIUS_SCALE)
    {
        return 0;
    }
    const float32 nearTail = Exp(-radialThickness) - (1 - NEAR_CAPTURED);
    const float32 farTail = Exp(-radialThickness / FAR_DISTANCE_SCALE) - (1 - FAR_CAPTURED);
    const float32 tail = (NEAR_WEIGHT * nearTail + (1 - NEAR_WEIGHT) * farTail) / GetCapturedEnergy();
    const float32 transmissionRate = LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMISSION_RATE_BASE -
                                     LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMISSION_RATE_SLOPE * singleScatterAlbedo;
    const float32 transmissionPower = LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMISSION_POWER_BASE +
                                      LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMISSION_POWER_SLOPE * singleScatterAlbedo;
    const float32 transmissionDepth = Exp(transmissionPower * Log(opticalDepth));
    const float32 transmission = (LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_BASE +
                                  LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_SLOPE * singleScatterAlbedo) *
                                 (1 - Exp(-opticalDepth)) * Exp(-transmissionRate * transmissionDepth);
    return tail > 0 ? thinWeight * math::Min(tail, math::Min(transmission, 1 - reflection)) / tail : 0.0F;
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
math::Vector3 EvaluateReferenceSubsurfaceProfile(math::Vector3 distanceWorld, float32 radiusWorld) noexcept
{
    return {EvaluateChannelProfile(distanceWorld.X, radiusWorld),
            EvaluateChannelProfile(distanceWorld.Y, radiusWorld),
            EvaluateChannelProfile(distanceWorld.Z, radiusWorld)};
}
ReferenceSubsurfaceExit SampleReferenceSubsurfaceExit(const ReferenceSceneData& scene,
                                                      const ReferenceSubsurfaceEntry& entry,
                                                      const ReferenceSubsurfaceRandom& random) noexcept
{
    ReferenceSubsurfaceExit result;
    if (entry.Triangle >= scene.Triangles.GetSize() || math::IsFinite(entry.PositionWorld) == false ||
        math::IsFinite(entry.NormalWorld) == false || math::IsFinite(entry.DistanceWorld) == false ||
        math::IsFinite(entry.Albedo) == false)
    {
        result.Outcome = ReferenceSubsurfaceOutcome::Invalid;
        return result;
    }
    const uint32 region = scene.Triangles[entry.Triangle].SubsurfaceRegion;
    uint32 channels = 0;
    for (usize channel = 0; channel < CHANNELS; ++channel)
    {
        channels += GetComponent(entry.DistanceWorld, channel) > 0 ? 1 : 0;
    }
    if (region == LUDUS_REFERENCE_SUBSURFACE_NO_REGION || channels == 0)
    {
        result.Outcome = ReferenceSubsurfaceOutcome::Invalid;
        return result;
    }
    const SubsurfaceFrame frame = MakeFrame(entry.NormalWorld);
    const usize axis = random.Axis < NORMAL_AXIS_PROBABILITY                              ? 0
                       : random.Axis < NORMAL_AXIS_PROBABILITY + TANGENT_AXIS_PROBABILITY ? 1
                                                                                          : 2;
    // The disk spans the two frame axes after the probe axis, in cyclic order.
    const math::Vector3 first = frame.Axes[(axis + 1) % AXES];
    const math::Vector3 second = frame.Axes[(axis + 2) % AXES];
    const uint32 selected =
        math::Min(static_cast<uint32>(random.Channel * static_cast<float32>(channels)), channels - 1);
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
    const float32 largestDistanceWorld =
        math::Max(math::Max(entry.DistanceWorld.X, entry.DistanceWorld.Y), entry.DistanceWorld.Z);
    const float32 sphereRadiusWorld = RADIUS_SCALE * largestDistanceWorld;
    const math::Vector3 radialWorld = (first * math::Cos(angle) + second * math::Sin(angle)) * radiusWorld;
    const ReferenceSubsurfaceProbe probe =
        MakeChord(entry.PositionWorld, radialWorld, frame.Axes[axis], sphereRadiusWorld, region);
    uint32 count = 0;
    Status status = CountReferenceSubsurfaceHits(scene, probe, count);
    if (status != Status::Ready)
    {
        result.Outcome = status == Status::CapacityExceeded ? ReferenceSubsurfaceOutcome::CapacityExceeded
                                                            : ReferenceSubsurfaceOutcome::Invalid;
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
        result.Outcome = status == Status::CapacityExceeded ? ReferenceSubsurfaceOutcome::CapacityExceeded
                                                            : ReferenceSubsurfaceOutcome::Invalid;
        return result;
    }
    const ReferenceTriangle& exitTriangle = scene.Triangles[result.Hit.Triangle];
    result.PositionWorld = InterpolateReferencePosition(exitTriangle, result.Hit.U, result.Hit.V);
    const math::Vector3 offsetWorld = result.PositionWorld - entry.PositionWorld;
    float32 density = 0;
    for (usize other = 0; other < AXES; ++other)
    {
        const math::Vector3 axisWorld = frame.Axes[other];
        const float32 cosine = math::Abs(math::Dot(exitTriangle.GeometricNormal, axisWorld));
        if (cosine == 0)
        {
            continue;
        }
        const math::Vector3 otherRadialWorld = offsetWorld - axisWorld * math::Dot(offsetWorld, axisWorld);
        const math::Vector3 profile =
            EvaluateReferenceSubsurfaceProfile(entry.DistanceWorld, math::Length(otherRadialWorld));
        const float32 channelDensity = (profile.X + profile.Y + profile.Z) / static_cast<float32>(channels);
        if (channelDensity <= 0)
        {
            continue;
        }
        uint32 otherCount = count;
        if (other != axis)
        {
            status = CountReferenceSubsurfaceHits(
                scene,
                MakeChord(entry.PositionWorld, otherRadialWorld, axisWorld, sphereRadiusWorld, region),
                otherCount);
            if (status != Status::Ready)
            {
                result.Outcome = status == Status::CapacityExceeded ? ReferenceSubsurfaceOutcome::CapacityExceeded
                                                                    : ReferenceSubsurfaceOutcome::Invalid;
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
        .LengthWorld = largestDistanceWorld * LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE,
        .Region = region,
        .MinimumDistanceWorld = largestDistanceWorld * LUDUS_REFERENCE_SUBSURFACE_SLAB_MIN_SCALE,
    };
    status = MeasureReferenceSubsurfaceThickness(scene, thicknessProbe, thicknessWorld);
    if (status != Status::Ready)
    {
        result.Outcome = status == Status::CapacityExceeded ? ReferenceSubsurfaceOutcome::CapacityExceeded
                                                            : ReferenceSubsurfaceOutcome::Invalid;
        return result;
    }
    const bool isTransmission =
        math::Dot(exitTriangle.GeometricNormal, entry.NormalWorld) < 0 && math::Dot(offsetWorld, entry.NormalWorld) < 0;
    const float32 scaledThickness = thicknessWorld / largestDistanceWorld;
    const math::Vector3 scale{
        ComputeSlabProfileScale(entry.Albedo.X, thicknessWorld, entry.DistanceWorld.X, scaledThickness, isTransmission),
        ComputeSlabProfileScale(entry.Albedo.Y, thicknessWorld, entry.DistanceWorld.Y, scaledThickness, isTransmission),
        ComputeSlabProfileScale(entry.Albedo.Z, thicknessWorld, entry.DistanceWorld.Z, scaledThickness, isTransmission),
    };
    result.Weight = math::Hadamard(math::Hadamard(entry.Albedo, profile), scale) / density;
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
