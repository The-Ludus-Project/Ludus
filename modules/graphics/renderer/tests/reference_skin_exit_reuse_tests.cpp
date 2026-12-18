// Study #2549: which reference skin exits survive reuse. renderer-systems.md, "Reused skin exits", declares the
// integrand, the estimators, the negative controls and the measured results.
//
// Thanks to Mirco Werner, Vincent Schüßler and Carsten Dachsbacher, "ReSTIR Subsurface Scattering for Real-Time Path
// Tracing", Proceedings of the ACM on Computer Graphics and Interactive Techniques 7(3), 2024,
// https://github.com/MircoWerner/ReSTIR-SSS , for reusing subsurface exits between pixels and frames and for showing
// that a shifted exit is only valid when its reconnection, visibility and support are re-established for the receiving
// pixel. This study keeps Ludus's fresh exit proposal and compares it with one spatial or temporal reused exit,
// combined by the multi-sample balance heuristic of Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling
// Techniques for Monte Carlo Rendering", SIGGRAPH 1995, section 3, https://doi.org/10.1145/218380.218498 . It
// reconnects to the same exit point and light sample (an identity shift in area measure, with a unit Jacobian) rather
// than adopting the paper's resampled reservoirs, and it changes no reference transport.
#include "../src/internal/reference_subsurface.h"

#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/time/time.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;
namespace rhi = ludus::graphics::rhi;
namespace parsing = ludus::foundation::parsing;
namespace timing = ludus::foundation::time;
using Status = rhi::RasterStatus;

constexpr usize CHANNELS = 3;
constexpr usize AXES = 3;
constexpr usize TRIANGLE_CORNERS = 3;
constexpr usize QUAD_CORNERS = 4;
/// The slab fixture of the paired reference tests: base colour (0.8, 0.6, 0.4) and distances (40, 20, 10) mm.
constexpr math::Vector3 SLAB_ALBEDO{.8F, .6F, .4F};
constexpr math::Vector3 SLAB_DISTANCE_WORLD{.04F, .02F, .01F};
constexpr float32 SLAB_HALF_EXTENT_WORLD = 3;
constexpr float32 SLAB_IRRADIANCE = 3;
constexpr float32 THIN_SLAB_WORLD = .005F;
constexpr float32 THICK_SLAB_WORLD = .05F;
/// Gap between the two pieces of the disconnected control, as in the region fixture.
constexpr float32 PIECE_GAP_WORLD = .001F;
/// Pixel pitch of the slab's row of entries; every centre clears the gap's edges.
constexpr float32 SLAB_PITCH_WORLD = .0011F;
constexpr usize SLAB_COLUMNS = 32;
/// Camera rays start this far in front of the front face, past an occluder on the camera's side.
constexpr float32 SLAB_CAMERA_START_WORLD = .01F;
/// The edit's occluder lies this far outside the slab, between the light and the half x >= 0.
constexpr float32 OCCLUDER_OFFSET_WORLD = .1F;
/// Human skin's Make Skin distances, (1.50, 0.94, 0.57) mm.
constexpr math::Vector3 BUST_DISTANCE_WORLD{.0015F, .00094F, .00057F};
/// The bust replaces the scan's colour map with the slab's constant albedo.
constexpr math::Vector3 BUST_ALBEDO = SLAB_ALBEDO;
/// Square orthographic grids over the bust's bounding sphere: the study's and the regression's.
constexpr usize BUST_COLUMNS = 48;
constexpr usize BUST_TEST_COLUMNS = 16;
/// The bust edit turns the key light about the vertical axis by this angle, in radians.
constexpr float32 BUST_EDIT_TURN = .5235988F;
constexpr math::Vector3 LUMINANCE_WEIGHTS{.2126F, .7152F, .0722F};
/// Exit offset of a visibility ray, in metres: far below the bust's smallest distance, far above float rounding.
constexpr float32 SHADOW_OFFSET_WORLD = 1e-5F;
constexpr float32 SHADOW_DISTANCE_WORLD = 100;
constexpr usize NO_NEIGHBOUR = ~usize{0};
constexpr uint64 RANDOM_SELECTOR = 2549;

// Independent constants, restated from renderer-systems.md rather than from the implementation's layout header.
/// The profile is truncated at 20 scattering distances.
constexpr float64 INDEPENDENT_RADIUS_SCALE = 20;
/// Probe axis probabilities: the normal, then each tangent.
constexpr StaticArray<float64, AXES> INDEPENDENT_AXIS_PROBABILITIES{.5, .25, .25};
/// The probe frame's first tangent starts from the world Z axis unless the normal is within this cosine of it.
constexpr float32 INDEPENDENT_POLE_COSINE = .999F;

float32 GetComponent(math::Vector3 value, usize channel)
{
    return channel == 0 ? value.X : (channel == 1 ? value.Y : value.Z);
}
float64 GetLuminance(math::Vector3 value)
{
    return static_cast<float64>(math::Dot(value, LUMINANCE_WEIGHTS));
}

enum class StudySurface : uint8
{
    Skin,
    Occluder,
    Count,
};
/// A hand-built CPU reference scene. Instances point into Surfaces, so a scene is built in place and never moved.
struct StudyScene final
{
    internal::ReferenceSceneData Data;
    StaticArray<internal::ReferenceSurfaceData, static_cast<usize>(StudySurface::Count)> Surfaces{};
    StudyScene() = default;
    StudyScene(const StudyScene&) = delete;
    StudyScene& operator=(const StudyScene&) = delete;
    StudyScene(StudyScene&&) = delete;
    StudyScene& operator=(StudyScene&&) = delete;
    ~StudyScene() = default;
};
void BeginInstance(StudyScene& inoutScene, StudySurface surface)
{
    internal::ReferenceInstance instance;
    instance.Surface = &inoutScene.Surfaces[static_cast<usize>(surface)];
    instance.FirstTriangle = inoutScene.Data.Triangles.GetSize();
    REQUIRE(inoutScene.Data.Instances.TryAdd(instance) == true);
}
/// Add a triangle with per-corner shading normals to the last instance.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): positions, then their normals.
void AddTriangle(StudyScene& inoutScene,
                 const StaticArray<math::Vector3, TRIANGLE_CORNERS>& positionsWorld,
                 const StaticArray<math::Vector3, TRIANGLE_CORNERS>& normalsWorld)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const usize instanceIndex = inoutScene.Data.Instances.GetSize() - 1;
    internal::ReferenceInstance& instance = inoutScene.Data.Instances[instanceIndex];
    internal::ReferenceTriangle triangle;
    for (usize corner = 0; corner < TRIANGLE_CORNERS; ++corner)
    {
        triangle.Positions[corner] = positionsWorld[corner];
        triangle.Normals[corner] = normalsWorld[corner];
    }
    const math::Vector3 cross =
        math::Cross(positionsWorld[1] - positionsWorld[0], positionsWorld[2] - positionsWorld[0]);
    const float32 length = math::Length(cross);
    triangle.Area = length / 2;
    triangle.GeometricNormal = length > 0 ? cross / length : math::Vector3{0, 0, 1};
    triangle.Instance = static_cast<uint32>(instanceIndex);
    triangle.Primitive = static_cast<uint32>(instance.TriangleCount);
    REQUIRE(inoutScene.Data.Triangles.TryAdd(triangle) == true);
    ++instance.TriangleCount;
}
void AddQuad(StudyScene& inoutScene, const StaticArray<math::Vector3, QUAD_CORNERS>& cornersWorld, math::Vector3 normal)
{
    AddTriangle(inoutScene, {cornersWorld[0], cornersWorld[1], cornersWorld[2]}, {normal, normal, normal});
    AddTriangle(inoutScene, {cornersWorld[0], cornersWorld[2], cornersWorld[3]}, {normal, normal, normal});
}
/// A closed box of six outward-facing quads.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the low, then the high corner.
void AddBox(StudyScene& inoutScene, math::Vector3 minimum, math::Vector3 maximum)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const math::Vector3 low = minimum;
    const math::Vector3 high = maximum;
    AddQuad(inoutScene,
            {{{low.X, low.Y, low.Z}, {high.X, low.Y, low.Z}, {high.X, high.Y, low.Z}, {low.X, high.Y, low.Z}}},
            {0, 0, -1});
    AddQuad(inoutScene,
            {{{low.X, low.Y, high.Z}, {high.X, low.Y, high.Z}, {high.X, high.Y, high.Z}, {low.X, high.Y, high.Z}}},
            {0, 0, 1});
    AddQuad(inoutScene,
            {{{low.X, low.Y, low.Z}, {low.X, high.Y, low.Z}, {low.X, high.Y, high.Z}, {low.X, low.Y, high.Z}}},
            {-1, 0, 0});
    AddQuad(inoutScene,
            {{{high.X, low.Y, low.Z}, {high.X, high.Y, low.Z}, {high.X, high.Y, high.Z}, {high.X, low.Y, high.Z}}},
            {1, 0, 0});
    AddQuad(inoutScene,
            {{{low.X, low.Y, low.Z}, {high.X, low.Y, low.Z}, {high.X, low.Y, high.Z}, {low.X, low.Y, high.Z}}},
            {0, -1, 0});
    AddQuad(inoutScene,
            {{{low.X, high.Y, low.Z}, {high.X, high.Y, low.Z}, {high.X, high.Y, high.Z}, {low.X, high.Y, high.Z}}},
            {0, 1, 0});
}
void FinishScene(StudyScene& inoutScene)
{
    inoutScene.Data.InstanceCount = inoutScene.Data.Instances.GetSize();
    REQUIRE(internal::BuildReferenceBvh(inoutScene.Data) == Status::Ready);
    REQUIRE(internal::BuildReferenceSubsurfaceRegions(inoutScene.Data) == Status::Ready);
}

/// A directional light: its travel direction and its irradiance on a surface facing it.
struct StudyLight final
{
    math::Vector3 TravelWorld{};
    math::Vector3 Irradiance{};
};
struct SlabLayout final
{
    float32 ThicknessWorld = THIN_SLAB_WORLD;
    bool HasDisconnectedPiece = false;
    bool HasOccluder = false;
    bool IsBacklit = false;
};
/// The slab fixture: a closed 6 m box with its camera-facing front at z = 0, or two such boxes split by a 1 mm gap at
/// x = 0 in one instance. The occluder, a black quad over x >= 0, shadows that half from the light.
void BuildSlabScene(const SlabLayout& layout, StudyScene& outScene)
{
    outScene.Surfaces[static_cast<usize>(StudySurface::Skin)].SubsurfaceDistanceWorld = SLAB_DISTANCE_WORLD;
    BeginInstance(outScene, StudySurface::Skin);
    const float32 half = SLAB_HALF_EXTENT_WORLD;
    const float32 thickness = layout.ThicknessWorld;
    if (layout.HasDisconnectedPiece == true)
    {
        AddBox(outScene, {-half, -half, 0}, {-PIECE_GAP_WORLD / 2, half, thickness});
        AddBox(outScene, {PIECE_GAP_WORLD / 2, -half, 0}, {half, half, thickness});
    }
    else
    {
        AddBox(outScene, {-half, -half, 0}, {half, half, thickness});
    }
    if (layout.HasOccluder == true)
    {
        BeginInstance(outScene, StudySurface::Occluder);
        const float32 z = layout.IsBacklit == true ? thickness + OCCLUDER_OFFSET_WORLD : -OCCLUDER_OFFSET_WORLD;
        const math::Vector3 normal = layout.IsBacklit == true ? math::Vector3{0, 0, 1} : math::Vector3{0, 0, -1};
        AddQuad(outScene, {{{0, -half, z}, {half, -half, z}, {half, half, z}, {0, half, z}}}, normal);
    }
    FinishScene(outScene);
}
StudyLight MakeSlabLight(bool isBacklit)
{
    return
    {
        .TravelWorld = isBacklit == true ? math::Vector3{0, 0, -1} : math::Vector3{0, 0, 1},
        .Irradiance = {SLAB_IRRADIANCE, SLAB_IRRADIANCE, SLAB_IRRADIANCE},
    };
}

