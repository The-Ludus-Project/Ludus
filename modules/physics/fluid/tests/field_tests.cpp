#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/physics/fluid/field.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <utility>

using namespace ludus::physics::fluid;
using ludus::foundation::Array;
using ludus::foundation::float64;
using ludus::foundation::usize;

TEST_CASE("Fluid initialization and invalid mutations preserve live state", "[fluid]")
{
    Field field;
    Sample sample;
    sample.Height = 123.0;
    REQUIRE(field.TrySample({}, sample) == Status::NotReady);
    REQUIRE(sample.Height == 123.0);
    REQUIRE(field.TryInitialize({}) == Status::Success);
    REQUIRE(field.TryAddStroke({{-10.0, 0.0}, {10.0, 0.0}}) == Status::Success);
    const auto before = field.GetDiagnostics();
    auto invalid = field.GetConfig();
    invalid.Width = static_cast<usize>(-1);
    CHECK(field.TryInitialize(invalid) == Status::InvalidArgument);
    invalid = field.GetConfig();
    invalid.Depth = std::numeric_limits<float64>::quiet_NaN();
    CHECK(field.TryInitialize(invalid) == Status::InvalidArgument);
    CHECK(field.GetDiagnostics().Energy == before.Energy);
    std::array<CellState, 1> shortState{};
    CHECK(field.TryReset({}, shortState) == Status::InvalidArgument);
    Array<float64> pressure(usize{48} * 64);
    pressure.GetLast() = std::numeric_limits<float64>::infinity();
    CHECK(field.TrySetPressure(pressure) == Status::InvalidArgument);
    CHECK(field.TryAddStroke({{0, 0}, {0, 0}}) == Status::InvalidArgument);
    CHECK(field.TryAddStroke({{-30, 0}, {0, 0}}) == Status::OutsideDomain);
    CHECK(field.GetDiagnostics().Energy == before.Energy);
    StepInfo info{77, 99.0};
    CHECK(field.TryAdvance(-1.0, info) == Status::InvalidArgument);
    CHECK(info.Substeps == 77);
    CHECK(info.AdvancedSeconds == 99.0);
    CHECK(field.TrySample({30.0, 0.0}, sample) == Status::OutsideDomain);
    CHECK(sample.Height == 123.0);
    Field moved(std::move(field));
    // The public moved-from contract explicitly permits readiness queries.
    // NOLINTNEXTLINE(bugprone-use-after-move)
    CHECK_FALSE(field.IsReady());
    CHECK(moved.GetDiagnostics().Energy == before.Energy);
    CHECK(moved.TryInitialize({}) == Status::Success);
    CHECK_FALSE(moved.IsActive());
    CHECK(moved.GetDiagnostics().Energy == 0.0);
}

TEST_CASE("Momentum strokes combine and resampling does not amplify forcing", "[fluid]")
{
    Field sparse, dense;
    REQUIRE(sparse.TryInitialize({}) == Status::Success);
    REQUIRE(dense.TryInitialize({}) == Status::Success);
    REQUIRE(sparse.TryAddStroke({{-10, 0}, {10, 0}}) == Status::Success);
    for (usize i = 0; i < 100; ++i)
    {
        const float64 x = -10.0 + static_cast<float64>(i) * 0.2;
        REQUIRE(dense.TryAddStroke({{x, 0}, {x + 0.2, 0}}) == Status::Success);
    }
    CHECK(std::abs(sparse.GetDiagnostics().Energy / dense.GetDiagnostics().Energy - 1.0) < 0.005);
    REQUIRE(sparse.TryAddStroke({{10, 0}, {-10, 0}}) == Status::Success);
    CHECK(sparse.GetDiagnostics().Energy < dense.GetDiagnostics().Energy * 1e-8);
    StepInfo info;
    REQUIRE(dense.TryAdvance(1.0 / 60.0, info) == Status::Success);
    CHECK(info.AdvancedSeconds == 1.0 / 60.0);
    CHECK(dense.GetDiagnostics().MaxHeight > 0.001);
    Sample sample;
    REQUIRE(dense.TrySample({}, sample) == Status::Success);
    CHECK(sample.VelocityX > 0.0);
    CHECK(sample.DisplacementX > 0.0);
}

