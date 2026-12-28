// Installed Ludus::FoundationGeometry: prepare a path and track, build a
// Certified distance map and invert a distance, then bake frames, project a
// point and emit a ribbon sweep, and prepare a twisted patch and build a mesh
// with a Certified bound. Also cook, load and sample an authored cubic through
// the installed GeometryContent export. All checks use public headers.

#include <ludus/content/content.h>
#include <ludus/content/geometry_format/geometry_format.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/geometry/distance.hpp>
#include <ludus/foundation/geometry/frame.hpp>
#include <ludus/foundation/geometry/path.hpp>
#include <ludus/foundation/geometry/planar_contour.hpp>
#include <ludus/foundation/geometry/query.hpp>
#include <ludus/foundation/geometry/surface.hpp>
#include <ludus/foundation/geometry/sweep.hpp>
#include <ludus/foundation/geometry/tessellation.hpp>
#include <ludus/foundation/geometry/track.hpp>
#include <ludus/foundation/math/enclosure.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/geometry/content/geometry_content.h>

namespace
{
bool ExerciseCookedCubic(const ludus::foundation::geometry::ToleranceProfile& tolerance,
                         const ludus::foundation::geometry::WorkLimits& limits) noexcept
{
    using namespace ludus::foundation::geometry;
    using ludus::content::Status;
    using ludus::content::geometry_format::GeometryKindTag;
    using ludus::foundation::uint8;
    using ludus::foundation::core::Array;
    using ludus::foundation::math::Vector3;
    using ludus::geometry::content::AuthoredSpan;
    using ludus::geometry::content::CookGeometry;
    using ludus::geometry::content::GeometryDiagnosticReport;
    using ludus::geometry::content::GeometryLoad;
    using ludus::geometry::content::GeometrySource;
    using ludus::geometry::content::LoadGeometry;

    // Thanks to Bekwnn Dev, The Artful Shape of Functions, example 2, for the
    // noncollinear control points. The fixture checks the cooked SDK path.
    // https://bekwnn.github.io/blog/2017/09/14/the-artful-shape-of-functions.html#example-2-bezier-curve
    const AuthoredSpan span
    {
        .AuthorId = 1,
        .Control = {{{1, 0, 0}, {0, 3, 0}, {4, 6, 0}, {4, 0, 0}}},
    };
    GeometrySource source;
    source.Tolerance = tolerance;
    source.Limits = limits;
    if (source.Spans.TryAdd(span) == false)
    {
        return false;
    }

    Array<uint8> blob;
    GeometryDiagnosticReport diagnostic;
    GeometryLoad load;
    if (CookGeometry(source, blob, diagnostic) != Status::Ok ||
        LoadGeometry({blob.GetData(), blob.GetSize()}, limits, load, diagnostic) != Status::Ok ||
        load.Kind != GeometryKindTag::Path)
    {
        return false;
    }

    const PathView path = load.Path.GetView();
    Vector3 start;
    Vector3 midpoint;
    Vector3 end;
    // The Bernstein weights at u = 1/2 are (1, 3, 3, 1) / 8.
    constexpr Vector3 EXPECTED_START{1, 0, 0};
    constexpr Vector3 EXPECTED_MIDPOINT{2.125F, 3.375F, 0};
    constexpr Vector3 EXPECTED_END{4, 0, 0};
    return TryEvaluatePath(path, SegmentParameter{ .U = 0 }, start) == GeometryStatus::Success &&
           TryEvaluatePath(path, SegmentParameter{ .U = 0.5 }, midpoint) == GeometryStatus::Success &&
           TryEvaluatePath(path,
                           SegmentParameter
                           {
                               .U = 1,
                           },
                           end) == GeometryStatus::Success &&
           start == EXPECTED_START && midpoint == EXPECTED_MIDPOINT && end == EXPECTED_END;
}

// A 100 x 60 mm hole in an infinite opaque screen, using only installed headers.
bool ExerciseRectangularAperture() noexcept
{
    using namespace ludus::foundation::geometry;
    using ludus::foundation::usize;
    constexpr usize NODE_COUNT = 3;
    constexpr usize SIDE_COUNT = 4;
    constexpr usize BYTE_BUDGET = 1U << 16U;
    const ludus::foundation::StaticArray<PlanarNode, NODE_COUNT> nodes{{
        {1, PlanarOperation::Plane},
        { .Id = 2, .Operation = PlanarOperation::Rectangle, .Width = 0.1, .Height = 0.06 },
        {3, PlanarOperation::Difference, 0, 1},
    }};
    PlanarContours contours;
    if (TryEvaluatePlanarContours({ .Nodes = nodes, .Root = 2, .MaxBytes = BYTE_BUDGET }, contours) !=
            GeometryStatus::Success ||
        contours.Loops.GetSize() != 1 || contours.Segments.GetSize() != SIDE_COUNT ||
        contours.CornerCount != SIDE_COUNT || contours.Loops[0].IsOpening == false)
    {
        return false;
    }
    const PlanarSegmentWorld side = GetPlanarSegmentWorld(contours, 0);
    PlanarCornerWorld corner;
    return side.BeginWorld == ludus::foundation::math::Vector3d{-0.05, -0.03, 0} &&
           side.EndWorld == ludus::foundation::math::Vector3d{0.05, -0.03, 0} &&
           side.OccupiedDirectionWorld == ludus::foundation::math::Vector3d{0, -1, 0} &&
           TryGetPlanarCornerWorld(contours, 0, corner) == true &&
           corner.SecondDirectionWorld == ludus::foundation::math::Vector3d{0, 1, 0} &&
           IsPlanarOccupied(contours, {}) == false && IsPlanarOccupied(contours, {0.05, 0}) == true &&
           CheckPlanarConsumer(contours, { .HasFiniteSides = true }, PlanarCoverage::Complete) ==
               GeometryStatus::UnsupportedRepresentation &&
           CheckPlanarConsumer(contours, { .HasFiniteSides = true }, PlanarCoverage::SidesOnly) ==
               GeometryStatus::Success;
}
} // namespace