/// One camera pixel's skin entry and its spatial neighbour.
struct StudyEntry final
{
    internal::ReferenceSubsurfaceEntry Entry{};
    /// Unit direction from the entry towards the camera.
    math::Vector3 ViewWorld{};
    usize Neighbour = NO_NEIGHBOUR;
};
/// The scene triangle of a closest hit.
usize GetHitTriangle(const StudyScene& scene, const rhi::RayResult& hit)
{
    REQUIRE(hit.Instance < scene.Data.Instances.GetSize());
    return scene.Data.Instances[hit.Instance].FirstTriangle + hit.Primitive;
}
/// Trace a camera ray; true with the entry for a front-facing hit on positive-distance skin.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the ray's origin and direction, then the entry albedo.
bool TryTraceEntry(const StudyScene& scene,
                   math::Vector3 originWorld,
                   math::Vector3 directionWorld,
                   math::Vector3 albedo,
                   StudyEntry& outEntry)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    rhi::RayResult hit;
    REQUIRE(internal::TraceReferenceOracle(scene.Data,
                                           internal::ReferenceRay(originWorld, directionWorld, SHADOW_DISTANCE_WORLD),
                                           hit) == Status::Ready);
    if (hit.Hit == 0)
    {
        return false;
    }
    const usize triangleIndex = GetHitTriangle(scene, hit);
    const internal::ReferenceTriangle& triangle = scene.Data.Triangles[triangleIndex];
    const internal::ReferenceSurfaceData& surface = *scene.Data.Instances[triangle.Instance].Surface;
    const math::Vector3 normal = internal::OrientReferenceGeometricNormal(triangle, hit.U, hit.V);
    if (internal::HasReferenceSubsurface(surface) == false || math::Dot(normal, directionWorld) >= 0)
    {
        return false;
    }
    outEntry.Entry =
    {
        .Triangle = static_cast<uint32>(triangleIndex),
        .PositionWorld = internal::InterpolateReferencePosition(triangle, hit.U, hit.V),
        .NormalWorld = normal,
        .DistanceWorld = surface.SubsurfaceDistanceWorld,
        .Albedo = albedo,
    };
    outEntry.ViewWorld = -directionWorld;
    return true;
}
/// The slab's row of entries along x through y = 0. Pixels reuse each other in pairs (1, 2), (3, 4), ..., so the two
/// pixels beside x = 0 borrow across the disconnected control's gap; the first and last pixels borrow inwards.
Array<StudyEntry> MakeSlabEntries(const StudyScene& scene)
{
    Array<StudyEntry> entries;
    for (usize column = 0; column < SLAB_COLUMNS; ++column)
    {
        const float32 x =
            (static_cast<float32>(column) + .5F - static_cast<float32>(SLAB_COLUMNS) / 2) * SLAB_PITCH_WORLD;
        StudyEntry entry;
        REQUIRE(TryTraceEntry(scene, {x, 0, -SLAB_CAMERA_START_WORLD}, {0, 0, 1}, SLAB_ALBEDO, entry) == true);
        REQUIRE(entries.TryAdd(entry) == true);
    }
    for (usize index = 0; index < entries.GetSize(); ++index)
    {
        const usize partner = ((index + 1) ^ 1U) - 1;
        entries[index].Neighbour = index == 0 ? 1 : (partner < entries.GetSize() ? partner : index - 1);
    }
    return entries;
}

// ---- Independent density ----------------------------------------------------------------------------------------

/// The truncated, renormalized normalized diffusion profile of one channel, per square metre, in binary64.
float64 EvaluateIndependentProfile(float64 distanceWorld, float64 radiusWorld)
{
    if (distanceWorld <= 0 || radiusWorld <= 0 || radiusWorld >= INDEPENDENT_RADIUS_SCALE * distanceWorld)
    {
        return 0;
    }
    constexpr float64 NEAR_SHARE = .25;
    constexpr float64 FAR_SCALE = 3;
    constexpr float64 DENOMINATOR_SCALE = 8;
    const float64 captured = NEAR_SHARE * (1 - math::Exp(-INDEPENDENT_RADIUS_SCALE)) +
                             (1 - NEAR_SHARE) * (1 - math::Exp(-INDEPENDENT_RADIUS_SCALE / FAR_SCALE));
    return (math::Exp(-radiusWorld / distanceWorld) + math::Exp(-radiusWorld / (FAR_SCALE * distanceWorld))) /
           (DENOMINATOR_SCALE * math::kPi * distanceWorld * radiusWorld * captured);
}
/// The probe frame: the entry normal, then the reference BSDF basis's two tangents.
StaticArray<math::Vector3, AXES> MakeIndependentFrame(math::Vector3 normalWorld)
{
    const math::Vector3 pole =
        math::Abs(normalWorld.Z) < INDEPENDENT_POLE_COSINE ? math::Vector3{0, 0, 1} : math::Vector3{0, 1, 0};
    const math::Vector3 tangent = internal::ReferenceNormalize(math::Cross(pole, normalWorld));
    return {normalWorld, tangent, math::Cross(normalWorld, tangent)};
}
/// The area density, per square metre, with which the fresh sampler proposes an exit at positionWorld with geometric
/// normal exitNormalWorld, written from renderer-systems.md's declaration: over the three probe axes, the axis
/// probability times |n_i . axis| times the mean of the positive channels' truncated profiles at the exit's radial
/// distance about that axis, divided by the region's hits on that axis's chord through the exit. Zero when the exit
/// lies outside the entry's region.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the exit's position, then its normal.
float64 EvaluateIndependentDensity(const StudyScene& scene,
                                   const internal::ReferenceSubsurfaceEntry& entry,
                                   math::Vector3 positionWorld,
                                   math::Vector3 exitNormalWorld,
                                   uint32 exitRegion)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const uint32 region = scene.Data.Triangles[entry.Triangle].SubsurfaceRegion;
    if (exitRegion != region)
    {
        return 0;
    }
    float64 largestDistance = 0;
    usize channels = 0;
    for (usize channel = 0; channel < CHANNELS; ++channel)
    {
        const float64 distance = static_cast<float64>(GetComponent(entry.DistanceWorld, channel));
        largestDistance = math::Max(largestDistance, distance);
        channels += distance > 0 ? 1 : 0;
    }
    const float64 sphereRadius = INDEPENDENT_RADIUS_SCALE * largestDistance;
    const StaticArray<math::Vector3, AXES> frame = MakeIndependentFrame(entry.NormalWorld);
    const math::Vector3 offsetWorld = positionWorld - entry.PositionWorld;
    float64 density = 0;
    for (usize axis = 0; axis < AXES; ++axis)
    {
        const math::Vector3 axisWorld = frame[axis];
        const float64 cosine = math::Abs(static_cast<float64>(math::Dot(exitNormalWorld, axisWorld)));
        const math::Vector3 radialWorld = offsetWorld - axisWorld * math::Dot(offsetWorld, axisWorld);
        const float64 radius = static_cast<float64>(math::Length(radialWorld));
        float64 profile = 0;
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            profile +=
                EvaluateIndependentProfile(static_cast<float64>(GetComponent(entry.DistanceWorld, channel)), radius);
        }
        profile /= static_cast<float64>(channels);
        if (cosine <= 0 || profile <= 0)
        {
            continue;
        }
        const float64 halfLength = math::Sqrt(math::Max(0.0, sphereRadius * sphereRadius - radius * radius));
        const internal::ReferenceSubsurfaceProbe chord
        {
            .OriginWorld = entry.PositionWorld + radialWorld + axisWorld * static_cast<float32>(halfLength),
            .DirectionWorld = -axisWorld,
            .LengthWorld = static_cast<float32>(2 * halfLength),
            .Region = region,
        };
        uint32 count = 0;
        REQUIRE(internal::CountReferenceSubsurfaceHits(scene.Data, chord, count) == Status::Ready);
        if (count != 0)
        {
            density += INDEPENDENT_AXIS_PROBABILITIES[axis] * cosine * profile / static_cast<float64>(count);
        }
    }
    return density;
}

// ---- Exits, light and the integrand -----------------------------------------------------------------------------

/// One exit with the light it receives: the candidate that a reusing pixel borrows.
struct ExitCandidate final
{
    bool IsExit = false;
    internal::ReferenceSubsurfaceHit Hit{};
    math::Vector3 PositionWorld{};
    math::Vector3 NormalWorld{};
    uint32 Region = LUDUS_REFERENCE_SUBSURFACE_NO_REGION;
    /// Area density under the entry that sampled the exit.
    float32 DensityArea = 0;
    /// Irradiance times cosine times binary visibility at the exit, cached with the candidate.
    math::Vector3 Light{};
    bool IsVisible = false;
};
/// Query counts of one estimator, per pixel estimate.
struct QueryCounts final
{
    uint64 Samples = 0;
    uint64 Evaluations = 0;
    uint64 Shadows = 0;
};
/// The light a directional source delivers to an exit: irradiance times cosine, times one visibility ray.
math::Vector3 LightExit(const StudyScene& scene,
                        const StudyLight& light,
                        math::Vector3 positionWorld,
                        math::Vector3 normalWorld,
                        bool& outIsVisible)
{
    outIsVisible = false;
    const math::Vector3 toLightWorld = -light.TravelWorld;
    const float32 cosine = math::Dot(normalWorld, toLightWorld);
    if (cosine <= 0)
    {
        return {};
    }
    rhi::RayInput ray =
        internal::ReferenceRay(positionWorld + normalWorld * SHADOW_OFFSET_WORLD, toLightWorld, SHADOW_DISTANCE_WORLD);
    ray.VisibilityOnly = 1;
    rhi::RayResult hit;
    REQUIRE(internal::TraceReferenceOracle(scene.Data, ray, hit) == Status::Ready);
    outIsVisible = hit.Hit == 0;
    return outIsVisible == true ? light.Irradiance * cosine : math::Vector3{};
}
void RelightCandidate(const StudyScene& scene, const StudyLight& light, ExitCandidate& inoutCandidate)
{
    if (inoutCandidate.IsExit == true)
    {
        inoutCandidate.Light =
            LightExit(scene, light, inoutCandidate.PositionWorld, inoutCandidate.NormalWorld, inoutCandidate.IsVisible);
    }
}
/// Draw one fresh exit for the entry with the production sampler and light it.
ExitCandidate SampleCandidate(const StudyScene& scene,
                              const StudyLight& light,
                              const StudyEntry& entry,
                              math::RandomStream& inoutRandom)
{
    internal::ReferenceSubsurfaceRandom draws;
    draws.Axis = inoutRandom.NextFloat01();
    draws.Channel = inoutRandom.NextFloat01();
    draws.Component = inoutRandom.NextFloat01();
    draws.Radius = inoutRandom.NextFloat01();
    draws.Angle = inoutRandom.NextFloat01();
    draws.Hit = inoutRandom.NextFloat01();
    const internal::ReferenceSubsurfaceExit sampled =
        internal::SampleReferenceSubsurfaceExit(scene.Data, entry.Entry, draws);
    REQUIRE(sampled.Outcome != internal::ReferenceSubsurfaceOutcome::Invalid);
    REQUIRE(sampled.Outcome != internal::ReferenceSubsurfaceOutcome::CapacityExceeded);
    ExitCandidate candidate;
    if (sampled.Outcome != internal::ReferenceSubsurfaceOutcome::Exit)
    {
        return candidate;
    }
    const internal::ReferenceTriangle& triangle = scene.Data.Triangles[sampled.Hit.Triangle];
    candidate.IsExit = true;
    candidate.Hit = sampled.Hit;
    candidate.PositionWorld = sampled.PositionWorld;
    candidate.NormalWorld = internal::OrientReferenceGeometricNormal(triangle, sampled.Hit.U, sampled.Hit.V);
    candidate.Region = triangle.SubsurfaceRegion;
    candidate.DensityArea = internal::EvaluateReferenceSubsurfaceExit(scene.Data, entry.Entry, sampled.Hit).DensityArea;
    RelightCandidate(scene, light, candidate);
    return candidate;
}
/// The integrand at one exit for one entry, f(x_o, x_i) of the declared integral at depth one under a directional
/// light, and the fresh sampler's area density of that exit for the entry.
struct ExitIntegrand final
{
    math::Vector3 Value{};
    float64 DensityArea = 0;
};
ExitIntegrand EvaluateIntegrand(const StudyScene& scene,
                                const StudyLight& light,
                                const StudyEntry& entry,
                                const ExitCandidate& candidate)
{
    ExitIntegrand result;
    if (candidate.IsExit == false)
    {
        return result;
    }
    const internal::ReferenceSubsurfaceExitEvaluation evaluation =
        internal::EvaluateReferenceSubsurfaceExit(scene.Data, entry.Entry, candidate.Hit);
    REQUIRE(evaluation.Outcome != internal::ReferenceSubsurfaceOutcome::Invalid);
    REQUIRE(evaluation.Outcome != internal::ReferenceSubsurfaceOutcome::CapacityExceeded);
    result.DensityArea = static_cast<float64>(evaluation.DensityArea);
    if (evaluation.Outcome != internal::ReferenceSubsurfaceOutcome::Exit)
    {
        return result;
    }
    const math::Vector3 transportedView =
        internal::TransportReferenceSubsurfaceView(entry.ViewWorld, entry.Entry.NormalWorld, candidate.NormalWorld);
    const float32 transmission = internal::ComputeReferenceSubsurfaceTransmission(transportedView, -light.TravelWorld);
    result.Value = math::Hadamard(evaluation.Transport, candidate.Light) * (transmission / math::kPiF);
    return result;
}
/// The integrand without the region test, for the membership control: the half-space profile at the Euclidean
/// distance, as if the two pieces were connected.
math::Vector3 EvaluateLeakingIntegrand(const StudyLight& light, const StudyEntry& entry, const ExitCandidate& candidate)
{
    if (candidate.IsExit == false)
    {
        return {};
    }
    const math::Vector3 profile =
        internal::EvaluateReferenceSubsurfaceProfile(entry.Entry.DistanceWorld,
                                                     math::Length(candidate.PositionWorld - entry.Entry.PositionWorld));
    const math::Vector3 transportedView =
        internal::TransportReferenceSubsurfaceView(entry.ViewWorld, entry.Entry.NormalWorld, candidate.NormalWorld);
    const float32 transmission = internal::ComputeReferenceSubsurfaceTransmission(transportedView, -light.TravelWorld);
    return math::Hadamard(math::Hadamard(entry.Entry.Albedo, profile), candidate.Light) * (transmission / math::kPiF);
}
math::Vector3 DivideIntegrand(math::Vector3 value, float64 density)
{
    return density > 0 ? value * static_cast<float32>(1 / density) : math::Vector3{};
}

