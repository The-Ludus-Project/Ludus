#pragma once

#include <QJsonArray>
#include <QString>

namespace ludus::editor
{
class WorldDocument;
struct RenderScene;

/// Resolve World Interact Sequence components against the composed Raster scene and embed their cooked clips.
[[nodiscard]] bool EncodeWorldPlaySequences(const QString& root,
                                            const QString& relativeWorld,
                                            const WorldDocument& world,
                                            const RenderScene& scene,
                                            QJsonArray& inoutEntities,
                                            QString& outError);
} // namespace ludus::editor
