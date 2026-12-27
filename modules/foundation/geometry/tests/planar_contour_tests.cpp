#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/geometry/planar_contour.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <cstring>
#include <limits>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::foundation::geometry;
using math::Vector2d;
using math::Vector3d;
using Operation = PlanarOperation;
using RectangleSide = PlanarRectangleSide;
using Status = GeometryStatus;
constexpr usize BYTE_BUDGET = 16U << 20U;
constexpr usize NODE_COUNT = 8;
constexpr usize RECTANGLE_SIDES = 4;
constexpr float64 POSITION_TOLERANCE = 1e-15;
constexpr float64 OBLIQUE_TOLERANCE = 1e-12;
using Nodes = StaticArray<PlanarNode, NODE_COUNT>;

PlanarNode MakeRectangle(uint64 id, Vector2d centre, float64 width, float64 height, float64 rotation = 0) noexcept
{
    return
    {
        .Id = id,
        .Operation = Operation::Rectangle,
        .CentreU = centre.X,
        .Width = width,
        .RotationRadians = rotation,
        .CentreV = centre.Y,
        .Height = height,
    };
}

// Index 4 is the infinite screen, 5 the plate, 6 the screen with a second cut and 7 the union of both cuts.
Nodes MakeAperture() noexcept
{
    return {{
        {1, Operation::Plane},
        MakeRectangle(2, {}, 0.1, 0.06),
        MakeRectangle(3, {}, 0.2, 0.14),
        MakeRectangle(4, {0.05, 0}, 0.04, 0.02),
        {5, Operation::Difference, 0, 1},
        {6, Operation::Difference, 2, 1},
        {7, Operation::Difference, 0, 7},
        {8, Operation::Union, 1, 3},
    }};
}

bool IsProperty(const GeometryDiagnostic& diagnostic, const char* property) noexcept
{
    return std::strcmp(diagnostic.Property, property) == 0;
}

PlanarConstruction MakeInput(const Nodes& nodes, usize root) noexcept
{
    return { .Nodes = nodes, .Root = root, .MaxBytes = BYTE_BUDGET };
}

bool IsNear(Vector2d first, Vector2d second, float64 tolerance = POSITION_TOLERANCE) noexcept
{
    return math::Abs(first.X - second.X) <= tolerance && math::Abs(first.Y - second.Y) <= tolerance;
}

bool IsNear(Vector3d first, Vector3d second) noexcept
{
    return Length(first - second) <= POSITION_TOLERANCE;
}

// Direct evaluation for probes away from every side, independent of the arrangement and its identities.
bool EvaluateAt(usize index, const Nodes& nodes, Vector2d point) noexcept
{
    const PlanarNode& node = nodes[index];
    if (node.IsEnabled == false)
    {
        return EvaluateAt(node.First, nodes, point);
    }
    const float64 cosine = math::Cos(node.RotationRadians);
    const float64 sine = math::Sin(node.RotationRadians);
    switch (node.Operation)
    {
        case Operation::Plane:
            return true;
        case Operation::Rectangle: {
            const Vector2d offset = point - Vector2d{node.CentreU, node.CentreV};
            return math::Abs(offset.X * cosine + offset.Y * sine) < node.Width / 2 &&
                   math::Abs(offset.Y * cosine - offset.X * sine) < node.Height / 2;
        }
        case Operation::Difference:
            return EvaluateAt(node.First, nodes, point) == true && EvaluateAt(node.Second, nodes, point) == false;
        case Operation::Intersection:
            return EvaluateAt(node.First, nodes, point) == true && EvaluateAt(node.Second, nodes, point) == true;
        case Operation::Union:
            return EvaluateAt(node.First, nodes, point) == true || EvaluateAt(node.Second, nodes, point) == true;
        case Operation::LinearArray:
            for (usize i = 0; i < node.Count; ++i)
            {
                const float64 start = node.IsCentred == true ? static_cast<float64>(node.Count - 1) / 2 : 0;
                const float64 shift = (static_cast<float64>(i) - start) * node.Pitch;
                if (EvaluateAt(node.First, nodes, point - Vector2d{cosine, sine} * shift) == true)
                {
                    return true;
                }
            }
            return false;
        case Operation::HalfPlane:
        case Operation::Strip:
        case Operation::Disk:
            return false;
    }
    return false;
}

// Invariants every result keeps, whatever the construction.
void CheckIncidence(const PlanarContours& contours)
{
    REQUIRE(contours.Vertices.GetSize() == contours.Segments.GetSize());
    usize next = 0;
    usize corners = 0;
    for (usize loop = 0; loop < contours.Loops.GetSize(); ++loop)
    {
        const PlanarLoop& record = contours.Loops[loop];
        REQUIRE(record.FirstSegment == next);
        REQUIRE(record.SegmentCount >= 3);
        usize loopCorners = 0;
        for (usize i = 0; i < record.SegmentCount; ++i)
        {
            const usize index = next + i;
            const usize following = next + (i + 1) % record.SegmentCount;
            const PlanarSegment& segment = contours.Segments[index];
            const PlanarVertex& end = contours.Vertices[segment.EndVertex];
            REQUIRE(segment.Loop == loop);
            REQUIRE(segment.BeginVertex == index);
            REQUIRE(segment.EndVertex == following);
            REQUIRE(contours.Vertices[index].Loop == loop);
            REQUIRE(contours.Vertices[index].OutgoingSegment == index);
            REQUIRE(end.IncomingSegment == index);
            REQUIRE(segment.SourceCount > 0);
            REQUIRE(math::Abs(Dot(segment.Tangent, segment.Tangent) - 1) <= OBLIQUE_TOLERANCE);
            REQUIRE(segment.OccupiedDirection == Vector2d{segment.Tangent.Y, -segment.Tangent.X});
            const Vector2d side = end.Position - contours.Vertices[index].Position;
            REQUIRE(Dot(side, segment.Tangent) > 0);
            REQUIRE(math::Abs(Cross(side, segment.Tangent)) <= OBLIQUE_TOLERANCE);
            const float64 turn = Cross(segment.Tangent, contours.Segments[following].Tangent);
            REQUIRE(end.IsCorner == (turn != 0));
            loopCorners += end.IsCorner == true ? 1 : 0;
        }
        REQUIRE(record.CornerCount == loopCorners);
        corners += loopCorners;
        next += record.SegmentCount;
    }
    REQUIRE(next == contours.Segments.GetSize());
    REQUIRE(contours.CornerCount == corners);
}

