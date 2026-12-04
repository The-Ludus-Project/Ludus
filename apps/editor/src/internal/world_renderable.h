#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
enum class WorldRenderableSource : foundation::uint8
{
    None,
    WorldAsset,
    ImportedMesh,
};

/// The mesh slot of a World entity. Properties use the renderable role names, or carry the
/// imported slot's resource IDs and placement. Imported slots take precedence in legacy mixed records.
struct WorldRenderable final
{
    WorldRenderableSource Source = WorldRenderableSource::None;
    QJsonObject Properties;

    [[nodiscard]] QString GetMesh() const;
    [[nodiscard]] bool IsVisible() const;
};

[[nodiscard]] QString GetWorldRenderableComponentId();

/// Read a slot without changing the saved record. With a binding, read the component and property
/// names from the project's preview descriptor. Without one, read the built-in Renderable component.
[[nodiscard]] WorldRenderable ReadWorldRenderable(const QJsonObject& entity, const QJsonObject& binding = {});
} // namespace ludus::editor
