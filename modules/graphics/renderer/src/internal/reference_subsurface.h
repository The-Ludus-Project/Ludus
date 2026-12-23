#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/raster.h>

#include "reference_data.h"

// Subsurface scattering of positive-distance Skin materials in the RT1 reference tracers: Christensen and Burley's
// normalized diffusion profile between an entry and an exit point of one connected skin region. The CPU oracle
// (reference_subsurface.cpp, with the probe traversal in reference_scene.cpp) and shaders/reference_subsurface.slang
// evaluate the same operations in binary32; renderer-systems.md, "Reference skin subsurface scattering", declares
// the integral, its densities and its limits.
namespace ludus::graphics::renderer::internal
{
/// Whether a reference surface scatters below its surface: a Skin material with a positive scattering distance.
[[nodiscard]] inline bool HasReferenceSubsurface(const ReferenceSurfaceData& surface) noexcept
{
    const foundation::math::Vector3 distance = surface.SubsurfaceDistanceWorld;
    return distance.X > 0 || distance.Y > 0 || distance.Z > 0;
}
/// Transient bytes BuildReferenceSubsurfaceRegions allocates for a scene of `triangles` triangles, of which
/// `subsurfaceTriangles` belong to positive-distance skin instances.
[[nodiscard]] foundation::uint64 GetReferenceSubsurfaceRegionBytes(foundation::uint64 triangles,
                                                                   foundation::uint64 subsurfaceTriangles) noexcept;
/// Assign every positive-area triangle of a positive-distance skin instance the lowest triangle index of its
/// connected region: triangles of one instance that share a bit-identical corner position, transitively. Every other
/// triangle keeps LUDUS_REFERENCE_SUBSURFACE_NO_REGION. Returns OutOfMemory, leaving the regions unchanged, when the
/// scratch cannot be allocated.
[[nodiscard]] rhi::RasterStatus BuildReferenceSubsurfaceRegions(ReferenceSceneData& inoutScene) noexcept;
/// One probe segment of the exit search: OriginWorld + t DirectionWorld for t in [MinimumDistanceWorld, LengthWorld],
/// meeting only the triangles of Region.
struct ReferenceSubsurfaceProbe final
{
    foundation::math::Vector3 OriginWorld{};
    foundation::math::Vector3 DirectionWorld{};
    foundation::float32 LengthWorld = 0;
    foundation::uint32 Region = LUDUS_REFERENCE_SUBSURFACE_NO_REGION;
    foundation::float32 MinimumDistanceWorld = 0;
};
/// A probe's hit: its scene triangle and barycentric (U, V).
struct ReferenceSubsurfaceHit final
{
    foundation::uint32 Triangle = LUDUS_REFERENCE_SUBSURFACE_NO_REGION;
    foundation::float32 U = 0;
    foundation::float32 V = 0;
};
/// Count the probe's hits on its region, every triangle once, in the BVH's near-child-first order. Returns
/// CapacityExceeded when the traversal stack is exhausted, Failed for a nonfinite slab test, otherwise Ready.
[[nodiscard]] rhi::RasterStatus CountReferenceSubsurfaceHits(const ReferenceSceneData& scene,
                                                             const ReferenceSubsurfaceProbe& probe,
                                                             foundation::uint32& outCount) noexcept;
/// Find the probe's hit number `index` (zero-based) in the order CountReferenceSubsurfaceHits visits them. Returns
/// Ready with the hit, NotReady when the probe has no such hit, and the counting function's failures otherwise.
[[nodiscard]] rhi::RasterStatus FindReferenceSubsurfaceHit(const ReferenceSceneData& scene,
                                                           const ReferenceSubsurfaceProbe& probe,
                                                           foundation::uint32 index,
                                                           ReferenceSubsurfaceHit& outHit) noexcept;
/// Measure the first same-region boundary along an inward segment, provided its geometric normal faces along
/// the ray. Zero means no such boundary within the segment. Propagates the counting function's failures.
[[nodiscard]] rhi::RasterStatus MeasureReferenceSubsurfaceThickness(const ReferenceSceneData& scene,
                                                                    const ReferenceSubsurfaceProbe& probe,
                                                                    foundation::float32& outThicknessWorld) noexcept;
/// Christensen and Burley's normalized diffusion profile of each channel at `radiusWorld`, truncated at
/// LUDUS_REFERENCE_SUBSURFACE_RADIUS_SCALE scattering distances and renormalized, per square world metre. Zero for a
/// channel without a positive distance, at a nonpositive radius and beyond the truncation.
[[nodiscard]] foundation::math::Vector3 EvaluateReferenceSubsurfaceProfile(foundation::math::Vector3 distanceWorld,
                                                                           foundation::float32 radiusWorld) noexcept;
/// How a locally plane-parallel slab splits its diffuse light, in units of the base colour: a half-space reflects 1 and
/// transmits 0.
struct ReferenceSubsurfaceSlabFractions final
{
    /// Diffuse light leaving through the entry face, in [0, 1] and nondecreasing with thickness.
    foundation::float32 Reflected = 1;
    /// Diffuse light leaving through the opposite face, without the unscattered beam. It can make the sum exceed one,
    /// because a half-space would have absorbed part of it, but albedo * (Reflected + Transmitted) never exceeds one.
    foundation::float32 Transmitted = 0;
};
/// Evaluate the finite-slab fit of one channel. `albedo` is the base colour, the diffuse albedo of a half-space,
/// clamped to [0, 1]. `scaledThickness` is the positive slab thickness over the largest channel's scattering distance;
/// from LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE on, the slab is a half-space.
[[nodiscard]] ReferenceSubsurfaceSlabFractions
EvaluateReferenceSubsurfaceSlab(foundation::float32 albedo, foundation::float32 scaledThickness) noexcept;
/// The entry point of a subsurface event: its scene triangle, position, oriented geometric normal (the probe frame's
/// normal), the instance's scattering distance and the albedo (the base colour at the entry point).
struct ReferenceSubsurfaceEntry final
{
    foundation::uint32 Triangle = 0;
    foundation::math::Vector3 PositionWorld{};
    foundation::math::Vector3 NormalWorld{};
    foundation::math::Vector3 DistanceWorld{};
    foundation::math::Vector3 Albedo{};
};
/// The event's unit random values, in the order of the LUDUS_REFERENCE_SUBSURFACE_*_SLOT offsets.
struct ReferenceSubsurfaceRandom final
{
    foundation::float32 Axis = 0;
    foundation::float32 Channel = 0;
    foundation::float32 Component = 0;
    foundation::float32 Radius = 0;
    foundation::float32 Angle = 0;
    foundation::float32 Hit = 0;
};
/// How a subsurface event ended.
enum class ReferenceSubsurfaceOutcome : foundation::uint8
{
    /// An exit point with a positive weight.
    Exit,
    /// No exit point, or one whose weight or density vanished: the path ends without a contribution.
    Null,
    /// A probe traversal exhausted its stack.
    CapacityExceeded,
    /// Nonfinite inputs, densities or weights, or an entry outside every region.
    Invalid,
};
/// The exit point of a subsurface event and its continuation weight: albedo times profile over the exit's area
/// density, per channel. The caller divides by LUDUS_REFERENCE_SUBSURFACE_EVENT_PROBABILITY separately.
struct ReferenceSubsurfaceExit final
{
    ReferenceSubsurfaceOutcome Outcome = ReferenceSubsurfaceOutcome::Null;
    ReferenceSubsurfaceHit Hit{};
    foundation::math::Vector3 PositionWorld{};
    foundation::math::Vector3 Weight{};
};
/// Sample an exit point of the entry's region: a probe axis, a channel's truncated radius and an angle choose a chord
/// of the sphere of the largest truncation radius, and one of the region's hits on the chord is chosen uniformly.
/// The weight divides by the exit's area density under all three axes (one-sample balance heuristic), each axis
/// counting the hits on its own chord through the exit point.
[[nodiscard]] ReferenceSubsurfaceExit SampleReferenceSubsurfaceExit(const ReferenceSceneData& scene,
                                                                    const ReferenceSubsurfaceEntry& entry,
                                                                    const ReferenceSubsurfaceRandom& random) noexcept;
/// One exit point evaluated under one entry: the two factors of SampleReferenceSubsurfaceExit's weight.
struct ReferenceSubsurfaceExitEvaluation final
{
    /// Exit when both factors are positive; Null for an exit outside the entry's region or its support; otherwise
    /// the failure, as for SampleReferenceSubsurfaceExit.
    ReferenceSubsurfaceOutcome Outcome = ReferenceSubsurfaceOutcome::Null;
    /// The exit's position on its triangle.
    foundation::math::Vector3 PositionWorld{};
    /// Area density, per square world metre, with which SampleReferenceSubsurfaceExit proposes this exit for the
    /// entry: the sum over the three probe axes. Zero outside the entry's region.
    foundation::float32 DensityArea = 0;
    /// Albedo times finite-slab scale times truncated profile per channel, per square world metre: the transport
    /// from the entry to this exit before the exit lobe. Zero outside the entry's region.
    foundation::math::Vector3 Transport{};
};
/// Evaluate an exit hit of any triangle under `entry` with the probes of SampleReferenceSubsurfaceExit, counting the
/// region's hits on each axis's own chord through the exit point. A hit outside the entry's connected region is Null
/// with zero density and transport. A sampled exit's weight is Transport / DensityArea up to the rounding of the
/// sampled axis's chord, which the sampler counts through its disk point rather than through the exit. Used by the
/// reuse study (renderer-systems.md, "Reused skin exits"), which needs the density of one entry's exit under another.
[[nodiscard]] ReferenceSubsurfaceExitEvaluation
EvaluateReferenceSubsurfaceExit(const ReferenceSceneData& scene,
                                const ReferenceSubsurfaceEntry& entry,
                                const ReferenceSubsurfaceHit& hit) noexcept;
/// The entry's view direction rotated into the exit's frame by the smallest rotation that takes the entry's oriented
/// geometric normal to the exit's, or a half turn about the entry frame's first tangent when the normals are opposed
/// within LUDUS_REFERENCE_SUBSURFACE_OPPOSED_NORMAL_TOLERANCE. Identity for equal normals, so a flat region keeps the
/// metallic/roughness diffuse term, and a thin slab's opposite face transmits along the view.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the view, then the entry's and the exit's normals.
[[nodiscard]] foundation::math::Vector3
TransportReferenceSubsurfaceView(foundation::math::Vector3 entryViewWorld,
                                 foundation::math::Vector3 entryNormalWorld,
                                 foundation::math::Vector3 exitNormalWorld) noexcept;
// NOLINTEND(bugprone-easily-swappable-parameters)
/// Fresnel transmission 1 - F of the metallic/roughness dielectric diffuse term between the entry's view direction
/// (transported to the exit by TransportReferenceSubsurfaceView) and the exit's light direction: Schlick's
/// approximation with reflectance 0.04 at their half vector, so that a vanishing distance approaches the
/// metallic/roughness diffuse lobe.
[[nodiscard]] foundation::float32 ComputeReferenceSubsurfaceTransmission(foundation::math::Vector3 entryViewWorld,
                                                                         foundation::math::Vector3 lightWorld) noexcept;
} // namespace ludus::graphics::renderer::internal