void CheckMembership(const Nodes& nodes, usize root, const PlanarContours& contours, Vector2d point)
{
    REQUIRE(IsPlanarOccupied(contours, point) == EvaluateAt(root, nodes, point));
}

uint64 DrawBits(uint64& inoutState) noexcept
{
    // Fixed linear congruential sequence (Knuth's MMIX constants). Only repeatability matters here.
    inoutState = inoutState * 6364136223846793005ULL + 1442695040888963407ULL;
    return inoutState >> 33U;
}

usize FindSegment(const PlanarContours& from, usize segment, const PlanarContours& in) noexcept
{
    for (usize i = 0; i < in.Segments.GetSize(); ++i)
    {
        if (HasSamePlanarSegmentKey(from, segment, in, i) == true)
        {
            return i;
        }
    }
    return in.Segments.GetSize();
}
} // namespace

TEST_CASE("A rectangular opening has one inner loop with four sides and corners", "[geometry][planar][contour]")
{
    const Nodes nodes = MakeAperture();
    PlanarContours contours;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 4), contours) == Status::Success);
    CheckIncidence(contours);
    REQUIRE(contours.Loops.GetSize() == 1);
    CHECK(contours.Loops[0].IsOpening == true);
    CHECK(contours.IsOccupiedAtInfinity == true);
    REQUIRE(contours.Segments.GetSize() == RECTANGLE_SIDES);
    REQUIRE(contours.CornerCount == RECTANGLE_SIDES);

    // The walkthrough table: vertices A to D, covered directions of E0 to E3 and both rays at each corner.
    constexpr StaticArray<Vector2d, RECTANGLE_SIDES> VERTICES{
        {{-0.05, -0.03}, {0.05, -0.03}, {0.05, 0.03}, {-0.05, 0.03}}};
    constexpr StaticArray<Vector3d, RECTANGLE_SIDES> COVERED{{{0, -1, 0}, {1, 0, 0}, {0, 1, 0}, {-1, 0, 0}}};
    constexpr StaticArray<Vector3d, RECTANGLE_SIDES> FIRST{{{1, 0, 0}, {0, 1, 0}, {-1, 0, 0}, {0, -1, 0}}};
    constexpr StaticArray<Vector3d, RECTANGLE_SIDES> SECOND{{{0, 1, 0}, {-1, 0, 0}, {0, -1, 0}, {1, 0, 0}}};
    for (usize i = 0; i < RECTANGLE_SIDES; ++i)
    {
        CHECK(contours.Vertices[i].Position == VERTICES[i]);
        const PlanarSegmentWorld side = GetPlanarSegmentWorld(contours, i);
        CHECK(side.BeginWorld == Vector3d{VERTICES[i].X, VERTICES[i].Y, 0});
        CHECK(side.EndWorld ==
              Vector3d{VERTICES[(i + 1) % RECTANGLE_SIDES].X, VERTICES[(i + 1) % RECTANGLE_SIDES].Y, 0});
        CHECK(side.OccupiedDirectionWorld == COVERED[i]);
        PlanarCornerWorld corner;
        REQUIRE(TryGetPlanarCornerWorld(contours, i, corner) == true);
        CHECK(corner.PositionWorld == side.BeginWorld);
        CHECK(corner.FirstDirectionWorld == FIRST[i]);
        CHECK(corner.SecondDirectionWorld == SECOND[i]);
        CHECK(corner.NormalWorld == Vector3d{0, 0, 1});
        // The positive sweep from first to second spans the 90 degree opening.
        CHECK(Dot(Cross(corner.FirstDirectionWorld, corner.SecondDirectionWorld), corner.NormalWorld) == 1);

        const PlanarSegment& segment = contours.Segments[i];
        REQUIRE(segment.SourceCount == 1);
        const PlanarContourSource& source = contours.Sources[segment.FirstSource];
        CHECK(source.Side == static_cast<RectangleSide>(i));
        const PlanarInstance& leaf = contours.Instances[source.Instance];
        CHECK(leaf.Id == 2);
        CHECK(contours.Instances[leaf.Parent].Id == 5);
    }
}

TEST_CASE("A finite plate adds an opposite outer loop and clears the plane beyond it", "[geometry][planar][contour]")
{
    const Nodes nodes = MakeAperture();
    PlanarContours screen;
    PlanarContours plate;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 4), screen) == Status::Success);
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 5), plate) == Status::Success);
    CheckIncidence(plate);
    REQUIRE(plate.Loops.GetSize() == 2);
    CHECK(plate.Loops[0].IsOpening == false);
    CHECK(plate.Loops[1].IsOpening == true);
    CHECK(plate.IsOccupiedAtInfinity == false);
    CHECK(plate.Segments.GetSize() == 2 * RECTANGLE_SIDES);
    CHECK(plate.CornerCount == 2 * RECTANGLE_SIDES);
    for (usize i = 0; i < plate.Vertices.GetSize(); ++i)
    {
        PlanarCornerWorld corner;
        REQUIRE(TryGetPlanarCornerWorld(plate, i, corner) == true);
        // An outer corner opens 270 degrees, so the sweep from first to second is negative as a cross product.
        const float64 sweep = Dot(Cross(corner.FirstDirectionWorld, corner.SecondDirectionWorld), corner.NormalWorld);
        CHECK(sweep == (i < RECTANGLE_SIDES ? -1 : 1));
        // The covered direction leads into material and its opposite into the opening or beyond the plate.
        const PlanarSegment& segment = plate.Segments[i];
        const Vector2d middle =
            (plate.Vertices[segment.BeginVertex].Position + plate.Vertices[segment.EndVertex].Position) * 0.5;
        CHECK(IsPlanarOccupied(plate, middle) == true);
        CHECK(IsPlanarOccupied(plate, middle + segment.OccupiedDirection * 1e-9) == true);
        CHECK(IsPlanarOccupied(plate, middle - segment.OccupiedDirection * 1e-9) == false);
    }

    // Crossings of the detector controls in docs/architecture/scene-source-format.md, reflected over both axes.
    struct Probe final
    {
        Vector2d Crossing;
        bool IsScreenOpaque;
        bool IsPlateOpaque;
    };
    constexpr usize PROBE_COUNT = 8;
    constexpr StaticArray<Probe, PROBE_COUNT> PROBES{{
        {{0, 0}, false, false},
        {{0.149 / 3, 0.089 / 3}, false, false},
        {{0.05, 0}, true, true},
        {{0, 0.03}, true, true},
        {{0.05, 0.03}, true, true},
        {{0.151 / 3, 0}, true, true},
        {{0, 0.091 / 3}, true, true},
        {{0.33 / 3, 0}, true, false},
    }};
    for (const Probe& probe : PROBES)
    {
        for (usize reflection = 0; reflection < 4; ++reflection)
        {
            const Vector2d crossing{reflection % 2 == 0 ? probe.Crossing.X : -probe.Crossing.X,
                                    reflection < 2 ? probe.Crossing.Y : -probe.Crossing.Y};
            CHECK(IsPlanarOccupied(screen, crossing) == probe.IsScreenOpaque);
            CHECK(IsPlanarOccupied(plate, crossing) == probe.IsPlateOpaque);
        }
    }
}

