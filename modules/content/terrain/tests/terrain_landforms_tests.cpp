// Landform guide rules on analytic grounds: profiles, combination, locks, conflicts, tile agreement and drainage.

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_landforms.h>
#include <ludus/content/terrain/terrain_waterways.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <limits>

namespace ludus::content::terrain
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;

constexpr TerrainFieldGrid GRID{ .Columns = 65, .Rows = 33, .SpacingXMetres = 1, .SpacingZMetres = 1 };
constexpr math::Vector2 ORIGIN{-32, -16};

template <typename ElementType, usize Count>
[[nodiscard]] BorrowedView<const ElementType> View(const ElementType (&values)[Count])
{
    return {values, Count};
}

[[nodiscard]] math::Vector2 GetPosition(const TerrainFieldGrid& grid, math::Vector2 origin, usize sample)
{
    const usize column = sample % grid.Columns;
    const usize row = sample / grid.Columns;
    return {origin.X + static_cast<float32>(column) * grid.SpacingXMetres,
            origin.Y + static_cast<float32>(row) * grid.SpacingZMetres};
}

/// An uneven ground, so an exact copy cannot be confused with a flat default.
[[nodiscard]] Array<float32> MakeGround(const TerrainFieldGrid& grid, math::Vector2 origin)
{
    Array<float32> ground;
    REQUIRE(ground.TryResize(GetTerrainSampleCount(grid), 0.0F) == true);
    for (usize sample = 0; sample < ground.GetSize(); ++sample)
    {
        const math::Vector2 position = GetPosition(grid, origin, sample);
        ground[sample] = 100 + (0.03F * position.X) - (0.07F * position.Y) + (0.001F * position.X * position.Y);
    }
    return ground;
}

[[nodiscard]] BorrowedView<const float32> ViewArray(const Array<float32>& values)
{
    return {values.GetData(), values.GetSize()};
}

[[nodiscard]] TerrainLandforms Apply(const TerrainFieldGrid& grid,
                                     math::Vector2 origin,
                                     const Array<float32>& ground,
                                     BorrowedView<const TerrainLandformGuide> guides)
{
    TerrainLandforms landforms;
    TerrainLandformConflict conflict;
    const TerrainLandformStatus status =
        TryApplyTerrainLandforms(grid, origin, ViewArray(ground), guides, landforms, conflict);
    INFO("conflict " << static_cast<uint32>(conflict.Kind));
    REQUIRE(status == TerrainLandformStatus::Success);
    return landforms;
}
} // namespace

TEST_CASE("A path adds its relief across its width and nothing beyond its falloff", "[content][terrain][landforms]")
{
    const math::Vector2 points[] = {{-20, 0}, {20, 0}};
    TerrainLandformGuide guides[1];
    guides[0].Kind = GENERATE(TerrainLandformKind::Ridge, TerrainLandformKind::Valley);
    guides[0].PointsMetres = View(points);
    guides[0].WidthMetres = 4;
    guides[0].ReliefMetres = 6;
    guides[0].FalloffMetres = 5;
    const float32 direction = guides[0].Kind == TerrainLandformKind::Ridge ? 1.0F : -1.0F;

    CHECK(EvaluateTerrainLandforms(View(guides), {0, 0}).ReliefMetres == 6 * direction);
    CHECK(EvaluateTerrainLandforms(View(guides), {7, -2}).ReliefMetres == 6 * direction);
    CHECK(EvaluateTerrainLandforms(View(guides), {0, 4.5F}).ReliefMetres == 3 * direction);
    CHECK(EvaluateTerrainLandforms(View(guides), {0, 7}).ReliefMetres == 0);
    CHECK(EvaluateTerrainLandforms(View(guides), {0, 7}).ProducingGuide == TERRAIN_LANDFORM_NONE);
    CHECK(EvaluateTerrainLandforms(View(guides), {22, 0}).ReliefMetres == 6 * direction);
    CHECK(EvaluateTerrainLandforms(View(guides), {27, 0}).ReliefMetres == 0);

    const Array<float32> ground = MakeGround(GRID, ORIGIN);
    const TerrainLandforms landforms = Apply(GRID, ORIGIN, ground, View(guides));
    usize changed = 0;
    for (usize sample = 0; sample < ground.GetSize(); ++sample)
    {
        const TerrainLandformSample expected =
            EvaluateTerrainLandforms(View(guides), GetPosition(GRID, ORIGIN, sample));
        REQUIRE(landforms.ElevationMetres[sample] == ground[sample] + expected.ReliefMetres);
        REQUIRE(landforms.ProducingGuides[sample] == expected.ProducingGuide);
        changed += landforms.ElevationMetres[sample] != ground[sample] ? 1U : 0U;
    }
    CHECK(changed > 0);
    CHECK(changed < ground.GetSize() / 2);
}

