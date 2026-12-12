#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QLatin1StringView>
#include <QSet>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
class WorldDocument;

/// Entity member that hides a legacy imported scene instance (one saved with an entity-level `scene` member). It
/// is written only as `false`; an absent member means visible, so a World that hides nothing keeps its earlier
/// bytes. Canonical imported meshes and authored meshes keep their Renderable component's own `visible` property
/// instead (see docs/development/editor-workspace.md#hide-and-show-entities).
inline constexpr QLatin1StringView WORLD_ENTITY_VISIBLE{"visible"};

/// Whether an entity is drawn, as the entity list and inspector present it.
enum class WorldEntityVisibility : foundation::uint8
{
    NotApplicable,  ///< The entity has no mesh that visibility controls, such as a light, player or terrain.
    Visible,        ///< Drawn in the viewport and in Play.
    Hidden,         ///< Hidden by its own setting.
    HiddenByParent, ///< Visible itself, but a hidden scene ancestor hides it.
};

/// @brief Keys of the imported scene entities that are not drawn.
///
/// An imported instance is hidden when its own setting hides it (IsWorldSceneSlotMarkedHidden) or when any scene
/// ancestor (its slot's `parent` chain, in either saved record) is hidden. WorldDocument::SceneLevel leaves these
/// instances out, so neither the viewport nor Play cooks, draws or collides with them.
/// @param draft A validated World record.
[[nodiscard]] QSet<QString> GetHiddenSceneEntityKeys(const QJsonObject& draft);

/// @brief Whether `entity` is drawn.
/// @param world The World that holds `entity`.
/// @param entity One of the World's entity records.
/// @param renderableBinding The World's Renderable binding ({component, properties}, RenderScene::RenderableBinding);
/// empty selects the built-in Renderable component of a default World.
/// @param hiddenSceneKeys GetHiddenSceneEntityKeys of the World's draft.
[[nodiscard]] WorldEntityVisibility GetWorldEntityVisibility(const WorldDocument& world,
                                                             const QJsonObject& entity,
                                                             const QJsonObject& renderableBinding,
                                                             const QSet<QString>& hiddenSceneKeys);

/// @brief Hide or show entities as one undo step ("Hide Entities" or "Show Entities").
///
/// An imported scene instance writes its slot's visibility (SetWorldSceneSlotVisible); an authored mesh writes its
/// Renderable binding's `visible` property. Hiding a scene parent also hides its scene descendants; their own
/// settings are kept, so showing the parent again restores them.
/// @param keys Entity keys (WorldDocument::GetEntityKey) to change; every one must have a mesh.
/// @param renderableBinding As for GetWorldEntityVisibility.
/// @param outError Why the edit was refused and how to repair it. Failure preserves the draft and history; an
/// unchanged World adds no history.
/// @return Whether the World holds the requested visibility.
[[nodiscard]] bool SetWorldEntitiesVisible(WorldDocument& inoutWorld,
                                           const QStringList& keys,
                                           bool isVisible,
                                           const QJsonObject& renderableBinding,
                                           QString& outError);

/// Whether an entity record's optional WORLD_ENTITY_VISIBLE member is valid: absent, or `false` on a legacy
/// imported scene instance. Sets outError to the repair when it is not.
[[nodiscard]] bool IsWorldEntityVisibleMemberValid(const QJsonObject& entity, QString& outError);
} // namespace ludus::editor