// ---- Estimators and statistics ----------------------------------------------------------------------------------

enum class Estimator : uint8
{
    /// One fresh exit.
    Fresh,
    /// Two independent fresh exits: the matched-candidate baseline.
    FreshPair,
    /// One fresh exit and the right neighbour's fresh exit, balance heuristic over both proposals.
    Spatial,
    /// One fresh exit and the pixel's previous-frame exit with its cached light.
    Temporal,
    /// Negative control: the neighbour's exit divided by the neighbour's own density.
    UnweightedSpatial,
    /// Negative control: the neighbour's exit evaluated without the region test.
    LeakingSpatial,
    /// After the edit: the previous-frame exit with its pre-edit light.
    StaleHistory,
    /// After the edit: history discarded, one fresh exit.
    ResetHistory,
    /// After the edit: the previous-frame exit relit with one new visibility ray.
    RevalidatedHistory,
    Count,
};
constexpr usize ESTIMATORS = static_cast<usize>(Estimator::Count);
constexpr StaticArray<std::string_view, ESTIMATORS> ESTIMATOR_NAMES{
    "fresh",
    "fresh_pair",
    "spatial",
    "temporal",
    "unweighted_spatial",
    "leaking_spatial",
    "stale_history",
    "reset_history",
    "revalidated_history",
};
/// Estimators measured against the edited scene's reference.
bool IsAfterEdit(Estimator estimator)
{
    return estimator == Estimator::StaleHistory || estimator == Estimator::ResetHistory ||
           estimator == Estimator::RevalidatedHistory;
}
/// Running sums of one pixel's luminance estimates.
struct PixelSums final
{
    float64 Sum = 0;
    float64 SumSquares = 0;
    uint64 Count = 0;
    void Add(float64 value)
    {
        Sum += value;
        SumSquares += value * value;
        ++Count;
    }
    [[nodiscard]] float64 GetMean() const
    {
        return Count == 0 ? 0 : Sum / static_cast<float64>(Count);
    }
    /// Sample variance of one estimate.
    [[nodiscard]] float64 GetVariance() const
    {
        if (Count < 2)
        {
            return 0;
        }
        const float64 mean = GetMean();
        return math::Max(0.0,
                         (SumSquares - static_cast<float64>(Count) * mean * mean) / static_cast<float64>(Count - 1));
    }
};
struct EstimatorRecord final
{
    Array<PixelSums> Pixels;
    /// Each trial's image-mean luminance: reuse correlates pixels, which per-pixel variance misses.
    PixelSums Image{};
    /// Luminance of the current trial's estimates.
    float64 TrialSum = 0;
    math::Vector3 ImageSum{};
    float64 Seconds = 0;
    /// Each timed trial's seconds per estimate; their median resists preemption on a loaded host.
    Array<float64> TrialSeconds;
    QueryCounts Queries{};
    uint64 Estimates = 0;
};
/// What reuse rejected or found stale.
struct ReuseDiagnostics final
{
    uint64 SpatialCandidates = 0;
    /// Neighbour exits outside the receiving entry's region (zero integrand and zero density).
    uint64 RegionRejections = 0;
    /// Neighbour exits inside the region beyond the receiving entry's truncated support.
    uint64 SupportRejections = 0;
    /// Reused visibility that a new ray from the same exit contradicts, in the unedited scene.
    uint64 SpatialVisibilityMismatches = 0;
    uint64 HistoryCandidates = 0;
    /// History whose cached visibility the edit made wrong.
    uint64 StaleVisibility = 0;
    /// History whose cached light (visibility or cosine) the edit changed.
    uint64 StaleLight = 0;
};
struct ConfigurationResult final
{
    StaticArray<EstimatorRecord, ESTIMATORS> Records{};
    Array<PixelSums> Reference;
    Array<PixelSums> EditedReference;
    ReuseDiagnostics Diagnostics{};
    usize Entries = 0;
    usize EntriesWithoutNeighbour = 0;
    usize Regions = 0;
};
struct StudySettings final
{
    uint32 Trials = 0;
    /// Reference estimates per pixel per trial.
    uint32 ReferenceFactor = 0;
    uint64 FirstSeed = 0;
};
/// The score of a nonzero bias against a reference and an estimate that both have zero variance.
constexpr float64 UNBOUNDED_SCORE = 1e30;
/// Summary of one estimator against its reference.
struct EstimatorSummary final
{
    float64 MeanLuminance = 0;
    /// Pixel-mean signed bias against the reference, and its standard error.
    float64 Bias = 0;
    float64 BiasError = 0;
    /// Largest per-pixel |bias| in combined standard errors.
    float64 LargestPixelScore = 0;
    /// Pixel-mean variance of one estimate.
    float64 Variance = 0;
    /// Variance of one trial's image-mean luminance.
    float64 ImageVariance = 0;
    /// Median over trials of the seconds per estimate, and their mean.
    float64 SecondsPerEstimate = 0;
    float64 MeanSecondsPerEstimate = 0;
};
float64 GetMedian(const Array<float64>& values)
{
    Array<float64> sorted;
    REQUIRE(sorted.TryEnsureCapacity(values.GetSize()) == true);
    for (const float64 value : values)
    {
        REQUIRE(sorted.TryAdd(value) == true);
    }
    Sort(sorted.GetData(), sorted.GetSize(), [](float64 left, float64 right) { return left < right; });
    const usize count = sorted.GetSize();
    if (count == 0)
    {
        return 0;
    }
    return count % 2 == 1 ? sorted[count / 2] : (sorted[count / 2 - 1] + sorted[count / 2]) / 2;
}
EstimatorSummary Summarize(const EstimatorRecord& record, const Array<PixelSums>& reference)
{
    EstimatorSummary summary;
    const usize pixels = record.Pixels.GetSize();
    if (pixels == 0)
    {
        return summary;
    }
    float64 biasVariance = 0;
    for (usize pixel = 0; pixel < pixels; ++pixel)
    {
        const PixelSums& sums = record.Pixels[pixel];
        const PixelSums& expected = reference[pixel];
        const float64 bias = sums.GetMean() - expected.GetMean();
        const float64 variance = sums.GetVariance() / static_cast<float64>(math::Max(sums.Count, uint64{1})) +
                                 expected.GetVariance() / static_cast<float64>(math::Max(expected.Count, uint64{1}));
        summary.MeanLuminance += sums.GetMean();
        summary.Bias += bias;
        summary.Variance += sums.GetVariance();
        biasVariance += variance;
        if (variance > 0)
        {
            summary.LargestPixelScore = math::Max(summary.LargestPixelScore, math::Abs(bias) / math::Sqrt(variance));
        }
        else if (bias != 0)
        {
            summary.LargestPixelScore = UNBOUNDED_SCORE;
        }
    }
    const float64 count = static_cast<float64>(pixels);
    summary.MeanLuminance /= count;
    summary.Bias /= count;
    summary.Variance /= count;
    summary.BiasError = math::Sqrt(biasVariance) / count;
    summary.ImageVariance = record.Image.GetVariance();
    summary.MeanSecondsPerEstimate =
        record.Estimates == 0 ? 0 : record.Seconds / static_cast<float64>(record.Estimates);
    summary.SecondsPerEstimate = GetMedian(record.TrialSeconds);
    return summary;
}
void AddTrialCost(EstimatorRecord& inoutRecord, float64 seconds, usize estimates)
{
    inoutRecord.Seconds += seconds;
    REQUIRE(inoutRecord.TrialSeconds.TryAdd(seconds / static_cast<float64>(estimates)) == true);
}
float64 GetElapsedSeconds(timing::Timestamp start)
{
    timing::Duration elapsed;
    REQUIRE(timing::TryElapsed(start, timing::Now(), elapsed) == timing::TimeStatus::Ok);
    return timing::ToSeconds(elapsed);
}
void AddEstimate(EstimatorRecord& inoutRecord, usize pixel, math::Vector3 value)
{
    inoutRecord.Pixels[pixel].Add(GetLuminance(value));
    inoutRecord.TrialSum += GetLuminance(value);
    inoutRecord.ImageSum = inoutRecord.ImageSum + value;
    ++inoutRecord.Estimates;
}
void PrepareRecords(usize pixels, ConfigurationResult& outResult)
{
    for (EstimatorRecord& record : outResult.Records)
    {
        REQUIRE(record.Pixels.TryResize(pixels) == true);
    }
    REQUIRE(outResult.Reference.TryResize(pixels) == true);
    REQUIRE(outResult.EditedReference.TryResize(pixels) == true);
    outResult.Entries = pixels;
}
/// Sample one fresh exit per entry: the pass every reusing estimator shares.
void SampleAll(const StudyScene& scene,
               const StudyLight& light,
               const Array<StudyEntry>& entries,
               math::RandomStream& inoutRandom,
               Array<ExitCandidate>& outCandidates)
{
    REQUIRE(outCandidates.TryResize(entries.GetSize()) == true);
    for (usize pixel = 0; pixel < entries.GetSize(); ++pixel)
    {
        outCandidates[pixel] = SampleCandidate(scene, light, entries[pixel], inoutRandom);
    }
}
math::Vector3
EstimateFresh(const StudyScene& scene, const StudyLight& light, const StudyEntry& entry, const ExitCandidate& candidate)
{
    const ExitIntegrand integrand = EvaluateIntegrand(scene, light, entry, candidate);
    return DivideIntegrand(integrand.Value, integrand.DensityArea);
}
/// One fresh exit (own) and one borrowed exit (other), each from its own proposal, balance heuristic over both:
/// f(a) / (p_own(a) + p_other(a)) + f(b) / (p_own(b) + p_other(b)). Unbiased wherever p_own covers f.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the receiving entry, then the lending one; its own exit, then the
// borrowed one.
math::Vector3 EstimateSpatial(const StudyScene& scene,
                              const StudyLight& light,
                              const StudyEntry& entry,
                              const StudyEntry& other,
                              const ExitCandidate& own,
                              const ExitCandidate& borrowed)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const ExitIntegrand ownIntegrand = EvaluateIntegrand(scene, light, entry, own);
    const ExitIntegrand borrowedIntegrand = EvaluateIntegrand(scene, light, entry, borrowed);
    const float64 ownUnderOther =
        own.IsExit == true
            ? static_cast<float64>(
                  internal::EvaluateReferenceSubsurfaceExit(scene.Data, other.Entry, own.Hit).DensityArea)
            : 0;
    return DivideIntegrand(ownIntegrand.Value, ownIntegrand.DensityArea + ownUnderOther) +
           DivideIntegrand(borrowedIntegrand.Value,
                           borrowedIntegrand.DensityArea + static_cast<float64>(borrowed.DensityArea));
}
/// The pixel's fresh exit and its history from the same entry: both share the density, so the balance heuristic is
/// their average.
math::Vector3 EstimateTemporal(const StudyScene& scene,
                               const StudyLight& light,
                               const StudyEntry& entry,
                               const ExitCandidate& own,
                               const ExitCandidate& history)
{
    return (EstimateFresh(scene, light, entry, own) + EstimateFresh(scene, light, entry, history)) * .5F;
}

