#include "internal/world_renderable.h"

#include <QJsonValue>

namespace ludus::editor
{
QString GetWorldRenderableComponentId()
{
    return QStringLiteral("renderable");
}

QString WorldRenderable::GetMesh() const
{
    return Properties.value(QStringLiteral("mesh")).toString();
}

bool WorldRenderable::IsVisible() const
{
    return Source == WorldRenderableSource::ImportedMesh ||
           (Source == WorldRenderableSource::WorldAsset && Properties.value(QStringLiteral("visible")).toBool());
}

WorldRenderable ReadWorldRenderable(const QJsonObject& entity, const QJsonObject& binding)
{
    const QJsonValue imported = entity.value(QStringLiteral("scene"));
    if (imported.isObject() == true)
    {
        return {WorldRenderableSource::ImportedMesh, imported.toObject()};
    }

    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    const QString component = binding.isEmpty() == true ? GetWorldRenderableComponentId()
                                                        : binding.value(QStringLiteral("component")).toString();
    if (components.contains(component) == false)
    {
        return {};
    }
    const QJsonObject values = components.value(component).toObject();
    if (binding.isEmpty() == true)
    {
        return {WorldRenderableSource::WorldAsset, values};
    }
    QJsonObject properties;
    const QJsonObject mapping = binding.value(QStringLiteral("properties")).toObject();
    for (QJsonObject::const_iterator property = mapping.constBegin(); property != mapping.constEnd(); ++property)
    {
        properties.insert(property.key(), values.value(property.value().toString()));
    }
    return {WorldRenderableSource::WorldAsset, properties};
}
} // namespace ludus::editor
