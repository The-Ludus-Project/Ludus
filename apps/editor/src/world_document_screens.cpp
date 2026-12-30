#include "internal/world_document_screens.h"

#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/world_data_graph_host.h"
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
[[nodiscard]] WorldDataStatus ReadShape(const QString& key,
                                        const QJsonObject& values,
                                        const QJsonValue& construction,
                                        const WorldPlanarScreens& accepted,
                                        renderer::WorldScreen& inoutScreen)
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
        const QJsonObject screen = construction.toObject();
        geometry::PlanarConstruction authored;
        if (ReadWorldPlanarConstruction(screen, inoutScreen.Nodes, authored, error) == false)
        {
            return WorldDataStatus::InvalidValue;
        }
        const bool isContour = screen.value(QStringLiteral("version")).toInt() == SCREEN_CONTOUR_VERSION;
        inoutScreen.Kind =
            isContour == true ? renderer::WorldScreenKind::Contours : renderer::WorldScreenKind::Construction;
        inoutScreen.ScreenToEntity = GetScreenToEntity(screen);
        inoutScreen.Root = authored.Root;
        inoutScreen.IsStrictSlitScreen = authored.IsStrictSlitScreen;
        inoutScreen.MaxInstances = authored.MaxInstances;
        inoutScreen.MaxBytes = authored.MaxBytes;
        // The scene draws one surface per opaque interval when one mask cannot hold the openings.
        WorldScreenMasks masks;
        if (isContour == false && ReadWorldPlanarScreen(construction, accepted, masks, error) == true &&
            masks.size() > 1)
        {
            for (qsizetype interval = 0; interval < masks.size(); ++interval)
            {
                if (inoutScreen.IntervalSourceIds.TryAdd(ComputeScreenIntervalSourceId(key, interval)) == false)
                {
                    return WorldDataStatus::OutOfMemory;
                }
            }
        }
    }
    return WorldDataStatus::Ready;
}
} // namespace

WorldDocumentScreens::WorldDocumentScreens(const WorldDocumentData& world) noexcept
    : mWorld(world), mProvider(*this, SCREEN_COMPONENTS),
      mContours(*this, SCREEN_COMPONENTS, renderer::WorldBoundaryDomain::FiniteSegment)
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
        return ReadShape(key, values, values.value(WORLD_PLANAR_SCREEN), document.GetPlanarScreens(), outScreen);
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
    return ReadShape(key, values, QJsonValue(QJsonValue::Undefined), document.GetPlanarScreens(), outScreen);
}

void WorldDocumentScreens::RegisterProviders(WorldDataGraphHost& inoutHost)
{
    const bool hasLines = inoutHost.AddProvider(
    {
        .Id = QStringLiteral("evaluatedGeometry"),
        .Label = QStringLiteral("Evaluated Geometry"),
        .ProviderOrNull = &mProvider,
    });
    LUDUS_REQUIRE(hasLines == true);
    const bool hasContours = inoutHost.AddProvider(
    {
        .Id = QStringLiteral("planarContours"),
        .Label = QStringLiteral("Planar Contours"),
        .ProviderOrNull = &mContours,
        .ShouldCountFilteredElements = true,
    });
    LUDUS_REQUIRE(hasContours == true);
}

void WorldDocumentScreens::Reset()
{
    mProvider.Reset();
    mContours.Reset();
    mEntities.clear();
    mDraft = {};
}
} // namespace ludus::editor
