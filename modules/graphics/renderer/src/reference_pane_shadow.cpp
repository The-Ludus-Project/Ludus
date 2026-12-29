#include "internal/reference_pane_shadow.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>

#include "internal/reference_dielectric.h"

// Straight-line shadow segments through clear thin panes. No BSDF-sampled path reaches a delta light (a directional,
// point, spot or analytic area light), and a specular vertex skips next-event estimation, so opaque shadow rays lose
// all of that light behind glass. A thin slab transmits without deviation, which makes the straight segment the only
// path that crosses it unreflected: its transmittance multiplies the light sample, and no estimator covers the path a
// second time. Emissive triangles and the environment keep opaque shadow rays, because a specular continuation already
// reaches them with full weight.
//
// Thanks to Guillaume Loubet, Tizian Zeltner, Nicolas Holzschuch and Wenzel Jakob, "Slope-Space Integrals for Specular
// Next Event Estimation", ACM Transactions on Graphics 39(6), 2020, https://rgl.epfl.ch/publications/Loubet2020Slope ,
// which connects receivers to lights through specular interfaces. Ludus adopts the goal of connecting through glass;
// the undeviated pane is a Ludus special case, not a method of the paper, and solid glass, whose connections the paper
// solves, stays opaque here. It also departs from pbrt-v4, whose shadow rays stop at every surface.
// shaders/renderer_reference_transport.luslh holds the GPU twin, TryTraceShadow.
namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace math = foundation::math;
namespace format = content::scene_format;
namespace
{
// Barycentric rounding that PrepareReferenceVertex admits too.
constexpr float32 BARYCENTRIC_TOLERANCE = 1e-5F;

bool IsHitValid(const ReferenceSceneData& scene, const rhi::RayInput& ray, const rhi::RayResult& hit) noexcept
{
    return hit.Hit == 1 && hit.Instance < scene.InstanceCount &&
           hit.Primitive < scene.Instances[hit.Instance].TriangleCount && math::IsFinite(hit.Distance) == true &&
           math::IsFinite(hit.U) == true && math::IsFinite(hit.V) == true && hit.Distance >= ray.MinDistance &&
           hit.Distance <= ray.MaxDistance && hit.U >= -BARYCENTRIC_TOLERANCE && hit.V >= -BARYCENTRIC_TOLERANCE &&
           hit.U + hit.V <= 1 + BARYCENTRIC_TOLERANCE;
}
// The pane's shading normal on the side of viewWorld, as PrepareReferenceSurface shades a camera path's hit. False for
// an invalid surface-map texel.
bool TryPreparePaneNormal(const ReferenceInstance& instance,
                          const ReferenceTriangle& triangle,
                          math::Vector2 barycentric,
                          math::Vector3 viewWorld,
                          math::Vector3& outNormalWorld) noexcept
{
    const ReferenceSurfaceData& surface = *instance.Surface;
    const float32 u = barycentric.X;
    const float32 v = barycentric.Y;
    const math::Vector3 geometricNormalWorld = OrientReferenceGeometricNormal(triangle, u, v);
    math::Vector3 normalWorld = geometricNormalWorld;
    static_cast<void>(math::TryNormalize(InterpolateReferenceShadingNormal(triangle, u, v), normalWorld));
    if (surface.HasSurfaceMap == true)
    {
        SurfaceParameters parameters;
        if (DecodeSurfaceParameters(SampleReferenceSurfaceMap(instance, InterpolateReferenceUv(triangle, u, v)),
                                    surface.Bsdf.Metallic,
                                    surface.Bsdf.Roughness,
                                    surface.NormalScale,
                                    parameters) != rhi::RasterStatus::Ready)
        {
            return false;
        }
        normalWorld = ApplyReferenceNormal(triangle, surface, normalWorld, parameters.NormalTangent, u, v);
    }
    outNormalWorld = math::Dot(geometricNormalWorld, viewWorld) < 0 ? -normalWorld : normalWorld;
    return true;
}
// `hit` of a later query in the walk, with its distance measured along the whole shadow segment.
rhi::RayResult MeasureFromShadowOrigin(const ReferenceSceneData& scene,
                                       const rhi::RayInput& shadow,
                                       const rhi::RayResult& hit) noexcept
{
    const ReferenceTriangle& triangle = scene.Triangles[scene.Instances[hit.Instance].FirstTriangle + hit.Primitive];
    rhi::RayResult measured = hit;
    measured.Distance = math::Dot(InterpolateReferencePosition(triangle, hit.U, hit.V) - ReferenceOrigin(shadow),
                                  ReferenceDirection(shadow));
    return measured;
}
} // namespace

