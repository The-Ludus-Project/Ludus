#pragma once

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
/// One change that resolves a terrain conflict. The Terrain panel offers it as a button and confirms it before it
/// edits the draft.
struct TerrainRepair final
{
    /// Recipe with the repair applied.
    QJsonObject Recipe;
    /// Button text naming the change, for example "Lower lake 1 to 4.25 m".
    QString Action;
    /// What the change does to the authored data, for the confirmation.
    QString Consequence;
};
} // namespace ludus::editor
