#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
class WorldDocument;

/// Whether the authored entity can be controlled by a Play switch.
[[nodiscard]] bool CanToggleWorldLight(const QJsonObject& entity);
/// Identify the first On Interact rule that needs repair before Play prepares a candidate.
[[nodiscard]] QString FindWorldSwitchProblem(const WorldDocument& world, QString& outRepair);
/// Resolve typed actions and authored identities before writing a World snapshot.
[[nodiscard]] bool
EncodeWorldPlaySwitches(const WorldDocument& world, QJsonArray& inoutEntities, bool& outHasSwitches, QString& outError);

/// Locate the invalid binding and its editable field before Play or export.
[[nodiscard]] QString FindFlashlightProblem(const WorldDocument& world, QString& outField, QString& outRepair);

/// Add checked behavior records for the prepared World and bind them to the trusted paired-cooker package.
[[nodiscard]] bool EncodeWorldPlayBehaviors(const WorldDocument& world,
                                            const QByteArray& cookedPackage,
                                            QJsonArray& inoutEntities,
                                            QJsonObject& outPackage,
                                            QString& outError);
} // namespace ludus::editor