/// Run one configuration: an unedited scene, its edit and the camera entries. `editedLight` applies to `edited`.
ConfigurationResult RunConfiguration(const StudyScene& scene,
                                     const StudyLight& light,
                                     const StudyScene& edited,
                                     const StudyLight& editedLight,
                                     const Array<StudyEntry>& entries,
                                     const StudySettings& settings)
{
    ConfigurationResult result;
    const usize pixels = entries.GetSize();
    PrepareRecords(pixels, result);
    Array<uint32> regions;
    for (const StudyEntry& entry : entries)
    {
        const uint32 region = scene.Data.Triangles[entry.Entry.Triangle].SubsurfaceRegion;
        bool isNew = true;
        for (const uint32 seen : regions)
        {
            isNew = isNew == true && seen != region;
        }
        if (isNew == true)
        {
            REQUIRE(regions.TryAdd(region) == true);
        }
        result.EntriesWithoutNeighbour += entry.Neighbour == NO_NEIGHBOUR ? 1 : 0;
    }
    result.Regions = regions.GetSize();
    auto record = [&result](Estimator estimator) -> EstimatorRecord& {
        return result.Records[static_cast<usize>(estimator)];
    };
    Array<ExitCandidate> history;
    Array<ExitCandidate> own;
    Array<ExitCandidate> second;
    Array<ExitCandidate> editedOwn;
    for (uint32 trial = 0; trial < settings.Trials; ++trial)
    {
        math::RandomStream random;
        REQUIRE(random.TryReseed(settings.FirstSeed + trial, RANDOM_SELECTOR) == true);
        // Frame zero leaves each pixel one exit in history.
        SampleAll(scene, light, entries, random, history);
        // Frame one: the shared fresh pass, timed once and charged to every estimator that uses it.
        timing::Timestamp start = timing::Now();
        SampleAll(scene, light, entries, random, own);
        const float64 samplingSeconds = GetElapsedSeconds(start);
        start = timing::Now();
        SampleAll(scene, light, entries, random, second);
        const float64 secondSeconds = GetElapsedSeconds(start);

        start = timing::Now();
        for (usize pixel = 0; pixel < pixels; ++pixel)
        {
            AddEstimate(record(Estimator::Fresh), pixel, EstimateFresh(scene, light, entries[pixel], own[pixel]));
        }
        const float64 freshSeconds = GetElapsedSeconds(start);
        AddTrialCost(record(Estimator::Fresh), samplingSeconds + freshSeconds, pixels);

        start = timing::Now();
        for (usize pixel = 0; pixel < pixels; ++pixel)
        {
            AddEstimate(record(Estimator::FreshPair),
                        pixel,
                        (EstimateFresh(scene, light, entries[pixel], own[pixel]) +
                         EstimateFresh(scene, light, entries[pixel], second[pixel])) *
                            .5F);
        }
        AddTrialCost(record(Estimator::FreshPair), samplingSeconds + secondSeconds + GetElapsedSeconds(start), pixels);

        start = timing::Now();
        for (usize pixel = 0; pixel < pixels; ++pixel)
        {
            const StudyEntry& entry = entries[pixel];
            const math::Vector3 estimate =
                entry.Neighbour == NO_NEIGHBOUR
                    ? EstimateFresh(scene, light, entry, own[pixel])
                    : EstimateSpatial(scene, light, entry, entries[entry.Neighbour], own[pixel], own[entry.Neighbour]);
            AddEstimate(record(Estimator::Spatial), pixel, estimate);
        }
        AddTrialCost(record(Estimator::Spatial), samplingSeconds + GetElapsedSeconds(start), pixels);

        start = timing::Now();
        for (usize pixel = 0; pixel < pixels; ++pixel)
        {
            AddEstimate(record(Estimator::Temporal),
                        pixel,
                        EstimateTemporal(scene, light, entries[pixel], own[pixel], history[pixel]));
        }
        AddTrialCost(record(Estimator::Temporal), samplingSeconds + GetElapsedSeconds(start), pixels);

        // Untimed controls and diagnostics.
        for (usize pixel = 0; pixel < pixels; ++pixel)
        {
            const StudyEntry& entry = entries[pixel];
            if (entry.Neighbour == NO_NEIGHBOUR)
            {
                const math::Vector3 fresh = EstimateFresh(scene, light, entry, own[pixel]);
                AddEstimate(record(Estimator::UnweightedSpatial), pixel, fresh);
                AddEstimate(record(Estimator::LeakingSpatial), pixel, fresh);
                continue;
            }
            const StudyEntry& other = entries[entry.Neighbour];
            const ExitCandidate& borrowed = own[entry.Neighbour];
            AddEstimate(record(Estimator::UnweightedSpatial),
                        pixel,
                        (EstimateFresh(scene, light, entry, own[pixel]) +
                         DivideIntegrand(EvaluateIntegrand(scene, light, entry, borrowed).Value,
                                         static_cast<float64>(borrowed.DensityArea))) *
                            .5F);
            const uint32 region = scene.Data.Triangles[entry.Entry.Triangle].SubsurfaceRegion;
            math::Vector3 leaking = EstimateSpatial(scene, light, entry, other, own[pixel], borrowed);
            if (borrowed.IsExit == true)
            {
                ++result.Diagnostics.SpatialCandidates;
                bool isVisible = false;
                static_cast<void>(LightExit(scene, light, borrowed.PositionWorld, borrowed.NormalWorld, isVisible));
                result.Diagnostics.SpatialVisibilityMismatches += isVisible != borrowed.IsVisible ? 1 : 0;
                if (borrowed.Region != region)
                {
                    ++result.Diagnostics.RegionRejections;
                    leaking = leaking + DivideIntegrand(EvaluateLeakingIntegrand(light, entry, borrowed),
                                                        static_cast<float64>(borrowed.DensityArea));
                }
                else if (EvaluateIntegrand(scene, light, entry, borrowed).DensityArea <= 0)
                {
                    ++result.Diagnostics.SupportRejections;
                }
            }
            AddEstimate(record(Estimator::LeakingSpatial), pixel, leaking);
        }

        // The edit: the same entries in the edited scene or under the edited light.
        SampleAll(edited, editedLight, entries, random, editedOwn);
        for (usize pixel = 0; pixel < pixels; ++pixel)
        {
            const StudyEntry& entry = entries[pixel];
            AddEstimate(record(Estimator::StaleHistory),
                        pixel,
                        EstimateTemporal(edited, editedLight, entry, editedOwn[pixel], history[pixel]));
            AddEstimate(record(Estimator::ResetHistory),
                        pixel,
                        EstimateFresh(edited, editedLight, entry, editedOwn[pixel]));
            ExitCandidate relit = history[pixel];
            RelightCandidate(edited, editedLight, relit);
            AddEstimate(record(Estimator::RevalidatedHistory),
                        pixel,
                        EstimateTemporal(edited, editedLight, entry, editedOwn[pixel], relit));
            if (history[pixel].IsExit == true)
            {
                ++result.Diagnostics.HistoryCandidates;
                result.Diagnostics.StaleVisibility += relit.IsVisible != history[pixel].IsVisible ? 1 : 0;
                result.Diagnostics.StaleLight += relit.Light != history[pixel].Light ? 1 : 0;
            }
        }

        for (EstimatorRecord& estimatorRecord : result.Records)
        {
            estimatorRecord.Image.Add(estimatorRecord.TrialSum / static_cast<float64>(pixels));
            estimatorRecord.TrialSum = 0;
        }
        // Independent references: fresh estimates with their own random numbers.
        for (uint32 repeat = 0; repeat < settings.ReferenceFactor; ++repeat)
        {
            for (usize pixel = 0; pixel < pixels; ++pixel)
            {
                result.Reference[pixel].Add(
                    GetLuminance(EstimateFresh(scene,
                                               light,
                                               entries[pixel],
                                               SampleCandidate(scene, light, entries[pixel], random))));
                result.EditedReference[pixel].Add(
                    GetLuminance(EstimateFresh(edited,
                                               editedLight,
                                               entries[pixel],
                                               SampleCandidate(edited, editedLight, entries[pixel], random))));
            }
        }
    }
    const QueryCounts perSample{ .Samples = 1, .Evaluations = 1, .Shadows = 1 };
    record(Estimator::Fresh).Queries = perSample;
    record(Estimator::FreshPair).Queries = { .Samples = 2, .Evaluations = 2, .Shadows = 2 };
    // Own exit under the own and the neighbour's entry, the borrowed exit under the own entry.
    record(Estimator::Spatial).Queries = { .Samples = 1, .Evaluations = 4, .Shadows = 1 };
    record(Estimator::Temporal).Queries = { .Samples = 1, .Evaluations = 2, .Shadows = 1 };
    record(Estimator::RevalidatedHistory).Queries = { .Samples = 1, .Evaluations = 2, .Shadows = 2 };
    return result;
}
const Array<PixelSums>& GetReference(const ConfigurationResult& result, Estimator estimator)
{
    return IsAfterEdit(estimator) == true ? result.EditedReference : result.Reference;
}
EstimatorSummary SummarizeEstimator(const ConfigurationResult& result, Estimator estimator)
{
    return Summarize(result.Records[static_cast<usize>(estimator)], GetReference(result, estimator));
}
/// An unbiased estimator stays within this many combined standard errors of its reference, in every pixel.
constexpr float64 PIXEL_SCORE_LIMIT = 5;
/// Relative float32 rounding of a luminance sum that two estimators compute from the same exits.
constexpr float64 ROUNDING_FRACTION = 1e-5;
/// The image-mean bias of an unbiased estimator stays within this many standard errors.
constexpr float64 BIAS_SCORE_LIMIT = 4;

// ---- The bust -----------------------------------------------------------------------------------------------------

