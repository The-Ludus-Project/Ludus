#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QList>

namespace ludus::editor
{
enum class TerrainBrush : foundation::uint8
{
    Off,
    Flatten,
    RaiseLower,
    Smooth,
    Paint,
    RelaxSlope,
};

/// Stable visual IDs shared by generated rules, saved paint strokes and the material picker.
namespace terrain_palette
{
inline constexpr foundation::uint16 GRASS = 1;
inline constexpr foundation::uint16 DIRT = 2;
inline constexpr foundation::uint16 ROCK = 3;
inline constexpr foundation::uint16 MUD = 4;
inline constexpr foundation::uint16 SNOW = 5;
} // namespace terrain_palette

struct TerrainStroke final
{
    QList<foundation::math::Vector2> PointsMesh;
    foundation::float32 Radius = 0;
    TerrainBrush Brush = TerrainBrush::Flatten;
    foundation::float32 Value = 0;
    foundation::uint16 MaterialId = 0;
};

/// One terrain-local falloff over the entire polyline. Overlapping segments contribute only once.
[[nodiscard]] foundation::float32 ComputeTerrainStrokeWeight(const TerrainStroke& stroke,
                                                             foundation::math::Vector2 positionMesh);
} // namespace ludus::editor
