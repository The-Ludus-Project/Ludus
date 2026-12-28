#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <limits>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::foundation::geometry;
using Operation = PlanarOperation;
using Side = PlanarSide;
using Status = GeometryStatus;
constexpr usize BYTE_BUDGET = 1U << 20U;
constexpr usize NODE_COUNT = 6;
using Nodes = StaticArray<PlanarNode, NODE_COUNT>;

Nodes MakeScreen() noexcept
{
    return {{
        {1, Operation::Plane},
        {2, Operation::Strip, 0, 0, 0, 0.04},
        { .Id = 3, .Operation = Operation::LinearArray, .First = 1, .Count = 2, .Pitch = 0.2 },
        {4, Operation::Difference, 0, 2},
        {5, Operation::HalfPlane, 0, 0, -0.12, 0, Side::Negative},
        {6, Operation::HalfPlane, 0, 0, 0.12},
    }};
}

PlanarConstruction MakeInput(const Nodes& nodes) noexcept
{
    return { .Nodes = nodes, .Root = 3, .MaxBytes = BYTE_BUDGET };
}

// Direct evaluation for interior probes, independent of event sorting, ties and interval search.
bool EvaluateAt(usize index, const Nodes& nodes, float64 u) noexcept
{
    const PlanarNode& node = nodes[index];
    if (node.IsEnabled == false)
    {
        return EvaluateAt(node.First, nodes, u);
    }
    switch (node.Operation)
    {
        case Operation::Plane:
            return true;
        case Operation::HalfPlane:
            return node.Side == Side::Negative ? u < node.CentreU : u > node.CentreU;
        case Operation::Strip:
            return math::Abs(u - node.CentreU) < node.Width / 2;
        case Operation::Difference:
            return EvaluateAt(node.First, nodes, u) == true && EvaluateAt(node.Second, nodes, u) == false;
        case Operation::Intersection:
            return EvaluateAt(node.First, nodes, u) == true && EvaluateAt(node.Second, nodes, u) == true;
        case Operation::Union:
            return EvaluateAt(node.First, nodes, u) == true || EvaluateAt(node.Second, nodes, u) == true;
        case Operation::LinearArray:
            for (usize i = 0; i < node.Count; ++i)
            {
                const float64 start = node.IsCentred == true ? static_cast<float64>(node.Count - 1) / 2 : 0;
                if (EvaluateAt(node.First, nodes, u - (static_cast<float64>(i) - start) * node.Pitch) == true)
                {
                    return true;
                }
            }
            return false;
        case Operation::Rectangle:
        case Operation::Disk:
            return false; // Not constant along v. These constructions never reach the parallel evaluator.
    }
    return false;
}

void CheckScreen(const PlanarRegion& region)
{
    constexpr usize EDGE_COUNT = 4;
    constexpr StaticArray<float64, EDGE_COUNT> EXPECTED{{-0.12, -0.08, 0.08, 0.12}};
    REQUIRE(region.Intervals.GetSize() == 3);
    CHECK(region.Intervals[0].Lower.IsInfinite == true);
    CHECK(region.Intervals[2].Upper.IsInfinite == true);
    REQUIRE(region.Boundaries.GetSize() == EDGE_COUNT);
    for (usize i = 0; i < EDGE_COUNT; ++i)
    {
        const PlanarBoundary& edge = region.Boundaries[i];
        CHECK(math::Abs(edge.U - EXPECTED[i]) < 1e-15);
        CHECK(edge.OccupiedSide == (i % 2 == 0 ? Side::Negative : Side::Positive));
        CHECK(IsPlanarOccupied(region, edge.U) == true);
    }
    CHECK(IsPlanarOccupied(region, 0) == true);
    CHECK(IsPlanarOccupied(region, -0.1) == false);
    CHECK(IsPlanarOccupied(region, 0.1) == false);
}
} // namespace