TEST_CASE("A closed outline shapes its inside at any winding", "[content][terrain][landforms]")
{
    // An L, so the test covers a concave corner outside the outline.
    const math::Vector2 clockwise[] = {{-10, -10}, {10, -10}, {10, 0}, {0, 0}, {0, 10}, {-10, 10}};
    const math::Vector2 reversed[] = {{-10, 10}, {0, 10}, {0, 0}, {10, 0}, {10, -10}, {-10, -10}};
    TerrainLandformGuide guides[1];
    guides[0].Kind = GENERATE(TerrainLandformKind::Plateau, TerrainLandformKind::Basin);
    guides[0].PointsMetres = GENERATE(false, true) == true ? View(clockwise) : View(reversed);
    guides[0].ReliefMetres = 8;
    guides[0].FalloffMetres = 2;
    const float32 direction = guides[0].Kind == TerrainLandformKind::Plateau ? 1.0F : -1.0F;
    CHECK(EvaluateTerrainLandforms(View(guides), {-5, -5}).ReliefMetres == 8 * direction);
    CHECK(EvaluateTerrainLandforms(View(guides), {5, -5}).ReliefMetres == 8 * direction);
    CHECK(EvaluateTerrainLandforms(View(guides), {-5, 9}).ReliefMetres == 8 * direction);
    CHECK(EvaluateTerrainLandforms(View(guides), {5, 5}).ReliefMetres == 0);
    CHECK(EvaluateTerrainLandforms(View(guides), {1, 5}).ReliefMetres == 4 * direction);
    guides[0].WidthMetres = 2;
    CHECK(EvaluateTerrainLandforms(View(guides), {1, 5}).ReliefMetres == 8 * direction);
}

TEST_CASE("Branches join at one height and opposite guides add", "[content][terrain][landforms]")
{
    const math::Vector2 trunk[] = {{-20, 0}, {0, 0}, {20, 0}};
    const math::Vector2 branch[] = {{0, 0}, {0, 12}};
    const math::Vector2 crater[] = {{-14, -3}, {-8, -3}, {-8, 3}, {-14, 3}};
    TerrainLandformGuide guides[3];
    guides[0].PointsMetres = View(trunk);
    guides[0].ReliefMetres = 6;
    guides[0].FalloffMetres = 4;
    guides[1].PointsMetres = View(branch);
    guides[1].ReliefMetres = 4;
    guides[1].FalloffMetres = 4;
    guides[2].Kind = TerrainLandformKind::Basin;
    guides[2].PointsMetres = View(crater);
    guides[2].ReliefMetres = 2;
    guides[2].FalloffMetres = 1;
    REQUIRE(AreTerrainLandformGuidesValid(View(guides)) == true);
    const TerrainLandformSample junction = EvaluateTerrainLandforms(View(guides), {0, 0});
    CHECK(junction.ReliefMetres == 6);
    CHECK(junction.ProducingGuide == 0);
    const TerrainLandformSample spur = EvaluateTerrainLandforms(View(guides), {0, 10});
    CHECK(spur.ReliefMetres == 4);
    CHECK(spur.ProducingGuide == 1);
    const TerrainLandformSample lake = EvaluateTerrainLandforms(View(guides), {-11, 0});
    CHECK(lake.RaisedMetres == 6);
    CHECK(lake.LoweredMetres == 2);
    CHECK(lake.ReliefMetres == 4);
    CHECK(lake.RaisingGuide == 0);
    CHECK(lake.LoweringGuide == 2);
    CHECK(lake.ProducingGuide == 0);

    // Guide order never changes a height.
    const TerrainLandformGuide shuffled[] = {guides[2], guides[1], guides[0]};
    const Array<float32> ground = MakeGround(GRID, ORIGIN);
    const TerrainLandforms first = Apply(GRID, ORIGIN, ground, View(guides));
    const TerrainLandforms second = Apply(GRID, ORIGIN, ground, View(shuffled));
    for (usize sample = 0; sample < ground.GetSize(); ++sample)
    {
        REQUIRE(first.ElevationMetres[sample] == second.ElevationMetres[sample]);
    }
}

