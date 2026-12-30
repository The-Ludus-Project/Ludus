#include <ludus/graphics/renderer/optical_slice.hpp>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

#include "internal/render_graph_ray_scene.h"
#include "internal/virtual_detector.h"

// Thanks to Shlomi Steinberg, "Slice Sampling: Importance sampling with an auxiliary map" (draft), sections 2-4,
// for retaining no-root seeds and weighting branches by their seed Jacobian. Here the auxiliary variable is the
// normalized unsigned screen crossing. Both roots have the same Jacobian. See the render graph authoring guide.
namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
using Status = rhi::RasterStatus;
constexpr float64 HALF_WIDTH = LUDUS_SLICE_HALF_WIDTH_WORLD;
constexpr float64 HEIGHT = LUDUS_SLICE_HEIGHT_WORLD;
constexpr float64 AREA = 2 * HALF_WIDTH * HEIGHT;
constexpr float64 FOLD_CURVATURE = 0.25;
constexpr float64 RADIUS_TOLERANCE = 1e-9;
constexpr float32 AXIS_TOLERANCE = 1e-6F;
constexpr uint32 GRID_SIDE = LUDUS_SLICE_GRID_SIDE;
static_assert(GRID_SIDE * GRID_SIDE == LUDUS_SLICE_DRAWS);

float64 SampleCoordinate(OpticalSliceSeed seed, uint16 dimension) noexcept
{
    return static_cast<float64>(math::SampleFloat01({seed.Key}, {0, seed.Index, dimension}));
}

OpticalSliceDraw MakeDraw(OpticalIntegration method, uint32 index, uint32 key) noexcept
{
    if (method == OpticalIntegration::Slice)
    {
        return DrawOpticalSlice({key, index});
    }
    math::Vector2d point;
    if (method == OpticalIntegration::Midpoint)
    {
        const uint32 row = index / GRID_SIDE;
        point = {(index % GRID_SIDE + 0.5) / GRID_SIDE, (row + 0.5) / GRID_SIDE};
    }
    else
    {
        // Disjoint dimensions from the slice proposal.
        constexpr uint16 UNIFORM_X = LUDUS_SLICE_UNIFORM_X;
        constexpr uint16 UNIFORM_Y = LUDUS_SLICE_UNIFORM_Y;
        point = {SampleCoordinate({key, index}, UNIFORM_X), SampleCoordinate({key, index}, UNIFORM_Y)};
    }
    OpticalSliceDraw draw;
    draw.Status = OpticalSliceStatus::Sample;
    draw.OffsetWorld = {(2 * point.X - 1) * HALF_WIDTH, (point.Y - 0.5) * HEIGHT};
    draw.Density = 1 / AREA;
    return draw;
}
bool IsSliceDomainValid(const SceneShaderInputs& inputs) noexcept
{
    if (inputs.DetectorOrNull == nullptr ||
        ValidateVirtualDetector(*inputs.DetectorOrNull) != VirtualDetectorError::None ||
        inputs.Lights.IsValid() == false || inputs.AnalyticSurfaces.IsValid() == false)
    {
        return false;
    }
    const VirtualDetectorSource source = ResolveVirtualDetectorSource(inputs);
    const VirtualDetector& detector = *inputs.DetectorOrNull;
    const math::Vector3 center = source.PositionOrDirectionWorld;
    if (source.Status != VirtualDetectorStatus::Measured || source.IsPlaneWave == true || source.LightId == 0 ||
        math::IsFinite(center) == false || center.X != 0 || math::Abs(center.Y) > MAX_VIRTUAL_DETECTOR_COORDINATE ||
        center.Z <= 0 || detector.CenterWorld.X != 0 || detector.CenterWorld.Z >= 0 || detector.FootprintSamples != 1)
    {
        return false;
    }
    return true;
}

using Admission = OpticalBoundaryStatus;
struct Connection final
{
    VirtualDetectorSource Source{};
    internal::UtdEdge Edge{};
};

