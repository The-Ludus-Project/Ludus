#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <string_view>

/// The built-in SQ1 acceptance World: an entrance, a corridor with distinct near and far
/// objects, an occluder, a final target and one red landmark that both shots of the
/// exact-frame cut see. Flat, unlit colors make each object's display value predictable.
/// tools/sequence-capture/acceptance.py restates this table for its independent checks;
/// keep both in step (the World digest pins it, so a stale copy fails preflight).
namespace ludus::tools::sequence_capture
{
/// One axis-aligned box: center and half extents in world units, linear RGB color.
struct CorridorBox final
{
    foundation::math::Vector3 CenterWorld{};
    foundation::math::Vector3 HalfExtent{};
    foundation::math::Vector3 Color{};
};

/// Number of boxes in the corridor World.
inline constexpr foundation::usize CORRIDOR_BOX_COUNT = 9;
/// Index of the red landmark box.
inline constexpr foundation::usize CORRIDOR_LANDMARK_INDEX = 8;

/// The corridor, in a fixed order that the World digest covers.
inline constexpr foundation::StaticArray<CorridorBox, CORRIDOR_BOX_COUNT> CORRIDOR_BOXES{
    // Floor from the entrance (z = 12) to beyond the target (z = -25).
    CorridorBox{{0, -0.05F, -6.5F}, {3, 0.05F, 18.5F}, {0.18F, 0.18F, 0.18F}},
    // Blue left wall and green right wall.
    CorridorBox{{-3.1F, 2, -6.5F}, {0.1F, 2, 18.5F}, {0.05F, 0.1F, 0.3F}},
    CorridorBox{{3.1F, 2, -6.5F}, {0.1F, 2, 18.5F}, {0.05F, 0.3F, 0.1F}},
    // Yellow near object beside the entrance and cyan far object.
    CorridorBox{{-1.5F, 0.5F, 4}, {0.5F, 0.5F, 0.5F}, {0.9F, 0.8F, 0.1F}},
    CorridorBox{{1.5F, 0.5F, -12}, {0.5F, 0.5F, 0.5F}, {0.1F, 0.8F, 0.9F}},
    // Light gray occluder across the left half of the corridor.
    CorridorBox{{-1.75F, 1.5F, -8}, {1.25F, 1.5F, 0.1F}, {0.6F, 0.6F, 0.6F}},
    // Purple final target near the far end.
    CorridorBox{{-1.5F, 1, -18}, {0.5F, 1, 0.5F}, {0.6F, 0.1F, 0.6F}},
    // Dark ceiling beam marking the entrance.
    CorridorBox{{0, 3.9F, 11}, {3, 0.1F, 0.3F}, {0.3F, 0.2F, 0.1F}},
    // Red landmark that both cameras of the cut see from opposite directions.
    CorridorBox{{1, 1, -5}, {0.25F, 0.25F, 0.25F}, {1, 0, 0}},
};

/// Version-4 identity of the corridor World document that sequences reference.
inline constexpr std::string_view CORRIDOR_WORLD_DOCUMENT = "0b7e8c1d-2f43-4a96-9d51-6c2e4f8a1b3d";
/// Name accepted by `--world`.
inline constexpr std::string_view CORRIDOR_WORLD_NAME = "corridor";
} // namespace ludus::tools::sequence_capture