bool ReadFileBytes(const char* path, Array<uint8>& outBytes)
{
    std::FILE* fileOrNull = std::fopen(path, "rb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    bool isRead = std::fseek(fileOrNull, 0, SEEK_END) == 0;
    const long size = isRead == true ? std::ftell(fileOrNull) : -1;
    isRead = isRead == true && size >= 0 && std::fseek(fileOrNull, 0, SEEK_SET) == 0 &&
             outBytes.TryResize(static_cast<usize>(size)) == true &&
             std::fread(outBytes.GetData(), 1, outBytes.GetSize(), fileOrNull) == outBytes.GetSize();
    static_cast<void>(std::fclose(fileOrNull));
    return isRead;
}
float32 ReadNumber(parsing::JsonValue value)
{
    float64 number = 0;
    REQUIRE(value.Number(number) == true);
    return static_cast<float32>(number);
}
usize ReadIndex(parsing::JsonValue value)
{
    uint64 index = 0;
    REQUIRE(value.Integer(index) == true);
    return static_cast<usize>(index);
}
math::Vector3 ReadVector3(parsing::JsonValue value)
{
    REQUIRE(value.Count() == CHANNELS);
    return {ReadNumber(value.At(0)), ReadNumber(value.At(1)), ReadNumber(value.At(2))};
}
/// A glTF accessor's first byte in the buffer and its element count.
struct AccessorView final
{
    usize Offset = 0;
    usize Count = 0;
    uint64 ComponentType = 0;
};
AccessorView ReadAccessor(parsing::JsonValue root, usize accessor)
{
    const parsing::JsonValue item = root.Get("accessors").At(accessor);
    const parsing::JsonValue view = root.Get("bufferViews").At(ReadIndex(item.Get("bufferView")));
    AccessorView result;
    result.Offset = ReadIndex(view.Get("byteOffset"));
    result.Count = ReadIndex(item.Get("count"));
    REQUIRE(item.Get("componentType").Integer(result.ComponentType) == true);
    return result;
}
math::Vector3 ReadFloat3(const Array<uint8>& bytes, const AccessorView& view, usize index)
{
    constexpr usize STRIDE = CHANNELS * sizeof(float32);
    const usize offset = view.Offset + index * STRIDE;
    REQUIRE(offset + STRIDE <= bytes.GetSize());
    StaticArray<float32, CHANNELS> value{};
    std::memcpy(value.GetData(), bytes.GetData() + offset, STRIDE);
    return {value[0], value[1], value[2]};
}
/// Rotate v by the unit quaternion (x, y, z, w).
math::Vector3 RotateByQuaternion(math::Vector3 axis, float32 w, math::Vector3 v)
{
    const math::Vector3 t = math::Cross(axis, v) * 2;
    return v + t * w + math::Cross(axis, t);
}
/// The engine's Infinite head (tests/scenes/characters/infinite-head/infinite-head-lit.gltf) with its node transform,
/// as one positive-distance skin instance with Make Skin's distances, and its key light.
void BuildBustScene(StudyScene& outScene, StudyLight& outKeyLight)
{
    Array<uint8> text;
    REQUIRE(ReadFileBytes(LUDUS_TEST_SCENES_DIR "/characters/infinite-head/infinite-head-lit.gltf", text) == true);
    Array<uint8> bytes;
    REQUIRE(ReadFileBytes(LUDUS_TEST_SCENES_DIR "/characters/infinite-head/infinite-head.bin", bytes) == true);
    parsing::JsonDocument document;
    parsing::ParseError error;
    const std::string_view input(reinterpret_cast<const char*>(text.GetData()), text.GetSize());
    REQUIRE(document.Read(input, error) == parsing::ParseStatus::Ok);
    const parsing::JsonValue root = document.Root();
    const parsing::JsonValue head = root.Get("nodes").At(0);
    const math::Vector3 scale = ReadVector3(head.Get("scale"));
    const math::Vector3 translation = ReadVector3(head.Get("translation"));
    const parsing::JsonValue primitive = root.Get("meshes").At(ReadIndex(head.Get("mesh"))).Get("primitives").At(0);
    const AccessorView positions = ReadAccessor(root, ReadIndex(primitive.Get("attributes").Get("POSITION")));
    const AccessorView normals = ReadAccessor(root, ReadIndex(primitive.Get("attributes").Get("NORMAL")));
    const AccessorView indices = ReadAccessor(root, ReadIndex(primitive.Get("indices")));
    constexpr uint64 UNSIGNED_SHORT = 5123;
    REQUIRE(indices.ComponentType == UNSIGNED_SHORT);

    outScene.Surfaces[static_cast<usize>(StudySurface::Skin)].SubsurfaceDistanceWorld = BUST_DISTANCE_WORLD;
    BeginInstance(outScene, StudySurface::Skin);
    for (usize first = 0; first + TRIANGLE_CORNERS <= indices.Count; first += TRIANGLE_CORNERS)
    {
        StaticArray<math::Vector3, TRIANGLE_CORNERS> cornersWorld{};
        StaticArray<math::Vector3, TRIANGLE_CORNERS> normalsWorld{};
        for (usize corner = 0; corner < TRIANGLE_CORNERS; ++corner)
        {
            uint16 vertex = 0;
            const usize offset = indices.Offset + (first + corner) * sizeof(uint16);
            REQUIRE(offset + sizeof(uint16) <= bytes.GetSize());
            std::memcpy(&vertex, bytes.GetData() + offset, sizeof(uint16));
            REQUIRE(vertex < positions.Count);
            cornersWorld[corner] = math::Hadamard(ReadFloat3(bytes, positions, vertex), scale) + translation;
            normalsWorld[corner] = internal::ReferenceNormalize(ReadFloat3(bytes, normals, vertex));
        }
        AddTriangle(outScene, cornersWorld, normalsWorld);
    }
    FinishScene(outScene);

    // glTF directional lights shine along their node's -Z.
    const parsing::JsonValue keyNode = root.Get("nodes").At(1);
    const parsing::JsonValue rotation = keyNode.Get("rotation");
    constexpr usize QUATERNION_W = 3;
    const math::Vector3 axis{ReadNumber(rotation.At(0)), ReadNumber(rotation.At(1)), ReadNumber(rotation.At(2))};
    const parsing::JsonValue key =
        root.Get("extensions")
            .Get("KHR_lights_punctual")
            .Get("lights")
            .At(ReadIndex(keyNode.Get("extensions").Get("KHR_lights_punctual").Get("light")));
    outKeyLight.TravelWorld =
        internal::ReferenceNormalize(RotateByQuaternion(axis, ReadNumber(rotation.At(QUATERNION_W)), {0, 0, -1}));
    outKeyLight.Irradiance = ReadVector3(key.Get("color")) * ReadNumber(key.Get("intensity"));
}
/// The sphere about the scene's bounding box.
struct BoundingSphere final
{
    math::Vector3 CentreWorld{};
    float32 RadiusWorld = 0;
};
BoundingSphere GetBoundingSphere(const StudyScene& scene)
{
    math::Vector3 low = scene.Data.Triangles[0].Positions[0];
    math::Vector3 high = low;
    for (const internal::ReferenceTriangle& triangle : scene.Data.Triangles)
    {
        for (const math::Vector3& position : triangle.Positions)
        {
            low = {math::Min(low.X, position.X), math::Min(low.Y, position.Y), math::Min(low.Z, position.Z)};
            high = {math::Max(high.X, position.X), math::Max(high.Y, position.Y), math::Max(high.Z, position.Z)};
        }
    }
    return { .CentreWorld = (low + high) * .5F, .RadiusWorld = math::Length(high - low) * .5F };
}
/// Orthographic entries over the bust's bounding sphere, looking along viewDirectionWorld; each reuses its right
/// neighbour in the grid, else its left one.
Array<StudyEntry> MakeBustEntries(const StudyScene& scene, math::Vector3 viewDirectionWorld, usize columns)
{
    const BoundingSphere sphere = GetBoundingSphere(scene);
    const math::Vector3 centre = sphere.CentreWorld;
    const float32 radius = sphere.RadiusWorld;
    const math::Vector3 right = internal::ReferenceNormalize(math::Cross(viewDirectionWorld, {0, 1, 0}));
    const math::Vector3 up = math::Cross(right, viewDirectionWorld);
    Array<usize> grid;
    REQUIRE(grid.TryResize(columns * columns) == true);
    Array<StudyEntry> entries;
    for (usize row = 0; row < columns; ++row)
    {
        for (usize column = 0; column < columns; ++column)
        {
            const float32 u = (2 * (static_cast<float32>(column) + .5F) / static_cast<float32>(columns) - 1) * radius;
            const float32 v = (1 - 2 * (static_cast<float32>(row) + .5F) / static_cast<float32>(columns)) * radius;
            const math::Vector3 originWorld = centre + right * u + up * v - viewDirectionWorld * (2 * radius);
            StudyEntry entry;
            grid[row * columns + column] = NO_NEIGHBOUR;
            if (TryTraceEntry(scene, originWorld, viewDirectionWorld, BUST_ALBEDO, entry) == true)
            {
                grid[row * columns + column] = entries.GetSize();
                REQUIRE(entries.TryAdd(entry) == true);
            }
        }
    }
    for (usize row = 0; row < columns; ++row)
    {
        for (usize column = 0; column < columns; ++column)
        {
            const usize index = grid[row * columns + column];
            if (index == NO_NEIGHBOUR)
            {
                continue;
            }
            const usize rightIndex = column + 1 < columns ? grid[row * columns + column + 1] : NO_NEIGHBOUR;
            const usize leftIndex = column > 0 ? grid[row * columns + column - 1] : NO_NEIGHBOUR;
            entries[index].Neighbour = rightIndex != NO_NEIGHBOUR ? rightIndex : leftIndex;
        }
    }
    return entries;
}
StudyLight TurnLight(const StudyLight& light, float32 angle)
{
    const float32 cosine = math::Cos(angle);
    const float32 sine = math::Sin(angle);
    const math::Vector3 travel = light.TravelWorld;
    return
    {
        .TravelWorld = {travel.X * cosine + travel.Z * sine, travel.Y, travel.Z * cosine - travel.X * sine},
        .Irradiance = light.Irradiance,
    };
}

// ---- Evidence -----------------------------------------------------------------------------------------------------

void WriteVector(parsing::JsonWriter& inoutWriter, math::Vector3 value)
{
    inoutWriter.Raw("[");
    inoutWriter.Number(static_cast<float64>(value.X));
    inoutWriter.Raw(",");
    inoutWriter.Number(static_cast<float64>(value.Y));
    inoutWriter.Raw(",");
    inoutWriter.Number(static_cast<float64>(value.Z));
    inoutWriter.Raw("]");
}
void WriteField(parsing::JsonWriter& inoutWriter, std::string_view name, float64 value)
{
    inoutWriter.String(name);
    inoutWriter.Raw(":");
    inoutWriter.Number(math::IsFinite(value) == true ? value : -1);
}
void WriteCount(parsing::JsonWriter& inoutWriter, std::string_view name, uint64 value)
{
    inoutWriter.String(name);
    inoutWriter.Raw(":");
    inoutWriter.Integer(value);
}
void WriteConfiguration(parsing::JsonWriter& inoutWriter, std::string_view name, const ConfigurationResult& result)
{
    inoutWriter.String(name);
    inoutWriter.Raw(":{");
    WriteCount(inoutWriter, "entries", result.Entries);
    inoutWriter.Raw(",");
    WriteCount(inoutWriter, "entries_without_neighbour", result.EntriesWithoutNeighbour);
    inoutWriter.Raw(",");
    WriteCount(inoutWriter, "entry_regions", result.Regions);
    inoutWriter.Raw(",");
    const ReuseDiagnostics& diagnostics = result.Diagnostics;
    WriteCount(inoutWriter, "spatial_candidates", diagnostics.SpatialCandidates);
    inoutWriter.Raw(",");
    WriteCount(inoutWriter, "region_rejections", diagnostics.RegionRejections);
    inoutWriter.Raw(",");
    WriteCount(inoutWriter, "support_rejections", diagnostics.SupportRejections);
    inoutWriter.Raw(",");
    WriteCount(inoutWriter, "spatial_visibility_mismatches", diagnostics.SpatialVisibilityMismatches);
    inoutWriter.Raw(",");
    WriteCount(inoutWriter, "history_candidates", diagnostics.HistoryCandidates);
    inoutWriter.Raw(",");
    WriteCount(inoutWriter, "stale_visibility", diagnostics.StaleVisibility);
    inoutWriter.Raw(",");
    WriteCount(inoutWriter, "stale_light", diagnostics.StaleLight);
    inoutWriter.Raw(",\"estimators\":{");
    for (usize index = 0; index < ESTIMATORS; ++index)
    {
        const Estimator estimator = static_cast<Estimator>(index);
        const EstimatorRecord& record = result.Records[index];
        const EstimatorSummary summary = SummarizeEstimator(result, estimator);
        inoutWriter.Raw(index == 0 ? "" : ",");
        inoutWriter.String(ESTIMATOR_NAMES[index]);
        inoutWriter.Raw(":{");
        WriteField(inoutWriter, "mean_luminance", summary.MeanLuminance);
        inoutWriter.Raw(",");
        WriteField(inoutWriter, "bias", summary.Bias);
        inoutWriter.Raw(",");
        WriteField(inoutWriter, "bias_standard_error", summary.BiasError);
        inoutWriter.Raw(",");
        WriteField(inoutWriter, "largest_pixel_score", summary.LargestPixelScore);
        inoutWriter.Raw(",");
        WriteField(inoutWriter, "variance", summary.Variance);
        inoutWriter.Raw(",");
        WriteField(inoutWriter, "image_variance", summary.ImageVariance);
        inoutWriter.Raw(",");
        WriteField(inoutWriter, "seconds_per_estimate", summary.SecondsPerEstimate);
        inoutWriter.Raw(",");
        WriteField(inoutWriter, "mean_seconds_per_estimate", summary.MeanSecondsPerEstimate);
        inoutWriter.Raw(",");
        WriteCount(inoutWriter, "estimates", record.Estimates);
        inoutWriter.Raw(",");
        WriteCount(inoutWriter, "samples", record.Queries.Samples);
        inoutWriter.Raw(",");
        WriteCount(inoutWriter, "evaluations", record.Queries.Evaluations);
        inoutWriter.Raw(",");
        WriteCount(inoutWriter, "shadows", record.Queries.Shadows);
        inoutWriter.Raw(",\"image_mean_rgb\":");
        WriteVector(inoutWriter,
                    record.ImageSum * (record.Estimates == 0 ? 0.0F : 1 / static_cast<float32>(record.Estimates)));
        inoutWriter.Raw("}");
    }
    inoutWriter.Raw("}}");
}
void ReportConfiguration(std::string_view name, const ConfigurationResult& result)
{
    const EstimatorSummary pair = SummarizeEstimator(result, Estimator::FreshPair);
    for (usize index = 0; index < ESTIMATORS; ++index)
    {
        const EstimatorSummary summary = SummarizeEstimator(result, static_cast<Estimator>(index));
        // Variance at the fresh pair's cost, assuming variance falls inversely with work.
        const float64 matched =
            pair.SecondsPerEstimate > 0 ? summary.Variance * summary.SecondsPerEstimate / pair.SecondsPerEstimate : 0;
        WARN(name << " " << ESTIMATOR_NAMES[index] << ": mean " << summary.MeanLuminance << " bias " << summary.Bias
                  << " +- " << summary.BiasError << " (largest pixel " << summary.LargestPixelScore << " SE) variance "
                  << summary.Variance << " image variance " << summary.ImageVariance << " seconds "
                  << summary.SecondsPerEstimate << " matched-work variance " << matched);
    }
    const ReuseDiagnostics& diagnostics = result.Diagnostics;
    WARN(name << ": " << result.Entries << " entries in " << result.Regions << " regions, "
              << result.EntriesWithoutNeighbour << " without a neighbour; spatial candidates "
              << diagnostics.SpatialCandidates << ", region rejections " << diagnostics.RegionRejections
              << ", support rejections " << diagnostics.SupportRejections << ", visibility mismatches "
              << diagnostics.SpatialVisibilityMismatches << "; history " << diagnostics.HistoryCandidates
              << ", stale visibility " << diagnostics.StaleVisibility << ", stale light " << diagnostics.StaleLight);
}
/// Every estimator that keeps the declared integral's support and its exits' validity is unbiased.
void CheckUnbiased(const ConfigurationResult& result)
{
    constexpr StaticArray<Estimator, 6> UNBIASED{
        Estimator::Fresh,
        Estimator::FreshPair,
        Estimator::Spatial,
        Estimator::Temporal,
        Estimator::ResetHistory,
        Estimator::RevalidatedHistory,
    };
    for (const Estimator estimator : UNBIASED)
    {
        const EstimatorSummary summary = SummarizeEstimator(result, estimator);
        CAPTURE(ESTIMATOR_NAMES[static_cast<usize>(estimator)],
                summary.Bias,
                summary.BiasError,
                summary.LargestPixelScore);
        CHECK(math::Abs(summary.Bias) <= BIAS_SCORE_LIMIT * summary.BiasError);
        CHECK(summary.LargestPixelScore <= PIXEL_SCORE_LIMIT);
    }
}

// ---- Independent density and support check -------------------------------------------------------------------------

/// Where an exit of the disconnected slab lies, for the density histogram.
enum class ExitPlace : uint8
{
    Front,
    Back,
    GapWall,
    OtherPiece,
    Elsewhere,
};
/// Radial bin edges about the entry, in metres, on the front and back faces.
constexpr StaticArray<float64, 8> RADIAL_EDGES_WORLD{0, .001, .003, .01, .03, .1, .3, .8};
constexpr usize RADIAL_BINS = RADIAL_EDGES_WORLD.GetSize() - 1;
/// Front bins, back bins, the gap wall, the other piece and everything else.
constexpr usize DENSITY_BINS = 2 * RADIAL_BINS + 3;
constexpr usize GAP_WALL_BIN = 2 * RADIAL_BINS;
constexpr usize OTHER_PIECE_BIN = GAP_WALL_BIN + 1;
constexpr usize ELSEWHERE_BIN = OTHER_PIECE_BIN + 1;
/// Positional tolerance of the face classification, in metres.
constexpr float32 PLACE_TOLERANCE_WORLD = 1e-5F;
ExitPlace ClassifyExit(math::Vector3 positionWorld, float32 thicknessWorld)
{
    if (positionWorld.X > 0)
    {
        return ExitPlace::OtherPiece;
    }
    if (math::Abs(positionWorld.X + PIECE_GAP_WORLD / 2) < PLACE_TOLERANCE_WORLD)
    {
        return ExitPlace::GapWall;
    }
    if (math::Abs(positionWorld.Z) < PLACE_TOLERANCE_WORLD)
    {
        return ExitPlace::Front;
    }
    return math::Abs(positionWorld.Z - thicknessWorld) < PLACE_TOLERANCE_WORLD ? ExitPlace::Back : ExitPlace::Elsewhere;
}
usize GetRadialBin(math::Vector3 positionWorld, math::Vector3 entryWorld)
{
    const float64 dx = static_cast<float64>(positionWorld.X - entryWorld.X);
    const float64 dy = static_cast<float64>(positionWorld.Y - entryWorld.Y);
    const float64 radius = math::Sqrt(dx * dx + dy * dy);
    for (usize bin = 0; bin < RADIAL_BINS; ++bin)
    {
        if (radius < RADIAL_EDGES_WORLD[bin + 1])
        {
            return bin;
        }
    }
    return RADIAL_BINS - 1;
}
usize GetDensityBin(math::Vector3 positionWorld, math::Vector3 entryWorld, float32 thicknessWorld)
{
    switch (ClassifyExit(positionWorld, thicknessWorld))
    {
        case ExitPlace::Front:
            return GetRadialBin(positionWorld, entryWorld);
        case ExitPlace::Back:
            return RADIAL_BINS + GetRadialBin(positionWorld, entryWorld);
        case ExitPlace::GapWall:
            return GAP_WALL_BIN;
        case ExitPlace::OtherPiece:
            return OTHER_PIECE_BIN;
        case ExitPlace::Elsewhere:
            break;
    }
    return ELSEWHERE_BIN;
}
/// The exit hit at positionWorld on a face whose outward normal is faceNormal, found by a ray against that normal.
bool TryFindSurfaceHit(const StudyScene& scene,
                       math::Vector3 positionWorld,
                       math::Vector3 faceNormal,
                       internal::ReferenceSubsurfaceHit& outHit)
{
    // Less than half the gap, so a ray towards the left piece's gap wall starts clear of the right piece's.
    constexpr float32 START_WORLD = 2e-4F;
    rhi::RayResult hit;
    REQUIRE(internal::TraceReferenceOracle(
                scene.Data,
                internal::ReferenceRay(positionWorld + faceNormal * START_WORLD, -faceNormal, 2 * START_WORLD),
                hit) == Status::Ready);
    if (hit.Hit == 0)
    {
        return false;
    }
    outHit =
    {
        .Triangle = static_cast<uint32>(GetHitTriangle(scene, hit)),
        .U = hit.U,
        .V = hit.V,
    };
    return true;
}
/// Results of the quadrature over the exit surfaces near one entry.
struct DensityQuadrature final
{
    StaticArray<float64, DENSITY_BINS> Probabilities{};
    float64 LargestRelativeDifference = 0;
    /// Points where the transport is positive but the production density is zero.
    uint64 UncoveredPoints = 0;
    /// Points on the other piece with a nonzero production density or transport.
    uint64 OtherPieceLeaks = 0;
    uint64 Points = 0;
};
/// Integrate the independent density over one quadrature point of area areaWorld, and compare it with the production
/// evaluation of the same exit.
void AddQuadraturePoint(const StudyScene& scene,
                        const StudyEntry& entry,
                        math::Vector3 positionWorld,
                        math::Vector3 faceNormal,
                        float64 areaWorld,
                        float32 thicknessWorld,
                        DensityQuadrature& inoutQuadrature)
{
    internal::ReferenceSubsurfaceHit hit;
    if (TryFindSurfaceHit(scene, positionWorld, faceNormal, hit) == false)
    {
        return;
    }
    const internal::ReferenceTriangle& triangle = scene.Data.Triangles[hit.Triangle];
    const math::Vector3 exitWorld = internal::InterpolateReferencePosition(triangle, hit.U, hit.V);
    const float64 independent =
        EvaluateIndependentDensity(scene, entry.Entry, exitWorld, triangle.GeometricNormal, triangle.SubsurfaceRegion);
    const internal::ReferenceSubsurfaceExitEvaluation production =
        internal::EvaluateReferenceSubsurfaceExit(scene.Data, entry.Entry, hit);
    REQUIRE(production.Outcome != internal::ReferenceSubsurfaceOutcome::Invalid);
    const float64 density = static_cast<float64>(production.DensityArea);
    ++inoutQuadrature.Points;
    if (ClassifyExit(exitWorld, thicknessWorld) == ExitPlace::OtherPiece)
    {
        inoutQuadrature.OtherPieceLeaks +=
            density != 0 || production.Transport != math::Vector3{} || independent != 0 ? 1 : 0;
        return;
    }
    const bool hasTransport = production.Transport.X > 0 || production.Transport.Y > 0 || production.Transport.Z > 0;
    inoutQuadrature.UncoveredPoints += hasTransport == true && density <= 0 ? 1 : 0;
    if (independent > 0)
    {
        inoutQuadrature.LargestRelativeDifference =
            math::Max(inoutQuadrature.LargestRelativeDifference, math::Abs(density - independent) / independent);
    }
    inoutQuadrature.Probabilities[GetDensityBin(exitWorld, entry.Entry.PositionWorld, thicknessWorld)] +=
        independent * areaWorld;
}
/// Midpoint quadrature in polar cells about the entry on the front and back faces, and in a grid on the gap wall.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the slab thickness, then the cell count.
DensityQuadrature
IntegrateDensity(const StudyScene& scene, const StudyEntry& entry, float32 thicknessWorld, usize cells)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    DensityQuadrature quadrature;
    const math::Vector3 centre = entry.Entry.PositionWorld;
    const usize angles = 4 * cells;
    for (usize bin = 0; bin < RADIAL_BINS; ++bin)
    {
        const float64 inner = RADIAL_EDGES_WORLD[bin];
        const float64 outer = RADIAL_EDGES_WORLD[bin + 1];
        for (usize ring = 0; ring < cells; ++ring)
        {
            const float64 r0 = inner + (outer - inner) * static_cast<float64>(ring) / static_cast<float64>(cells);
            const float64 r1 = inner + (outer - inner) * static_cast<float64>(ring + 1) / static_cast<float64>(cells);
            const float64 radius = (r0 + r1) / 2;
            const float64 area = math::kPi * (r1 * r1 - r0 * r0) / static_cast<float64>(angles);
            for (usize step = 0; step < angles; ++step)
            {
                const float64 angle = math::kTau * (static_cast<float64>(step) + .5) / static_cast<float64>(angles);
                const float32 x = centre.X + static_cast<float32>(radius * math::Cos(angle));
                const float32 y = centre.Y + static_cast<float32>(radius * math::Sin(angle));
                AddQuadraturePoint(scene, entry, {x, y, 0}, {0, 0, -1}, area, thicknessWorld, quadrature);
                AddQuadraturePoint(scene, entry, {x, y, thicknessWorld}, {0, 0, 1}, area, thicknessWorld, quadrature);
            }
        }
    }
    // The gap wall: y within the truncation sphere, z across the slab, finer near the entry's row.
    const float64 reach = RADIAL_EDGES_WORLD[RADIAL_BINS];
    const usize depthCells = cells / 2 + 1;
    for (usize row = 0; row < 2 * cells; ++row)
    {
        // Cells cluster near y = 0 by a cubic map of a uniform parameter.
        const float64 a = 2 * static_cast<float64>(row) / static_cast<float64>(2 * cells) - 1;
        const float64 b = 2 * static_cast<float64>(row + 1) / static_cast<float64>(2 * cells) - 1;
        const float64 y0 = reach * a * a * a;
        const float64 y1 = reach * b * b * b;
        for (usize depth = 0; depth < depthCells; ++depth)
        {
            const float64 z = static_cast<float64>(thicknessWorld) * (static_cast<float64>(depth) + .5) /
                              static_cast<float64>(depthCells);
            const float64 area = (y1 - y0) * static_cast<float64>(thicknessWorld) / static_cast<float64>(depthCells);
            AddQuadraturePoint(scene,
                               entry,
                               {-PIECE_GAP_WORLD / 2, static_cast<float32>((y0 + y1) / 2), static_cast<float32>(z)},
                               {1, 0, 0},
                               area,
                               thicknessWorld,
                               quadrature);
        }
    }
    return quadrature;
}
/// A sampled weight against its re-evaluation agrees to float32 rounding, except where the sampled axis's chord,
/// counted through the disk point rather than the rounded exit, meets a triangle edge or the truncation sphere
/// differently.
constexpr float64 WEIGHT_RELATIVE_TOLERANCE = 1e-4;
/// Largest fraction of sampled exits allowed such a rounding difference.
constexpr float64 WEIGHT_MISMATCH_FRACTION = 1e-3;
/// Sample histogram of the production sampler at one entry.
struct DensityHistogram final
{
    StaticArray<uint64, DENSITY_BINS> Counts{};
    uint64 Samples = 0;
    uint64 Exits = 0;
    /// Largest relative difference between a sampled exit's weight and Transport / DensityArea of its evaluation.
    float64 LargestWeightDifference = 0;
    /// Exits whose weight differs from that ratio by more than WEIGHT_RELATIVE_TOLERANCE.
    uint64 WeightMismatches = 0;
    /// Sampled exits whose re-evaluation found no chord on any axis; counted among WeightMismatches.
    uint64 NullEvaluations = 0;
};
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the slab thickness, then the sample count.
DensityHistogram
SampleHistogram(const StudyScene& scene, const StudyEntry& entry, float32 thicknessWorld, uint64 samples)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    DensityHistogram histogram;
    math::RandomStream random;
    REQUIRE(random.TryReseed(RANDOM_SELECTOR, RANDOM_SELECTOR) == true);
    for (uint64 sample = 0; sample < samples; ++sample)
    {
        internal::ReferenceSubsurfaceRandom draws;
        draws.Axis = random.NextFloat01();
        draws.Channel = random.NextFloat01();
        draws.Component = random.NextFloat01();
        draws.Radius = random.NextFloat01();
        draws.Angle = random.NextFloat01();
        draws.Hit = random.NextFloat01();
        const internal::ReferenceSubsurfaceExit exit =
            internal::SampleReferenceSubsurfaceExit(scene.Data, entry.Entry, draws);
        ++histogram.Samples;
        if (exit.Outcome != internal::ReferenceSubsurfaceOutcome::Exit)
        {
            REQUIRE(exit.Outcome == internal::ReferenceSubsurfaceOutcome::Null);
            continue;
        }
        ++histogram.Exits;
        ++histogram.Counts[GetDensityBin(exit.PositionWorld, entry.Entry.PositionWorld, thicknessWorld)];
        const internal::ReferenceSubsurfaceExitEvaluation evaluation =
            internal::EvaluateReferenceSubsurfaceExit(scene.Data, entry.Entry, exit.Hit);
        if (evaluation.Outcome != internal::ReferenceSubsurfaceOutcome::Exit)
        {
            // The recounted chord missed an edge the disk point's chord met: the same rounding case as a mismatch.
            ++histogram.NullEvaluations;
            ++histogram.WeightMismatches;
            continue;
        }
        const math::Vector3 weight = evaluation.Transport / evaluation.DensityArea;
        float64 difference = 0;
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            const float64 sampled = static_cast<float64>(GetComponent(exit.Weight, channel));
            const float64 evaluated = static_cast<float64>(GetComponent(weight, channel));
            if (sampled > 0)
            {
                difference = math::Max(difference, math::Abs(sampled - evaluated) / sampled);
            }
        }
        histogram.LargestWeightDifference = math::Max(histogram.LargestWeightDifference, difference);
        histogram.WeightMismatches += difference > WEIGHT_RELATIVE_TOLERANCE ? 1 : 0;
    }
    return histogram;
}
/// The disconnected thin slab and its entry 1.65 mm left of the gap.
constexpr float32 DENSITY_ENTRY_X_WORLD = -.00165F;
StudyEntry MakeDensityEntry(const StudyScene& scene)
{
    StudyEntry entry;
    REQUIRE(TryTraceEntry(scene, {DENSITY_ENTRY_X_WORLD, 0, -SLAB_CAMERA_START_WORLD}, {0, 0, 1}, SLAB_ALBEDO, entry) ==
            true);
    return entry;
}
/// Binomial agreement of each bin's sample frequency with its integrated probability.
struct HistogramAgreement final
{
    float64 LargestScore = 0;
    float64 IntegratedTotal = 0;
    float64 ExitFraction = 0;
};
/// Relative quadrature allowance of one bin's integrated probability.
constexpr float64 QUADRATURE_ALLOWANCE = 5e-3;
HistogramAgreement CompareHistogram(const DensityQuadrature& quadrature, const DensityHistogram& histogram)
{
    HistogramAgreement agreement;
    const float64 samples = static_cast<float64>(histogram.Samples);
    for (usize bin = 0; bin < DENSITY_BINS; ++bin)
    {
        const float64 expected = quadrature.Probabilities[bin];
        const float64 observed = static_cast<float64>(histogram.Counts[bin]) / samples;
        const float64 spread =
            math::Sqrt(math::Max(expected * (1 - expected), 1 / samples) / samples) + QUADRATURE_ALLOWANCE * expected;
        agreement.LargestScore = math::Max(agreement.LargestScore, math::Abs(observed - expected) / spread);
        agreement.IntegratedTotal += expected;
    }
    agreement.ExitFraction = static_cast<float64>(histogram.Exits) / samples;
    return agreement;
}
/// Standard errors within which each bin must agree.
constexpr float64 HISTOGRAM_SCORE_LIMIT = 5;
/// The production float32 density against the independent binary64 one.
constexpr float64 DENSITY_RELATIVE_TOLERANCE = 1e-3;
} // namespace

