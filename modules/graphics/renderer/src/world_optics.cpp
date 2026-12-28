#include <ludus/graphics/renderer/world_optics.hpp>

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
bool MatchesGeneration(const RenderGraphSceneDescription& scene, OpticalIdentity identity) noexcept
{
    return identity.SourceId != 0 && identity.SourceGeneration != 0 &&
           scene.SourceGeneration == identity.SourceGeneration;
}

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

bool IsRigid(const math::Affine3& frame) noexcept
{
    // Allow accumulated binary32 rotation roundoff, including a reflected X after Flip Covered Side.
    constexpr float32 TOLERANCE = 1e-5F;
    for (const math::Vector3 axis : frame.Columns)
    {
        if (math::Abs(math::Dot(axis, axis) - 1) > TOLERANCE)
        {
            return false;
        }
    }
    return math::Abs(math::Dot(frame.Columns[0], frame.Columns[1])) <= TOLERANCE &&
           math::Abs(math::Dot(frame.Columns[1], frame.Columns[2])) <= TOLERANCE &&
           math::Abs(math::Dot(frame.Columns[2], frame.Columns[0])) <= TOLERANCE;
}
} // namespace

bool TryGetWorldKnifeEdge(const RenderGraphSceneDescription& scene,
                          OpticalIdentity identity,
                          WorldKnifeEdge& outEdge) noexcept
{
    const BorrowedView<const AnalyticSurface> surfaces = scene.Inputs.AnalyticSurfaces;
    if (MatchesGeneration(scene, identity) == false || surfaces.IsValid() == false ||
        surfaces.GetSize() > MAX_ANALYTIC_SURFACES)
    {
        return false;
    }
    WorldKnifeEdge edge;
    for (usize index = 0; index < surfaces.GetSize(); ++index)
    {
        const AnalyticSurface& surface = surfaces[index];
        if (surface.SourceId != identity.SourceId)
        {
            continue;
        }
        const math::Affine3& frame = surface.ShapeToWorld;
        if (edge.Index != INVALID_ANALYTIC_SURFACE || surface.Kind != AnalyticSurfaceKind::HalfPlane ||
            IsAnalyticSurfaceValid(surface) == false || IsRigid(frame) == false)
        {
            return false;
        }
        edge.Owner = identity;
        edge.Index = static_cast<uint32>(index);
        edge.OriginWorld = frame.Translation;
        if (math::TryNormalize(frame.Columns[1], edge.DirectionWorld) != math::MathStatus::Success ||
            math::TryNormalize(frame.Columns[0] -
                                   edge.DirectionWorld * math::Dot(frame.Columns[0], edge.DirectionWorld),
                               edge.CoveredDirectionWorld) != math::MathStatus::Success ||
            math::TryNormalize(frame.Columns[2], edge.NormalWorld) != math::MathStatus::Success)
        {
            return false;
        }
    }
    if (edge.Index == INVALID_ANALYTIC_SURFACE)
    {
        return false;
    }
    outEdge = edge;
    return true;
}

bool TryGetWorldSensorPlane(const RenderGraphSceneDescription& scene,
                            OpticalIdentity identity,
                            VirtualDetector& outPlane) noexcept
{
    const VirtualDetector* planeOrNull = scene.Inputs.DetectorOrNull;
    if (MatchesGeneration(scene, identity) == false || planeOrNull == nullptr ||
        planeOrNull->SourceId != identity.SourceId ||
        ValidateVirtualDetector(*planeOrNull) != VirtualDetectorError::None)
    {
        return false;
    }
    outPlane = *planeOrNull;
    return true;
}

bool TryGetWorldPointSource(const RenderGraphSceneDescription& scene,
                            OpticalIdentity identity,
                            DirectLight& outSource) noexcept
{
    const SceneShaderInputs& inputs = scene.Inputs;
    if (MatchesGeneration(scene, identity) == false || inputs.Lights.IsValid() == false)
    {
        return false;
    }
    SceneShaderInputs lighting;
    lighting.Lights = inputs.Lights;
    const VirtualDetectorSource source = ResolveVirtualDetectorSource(lighting);
    if (source.Status != VirtualDetectorStatus::Measured || source.LightId != identity.SourceId ||
        source.IsPlaneWave == true)
    {
        return false;
    }
    const DirectLight* matchOrNull = nullptr;
    for (const DirectLight& light : inputs.Lights)
    {
        if (light.SourceId == identity.SourceId)
        {
            if (matchOrNull != nullptr || math::IsFinite(light.Position) == false ||
                math::IsFinite(light.WavelengthWorld) == false || light.WavelengthWorld < 0)
            {
                return false;
            }
            matchOrNull = &light;
        }
    }
    if (matchOrNull == nullptr)
    {
        return false;
    }
    outSource = *matchOrNull;
    return true;
}

bool TryTestWorldEdgeLeg(const RenderGraphSceneDescription& scene,
                         const WorldKnifeEdge& edge,
                         float64 alongWorld,
                         math::Vector3d otherWorld,
                         bool& outIsBlocked) noexcept
{
    WorldKnifeEdge current;
    if (TryGetWorldKnifeEdge(scene, edge.Owner, current) == false || current.Index != edge.Index ||
        current.OriginWorld != edge.OriginWorld || current.DirectionWorld != edge.DirectionWorld ||
        current.CoveredDirectionWorld != edge.CoveredDirectionWorld || current.NormalWorld != edge.NormalWorld)
    {
        return false;
    }
    const math::Vector3d startWorld = Widen(current.OriginWorld) + Widen(current.DirectionWorld) * alongWorld;
    const math::Vector3d deltaWorld = otherWorld - startWorld;
    const float64 lengthWorld = math::Length(deltaWorld);
    if (math::IsFinite(lengthWorld) == false || lengthWorld <= 0 ||
        math::Dot(deltaWorld, Widen(current.NormalWorld)) == 0)
    {
        return false;
    }
    const BorrowedView<const AnalyticSurface> surfaces = scene.Inputs.AnalyticSurfaces;
    bool isBlocked = false;
    for (usize index = 0; index < surfaces.GetSize(); ++index)
    {
        if (index == current.Index)
        {
            continue;
        }
        if (IsAnalyticSurfaceValid(surfaces[index]) == false)
        {
            return false;
        }
        AnalyticSurfaceHit hit;
        if (TryTraceAnalyticSurfaces({&surfaces[index], 1},
                                     startWorld,
                                     deltaWorld * (1 / lengthWorld),
                                     0,
                                     lengthWorld,
                                     hit) == true)
        {
            isBlocked = true;
        }
    }
    outIsBlocked = isBlocked;
    return true;
}
} // namespace ludus::graphics::renderer
