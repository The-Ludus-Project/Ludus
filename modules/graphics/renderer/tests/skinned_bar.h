#pragma once

#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/skinning.hpp>

#include <cmath>

// An upright tube on two joints with a blended elbow and a separately scaled tip, for the skinning tests.
namespace ludus::graphics::renderer::testing
{
using namespace foundation;
inline constexpr usize BAR_SIDES = 16;
inline constexpr usize BAR_RINGS = 25;
inline constexpr usize BAR_VERTICES = (BAR_SIDES + 1) * BAR_RINGS;
inline constexpr uint32 BAR_PALETTE_SIZE = 3;
inline constexpr float32 BAR_RADIUS = 0.16F;
inline constexpr float32 BAR_ELBOW_Y = 0.5F;
inline constexpr float32 BAR_BLEND_HALF_WIDTH = 0.15F;
inline constexpr float32 BAR_TIP_Y = 0.85F;
using BarPalette = StaticArray<math::Affine3, BAR_PALETTE_SIZE>;

struct SkinnedBar final
{
    Array<math::Vector3> Positions;
    Array<math::Vector3> Normals;
    Array<math::Vector4> Tangents;
    Array<math::Vector2> Uvs;
    Array<SkinInfluence> Influences;
    Array<uint32> Indices;
};
inline SkinnedBar MakeSkinnedBar()
{
    SkinnedBar bar;
    for (usize ring = 0; ring < BAR_RINGS; ++ring)
    {
        const float32 y = static_cast<float32>(ring) / static_cast<float32>(BAR_RINGS - 1);
        const float32 upper =
            math::Clamp((y - BAR_ELBOW_Y + BAR_BLEND_HALF_WIDTH) / (2 * BAR_BLEND_HALF_WIDTH), 0.0F, 1.0F);
        const float32 tip = y > BAR_TIP_Y ? 0.5F : 0.0F;
        for (usize side = 0; side <= BAR_SIDES; ++side)
        {
            const float32 u = static_cast<float32>(side) / static_cast<float32>(BAR_SIDES);
            const float32 angle = u * 2 * math::kPiF;
            const float32 cosine = std::cos(angle);
            const float32 sine = std::sin(angle);
            const math::Vector3 outward{cosine, 0, sine};
            bar.Positions.Add(outward * BAR_RADIUS + math::Vector3{0, y, 0});
            bar.Normals.Add(outward);
            bar.Tangents.Add({-sine, 0, cosine, 1});
            bar.Uvs.Add({u, y});
            SkinInfluence influence;
            influence.Palette = {0, 1, 2, 0};
            influence.Weights = {1 - upper, upper * (1 - tip), upper * tip, 0};
            bar.Influences.Add(influence);
        }
    }
    constexpr usize STRIDE = BAR_SIDES + 1;
    for (usize ring = 0; ring + 1 < BAR_RINGS; ++ring)
    {
        for (usize side = 0; side < BAR_SIDES; ++side)
        {
            const uint32 corner = static_cast<uint32>(ring * STRIDE + side);
            const uint32 above = corner + static_cast<uint32>(STRIDE);
            for (const uint32 index : {corner, above, corner + 1, corner + 1, above, above + 1})
            {
                bar.Indices.Add(index);
            }
        }
    }
    return bar;
}
struct BarPose final
{
    float32 BendRadians = 0;
    float32 Squash = 1; ///< Scale of the upper joint across the bar.
};
/// Bend the upper joint about the elbow, squash it across the bar, and stretch the tip.
inline BarPalette MakeBarPalette(const BarPose& pose)
{
    math::Quaternion rotation;
    REQUIRE(math::TryFromAxisAngle({0, 0, 1}, pose.BendRadians, rotation) == math::MathStatus::Success);
    math::Affine3 bend = math::ToAffine3({ .Translation = {0, BAR_ELBOW_Y, 0}, .Rotation = rotation });
    bend.Columns[2] = bend.Columns[2] * pose.Squash;
    math::Affine3 fromElbow;
    fromElbow.Translation = {0, -BAR_ELBOW_Y, 0};
    math::Affine3 stretch;
    stretch.Columns[0].X = 1.5F;
    BarPalette palette;
    palette[1] = math::Compose(bend, fromElbow);
    palette[2] = math::Compose(palette[1], stretch);
    return palette;
}
/// The bar's vertices posed by the CPU oracle.
inline SkinnedBar PoseBar(const SkinnedBar& bar, const BarPalette& palette)
{
    SkinnedBar posed = bar;
    for (usize i = 0; i < bar.Positions.GetSize(); ++i)
    {
        const SkinnedVertex bind{bar.Positions[i], bar.Normals[i], bar.Tangents[i]};
        SkinnedVertex vertex;
        REQUIRE(TrySkinVertex(bar.Influences[i], {palette.GetData(), palette.GetSize()}, bind, vertex) == true);
        posed.Positions[i] = vertex.Position;
        posed.Normals[i] = vertex.Normal;
        posed.Tangents[i] = vertex.Tangent;
    }
    return posed;
}
} // namespace ludus::graphics::renderer::testing