TEST_CASE("Variation follows its seed, stays under the relief and ignores distant edits",
          "[content][terrain][landforms]")
{
    const math::Vector2 points[] = {{-20, 0}, {0, 0}, {20, 0}};
    const math::Vector2 moved[] = {{-20, 0}, {0, 0}, {20, 9}};
    TerrainLandformGuide guides[1];
    guides[0].PointsMetres = View(points);
    guides[0].WidthMetres = 2;
    guides[0].ReliefMetres = 6;
    guides[0].FalloffMetres = 4;
    guides[0].Variation = 0.5F;
    guides[0].Seed = 7;
    TerrainLandformGuide other[] = {guides[0]};
    other[0].Seed = 8;
    TerrainLandformGuide shifted[] = {guides[0]};
    shifted[0].PointsMetres = View(moved);
    bool hasVaried = false;
    bool hasSeedChanged = false;
    for (int32 step = -20; step <= 20; ++step)
    {
        const math::Vector2 position{static_cast<float32>(step) + 0.25F, 0};
        const float32 relief = EvaluateTerrainLandforms(View(guides), position).ReliefMetres;
        CHECK(relief >= 3);
        CHECK(relief <= 6);
        hasVaried = hasVaried == true || relief < 5;
        hasSeedChanged =
            hasSeedChanged == true || EvaluateTerrainLandforms(View(other), position).ReliefMetres != relief;
        if (step < -1)
        {
            CHECK(EvaluateTerrainLandforms(View(shifted), position).ReliefMetres == relief);
        }
    }
    CHECK(hasVaried == true);
    CHECK(hasSeedChanged == true);
}

TEST_CASE("Moving a control keeps a locked saddle and everything outside both footprints",
          "[content][terrain][landforms]")
{
    const math::Vector2 before[] = {{-24, 0}, {0, 0}, {24, 0}};
    const math::Vector2 after[] = {{-24, 0}, {0, 0}, {24, 8}};
    const TerrainLandformLock locks[] = {{ .PositionMetres = {4, 0}, .RadiusMetres = 2, .ReliefMetres = 2.5F }};
    TerrainLandformGuide guides[1];
    guides[0].PointsMetres = View(before);
    guides[0].WidthMetres = 2;
    guides[0].ReliefMetres = 7;
    guides[0].FalloffMetres = 3;
    guides[0].Variation = 0.3F;
    guides[0].Locks = View(locks);
    TerrainLandformGuide moved[] = {guides[0]};
    moved[0].PointsMetres = View(after);

    const Array<float32> ground = MakeGround(GRID, ORIGIN);
    const TerrainLandforms first = Apply(GRID, ORIGIN, ground, View(guides));
    const TerrainLandforms second = Apply(GRID, ORIGIN, ground, View(moved));
    usize held = 0;
    usize changed = 0;
    for (usize sample = 0; sample < ground.GetSize(); ++sample)
    {
        const math::Vector2 position = GetPosition(GRID, ORIGIN, sample);
        const bool isLocked = math::Distance(position, locks[0].PositionMetres) <= locks[0].RadiusMetres;
        if (isLocked == true)
        {
            ++held;
            REQUIRE(first.ElevationMetres[sample] == ground[sample] + 2.5F);
            REQUIRE(second.ElevationMetres[sample] == first.ElevationMetres[sample]);
            REQUIRE(second.ProducingGuides[sample] == 0);
        }
        const bool hasReach = first.ProducingGuides[sample] != TERRAIN_LANDFORM_NONE ||
                              second.ProducingGuides[sample] != TERRAIN_LANDFORM_NONE;
        if (hasReach == false)
        {
            REQUIRE(first.ElevationMetres[sample] == ground[sample]);
            REQUIRE(second.ElevationMetres[sample] == ground[sample]);
        }
        changed += first.ElevationMetres[sample] != second.ElevationMetres[sample] ? 1U : 0U;
    }
    CHECK(held == 13);
    CHECK(changed > 0);

    // The crest runs into the lock without a step.
    float32 previous = EvaluateTerrainLandforms(View(guides), {0, 0}).ReliefMetres;
    constexpr int32 STEPS = 1000;
    for (int32 step = 1; step <= STEPS; ++step)
    {
        const float32 relief =
            EvaluateTerrainLandforms(View(guides), {0.01F * static_cast<float32>(step), 0}).ReliefMetres;
        REQUIRE(math::Abs(relief - previous) < 0.05F);
        previous = relief;
    }
}

