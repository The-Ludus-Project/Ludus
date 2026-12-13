#pragma once

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
/// Stage just the bound music and its stereo file beside a private Play or Release snapshot.
[[nodiscard]] bool
StageWorldAmbience(const QString& root, const QString& destination, QJsonObject& inoutBinding, QString& outError);
} // namespace ludus::editor