TEST_CASE("An overlapping cut splits the right side and leaves one loop of eight", "[geometry][planar][contour]")
{
    const Nodes nodes = MakeAperture();
    PlanarContours before;
    PlanarContours after;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 4), before) == Status::Success);
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 6), after) == Status::Success);
    CheckIncidence(after);
    constexpr usize SIDES = 8;
    constexpr StaticArray<Vector2d, SIDES> EXPECTED{{
        {-0.05, -0.03},
        {0.05, -0.03},
        {0.05, -0.01},
        {0.07, -0.01},
        {0.07, 0.01},
        {0.05, 0.01},
        {0.05, 0.03},
        {-0.05, 0.03},
    }};
    REQUIRE(after.Loops.GetSize() == 1);
    REQUIRE(after.Segments.GetSize() == SIDES);
    CHECK(after.CornerCount == SIDES);
    usize rightSides = 0;
    for (usize i = 0; i < SIDES; ++i)
    {
        CHECK(IsNear(after.Vertices[i].Position, EXPECTED[i]) == true);
        REQUIRE(after.Segments[i].SourceCount == 1);
        const PlanarContourSource& source = after.Sources[after.Segments[i].FirstSource];
        const uint64 id = after.Instances[source.Instance].Id;
        rightSides += id == 2 && source.Side == RectangleSide::UpperU ? 1 : 0;
        // The hidden left side of the second cut never surfaces.
        CHECK((id == 4 && source.Side == RectangleSide::LowerU) == false);
    }
    CHECK(rightSides == 2);

    // Same root ID, so only the topology differs. The split side needs a new selection, the others keep theirs.
    Nodes renamed = nodes;
    renamed[4].Second = 7;
    renamed[6] = {7, Operation::Difference, 0, 1};
    PlanarContours single;
    PlanarContours split;
    renamed[7] = {8, Operation::Union, 1, 3};
    REQUIRE(TryEvaluatePlanarContours(MakeInput(renamed, 4), split) == Status::Success);
    renamed[7].IsEnabled = false; // Passes the first cut through under the same modifier path.
    REQUIRE(TryEvaluatePlanarContours(MakeInput(renamed, 4), single) == Status::Success);
    REQUIRE(single.Segments.GetSize() == RECTANGLE_SIDES);
    REQUIRE(split.Segments.GetSize() == SIDES);
    CHECK(FindSegment(single, 0, split) == 0);
    CHECK(FindSegment(single, 1, split) == SIDES);
    CHECK(FindSegment(single, 2, split) == 6);
    CHECK(FindSegment(single, 3, split) == 7);
    CHECK(HasSamePlanarVertexKey(single, 1, split, 1) == true);
    CHECK(HasSamePlanarVertexKey(single, 2, split, 6) == true);
    CHECK(HasSamePlanarVertexKey(single, 1, split, 2) == false);
}

TEST_CASE("Rigid placement and dimension edits keep local topology and every key", "[geometry][planar][contour]")
{
    Nodes nodes = MakeAperture();
    PlanarConstruction input = MakeInput(nodes, 5);
    PlanarContours original;
    PlanarContours edited;
    REQUIRE(TryEvaluatePlanarContours(input, original) == Status::Success);
    const auto checkKeys = [&]() {
        REQUIRE(edited.Segments.GetSize() == original.Segments.GetSize());
        for (usize i = 0; i < original.Segments.GetSize(); ++i)
        {
            CHECK(FindSegment(original, i, edited) == i);
            CHECK(HasSamePlanarVertexKey(original, i, edited, i) == true);
        }
    };

    // A reversed, tilted screen away from the origin.
    input.Frame = {{1, 2, 3}, {0, 0.6, 0.8}, {1, 0, 0}};
    REQUIRE(TryEvaluatePlanarContours(input, edited) == Status::Success);
    checkKeys();
    for (usize i = 0; i < original.Vertices.GetSize(); ++i)
    {
        const Vector2d local = original.Vertices[i].Position;
        CHECK(edited.Vertices[i].Position == local);
        const PlanarSegmentWorld side = GetPlanarSegmentWorld(edited, i);
        const Vector3d expected{1 + local.Y, 2 + 0.6 * local.X, 3 + 0.8 * local.X};
        CHECK(IsNear(side.BeginWorld, expected) == true);
        PlanarCornerWorld corner;
        REQUIRE(TryGetPlanarCornerWorld(edited, i, corner) == true);
        CHECK(IsNear(corner.NormalWorld, {0, 0.8, -0.6}) == true);
        // The covered direction stays tangent cross normal in every pose.
        CHECK(IsNear(side.OccupiedDirectionWorld, Cross(corner.FirstDirectionWorld, corner.NormalWorld)) == true);
    }
    input.Frame = {};

    // A quarter turn exchanges the half-extents and carries the side identities with it.
    nodes[1].RotationRadians = math::kHalfPi;
    REQUIRE(TryEvaluatePlanarContours(input, edited) == Status::Success);
    checkKeys();
    CHECK(edited.Vertices[RECTANGLE_SIDES].Position == Vector2d{0.03, -0.05});
    CHECK(IsPlanarOccupied(edited, {0.04, 0}) == true);
    CHECK(IsPlanarOccupied(edited, {0, 0.04}) == false);
    constexpr usize TURN_COUNT = 9;
    for (usize i = 0; i < TURN_COUNT; ++i)
    {
        const float64 turns = static_cast<float64>(i) - 4;
        nodes[1].RotationRadians = math::DegreesToRadians(90 * turns);
        REQUIRE(TryEvaluatePlanarContours(input, edited) == Status::Success);
        checkKeys();
        const float64 halfU = i % 2 == 0 ? 0.05 : 0.03;
        for (usize corner = RECTANGLE_SIDES; corner < edited.Vertices.GetSize(); ++corner)
        {
            CHECK(math::Abs(edited.Vertices[corner].Position.X) == halfU);
        }
    }

    // Oblique placement, new dimensions and a new centre.
    nodes[1] = MakeRectangle(2, {0.01, -0.005}, 0.07, 0.03, 0.4);
    REQUIRE(TryEvaluatePlanarContours(input, edited) == Status::Success);
    checkKeys();
    CheckIncidence(edited);
}

