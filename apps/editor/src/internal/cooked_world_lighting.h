#pragma once

#include <QByteArray>
#include <QString>

namespace ludus::editor
{
struct RenderScene;

/// Read the saved native centroid bake, verify the current extraction, and encode its lighting records.
/// An empty result indicates that preparation should keep realtime lighting.
[[nodiscard]] QByteArray EncodeCookedWorldLighting(const QString& worldPath, const RenderScene& scene);

/// Bind the section to the complete playable manifest and add the section's integrity digest.
void SealCookedWorldLighting(const QByteArray& manifest, QByteArray& inoutLighting);
} // namespace ludus::editor
