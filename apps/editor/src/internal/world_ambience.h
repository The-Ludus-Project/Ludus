#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Stage just the bound music and its stereo file beside a private Play or Release snapshot.
[[nodiscard]] bool
StageWorldAmbience(const QString& root, const QString& destination, QJsonObject& inoutBinding, QString& outError);
/// List the music resource IDs saved in the project's content/catalog.json, in catalog (resource ID) order.
/// Returns an empty list when no project is open or the catalog is missing or invalid.
[[nodiscard]] QStringList ListWorldAmbienceMusicIds(const QString& projectRoot);
} // namespace ludus::editor
