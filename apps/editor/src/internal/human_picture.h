#pragma once

#include <ludus/content/procedural/character/human_hair.h>
#include <ludus/foundation/base/types.h>

#include <QImage>

// Pictures of a cooked Generated Human for choosing a hair style. They are drawn on the CPU, so a picture needs neither
// the viewport nor its GPU device and comes out the same on every backend. They compare shapes and dyes; the viewport
// shows the renderer's materials.

namespace ludus::editor
{
struct RenderScene;

/// Draw a person's head for one hair region on a transparent background. Every picture of a region uses the same view,
/// which follows only the eyes: another style never moves it.
/// @param human A scene that holds one human, placed at the origin (AppendHumanToScene).
/// @param side Pixels per side.
/// @return A null image when the scene has no eyes to look at or memory runs out.
[[nodiscard]] QImage
DrawHumanPicture(const RenderScene& human, content::procedural::HumanHairRegion region, foundation::int32 side);
} // namespace ludus::editor