TEST_CASE("Independent skin exit density matches the sampler, its area measure and its connected support",
          "[renderer][skin][skin-exit-reuse]")
{
    StudyScene scene;
    BuildSlabScene({ .ThicknessWorld = THIN_SLAB_WORLD, .HasDisconnectedPiece = true }, scene);
    const StudyEntry entry = MakeDensityEntry(scene);
    constexpr usize CELLS = 24;
    constexpr uint64 SAMPLES = 40000;
    const DensityQuadrature quadrature = IntegrateDensity(scene, entry, THIN_SLAB_WORLD, CELLS);
    const DensityHistogram histogram = SampleHistogram(scene, entry, THIN_SLAB_WORLD, SAMPLES);
    const HistogramAgreement agreement = CompareHistogram(quadrature, histogram);
    CAPTURE(quadrature.LargestRelativeDifference,
            quadrature.Points,
            agreement.LargestScore,
            agreement.IntegratedTotal,
            agreement.ExitFraction,
            histogram.LargestWeightDifference);
    // The production evaluation is the declared area density.
    CHECK(quadrature.LargestRelativeDifference <= DENSITY_RELATIVE_TOLERANCE);
    // The proposal covers every exit with positive transport, and nothing reaches the other piece.
    CHECK(quadrature.UncoveredPoints == 0);
    CHECK(quadrature.OtherPieceLeaks == 0);
    CHECK(histogram.Counts[OTHER_PIECE_BIN] == 0);
    CHECK(histogram.Counts[ELSEWHERE_BIN] == 0);
    // The sampler realizes that density: each bin's frequency is its integral.
    CHECK(agreement.LargestScore <= HISTOGRAM_SCORE_LIMIT);
    CHECK(math::Abs(agreement.IntegratedTotal - agreement.ExitFraction) <=
          HISTOGRAM_SCORE_LIMIT * math::Sqrt(agreement.ExitFraction / static_cast<float64>(SAMPLES)) +
              QUADRATURE_ALLOWANCE);
    CHECK(static_cast<float64>(histogram.WeightMismatches) <=
          WEIGHT_MISMATCH_FRACTION * static_cast<float64>(histogram.Exits));
}