TEST_CASE("Closed basin conserves integrated height without clipping under strong pressure", "[fluid]")
{
    Config config;
    config.Width = 16;
    config.Height = 12;
    config.HalfExtent = {4.0, 3.0};
    config.Depth = 0.1;
    Field field;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    Array<CellState> initial(config.Width * config.Height);
    for (auto& cell : initial)
    {
        cell.Height = 0.05;
    }
    REQUIRE(field.TryReset({}, initial) == Status::Success);
    const auto mass = field.GetDiagnostics().IntegratedHeight;
    Array<float64> pressure(initial.GetSize());
    pressure[6 * config.Width + 8] = 900.0;
    REQUIRE(field.TrySetPressure(pressure) == Status::Success);
    StepInfo info;
    for (usize i = 0; i < 180; ++i)
    {
        REQUIRE(field.TryAdvance(1.0 / 60.0, info) == Status::Success);
        CHECK(field.GetDiagnostics().MinDepth >= config.MinimumDepth - 1e-10);
    }
    CHECK(std::abs(field.GetDiagnostics().IntegratedHeight - mass) < 1e-9);
    CHECK(field.GetDiagnostics().MaxHeight > 0.05);
    REQUIRE(field.TrySetPressure({}) == Status::Success);
    const auto energy = field.GetDiagnostics().Energy;
    for (usize i = 0; i < 60; ++i)
    {
        REQUIRE(field.TryAdvance(1.0 / 60.0, info) == Status::Success);
    }
    CHECK(std::isfinite(field.GetDiagnostics().Energy));
    CHECK(energy > 0.0);
}

TEST_CASE("Solid masks isolate basins and reject a stroke before any partial forcing", "[fluid]")
{
    Config config;
    config.Width = 16;
    config.Height = 12;
    config.HalfExtent = {8, 6};
    Field field;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    Array<ludus::foundation::uint8> solid(config.Width * config.Height);
    for (usize y = 0; y < config.Height; ++y)
    {
        solid[y * config.Width + 8] = 1;
    }
    REQUIRE(field.TryReset(solid) == Status::Success);
    CHECK(field.TryAddStroke({{-6, 0}, {6, 0}}) == Status::SolidCell);
    CHECK(field.TryAddStroke({{0.5, 0.5}, {6, 0}}) == Status::SolidCell);
    CHECK(field.GetDiagnostics().Energy == 0.0);
    REQUIRE(field.TryAddStroke({{-6, 0}, {-3, 0}, 1.5, 0.2, 1.0}) == Status::Success);
    StepInfo info;
    for (usize i = 0; i < 120; ++i)
    {
        REQUIRE(field.TryAdvance(1.0 / 60.0, info) == Status::Success);
    }
    for (usize y = 0; y < config.Height; ++y)
    {
        CHECK_FALSE(field.IsFluid(8, y));
        for (usize x = 9; x < config.Width; ++x)
        {
            CHECK(field.GetCell(x, y).Height == 0.0);
        }
    }
    Sample sample;
    sample.Height = 42.0;
    CHECK(field.TrySample({0.5, 0.5}, sample) == Status::SolidCell);
    CHECK(sample.Height == 42.0);
    CHECK(std::abs(field.GetDiagnostics().IntegratedHeight) < 1e-9);
}

TEST_CASE("Resolution and step budget are explicit and adaptive", "[fluid]")
{
    Field field;
    Config config;
    config.Width = 8;
    config.Height = 6;
    config.HalfExtent = {0.1, 0.1};
    config.MaxSubsteps = 1;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    REQUIRE(field.TryAddStroke({{-0.05, 0}, {0.05, 0}, 0.02, 0.005, 1.0}) == Status::Success);
    float64 limit = 0.0;
    REQUIRE(field.TryGetStepLimit(limit) == Status::Success);
    CHECK(limit > 0.0);
    StepInfo info;
    CHECK(field.TryAdvance(0.1, info) == Status::WorkLimit);
    CHECK(info.Substeps == 1);
    CHECK(info.AdvancedSeconds > 0.0);
    CHECK(info.AdvancedSeconds < 0.1);
    config.MaxSubsteps = 4096;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    Array<CellState> initial(48);
    initial[3 * config.Width + 4].Height = 0.1;
    REQUIRE(field.TryReset({}, initial) == Status::Success);
    REQUIRE(field.TryAdvance(0.05, info) == Status::Success);
    CHECK(info.Substeps > 1);
    CHECK(std::isfinite(field.GetDiagnostics().Energy));
    CHECK(field.GetDiagnostics().MinDepth > 0.0);
    CHECK(std::abs(field.GetDiagnostics().IntegratedHeight - 0.1 * (0.2 / 8.0) * (0.2 / 6.0)) < 1e-10);
}

