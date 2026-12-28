#pragma once

#include "internal/world_foliage_build.h"

#include <ludus/foundation/math/transform.hpp>

#include <QString>

// Foliage of a RenderScene: the species' meshes and surfaces beside the World's own, and one stand of placements per
// species and terrain. Authored Worlds and decoded cooked scenes build the same parts.

namespace ludus::editor
{
struct PreviewObject;
struct RenderScene;

/// Read the uniform scale of a terrain that carries foliage.
/// @return False with the transform to change when the terrain is rotated, mirrored or scaled unevenly.
[[nodiscard]] bool TryGetWorldFoliageScale(const foundation::math::Affine3& terrainToWorld,
                                           foundation::float32& outScale,
                                           QString& outError);
/// Add a terrain's cooked foliage to an authored scene. An empty build adds nothing.
/// @param terrain Terrain object that carries the foliage; its transform passed TryGetWorldFoliageScale.
/// @return False with the cause; inoutScene is then unusable.
[[nodiscard]] bool AppendWorldFoliage(const PreviewObject& terrain,
                                      const WorldFoliageBuild& build,
                                      RenderScene& inoutScene,
                                      QString& outError);
/// Rebuild the foliage of a scene decoded from cooked bytes from its Definition.
/// @return False with the cause; inoutScene is then unusable.
[[nodiscard]] bool LoadCookedFoliage(RenderScene& inoutScene, QString& outError);
} // namespace ludus::editor
