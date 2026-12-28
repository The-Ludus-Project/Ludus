#pragma once

// Applies the plan of a glTF import (EditorSceneResult::Response, import_plan) to World entities, and describes it
// before the author accepts it. Both use one decision per component, so the preview states what the import does.
// Rules: docs/development/best-effort-scene-import.md#precedence-of-world-edits.

#include <ludus/foundation/base/types.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

namespace ludus::editor
{
class WorldDocument;

/// What an import does with one World component that the source declares or declared before.
enum class ImportComponentAction : foundation::uint8
{
    /// Newly declared and absent: the import adds it.
    Add,
    /// Declared and present: it stays, with its World edits.
    Keep,
    /// Declared at the last import and now absent: the author removed it, and it stays off.
    LeaveOff,
    /// Present, but the source no longer declares it: it stays.
    KeepUndeclared,
    /// The source value could not be read: the component stays as it is.
    Unread,
    /// The World's component definitions lack it.
    Unavailable,
    /// The entity is a fluid surface, which a static collider would block.
    LeaveOffWater,
};

/// One decision of ResolveImportComponents.
struct ImportComponentDecision final
{
    /// World component ID.
    QString Component;
    ImportComponentAction Action = ImportComponentAction::Add;
};

/// Decide the source components of one plan entry against its entity's current components.
/// @param entry An item of import_plan's entities.
/// @param components The entity's `components` object; empty for an entity the import adds.
[[nodiscard]] QList<ImportComponentDecision>
ResolveImportComponents(const WorldDocument& world, const QJsonObject& entry, const QJsonObject& components);

/// Apply plan to entities: refresh each updated entity's mesh, material and source record and add components.
/// Names, placement, visibility, material overrides and other components stay as they are.
/// @param world World that supplies component definitions; entities may differ from its draft.
/// @param inoutEntities Unchanged on failure.
/// @param outError Set on failure: a planned entity is missing.
[[nodiscard]] bool
ApplyImportPlan(const WorldDocument& world, const QJsonObject& plan, QJsonArray& inoutEntities, QString& outError);

/// Lines naming the entities the import adds, updates and leaves, and every component decision; empty without a plan.
[[nodiscard]] QString DescribeImportPlan(const WorldDocument& world, const QJsonObject& plan);
} // namespace ludus::editor
