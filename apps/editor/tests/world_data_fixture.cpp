#include "world_data_fixture.h"

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/world_data_pages.h"

#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QScopedPointer>
#include <QTreeWidgetItem>
#include <QtGlobal>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
using foundation::float64;
using foundation::int32;
namespace staging = runtime::render_script_staging;

namespace
{
const QString GRAPH = QStringLiteral("graphs/room/main.lurender.json");
const QString INPUT = QStringLiteral("Main/edges");
const QString SOURCE = QStringLiteral("records.luslh");
const QString TYPE = QStringLiteral("Edge");
constexpr int32 STRIDE = 32;
constexpr int32 DIRECTION_OFFSET = 16;
constexpr int32 SIDE_OFFSET = 28;
constexpr int32 FLOAT3_LANES = 3;
constexpr int32 KEY_BYTES = 32;
constexpr int32 EDGE_CAPACITY = 8;

/// Shared by every fixture World, so two Worlds of one test never repeat an entity key.
SequentialEntropy sEntropy;
} // namespace

WorldDataTestWorld::WorldDataTestWorld(const QString& preset)
{
    QString error;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(Document.LoadSchema(schema, error) == true);
    REQUIRE(Document.New(error) == true);
    Left = Create(preset, 1);
    Right = Create(preset, 2);
    if (Right < Left)
    {
        qSwap(Left, Right);
    }
    Hinge = Create(QStringLiteral("Hinge"), 0);
    SetProperty(Left, QStringLiteral("transform"), QStringLiteral("x"), 1);
    SetProperty(Right, QStringLiteral("transform"), QStringLiteral("x"), 2);
}

QString WorldDataTestWorld::Create(const QString& preset, float64 x)
{
    QString entity;
    QString error;
    REQUIRE(CreateWorldObject(Document, MakeSequentialEntropySource(sEntropy), preset, entity, error) == true);
    SetProperty(entity, QStringLiteral("transform"), QStringLiteral("x"), x);
    return entity;
}

void WorldDataTestWorld::SetProperty(const QString& entity,
                                     const QString& component,
                                     const QString& property,
                                     const QJsonValue& value)
{
    const QJsonObject record = Document.Entity(entity);
    QJsonObject components = record.value(QStringLiteral("components")).toObject();
    QJsonObject values = components.value(component).toObject();
    values.insert(property, value);
    components.insert(component, values);
    QString error;
    const bool isEdited = Document.Edit(entity, components, record.value(QStringLiteral("name")).toString(), error);
    INFO(error.toStdString());
    REQUIRE(isEdited == true);
}

void WorldDataTestWorld::RotateHinge(float64 degrees)
{
    SetProperty(Hinge, QStringLiteral("transform"), QStringLiteral("rz"), degrees);
}

WorldDataLayout MakeEdgeLayout(int32 capacity)
{
    WorldDataLayout layout
    {
        .Source = SOURCE,
        .Type = TYPE,
        .Capacity = capacity,
        .Stride = STRIDE,
        .Fields =
            {
                {QStringLiteral("OriginWorld"), staging::ValueType::Float32, FLOAT3_LANES, 0},
                {QStringLiteral("DirectionWorld"), staging::ValueType::Float32, FLOAT3_LANES, DIRECTION_OFFSET},
                {QStringLiteral("Side"), staging::ValueType::UInt32, 1, SIDE_OFFSET},
            },
        .Keys = {},
        .Problem = {},
    };
    layout.Keys.insert(QStringLiteral("metal"), QByteArray(KEY_BYTES, '\x01'));
    return layout;
}

WorldDataEntry MakeSurfaceEntry()
{
    WorldDataEntry entry;
    entry.Id = QStringLiteral("edges");
    entry.Name = QStringLiteral("Edges");
    entry.Graph = GRAPH;
    entry.Input = INPUT;
    entry.Selection.Component = GetAnalyticSurfaceComponentId();
    entry.Selection.Capacity = EDGE_CAPACITY;
    entry.Mappings = {
        {QStringLiteral("OriginWorld"),
         QStringLiteral("pose.position"),
         {},
         QStringLiteral("m"),
         QStringLiteral("World")},
        {QStringLiteral("DirectionWorld"), QStringLiteral("pose.axis-x"), {}, {}, QStringLiteral("World")},
        {QStringLiteral("Side"), {}, {1}, {}, {}},
    };
    return entry;
}

WorldDataEntry MakeFenceEntry()
{
    WorldDataEntry entry = MakeSurfaceEntry();
    entry.Extraction =
    {
        .Provider = QStringLiteral("fence-fixture"),
        .Operation = QStringLiteral("edges"),
        .InputDomain = QStringLiteral("fence"),
        .ElementType = QStringLiteral("edge"),
        .MaxElements = static_cast<int32>(runtime::world_data::tests::MAX_FENCE_EDGES),
        .Predicates = {},
    };
    entry.Mappings = {
        {QStringLiteral("OriginWorld"),
         QStringLiteral("element.Edge.PointLocal"),
         {},
         QStringLiteral("m"),
         QStringLiteral("World")},
        {QStringLiteral("DirectionWorld"), QStringLiteral("element.Edge.NormalLocal"), {}, {}, QStringLiteral("World")},
        {QStringLiteral("Side"), QStringLiteral("element.Edge.Side"), {}, {}, {}},
    };
    return entry;
}

