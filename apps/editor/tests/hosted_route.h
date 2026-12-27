#pragma once

#include <QString>
#include <QStringList>

namespace ludus::editor::tests
{
/// Run the native player's scripted route through the Editor Play viewport, including the visibility receipt.
void PlayHostedRoute(const QString& player, QStringList arguments, const QString& log);
} // namespace ludus::editor::tests
