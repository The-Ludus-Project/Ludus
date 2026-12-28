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

OpticalSliceDraw MakeDraw(OpticalIntegration method, uint32 index) noexcept
{
    if (method == OpticalIntegration::Slice)
    {
        return DrawOpticalSlice({ .Index = index });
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
        point = {SampleCoordinate({ .Index = index }, UNIFORM_X), SampleCoordinate({ .Index = index }, UNIFORM_Y)};
    }
    OpticalSliceDraw draw;
    draw.Status = OpticalSliceStatus::Sample;
    draw.OffsetWorld = {(2 * point.X - 1) * HALF_WIDTH, (point.Y - 0.5) * HEIGHT};
    draw.Density = 1 / AREA;
    return draw;
}
} // namespace

OpticalSliceStatus ValidateOpticalSlice(const SceneShaderInputs& inputs) noexcept
{
    if (inputs.DetectorOrNull == nullptr ||
        ValidateVirtualDetector(*inputs.DetectorOrNull) != VirtualDetectorError::None ||
        inputs.Lights.IsValid() == false || inputs.AnalyticSurfaces.IsValid() == false)
    {
        return OpticalSliceStatus::UnsupportedDomain;
    }
    const VirtualDetectorSource source = ResolveVirtualDetectorSource(inputs);
    const VirtualDetector& detector = *inputs.DetectorOrNull;
    const math::Vector3 center = source.PositionOrDirectionWorld;
    if (source.Status != VirtualDetectorStatus::Measured || source.IsPlaneWave == true || source.LightId == 0 ||
        math::IsFinite(center) == false || center.X != 0 || math::Abs(center.Y) > MAX_VIRTUAL_DETECTOR_COORDINATE ||
        center.Z <= 0 || detector.CenterWorld.X != 0 || detector.CenterWorld.Z >= 0 || detector.FootprintSamples != 1)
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

Status MeasureOpticalPower(const RenderGraphSceneDescription& scene,
                           usize byteBudget,
                           OpticalIntegration method,
                           OpticalPower& outPower) noexcept
{
    if (ValidateOpticalSlice(scene.Inputs) != OpticalSliceStatus::Sample ||
        (method != OpticalIntegration::Midpoint && method != OpticalIntegration::Slice &&
         method != OpticalIntegration::Uniform))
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
        .Source = ResolveVirtualDetectorSource(scene.Inputs),
    };
    const math::Vector3 center = bench.Detector.CenterWorld;
    const math::Vector3d receiverWorld{static_cast<float64>(center.X),
                                       static_cast<float64>(center.Y),
                                       static_cast<float64>(center.Z)};
    const float32 sourceYWorld = bench.Source.PositionOrDirectionWorld.Y;
    OpticalPower result;
    for (uint32 index = 0; index < LUDUS_SLICE_DRAWS; ++index)
    {
        const OpticalSliceDraw draw = MakeDraw(method, index);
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