TEST_CASE("A flat resting lake and tiny corner intersections respect the mask", "[fluid]")
{
    Config config;
    config.Width = 4;
    config.Height = 4;
    config.HalfExtent = {2, 2};
    Field field;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    std::array<uint8, 16> mask{};
    mask[2 * 4 + 2] = 1;
    std::array<CellState, 16> initial{};
    for (auto& cell : initial)
    {
        cell.Height = 0.25;
    }
    REQUIRE(field.TryReset(mask, initial) == Status::Success);
    StepInfo info;
    REQUIRE(field.TryAdvance(0.25, info) == Status::Success);
    CHECK(field.GetCell(1, 1).Height == 0.25);
    Sample sample;
    REQUIRE(field.TrySample({-0.5, -0.5}, sample) == Status::Success);
    CHECK(sample.VelocityX == 0.0);
    CHECK(sample.VelocityY == 0.0);
    const auto before = field.GetDiagnostics().Energy;
    // Only a 0.002 m interval lies inside cell (2,2); regular point sampling misses it.
    CHECK(field.TryAddStroke({{-0.5, 0.501}, {0.501, -0.5}}) == Status::SolidCell);
    CHECK(field.GetDiagnostics().Energy == before);
    mask.fill(1);
    REQUIRE(field.TryReset(mask) == Status::Success);
    CHECK(field.GetDiagnostics().MinDepth == 0.0);
    CHECK_FALSE(field.IsActive());
}

TEST_CASE("Fixed boundary inputs are atomic and reset restores closed walls", "[fluid]")
{
    Field field;
    CHECK(field.TrySetBoundaryFaces({}) == Status::NotReady);
    Config config;
    constexpr usize SIDE = 4;
    config.Width = SIDE;
    config.Height = SIDE;
    config.HalfExtent = {2.0, 2.0};
    config.Depth = 1.0;
    config.MaxSpeed = 2.0;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    Array<uint8> mask(SIDE * SIDE);
    mask[0] = 1;
    REQUIRE(field.TryReset(mask) == Status::Success);
    BoundaryFace inlet{BoundarySide::East, 1, 2.0, -1.0};
    REQUIRE(field.TrySetBoundaryFaces({&inlet, 1}) == Status::Success);
    inlet.NormalVelocity = 0.0;
    const BoundaryFace solid{BoundarySide::West, 0, 1.0, 1.0};
    CHECK(field.TrySetBoundaryFaces({&solid, 1}) == Status::SolidCell);
    CHECK(field.TrySetBoundaryFaces({nullptr, 1}) == Status::InvalidArgument);
    const ludus::foundation::StaticArray<BoundaryFace, 2> duplicate = {inlet, inlet};
    CHECK(field.TrySetBoundaryFaces(duplicate) == Status::InvalidArgument);
    constexpr float64 INVALID_SPEED = 2.5;
    constexpr float64 INVALID_DEPTH = 18.0;
    constexpr uint8 INVALID_SIDE = 9;
    const float64 invalid = std::numeric_limits<float64>::quiet_NaN();
    for (const BoundaryFace& face : {BoundaryFace{BoundarySide::West, SIDE, 1.0, 1.0},
                                     BoundaryFace{static_cast<BoundarySide>(INVALID_SIDE), 0, 1.0, 1.0},
                                     BoundaryFace{BoundarySide::East, 1, 0.0, 1.0},
                                     BoundaryFace{BoundarySide::East, 1, INVALID_DEPTH, 1.0},
                                     BoundaryFace{BoundarySide::East, 1, invalid, 1.0},
                                     BoundaryFace{BoundarySide::East, 1, 1.0, invalid},
                                     BoundaryFace{BoundarySide::East, 1, 1.0, -INVALID_SPEED}})
    {
        CHECK(field.TrySetBoundaryFaces({&face, 1}) == Status::InvalidArgument);
    }
    // The east face points left on inflow. Before stepping the next face is at rest.
    Sample sample;
    constexpr Point EAST_CENTER{1.5, -0.5};
    REQUIRE(field.TrySample(EAST_CENTER, sample) == Status::Success);
    CHECK(sample.VelocityX == -0.5);
    StepInfo info;
    constexpr float64 DURATION = 0.125;
    constexpr float64 TOLERANCE = 1e-12;
    REQUIRE(field.TryAdvance(DURATION, info) == Status::Success);
    CHECK(info.Substeps > 1);
    CHECK(std::abs(info.RealizedInflow - 2.0 * DURATION) < TOLERANCE);
    CHECK(std::abs(field.GetDiagnostics().IntegratedHeight - info.RealizedInflow) < TOLERANCE);
    REQUIRE(field.TrySetBoundaryFaces({}) == Status::Success);
    REQUIRE(field.TryAdvance(DURATION, info) == Status::Success);
    CHECK(info.RequestedInflow == 0.0);
    CHECK(std::abs(field.GetDiagnostics().IntegratedHeight - 2.0 * DURATION) < TOLERANCE);
    REQUIRE(field.TrySetBoundaryFaces({&solid, 1}) == Status::SolidCell);
    REQUIRE(field.TryReset() == Status::Success);
    REQUIRE(field.TrySetBoundaryFaces({&solid, 1}) == Status::Success);
    REQUIRE(field.TryReset() == Status::Success);
    REQUIRE(field.TryAdvance(DURATION, info) == Status::Success);
    CHECK(info.Substeps == 0);
    CHECK(info.RequestedOutflow == 0.0);
}

