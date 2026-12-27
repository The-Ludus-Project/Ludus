#include <ludus/foundation/geometry/planar_contour.hpp>

#include "internal/planar_arrangement.hpp"
#include "internal/planar_expression.hpp"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::foundation::geometry
{
namespace
{
using internal::PlanarContact;
using internal::PlanarContactKind;
using internal::PlanarIncidence;
using internal::PlanarPoint;
using internal::PlanarShape;
using internal::PlanarState;
using internal::ReportPlanar;
using internal::SIDE_COUNT;
using math::Vector2d;
using Operation = PlanarOperation;
using Status = GeometryStatus;

constexpr usize NO_INDEX = static_cast<usize>(-1);
// A closed contour of straight sides has at least three of them.
constexpr usize MIN_LOOP_SEGMENTS = 3;

// Surviving piece of one side between neighbouring points, directed with opaque material on the right.
struct Span final
{
    usize Side = 0;
    usize BeginPoint = 0;
    usize EndPoint = 0;
    usize FirstSource = 0;
    usize SourceCount = 0;
    bool IsReversed = false;
    bool IsVisited = false;
};

struct PointLink final
{
    usize Incoming = NO_INDEX;
    usize Outgoing = NO_INDEX;
};

struct Scratch final
{
    Array<PlanarState> Left;
    Array<PlanarState> Right;
    Array<usize> ShapeOfInstance; // NO_INDEX for operations and planes.
    Array<PlanarShape> Shapes;
    Array<PlanarPoint> Points;
    Array<PlanarIncidence> Incidences;
    Array<Span> Spans;
    Array<PlanarContourSource> SpanSources;
    Array<PointLink> Links;
};

struct RectangleLeaves final
{
    const PlanarConstruction& Input;
    GeometryDiagnostic* DiagnosticOrNull;
    Scratch* OutputOrNull;
    usize RectangleCount = 0;

    [[nodiscard]] Status CheckRotation(const PlanarNode& node, usize index) const noexcept
    {
        if (node.RotationRadians == 0)
        {
            return Status::Success;
        }
        if (node.Operation != Operation::Rectangle && node.Operation != Operation::LinearArray)
        {
            return ReportPlanar(DiagnosticOrNull, Status::UnsupportedRepresentation, "RotationRadians", index);
        }
        internal::PlanarRotation rotation;
        return internal::TrySplitRotation(node.RotationRadians, rotation) == true
                   ? Status::Success
                   : ReportPlanar(DiagnosticOrNull, Status::OutOfRange, "RotationRadians", index);
    }

    [[nodiscard]] static internal::PlanarRepeat GetRepeat(const PlanarNode& node) noexcept
    {
        const internal::PlanarRotation rotation = splitChecked(node);
        return {internal::RotateQuarter(rotation.Direction, rotation.Quarter), rotation.Ticks == 0};
    }

    [[nodiscard]] Status AddLeaf(const internal::PlanarVisit& visit, usize instance) noexcept
    {
        const PlanarNode& node = Input.Nodes[visit.Node];
        if (OutputOrNull != nullptr)
        {
            LUDUS_ASSERT(OutputOrNull->ShapeOfInstance.GetSize() <= instance);
            while (OutputOrNull->ShapeOfInstance.GetSize() <= instance)
            {
                OutputOrNull->ShapeOfInstance.Add(NO_INDEX);
            }
        }
        if (node.Operation == Operation::Plane)
        {
            return Status::Success;
        }
        if (node.Operation == Operation::Disk)
        {
            return ReportPlanar(DiagnosticOrNull, Status::UnsupportedRepresentation, "Curve", visit.Node);
        }
        if (node.Operation != Operation::Rectangle)
        {
            return ReportPlanar(DiagnosticOrNull, Status::UnsupportedRepresentation, "InfiniteOperand", visit.Node);
        }
        if (RectangleCount >= MAX_PLANAR_RECTANGLES)
        {
            return ReportPlanar(DiagnosticOrNull,
                                Status::BudgetExceeded,
                                "Rectangles",
                                visit.Node,
                                static_cast<float64>(RectangleCount + 1),
                                static_cast<float64>(MAX_PLANAR_RECTANGLES));
        }
        ++RectangleCount;
        PlanarShape shape;
        const Status status = makeShape(visit, node, shape);
        if (status == Status::Success && OutputOrNull != nullptr)
        {
            OutputOrNull->ShapeOfInstance[instance] = findOrAddShape(shape);
        }
        return status;
    }

private:
    [[nodiscard]] static internal::PlanarRotation splitChecked(const PlanarNode& node) noexcept
    {
        internal::PlanarRotation rotation;
        const bool isSplit = internal::TrySplitRotation(node.RotationRadians, rotation);
        LUDUS_ASSERT(isSplit == true); // CheckRotation precedes every use.
        static_cast<void>(isSplit);
        return rotation;
    }

    [[nodiscard]] Status
    makeShape(const internal::PlanarVisit& visit, const PlanarNode& node, PlanarShape& outShape) const noexcept
    {
        if (math::IsFinite(node.CentreU) == false || math::IsFinite(node.CentreV) == false)
        {
            const char* property = math::IsFinite(node.CentreU) == false ? "CentreU" : "CentreV";
            return ReportPlanar(DiagnosticOrNull, Status::NonFiniteInput, property, visit.Node);
        }
        if (math::IsFinite(node.Width) == false || math::IsFinite(node.Height) == false)
        {
            const char* property = math::IsFinite(node.Width) == false ? "Width" : "Height";
            return ReportPlanar(DiagnosticOrNull, Status::NonFiniteInput, property, visit.Node);
        }
        if (node.Width <= 0 || node.Height <= 0)
        {
            const char* property = node.Width <= 0 ? "Width" : "Height";
            return ReportPlanar(DiagnosticOrNull, Status::InvalidArgument, property, visit.Node);
        }
        math::CompensatedSum centreU = visit.OffsetU;
        math::CompensatedSum centreV = visit.OffsetV;
        centreU.Add(node.CentreU);
        centreV.Add(node.CentreV);
        const internal::PlanarRotation rotation = splitChecked(node);
        PlanarShape shape
        {
            .CentreU = internal::MakeCoordinate(centreU),
            .CentreV = internal::MakeCoordinate(centreV),
            .Width = node.Width,
            .Height = node.Height,
            .Rotation = rotation,
            .IsExact = visit.IsExact == true && rotation.Ticks == 0,
            .Magnitude = visit.Magnitude + math::Abs(node.CentreU) + math::Abs(node.CentreV) + node.Width + node.Height,
            .Node = visit.Node,
        };
        const char* property = "";
        const Status status = internal::PlaceCorners(shape, centreU, centreV, property);
        if (status != Status::Success)
        {
            return ReportPlanar(DiagnosticOrNull, status, property, visit.Node);
        }
        outShape = shape;
        return Status::Success;
    }

    // Equal placements share one shape, so duplicated oblique cutters coincide by construction.
    [[nodiscard]] usize findOrAddShape(const PlanarShape& shape) noexcept
    {
        Array<PlanarShape>& shapes = OutputOrNull->Shapes;
        for (usize i = 0; i < shapes.GetSize(); ++i)
        {
            PlanarShape& other = shapes[i];
            if (other.CentreU == shape.CentreU && other.CentreV == shape.CentreV && other.Width == shape.Width &&
                other.Height == shape.Height && other.Rotation == shape.Rotation && other.IsExact == shape.IsExact)
            {
                ++other.LeafCount;
                other.Magnitude = math::Max(other.Magnitude, shape.Magnitude);
                return i;
            }
        }
        shapes.Add(shape);
        return shapes.GetSize() - 1;
    }
};

// Array payload sizes. The rectangle and work ceilings keep every sum far below 64 bits.
struct ContourPlan final
{
    uint64 Instances = 0;
    uint64 Rectangles = 0;
    uint64 Points = 0;
    uint64 Incidences = 0;
    uint64 Spans = 0;
    uint64 Sources = 0;

    [[nodiscard]] uint64 GetExpansionBytes() const noexcept
    {
        return Instances * (2 * sizeof(PlanarState) + sizeof(usize) + sizeof(PlanarInstance)) +
               Rectangles * sizeof(PlanarShape);
    }

    [[nodiscard]] uint64 GetLoops() const noexcept
    {
        return Spans / MIN_LOOP_SEGMENTS;
    }

    [[nodiscard]] uint64 GetBytes() const noexcept
    {
        return GetExpansionBytes() + Points * (sizeof(PlanarPoint) + sizeof(PointLink)) +
               Incidences * sizeof(PlanarIncidence) +
               Spans * (sizeof(Span) + sizeof(PlanarSegment) + sizeof(PlanarVertex)) +
               2 * Sources * sizeof(PlanarContourSource) + GetLoops() * sizeof(PlanarLoop);
    }
};

[[nodiscard]] Status
CheckBytes(uint64 requested, const PlanarConstruction& input, GeometryDiagnostic* diagnosticOrNull) noexcept
{
    return requested <= input.MaxBytes ? Status::Success
                                       : ReportPlanar(diagnosticOrNull,
                                                      Status::BudgetExceeded,
                                                      "MaxBytes",
                                                      input.Root,
                                                      static_cast<float64>(requested),
                                                      static_cast<float64>(input.MaxBytes));
}

[[nodiscard]] Status ReportLocation(GeometryDiagnostic* diagnosticOrNull,
                                    Status code,
                                    const char* property,
                                    usize node,
                                    Vector2d position) noexcept
{
    return ReportPlanar(diagnosticOrNull, code, property, node, position.X, position.Y);
}

[[nodiscard]] Vector2d GetPosition(const PlanarPoint& point) noexcept
{
    return {point.U.Value, point.V.Value};
}

// Combines leaf membership on both sides of one span, children before parents.
void CombineStates(const PlanarConstruction& input,
                   const Array<PlanarInstance>& instances,
                   const Array<usize>& shapeOfInstance,
                   Array<PlanarState>& inoutStates) noexcept
{
    for (usize i = inoutStates.GetSize(); i-- > 0;)
    {
        PlanarState& state = inoutStates[i];
        if (shapeOfInstance[i] == NO_INDEX)
        {
            state.IsOccupied = internal::ComputePlanarMembership(input.Nodes[state.Node], inoutStates, i);
        }
        if (i != 0 && state.IsOccupied == true)
        {
            ++inoutStates[instances[i].Parent].OccupiedChildren;
        }
    }
}

struct ContourBuilder final
{
    const PlanarConstruction& Input;
    GeometryDiagnostic* DiagnosticOrNull;
    Scratch& Data;
    PlanarContours& Result;

    /// Classify every span between neighbouring points and keep those where the region changes.
    [[nodiscard]] Status AddSpans() noexcept
    {
        Array<PlanarIncidence>& incidences = Data.Incidences;
        Sort(incidences.GetData(),
             incidences.GetSize(),
             [](const PlanarIncidence& left, const PlanarIncidence& right) noexcept {
                 return left.Side < right.Side || (left.Side == right.Side && left.Parameter < right.Parameter);
             });
        for (usize i = 0; i < Data.Points.GetSize(); ++i)
        {
            Data.Links.Add({});
        }
        for (usize i = 1; i < incidences.GetSize(); ++i)
        {
            const PlanarIncidence& begin = incidences[i - 1];
            const PlanarIncidence& end = incidences[i];
            if (begin.Side != end.Side)
            {
                continue;
            }
            if (begin.Parameter >= end.Parameter)
            {
                return ReportLocation(DiagnosticOrNull,
                                      Status::UnsupportedPrecision,
                                      "Contact",
                                      Data.Shapes[end.Side / SIDE_COUNT].Node,
                                      GetPosition(Data.Points[end.Point]));
            }
            const Status status = addSpan(begin.Side, begin.Point, end.Point);
            if (status != Status::Success)
            {
                return status;
            }
        }
        return Status::Success;
    }

    /// Follow the spans into loops, joining straight continuations with equal contributors.
    [[nodiscard]] Status AddLoops() noexcept
    {
        for (usize i = 0; i < Data.Spans.GetSize(); ++i)
        {
            if (Data.Spans[i].IsVisited == false)
            {
                const Status status = addLoop(findLoopStart(i));
                if (status != Status::Success)
                {
                    return status;
                }
            }
        }
        return Status::Success;
    }

private:
    // Leaf membership left and right of a span. False when an earlier side already owns the coincident span.
    [[nodiscard]] bool placeLeaves(usize side, const PlanarPoint& begin, const PlanarPoint& end) noexcept
    {
        const Vector2d direction = internal::GetSideDirection(Data.Shapes[side / SIDE_COUNT], side % SIDE_COUNT);
        for (usize i = 0; i < Data.Left.GetSize(); ++i)
        {
            Data.Left[i].OccupiedChildren = 0;
            Data.Right[i].OccupiedChildren = 0;
        }
        for (usize shape = 0; shape < Data.Shapes.GetSize(); ++shape)
        {
            const PlanarContact first = internal::LocatePoint(Data.Shapes, shape, begin);
            const PlanarContact last = internal::LocatePoint(Data.Shapes, shape, end);
            // A convex rectangle contains the open span exactly when it contains both ends. It then holds the
            // span on its boundary exactly when both ends share a side.
            const bool isContained =
                first.Kind != PlanarContactKind::Outside && last.Kind != PlanarContactKind::Outside;
            bool isLeft = isContained;
            bool isRight = isContained;
            const uint32 shared = first.SideMask & last.SideMask;
            for (usize i = 0; i < SIDE_COUNT && isContained == true; ++i)
            {
                if ((shared & (1U << i)) != 0)
                {
                    if (shape * SIDE_COUNT + i < side)
                    {
                        return false;
                    }
                    isLeft = Dot(internal::GetSideDirection(Data.Shapes[shape], i), direction) > 0;
                    isRight = isLeft == false;
                }
            }
            Data.Shapes[shape].IsLeft = isLeft;
            Data.Shapes[shape].IsRight = isRight;
        }
        for (usize i = 0; i < Data.ShapeOfInstance.GetSize(); ++i)
        {
            const usize shape = Data.ShapeOfInstance[i];
            if (shape != NO_INDEX)
            {
                Data.Left[i].IsOccupied = Data.Shapes[shape].IsLeft;
                Data.Right[i].IsOccupied = Data.Shapes[shape].IsRight;
            }
        }
        return true;
    }

    [[nodiscard]] Status addSpan(usize side, usize beginPoint, usize endPoint) noexcept
    {
        const PlanarPoint& begin = Data.Points[beginPoint];
        const PlanarPoint& end = Data.Points[endPoint];
        if (placeLeaves(side, begin, end) == false)
        {
            return Status::Success;
        }
        CombineStates(Input, Result.Instances, Data.ShapeOfInstance, Data.Left);
        CombineStates(Input, Result.Instances, Data.ShapeOfInstance, Data.Right);
        const bool isLeft = Data.Left[0].IsOccupied;
        if (isLeft == Data.Right[0].IsOccupied)
        {
            return Status::Success; // A hidden seam or a zero-area remnant.
        }
        Span span
        {
            .Side = side,
            .BeginPoint = isLeft == true ? endPoint : beginPoint,
            .EndPoint = isLeft == true ? beginPoint : endPoint,
            .FirstSource = Data.SpanSources.GetSize(),
            .IsReversed = isLeft,
        };
        addSources(begin, end);
        span.SourceCount = Data.SpanSources.GetSize() - span.FirstSource;
        const usize index = Data.Spans.GetSize();
        PointLink& start = Data.Links[span.BeginPoint];
        PointLink& stop = Data.Links[span.EndPoint];
        if (start.Outgoing != NO_INDEX || stop.Incoming != NO_INDEX)
        {
            // Regions that touch at one point leave two ways to pair the sides there.
            const PlanarPoint& contact = Data.Points[start.Outgoing != NO_INDEX ? span.BeginPoint : span.EndPoint];
            return ReportLocation(DiagnosticOrNull,
                                  Status::InvalidTopology,
                                  "PointContact",
                                  Data.Shapes[side / SIDE_COUNT].Node,
                                  GetPosition(contact));
        }
        start.Outgoing = index;
        stop.Incoming = index;
        Data.Spans.Add(span);
        return Status::Success;
    }

    // A leaf contributes when it and every ancestor change across the span, as in the parallel evaluator.
    void addSources(const PlanarPoint& begin, const PlanarPoint& end) noexcept
    {
        for (usize i = 0; i < Data.ShapeOfInstance.GetSize(); ++i)
        {
            const usize shape = Data.ShapeOfInstance[i];
            if (shape == NO_INDEX || hasChangedPath(i) == false)
            {
                continue;
            }
            const uint32 shared = internal::LocatePoint(Data.Shapes, shape, begin).SideMask &
                                  internal::LocatePoint(Data.Shapes, shape, end).SideMask;
            uint8 side = 0;
            while ((shared & (1U << side)) == 0)
            {
                ++side;
            }
            Data.SpanSources.Add({i, static_cast<PlanarRectangleSide>(side)});
        }
    }

    [[nodiscard]] bool hasChangedPath(usize instance) const noexcept
    {
        while (instance != 0)
        {
            if (Data.Left[instance].IsOccupied == Data.Right[instance].IsOccupied)
            {
                return false;
            }
            instance = Result.Instances[instance].Parent;
        }
        return true;
    }

    [[nodiscard]] usize getPrevious(usize span) const noexcept
    {
        return Data.Links[Data.Spans[span].BeginPoint].Incoming;
    }

    [[nodiscard]] usize getNext(usize span) const noexcept
    {
        return Data.Links[Data.Spans[span].EndPoint].Outgoing;
    }

    [[nodiscard]] bool isContinuation(usize previous, usize next) const noexcept
    {
        const Span& first = Data.Spans[previous];
        const Span& second = Data.Spans[next];
        if (first.SourceCount != second.SourceCount ||
            internal::AreSidesParallel(Data.Shapes, first.Side, second.Side) == false)
        {
            return false;
        }
        for (usize i = 0; i < first.SourceCount; ++i)
        {
            const PlanarContourSource& left = Data.SpanSources[first.FirstSource + i];
            const PlanarContourSource& right = Data.SpanSources[second.FirstSource + i];
            if (left.Instance != right.Instance || left.Side != right.Side)
            {
                return false;
            }
        }
        return true;
    }

    // Construction order picks the loop, and the first subdivision before that span starts it.
    [[nodiscard]] usize findLoopStart(usize span) const noexcept
    {
        usize start = span;
        while (isContinuation(getPrevious(start), start) == true)
        {
            start = getPrevious(start);
        }
        return start;
    }

    [[nodiscard]] Status addLoop(usize start) noexcept
    {
        const usize first = Result.Segments.GetSize();
        PlanarLoop record{ .FirstSegment = first };
        usize span = start;
        do
        {
            if (isContinuation(getPrevious(span), span) == false)
            {
                addSegment(span, record);
            }
            Data.Spans[span].IsVisited = true;
            span = getNext(span);
        } while (span != start);
        const usize end = Result.Segments.GetSize();
        float64 turning = 0;
        for (usize i = first; i < end; ++i)
        {
            const usize next = i + 1 < end ? i + 1 : first;
            Result.Segments[i].EndVertex = next;
            Result.Vertices[next].IncomingSegment = i;
            const Vector2d tangent = Result.Segments[i].Tangent;
            const Vector2d nextTangent = Result.Segments[next].Tangent;
            turning += math::Atan2(Cross(tangent, nextTangent), Dot(tangent, nextTangent));
            if (Dot(Result.Vertices[next].Position - Result.Vertices[i].Position, tangent) <= 0)
            {
                return ReportLocation(DiagnosticOrNull,
                                      Status::UnsupportedPrecision,
                                      "Side",
                                      Input.Root,
                                      Result.Vertices[i].Position);
            }
        }
        record.SegmentCount = end - first;
        record.IsOpening = turning > 0; // One full turn in either direction for a simple closed contour.
        Result.Loops.Add(record);
        Result.CornerCount += record.CornerCount;
        return Status::Success;
    }

    // Starts the next segment of the loop under construction at the beginning of this span.
    void addSegment(usize current, PlanarLoop& inoutLoop) noexcept
    {
        const Span& span = Data.Spans[current];
        const usize loop = Result.Loops.GetSize();
        const usize index = Result.Segments.GetSize();
        Vector2d tangent = internal::GetSideDirection(Data.Shapes[span.Side / SIDE_COUNT], span.Side % SIDE_COUNT);
        if (span.IsReversed == true)
        {
            tangent = internal::RotateQuarter(tangent, 2);
        }
        const bool isCorner =
            internal::AreSidesParallel(Data.Shapes, Data.Spans[getPrevious(current)].Side, span.Side) == false;
        Result.Vertices.Add(
        {
            .Position = GetPosition(Data.Points[span.BeginPoint]),
            .Loop = loop,
            .OutgoingSegment = index,
            .IsCorner = isCorner,
        });
        Result.Segments.Add(
        {
            .Loop = loop,
            .BeginVertex = index,
            .Tangent = tangent,
            .OccupiedDirection = internal::RotateQuarter(tangent, SIDE_COUNT - 1),
            .FirstSource = Result.Sources.GetSize(),
            .SourceCount = span.SourceCount,
        });
        for (usize i = 0; i < span.SourceCount; ++i)
        {
            Result.Sources.Add(Data.SpanSources[span.FirstSource + i]);
        }
        inoutLoop.CornerCount += isCorner == true ? 1 : 0;
    }
};

[[nodiscard]] bool TryNarrow(Vector2d position, Vector2d& outNarrowed) noexcept
{
    float32 u = 0;
    float32 v = 0;
    if (math::TryConvertToFloat32(position.X, u) == false || math::TryConvertToFloat32(position.Y, v) == false)
    {
        return false;
    }
    outNarrowed = {static_cast<float64>(u), static_cast<float64>(v)};
    return true;
}

struct SideProbe final
{
    float64 Side = 0; // Positive to the left.
    bool IsBeside = false;
};

[[nodiscard]] SideProbe ProbeSide(Vector2d point, Vector2d begin, Vector2d end) noexcept
{
    const Vector2d side = end - begin;
    const float64 along = Dot(point - begin, side);
    return {Cross(side, point - begin), along >= 0 && along <= Dot(side, side)};
}

[[nodiscard]] bool HasSameSign(float64 first, float64 second) noexcept
{
    return (first > 0) == (second > 0) && (first < 0) == (second < 0);
}

// Narrowing moves vertices. The topology survives when every side keeps a length and no vertex reaches or crosses
// a side it does not end.
[[nodiscard]] bool IsRetainedInFloat32(const PlanarContours& contours, usize vertex) noexcept
{
    const PlanarVertex& record = contours.Vertices[vertex];
    Vector2d narrowed;
    if (TryNarrow(record.Position, narrowed) == false)
    {
        return false;
    }
    for (usize i = 0; i < contours.Segments.GetSize(); ++i)
    {
        const PlanarSegment& segment = contours.Segments[i];
        const Vector2d begin = contours.Vertices[segment.BeginVertex].Position;
        const Vector2d end = contours.Vertices[segment.EndVertex].Position;
        Vector2d narrowedBegin;
        Vector2d narrowedEnd;
        if (TryNarrow(begin, narrowedBegin) == false || TryNarrow(end, narrowedEnd) == false ||
            narrowedBegin == narrowedEnd)
        {
            return false;
        }
        if (i == record.IncomingSegment || i == record.OutgoingSegment)
        {
            continue;
        }
        const SideProbe wide = ProbeSide(record.Position, begin, end);
        const SideProbe narrow = ProbeSide(narrowed, narrowedBegin, narrowedEnd);
        if ((wide.IsBeside == true || narrow.IsBeside == true) &&
            (narrow.Side == 0 || HasSameSign(wide.Side, narrow.Side) == false))
        {
            return false;
        }
    }
    if (record.IsCorner == false)
    {
        return true;
    }
    const PlanarSegment& incoming = contours.Segments[record.IncomingSegment];
    const PlanarSegment& outgoing = contours.Segments[record.OutgoingSegment];
    Vector2d before;
    Vector2d after;
    return TryNarrow(contours.Vertices[incoming.BeginVertex].Position, before) == true &&
           TryNarrow(contours.Vertices[outgoing.EndVertex].Position, after) == true &&
           HasSameSign(Cross(incoming.Tangent, outgoing.Tangent), Cross(narrowed - before, after - narrowed)) == true;
}

[[nodiscard]] Status CheckFloat32(const PlanarConstruction& input,
                                  uint64 work,
                                  uint64 workLimit,
                                  PlanarContours& inoutContours,
                                  GeometryDiagnostic* diagnosticOrNull) noexcept
{
    work += static_cast<uint64>(inoutContours.Vertices.GetSize()) * inoutContours.Segments.GetSize();
    if (work > workLimit)
    {
        return ReportPlanar(diagnosticOrNull,
                            Status::BudgetExceeded,
                            "MaxContourWork",
                            input.Root,
                            static_cast<float64>(work),
                            static_cast<float64>(workLimit));
    }
    for (usize i = 0; i < inoutContours.Vertices.GetSize(); ++i)
    {
        if (IsRetainedInFloat32(inoutContours, i) == false)
        {
            return ReportLocation(diagnosticOrNull,
                                  Status::UnsupportedPrecision,
                                  "Float32",
                                  input.Root,
                                  inoutContours.Vertices[i].Position);
        }
    }
    inoutContours.RequiredWork = static_cast<usize>(work);
    return Status::Success;
}

[[nodiscard]] bool AreInstancePathsEqual(const PlanarContours& first,
                                         usize firstInstance,
                                         const PlanarContours& second,
                                         usize secondInstance) noexcept
{
    for (;;)
    {
        const PlanarInstance& left = first.Instances[firstInstance];
        const PlanarInstance& right = second.Instances[secondInstance];
        if (left.Id != right.Id || left.Copy != right.Copy || (firstInstance == 0) != (secondInstance == 0))
        {
            return false;
        }
        if (firstInstance == 0)
        {
            return true;
        }
        firstInstance = left.Parent;
        secondInstance = right.Parent;
    }
}

[[nodiscard]] bool AreContributorsEqual(const PlanarContours& first,
                                        usize firstSegment,
                                        const PlanarContours& second,
                                        usize secondSegment) noexcept
{
    const PlanarSegment& left = first.Segments[firstSegment];
    const PlanarSegment& right = second.Segments[secondSegment];
    if (left.SourceCount != right.SourceCount)
    {
        return false;
    }
    for (usize i = 0; i < left.SourceCount; ++i)
    {
        const PlanarContourSource& leftSource = first.Sources[left.FirstSource + i];
        const PlanarContourSource& rightSource = second.Sources[right.FirstSource + i];
        if (leftSource.Side != rightSource.Side ||
            AreInstancePathsEqual(first, leftSource.Instance, second, rightSource.Instance) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] math::Vector3d TransformDirection(const PlanarFrame& frame, Vector2d direction) noexcept
{
    return frame.UWorld * direction.X + frame.VWorld * direction.Y;
}
} // namespace

GeometryStatus TryEvaluatePlanarContours(const PlanarConstruction& construction,
                                         PlanarContours& outContours,
                                         GeometryDiagnostic* diagnosticOrNull) noexcept
{
    Status status = internal::ValidatePlanarTable(construction, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    if (construction.IsStrictSlitScreen == true)
    {
        return ReportPlanar(diagnosticOrNull, Status::UnsupportedRepresentation, "StrictSlits", construction.Root);
    }
    const internal::PlanarVisit root{ .Node = construction.Root };
    RectangleLeaves counter{construction, diagnosticOrNull, nullptr};
    internal::PlanarExpansion<RectangleLeaves> preflight{construction, diagnosticOrNull, counter};
    status = preflight.Expand(root);
    if (status != Status::Success)
    {
        return status;
    }
    ContourPlan plan{ .Instances = preflight.InstanceCount, .Rectangles = counter.RectangleCount };
    status = CheckBytes(plan.GetExpansionBytes(), construction, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    Scratch scratch;
    PlanarContours candidate;
    if (scratch.Left.TryEnsureCapacity(preflight.InstanceCount) == false ||
        scratch.Right.TryEnsureCapacity(preflight.InstanceCount) == false ||
        scratch.ShapeOfInstance.TryEnsureCapacity(preflight.InstanceCount) == false ||
        scratch.Shapes.TryEnsureCapacity(counter.RectangleCount) == false ||
        candidate.Instances.TryEnsureCapacity(preflight.InstanceCount) == false)
    {
        return ReportPlanar(diagnosticOrNull, Status::OutOfMemory, "Storage", construction.Root);
    }
    RectangleLeaves leaves{construction, diagnosticOrNull, &scratch};
    internal::PlanarExpansion<RectangleLeaves> expansion{construction,
                                                         diagnosticOrNull,
                                                         leaves,
                                                         &candidate.Instances,
                                                         &scratch.Left};
    status = expansion.Expand(root);
    if (status != Status::Success)
    {
        return status;
    }
    // Rectangles are clear infinitely far away, so the expansion already combined the unbounded membership.
    candidate.IsOccupiedAtInfinity = scratch.Left[0].IsOccupied;
    for (const PlanarState& state : scratch.Left)
    {
        scratch.Right.Add({state.Node});
    }

    const usize workLimit = math::Min(construction.MaxContourWork, MAX_PLANAR_CONTOUR_WORK);
    internal::PlanarArranger planner{scratch.Shapes, workLimit, diagnosticOrNull};
    status = planner.PrepareErrors();
    if (status == Status::Success)
    {
        status = planner.Run();
    }
    if (status != Status::Success)
    {
        return status;
    }
    plan.Points = planner.PointCount;
    plan.Incidences = planner.IncidenceCount;
    plan.Spans = planner.IncidenceCount - scratch.Shapes.GetSize() * SIDE_COUNT;
    plan.Sources = planner.SourceBound;
    const uint64 work =
        planner.Work + plan.Spans * (2 * static_cast<uint64>(scratch.Shapes.GetSize()) + plan.Instances);
    if (work > workLimit)
    {
        return ReportPlanar(diagnosticOrNull,
                            Status::BudgetExceeded,
                            "MaxContourWork",
                            construction.Root,
                            static_cast<float64>(work),
                            static_cast<float64>(workLimit));
    }
    status = CheckBytes(plan.GetBytes(), construction, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    const usize spanCount = static_cast<usize>(plan.Spans);
    if (scratch.Points.TryEnsureCapacity(planner.PointCount) == false ||
        scratch.Links.TryEnsureCapacity(planner.PointCount) == false ||
        scratch.Incidences.TryEnsureCapacity(planner.IncidenceCount) == false ||
        scratch.Spans.TryEnsureCapacity(spanCount) == false ||
        scratch.SpanSources.TryEnsureCapacity(planner.SourceBound) == false ||
        candidate.Segments.TryEnsureCapacity(spanCount) == false ||
        candidate.Vertices.TryEnsureCapacity(spanCount) == false ||
        candidate.Sources.TryEnsureCapacity(planner.SourceBound) == false ||
        candidate.Loops.TryEnsureCapacity(static_cast<usize>(plan.GetLoops())) == false)
    {
        return ReportPlanar(diagnosticOrNull, Status::OutOfMemory, "Storage", construction.Root);
    }
    internal::PlanarArranger arranger{scratch.Shapes,
                                      workLimit,
                                      diagnosticOrNull,
                                      &scratch.Points,
                                      &scratch.Incidences};
    status = arranger.Run();
    ContourBuilder builder{construction, diagnosticOrNull, scratch, candidate};
    if (status == Status::Success)
    {
        status = builder.AddSpans();
    }
    if (status == Status::Success)
    {
        status = builder.AddLoops();
    }
    candidate.RequiredWork = static_cast<usize>(work);
    if (status == Status::Success && construction.ShouldCheckFloat32 == true)
    {
        status = CheckFloat32(construction, work, workLimit, candidate, diagnosticOrNull);
    }
    if (status == Status::Success)
    {
        candidate.Frame = construction.Frame;
        candidate.RequiredBytes = static_cast<usize>(plan.GetBytes());
        outContours = Move(candidate);
    }
    return status;
}

bool IsPlanarOccupied(const PlanarContours& contours, math::Vector2d position) noexcept
{
    bool isOccupied = contours.IsOccupiedAtInfinity;
    for (const PlanarSegment& segment : contours.Segments)
    {
        const Vector2d begin = contours.Vertices[segment.BeginVertex].Position;
        const Vector2d end = contours.Vertices[segment.EndVertex].Position;
        const float64 side = Cross(segment.Tangent, position - begin);
        if (side == 0 && Dot(position - begin, segment.Tangent) >= 0 && Dot(position - end, segment.Tangent) <= 0)
        {
            return true;
        }
        // Count the sides crossed by the ray toward increasing u. Half-open ranges count each vertex once.
        const bool isRising = end.Y > begin.Y;
        if ((begin.Y > position.Y) != (end.Y > position.Y) && (isRising == true ? side > 0 : side < 0))
        {
            isOccupied = isOccupied == false;
        }
    }
    return isOccupied;
}

PlanarSegmentWorld GetPlanarSegmentWorld(const PlanarContours& contours, usize segment) noexcept
{
    const PlanarSegment& record = contours.Segments[segment];
    const PlanarFrame& frame = contours.Frame;
    return
    {
        .BeginWorld = frame.OriginWorld + TransformDirection(frame, contours.Vertices[record.BeginVertex].Position),
        .EndWorld = frame.OriginWorld + TransformDirection(frame, contours.Vertices[record.EndVertex].Position),
        .OccupiedDirectionWorld = TransformDirection(frame, record.OccupiedDirection),
    };
}

bool TryGetPlanarCornerWorld(const PlanarContours& contours, usize vertex, PlanarCornerWorld& outCorner) noexcept
{
    const PlanarVertex& record = contours.Vertices[vertex];
    if (record.IsCorner == false)
    {
        return false;
    }
    const PlanarFrame& frame = contours.Frame;
    const Vector2d incoming = contours.Segments[record.IncomingSegment].Tangent;
    outCorner =
    {
        .PositionWorld = frame.OriginWorld + TransformDirection(frame, record.Position),
        .FirstDirectionWorld = TransformDirection(frame, contours.Segments[record.OutgoingSegment].Tangent),
        .SecondDirectionWorld = TransformDirection(frame, internal::RotateQuarter(incoming, 2)),
        .NormalWorld = Cross(frame.UWorld, frame.VWorld),
    };
    return true;
}

bool HasSamePlanarSegmentKey(const PlanarContours& first,
                             usize firstSegment,
                             const PlanarContours& second,
                             usize secondSegment) noexcept
{
    const PlanarSegment& left = first.Segments[firstSegment];
    const PlanarSegment& right = second.Segments[secondSegment];
    return AreContributorsEqual(first, firstSegment, second, secondSegment) == true &&
           HasSamePlanarVertexKey(first, left.BeginVertex, second, right.BeginVertex) == true &&
           HasSamePlanarVertexKey(first, left.EndVertex, second, right.EndVertex) == true;
}

bool HasSamePlanarVertexKey(const PlanarContours& first,
                            usize firstVertex,
                            const PlanarContours& second,
                            usize secondVertex) noexcept
{
    const PlanarVertex& left = first.Vertices[firstVertex];
    const PlanarVertex& right = second.Vertices[secondVertex];
    return AreContributorsEqual(first, left.IncomingSegment, second, right.IncomingSegment) == true &&
           AreContributorsEqual(first, left.OutgoingSegment, second, right.OutgoingSegment) == true;
}

GeometryStatus CheckPlanarConsumer(const PlanarContours& contours,
                                   const PlanarConsumer& consumer,
                                   PlanarCoverage coverage,
                                   GeometryDiagnostic* diagnosticOrNull) noexcept
{
    if (contours.Segments.IsEmpty() == false && consumer.HasFiniteSides == false)
    {
        return ReportPlanar(diagnosticOrNull, Status::UnsupportedRepresentation, "FiniteSides", 0);
    }
    if (contours.CornerCount != 0 && consumer.HasCornerTerms == false && coverage != PlanarCoverage::SidesOnly)
    {
        return ReportPlanar(diagnosticOrNull, Status::UnsupportedRepresentation, "CornerTerms", 0);
    }
    return Status::Success;
}
} // namespace ludus::foundation::geometry
