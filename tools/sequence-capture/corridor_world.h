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

/// Version-4 source-object identity of each box, in CORRIDOR_BOXES order. A sequence binds one with subobject
/// zero; its base transform is the box center without rotation or scale, so the half extents stay mesh scale.
inline constexpr foundation::StaticArray<std::string_view, CORRIDOR_BOX_COUNT> CORRIDOR_BOX_OBJECTS{
    std::string_view{"5688046d-86a6-4957-a355-9a38912c68b7"}, // Floor.
    std::string_view{"ef484e9c-ac52-43aa-99a4-002a637b720b"}, // Left wall.
    std::string_view{"534a7534-876e-4b9b-96db-4f77c02a420b"}, // Right wall.
    std::string_view{"5d1f0e7a-93c2-4b8e-a4f6-1e2d3c4b5a69"}, // Near object.
    std::string_view{"e97786b5-3ce0-4771-a3d5-c1ea6df5959b"}, // Far object.
    std::string_view{"378fe71c-3de6-4d74-b2ab-d0726b9fc1ec"}, // Occluder.
    std::string_view{"f22854e0-695d-456f-8750-4435ca7da6ea"}, // Final target.
    std::string_view{"dd43a15a-b529-41e9-b81f-4a4ed190f420"}, // Entrance beam.
    std::string_view{"777a32c8-f724-4414-96b3-3947418f594a"}, // Landmark.
};

/// Version-4 identity of the corridor World document that sequences reference.
inline constexpr std::string_view CORRIDOR_WORLD_DOCUMENT = "0b7e8c1d-2f43-4a96-9d51-6c2e4f8a1b3d";
/// Name accepted by `--world`.
inline constexpr std::string_view CORRIDOR_WORLD_NAME = "corridor";
} // namespace ludus::tools::sequence_capture
