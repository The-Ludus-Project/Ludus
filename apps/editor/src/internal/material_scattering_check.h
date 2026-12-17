#pragma once

#include <QString>

namespace ludus::resources
{
struct SceneDefinition;
struct SceneMaterial;
} // namespace ludus::resources

namespace ludus::editor
{
class WorldDocument;

/// Snapshot of the resolved CPU response. The check borrows the cooked material only during the call.
[[nodiscard]] QString CheckMaterialScattering(const resources::SceneDefinition& definition,
                                              const resources::SceneMaterial& material);

/// List inherited and overridden bindings, including slots that replaced the selected resource.
[[nodiscard]] QString DescribeMaterialConsumers(const WorldDocument& world, const QString& resourceId);
} // namespace ludus::editor
