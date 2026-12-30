#pragma once

#include "../contour_world.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>

#include <bit>

namespace ludus::testing::screens
{
// The bench is in metres. Define the expected geometry independently of CSG, row order and shader packing.
inline constexpr float32 SOURCE_Z_WORLD = 0.5F;
inline constexpr float32 SENSOR_Z_WORLD = -1;
inline constexpr float32 HALF_WIDTH_WORLD = 0.05F;
inline constexpr float32 HALF_HEIGHT_WORLD = 0.03F;
inline constexpr float32 PLATE_X_WORLD = 0.10F;
inline constexpr float32 PLATE_Y_WORLD = 0.07F;
inline constexpr usize SIDES = 4;
inline constexpr usize MAX_SIDES = 2 * SIDES;
inline constexpr usize CORNER_VECTORS = 4;
inline constexpr usize PROBE_COUNT = 64;
inline constexpr float32 VECTOR_TOLERANCE = 2e-6F;

struct Aperture final
{
    float32 HalfWidthWorld = HALF_WIDTH_WORLD;
    float32 HalfHeightWorld = HALF_HEIGHT_WORLD;
    bool IsPlate = false;
    bool HasHorizontalOnly = false;
    bool HasNoCorners = false;
};

struct ProbeWord final
{
    StaticArray<uint32, VECTOR_WIDTH> Vector{};
    uint32 Last = 0;
};

struct ContourProbe final
{
    ProbeWord Counts;
    StaticArray<ProbeWord, BOUNDARY_COLUMN_COUNT> Segments;
    StaticArray<ProbeWord, CORNER_VECTORS> Corners;
    ProbeWord Detector;
};
using ContourProbes = StaticArray<ContourProbe, PROBE_COUNT>;

[[nodiscard]] inline math::Vector3 ReadVector(const ProbeWord& word) noexcept
{
    return {std::bit_cast<float32>(word.Vector[0]),
            std::bit_cast<float32>(word.Vector[1]),
            std::bit_cast<float32>(word.Vector[2])};
}

[[nodiscard]] inline bool IsNear(math::Vector3 actual, math::Vector3 expected) noexcept
{
    return math::Abs(actual.X - expected.X) <= VECTOR_TOLERANCE &&
           math::Abs(actual.Y - expected.Y) <= VECTOR_TOLERANCE && math::Abs(actual.Z - expected.Z) <= VECTOR_TOLERANCE;
}

/// A,B,C,D around the opening. Reverse the outer loop so occupied material is on the right in both cases.
[[nodiscard]] inline bool CheckApertureRows(const Aperture& aperture, const ContourProbes& probes) noexcept
{
    const float32 x = aperture.HalfWidthWorld;
    const float32 y = aperture.HalfHeightWorld;
    const StaticArray<math::Vector3, MAX_SIDES> positions{{
        {-x, -y, 0},
        {x, -y, 0},
        {x, y, 0},
        {-x, y, 0},
        {-PLATE_X_WORLD, -PLATE_Y_WORLD, 0},
        {-PLATE_X_WORLD, PLATE_Y_WORLD, 0},
        {PLATE_X_WORLD, PLATE_Y_WORLD, 0},
        {PLATE_X_WORLD, -PLATE_Y_WORLD, 0},
    }};
    const StaticArray<math::Vector3, MAX_SIDES> outgoing{{
        {1, 0, 0},
        {0, 1, 0},
        {-1, 0, 0},
        {0, -1, 0},
        {0, 1, 0},
        {1, 0, 0},
        {0, -1, 0},
        {-1, 0, 0},
    }};
    const usize turns = aperture.IsPlate == true ? MAX_SIDES : SIDES;
    const usize segments = aperture.HasHorizontalOnly == true ? 2 : turns;
    const usize corners = aperture.HasNoCorners == true ? 0 : turns;
    for (usize index = 0; index < turns; ++index)
    {
        const usize start = index / SIDES * SIDES;
        const usize next = start + (index + 1) % SIDES;
        const usize previous = start + (index + SIDES - 1) % SIDES;
        const math::Vector3 first = outgoing[index];
        usize edgeMatches = 0;
        usize cornerMatches = 0;
        for (usize row = 0; row < segments; ++row)
        {
            const StaticArray<ProbeWord, BOUNDARY_COLUMN_COUNT>& edge = probes[row].Segments;
            if (IsNear(ReadVector(edge[0]), positions[index]) == true &&
                IsNear(ReadVector(edge[1]), positions[next]) == true &&
                IsNear(ReadVector(edge[2]), {first.Y, -first.X, 0}) == true)
            {
                ++edgeMatches;
            }
        }
        for (usize row = 0; row < corners; ++row)
        {
            const StaticArray<ProbeWord, CORNER_VECTORS>& corner = probes[row].Corners;
            if (IsNear(ReadVector(corner[0]), positions[index]) == true &&
                IsNear(ReadVector(corner[1]), first) == true &&
                IsNear(ReadVector(corner[2]), -outgoing[previous]) == true &&
                IsNear(ReadVector(corner[3]), {0, 0, 1}) == true)
            {
                ++cornerMatches;
            }
        }
        const bool isSelected = aperture.HasHorizontalOnly == false || first.Y == 0;
        if (edgeMatches != (isSelected == true ? 1U : 0U) || cornerMatches != (aperture.HasNoCorners == true ? 0U : 1U))
        {
            return false;
        }
    }
    return probes[0].Counts.Vector[0] == segments && probes[0].Counts.Vector[2] == corners;
}

/// Independent detector locations in mm. The second half tests the quarter turn.
[[nodiscard]] inline bool CheckDetectorProbe(const Aperture& aperture,
                                             const ProbeWord& probe,
                                             usize index,
                                             float32 sensorX,
                                             BorrowedView<const renderer::AnalyticSurface> surfaces) noexcept
{
    constexpr usize CONTROLS = 8;
    constexpr usize QUADRANTS = 4;
    constexpr StaticArray<math::Vector2, CONTROLS> POINTS_MM{{
        {0, 0},
        {149, 89},
        {150, 0},
        {0, 90},
        {150, 90},
        {151, 0},
        {0, 91},
        {330, 0},
    }};
    constexpr float32 MILLIMETRES_PER_METRE = 1000;
    constexpr float32 MAGNIFICATION = (SOURCE_Z_WORLD - SENSOR_Z_WORLD) / SOURCE_Z_WORLD;
    const usize quadrant = index / CONTROLS;
    const math::Vector2 offset = POINTS_MM[index % CONTROLS];
    const float32 x = (quadrant >= QUADRANTS ? offset.Y : offset.X) * ((quadrant & 1) == 0 ? 1.F : -1.F);
    const float32 y = (quadrant >= QUADRANTS ? offset.X : offset.Y) * ((quadrant & 2) == 0 ? 1.F : -1.F);
    const math::Vector3 pointWorld{sensorX + x / MILLIMETRES_PER_METRE, y / MILLIMETRES_PER_METRE, SENSOR_Z_WORLD};
    // Divide in millimetres before narrowing, so 90 mm maps to the stored 30 mm rim exactly.
    const float32 u = (sensorX * MILLIMETRES_PER_METRE + x) / (MAGNIFICATION * MILLIMETRES_PER_METRE);
    const float32 v = y / (MAGNIFICATION * MILLIMETRES_PER_METRE);
    const bool isInside = math::Abs(u) < aperture.HalfWidthWorld && math::Abs(v) < aperture.HalfHeightWorld;
    const bool isBeyond = aperture.IsPlate == true && (math::Abs(u) > PLATE_X_WORLD || math::Abs(v) > PLATE_Y_WORLD);
    const bool isBlocked = isInside == false && isBeyond == false;
    const bool isRimControl =
        sensorX == 0 && (math::Abs(x) == 150 || math::Abs(y) == 90 || math::Abs(x) == 90 || math::Abs(y) == 150);
    const math::Vector3d delta{pointWorld.X, pointWorld.Y, SENSOR_Z_WORLD - SOURCE_Z_WORLD};
    const float64 distance = math::Length(delta);
    const renderer::AnalyticScreenSegment crossing
    {
        .OriginWorld = {isRimControl == true ? u : 0, isRimControl == true ? v : 0, SOURCE_Z_WORLD},
        .DirectionWorld = isRimControl == true ? math::Vector3d{0, 0, -1} : delta * (1 / distance),
        .MaxDistanceWorld = distance,
    };
    return IsNear(ReadVector(probe), pointWorld) == true &&
           renderer::IsAnalyticScreenSegmentBlocked(surfaces, crossing) == isBlocked &&
           probe.Last == (isBlocked == true ? 1U : 0U);
}
} // namespace ludus::testing::screens