TEST_CASE("Random lattice constructions match an independent cell and edge control", "[geometry][planar][contour]")
{
    constexpr int32 EXTENT = 9;
    constexpr usize GRID = 2 * EXTENT + 2; // Cells from -EXTENT - 1 to EXTENT, one layer beyond every side.
    constexpr usize LEAF_COUNT = 5;
    constexpr usize TRIAL_COUNT = 4000;
    constexpr StaticArray<Operation, 3> OPERATIONS{{Operation::Union, Operation::Difference, Operation::Intersection}};
    uint64 random = 4219;
    usize contacts = 0;
    usize openings = 0;
    usize plates = 0;
    usize subdivisions = 0;
    for (usize trial = 0; trial < TRIAL_COUNT; ++trial)
    {
        Nodes nodes;
        nodes[0] = {1, Operation::Plane};
        for (usize i = 1; i < LEAF_COUNT; ++i)
        {
            const auto lower = [&]() { return static_cast<float64>(DrawBits(random) % 6) - 3; };
            const float64 width = static_cast<float64>(DrawBits(random) % 5 + 1);
            const float64 height = static_cast<float64>(DrawBits(random) % 5 + 1);
            const Vector2d centre{lower() + width / 2, lower() + height / 2};
            nodes[i] = MakeRectangle(i + 1, centre, width, height);
        }
        // A random left-leaning tree over the leaves, starting from the plane or from the first rectangle.
        usize root = trial % 2;
        for (usize i = LEAF_COUNT; i < NODE_COUNT; ++i)
        {
            const usize operand = 1 + (i - LEAF_COUNT + trial % 2) % (LEAF_COUNT - 1);
            const Operation operation = OPERATIONS[DrawBits(random) % OPERATIONS.GetSize()];
            const bool isSwapped = DrawBits(random) % 4 == 0;
            nodes[i] = {i + 1, operation, isSwapped == true ? operand : root, isSwapped == true ? root : operand};
            root = i;
        }

        const auto isOpaque = [&](usize column, usize row) {
            const Vector2d centre{static_cast<float64>(column) - EXTENT - 0.5,
                                  static_cast<float64>(row) - EXTENT - 0.5};
            return EvaluateAt(root, nodes, centre);
        };
        StaticArray<StaticArray<bool, GRID>, GRID> cells{};
        for (usize column = 0; column < GRID; ++column)
        {
            for (usize row = 0; row < GRID; ++row)
            {
                cells[column][row] = isOpaque(column, row);
            }
        }
        usize edges = 0;
        usize corners = 0;
        bool hasContact = false;
        for (usize column = 1; column < GRID; ++column)
        {
            for (usize row = 1; row < GRID; ++row)
            {
                const bool isLowerLeft = cells[column - 1][row - 1];
                const bool isLowerRight = cells[column][row - 1];
                const bool isUpperLeft = cells[column - 1][row];
                const bool isUpperRight = cells[column][row];
                edges += (isUpperLeft != isUpperRight ? 1 : 0) + (isLowerRight != isUpperRight ? 1 : 0);
                const usize opaque = (isLowerLeft ? 1U : 0U) + (isLowerRight ? 1U : 0U) + (isUpperLeft ? 1U : 0U) +
                                     (isUpperRight ? 1U : 0U);
                corners += opaque % 2;
                hasContact = hasContact == true || (opaque == 2 && isLowerLeft == isUpperRight);
            }
        }

        PlanarContours contours;
        GeometryDiagnostic diagnostic;
        const Status status = TryEvaluatePlanarContours(MakeInput(nodes, root), contours, &diagnostic);
        if (hasContact == true)
        {
            REQUIRE(status == Status::InvalidTopology);
            const usize column = static_cast<usize>(diagnostic.RangeStart + EXTENT + 1);
            const usize row = static_cast<usize>(diagnostic.RangeEnd + EXTENT + 1);
            REQUIRE(cells[column - 1][row - 1] == cells[column][row]);
            REQUIRE(cells[column - 1][row] == cells[column][row - 1]);
            REQUIRE(cells[column][row] != cells[column][row - 1]);
            ++contacts;
            continue;
        }
        REQUIRE(status == Status::Success);
        CheckIncidence(contours);
        REQUIRE(contours.IsOccupiedAtInfinity == cells[0][0]);
        REQUIRE(contours.CornerCount == corners);
        subdivisions += contours.Vertices.GetSize() - contours.CornerCount;
        float64 length = 0;
        for (const PlanarSegment& segment : contours.Segments)
        {
            const Vector2d begin = contours.Vertices[segment.BeginVertex].Position;
            const Vector2d end = contours.Vertices[segment.EndVertex].Position;
            const float64 sideLength = Dot(end - begin, segment.Tangent);
            length += sideLength;
            const usize unitCount = static_cast<usize>(sideLength); // Lattice sides have integral lengths.
            for (usize i = 0; i < unitCount; ++i)
            {
                const Vector2d middle = begin + segment.Tangent * (static_cast<float64>(i) + 0.5);
                REQUIRE(IsPlanarOccupied(contours, middle) == true);
                CheckMembership(nodes, root, contours, middle + segment.OccupiedDirection * 0.5);
                REQUIRE(EvaluateAt(root, nodes, middle + segment.OccupiedDirection * 0.5) == true);
                REQUIRE(EvaluateAt(root, nodes, middle - segment.OccupiedDirection * 0.5) == false);
            }
        }
        for (usize i = 0; i < contours.Vertices.GetSize(); ++i)
        {
            for (usize other = 0; other < i && contours.Vertices[i].IsCorner == true; ++other)
            {
                REQUIRE(HasSamePlanarVertexKey(contours, i, contours, other) == false);
            }
        }
        // Equal total length and distinct sides mean each boundary edge appears exactly once.
        REQUIRE(length == static_cast<float64>(edges));
        for (usize column = 0; column < GRID; ++column)
        {
            for (usize row = 0; row < GRID; ++row)
            {
                const Vector2d centre{static_cast<float64>(column) - EXTENT - 0.5,
                                      static_cast<float64>(row) - EXTENT - 0.5};
                REQUIRE(IsPlanarOccupied(contours, centre) == cells[column][row]);
            }
        }
        for (const PlanarLoop& loop : contours.Loops)
        {
            (loop.IsOpening == true ? openings : plates) += 1;
            float64 area = 0;
            for (usize i = 0; i < loop.SegmentCount; ++i)
            {
                const PlanarSegment& segment = contours.Segments[loop.FirstSegment + i];
                area += Cross(contours.Vertices[segment.BeginVertex].Position,
                              contours.Vertices[segment.EndVertex].Position);
            }
            REQUIRE(loop.IsOpening == (area > 0));
        }
    }
    // The sample must exercise every outcome it claims to cover.
    CHECK(contacts > 50);
    CHECK(openings > 100);
    CHECK(plates > 100);
    CHECK(subdivisions > 100);
}