TEST_CASE("Neighbouring locks hold their own relief and stay continuous between them", "[content][terrain][landforms]")
{
    const math::Vector2 points[] = {{-24, 0}, {24, 0}};
    const TerrainLandformLock locks[] = {{ .PositionMetres = {-4, 0}, .RadiusMetres = 2, .ReliefMetres = 1 },
                                         { .PositionMetres = {4, 0}, .RadiusMetres = 2, .ReliefMetres = 3 }};
    TerrainLandformGuide guides[1];
    guides[0].PointsMetres = View(points);
    guides[0].ReliefMetres = 7;
    guides[0].FalloffMetres = 6;
    guides[0].Locks = View(locks);
    TerrainLandformConflict conflict;
    REQUIRE(FindTerrainLandformConflict(View(guides), conflict) == false);
    CHECK(EvaluateTerrainLandforms(View(guides), {-2, 0}).ReliefMetres == 1);
    CHECK(EvaluateTerrainLandforms(View(guides), {2, 0}).ReliefMetres == 3);
    CHECK(EvaluateTerrainLandforms(View(guides), {-4, 1}).Lock == 0);
    CHECK(EvaluateTerrainLandforms(View(guides), {4, 1}).Lock == 1);
    float32 previous = 1;
    for (int32 step = -200; step <= 200; ++step)
    {
        const float32 relief =
            EvaluateTerrainLandforms(View(guides), {0.01F * static_cast<float32>(step), 0}).ReliefMetres;
        REQUIRE(math::Abs(relief - previous) < 0.05F);
        previous = relief;
    }
}

TEST_CASE("Tiles of one field agree on their shared samples", "[content][terrain][landforms]")
{
    const math::Vector2 points[] = {{-20, -6}, {3, 5}, {25, -4}};
    TerrainLandformGuide guides[1];
    guides[0].PointsMetres = View(points);
    guides[0].WidthMetres = 3;
    guides[0].ReliefMetres = 9;
    guides[0].FalloffMetres = 6;
    guides[0].Variation = 0.4F;
    const Array<float32> ground = MakeGround(GRID, ORIGIN);
    const TerrainLandforms whole = Apply(GRID, ORIGIN, ground, View(guides));
    constexpr TerrainFieldGrid TILE{ .Columns = 33, .Rows = 33, .SpacingXMetres = 1, .SpacingZMetres = 1 };
    for (usize tile = 0; tile < 2; ++tile)
    {
        const math::Vector2 origin{ORIGIN.X + static_cast<float32>(tile * (TILE.Columns - 1)), ORIGIN.Y};
        const Array<float32> tileGround = MakeGround(TILE, origin);
        const TerrainLandforms part = Apply(TILE, origin, tileGround, View(guides));
        for (usize sample = 0; sample < tileGround.GetSize(); ++sample)
        {
            const usize column = sample % TILE.Columns + tile * (TILE.Columns - 1);
            const usize index = sample / TILE.Columns * GRID.Columns + column;
            REQUIRE(part.ElevationMetres[sample] == whole.ElevationMetres[index]);
        }
    }
}