TEST_CASE("Outlet discharge respects the local speed cap and shares water with interior transport", "[fluid]")
{
    constexpr usize SIDE = 4;
    constexpr float64 STEP = 0.0625;
    constexpr float64 TOLERANCE = 1e-12;
    Config config;
    config.Width = SIDE;
    config.Height = SIDE;
    config.HalfExtent = {2.0, 2.0};
    config.Depth = 1.0;
    config.MaxSpeed = 1.0;
    config.Gravity = 1.0;
    config.MomentumDamping = 0.0;
    Field field;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    const BoundaryFace outlet{BoundarySide::South, 0, 2.0, 1.0};
    REQUIRE(field.TrySetBoundaryFaces({&outlet, 1}) == Status::Success);
    StepInfo info;
    REQUIRE(field.TryAdvance(STEP, info) == Status::Success);
    CHECK(info.RequestedOutflow == 2.0 * STEP);
    CHECK(info.RealizedOutflow == STEP);
    CHECK(field.GetCell(0, 0).Height == -STEP);

    // The east-going interior speed self-advects from 1 toward a closed west wall.
    constexpr float64 RESERVE = 0.03125;
    config.MinimumDepth = config.Depth - RESERVE;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    Array<float64> u(SIDE * (SIDE + 1));
    Array<float64> v(SIDE * (SIDE + 1));
    u[1] = 1.0;
    REQUIRE(field.TrySetVelocity(u, v) == Status::Success);
    REQUIRE(field.TrySetBoundaryFaces({&outlet, 1}) == Status::Success);
    REQUIRE(field.TryAdvance(STEP, info) == Status::Success);
    const float64 interior = field.GetCell(1, 0).Height;
    CHECK(interior > 0.0);
    CHECK(info.RealizedOutflow > interior);
    CHECK(std::abs(interior + info.RealizedOutflow - RESERVE) < TOLERANCE);
    CHECK(std::abs(field.GetDiagnostics().MinDepth - config.MinimumDepth) < TOLERANCE);
    CHECK(std::abs(field.GetDiagnostics().IntegratedHeight + info.RealizedOutflow) < TOLERANCE);
}

TEST_CASE("Sustained supply can exceed the initial basin volume bound", "[fluid]")
{
    constexpr usize SIDE = 4;
    constexpr float64 INLET_DEPTH = 16.0;
    constexpr float64 SPEED = 100.0;
    constexpr float64 SECONDS = 0.25;
    constexpr float64 TOLERANCE = 1e-10;
    Config config;
    config.Width = SIDE;
    config.Height = SIDE;
    config.HalfExtent = {2.0, 2.0};
    config.Depth = 1.0;
    config.Gravity = 1.0;
    config.MaxSpeed = SPEED;
    Field field;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    Array<uint8> mask(SIDE * SIDE);
    for (usize i = 1; i < mask.GetSize(); ++i)
    {
        mask[i] = 1;
    }
    REQUIRE(field.TryReset(mask) == Status::Success);
    const BoundaryFace source{BoundarySide::West, 0, INLET_DEPTH, -SPEED};
    REQUIRE(field.TrySetBoundaryFaces({&source, 1}) == Status::Success);
    StepInfo info;
    REQUIRE(field.TryAdvance(SECONDS, info) == Status::Success);
    constexpr float64 VOLUME = SECONDS * SPEED * INLET_DEPTH;
    CHECK(std::abs(info.RealizedInflow - VOLUME) < TOLERANCE);
    CHECK(std::abs(field.GetDiagnostics().MinDepth - (config.Depth + VOLUME)) < TOLERANCE);
}