TEST_CASE("Reused skin exits keep connected regions, area measure and visibility on the disconnected slab",
          "[renderer][skin][skin-exit-reuse]")
{
    StudyScene scene;
    // The right piece lies in the occluder's shadow, so only light crossing the gap could reach it.
    BuildSlabScene({ .ThicknessWorld = THIN_SLAB_WORLD, .HasDisconnectedPiece = true, .HasOccluder = true }, scene);
    const StudyLight light = MakeSlabLight(false);
    const Array<StudyEntry> entries = MakeSlabEntries(scene);
    const StudySettings settings{ .Trials = 48, .ReferenceFactor = 4, .FirstSeed = 2549 };
    const ConfigurationResult result = RunConfiguration(scene, light, scene, light, entries, settings);
    ReportConfiguration("disconnected", result);
    CHECK(result.Regions == 2);
    CheckUnbiased(result);
    const ReuseDiagnostics& diagnostics = result.Diagnostics;
    CHECK(diagnostics.RegionRejections > 0);
    CHECK(diagnostics.SpatialVisibilityMismatches == 0);
    CHECK(diagnostics.StaleVisibility == 0);
    // The shadowed piece stays exactly black under every estimator that keeps the region test.
    bool isRightBlack = true;
    bool hasLeak = false;
    for (usize pixel = 0; pixel < entries.GetSize(); ++pixel)
    {
        if (entries[pixel].Entry.PositionWorld.X < 0)
        {
            continue;
        }
        for (const Estimator estimator : {Estimator::Fresh, Estimator::Spatial, Estimator::Temporal})
        {
            isRightBlack =
                isRightBlack == true && result.Records[static_cast<usize>(estimator)].Pixels[pixel].SumSquares == 0;
        }
        hasLeak = hasLeak == true ||
                  result.Records[static_cast<usize>(Estimator::LeakingSpatial)].Pixels[pixel].GetMean() > 0;
    }
    CHECK(isRightBlack == true);
    // Controls: without the region test light crosses the gap; with the neighbour's own density, the pixels beside
    // the gap lose the half of their estimate whose borrowed exit lies outside their support.
    CHECK(hasLeak == true);
    usize besideGap = 0;
    for (usize pixel = 0; pixel < entries.GetSize(); ++pixel)
    {
        besideGap = entries[pixel].Entry.PositionWorld.X < 0 ? pixel : besideGap;
    }
    const float64 fresh = result.Records[static_cast<usize>(Estimator::Fresh)].Pixels[besideGap].GetMean();
    const float64 unweighted =
        result.Records[static_cast<usize>(Estimator::UnweightedSpatial)].Pixels[besideGap].GetMean();
    const float64 spatial = result.Records[static_cast<usize>(Estimator::Spatial)].Pixels[besideGap].GetMean();
    CAPTURE(fresh, unweighted, spatial);
    REQUIRE(fresh > 0);
    // Every borrowed exit of the pixel beside the gap lies on the other piece.
    CHECK(math::Abs(unweighted - fresh / 2) <= ROUNDING_FRACTION * fresh);
    CHECK(math::Abs(spatial - fresh) <= ROUNDING_FRACTION * fresh);
}

