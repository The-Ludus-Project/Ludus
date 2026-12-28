#pragma once

#include <ludus/content/scene_cook/static_groom.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/geometry.hpp>

#include <QByteArray>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QString>

namespace ludus::editor
{
struct RenderScene;
inline constexpr QLatin1StringView WORLD_STATIC_GROOM{"staticGroom"};

struct PreviewGroom final
{
    content::scene_cook::StaticGroomSettings Settings;
    foundation::Array<foundation::geometry::StrandSpan> Spans;
    foundation::math::Aabb3 BoundsWorld;
};

[[nodiscard]] bool
ParseWorldGroom(const QJsonObject& member, content::scene_cook::StaticGroomSettings& outSettings, QString& outError);
[[nodiscard]] bool AttachWorldGroom(const content::scene_cook::StaticGroomSettings& settings,
                                    const QByteArray& source,
                                    RenderScene& inoutScene,
                                    QString& outError);
} // namespace ludus::editor
