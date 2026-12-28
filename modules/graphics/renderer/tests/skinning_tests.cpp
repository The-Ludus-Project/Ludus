#include "../src/internal/skin_pose_table.h"
#include "skinned_bar.h"

#include <ludus/foundation/math/geometry.hpp>

#include <catch2/catch_approx.hpp>
#include <limits>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer;
using namespace ludus::graphics::renderer::testing;
using Status = ludus::graphics::rhi::RasterStatus;
constexpr float32 POSITION_TOLERANCE_METRES = 1e-6F;
constexpr float32 DIRECTION_TOLERANCE = 1e-5F;
constexpr float32 STRONG_BEND_RADIANS = 1.9F;

float32 GetDistance(math::Vector3 a, math::Vector3 b)
{
    return math::Length(a - b);
}
} // namespace

TEST_CASE("An identity palette reconstructs the bind mesh", "[renderer][skinning]")
{
    const SkinnedBar bar = MakeSkinnedBar();
    const SkinnedBar posed = PoseBar(bar, BarPalette{});
    for (usize i = 0; i < bar.Positions.GetSize(); ++i)
    {
        REQUIRE(GetDistance(posed.Positions[i], bar.Positions[i]) <= POSITION_TOLERANCE_METRES);
        REQUIRE(GetDistance(posed.Normals[i], bar.Normals[i]) <= DIRECTION_TOLERANCE);
        REQUIRE(posed.Tangents[i].W == 1);
    }
}
TEST_CASE("Skinned normals stay perpendicular under nonuniform and mirroring scale", "[renderer][skinning]")
{
    math::Vector3 tangent;
    math::Vector3 bitangent;
    REQUIRE(math::TryNormalize(math::Vector3{1, 2, 3}, DIRECTION_TOLERANCE, tangent) == math::MathStatus::Success);
    REQUIRE(math::TryNormalize(math::Cross(math::Vector3{0, 1, 0}, tangent), DIRECTION_TOLERANCE, bitangent) ==
            math::MathStatus::Success);
    const SkinnedVertex bind{{1, 2, 3}, math::Cross(tangent, bitangent), {tangent.X, tangent.Y, tangent.Z, 1}};
    SkinInfluence influence;
    influence.Weights = {1, 0, 0, 0};
    for (const float32 mirror : {1.0F, -1.0F})
    {
        math::Affine3 scale;
        scale.Columns[0].X = 3 * mirror;
        scale.Columns[1].Y = 0.25F;
        SkinnedVertex posed;
        REQUIRE(TrySkinVertex(influence, {&scale, 1}, bind, posed) == true);
        const math::Vector3 posedTangent{posed.Tangent.X, posed.Tangent.Y, posed.Tangent.Z};
        CHECK(math::Abs(math::Dot(posed.Normal, posedTangent)) <= DIRECTION_TOLERANCE);
        CHECK(math::Abs(math::Dot(posed.Normal, math::TransformVector(scale, bitangent))) <= DIRECTION_TOLERANCE);
        CHECK(math::Length(posed.Normal) == Catch::Approx(1.0F));
        CHECK(posed.Tangent.W == mirror);
        // The outward side stays outward: a mirror must not turn the normal into the surface.
        CHECK(math::Dot(posed.Normal, math::TransformVector(scale, bind.Normal)) > 0);
    }
}
TEST_CASE("The CPU skinning oracle rejects bad input without changing its output", "[renderer][skinning]")
{
    const math::Affine3 palette;
    SkinInfluence influence;
    influence.Weights = {1, 0, 0, 0};
    SkinnedVertex posed{{7, 8, 9}, {1, 0, 0}, {}};
    influence.Palette[3] = 1;
    CHECK(TrySkinVertex(influence, {&palette, 1}, {}, posed) == false);
    influence.Palette[3] = 0;
    CHECK(TrySkinVertex(influence, {&palette, 1}, {{std::numeric_limits<float32>::infinity(), 0, 0}}, posed) == false);
    CHECK(TrySkinVertex(influence, {}, {}, posed) == false);
    CHECK(posed.Position == math::Vector3{7, 8, 9});
}
TEST_CASE("Influence encoding validates, renormalizes and bounds each palette entry", "[renderer][skinning]")
{
    Array<internal::SkinInfluenceRecord> records;
    Array<math::Aabb3> bounds;
    StaticArray<SkinInfluence, 1> influences{};
    const math::Vector3 position{1, 2, 3};
    const auto encode = [&](uint32 paletteSize) {
        return internal::EncodeSkinInfluences({influences.GetData(), 1}, {&position, 1}, paletteSize, records, bounds);
    };
    influences[0].Palette = {2, 1, 0, 0};
    influences[0].Weights = {0.75F, 0.2505F, 0, 0};
    REQUIRE(encode(3) == Status::Ready);
    CHECK(records[0].Entries[0] == 2);
    CHECK(records[0].Entries[1] == 1);
    CHECK(records[0].Weights[0] + records[0].Weights[1] == Catch::Approx(1.0F));
    REQUIRE(bounds.GetSize() == 3);
    CHECK(bounds[2].Min == position);
    CHECK(bounds[1].Max == position);
    // A zero-weight entry moves nothing, so its box stays inverted.
    CHECK(bounds[0].Min.X > bounds[0].Max.X);
    CHECK(encode(2) == Status::InvalidDescription);
    CHECK(encode(0) == Status::InvalidDescription);
    CHECK(encode(MAX_SKIN_PALETTE_ENTRIES + 1) == Status::InvalidDescription);
    influences[0].Weights = {0.75F, 0.26F, 0, 0};
    CHECK(encode(3) == Status::InvalidDescription);
    influences[0].Weights = {1.5F, -0.5F, 0, 0};
    CHECK(encode(3) == Status::InvalidDescription);
    influences[0].Weights = {std::numeric_limits<float32>::quiet_NaN(), 0, 0, 0};
    CHECK(encode(3) == Status::InvalidDescription);
}
TEST_CASE("Palette bounds contain every skinned vertex", "[renderer][skinning]")
{
    const SkinnedBar bar = MakeSkinnedBar();
    Array<internal::SkinInfluenceRecord> records;
    Array<math::Aabb3> entryBounds;
    REQUIRE(internal::EncodeSkinInfluences({bar.Influences.GetData(), bar.Influences.GetSize()},
                                           {bar.Positions.GetData(), bar.Positions.GetSize()},
                                           BAR_PALETTE_SIZE,
                                           records,
                                           entryBounds) == Status::Ready);
    for (const float32 bend : {0.0F, 0.8F, STRONG_BEND_RADIANS, -STRONG_BEND_RADIANS})
    {
        const BarPalette palette = MakeBarPalette({ .BendRadians = bend, .Squash = 0.4F });
        const SkinnedBar posed = PoseBar(bar, palette);
        math::Aabb3 bounds;
        REQUIRE(internal::TryComputeSkinnedBounds({palette.GetData(), palette.GetSize()},
                                                  {entryBounds.GetData(), entryBounds.GetSize()},
                                                  bounds) == true);
        for (const math::Vector3& position : posed.Positions)
        {
            REQUIRE(position.X >= bounds.Min.X - POSITION_TOLERANCE_METRES);
            REQUIRE(position.Y >= bounds.Min.Y - POSITION_TOLERANCE_METRES);
            REQUIRE(position.Z >= bounds.Min.Z - POSITION_TOLERANCE_METRES);
            REQUIRE(position.X <= bounds.Max.X + POSITION_TOLERANCE_METRES);
            REQUIRE(position.Y <= bounds.Max.Y + POSITION_TOLERANCE_METRES);
            REQUIRE(position.Z <= bounds.Max.Z + POSITION_TOLERANCE_METRES);
        }
    }
}
TEST_CASE("Skin motion history survives a level switch and ends at a discontinuity", "[renderer][skinning]")
{
    constexpr uint64 ASSET = 7;
    const StaticArray<math::Affine3, 3> fine{};
    StaticArray<math::Affine3, 2> coarse{};
    coarse[1].Translation = {1, 2, 3};
    const StaticArray<BorrowedView<const math::Affine3>, 2> levels{
        BorrowedView<const math::Affine3>{fine.GetData(), fine.GetSize()},
        BorrowedView<const math::Affine3>{coarse.GetData(), coarse.GetSize()}};
    math::Affine3 transform;
    transform.Translation = {4, 5, 6};
    SkinMotionHistory history;
    CHECK(history.GetTransformOrNull(ASSET) == nullptr);
    REQUIRE(history.TryCapture(ASSET, {levels.GetData(), levels.GetSize()}, transform) == true);
    // Both numberings are kept, so either level finds the previous pose.
    CHECK(history.GetPalette(ASSET, 0, 3).GetSize() == 3);
    REQUIRE(history.GetPalette(ASSET, 1, 2).GetSize() == 2);
    CHECK(history.GetPalette(ASSET, 1, 2)[1].Translation == math::Vector3{1, 2, 3});
    REQUIRE(history.GetTransformOrNull(ASSET) != nullptr);
    CHECK(*history.GetTransformOrNull(ASSET) == transform);
    CHECK(history.GetPalette(ASSET, 0, 2).IsEmpty() == true);
    CHECK(history.GetPalette(ASSET, 2, 2).IsEmpty() == true);
    CHECK(history.GetPalette(ASSET + 1, 0, 3).IsEmpty() == true);
    CHECK(history.GetTransformOrNull(0) == nullptr);
    history.Reset();
    CHECK(history.GetPalette(ASSET, 0, 3).IsEmpty() == true);
    CHECK(history.GetTransformOrNull(ASSET) == nullptr);
    REQUIRE(history.TryCapture(ASSET, {levels.GetData(), levels.GetSize()}, transform) == true);
    // A failed capture must not leave an older frame behind.
    CHECK(history.TryCapture(ASSET, {}, transform) == false);
    CHECK(history.GetTransformOrNull(ASSET) == nullptr);
}
