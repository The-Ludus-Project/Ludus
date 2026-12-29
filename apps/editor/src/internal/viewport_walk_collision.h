#pragma once

#include <ludus/gameplay/traversal/walking_controller.h>

namespace ludus::editor
{
struct RenderScene;

/// Extract authored Static Collider instances and start a walk. A rejected candidate preserves the current walk.
[[nodiscard]] gameplay::traversal::WalkingController::StartStatus
StartWorldWalk(const RenderScene& scene,
               foundation::math::Vector3d eyeWorld,
               gameplay::traversal::WalkingController& inoutWalk) noexcept;
/// Stage all edited surfaces against the active walk before publishing the corresponding scene.
[[nodiscard]] gameplay::traversal::WalkingController::StartStatus
RefreshWorldWalk(const RenderScene& scene, gameplay::traversal::WalkingController& inoutWalk) noexcept;
/// Extract authored Static Collider instances and cook them without placing the player; Place then tests spawns.
/// A rejected candidate preserves the current walk.
[[nodiscard]] gameplay::traversal::WalkingController::StartStatus
CookWorldWalk(const RenderScene& scene, gameplay::traversal::WalkingController& inoutWalk) noexcept;
} // namespace ludus::editor
