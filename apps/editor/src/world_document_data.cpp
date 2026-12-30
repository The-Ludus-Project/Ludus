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

void WorldDocumentData::FollowDocument()
{
    if (mDocumentDraft != mDocument.Draft())
    {
        mDocumentDraft = mDocument.Draft();
        mSceneWorld.reset();
    }
}

void WorldDocumentData::FollowScene(const QSharedPointer<const WorldDocument>& world)
{
    const bool isDocument = world.isNull() == true || world->Draft() == mDocument.Draft();
    mSceneWorld = isDocument == true ? QSharedPointer<const WorldDocument>{} : world;
}

bool WorldDocumentData::IsShownBy(const QSharedPointer<const WorldDocument>& world) const
{
    return world.isNull() == true || world->Draft() == GetDocument().Draft();
}

const WorldDocument& WorldDocumentData::GetDocument() const noexcept
{
    return mSceneWorld.isNull() == true ? mDocument : *mSceneWorld;
}

QJsonObject WorldDocumentData::GetAnalyticSurfaceBinding() const
{
    return mWorkspaceOrNull != nullptr ? mWorkspaceOrNull->GetRenderPreview().Scene().AnalyticSurfaceBinding
                                       : QJsonObject();
}

const QJsonObject& WorldDocumentData::GetDraft() const
{
    return GetDocument().Draft();
}

const QJsonObject& WorldDocumentData::GetSchema() const
{
    return GetDocument().Schema();
}

QString WorldDocumentData::GetEntityKey(const QJsonObject& entity) const
{
    return GetDocument().GetEntityKey(entity);
}

QString WorldDocumentData::GetEntityName(const QString& key) const
{
    return GetDocument().Entity(key).isEmpty() == true ? QString() : GetDocument().GetQualifiedEntityName(key);
}

QString WorldDocumentData::GetParent(const QJsonObject& entity) const
{
    QString parent = GetDocument().GetHierarchyParent(entity);
    if (parent.isEmpty() == false || GetDocument().HasBuiltInSchema() == false)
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
    QJsonObject placement = GetDocument().GetObjectPlacement(entity);
    if (placement.isEmpty() == true)
    {
        // Lights, cameras and analytic surfaces read the Transform that the World's preview descriptor names.
        const QJsonObject binding = GetDocument().HasBuiltInSchema() == true ? MakeBuiltInTransformBinding()
                                    : mWorkspaceOrNull != nullptr
                                        ? mWorkspaceOrNull->GetRenderPreview().Scene().TransformBinding
                                        : QJsonObject();
        placement = WorldDocument::MakeBoundPlacement(binding, entity.value(QStringLiteral("components")).toObject());
    }
    if (placement.isEmpty() == true)
    {
        return WorldDataPlacement::None;
    }
    if (GetDocument().IsTransformHinge(entity) == true)
    {
        outPlacement = foundation::math::ToAffine3(GetDocument().GetHingeToWorld(GetDocument().GetEntityKey(entity)));
        return WorldDataPlacement::InWorld;
    }
    outPlacement = WorldDocument::MakeSceneMeshToParent(placement);
    return WorldDataPlacement::InParent;
}
} // namespace ludus::editor
