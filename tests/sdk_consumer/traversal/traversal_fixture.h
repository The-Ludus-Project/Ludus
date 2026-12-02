#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

namespace ludus::gameplay::traversal::fixture
{
using namespace foundation;
using math::Vector3;
using math::Vector3d;

inline constexpr float64 TICK_SECONDS = 1.0 / 120.0;
inline constexpr float64 WALK_SPEED_METRES_PER_SECOND = 3;
inline constexpr float64 STANDING_EYE_HEIGHT_METRES = WalkingDimensions{}.Standing.EyeHeightMetres;
inline constexpr float32 APPROACH_FOOT_Y = 0.25F;
inline constexpr float32 STAIR_X = -1;
inline constexpr float32 LEDGE_X = 2;
inline constexpr float32 LEDGE_Y = 0.9F;
inline constexpr float32 LIP_Y = 2.55F;
inline constexpr float32 LIP_START_X = 2.1F;
inline constexpr float32 LIP_END_X = 2.5F;
inline constexpr float32 HALF_LANE_WIDTH_METRES = 1.5F;
inline constexpr float64 SHORT_HEIGHT_METRES = 1.4;
inline constexpr float64 SHORT_EYE_HEIGHT_METRES = 1.25;
inline constexpr Vector3d TUNNEL_SPAWN_EYE_WORLD{-4.55, STANDING_EYE_HEIGHT_METRES, 0};
inline constexpr Vector3d LEDGE_APPROACH_EYE_WORLD{1.7,
                                                   static_cast<float64>(APPROACH_FOOT_Y) + STANDING_EYE_HEIGHT_METRES,
                                                   0};
inline constexpr Vector3d LANDING_FEET_WORLD{2.65, static_cast<float64>(LEDGE_Y), 0};
inline constexpr Vector3d LANDING_PROBE_WORLD{LANDING_FEET_WORLD.X, 1, 0};
inline constexpr usize QUAD_VERTEX_COUNT = 4;
inline constexpr usize QUAD_INDEX_COUNT = 6;
inline constexpr StaticArray<uint32, QUAD_INDEX_COUNT> QUAD_INDICES{0, 1, 2, 2, 1, 3};

using Surface = StaticArray<Vector3, QUAD_VERTEX_COUNT>;

enum class LandingLayout : uint8
{
    Clear,
    Lip,
    Blocked,
    Unsupported,
};

[[nodiscard]] inline Surface MakeHorizontalSurface(float32 startX, float32 endX, float32 y, float32 halfWidth) noexcept
{
    return {{{startX, y, -halfWidth}, {startX, y, halfWidth}, {endX, y, -halfWidth}, {endX, y, halfWidth}}};
}

[[nodiscard]] inline Surface MakeRiser(float32 x, float32 lowY, float32 highY, float32 halfWidth) noexcept
{
    return {{{x, lowY, -halfWidth}, {x, lowY, halfWidth}, {x, highY, -halfWidth}, {x, highY, halfWidth}}};
}

[[nodiscard]] inline WalkingDimensions MakeShortDimensions() noexcept
{
    WalkingDimensions dimensions;
    dimensions.Standing.HeightMetres = SHORT_HEIGHT_METRES;
    dimensions.Standing.EyeHeightMetres = SHORT_EYE_HEIGHT_METRES;
    return dimensions;
}

[[nodiscard]] inline AssistedStepContext MakeContext(bool isEligible = true) noexcept
{
    return { .LandingFeetWorld = LANDING_FEET_WORLD, .HasTarget = true, .IsEligible = isEligible };
}

// Thanks to Eliot C. Kingsley, “SAMMIE-3-D GRAPHICS FOR HUMAN FACTORS APPLICATIONS,”
// Eurographics 1982, pp. 327–330, https://doi.org/10.2312/eg.19821027.
// The lip fixture tests eye visibility and body fit independently. The game decides eligibility.
class Room final
{
public:
    explicit Room(LandingLayout layout = LandingLayout::Clear) noexcept
    {
        constexpr float32 ROOM_MIN_X = -8;
        constexpr float32 ROOM_MAX_X = 8;
        constexpr float32 ROOM_HALF_WIDTH = 4;
        constexpr float32 CEILING_START_X = -4;
        constexpr float32 CEILING_END_X = -2;
        constexpr float32 CEILING_Y = 1.3F;
        constexpr float32 LEDGE_END_X = 4.5F;
        constexpr float32 UNSUPPORTED_LEDGE_END_X = 2.2F;
        constexpr float32 LANDING_OBSTRUCTION_HEIGHT_METRES = 0.025F;
        constexpr float32 BLOCKER_Y = LEDGE_Y + LANDING_OBSTRUCTION_HEIGHT_METRES;
        addSurface(MakeHorizontalSurface(ROOM_MIN_X, ROOM_MAX_X, 0, ROOM_HALF_WIDTH));
        addSurface(MakeHorizontalSurface(CEILING_START_X, CEILING_END_X, CEILING_Y, HALF_LANE_WIDTH_METRES));
        addSurface(MakeRiser(STAIR_X, 0, APPROACH_FOOT_Y, HALF_LANE_WIDTH_METRES));
        addSurface(MakeHorizontalSurface(STAIR_X, LEDGE_X, APPROACH_FOOT_Y, HALF_LANE_WIDTH_METRES));
        addSurface(MakeRiser(LEDGE_X, APPROACH_FOOT_Y, LEDGE_Y, HALF_LANE_WIDTH_METRES));
        addSurface(MakeHorizontalSurface(LEDGE_X,
                                         layout == LandingLayout::Unsupported ? UNSUPPORTED_LEDGE_END_X : LEDGE_END_X,
                                         LEDGE_Y,
                                         HALF_LANE_WIDTH_METRES));
        if (layout == LandingLayout::Lip)
        {
            addSurface(MakeHorizontalSurface(LIP_START_X, LIP_END_X, LIP_Y, HALF_LANE_WIDTH_METRES));
        }
        if (layout == LandingLayout::Blocked)
        {
            addSurface(MakeHorizontalSurface(LIP_END_X, LEDGE_END_X, BLOCKER_Y, HALF_LANE_WIDTH_METRES));
        }
    }

    [[nodiscard]] LUDUS_INLINE BorrowedView<const Surface> GetSurfaces() const noexcept
    {
        return {mSurfaces.GetData(), mCount};
    }

    [[nodiscard]] WalkingController::StartStatus
    Start(WalkingController& inoutWalk, Vector3d eyeWorld, const WalkingDimensions& dimensions = {}) const noexcept
    {
        StaticArray<StaticColliderInstance, MAX_SURFACES> instances;
        for (usize index = 0; index < mCount; ++index)
        {
            instances[index] =
            {
                .PositionsMesh = mSurfaces[index].AsView(),
                .TriangleIndices = QUAD_INDICES.AsView(),
            };
        }
        return inoutWalk.Start({instances.GetData(), mCount}, eyeWorld, dimensions);
    }

private:
    void addSurface(const Surface& surface) noexcept
    {
        mSurfaces[mCount] = surface;
        ++mCount;
    }

    static constexpr usize MAX_SURFACES = 7;
    StaticArray<Surface, MAX_SURFACES> mSurfaces;
    usize mCount = 0;
};
} // namespace ludus::gameplay::traversal::fixture