namespace
{
/// Fixed step the settling cases advance by, in seconds.
constexpr float64 SETTLE_STEP = 1.0 / 60.0;
/// Upper bound on steps before a damped wake must settle.
constexpr usize MAX_SETTLE_STEPS = usize{60} * 30;

Config MakeSettlingConfig()
{
    Config config;
    config.Width = 16;
    config.Height = 12;
    config.HalfExtent = {4.0, 3.0};
    config.Depth = 0.5;
    config.MaxSpeed = 4.0;
    config.MomentumDamping = 0.5;
    config.SettleSpeed = 0.001;
    config.SettleHeight = 0.0005;
    return config;
}

/// Advance until the field stops. Returns the steps taken, or MAX_SETTLE_STEPS when it never settled.
usize AdvanceUntilSettled(Field& inoutField)
{
    StepInfo info;
    for (usize step = 0; step < MAX_SETTLE_STEPS; ++step)
    {
        REQUIRE(inoutField.TryAdvance(SETTLE_STEP, info) == Status::Success);
        REQUIRE(info.AdvancedSeconds == SETTLE_STEP);
        if (inoutField.IsActive() == false)
        {
            return step + 1;
        }
    }
    return MAX_SETTLE_STEPS;
}
} // namespace

TEST_CASE("Calm water settles without changing its volume and wakes on forcing", "[fluid]")
{
    const Config config = MakeSettlingConfig();
    Field field;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    REQUIRE(field.TryAddStroke({{-1.0, 0.0}, {1.0, 0.0}, 0.75, 0.25, 0.5}) == Status::Success);
    REQUIRE(field.IsActive() == true);
    const usize steps = AdvanceUntilSettled(field);
    REQUIRE(steps < MAX_SETTLE_STEPS);
    // Settling needs an unbroken calm period, never a single quiet step.
    CHECK(static_cast<float64>(steps) * SETTLE_STEP >= SETTLE_SECONDS);

    const Diagnostics settled = field.GetDiagnostics();
    CHECK(std::abs(settled.IntegratedHeight) < 1e-12);
    CHECK(settled.MaxHeight <= config.SettleHeight);
    CHECK(settled.MaxDivergence == 0.0);
    CHECK(settled.MaxCurl == 0.0);
    const CellState cell = field.GetCell(8, 6);
    CHECK(cell.Foam == 0.0);
    CHECK(cell.DisplacementX != 0.0);

    // Time passes without solver work, and the state stays put.
    StepInfo info;
    REQUIRE(field.TryAdvance(0.25, info) == Status::Success);
    CHECK(info.Substeps == 0);
    CHECK(info.AdvancedSeconds == 0.25);
    CHECK(field.GetCell(8, 6).Height == cell.Height);
    CHECK(field.GetCell(8, 6).DisplacementX == cell.DisplacementX);

    REQUIRE(field.TryAddStroke({{-1.0, 0.0}, {1.0, 0.0}, 0.75, 0.25, 0.5}) == Status::Success);
    CHECK(field.IsActive() == true);
    REQUIRE(field.TryAdvance(SETTLE_STEP, info) == Status::Success);
    CHECK(info.Substeps > 0);
}

TEST_CASE("Repeated weak forcing accumulates instead of settling away", "[fluid]")
{
    const Config config = MakeSettlingConfig();
    Field field;
    REQUIRE(field.TryInitialize(config) == Status::Success);
    // Each stroke alone changes face speeds by far less than the settling threshold.
    const Stroke weak{{0.0, 0.0}, {0.001, 0.0}, 0.75, 0.25, 0.2};
    StepInfo info;
    for (usize step = 0; step < 120; ++step)
    {
        REQUIRE(field.TryAddStroke(weak) == Status::Success);
        REQUIRE(field.TryAdvance(SETTLE_STEP, info) == Status::Success);
        REQUIRE(field.IsActive() == true);
    }
    Sample sample;
    REQUIRE(field.TrySample({0.0, 0.0}, sample) == Status::Success);
    CHECK(sample.VelocityX > config.SettleSpeed);
}