TEST_CASE("Straight subdivisions keep changing operands without becoming corners", "[geometry][planar][contour]")
{
    Nodes nodes = MakeAperture();
    // Two abutting 1 x 2 openings. Their shared side disappears and both long sides change owner halfway.
    nodes[1] = MakeRectangle(2, {-0.5, 0}, 1, 2);
    nodes[3] = MakeRectangle(4, {0.5, 0}, 1, 2);
    PlanarContours contours;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 6), contours) == Status::Success);
    CheckIncidence(contours);
    REQUIRE(contours.Loops.GetSize() == 1);
    REQUIRE(contours.Segments.GetSize() == RECTANGLE_SIDES + 2);
    CHECK(contours.CornerCount == RECTANGLE_SIDES);
    CHECK(IsPlanarOccupied(contours, {0, 0}) == false);
    for (usize i = 0; i < contours.Vertices.GetSize(); ++i)
    {
        PlanarCornerWorld corner;
        const bool isMiddle = contours.Vertices[i].Position.X == 0;
        CHECK(contours.Vertices[i].IsCorner != isMiddle);
        CHECK(TryGetPlanarCornerWorld(contours, i, corner) != isMiddle);
        // A subdivision leaves the caller's record alone.
        CHECK((corner.NormalWorld == Vector3d{}) == isMiddle);
    }

    // The same operand on both sides of a covered notch joins again. The cut lies inside the first opening.
    nodes[3] = MakeRectangle(4, {-0.5, 0}, 0.5, 2);
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 6), contours) == Status::Success);
    CheckIncidence(contours);
    CHECK(contours.CornerCount == RECTANGLE_SIDES);
    // Both long sides coincide with the notch in the middle, so they carry one, two and one contributors.
    REQUIRE(contours.Segments.GetSize() == RECTANGLE_SIDES + 4);
    REQUIRE(contours.Segments[1].SourceCount == 2);
    CHECK(contours.Instances[contours.Sources[contours.Segments[1].FirstSource].Instance].Id == 2);
    CHECK(contours.Instances[contours.Sources[contours.Segments[1].FirstSource + 1].Instance].Id == 4);
    nodes[3].Height = 1;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 6), contours) == Status::Success);
    CHECK(contours.Segments.GetSize() == RECTANGLE_SIDES);
}

TEST_CASE("Coincident, covered and empty regions keep their membership", "[geometry][planar][contour]")
{
    Nodes nodes = MakeAperture();
    PlanarContours contours;
    for (const float64 rotation : {0.0, 0.3})
    {
        nodes[1].RotationRadians = rotation;
        nodes[3] = nodes[1];
        nodes[3].Id = 4;
        REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 6), contours) == Status::Success);
        CheckIncidence(contours);
        REQUIRE(contours.Segments.GetSize() == RECTANGLE_SIDES);
        for (const PlanarSegment& segment : contours.Segments)
        {
            REQUIRE(segment.SourceCount == 2);
            CHECK(contours.Instances[contours.Sources[segment.FirstSource].Instance].Id == 2);
            CHECK(contours.Instances[contours.Sources[segment.FirstSource + 1].Instance].Id == 4);
        }
        // Equal operands cancel to a clear plane.
        nodes[7].Operation = Operation::Difference;
        REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 7), contours) == Status::Success);
        CHECK(contours.Loops.IsEmpty() == true);
        CHECK(contours.IsOccupiedAtInfinity == false);
        CHECK(IsPlanarOccupied(contours, {}) == false);
        // Subtracting that empty cut leaves an opaque plane.
        REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 6), contours) == Status::Success);
        CHECK(contours.Loops.IsEmpty() == true);
        CHECK(contours.IsOccupiedAtInfinity == true);
        CHECK(IsPlanarOccupied(contours, {}) == true);
        nodes[7].Operation = Operation::Union;
    }
    // Contact along a side has no area, so the intersection is empty.
    nodes[1] = MakeRectangle(2, {-0.5, 0}, 1, 1);
    nodes[3] = MakeRectangle(4, {0.5, 0}, 1, 1);
    nodes[7].Operation = Operation::Intersection;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 7), contours) == Status::Success);
    CHECK(contours.Loops.IsEmpty() == true);
    // Contact at a corner is ambiguous for a union and still empty for an intersection.
    nodes[3].CentreV = 1;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 7), contours) == Status::Success);
    CHECK(contours.Loops.IsEmpty() == true);
    nodes[7].Operation = Operation::Union;
    GeometryDiagnostic diagnostic;
    CHECK(TryEvaluatePlanarContours(MakeInput(nodes, 7), contours, &diagnostic) == Status::InvalidTopology);
    CHECK(diagnostic.RangeStart == 0);
    CHECK(diagnostic.RangeEnd == 0.5);
    CHECK(contours.Loops.IsEmpty() == true);
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 0), contours) == Status::Success);
    CHECK(contours.IsOccupiedAtInfinity == true);
}

