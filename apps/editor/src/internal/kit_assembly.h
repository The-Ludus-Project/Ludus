#pragma once

// The kit assemblies an environment pack installation put into a project, as World documents to add to an open World
// (docs/architecture/open-world.md#construction-kits-wb14-implemented).

#include <QJsonObject>
#include <QList>
#include <QString>

namespace ludus::editor
{
/// One installed assembly.
struct KitAssemblyChoice final
{
    QString Id;   ///< Assembly ID, for TryMakeKitAssemblyWorld.
    QString Name; ///< Display name.
};

/// List the assemblies installed in a project, by ID.
/// @param outChoices Replaced on success; empty when the installed packs provide none.
/// @param outError The property and its repair when the installed kit cannot be read.
[[nodiscard]] bool
TryListKitAssemblies(const QString& projectRoot, QList<KitAssemblyChoice>& outChoices, QString& outError);

/// Place an installed assembly and write its pieces as a default World document, without a light or a player.
/// @param identitySeed Text that every entity ID follows from. Use a fresh one for each addition to a World.
/// @param outWorld Replaced on success; unchanged otherwise.
/// @param outError The property and its repair on failure.
[[nodiscard]] bool TryMakeKitAssemblyWorld(const QString& projectRoot,
                                           const QString& assembly,
                                           const QString& identitySeed,
                                           QJsonObject& outWorld,
                                           QString& outError);

/// Add every entity of a kit World to an open default World's draft. The draft keeps its own scene settings and takes
/// the kit World's when it has none.
/// @param outPieces IDs of the added entities that carry a piece's placement.
/// @return The merged draft, for WorldDocument::Restore.
[[nodiscard]] QJsonObject
MergeKitAssemblyWorld(const QJsonObject& draft, const QJsonObject& kitWorld, QStringList& outPieces);
} // namespace ludus::editor
