#include "internal/world_document_screens.h"

#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_document_data.h"
#include "internal/world_planar_construction.h"
#include "internal/world_planar_mask.h"
#include "internal/world_planar_screen.h"

#include <QJsonArray>

namespace ludus::editor
{
using namespace foundation;
namespace renderer = graphics::renderer;
using runtime::world_data::WorldDataStatus;
namespace
{
/// GetAnalyticSurfaceComponentId as text that outlives the provider. A refresh reads every selected screen again, so
/// a project schema with another component name needs no entry.
constexpr StaticArray<std::string_view, 1> SCREEN_COMPONENTS{{"analyticSurface"}};

[[nodiscard]] QJsonObject ReadComponent(const QJsonObject& entity, const QString& component)
{
    return entity.value(QStringLiteral("components")).toObject().value(component).toObject();
}

/// Read the shape of enabled Analytic Surface values.
[[nodiscard]] WorldDataStatus
ReadShape(const QJsonObject& values, const QJsonValue& construction, renderer::WorldScreen& inoutScreen)
{
    const QString shape = values.value(QStringLiteral("shape")).toString();
    QString error;
    if (shape == QStringLiteral("plane"))
    {
        inoutScreen.Kind = renderer::WorldScreenKind::Plane;
    }
    else if (shape == QStringLiteral("halfPlane"))
    {
        inoutScreen.Kind = renderer::WorldScreenKind::HalfPlane;
    }
    else if (IsWorldPlanarMask(values) == true && construction.isUndefined() == true)
    {
        inoutScreen.Kind = renderer::WorldScreenKind::PlanarMask;
        return ReadWorldPlanarMask(values, inoutScreen.Mask, error) == true ? WorldDataStatus::Ready
                                                                            : WorldDataStatus::InvalidValue;
    }
    else if (IsWorldPlanarMask(values) == true)
    {
        WorldPlanarConstruction authored;
        if (ReadWorldPlanarConstruction(construction.toObject(), authored, error) == false)
        {
            return WorldDataStatus::InvalidValue;
        }
        inoutScreen.Kind = renderer::WorldScreenKind::Construction;
        inoutScreen.Nodes = Move(authored.Nodes);
        inoutScreen.Root = authored.Root;
        inoutScreen.IsStrictSlitScreen = authored.IsStrictSlitScreen;
        inoutScreen.MaxInstances = WORLD_PLANAR_SCREEN_INSTANCES;
        inoutScreen.MaxBytes = WORLD_PLANAR_SCREEN_BYTES;
    }
    return WorldDataStatus::Ready;
}
} // namespace

WorldDocumentScreens::WorldDocumentScreens(const WorldDocumentData& world) noexcept
    : mWorld(world), mProvider(*this, SCREEN_COMPONENTS)
{
}

WorldDataStatus WorldDocumentScreens::ReadScreen(std::string_view entity, renderer::WorldScreen& outScreen) noexcept
{
    const WorldDocument& document = mWorld.GetDocument();
    if (mDraft != document.Draft())
    {
        mDraft = document.Draft();
        mEntities.clear();
        for (const QJsonValue value : mDraft.value(QStringLiteral("entities")).toArray())
        {
            const QJsonObject item = value.toObject();
            mEntities.insert(document.GetEntityKey(item), item);
        }
    }
    const QString key = QString::fromUtf8(entity.data(), static_cast<qsizetype>(entity.size()));
    const QHash<QString, QJsonObject>::const_iterator item = mEntities.constFind(key);
    if (item == mEntities.constEnd())
    {
        return WorldDataStatus::Unresolved;
    }
    outScreen.SourceId = ComputeRenderSceneSourceId(key);
    if (document.HasBuiltInSchema() == true)
    {
        const QJsonObject values = ReadComponent(*item, GetAnalyticSurfaceComponentId());
        if (values.isEmpty() == true)
        {
            return WorldDataStatus::Ready;
        }
        if (values.value(QStringLiteral("enabled")).toBool() == false)
        {
            outScreen.Kind = renderer::WorldScreenKind::Absent;
            return WorldDataStatus::Ready;
        }
        outScreen.IsCoveredSideFlipped = values.value(QStringLiteral("flipCoveredSide")).toBool();
        return ReadShape(values, values.value(WORLD_PLANAR_SCREEN), outScreen);
    }
    // A project schema names its component and properties in the preview descriptor.
    const QJsonObject binding = mWorld.GetAnalyticSurfaceBinding();
    const QJsonObject component = ReadComponent(*item, binding.value(QStringLiteral("component")).toString());
    if (component.isEmpty() == true)
    {
        return WorldDataStatus::Ready;
    }
    QJsonObject values;
    const QJsonObject properties = binding.value(QStringLiteral("properties")).toObject();
    for (QJsonObject::const_iterator property = properties.begin(); property != properties.end(); ++property)
    {
        values.insert(property.key(), component.value(property.value().toString()));
    }
    if (values.value(QStringLiteral("enabled")).toBool() == false)
    {
        outScreen.Kind = renderer::WorldScreenKind::Absent;
        return WorldDataStatus::Ready;
    }
    return ReadShape(values, QJsonValue(QJsonValue::Undefined), outScreen);
}

void WorldDocumentScreens::Reset()
{
    mProvider.Reset();
    mEntities.clear();
    mDraft = {};
}
} // namespace ludus::editor