TEST_CASE("Oblique cuts match independent membership and analytic polygons", "[geometry][planar][contour]")
{
    Nodes nodes = MakeAperture();
    PlanarContours contours;
    // Two unit-inradius squares an eighth of a turn apart overlap in a regular octagon.
    nodes[1] = MakeRectangle(2, {3, -2}, 2, 2);
    nodes[3] = MakeRectangle(4, {3, -2}, 2, 2, math::kHalfPi / 2);
    nodes[7].Operation = Operation::Intersection;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 7), contours) == Status::Success);
    CheckIncidence(contours);
    constexpr usize OCTAGON_SIDES = 8;
    REQUIRE(contours.Loops.GetSize() == 1);
    REQUIRE(contours.CornerCount == OCTAGON_SIDES);
    REQUIRE(contours.Segments.GetSize() == OCTAGON_SIDES);
    for (const PlanarSegment& segment : contours.Segments)
    {
        const Vector2d side =
            contours.Vertices[segment.EndVertex].Position - contours.Vertices[segment.BeginVertex].Position;
        CHECK(math::Abs(math::Sqrt(Dot(side, side)) - 2 * (math::Sqrt(2.0) - 1)) < OBLIQUE_TOLERANCE);
    }
    nodes[7].Operation = Operation::Union;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 7), contours) == Status::Success);
    CHECK(contours.CornerCount == 2 * OCTAGON_SIDES);

    constexpr usize TRIAL_COUNT = 1500;
    constexpr usize PROBE_COUNT = 40;
    constexpr float64 EDGE_OFFSET = 1e-9;
    uint64 random = 90;
    const auto draw = [&](float64 lower, float64 upper) {
        return lower + (upper - lower) * static_cast<float64>(DrawBits(random)) * 0x1p-31;
    };
    usize crossings = 0;
    for (usize trial = 0; trial < TRIAL_COUNT; ++trial)
    {
        for (const usize leaf : {usize{1}, usize{2}, usize{3}})
        {
            nodes[leaf] =
                MakeRectangle(leaf + 1, {draw(-1, 1), draw(-1, 1)}, draw(0.1, 2.5), draw(0.1, 2.5), draw(-7, 7));
        }
        // Keep one operand aligned with the frame in half of the trials.
        nodes[2].RotationRadians = trial % 2 == 0 ? 0 : nodes[2].RotationRadians;
        nodes[7].Operation = trial % 3 == 0 ? Operation::Difference : Operation::Union;
        nodes[6] = {7, Operation::Difference, trial % 5 == 0 ? 0U : 2U, 7};
        REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 6), contours) == Status::Success);
        CheckIncidence(contours);
        crossings += contours.CornerCount > 2 * RECTANGLE_SIDES ? 1 : 0;
        for (usize i = 0; i < PROBE_COUNT; ++i)
        {
            CheckMembership(nodes, 6, contours, {draw(-3, 3), draw(-3, 3)});
        }
        for (const PlanarSegment& segment : contours.Segments)
        {
            const Vector2d begin = contours.Vertices[segment.BeginVertex].Position;
            const Vector2d end = contours.Vertices[segment.EndVertex].Position;
            const Vector2d middle = (begin + end) * 0.5;
            REQUIRE(EvaluateAt(6, nodes, middle + segment.OccupiedDirection * EDGE_OFFSET) == true);
            REQUIRE(EvaluateAt(6, nodes, middle - segment.OccupiedDirection * EDGE_OFFSET) == false);
        }
    }
    CHECK(crossings > 100);
}

TEST_CASE("Arrays repeat rectangles along any direction with copy identities", "[geometry][planar][contour]")
{
    Nodes nodes = MakeAperture();
    nodes[1] = MakeRectangle(2, {0.5, 0}, 0.4, 0.2);
    nodes[3] =
    {
        .Id = 4,
        .Operation = Operation::LinearArray,
        .First = 1,
        .Count = 3,
        .Pitch = 1,
        .RotationRadians = 0,
    };
    nodes[6] =
    {
        .Id = 7,
        .Operation = Operation::LinearArray,
        .First = 3,
        .Count = 4,
        .Pitch = 1,
        .RotationRadians = 0,
    };
    nodes[7] = {8, Operation::Difference, 0, 6};
    PlanarContours contours;
    for (const float64 rotation : {math::kHalfPi, 0.7})
    {
        nodes[6].RotationRadians = rotation;
        REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 7), contours) == Status::Success);
        CheckIncidence(contours);
        constexpr usize COPIES = 12;
        REQUIRE(contours.Loops.GetSize() == COPIES);
        for (usize loop = 0; loop < COPIES; ++loop)
        {
            const PlanarSegment& segment = contours.Segments[contours.Loops[loop].FirstSegment];
            const PlanarInstance& leaf = contours.Instances[contours.Sources[segment.FirstSource].Instance];
            CHECK(leaf.Copy == loop % 3);
            CHECK(contours.Instances[leaf.Parent].Copy == loop / 3);
            for (usize other = 0; other < loop; ++other)
            {
                const usize first = contours.Loops[other].FirstSegment;
                CHECK(HasSamePlanarSegmentKey(contours, segment.BeginVertex, contours, first) == false);
            }
        }
        for (int32 column = -30; column <= 30; ++column)
        {
            for (int32 row = -30; row <= 30; ++row)
            {
                CheckMembership(nodes, 7, contours, {column * 0.1 + 0.03, row * 0.1 + 0.03});
            }
        }
    }
    // Copies at an exact pitch share a side. An oblique repeat rounds its steps, so the same contact is unresolved.
    nodes[3] = { .Id = 4, .Operation = Operation::LinearArray, .First = 1, .Count = 5, .Pitch = 0.2 };
    nodes[3].RotationRadians = math::kHalfPi;
    nodes[7].Second = 3;
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 7), contours) == Status::Success);
    CHECK(contours.Loops.GetSize() == 1);
    CHECK(contours.CornerCount == RECTANGLE_SIDES);
    nodes[1] = MakeRectangle(2, {}, 1, 1);
    nodes[3].Pitch = math::Sqrt(2.0);
    nodes[3].RotationRadians = math::kHalfPi / 2;
    CHECK(TryEvaluatePlanarContours(MakeInput(nodes, 7), contours) == Status::UnsupportedPrecision);
    CHECK(contours.CornerCount == RECTANGLE_SIDES);
}