bool ExerciseInstalledGeometry() noexcept
{
    using namespace ludus::foundation::geometry;
    using ludus::foundation::BorrowedView;
    using ludus::foundation::math::Vector3d;

    PathSpanSource span;
    span.Kind = SpanKind::Line;
    span.Control[0] = Vector3d{0.0, 0.0, 0.0};
    span.Control[3] = Vector3d{4.0, 0.0, 0.0};
    const ToleranceProfile tolerance
    {
        .PositionError = 1e-5,
        .DistanceError = 1e-6,
        .TangentAngleError = 1e-3,
        .ProjectionGap = 1e-5,
        .ContinuityAngle = 1e-6,
        .NormalAngleError = 1e-2,
        .CoincidenceDistance = 1e-6,
    };
    const WorkLimits limits
    {
        .MaxSpans = 16,
        .MaxLeaves = 64,
        .MaxDepth = 8,
        .MaxSubdivisions = 64,
        .MaxIterations = 128,
        .MaxPreparedBytes = 1U << 16U,
        .MaxPatches = 4,
    };
    PreparedPath path;
    PreparedDistanceMap map;
    DistanceResolution resolution;
    const bool isPathOk =
        TryPreparePath(PathSource{ .Spans = BorrowedView<const PathSpanSource>(&span, 1) },
                       PathPreparation{ .Tolerance = tolerance, .Limits = limits },
                       path,
                       nullptr) == GeometryStatus::Success &&
        TryBuildDistanceMap(path.GetView(), DistancePreparation{ .Limits = limits }, map, nullptr) ==
            GeometryStatus::Success &&
        TryResolveDistance(path.GetView(),
                           map.GetView(),
                           DistanceQuery{ .Distance = PathDistance{ .Value = 1.0 }, .MaxIterations = 128 },
                           resolution) == GeometryStatus::Success &&
        resolution.Guarantee == GuaranteeClass::Certified && resolution.ResidualBound <= 1e-6;

    constexpr ludus::foundation::usize KEY_COUNT = 2;
    const ludus::foundation::core::StaticArray<TrackKey, KEY_COUNT> keys{{
        TrackKey{ .Time = 0.0, .Value = 0.0F },
        TrackKey{ .Time = 2.0, .Value = 4.0F },
    }};
    PreparedTrack track;
    TrackSample sample;
    const bool isTrackOk =
        TryPrepareTrack(BorrowedView<const TrackKey>(keys.GetData(), keys.GetSize()), limits, track, nullptr) ==
            GeometryStatus::Success &&
        TryEvaluateTrack(track.GetView(),
                         TrackTime{ .Seconds = 3.0 },
                         BoundaryPolicy::Loop,
                         SpanSide::Outgoing,
                         sample) == GeometryStatus::Success &&
        sample.Value == 2.0F && sample.DerivativePerSecond == 2.0F;

    PreparedFrames frames;
    TransportedFrame frame;
    const bool isFrameOk = isPathOk == true &&
                           TryBuildFrames(path.GetView(),
                                          map.GetView(),
                                          FramePreparation{ .SeedUp = Vector3d{0.0, 1.0, 0.0}, .Limits = limits },
                                          frames,
                                          nullptr) == GeometryStatus::Success &&
                           TryEvaluateFrame(path.GetView(),
                                            frames.GetView(),
                                            SegmentParameter
                                            {
                                                .U = 0.5,
                                            },
                                            0.0,
                                            frame) == GeometryStatus::Success &&
                           frame.Binormal.Z == 1.0F;

    constexpr ludus::foundation::usize PROJECTION_ITERATIONS = 64;
    ProjectionScratch scratch;
    ludus::foundation::usize capacity = 0;
    ProjectionResult nearest;
    const bool isProjectionOk =
        isPathOk == true &&
        ComputeProjectionScratchCapacity(path.GetView(), PROJECTION_ITERATIONS, capacity) == GeometryStatus::Success &&
        scratch.TryReserve(capacity) == GeometryStatus::Success &&
        TryProjectPoint(path.GetView(),
                        ProjectionQuery{ .Point = Vector3d{2.0, 1.0, 0.0}, .MaxIterations = PROJECTION_ITERATIONS },
                        scratch,
                        nearest) == GeometryStatus::Success &&
        nearest.Guarantee == GuaranteeClass::Certified && nearest.Gap <= tolerance.ProjectionGap;

    constexpr ludus::foundation::usize RIBBON_VERTEX_COUNT = 4;
    constexpr ludus::foundation::usize RIBBON_INDEX_COUNT = 6;
    const SweepProfileKey profile[] = {{ .Scale = 1.0 }};
    SweepMeshPlan plan;
    ludus::foundation::core::StaticArray<SweepVertex, RIBBON_VERTEX_COUNT> vertices;
    ludus::foundation::core::StaticArray<uint32, RIBBON_INDEX_COUNT> indices;
    const bool isSweepOk =
        isFrameOk == true &&
        TryPlanSweepMesh(path.GetView(),
                         map.GetView(),
                         frames.GetView(),
                         SweepRequest
                         {
                             .Profile = BorrowedView<const SweepProfileKey>(profile),
                             .LongitudinalError = 1e-3,
                             .CrossSectionError = 1e-3,
                             .MaxVertexCount = RIBBON_VERTEX_COUNT,
                             .MaxIndexCount = RIBBON_INDEX_COUNT,
                             .Limits = limits,
                         },
                         plan,
                         nullptr) == GeometryStatus::Success &&
        TryEmitSweepMesh(path.GetView(),
                         plan.GetView(),
                         BorrowedView<SweepVertex>(vertices.GetData(), vertices.GetSize()),
                         BorrowedView<uint32>(indices.GetData(), indices.GetSize())) == GeometryStatus::Success;

    // The saddle z = 9uv as a bicubic patch: one cell's triangle pair deviates by exactly the 9/4 twist bound.
    SurfacePatchSource patch;
    patch.Id = 1;
    for (ludus::foundation::usize i = 0; i < PATCH_CONTROL_ORDER; ++i)
    {
        for (ludus::foundation::usize j = 0; j < PATCH_CONTROL_ORDER; ++j)
        {
            const ludus::foundation::core::float64 u = static_cast<ludus::foundation::core::float64>(i);
            const ludus::foundation::core::float64 v = static_cast<ludus::foundation::core::float64>(j);
            patch.Control[i][j] = Vector3d{u, v, u * v};
        }
    }
    PreparedSurface surface;
    SurfaceMesh mesh;
    const SurfaceMeshProfile meshProfile
    {
        .PositionError = 2.25 * 1.001,
        .Degeneracy = SurfaceDegeneracyPolicy::Report,
        .Limits =
            SurfaceMeshLimits
            {
                .MaxCellTests = 4,
                .MaxVertices = 16,
                .MaxTriangles = 16,
                .MaxOutputBytes = 1U << 16U,
            },
    };
    const bool isSurfaceOk =
        TryPrepareSurface(
            SurfaceSource
            {
                .Patches = BorrowedView<const SurfacePatchSource>(&patch, 1),
                .Adjacency = {},
            },
            SurfacePreparation{ .Tolerance = tolerance, .Limits = limits },
            surface,
            nullptr) == GeometryStatus::Success &&
        TryBuildSurfaceMesh(surface.GetView(), meshProfile, mesh, nullptr) == GeometryStatus::Success &&
        mesh.GetView().Report.PositionGuarantee == GuaranteeClass::Certified &&
        mesh.GetView().Report.PositionBound >= 2.25 && mesh.GetView().Report.PositionBound <= 2.25 * (1.0 + 1e-12) &&
        mesh.GetView().Indices.GetSize() == 6;
    return isPathOk == true && isTrackOk == true && isFrameOk == true && isProjectionOk == true && isSweepOk == true &&
           isSurfaceOk == true && IsStrictGuarantee(GuaranteeClass::Certified) == true &&
           ExerciseCookedCubic(tolerance, limits) == true && ExerciseRectangularAperture() == true;
}
