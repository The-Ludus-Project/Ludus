#include "internal/world_document_data.h"

#include "internal/builtin_world.h"
#include "internal/render_preview.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

namespace ludus::editor
{
namespace
{
/// The built-in schema's Transform, in the form of a preview descriptor's binding.
[[nodiscard]] QJsonObject MakeBuiltInTransformBinding()
{
    QJsonObject properties;
    for (const QString& name : {QStringLiteral("x"),
                                QStringLiteral("y"),
                                QStringLiteral("z"),
                                QStringLiteral("rx"),
                                QStringLiteral("ry"),
                                QStringLiteral("rz"),
                                QStringLiteral("sx"),
                                QStringLiteral("sy"),
                                QStringLiteral("sz")})
    {
        properties.insert(name, name);
    }
    return {{QStringLiteral("component"), QStringLiteral("transform")}, {QStringLiteral("properties"), properties}};
}
} // namespace

const QJsonObject& WorldDocumentData::GetDraft() const
{
    return mDocument.Draft();
}

const QJsonObject& WorldDocumentData::GetSchema() const
{
    return mDocument.Schema();
}

QString WorldDocumentData::GetEntityKey(const QJsonObject& entity) const
{
    return mDocument.GetEntityKey(entity);
}

QString WorldDocumentData::GetEntityName(const QString& key) const
{
    return mDocument.Entity(key).isEmpty() == true ? QString() : mDocument.GetQualifiedEntityName(key);
}

QString WorldDocumentData::GetParent(const QJsonObject& entity) const
{
    const QString parent = mDocument.GetHierarchyParent(entity);
    if (parent.isEmpty() == false || mDocument.HasBuiltInSchema() == false)
    {
        return parent;
    }
    // The scene places a light that is attached to a fixture mesh in the fixture's space.
    return entity.value(QStringLiteral("components"))
        .toObject()
        .value(QStringLiteral("light"))
        .toObject()
        .value(WORLD_LIGHT_FIXTURE_MESH)
        .toString();
}

WorldDataPlacement WorldDocumentData::ReadPlacement(const QJsonObject& entity,
                                                    foundation::math::Affine3& outPlacement) const
{
    QJsonObject placement = mDocument.GetObjectPlacement(entity);
    if (placement.isEmpty() == true)
    {
        // Lights, cameras and analytic surfaces read the Transform that the World's preview descriptor names.
        const QJsonObject binding = mDocument.HasBuiltInSchema() == true ? MakeBuiltInTransformBinding()
                                    : mWorkspaceOrNull != nullptr
                                        ? mWorkspaceOrNull->GetRenderPreview().Scene().TransformBinding
                                        : QJsonObject();
        placement = WorldDocument::MakeBoundPlacement(binding, entity.value(QStringLiteral("components")).toObject());
    }
    if (placement.isEmpty() == true)
    {
        return WorldDataPlacement::None;
    }
    if (mDocument.IsTransformHinge(entity) == true)
    {
        outPlacement = foundation::math::ToAffine3(mDocument.GetHingeToWorld(mDocument.GetEntityKey(entity)));
        return WorldDataPlacement::InWorld;
    }
    outPlacement = WorldDocument::MakeSceneMeshToParent(placement);
    return WorldDataPlacement::InParent;
}
} // namespace ludus::editor