TEST_CASE("Contours reject lines, curves and unusable dimensions without replacing a result",
          "[geometry][planar][contour]")
{
    Nodes nodes = MakeAperture();
    PlanarConstruction input = MakeInput(nodes, 4);
    PlanarContours contours;
    GeometryDiagnostic diagnostic;
    REQUIRE(TryEvaluatePlanarContours(input, contours) == Status::Success);
    const auto evaluate = [&](Status expected, const char* property) {
        CHECK(TryEvaluatePlanarContours(input, contours, &diagnostic) == expected);
        CHECK(diagnostic.Code == expected);
        CHECK(IsProperty(diagnostic, property) == true);
        CHECK(contours.Segments.GetSize() == RECTANGLE_SIDES);
    };
    SECTION("Unsupported shapes")
    {
        nodes[1].Operation = Operation::Disk;
        evaluate(Status::UnsupportedRepresentation, "Curve");
        CHECK(diagnostic.SourceElement == 1);
        nodes[1].Operation = Operation::Strip;
        evaluate(Status::UnsupportedRepresentation, "InfiniteOperand");
        nodes[1].Operation = Operation::HalfPlane;
        evaluate(Status::UnsupportedRepresentation, "InfiniteOperand");
        nodes[1].Operation = Operation::Rectangle;
        nodes[4].RotationRadians = 0.1;
        evaluate(Status::UnsupportedRepresentation, "RotationRadians");
        nodes[4].RotationRadians = 0;
        input.IsStrictSlitScreen = true;
        evaluate(Status::UnsupportedRepresentation, "StrictSlits");
    }
    SECTION("The infinite-line evaluator refuses finite operands")
    {
        PlanarRegion region;
        CHECK(TryEvaluatePlanarRegion(input, region, &diagnostic) == Status::UnsupportedRepresentation);
        CHECK(IsProperty(diagnostic, "FiniteOperand") == true);
        nodes[1].Operation = Operation::Disk;
        CHECK(TryEvaluatePlanarRegion(input, region, &diagnostic) == Status::UnsupportedRepresentation);
        CHECK(region.Instances.IsEmpty() == true);
    }
    SECTION("Dimensions")
    {
        constexpr float64 INFINITE = std::numeric_limits<float64>::infinity();
        constexpr float64 LARGEST = std::numeric_limits<float64>::max();
        nodes[1].Width = 0;
        evaluate(Status::InvalidArgument, "Width");
        nodes[1].Width = -1;
        evaluate(Status::InvalidArgument, "Width");
        nodes[1].Width = INFINITE;
        evaluate(Status::NonFiniteInput, "Width");
        nodes[1].Width = 1;
        nodes[1].Height = 0;
        evaluate(Status::InvalidArgument, "Height");
        nodes[1].Height = std::numeric_limits<float64>::quiet_NaN();
        evaluate(Status::NonFiniteInput, "Height");
        nodes[1].Height = 1;
        nodes[1].CentreV = INFINITE;
        evaluate(Status::NonFiniteInput, "CentreV");
        nodes[1].CentreV = LARGEST;
        nodes[1].Height = LARGEST;
        evaluate(Status::OutOfRange, "Corner");
        nodes[1] = MakeRectangle(2, {}, 1, 1, 2 * MAX_PLANAR_ROTATION);
        evaluate(Status::OutOfRange, "RotationRadians");
        nodes[1] = MakeRectangle(2, {LARGEST / 4, 0}, LARGEST / 4, LARGEST / 4, 0.1);
        evaluate(Status::OutOfRange, "Corner");
    }
    SECTION("Precision")
    {
        // The width vanishes beside its centre.
        nodes[1] = MakeRectangle(2, {1e30, 0}, 1, 1);
        evaluate(Status::UnsupportedPrecision, "Width");
        nodes[1] = MakeRectangle(2, {0, 1e30}, 1, 1);
        evaluate(Status::UnsupportedPrecision, "Height");
        // An oblique side must exceed the rounding of its corners.
        nodes[1] = MakeRectangle(2, {1e6, 0}, 1, 1e-9, 0.1);
        evaluate(Status::UnsupportedPrecision, "Height");
    }
    SECTION("Budgets")
    {
        input.MaxBytes = contours.RequiredBytes;
        input.MaxContourWork = contours.RequiredWork;
        REQUIRE(TryEvaluatePlanarContours(input, contours) == Status::Success);
        --input.MaxBytes;
        evaluate(Status::BudgetExceeded, "MaxBytes");
        CHECK(diagnostic.RangeStart == static_cast<float64>(contours.RequiredBytes));
        input.MaxBytes = 1;
        evaluate(Status::BudgetExceeded, "MaxBytes");
        input.MaxBytes = BYTE_BUDGET;
        --input.MaxContourWork;
        evaluate(Status::BudgetExceeded, "MaxContourWork");
        input.MaxContourWork = 1;
        evaluate(Status::BudgetExceeded, "MaxContourWork");
        input.MaxContourWork = MAX_PLANAR_CONTOUR_WORK;
        input.MaxInstances = 2;
        evaluate(Status::BudgetExceeded, "Instances");
    }
}