Admission
BindSegment(const RenderGraphSceneDescription& scene, OpticalIdentity owner, Connection& inoutConnection) noexcept
{
    if (scene.Items.GetSize() != 1 || scene.Items[0].SourceId != owner.SourceId ||
        scene.Items[0].IsIntentionallyExcluded == true)
    {
        return Admission::MissingOwner;
    }
    const RenderGraphItem& item = scene.Items[0];
    if (scene.Inputs.AnalyticSurfaces.IsEmpty() == false || item.Coverage != RenderGraphMaterial::Opaque ||
        item.MeshIndex >= scene.Meshes.GetSize() || scene.Meshes[item.MeshIndex].Layout != RenderGraphLayout::Static)
    {
        return Admission::MissingMapping;
    }
    const MeshDescription& mesh = scene.Meshes[item.MeshIndex].Geometry;
    constexpr usize CORNERS = 3;
    if (mesh.IndexCount != CORNERS || mesh.Indices == nullptr || mesh.Positions == nullptr)
    {
        return Admission::MissingMapping;
    }
    math::Vector3d lowerWorld{};
    math::Vector3d upperWorld{};
    math::Vector3d oppositeWorld{};
    usize aligned = 0;
    for (usize corner = 0; corner < CORNERS; ++corner)
    {
        const uint32 vertex = mesh.Indices[corner];
        if (vertex >= mesh.VertexCount)
        {
            return Admission::InvalidScene;
        }
        const math::Vector3 positionWorld = math::TransformPoint(item.MeshToWorld, mesh.Positions[vertex]);
        if (math::IsFinite(positionWorld) == false || positionWorld.Z != 0)
        {
            return Admission::MissingMapping;
        }
        const math::Vector3d pointWorld{static_cast<float64>(positionWorld.X),
                                        static_cast<float64>(positionWorld.Y),
                                        0};
        if (pointWorld.X != 0)
        {
            oppositeWorld = pointWorld;
        }
        else if (aligned++ == 0)
        {
            lowerWorld = pointWorld;
        }
        else if (pointWorld.Y < lowerWorld.Y)
        {
            upperWorld = lowerWorld;
            lowerWorld = pointWorld;
        }
        else
        {
            upperWorld = pointWorld;
        }
    }
    if (aligned != 2 ||
        internal::TryMakeUtdEdge(lowerWorld, upperWorld, oppositeWorld, {}, 1, inoutConnection.Edge) == false)
    {
        return Admission::MissingMapping;
    }
    // The stationary height is a convex combination of the two heights, weighted by transverse distances.
    // Its extrema occur at the source's top or bottom and either zero or maximum transverse offset.
    const math::Vector3 light = inoutConnection.Source.PositionOrDirectionWorld;
    const math::Vector3 receiver = scene.Inputs.DetectorOrNull->CenterWorld;
    const float64 receiverDistance = -static_cast<float64>(receiver.Z);
    const float64 lightDistance = static_cast<float64>(light.Z);
    const float64 fraction = receiverDistance / (receiverDistance + lightDistance);
    const float64 alongFace = HALF_WIDTH * fraction / math::Abs(oppositeWorld.X);
    if (alongFace >= 1)
    {
        return Admission::OutsideSegment;
    }
    for (const float64 offset : {-HEIGHT * 0.5, HEIGHT * 0.5})
    {
        const float64 height = static_cast<float64>(light.Y) + offset;
        for (const float64 distance :
             {lightDistance, math::Sqrt(lightDistance * lightDistance + HALF_WIDTH * HALF_WIDTH)})
        {
            const float64 stationary = (height * receiverDistance + static_cast<float64>(receiver.Y) * distance) /
                                       (receiverDistance + distance);
            if (stationary == lowerWorld.Y || stationary == upperWorld.Y)
            {
                return Admission::UnsupportedTip;
            }
            if (stationary < lowerWorld.Y || stationary > upperWorld.Y)
            {
                return Admission::OutsideSegment;
            }
        }
        // The opaque part of every straight crossing must also lie strictly inside this triangle.
        const float64 crossing = height * fraction + static_cast<float64>(receiver.Y) * (1 - fraction);
        if (crossing <= lowerWorld.Y * (1 - alongFace) + oppositeWorld.Y * alongFace ||
            crossing >= upperWorld.Y * (1 - alongFace) + oppositeWorld.Y * alongFace)
        {
            return Admission::OutsideSegment;
        }
    }
    return Admission::Ready;
}

