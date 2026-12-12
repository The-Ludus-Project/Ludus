#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
enum class WorldRenderableSource : foundation::uint8
{
    None,
    WorldAsset,
    ImportedMesh,
};

/// Where an entity record keeps its imported mesh slot.
enum class WorldSceneSlotRecord : foundation::uint8
{
    None,        ///< The entity has no imported mesh slot.
    SceneMember, ///< The legacy entity-level `scene` object, with an optional entity-level `"visible": false`.
    Renderable,  ///< The canonical built-in Renderable component (`components.renderable`) with an imported mesh.
};

/// The mesh slot of a World entity. Properties use the renderable role names, or carry the
/// imported slot's resource IDs and placement. Imported slots take precedence in legacy mixed records.
struct WorldRenderable final
{
    WorldRenderableSource Source = WorldRenderableSource::None;
    /// The saved record of an imported slot; None for World asset slots and entities without a mesh.
    WorldSceneSlotRecord Record = WorldSceneSlotRecord::None;
    /// For an imported slot, the fields ReadWorldSceneSlot returns, without its visibility.
    QJsonObject Properties;

    [[nodiscard]] QString GetMesh() const;
    [[nodiscard]] bool IsVisible() const;
};

[[nodiscard]] QString GetWorldRenderableComponentId();

/// Whether a built-in Renderable component's values name an imported mesh resource (`mesh/<uuid>`). World asset
/// IDs cannot contain a slash, so this selects the canonical imported slot. WorldDocument::Validate admits such a
/// component only in a World that uses the built-in schema.
[[nodiscard]] bool IsWorldImportedRenderable(const QJsonObject& renderableValues);

/// Read a slot without changing the saved record. With a binding, read the component and property
/// names from the project's preview descriptor. Without one, read the built-in Renderable component.
/// A legacy `scene` member takes precedence over a component, whose values are then kept but not drawn.
[[nodiscard]] WorldRenderable ReadWorldRenderable(const QJsonObject& entity, const QJsonObject& binding = {});

/// @brief The saved record that holds the entity's imported mesh slot.
[[nodiscard]] WorldSceneSlotRecord GetWorldSceneSlotRecord(const QJsonObject& entity);

/// @brief Whether the entity has an imported mesh slot, in either saved record.
[[nodiscard]] bool HasWorldSceneSlot(const QJsonObject& entity);

/// @brief The imported mesh slot as saved: `mesh`, `material`, `parent`, `basis`, the unbound `position`,
/// `rotation` and `scale`, and the optional per-slot overrides (`coating`, `project_brdf`, `hair_card`, `skin`,
/// `eye`, `emission_mode`). Visibility is not part of the slot (see IsWorldSceneSlotMarkedHidden).
/// @return An empty object when the entity has no imported slot. A schema `scene_transform` binding's values stay
/// in their component; WorldDocument::ScenePlacement adds them.
[[nodiscard]] QJsonObject ReadWorldSceneSlot(const QJsonObject& entity);

/// @brief Replace an entity's imported slot fields in the record that already holds them.
///
/// A legacy `scene` member stays one, so editing an older World never moves its slot or its inactive component
/// values. A canonical Renderable keeps its `visible` value.
/// @param inoutEntity An entity with an imported slot; an entity without one is left unchanged.
/// @param slot The new slot fields, without visibility.
void WriteWorldSceneSlot(QJsonObject& inoutEntity, const QJsonObject& slot);

/// @brief The canonical built-in Renderable component for an imported mesh slot.
/// @param slot The slot fields (ReadWorldSceneSlot's fields, with unbound placement).
/// @param isVisible Whether the mesh draws.
[[nodiscard]] QJsonObject MakeWorldImportedRenderable(const QJsonObject& slot, bool isVisible);

/// @brief Whether the imported slot's own setting hides it, ignoring its scene ancestors.
[[nodiscard]] bool IsWorldSceneSlotMarkedHidden(const QJsonObject& entity);

/// @brief Write the imported slot's own visibility in its saved record.
///
/// A legacy slot writes `"visible": false` beside its `scene` member and removes the member to show it, so a World
/// that hides nothing keeps its earlier bytes. A canonical slot writes its Renderable's `visible` property.
/// @param inoutEntity An entity with an imported slot; an entity without one is left unchanged.
void SetWorldSceneSlotVisible(QJsonObject& inoutEntity, bool isVisible);
} // namespace ludus::editor