TEST_CASE("Contradictions name the guide and leave outputs unchanged", "[content][terrain][landforms]")
{
    const math::Vector2 ridge[] = {{-20, 0}, {20, 0}};
    const math::Vector2 across[] = {{0, -10}, {0, 10}};
    const math::Vector2 crossed[] = {{-5, -5}, {5, 5}, {5, -5}, {-5, 5}};
    const math::Vector2 mended[] = {{-5, -5}, {5, -5}, {5, 5}, {-5, 5}};
    TerrainLandformGuide guides[2];
    guides[0].PointsMetres = View(ridge);
    guides[0].ReliefMetres = 5;
    guides[1].Kind = TerrainLandformKind::Valley;
    guides[1].PointsMetres = View(across);
    guides[1].ReliefMetres = 3;
    TerrainLandformConflict conflict;
    const Array<float32> ground = MakeGround(GRID, ORIGIN);
    TerrainLandforms landforms;
    REQUIRE(landforms.ElevationMetres.TryResize(1, 42.0F) == true);
    const auto apply = [&]() -> TerrainLandformStatus {
        return TryApplyTerrainLandforms(GRID, ORIGIN, ViewArray(ground), View(guides), landforms, conflict);
    };

    SECTION("a valley through a ridge needs a locked pass")
    {
        CHECK(apply() == TerrainLandformStatus::Conflict);
        CHECK(conflict.Kind == TerrainLandformConflictKind::RidgeCrossesValley);
        CHECK(conflict.Guide == 0);
        CHECK(conflict.OtherGuide == 1);
        CHECK(conflict.PositionMetres == math::Vector2{});
        CHECK(conflict.ValueMetres == 5);
        CHECK(conflict.LimitMetres == -3);
        CHECK(landforms.ElevationMetres.GetSize() == 1);
        CHECK(landforms.ElevationMetres[0] == 42);
        const TerrainLandformLock pass[] = {{ .PositionMetres = {}, .RadiusMetres = 2, .ReliefMetres = -3 }};
        guides[0].Locks = View(pass);
        CHECK(apply() == TerrainLandformStatus::Success);
    }
    SECTION("a crossing at a shared middle control is still a crossing")
    {
        const math::Vector2 bent[] = {{-20, 0}, {0, 0}, {20, 3}};
        const math::Vector2 through[] = {{0, -10}, {0, 0}, {1, 10}};
        guides[0].PointsMetres = View(bent);
        guides[1].PointsMetres = View(through);
        CHECK(FindTerrainLandformConflict(View(guides), conflict) == true);
        CHECK(conflict.Kind == TerrainLandformConflictKind::RidgeCrossesValley);
    }
    SECTION("a valley may start on a crest")
    {
        const math::Vector2 descending[] = {{0.1F, 0}, {3, 10}};
        guides[1].PointsMetres = View(descending);
        CHECK(FindTerrainLandformConflict(View(guides), conflict) == false);
    }
    SECTION("an outline that crosses itself is mended by reversing the controls between the crossing")
    {
        guides[0].Kind = TerrainLandformKind::Plateau;
        guides[0].PointsMetres = View(crossed);
        CHECK(FindTerrainLandformConflict(View(guides), conflict) == true);
        CHECK(conflict.Kind == TerrainLandformConflictKind::OutlineCrossesItself);
        CHECK(conflict.Item == 0);
        CHECK(conflict.OtherItem == 2);
        guides[0].PointsMetres = View(mended);
        CHECK(FindTerrainLandformConflict(View(guides), conflict) == false);
    }
    SECTION("a guide that leaves its lock is reported")
    {
        const TerrainLandformLock saddle[] = {{ .PositionMetres = {4, 6}, .RadiusMetres = 2, .ReliefMetres = 1 }};
        guides[1].PointsMetres = View(ridge);
        guides[1].Kind = TerrainLandformKind::Ridge;
        guides[0].Locks = View(saddle);
        CHECK(apply() == TerrainLandformStatus::Conflict);
        CHECK(conflict.Kind == TerrainLandformConflictKind::LockOffGuide);
        CHECK(conflict.Guide == 0);
        CHECK(conflict.Item == 0);
        CHECK(conflict.ValueMetres == 6);
        CHECK(conflict.LimitMetres == 2);
    }
    SECTION("overlapping locks must hold one relief")
    {
        const TerrainLandformLock first[] = {{ .PositionMetres = {4, 0}, .RadiusMetres = 2, .ReliefMetres = 1 }};
        TerrainLandformLock second[] = {{ .PositionMetres = {7, 0}, .RadiusMetres = 2, .ReliefMetres = 2 }};
        guides[0].Locks = View(first);
        guides[1].Kind = TerrainLandformKind::Ridge;
        guides[1].PointsMetres = View(ridge);
        guides[1].Locks = View(second);
        CHECK(FindTerrainLandformConflict(View(guides), conflict) == true);
        CHECK(conflict.Kind == TerrainLandformConflictKind::LocksDisagree);
        CHECK(conflict.Guide == 1);
        CHECK(conflict.OtherGuide == 0);
        CHECK(conflict.ValueMetres == 1);
        CHECK(conflict.LimitMetres == 2);
        second[0].ReliefMetres = 1;
        CHECK(FindTerrainLandformConflict(View(guides), conflict) == false);
    }
}