TEST_CASE("A double slit keeps the opaque centre and four oriented lines", "[geometry][planar]")
{
    Nodes nodes = MakeScreen();
    PlanarConstruction input = MakeInput(nodes);
    input.Frame = {{1, 2, 3}, {0, 1, 0}, {0, 0, 1}};
    input.IsStrictSlitScreen = true;
    PlanarRegion region;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    CheckScreen(region);
    CHECK(region.Frame.UWorld.Y == 1);
    CHECK(region.Frame.VWorld.Z == 1);
    CHECK(region.Frame.OriginWorld.Z == 3);
    REQUIRE(region.Instances[0].Id == 4);
    for (usize i = 0; i < region.Boundaries.GetSize(); ++i)
    {
        const PlanarBoundary& edge = region.Boundaries[i];
        REQUIRE(edge.SourceCount == 1);
        const PlanarSource& source = region.Sources[edge.FirstSource];
        const PlanarInstance& leaf = region.Instances[source.Instance];
        CHECK(source.Side != edge.OccupiedSide);
        CHECK(leaf.Id == 2);
        CHECK(leaf.Copy == i / 2);
        CHECK(region.Instances[leaf.Parent].Id == 3);
    }

    // The same screen from two exterior half-planes and one opaque central strip.
    input.IsStrictSlitScreen = false;
    nodes[1].Width = 0.16;
    nodes[2] = {3, Operation::Union, 4, 5};
    nodes[3] = {4, Operation::Union, 1, 2};
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    CheckScreen(region);
}

TEST_CASE("Centred and forward arrays agree with direct membership across pitch and count edits", "[geometry][planar]")
{
    Nodes nodes = MakeScreen();
    PlanarConstruction input = MakeInput(nodes);
    PlanarRegion region;
    input.IsStrictSlitScreen = true;
    nodes[1].CentreU = 1;
    nodes[1].Width = 0.5;
    for (usize count = 1; count <= 17; ++count)
    {
        nodes[2].Count = count;
        nodes[2].Pitch = count == 1 ? 0 : 1.5;
        for (usize mode = 0; mode < 2; ++mode)
        {
            nodes[2].IsCentred = mode == 0;
            REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
            REQUIRE(region.Boundaries.GetSize() == count * 2);
            for (int32 step = -120; step <= 120; ++step)
            {
                const float64 u = step * 0.25 - 0.125;
                REQUIRE(IsPlanarOccupied(region, u) == EvaluateAt(input.Root, nodes, u));
            }
            for (usize i = 0; i < count; ++i)
            {
                const PlanarSource& source = region.Sources[region.Boundaries[i * 2].FirstSource];
                CHECK(region.Instances[source.Instance].Copy == i);
            }
        }
    }
    nodes[2].IsEnabled = false;
    nodes[1].CentreU = 0;
    nodes[1].Width = 0.05;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    REQUIRE(region.Boundaries.GetSize() == 2);
    CHECK(region.Boundaries[0].U == -0.025);
    CHECK(region.Boundaries[1].U == 0.025);
}

TEST_CASE("Nested Boolean operations match direct membership on every span in either operand order",
          "[geometry][planar]")
{
    Nodes nodes = MakeScreen();
    nodes[1].Width = 2;
    nodes[2] = {3, Operation::Strip, 0, 0, 0, 2};
    nodes[4] = {5, Operation::Difference, 0, 1};
    nodes[5] = {6, Operation::Difference, 0, 3};
    PlanarConstruction input = MakeInput(nodes);
    PlanarRegion region;
    constexpr usize OPERATION_COUNT = 3;
    constexpr StaticArray<Operation, OPERATION_COUNT> OPERATIONS{
        {Operation::Difference, Operation::Intersection, Operation::Union}};
    for (const Operation operation : OPERATIONS)
    {
        for (usize left = 1; left <= 2; ++left)
        {
            for (usize other = 0; other <= 1; ++other)
            {
                const usize operand = other == 0 ? 1 : 4;
                nodes[3] = {4, operation, left == 1 ? operand : 2, left == 1 ? 2 : operand};
                for (int32 step = -6; step <= 6; ++step)
                {
                    nodes[2].CentreU = step * 0.5;
                    for (usize root = 3; root <= 5; root += 2)
                    {
                        input.Root = root;
                        REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
                        usize transitions = 0;
                        bool wasOccupied = EvaluateAt(root, nodes, -6);
                        for (int32 sample = -12; sample < 12; ++sample)
                        {
                            const float64 u = sample * 0.5 + 0.25;
                            const bool isOccupied = EvaluateAt(root, nodes, u);
                            REQUIRE(IsPlanarOccupied(region, u) == isOccupied);
                            if (isOccupied != wasOccupied)
                            {
                                REQUIRE(transitions < region.Boundaries.GetSize());
                                const PlanarBoundary& edge = region.Boundaries[transitions++];
                                REQUIRE(edge.U == u - 0.25);
                                REQUIRE(edge.OccupiedSide == (isOccupied == true ? Side::Positive : Side::Negative));
                            }
                            wasOccupied = isOccupied;
                        }
                        REQUIRE(region.Boundaries.GetSize() == transitions);
                    }
                }
            }
        }
    }
}

