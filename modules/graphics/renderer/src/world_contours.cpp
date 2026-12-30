#include "internal/world_contours.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/geometry/planar_contour.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/planar_screen.hpp>

namespace ludus::graphics::renderer
{
namespace contour
{
namespace
{
using geometry::GeometryStatus;
using geometry::PlanarContours;
using runtime::render_script_staging::HostType;
using runtime::render_script_staging::HostValue;
using Field = data::WorldElementField;
using FieldKind = data::WorldElementFieldKind;
constexpr usize VECTOR_WIDTH = 3;
constexpr usize FIELD_COUNT = 4;
constexpr usize MAX_LANES = FIELD_COUNT * VECTOR_WIDTH;
constexpr usize MAX_SEGMENTS = content::scene_format::MAX_PLANAR_SEGMENTS;
using Fields = StaticArray<Field, FIELD_COUNT>;
constexpr Fields SEGMENTS{{
    {{"Begin", HostType::Float32, VECTOR_WIDTH, "m", "Local"}, FieldKind::Point},
    {{"End", HostType::Float32, VECTOR_WIDTH, "m", "Local"}, FieldKind::Point},
    {{"CoveredDirection", HostType::Float32, VECTOR_WIDTH, {}, "Local"}, FieldKind::Direction},
    {{"Domain", HostType::UInt32}},
}};
constexpr Fields CORNERS{{
    {{"Position", HostType::Float32, VECTOR_WIDTH, "m", "Local"}, FieldKind::Point},
    {{"FirstDirection", HostType::Float32, VECTOR_WIDTH, {}, "Local"}, FieldKind::Direction},
    {{"SecondDirection", HostType::Float32, VECTOR_WIDTH, {}, "Local"}, FieldKind::Direction},
    {{"SurfaceNormal", HostType::Float32, VECTOR_WIDTH, {}, "Local"}, FieldKind::Direction},
}};
constexpr Fields VERTICES{{
    {{"Position", HostType::Float32, VECTOR_WIDTH, "m", "Local"}, FieldKind::Point},
    {{"IncomingSegment", HostType::UInt32}},
    {{"OutgoingSegment", HostType::UInt32}},
    {{"Loop", HostType::UInt32}},
}};
constexpr Fields LOOPS{{
    {{"FirstSegment", HostType::UInt32}},
    {{"SegmentCount", HostType::UInt32}},
    {{"CornerCount", HostType::UInt32}},
    {{"IsOpening", HostType::UInt32}},
}};

// Match HasSamePlanarSegmentKey and HasSamePlanarVertexKey. Table offsets are evaluation-local.
[[nodiscard]] content::Digest ComputeContributors(const PlanarContours& contours,
                                                  const geometry::PlanarSegment& segment) noexcept
{
    WordHasher hasher(DigestKind::Contributors);
    hasher.Add(uint64{segment.SourceCount});
    for (usize i = 0; i < segment.SourceCount; ++i)
    {
        const geometry::PlanarContourSource& source = contours.Sources[segment.FirstSource + i];
        hasher.Add(static_cast<uint64>(source.Side));
        usize index = source.Instance;
        for (;;)
        {
            const geometry::PlanarInstance& instance = contours.Instances[index];
            hasher.Add(instance.Id);
            hasher.Add(uint64{instance.Copy});
            if (index == 0)
            {
                break;
            }
            index = instance.Parent;
        }
        hasher.Add(uint64{0}); // Node IDs are nonzero.
    }
    return hasher.Finish();
}

[[nodiscard]] GeometryStatus BuildKeys(EvaluatedWorldScreen& inoutEvaluation) noexcept
{
    const PlanarContours& contours = inoutEvaluation.Contours;
    StaticArray<content::Digest, MAX_SEGMENTS> contributors{};
    for (usize i = 0; i < contours.Segments.GetSize(); ++i)
    {
        contributors[i] = ComputeContributors(contours, contours.Segments[i]);
    }
    for (usize operation = 0; operation < WORLD_CONTOUR_OPERATIONS; ++operation)
    {
        const WorldContourKind kind = static_cast<WorldContourKind>(operation);
        const usize count = kind == WorldContourKind::Loop ? contours.Loops.GetSize() : contours.Vertices.GetSize();
        for (usize i = 0; i < count; ++i)
        {
            WordHasher hasher(DigestKind::Contour);
            hasher.Add(uint64{operation});
            if (kind == WorldContourKind::Loop)
            {
                const geometry::PlanarLoop& loop = contours.Loops[i];
                for (usize j = 0; j < loop.SegmentCount; ++j)
                {
                    hasher.Add(contributors[loop.FirstSegment + j]);
                }
            }
            else if (kind == WorldContourKind::Segment)
            {
                const geometry::PlanarSegment& segment = contours.Segments[i];
                hasher.Add(contributors[contours.Vertices[segment.BeginVertex].IncomingSegment]);
                hasher.Add(contributors[i]);
                hasher.Add(contributors[contours.Vertices[segment.EndVertex].OutgoingSegment]);
            }
            else
            {
                const geometry::PlanarVertex& vertex = contours.Vertices[i];
                if (kind == WorldContourKind::Corner && vertex.IsCorner == false)
                {
                    continue;
                }
                hasher.Add(contributors[vertex.IncomingSegment]);
                hasher.Add(contributors[vertex.OutgoingSegment]);
            }
            const content::Digest key = hasher.Finish();
            for (const WorldContourElement& previous : inoutEvaluation.Elements)
            {
                if (previous.Key == key)
                {
                    // Repeated coincident subdivisions cannot be named unambiguously by provenance.
                    return GeometryStatus::InvalidTopology;
                }
            }
            if (inoutEvaluation.Elements.TryAdd({key, kind, i}) == false)
            {
                return GeometryStatus::OutOfMemory;
            }
        }
    }
    return GeometryStatus::Success;
}

[[nodiscard]] math::Vector3 Narrow(math::Vector3d value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}
} // namespace

Operations MakeOperations(BorrowedView<const std::string_view> components) noexcept
{
    return {{
        {ENUMERATE_BOUNDARIES_OPERATION,
         EVALUATED_GEOMETRY_DOMAIN,
         "Finite Segment",
         SEGMENTS,
         components,
         MAX_SEGMENTS,
         true},
        {ENUMERATE_CORNERS_OPERATION, EVALUATED_GEOMETRY_DOMAIN, "Corner", CORNERS, components, MAX_SEGMENTS, true},
        {ENUMERATE_VERTICES_OPERATION, EVALUATED_GEOMETRY_DOMAIN, "Vertex", VERTICES, components, MAX_SEGMENTS, true},
        {ENUMERATE_LOOPS_OPERATION, EVALUATED_GEOMETRY_DOMAIN, "Boundary Loop", LOOPS, components, MAX_SEGMENTS, true},
    }};
}

GeometryStatus Evaluate(const WorldScreen& screen,
                        EvaluatedWorldScreen& outEvaluation,
                        geometry::GeometryDiagnostic& outDiagnostic) noexcept
{
    const geometry::PlanarConstruction construction
    {
        .Nodes = screen.Nodes,
        .Root = screen.Root,
        .MaxInstances = screen.MaxInstances,
        .MaxBytes = screen.MaxBytes,
        .IsStrictSlitScreen = screen.IsStrictSlitScreen,
    };
    const GeometryStatus status =
        TryEvaluateContourScreen(construction, outEvaluation.Mask, outEvaluation.Contours, &outDiagnostic);
    if (status != GeometryStatus::Success)
    {
        return status;
    }
    outEvaluation.Coverage = WorldScreenCoverage::Partial;
    if (outEvaluation.Contours.Segments.IsEmpty() == true)
    {
        outEvaluation.Coverage = outEvaluation.Contours.IsOccupiedAtInfinity == true ? WorldScreenCoverage::Full
                                                                                     : WorldScreenCoverage::Empty;
    }
    const GeometryStatus keys = BuildKeys(outEvaluation);
    if (keys == GeometryStatus::InvalidTopology)
    {
        outDiagnostic = { .Code = keys, .Property = "AmbiguousContourKey" };
    }
    return keys;
}

void WriteElements(const EvaluatedWorldScreen& evaluation,
                   WorldContourKind kind,
                   const math::Affine3& screenToEntity,
                   data::WorldElementWriter& inoutWriter) noexcept
{
    const PlanarContours& contours = evaluation.Contours;
    for (const WorldContourElement& element : evaluation.Elements)
    {
        if (element.Kind != kind)
        {
            continue;
        }
        StaticArray<HostValue, MAX_LANES> lanes{};
        usize next = 0;
        const auto addVector = [&](math::Vector3 value) noexcept {
            lanes[next++] = { .Type = HostType::Float32, .Number = static_cast<float64>(value.X) };
            lanes[next++] = { .Type = HostType::Float32, .Number = static_cast<float64>(value.Y) };
            lanes[next++] = { .Type = HostType::Float32, .Number = static_cast<float64>(value.Z) };
        };
        const auto addIndex = [&](usize index) noexcept {
            lanes[next++] = { .Type = HostType::UInt32, .Number = static_cast<float64>(index) };
        };
        switch (kind)
        {
            case WorldContourKind::Segment: {
                const geometry::PlanarSegmentWorld side = geometry::GetPlanarSegmentWorld(contours, element.Index);
                addVector(math::TransformPoint(screenToEntity, Narrow(side.BeginWorld)));
                addVector(math::TransformPoint(screenToEntity, Narrow(side.EndWorld)));
                addVector(math::TransformVector(screenToEntity, Narrow(side.OccupiedDirectionWorld)));
                addIndex(static_cast<usize>(WorldBoundaryDomain::FiniteSegment));
                break;
            }
            case WorldContourKind::Corner: {
                geometry::PlanarCornerWorld corner;
                if (geometry::TryGetPlanarCornerWorld(contours, element.Index, corner) == false)
                {
                    inoutWriter.AddOmission();
                    continue;
                }
                addVector(math::TransformPoint(screenToEntity, Narrow(corner.PositionWorld)));
                addVector(math::TransformVector(screenToEntity, Narrow(corner.FirstDirectionWorld)));
                addVector(math::TransformVector(screenToEntity, Narrow(corner.SecondDirectionWorld)));
                addVector(math::TransformVector(screenToEntity, Narrow(corner.NormalWorld)));
                break;
            }
            case WorldContourKind::Vertex: {
                const geometry::PlanarVertex& vertex = contours.Vertices[element.Index];
                addVector(math::TransformPoint(screenToEntity, Narrow({vertex.Position.X, vertex.Position.Y, 0})));
                addIndex(vertex.IncomingSegment);
                addIndex(vertex.OutgoingSegment);
                addIndex(vertex.Loop);
                break;
            }
            case WorldContourKind::Loop: {
                const geometry::PlanarLoop& loop = contours.Loops[element.Index];
                addIndex(loop.FirstSegment);
                addIndex(loop.SegmentCount);
                addIndex(loop.CornerCount);
                addIndex(loop.IsOpening == true ? 1 : 0);
                break;
            }
        }
        if (inoutWriter.TryAdd(element.Key, {lanes.GetData(), next}) == false)
        {
            return;
        }
    }
}
} // namespace contour

namespace
{
using namespace foundation;
namespace data = runtime::world_data;
namespace staging = runtime::render_script_staging;
using data::WorldDataColumnKind;
using data::WorldDataStatus;
using staging::HostType;
constexpr usize VECTOR_LANES = 3;
constexpr usize EDGE_FIELDS = 3;
constexpr usize CORNER_FIELDS = 4;
constexpr StaticArray<data::WorldDataColumn, EDGE_FIELDS> EDGE_COLUMNS{{
    {
        .Input = {"Boundary.BeginWorld", HostType::Float32, VECTOR_LANES, "m", "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "Begin",
    },
    {
        .Input = {"Boundary.EndWorld", HostType::Float32, VECTOR_LANES, "m", "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "End",
    },
    {
        .Input = {"Boundary.CoveredDirectionWorld", HostType::Float32, VECTOR_LANES, {}, "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = BOUNDARY_COVERED_DIRECTION_FIELD,
    },
}};
constexpr StaticArray<data::WorldDataColumn, CORNER_FIELDS> CORNER_COLUMNS{{
    {
        .Input = {"Corner.PositionWorld", HostType::Float32, VECTOR_LANES, "m", "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "Position",
    },
    {
        .Input = {"Corner.FirstDirectionWorld", HostType::Float32, VECTOR_LANES, {}, "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "FirstDirection",
    },
    {
        .Input = {"Corner.SecondDirectionWorld", HostType::Float32, VECTOR_LANES, {}, "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "SecondDirection",
    },
    {
        .Input = {"Corner.SurfaceNormalWorld", HostType::Float32, VECTOR_LANES, {}, "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "SurfaceNormal",
    },
}};
constexpr StaticArray<staging::WorldRecordMapping, EDGE_FIELDS> EDGE_MAPPINGS{{
    { .Destination = "BeginWorld", .Source = "Boundary.BeginWorld", .Unit = "m", .Space = "World" },
    { .Destination = "EndWorld", .Source = "Boundary.EndWorld", .Unit = "m", .Space = "World" },
    { .Destination = "CoveredDirectionWorld", .Source = "Boundary.CoveredDirectionWorld", .Space = "World" },
}};
constexpr StaticArray<staging::WorldRecordMapping, CORNER_FIELDS> CORNER_MAPPINGS{{
    { .Destination = "PositionWorld", .Source = "Corner.PositionWorld", .Unit = "m", .Space = "World" },
    { .Destination = "FirstDirectionWorld", .Source = "Corner.FirstDirectionWorld", .Space = "World" },
    { .Destination = "SecondDirectionWorld", .Source = "Corner.SecondDirectionWorld", .Space = "World" },
    { .Destination = "NormalWorld", .Source = "Corner.SurfaceNormalWorld", .Space = "World" },
}};
constexpr data::WorldElementPredicate FINITE_SEGMENT
{
    .Field = BOUNDARY_DOMAIN_FIELD,
    .Value = static_cast<float64>(WorldBoundaryDomain::FiniteSegment),
};
} // namespace

WorldContourDeclarations WorldBoundaryProvider::MakeContourDeclarations() noexcept
{
    WorldContourDeclarations declarations{};
    for (data::WorldDataDeclaration& declaration : declarations)
    {
        declaration.Elements.ProviderOrNull = this;
        declaration.Elements.InputDomain = EVALUATED_GEOMETRY_DOMAIN;
    }
    declarations[0].Elements.Operation = ENUMERATE_BOUNDARIES_OPERATION;
    declarations[0].Elements.ElementType = "Finite Segment";
    declarations[0].Elements.Filter.Predicates = {&FINITE_SEGMENT, 1};
    declarations[0].Columns = EDGE_COLUMNS;
    declarations[0].Mappings = EDGE_MAPPINGS;
    declarations[1].Elements.Operation = ENUMERATE_CORNERS_OPERATION;
    declarations[1].Elements.ElementType = "Corner";
    declarations[1].Columns = CORNER_COLUMNS;
    declarations[1].Mappings = CORNER_MAPPINGS;
    return declarations;
}

WorldDataStatus WorldBoundaryProvider::PrepareContours(const data::WorldDataSession& session,
                                                       geometry::PlanarConsumer consumer,
                                                       data::WorldElementCoverage coverage,
                                                       WorldContourScene& outScene) const noexcept
{
    if (mIsFinite == false || consumer.HasFiniteSides == false || consumer.HasCornerTerms == false)
    {
        return WorldDataStatus::Unsupported;
    }
    WorldContourScene candidate;
    candidate.Revision = session.GetRevision();
    const data::WorldDataRecords segments = session.GetRecords(0);
    const data::WorldDataRecords corners = session.GetRecords(1);
    if (segments.Members.GetSize() != corners.Members.GetSize() || segments.Activation != corners.Activation ||
        segments.LayoutKey.Target != corners.LayoutKey.Target || segments.LayoutKey == corners.LayoutKey)
    {
        return WorldDataStatus::InvalidPlan;
    }
    for (usize stream = 0; stream < WorldContourDeclarations::GetSize(); ++stream)
    {
        const data::WorldDataRecords& records = stream == 0 ? segments : corners;
        if (records.Version == 0 || records.FirstRevision > candidate.Revision ||
            records.LastRevision < candidate.Revision || session.GetError(stream).Status != WorldDataStatus::Ready)
        {
            return WorldDataStatus::Unresolved;
        }
        if (records.OmittedCount != 0 ||
            (coverage == data::WorldElementCoverage::Complete && records.GetActiveCount() != records.ExtractedCount))
        {
            return WorldDataStatus::Incomplete;
        }
        Array<WorldBoundaryOwner>& owners = stream == 0 ? candidate.Segments : candidate.Corners;
        const WorldDataStatus status = ResolveRows(records, owners);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
        for (const WorldBoundaryOwner& owner : owners)
        {
            if (owner.Kind != (stream == 0 ? WorldContourKind::Segment : WorldContourKind::Corner))
            {
                return WorldDataStatus::InvalidPlan;
            }
        }
    }
    usize segmentCount = 0;
    usize cornerCount = 0;
    for (usize member = 0; member < segments.Members.GetSize(); ++member)
    {
        const std::string_view entity = segments.Members[member].Key.View();
        const usize index = findEntry(entity);
        if (index == mEntries.GetSize() || corners.Members[member].Key.View() != entity)
        {
            return WorldDataStatus::Unresolved;
        }
        const Entry& entry = mEntries[index];
        math::Affine3 entityToWorld;
        math::Affine3 cornerToWorld;
        if (session.TryGetElementPose(0, {*this, 0, member, entry.PlacementRevision}, entityToWorld) == false ||
            session.TryGetElementPose(1, {*this, 1, member, entry.PlacementRevision}, cornerToWorld) == false ||
            (entityToWorld == cornerToWorld) == false)
        {
            return WorldDataStatus::Unresolved;
        }
        segmentCount += entry.Evaluation.Contours.Segments.GetSize();
        cornerCount += entry.Evaluation.Contours.CornerCount;
        if (entry.Evaluation.Coverage == WorldScreenCoverage::Empty)
        {
            continue;
        }
        if (candidate.Surfaces.GetSize() == MAX_ANALYTIC_SURFACES)
        {
            return WorldDataStatus::Limit;
        }
        WorldScreen screen;
        screen.Kind = WorldScreenKind::Contours;
        screen.ScreenToEntity = entry.ScreenToEntity;
        screen.SourceId = entry.SourceId;
        AnalyticSurface surface;
        if (TryMakeWorldScreenSurface(screen, entry.Evaluation, entityToWorld, surface) == false)
        {
            return WorldDataStatus::InvalidValue;
        }
        if (candidate.Surfaces.TryAdd(surface) == false)
        {
            return WorldDataStatus::OutOfMemory;
        }
    }
    if (segmentCount != segments.ExtractedCount || cornerCount != corners.ExtractedCount)
    {
        return WorldDataStatus::Incomplete;
    }
    outScene = Move(candidate);
    return WorldDataStatus::Ready;
}
} // namespace ludus::graphics::renderer
