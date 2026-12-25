#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Stage just the bound music and its stereo file beside a private Play or Release snapshot.
[[nodiscard]] bool
StageWorldAmbience(const QString& root, const QString& destination, QJsonObject& inoutBinding, QString& outError);
/// Stage every cue that the World's zones play into one revision beside a snapshot.
/// @param world World document that owns the zones.
/// @param outZones The snapshot's "ambienceZones" member; empty when no zone is heard.
/// @param outWarnings Receives the enabled zones that have no cue yet.
/// @param outError On failure, names the zone and the cue to repair.
[[nodiscard]] bool StageWorldAmbienceZones(const QString& root,
                                           const QString& destination,
                                           const QJsonObject& world,
                                           QJsonObject& outZones,
                                           QStringList& outWarnings,
                                           QString& outError);
/// List the music resource IDs saved in the project's content/catalog.json, in catalog (resource ID) order.
/// Returns an empty list when no project is open or the catalog is missing or invalid.
[[nodiscard]] QStringList ListWorldAmbienceMusicIds(const QString& projectRoot);
} // namespace ludus::editor
