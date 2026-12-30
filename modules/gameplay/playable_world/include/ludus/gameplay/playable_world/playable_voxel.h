#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/content/voxel/voxel_grid.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/runtime/resources/scene.h>

#include <string_view>

/// @file
/// Collidable voxel grids of a cooked playable World. The scene holds their drawable meshes; the cells travel beside
/// them so that Play can collide with and edit the grid. The layout is in
/// docs/architecture/playable-world-workflow.md, "Voxel grids".
namespace ludus::first_person
{
/// Object of the decoded scene that draws one palette material of a voxel grid.
struct PlayerVoxelObject final
{
    foundation::usize ObjectIndex = 0; ///< Index into the decoded scene's objects.
    foundation::uint16 Material = 0;   ///< Palette index the object draws, in [1, Palette.GetSize()].
};

/// A Voxel Grid entity with a Static Collider.
struct PlayerVoxelGrid final
{
    std::string_view Entity;                      ///< Authored entity identifier, borrowed from the manifest.
    foundation::math::Affine3 ObjectToWorld{};    ///< The grid's metre-scaled object space to World metres.
    content::voxel::VoxelGrid Grid;               ///< Cells and palette the World starts with.
    foundation::Array<PlayerVoxelObject> Objects; ///< One per palette material drawn at the start; empty for no cells.
};

/// Read the manifest's voxelGrids member and the LUVOX assets that follow the scene in the payload.
/// @param value The member: a nonempty array of grids in payload order.
/// @param objects The manifest's object records, in scene order.
/// @param scene The decoded scene.
/// @param bytes Payload after the scene. The assets must fill it exactly.
/// @param outGrids Replaced on success only.
/// @return False for an unknown field, a size, digest or decoding error, or an object that another record owns.
[[nodiscard]] bool TryReadPlayableVoxels(foundation::parsing::JsonValue value,
                                         foundation::parsing::JsonValue objects,
                                         const resources::SceneDefinition& scene,
                                         foundation::BorrowedView<const foundation::uint8> bytes,
                                         foundation::Array<PlayerVoxelGrid>& outGrids) noexcept;
} // namespace ludus::first_person
