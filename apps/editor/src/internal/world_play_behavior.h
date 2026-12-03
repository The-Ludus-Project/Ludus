#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
class WorldDocument;

/// Add checked behavior records for the prepared World and bind them to the trusted paired-cooker package.
[[nodiscard]] bool EncodeWorldPlayBehaviors(const WorldDocument& world,
                                            const QByteArray& cookedPackage,
                                            QJsonArray& inoutEntities,
                                            QJsonObject& outPackage,
                                            QString& outError);
} // namespace ludus::editor