Admission
BindBoundary(const RenderGraphSceneDescription& scene, OpticalBoundary boundary, Connection& outConnection) noexcept
{
    const SceneShaderInputs& inputs = scene.Inputs;
    if (boundary.Model == OpticalBoundaryModel::FiniteTip)
    {
        return Admission::UnsupportedTip;
    }
    if (boundary.Owner.SourceId == 0 || boundary.Owner.SourceGeneration == 0 ||
        boundary.Owner.SourceGeneration != scene.SourceGeneration)
    {
        return Admission::MissingOwner;
    }
    if (inputs.Fields.IsValid() == false || inputs.Fields.GetSize() > MAX_BOUNDED_FIELDS ||
        scene.Meshes.IsValid() == false || scene.Items.IsValid() == false || inputs.DetectorOrNull == nullptr ||
        inputs.DetectorOrNull->Geometry != VirtualDetectorGeometry::BlockOnly)
    {
        return Admission::InvalidScene;
    }
    for (const BoundedField& field : inputs.Fields)
    {
        if (IsBoundedFieldValid(field) == false)
        {
            return Admission::InvalidScene;
        }
        if (field.IsBoundaryExcluded == false)
        {
            return Admission::MissingFieldBoundary;
        }
    }
    // Only source resolution uses the built-in detector's restricted view. Every visibility query keeps Fields.
    SceneShaderInputs lighting = inputs;
    lighting.Fields = {};
    if (IsSliceDomainValid(lighting) == false)
    {
        return Admission::InvalidScene;
    }
    outConnection.Source = ResolveVirtualDetectorSource(lighting);
    if (boundary.Model == OpticalBoundaryModel::MeshSegment)
    {
        return BindSegment(scene, boundary.Owner, outConnection);
    }
    if (boundary.Model != OpticalBoundaryModel::AnalyticLine)
    {
        return Admission::MissingMapping;
    }
    WorldKnifeEdge line;
    if (TryGetWorldKnifeEdge(scene, boundary.Owner, line) == false)
    {
        return Admission::MissingOwner;
    }
    return ValidateOpticalSlice(lighting) == OpticalSliceStatus::Sample ? Admission::Ready : Admission::MissingMapping;
}
} // namespace

OpticalBoundaryStatus ValidateOpticalBoundary(const RenderGraphSceneDescription& scene,
                                              OpticalBoundary boundary) noexcept
{
    Connection connection;
    return BindBoundary(scene, boundary, connection);
}

std::string_view DescribeOpticalBoundary(OpticalBoundaryStatus status) noexcept
{
    switch (status)
    {
        case Admission::Ready:
            return {};
        case Admission::MissingFieldBoundary:
            return "Bench / Optical / Connections -> boundary -> Field -> enumerate edges. Bind a compatible feature "
                   "model or explicitly exclude Field from boundary candidates only. Keep Field blocking both legs.";
        case Admission::MissingOwner:
            return "Choose a unique active edge owner from the current World generation.";
        case Admission::MissingMapping:
            return "Bind the aligned analytic half-plane or a single opaque triangle with an aligned exterior edge.";
        case Admission::OutsideSegment:
            return "Connection support extends beyond the segment or face. Move the source or enlarge the screen.";
        case Admission::UnsupportedTip:
            return "Finite-tip diffraction is unsupported. Keep every stationary point strictly inside the segment.";
        case Admission::InvalidScene:
            return "Use a valid point source, aligned detector and block-only geometry.";
    }
    return "Unknown optical boundary status.";
}