WorldDataProvider MakeFenceProvider(runtime::world_data::tests::FenceWorld& inoutFences)
{
    return
    {
        .Id = QStringLiteral("fence-fixture"),
        .Label = QStringLiteral("Fence fixture"),
        .ProviderOrNull = &inoutFences,
    };
}

WorldDataTestHost::WorldDataTestHost(WorldDataTestWorld& inoutWorld)
    : mWorld(&inoutWorld), mLayout(MakeEdgeLayout(EDGE_CAPACITY))
{
    Inputs.append({ .Name = INPUT, .Source = SOURCE, .Type = TYPE, .Capacity = EDGE_CAPACITY });
}

void WorldDataTestHost::NotifyWorld()
{
    Q_EMIT WorldChanged();
}

void WorldDataTestHost::OpenWorld(WorldDataTestWorld& inoutWorld, const QString& key)
{
    mWorld = &inoutWorld;
    mWorldKey = key;
    Q_EMIT WorldChanged();
}

void WorldDataTestHost::SetLayout(const WorldDataLayout& layout)
{
    mLayout = layout;
    Q_EMIT LayoutChanged();
}

void WorldDataTestHost::SetRenderState(const WorldDataRenderState& state)
{
    mRender = state;
    Q_EMIT RenderStateChanged();
}

void WorldDataTestHost::SetProviders(const QList<WorldDataProvider>& providers)
{
    mProviders = providers;
    Q_EMIT ProvidersChanged();
}

const WorldDataWorld* WorldDataTestHost::GetWorldOrNull() const
{
    return mWorld->Document.Loaded() == true ? &mWorld->Data : nullptr;
}

QString WorldDataTestHost::GetWorldKey() const
{
    return mWorldKey;
}

WorldDataPoses WorldDataTestHost::GetPoses() const
{
    return {};
}

QStringList WorldDataTestHost::GetSelectedEntities() const
{
    return Selection;
}

bool WorldDataTestHost::SelectEntities(const QStringList& entities)
{
    QStringList existing;
    for (const QString& entity : entities)
    {
        if (mWorld->Document.Entity(entity).isEmpty() == false)
        {
            existing.append(entity);
        }
    }
    if (existing.isEmpty() == true)
    {
        return false;
    }
    Selection = existing;
    return true;
}

QList<WorldDataProvider> WorldDataTestHost::GetProviders() const
{
    return mProviders;
}

QString WorldDataTestHost::GetGraph() const
{
    return GRAPH;
}

QList<WorldDataInput> WorldDataTestHost::ListInputs() const
{
    return Inputs;
}

QList<WorldDataRecordType> WorldDataTestHost::ListRecordTypes() const
{
    return {{ .Source = SOURCE, .Type = TYPE }};
}

QString WorldDataTestHost::MakeInputName(const QString& label) const
{
    return QStringLiteral("Main/") + QString(label).replace(QLatin1Char(' '), QLatin1Char('_'));
}

bool WorldDataTestHost::ApplyInput(const WorldDataInput& input, QString& outError)
{
    if (Refusal.isEmpty() == false)
    {
        outError = Refusal;
        return false;
    }
    for (WorldDataInput& existing : Inputs)
    {
        if (existing.Name == input.Name)
        {
            existing = input;
            return true;
        }
    }
    Inputs.append(input);
    return true;
}

void WorldDataTestHost::OpenRecordType(const WorldDataRecordType& type)
{
    OpenedTypes.append(type);
}

void WorldDataTestHost::RebuildGraph()
{
    ++RebuildCount;
}

QString WorldDataTestHost::GetShaderTarget() const
{
    return QStringLiteral("metal");
}

WorldDataLayout WorldDataTestHost::GetLayout(const WorldDataInput& input)
{
    WorldDataLayout layout = mLayout;
    layout.Capacity = input.Capacity;
    return layout;
}

WorldDataRenderState WorldDataTestHost::GetRenderState(const QString& input) const
{
    return input == INPUT ? mRender : WorldDataRenderState();
}

void DropSource(WorldDataFieldTree& inoutFields, const QString& destination, const QString& source)
{
    for (int32 row = 0; row < inoutFields.topLevelItemCount(); ++row)
    {
        QTreeWidgetItem* item = inoutFields.topLevelItem(row);
        if (item->data(0, Qt::UserRole).toString() != destination)
        {
            continue;
        }
        const QScopedPointer<QMimeData> data(WorldDataFieldTree::MakeSourceData(source));
        const QPointF position = inoutFields.visualItemRect(item).center();
        // Qt 6.12 deprecates the integer position, which is the only form in older Linux and Windows kits.
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
        QDragEnterEvent enter(position, Qt::CopyAction, data.data(), Qt::LeftButton, Qt::NoModifier);
#else
        QDragEnterEvent enter(position.toPoint(), Qt::CopyAction, data.data(), Qt::LeftButton, Qt::NoModifier);
#endif
        REQUIRE(QApplication::sendEvent(inoutFields.viewport(), &enter) == true);
        CHECK(enter.isAccepted() == true);
        QDropEvent drop(position, Qt::CopyAction, data.data(), Qt::LeftButton, Qt::NoModifier);
        REQUIRE(QApplication::sendEvent(inoutFields.viewport(), &drop) == true);
        QApplication::processEvents();
        return;
    }
    FAIL("Missing shader field");
}
} // namespace ludus::editor::tests