TEST_CASE("Temporal skin exits are reset or revalidated across an edit", "[renderer][skin][skin-exit-reuse]")
{
    StudyScene scene;
    BuildSlabScene({ .ThicknessWorld = THIN_SLAB_WORLD, .IsBacklit = true }, scene);
    StudyScene edited;
    BuildSlabScene({ .ThicknessWorld = THIN_SLAB_WORLD, .HasOccluder = true, .IsBacklit = true }, edited);
    const StudyLight light = MakeSlabLight(true);
    const Array<StudyEntry> entries = MakeSlabEntries(scene);
    // The occluder follows the skin, so every exit keeps its triangle in the edited scene.
    REQUIRE(edited.Data.Triangles[entries[0].Entry.Triangle].SubsurfaceRegion ==
            scene.Data.Triangles[entries[0].Entry.Triangle].SubsurfaceRegion);
    const StudySettings settings{ .Trials = 48, .ReferenceFactor = 4, .FirstSeed = 1549 };
    const ConfigurationResult result = RunConfiguration(scene, light, edited, light, entries, settings);
    ReportConfiguration("thin backlit edit", result);
    CheckUnbiased(result);
    CHECK(result.Diagnostics.StaleVisibility > 0);
    // History kept across the edit carries light that the occluder now blocks.
    const EstimatorSummary stale = SummarizeEstimator(result, Estimator::StaleHistory);
    CAPTURE(stale.Bias, stale.BiasError, stale.LargestPixelScore);
    CHECK(stale.Bias > BIAS_SCORE_LIMIT * stale.BiasError);
}

TEST_CASE("Reused skin exits on the character bust keep regions and visibility and reset across a light edit",
          "[renderer][skin][skin-exit-reuse]")
{
    StudyScene bust;
    StudyLight key;
    BuildBustScene(bust, key);
    const Array<StudyEntry> entries = MakeBustEntries(bust, -key.TravelWorld, BUST_TEST_COLUMNS);
    REQUIRE(entries.GetSize() > 0);
    const StudySettings settings{ .Trials = 16, .ReferenceFactor = 4, .FirstSeed = 2549 };
    const ConfigurationResult result =
        RunConfiguration(bust, key, bust, TurnLight(key, BUST_EDIT_TURN), entries, settings);
    ReportConfiguration("bust backlit", result);
    const ReuseDiagnostics& diagnostics = result.Diagnostics;
    CHECK(diagnostics.SpatialCandidates > 0);
    CHECK(diagnostics.SpatialVisibilityMismatches == 0);
    // Turning the key light changes the cached light of history exits.
    CHECK(diagnostics.StaleLight > 0);
    // Few trials: compare only the image-mean bias, not every pixel.
    for (const Estimator estimator : {Estimator::Fresh,
                                      Estimator::FreshPair,
                                      Estimator::Spatial,
                                      Estimator::Temporal,
                                      Estimator::ResetHistory,
                                      Estimator::RevalidatedHistory})
    {
        const EstimatorSummary summary = SummarizeEstimator(result, estimator);
        CAPTURE(ESTIMATOR_NAMES[static_cast<usize>(estimator)], summary.Bias, summary.BiasError);
        CHECK(math::Abs(summary.Bias) <= BIAS_SCORE_LIMIT * summary.BiasError);
    }
}

TEST_CASE("Measure fresh and reused skin exits on the slabs and the bust", "[.skin-exit-reuse-study]")
{
    // Study #2549's measurement. LUDUS_SKIN_EXIT_REUSE_EVIDENCE names the JSON file that receives the results.
    constexpr usize STUDY_CELLS = 64;
    constexpr uint64 STUDY_DENSITY_SAMPLES = 1000000;
    const StudySettings slabSettings{ .Trials = 1024, .ReferenceFactor = 4, .FirstSeed = 2549 };
    const StudySettings bustSettings{ .Trials = 128, .ReferenceFactor = 4, .FirstSeed = 2549 };
    Array<uint8> buffer;
    constexpr usize EVIDENCE_BYTES = usize{1} << 20;
    REQUIRE(buffer.TryResize(EVIDENCE_BYTES) == true);
    parsing::JsonWriter writer(std::span<uint8>(buffer.GetData(), buffer.GetSize()));
    writer.Raw("{\"study\":\"https://github.com/The-Ludus-Project/Ludus/issues/2549\",");

    // First the independent density and support check, before any timing.
    {
        StudyScene scene;
        BuildSlabScene({ .ThicknessWorld = THIN_SLAB_WORLD, .HasDisconnectedPiece = true }, scene);
        const StudyEntry entry = MakeDensityEntry(scene);
        const DensityQuadrature quadrature = IntegrateDensity(scene, entry, THIN_SLAB_WORLD, STUDY_CELLS);
        const DensityHistogram histogram = SampleHistogram(scene, entry, THIN_SLAB_WORLD, STUDY_DENSITY_SAMPLES);
        const HistogramAgreement agreement = CompareHistogram(quadrature, histogram);
        CHECK(quadrature.LargestRelativeDifference <= DENSITY_RELATIVE_TOLERANCE);
        CHECK(quadrature.UncoveredPoints == 0);
        CHECK(quadrature.OtherPieceLeaks == 0);
        CHECK(agreement.LargestScore <= HISTOGRAM_SCORE_LIMIT);
        CHECK(static_cast<float64>(histogram.WeightMismatches) <=
              WEIGHT_MISMATCH_FRACTION * static_cast<float64>(histogram.Exits));
        WARN("density: largest relative difference "
             << quadrature.LargestRelativeDifference << " over " << quadrature.Points << " points, largest bin score "
             << agreement.LargestScore << ", integrated " << agreement.IntegratedTotal << " sampled "
             << agreement.ExitFraction);
        writer.Raw("\"density\":{");
        WriteCount(writer, "quadrature_points", quadrature.Points);
        writer.Raw(",");
        WriteField(writer, "largest_relative_density_difference", quadrature.LargestRelativeDifference);
        writer.Raw(",");
        WriteCount(writer, "uncovered_points", quadrature.UncoveredPoints);
        writer.Raw(",");
        WriteCount(writer, "other_piece_leaks", quadrature.OtherPieceLeaks);
        writer.Raw(",");
        WriteCount(writer, "samples", histogram.Samples);
        writer.Raw(",");
        WriteCount(writer, "exits", histogram.Exits);
        writer.Raw(",");
        WriteField(writer, "integrated_exit_probability", agreement.IntegratedTotal);
        writer.Raw(",");
        WriteField(writer, "largest_bin_score", agreement.LargestScore);
        writer.Raw(",");
        WriteField(writer, "largest_weight_difference", histogram.LargestWeightDifference);
        writer.Raw(",");
        WriteCount(writer, "weight_mismatches", histogram.WeightMismatches);
        writer.Raw(",");
        WriteCount(writer, "null_evaluations", histogram.NullEvaluations);
        writer.Raw(",\"bins\":[");
        for (usize bin = 0; bin < DENSITY_BINS; ++bin)
        {
            writer.Raw(bin == 0 ? "[" : ",[");
            writer.Number(quadrature.Probabilities[bin]);
            writer.Raw(",");
            writer.Integer(histogram.Counts[bin]);
            writer.Raw("]");
        }
        writer.Raw("]},");
    }

    writer.Raw("\"configurations\":{");
    struct SlabCase final
    {
        std::string_view Name;
        SlabLayout Layout;
    };
    const StaticArray<SlabCase, 3> slabCases{{
        {"thin_backlit", { .ThicknessWorld = THIN_SLAB_WORLD, .IsBacklit = true }},
        {"thick_front_lit", { .ThicknessWorld = THICK_SLAB_WORLD }},
        {"thin_disconnected", { .ThicknessWorld = THIN_SLAB_WORLD, .HasDisconnectedPiece = true }},
    }};
    for (usize index = 0; index < slabCases.GetSize(); ++index)
    {
        const SlabCase& slabCase = slabCases[index];
        StudyScene scene;
        BuildSlabScene(slabCase.Layout, scene);
        SlabLayout editedLayout = slabCase.Layout;
        editedLayout.HasOccluder = true;
        StudyScene edited;
        BuildSlabScene(editedLayout, edited);
        const StudyLight light = MakeSlabLight(slabCase.Layout.IsBacklit);
        const Array<StudyEntry> entries = MakeSlabEntries(scene);
        const ConfigurationResult result = RunConfiguration(scene, light, edited, light, entries, slabSettings);
        ReportConfiguration(slabCase.Name, result);
        CheckUnbiased(result);
        WriteConfiguration(writer, slabCase.Name, result);
        writer.Raw(",");
    }
    StudyScene bust;
    StudyLight key;
    BuildBustScene(bust, key);
    WARN("bust: " << bust.Data.Triangles.GetSize() << " triangles, key light travels (" << key.TravelWorld.X << ", "
                  << key.TravelWorld.Y << ", " << key.TravelWorld.Z << ")");
    const StudyLight turned = TurnLight(key, BUST_EDIT_TURN);
    // Front-lit, the camera looks along the key light; backlit, against it.
    const StaticArray<math::Vector3, 2> views{key.TravelWorld, -key.TravelWorld};
    const StaticArray<std::string_view, 2> viewNames{"bust_front_lit", "bust_backlit"};
    for (usize view = 0; view < views.GetSize(); ++view)
    {
        const Array<StudyEntry> entries = MakeBustEntries(bust, views[view], BUST_COLUMNS);
        const ConfigurationResult result = RunConfiguration(bust, key, bust, turned, entries, bustSettings);
        ReportConfiguration(viewNames[view], result);
        CheckUnbiased(result);
        WriteConfiguration(writer, viewNames[view], result);
        writer.Raw(view + 1 < views.GetSize() ? "," : "");
    }
    // The bust's pixel pitch, against its largest scattering distance.
    const float64 bustPitchWorld =
        2 * static_cast<float64>(GetBoundingSphere(bust).RadiusWorld) / static_cast<float64>(BUST_COLUMNS);
    WARN("bust pixel pitch " << bustPitchWorld << " m");
    writer.Raw("},");
    WriteField(writer, "bust_pixel_pitch_world", bustPitchWorld);
    writer.Raw("}");
    std::span<const uint8> output;
    REQUIRE(writer.Finish(output) == parsing::ParseStatus::Ok);
    const char* pathOrNull = std::getenv("LUDUS_SKIN_EXIT_REUSE_EVIDENCE");
    if (pathOrNull != nullptr)
    {
        std::FILE* fileOrNull = std::fopen(pathOrNull, "wb");
        REQUIRE(fileOrNull != nullptr);
        CHECK(std::fwrite(output.data(), 1, output.size(), fileOrNull) == output.size());
        CHECK(std::fclose(fileOrNull) == 0);
    }
}
