#pragma once

#include <QJsonObject>
#include <QString>

class QWidget;

namespace ludus::editor
{
/// Ask for an Earth location and explicit consent before reading a public surface tile.
/// Cancellation or an unavailable source leaves the terrain draft untouched.
[[nodiscard]] bool ChooseGeographicTerrain(QWidget& inoutParent,
                                           const QString& python,
                                           const QJsonObject& observer,
                                           QJsonObject& outSource);
} // namespace ludus::editor