bool HasReferenceDielectric(const ReferenceSceneData& scene) noexcept
{
    for (usize i = 0; i < scene.InstanceCount; ++i)
    {
        const ReferenceSurfaceData* surfaceOrNull = scene.Instances[i].Surface;
        if (surfaceOrNull != nullptr && IsReferenceDielectric(surfaceOrNull->Bsdf.Scattering.Model) == true)
        {
            return true;
        }
    }
    return false;
}
ReferencePaneWalk
BeginReferencePaneWalk(const rhi::RayInput& shadow, math::Vector3 endWorld, bool hasFiniteEndpoint) noexcept
{
    ReferencePaneWalk walk;
    walk.Ray = shadow;
    walk.Ray.VisibilityOnly = 0;
    walk.EndWorld = endWorld;
    walk.HasFiniteEndpoint = hasFiniteEndpoint;
    return walk;
}
ReferencePaneStep AdvanceReferencePaneWalk(const ReferenceSceneData& scene,
                                           const rhi::RayResult& hit,
                                           ReferencePaneWalk& inoutWalk) noexcept
{
    if (hit.Hit == 0)
    {
        return inoutWalk.HasSolidGlass == true ? ReferencePaneStep::BlockedByGlass : ReferencePaneStep::Reached;
    }
    if (IsHitValid(scene, inoutWalk.Ray, hit) == false)
    {
        return ReferencePaneStep::Failed;
    }
    const ReferenceInstance& instance = scene.Instances[hit.Instance];
    const ReferenceBsdf& bsdf = instance.Surface->Bsdf;
    if (IsReferenceDielectric(bsdf.Scattering.Model) == false)
    {
        return ReferencePaneStep::Blocked;
    }
    if (inoutWalk.InterfaceCount == LUDUS_REFERENCE_MAX_SHADOW_INTERFACES)
    {
        return ReferencePaneStep::BlockedByGlass;
    }
    const ReferenceTriangle& triangle = scene.Triangles[instance.FirstTriangle + hit.Primitive];
    const math::Vector3 directionWorld = ReferenceDirection(inoutWalk.Ray);
    float32 transmittance = 1;
    if (bsdf.Scattering.Model == format::MaterialModel::ThinDielectric)
    {
        math::Vector3 normalWorld;
        if (TryPreparePaneNormal(instance, triangle, {hit.U, hit.V}, -directionWorld, normalWorld) == false)
        {
            return ReferencePaneStep::Failed;
        }
        // SampleDielectric scatters nothing on the far side of the shading normal.
        const float32 cosine = math::Dot(normalWorld, -directionWorld);
        if (cosine <= 0)
        {
            return ReferencePaneStep::Blocked;
        }
        transmittance = 1 - ComputeThinDielectricReflectance(cosine, GetReferenceDielectricIndex(bsdf));
    }
    math::Vector3 originWorld;
    if (math::TryOffsetRayOrigin({InterpolateReferencePosition(triangle, hit.U, hit.V),
                                  triangle.Error,
                                  triangle.GeometricNormal,
                                  directionWorld},
                                 originWorld) != math::MathStatus::Success)
    {
        return ReferencePaneStep::Failed;
    }
    // A finite light keeps its exact endpoint, excluded by one representable step as on the first query.
    math::Vector3 nextDirectionWorld = directionWorld;
    float32 distance = inoutWalk.Ray.MaxDistance - hit.Distance;
    if (inoutWalk.HasFiniteEndpoint == true)
    {
        const math::Vector3 deltaWorld = inoutWalk.EndWorld - originWorld;
        const float32 length = math::Length(deltaWorld);
        // The offset passed a light that lies on the pane.
        distance = math::Dot(deltaWorld, directionWorld) > 0 ? math::NextFloatDown(length) : 0;
        nextDirectionWorld = distance > 0 ? deltaWorld / length : directionWorld;
    }
    inoutWalk.Transmittance *= transmittance;
    inoutWalk.HasSolidGlass =
        inoutWalk.HasSolidGlass == true || bsdf.Scattering.Model == format::MaterialModel::Dielectric;
    ++inoutWalk.InterfaceCount;
    if (distance <= 0)
    {
        return inoutWalk.HasSolidGlass == true ? ReferencePaneStep::BlockedByGlass : ReferencePaneStep::Reached;
    }
    inoutWalk.Ray = ReferenceRay(originWorld, nextDirectionWorld, distance);
    inoutWalk.Ray.ExcludedInstancePlusOne = triangle.Instance + 1;
    inoutWalk.Ray.ExcludedPrimitive = triangle.Primitive;
    return ReferencePaneStep::Continue;
}
void FinishReferencePaneWalk(ReferencePaneStep step,
                             uint32 shadow,
                             ReferenceCaptureInfo& inoutInfo,
                             ReferencePath& inoutPath) noexcept
{
    inoutPath.ShadowTransmittances[shadow] =
        step == ReferencePaneStep::Reached ? inoutPath.PaneWalks[shadow].Transmittance : 0;
    if (step == ReferencePaneStep::BlockedByGlass && inoutPath.HasGlassBlockedLight == false)
    {
        inoutPath.HasGlassBlockedLight = true;
        ++inoutInfo.GlassBlockedLightSamples;
    }
}
rhi::RasterStatus TraceReferenceShadow(const ReferenceSceneData& scene,
                                       uint32 shadow,
                                       ReferenceCaptureInfo& inoutInfo,
                                       ReferencePath& inoutPath,
                                       rhi::RayResult& outVisibility) noexcept
{
    const rhi::RasterStatus status = TraceReferenceOracle(scene, inoutPath.Shadows[shadow], outVisibility);
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    inoutPath.ShadowTransmittances[shadow] = outVisibility.Hit == 0 ? 1.0F : 0.0F;
    if (outVisibility.Hit == 0 || inoutPath.CanCrossPanes[shadow] == false)
    {
        return rhi::RasterStatus::Ready;
    }
    const ReferencePaneWalk& walk = inoutPath.PaneWalks[shadow];
    ReferencePaneStep step = ReferencePaneStep::Continue;
    rhi::RayResult hit;
    rhi::RayResult solidGlassHit;
    while (step == ReferencePaneStep::Continue)
    {
        const bool isGlassKnown = walk.HasSolidGlass;
        const rhi::RasterStatus traced = TraceReferenceOracle(scene, walk.Ray, hit);
        if (traced != rhi::RasterStatus::Ready)
        {
            return traced;
        }
        step = AdvanceReferencePaneWalk(scene, hit, inoutPath.PaneWalks[shadow]);
        if (isGlassKnown == false && walk.HasSolidGlass == true)
        {
            solidGlassHit = hit;
        }
    }
    if (step == ReferencePaneStep::Failed)
    {
        return rhi::RasterStatus::Failed;
    }
    FinishReferencePaneWalk(step, shadow, inoutInfo, inoutPath);
    // The first query is an any-hit query, which can report a crossed pane.
    if (step == ReferencePaneStep::Reached)
    {
        outVisibility = {};
    }
    else
    {
        const bool isSolidGlassBlocker = step == ReferencePaneStep::BlockedByGlass && walk.HasSolidGlass == true;
        outVisibility = MeasureFromShadowOrigin(scene,
                                                inoutPath.Shadows[shadow],
                                                isSolidGlassBlocker == true ? solidGlassHit : hit);
    }
    return rhi::RasterStatus::Ready;
}
} // namespace ludus::graphics::renderer::internal