TEST_CASE("Invalid guides and fields are refused", "[content][terrain][landforms]")
{
    const math::Vector2 points[] = {{-20, 0}, {20, 0}};
    const math::Vector2 repeated[] = {{-20, 0}, {-20, 0}};
    TerrainLandformGuide guides[1];
    guides[0].PointsMetres = View(points);
    Array<float32> ground = MakeGround(GRID, ORIGIN);
    TerrainLandforms landforms;
    TerrainLandformConflict conflict;
    const auto apply = [&]() -> TerrainLandformStatus {
        return TryApplyTerrainLandforms(GRID, ORIGIN, ViewArray(ground), View(guides), landforms, conflict);
    };
    REQUIRE(apply() == TerrainLandformStatus::Success);
    SECTION("one point is no path")
    {
        guides[0].PointsMetres = {points, 1};
        CHECK(apply() == TerrainLandformStatus::InvalidArgument);
    }
    SECTION("two points are no outline")
    {
        guides[0].Kind = TerrainLandformKind::Basin;
        CHECK(apply() == TerrainLandformStatus::InvalidArgument);
    }
    SECTION("neighbouring controls must differ")
    {
        guides[0].PointsMetres = View(repeated);
        CHECK(apply() == TerrainLandformStatus::InvalidArgument);
    }
    SECTION("relief must be positive and bounded")
    {
        guides[0].ReliefMetres = GENERATE(0.0F, -1.0F, MAX_TERRAIN_LANDFORM_RELIEF_METRES + 1);
        CHECK(apply() == TerrainLandformStatus::InvalidArgument);
    }
    SECTION("variation is a share")
    {
        guides[0].Variation = 1.5F;
        CHECK(apply() == TerrainLandformStatus::InvalidArgument);
    }
    SECTION("the ground must cover the grid with finite heights")
    {
        CHECK(TryApplyTerrainLandforms(GRID,
                                       ORIGIN,
                                       {ground.GetData(), ground.GetSize() - 1},
                                       View(guides),
                                       landforms,
                                       conflict) == TerrainLandformStatus::InvalidStorage);
        ground[3] = std::numeric_limits<float32>::infinity();
        CHECK(apply() == TerrainLandformStatus::NonFiniteInput);
    }
}

TEST_CASE("A basin guide holds a lake that the unshaped ground cannot", "[content][terrain][landforms]")
{
    // A slope towards +X drains freely everywhere.
    Array<float32> ground;
    REQUIRE(ground.TryResize(GetTerrainSampleCount(GRID), 0.0F) == true);
    for (usize sample = 0; sample < ground.GetSize(); ++sample)
    {
        const math::Vector2 position = GetPosition(GRID, ORIGIN, sample);
        ground[sample] = 20 - (0.05F * position.X) + (0.2F * math::Abs(position.Y));
    }
    const math::Vector2 outline[] = {{-6, -5}, {6, -5}, {6, 5}, {-6, 5}};
    TerrainLandformGuide guides[1];
    guides[0].Kind = TerrainLandformKind::Basin;
    guides[0].PointsMetres = View(outline);
    guides[0].ReliefMetres = 4;
    guides[0].FalloffMetres = 2;
    const TerrainLandforms landforms = Apply(GRID, ORIGIN, ground, View(guides));

    const TerrainLakeLevel lakes[] = {{ .PositionMetres = {32, 16}, .LevelMetres = 18 }};
    TerrainWaterwayConstraints constraints;
    constraints.Lakes = View(lakes);
    TerrainWaterwayParameters parameters;
    parameters.River.MinimumCatchmentSquareMetres = 150;
    TerrainWaterways water;
    TerrainWaterwayConflict conflict;
    CHECK(TrySolveTerrainWaterways(GRID, ViewArray(ground), parameters, constraints, water, conflict) ==
          TerrainWaterwayStatus::Conflict);
    CHECK(conflict.Kind == TerrainWaterwayConflictKind::LakeHasNoBasin);
    REQUIRE(TrySolveTerrainWaterways(GRID,
                                     ViewArray(landforms.ElevationMetres),
                                     parameters,
                                     constraints,
                                     water,
                                     conflict) == TerrainWaterwayStatus::Success);
    CHECK(water.Water[(16 * GRID.Columns) + 32] == TerrainWaterKind::Lake);
}
} // namespace ludus::content::terrain