TEST_CASE("Settling matches across split advances and only runs when configured and unforced", "[fluid]")
{
    const Stroke wake{{-1.0, 0.0}, {1.0, 0.0}, 0.75, 0.25, 0.5};
    StepInfo info;
    SECTION("One substep per call settles on the same substep with the same state")
    {
        constexpr float64 LONG_STEP = 0.25;
        Config config = MakeSettlingConfig();
        Field whole;
        REQUIRE(whole.TryInitialize(config) == Status::Success);
        config.MaxSubsteps = 1;
        Field split;
        REQUIRE(split.TryInitialize(config) == Status::Success);
        REQUIRE(whole.TryAddStroke(wake) == Status::Success);
        REQUIRE(split.TryAddStroke(wake) == Status::Success);
        usize call = 0;
        for (; call < MAX_SETTLE_STEPS && whole.IsActive() == true; ++call)
        {
            REQUIRE(whole.TryAdvance(LONG_STEP, info) == Status::Success);
            const usize expected = info.Substeps;
            usize substeps = 0;
            float64 advanced = 0.0;
            Status status = Status::WorkLimit;
            while (status == Status::WorkLimit)
            {
                status = split.TryAdvance(LONG_STEP - advanced, info);
                substeps += info.Substeps;
                advanced += info.AdvancedSeconds;
            }
            REQUIRE(status == Status::Success);
            REQUIRE(substeps == expected);
            REQUIRE(split.IsActive() == whole.IsActive());
        }
        REQUIRE(call < MAX_SETTLE_STEPS);
        for (usize y = 0; y < config.Height; ++y)
        {
            for (usize x = 0; x < config.Width; ++x)
            {
                REQUIRE(split.GetCell(x, y).Height == whole.GetCell(x, y).Height);
                REQUIRE(split.GetCell(x, y).DisplacementX == whole.GetCell(x, y).DisplacementX);
            }
        }
    }
    SECTION("The default configuration never settles")
    {
        Config config = MakeSettlingConfig();
        config.SettleSpeed = Config{}.SettleSpeed;
        config.SettleHeight = Config{}.SettleHeight;
        Field field;
        REQUIRE(field.TryInitialize(config) == Status::Success);
        REQUIRE(field.TryAddStroke(wake) == Status::Success);
        CHECK(AdvanceUntilSettled(field) == MAX_SETTLE_STEPS);
    }
    SECTION("Held pressure prevents settling until it is cleared")
    {
        const Config config = MakeSettlingConfig();
        Field field;
        REQUIRE(field.TryInitialize(config) == Status::Success);
        Array<float64> pressure(config.Width * config.Height);
        pressure[0] = 1e-6;
        REQUIRE(field.TrySetPressure({pressure.GetData(), pressure.GetSize()}) == Status::Success);
        CHECK(AdvanceUntilSettled(field) == MAX_SETTLE_STEPS);
        REQUIRE(field.TrySetPressure({}) == Status::Success);
        CHECK(AdvanceUntilSettled(field) < MAX_SETTLE_STEPS);
    }
    SECTION("Boundary flow prevents settling")
    {
        const Config config = MakeSettlingConfig();
        Field field;
        REQUIRE(field.TryInitialize(config) == Status::Success);
        const BoundaryFace source{BoundarySide::West, 0, config.Depth, -1e-9};
        REQUIRE(field.TrySetBoundaryFaces({&source, 1}) == Status::Success);
        CHECK(AdvanceUntilSettled(field) == MAX_SETTLE_STEPS);
    }
    SECTION("Unusable thresholds are rejected")
    {
        Field field;
        Config config = MakeSettlingConfig();
        config.SettleSpeed = -1.0;
        CHECK(field.TryInitialize(config) == Status::InvalidArgument);
        config = MakeSettlingConfig();
        config.SettleHeight = config.Depth * 2.0;
        CHECK(field.TryInitialize(config) == Status::InvalidArgument);
        config = MakeSettlingConfig();
        config.SettleSpeed = std::numeric_limits<float64>::quiet_NaN();
        CHECK(field.TryInitialize(config) == Status::InvalidArgument);
    }
}