OpticalSliceStatus ValidateOpticalSlice(const SceneShaderInputs& inputs) noexcept
{
    if (IsSliceDomainValid(inputs) == false)
    {
        return OpticalSliceStatus::UnsupportedDomain;
    }
    if (inputs.AnalyticSurfaces.GetSize() != 1 || inputs.AnalyticSurfaces[0].Kind != AnalyticSurfaceKind::HalfPlane ||
        IsAnalyticSurfaceValid(inputs.AnalyticSurfaces[0]) == false)
    {
        return OpticalSliceStatus::MissingMapping;
    }
    const math::Affine3& frame = inputs.AnalyticSurfaces[0].ShapeToWorld;
    math::Vector3 tangent;
    if (frame.Translation.X != 0 || frame.Translation.Z != 0 || frame.Columns[0].Z != 0 ||
        math::TryNormalize(frame.Columns[1], tangent) != math::MathStatus::Success ||
        math::Abs(tangent.X) > AXIS_TOLERANCE || tangent.Z != 0)
    {
        return OpticalSliceStatus::MissingMapping;
    }
    return OpticalSliceStatus::Sample;
}

OpticalSliceDraw DrawOpticalSlice(OpticalSliceSeed seed, uint32 iterationLimit) noexcept
{
    OpticalSliceDraw draw;
    draw.CrossingSeed = SampleCoordinate(seed, 0);
    draw.HeightSeed = SampleCoordinate(seed, 1);
    if (draw.CrossingSeed >= LUDUS_SLICE_SEED_LIMIT)
    {
        draw.Status = OpticalSliceStatus::Null;
        return draw;
    }
    float64 lower = 0;
    float64 upper = 1;
    for (uint32 step = 0; step < iterationLimit && upper - lower > RADIUS_TOLERANCE; ++step)
    {
        const float64 radius = (lower + upper) * 0.5;
        if (radius * (1 - FOLD_CURVATURE * radius) < draw.CrossingSeed)
        {
            lower = radius;
        }
        else
        {
            upper = radius;
        }
    }
    if (upper - lower > RADIUS_TOLERANCE)
    {
        return draw;
    }
    const float64 radius = (lower + upper) * 0.5;
    draw.Status = OpticalSliceStatus::Sample;
    draw.RadiusWorld = radius * HALF_WIDTH;
    draw.BranchProbability = 0.5;
    draw.OffsetWorld = {SampleCoordinate(seed, 2) < draw.BranchProbability ? -draw.RadiusWorld : draw.RadiusWorld,
                        (draw.HeightSeed - 0.5) * HEIGHT};
    draw.Jacobian = (1 - 2 * FOLD_CURVATURE * radius) / (HALF_WIDTH * HEIGHT);
    draw.Density = draw.Jacobian * draw.BranchProbability;
    return draw;
}

float64 EvaluateOpticalSliceDensity(math::Vector2d offsetWorld) noexcept
{
    const float64 radius = math::Abs(offsetWorld.X) / HALF_WIDTH;
    if (math::IsFinite(offsetWorld) == false || radius > 1 || math::Abs(offsetWorld.Y) > HEIGHT * 0.5)
    {
        return 0;
    }
    return (1 - radius * 0.5) / AREA;
}