TEST_CASE("Coincident contributors survive only through changing branches", "[geometry][planar]")
{
    Nodes nodes = MakeScreen();
    nodes[2] = {3, Operation::Strip, 0, 0, 0, 0.04};
    nodes[3] = {4, Operation::Union, 1, 2};
    PlanarConstruction input = MakeInput(nodes);
    PlanarRegion region;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    REQUIRE(region.Boundaries.GetSize() == 2);
    for (const PlanarBoundary& edge : region.Boundaries)
    {
        REQUIRE(edge.SourceCount == 2);
        CHECK(region.Instances[region.Sources[edge.FirstSource].Instance].Id == 2);
        CHECK(region.Instances[region.Sources[edge.FirstSource + 1].Instance].Id == 3);
    }
    nodes[3].Operation = Operation::Difference;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    CHECK(region.Intervals.IsEmpty() == true);
    CHECK(region.Boundaries.IsEmpty() == true);
    nodes[4] = {5, Operation::Union, 3, 2};
    input.Root = 4;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    REQUIRE(region.Boundaries.GetSize() == 2);
    CHECK(region.Sources.GetSize() == 2);
    nodes[4] = {5, Operation::Difference, 0, 3};
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    CHECK(region.Boundaries.IsEmpty() == true);
    REQUIRE(region.Intervals.GetSize() == 1);
    CHECK(region.Intervals[0].Lower.IsInfinite == true);
    CHECK(region.Intervals[0].Upper.IsInfinite == true);
}

TEST_CASE("Strict slit validation rejects contact, overlap and duplicates before regularization", "[geometry][planar]")
{
    Nodes nodes = MakeScreen();
    PlanarConstruction input = MakeInput(nodes);
    PlanarRegion region;
    nodes[2].Count = 7;
    for (usize divisor = 1; divisor <= 2; ++divisor)
    {
        nodes[2].Pitch = nodes[1].Width / static_cast<float64>(divisor);
        input.IsStrictSlitScreen = false;
        REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
        REQUIRE(region.Boundaries.GetSize() == 2);
        input.IsStrictSlitScreen = true;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidDomain);
        CHECK(region.Boundaries.GetSize() == 2);
    }
    nodes[2] = {3, Operation::Union, 1, 1};
    CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidDomain);
    nodes[2].Operation = Operation::Intersection;
    CHECK(TryEvaluatePlanarRegion(input, region) == Status::UnsupportedRepresentation);
}

TEST_CASE("Nested copies preserve their path and enforce exact expansion, depth and storage limits",
          "[geometry][planar]")
{
    Nodes nodes = MakeScreen();
    nodes[4] = { .Id = 5, .Operation = Operation::LinearArray, .First = 2, .Count = 3, .Pitch = 1 };
    nodes[3].Second = 4;
    PlanarConstruction input = MakeInput(nodes);
    input.MaxInstances = 12;
    input.MaxDepth = 4;
    PlanarRegion region;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    REQUIRE(region.Instances.GetSize() == input.MaxInstances);
    REQUIRE(region.Boundaries.GetSize() == 12);
    for (usize i = 0; i < region.Sources.GetSize(); ++i)
    {
        const PlanarInstance& strip = region.Instances[region.Sources[i].Instance];
        const PlanarInstance& inner = region.Instances[strip.Parent];
        CHECK(inner.Id == 3);
        CHECK(inner.Copy == i / 4);
        CHECK(strip.Copy == (i / 2) % 2);
        CHECK(region.Instances[inner.Parent].Id == 5);
    }
    input.MaxBytes = region.RequiredBytes;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    --input.MaxBytes;
    GeometryDiagnostic diagnostic;
    CHECK(TryEvaluatePlanarRegion(input, region, &diagnostic) == Status::BudgetExceeded);
    CHECK(diagnostic.RangeStart == static_cast<float64>(region.RequiredBytes));
    ++input.MaxBytes;
    --input.MaxInstances;
    CHECK(TryEvaluatePlanarRegion(input, region) == Status::BudgetExceeded);
    ++input.MaxInstances;
    --input.MaxDepth;
    CHECK(TryEvaluatePlanarRegion(input, region) == Status::BudgetExceeded);
    ++input.MaxDepth;
    nodes[4].Count = std::numeric_limits<usize>::max();
    CHECK(TryEvaluatePlanarRegion(input, region) == Status::BudgetExceeded);
    REQUIRE(region.Boundaries.GetSize() == 12);
}