TEST_CASE("Small gaps stay distinct from contact and never weld", "[geometry][planar][contour]")
{
    Nodes nodes = MakeAperture();
    PlanarConstruction input = MakeInput(nodes, 6);
    PlanarContours contours;
    constexpr float64 GAP = 0x1p-40;
    nodes[1] = MakeRectangle(2, {0.5, 0}, 1, 2);
    nodes[3] = MakeRectangle(4, {1.5 + GAP, 0}, 1, 1);
    REQUIRE(TryEvaluatePlanarContours(input, contours) == Status::Success);
    CHECK(contours.Loops.GetSize() == 2);
    CHECK(IsPlanarOccupied(contours, {1 + GAP / 2, 0}) == true);
    // The gap vanishes in binary32 although every vertex stays distinct.
    input.ShouldCheckFloat32 = true;
    CHECK(TryEvaluatePlanarContours(input, contours) == Status::UnsupportedPrecision);
    nodes[3].CentreU = 1.75;
    REQUIRE(TryEvaluatePlanarContours(input, contours) == Status::Success);
    CHECK(contours.RequiredWork > 0);
    input.MaxContourWork = contours.RequiredWork;
    REQUIRE(TryEvaluatePlanarContours(input, contours) == Status::Success);
    --input.MaxContourWork;
    CHECK(TryEvaluatePlanarContours(input, contours) == Status::BudgetExceeded);
    input.MaxContourWork = MAX_PLANAR_CONTOUR_WORK;
    nodes[3].CentreU = 1e39;
    nodes[3].Width = 1e38;
    CHECK(TryEvaluatePlanarContours(input, contours) == Status::UnsupportedPrecision);
    input.ShouldCheckFloat32 = false;
    CHECK(TryEvaluatePlanarContours(input, contours) == Status::Success);

    // Equal binary64 sides with unequal exact sums hide a gap that no coordinate can represent.
    nodes[1] = MakeRectangle(2, {0.5, 0}, 1, 2);
    nodes[3] = MakeRectangle(4, {1.5, 0}, 1 - 0x1p-53, 1);
    GeometryDiagnostic diagnostic;
    CHECK(TryEvaluatePlanarContours(input, contours, &diagnostic) == Status::UnsupportedPrecision);
    CHECK(IsProperty(diagnostic, "Contact") == true);
    CHECK(diagnostic.RangeStart == 1);

    // The corner of a tilted square touches the straight side only within its rounding error.
    const float64 reach = math::Sqrt(0.5);
    nodes[3] = MakeRectangle(4, {1 + reach, 0}, 1, 1, math::kHalfPi / 2);
    CHECK(TryEvaluatePlanarContours(input, contours, &diagnostic) == Status::UnsupportedPrecision);
    CHECK(IsProperty(diagnostic, "Contact") == true);
    nodes[3].CentreU = 1 + reach + 1e-9;
    REQUIRE(TryEvaluatePlanarContours(input, contours) == Status::Success);
    CHECK(contours.Loops.GetSize() == 2);
    nodes[3].CentreU = 1 + reach - 1e-9;
    REQUIRE(TryEvaluatePlanarContours(input, contours) == Status::Success);
    CHECK(contours.Loops.GetSize() == 1);
    CheckIncidence(contours);
}

TEST_CASE("The rectangle ceiling admits the last cut and bounds the next", "[geometry][planar][contour]")
{
    Nodes nodes = MakeAperture();
    constexpr usize COLUMNS = 32;
    constexpr usize ROWS = MAX_PLANAR_RECTANGLES / COLUMNS;
    nodes[1] = MakeRectangle(2, {}, 0.5, 0.5);
    nodes[3] = { .Id = 4, .Operation = Operation::LinearArray, .First = 1, .Count = COLUMNS, .Pitch = 1 };
    nodes[6] =
    {
        .Id = 7,
        .Operation = Operation::LinearArray,
        .First = 3,
        .Count = ROWS,
        .Pitch = 1,
        .RotationRadians = math::kHalfPi,
    };
    nodes[7] = {8, Operation::Difference, 0, 6};
    PlanarConstruction input = MakeInput(nodes, 7);
    PlanarContours contours;
    REQUIRE(TryEvaluatePlanarContours(input, contours) == Status::Success);
    CHECK(contours.Loops.GetSize() == MAX_PLANAR_RECTANGLES);
    CHECK(contours.CornerCount == RECTANGLE_SIDES * MAX_PLANAR_RECTANGLES);
    ++nodes[6].Count;
    GeometryDiagnostic diagnostic;
    CHECK(TryEvaluatePlanarContours(input, contours, &diagnostic) == Status::BudgetExceeded);
    CHECK(IsProperty(diagnostic, "Rectangles") == true);
    CHECK(diagnostic.RangeEnd == static_cast<float64>(MAX_PLANAR_RECTANGLES));
    CHECK(contours.Loops.GetSize() == MAX_PLANAR_RECTANGLES);

    // Crossing bars produce quadratic intersections. The work limit stops them before the storage is reserved.
    nodes[1] = MakeRectangle(2, {}, 0.5, 1000);
    nodes[3].Count = MAX_PLANAR_RECTANGLES / 2;
    nodes[2] = MakeRectangle(3, {}, 1000, 0.5);
    nodes[6].First = 2;
    nodes[6].Count = MAX_PLANAR_RECTANGLES / 2;
    nodes[7] = {8, Operation::Union, 3, 6};
    CHECK(TryEvaluatePlanarContours(input, contours, &diagnostic) == Status::BudgetExceeded);
    CHECK(IsProperty(diagnostic, "MaxContourWork") == true);
    CHECK(diagnostic.RangeEnd == static_cast<float64>(MAX_PLANAR_CONTOUR_WORK));
}

TEST_CASE("Consumers declare finite sides and corner terms separately", "[geometry][planar][contour]")
{
    const Nodes nodes = MakeAperture();
    PlanarContours contours;
    GeometryDiagnostic diagnostic;
    // Nothing to evaluate, so any consumer covers the empty boundary.
    CHECK(CheckPlanarConsumer(contours, {}, PlanarCoverage::Complete) == Status::Success);
    REQUIRE(TryEvaluatePlanarContours(MakeInput(nodes, 4), contours) == Status::Success);
    for (const bool hasCornerTerms : {false, true})
    {
        for (const PlanarCoverage coverage : {PlanarCoverage::Complete, PlanarCoverage::SidesOnly})
        {
            // An infinite-line consumer fails even for partial coverage.
            const PlanarConsumer line{ .HasCornerTerms = hasCornerTerms };
            CHECK(CheckPlanarConsumer(contours, line, coverage, &diagnostic) == Status::UnsupportedRepresentation);
            CHECK(IsProperty(diagnostic, "FiniteSides") == true);
        }
    }
    PlanarConsumer consumer{ .HasFiniteSides = true };
    CHECK(CheckPlanarConsumer(contours, consumer, PlanarCoverage::Complete, &diagnostic) ==
          Status::UnsupportedRepresentation);
    CHECK(IsProperty(diagnostic, "CornerTerms") == true);
    CHECK(CheckPlanarConsumer(contours, consumer, PlanarCoverage::SidesOnly) == Status::Success);
    consumer.HasCornerTerms = true;
    CHECK(CheckPlanarConsumer(contours, consumer, PlanarCoverage::Complete) == Status::Success);
}