namespace
{
Status IntegrateConnection(const RenderGraphSceneDescription& scene,
                           usize byteBudget,
                           OpticalIntegration method,
                           uint32 key,
                           const Connection& connection,
                           OpticalPower& outPower) noexcept
{
    if (method != OpticalIntegration::Midpoint && method != OpticalIntegration::Slice &&
        method != OpticalIntegration::Uniform)
    {
        return Status::InvalidDescription;
    }
    core::UniquePtr<internal::ReferenceJob> job;
    Status status = internal::FreezeMaterialGraphRayScene(scene, {}, byteBudget, job);
    if (status == Status::Ready)
    {
        status = internal::BuildReferenceBvh(job->Scene);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    internal::DetectorScene bench =
    {
        .MeshesOrNull = &job->Scene,
        .Surfaces = scene.Inputs.AnalyticSurfaces,
        .Detector = *scene.Inputs.DetectorOrNull,
        .Source = connection.Source,
        .Fields = scene.Inputs.Fields,
        .SegmentOrNull = connection.Edge.FaceCount == 0 ? nullptr : &connection.Edge,
    };
    const math::Vector3 center = bench.Detector.CenterWorld;
    const math::Vector3d receiverWorld{static_cast<float64>(center.X),
                                       static_cast<float64>(center.Y),
                                       static_cast<float64>(center.Z)};
    const float32 sourceYWorld = bench.Source.PositionOrDirectionWorld.Y;
    OpticalPower result;
    for (uint32 index = 0; index < LUDUS_SLICE_DRAWS; ++index)
    {
        const OpticalSliceDraw draw = MakeDraw(method, index, key);
        if (draw.Status == OpticalSliceStatus::Null)
        {
            ++result.Nulls;
            continue;
        }
        if (draw.Status != OpticalSliceStatus::Sample || draw.Density <= 0)
        {
            return Status::InvalidDescription;
        }
        bench.Source.PositionOrDirectionWorld.X = static_cast<float32>(draw.OffsetWorld.X);
        bench.Source.PositionOrDirectionWorld.Y = sourceYWorld + static_cast<float32>(draw.OffsetWorld.Y);
        const internal::DetectorSample sample = internal::MeasureDetectorPoint(bench, receiverWorld);
        if (sample.Status != VirtualDetectorStatus::Measured)
        {
            return Status::InvalidDescription;
        }
        if (index == 0)
        {
            result.Probe = sample.Field;
        }
        const float64 weight = 1 / (AREA * draw.Density);
        const WaveField field = sample.Field;
        const WaveField edge = sample.DiffractedField;
        const float64 power = (field.Real * field.Real + field.Imaginary * field.Imaginary) * weight;
        result.Mean += power;
        result.SecondMoment += power * power;
        result.WithoutInterference +=
            ((sample.IsDirectVisible == true ? 1 : 0) + edge.Real * edge.Real + edge.Imaginary * edge.Imaginary) *
            weight;
    }
    result.Mean /= LUDUS_SLICE_DRAWS;
    result.SecondMoment /= LUDUS_SLICE_DRAWS;
    result.WithoutInterference /= LUDUS_SLICE_DRAWS;
    if (math::IsFinite(result.SecondMoment) == false || math::IsFinite(result.WithoutInterference) == false)
    {
        return Status::InvalidDescription;
    }
    outPower = result;
    return Status::Ready;
}

} // namespace

Status MeasureOpticalPower(const RenderGraphSceneDescription& scene,
                           usize byteBudget,
                           OpticalIntegration method,
                           OpticalPower& outPower) noexcept
{
    if (ValidateOpticalSlice(scene.Inputs) != OpticalSliceStatus::Sample)
    {
        return Status::InvalidDescription;
    }
    const Connection connection{ .Source = ResolveVirtualDetectorSource(scene.Inputs) };
    return IntegrateConnection(scene, byteBudget, method, LUDUS_SLICE_KEY, connection, outPower);
}

Status MeasureBoundaryPower(const RenderGraphSceneDescription& scene,
                            usize byteBudget,
                            OpticalBoundary boundary,
                            OpticalIntegration method,
                            uint32 key,
                            OpticalPower& outPower) noexcept
{
    Connection connection;
    if (BindBoundary(scene, boundary, connection) != Admission::Ready)
    {
        return Status::InvalidDescription;
    }
    return IntegrateConnection(scene, byteBudget, method, key, connection, outPower);
}

OpticalOwnership
CheckOpticalOwnership(const SceneShaderInputs& inputs, OpticalConnection connection, OpticalRoutes routes) noexcept
{
    if (ValidateOpticalSlice(inputs) != OpticalSliceStatus::Sample)
    {
        return OpticalOwnership::Unsupported;
    }
    if (routes.HasWave == true && (routes.HasNextEvent == true || routes.HasContinuation == true))
    {
        return OpticalOwnership::Overlap;
    }
    if (routes.HasWave == false && (routes.HasNextEvent == false || routes.HasContinuation == false))
    {
        return OpticalOwnership::Gap;
    }
    const bool isSelected = connection.Emitter == ResolveVirtualDetectorSource(inputs).LightId &&
                            connection.Receiver == inputs.DetectorOrNull->SourceId && connection.IsCenter == true &&
                            connection.IsDirect == true;
    if (routes.HasWave != isSelected)
    {
        return OpticalOwnership::WrongOwner;
    }
    return isSelected == true ? OpticalOwnership::IncompatibleUnits : OpticalOwnership::Camera;
}
} // namespace ludus::graphics::renderer