TEST_CASE("Invalid trees, dimensions and relative orientation never replace a valid region", "[geometry][planar]")
{
    Nodes nodes = MakeScreen();
    PlanarConstruction input = MakeInput(nodes);
    PlanarRegion region;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    SECTION("Invalid references and identities")
    {
        nodes[2].First = 3;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidTopology);
        nodes[2].First = NODE_COUNT;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidTopology);
        nodes[2].First = 1;
        nodes[2].Id = 1;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidTopology);
        input.Nodes = {nullptr, NODE_COUNT};
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidTopology);
        input.Nodes = {};
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidTopology);
    }
    SECTION("Frame")
    {
        input.Frame.UWorld = input.Frame.VWorld;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::DegenerateFrame);
        input.Frame.UWorld = {2, 0, 0};
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::DegenerateFrame);
        input.Frame = {};
        nodes[1].RotationRadians = 1e-15;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::UnsupportedRepresentation);
    }
    SECTION("Dimensions")
    {
        nodes[2].Count = 0;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidArgument);
        nodes[2].Count = 2;
        nodes[2].Pitch = 0;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidArgument);
        nodes[2].Pitch = -1;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidArgument);
        nodes[2].Pitch = std::numeric_limits<float64>::infinity();
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::NonFiniteInput);
        input.Root = 1;
        nodes[1].Width = 0;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidArgument);
        nodes[1].Width = -1;
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::InvalidArgument);
        nodes[1].Width = std::numeric_limits<float64>::quiet_NaN();
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::NonFiniteInput);
        nodes[1].Width = 1;
        nodes[1].CentreU = std::numeric_limits<float64>::infinity();
        CHECK(TryEvaluatePlanarRegion(input, region) == Status::NonFiniteInput);
    }
    CheckScreen(region);
}

TEST_CASE("Precision checks distinguish a small opaque gap from true contact", "[geometry][planar]")
{
    Nodes nodes = MakeScreen();
    PlanarConstruction input = MakeInput(nodes);
    PlanarRegion region;
    nodes[1].CentreU = 1;
    nodes[1].Width = 0.5;
    nodes[2].Pitch = 0.5 + 1e-10;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    REQUIRE(region.Boundaries.GetSize() == 4);
    CHECK(IsPlanarOccupied(region, 1) == true);
    input.ShouldCheckFloat32 = true;
    CHECK(TryEvaluatePlanarRegion(input, region) == Status::UnsupportedPrecision);
    input.ShouldCheckFloat32 = false;
    nodes[1].CentreU = 1e10;
    CHECK(TryEvaluatePlanarRegion(input, region) == Status::UnsupportedPrecision);
    nodes[1].CentreU = 1e30;
    CHECK(TryEvaluatePlanarRegion(input, region) == Status::UnsupportedPrecision);
    nodes[1].CentreU = std::numeric_limits<float64>::max();
    nodes[1].Width = std::numeric_limits<float64>::max();
    CHECK(TryEvaluatePlanarRegion(input, region) == Status::OutOfRange);
    CHECK(region.Boundaries.GetSize() == 4);
}

TEST_CASE("The expansion ceiling admits the last copy and never truncates the next", "[geometry][planar]")
{
    Nodes nodes = MakeScreen();
    PlanarConstruction input = MakeInput(nodes);
    constexpr usize SCREEN_OPERATIONS = 3; // Root difference, supporting plane and array.
    constexpr usize COUNT = MAX_PLANAR_INSTANCES - SCREEN_OPERATIONS;
    constexpr usize LARGE_SCREEN_BYTES = 64U << 20U;
    input.MaxBytes = LARGE_SCREEN_BYTES;
    input.IsStrictSlitScreen = true;
    nodes[2].Count = COUNT;
    PlanarRegion region;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    REQUIRE(region.Boundaries.GetSize() == 2 * COUNT);
    ++nodes[2].Count;
    GeometryDiagnostic diagnostic;
    REQUIRE(TryEvaluatePlanarRegion(input, region, &diagnostic) == Status::BudgetExceeded);
    CHECK(diagnostic.RangeEnd == static_cast<float64>(COUNT));
    REQUIRE(region.Boundaries.GetSize() == 2 * COUNT);
    --nodes[2].Count;
    nodes[2].Pitch = nodes[1].Width;
    input.IsStrictSlitScreen = false;
    REQUIRE(TryEvaluatePlanarRegion(input, region) == Status::Success);
    REQUIRE(region.Boundaries.GetSize() == 2);
}
