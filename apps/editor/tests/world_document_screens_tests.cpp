#include "internal/world_data_preview.h"
#include "internal/world_document_screens.h"
#include "internal/world_planar_screen.h"
#include "internal/world_strip.h"
#include "planar_screen_fixture.h"
#include "virtual_detector_world.h"
#include "world_data_fixture.h"

#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/world_boundaries.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstring>

// Boundaries of authored screens as World Data rows (issue 4217).

namespace
{
using namespace ludus::editor;
using namespace ludus::editor::tests;
using namespace Qt::StringLiterals;
namespace renderer = ludus::graphics::renderer;
using ludus::foundation::float32;
using ludus::foundation::int32;
using ludus::foundation::int64;
using ludus::foundation::uint64;

constexpr int32 CAPACITY = 16;
constexpr int64 DOUBLE_SLIT_EDGES = 4;
const QString SURFACE = QStringLiteral("analyticSurface");

[[nodiscard]] WorldDataEntry MakeBoundaryEntry()
{
    WorldDataEntry entry = MakeSurfaceEntry();
    entry.Extraction =
    {
        .Provider = QStringLiteral("evaluatedGeometry"),
        .Operation = QStringLiteral("Enumerate Boundaries"),
        .InputDomain = QStringLiteral("Evaluated Geometry"),
        .ElementType = QStringLiteral("Boundary"),
        .MaxElements = CAPACITY,
        .Predicates = {},
    };
    entry.Selection.Capacity = CAPACITY;
    entry.Mappings = {
        {QStringLiteral("OriginWorld"),
         QStringLiteral("element.Origin"),
         {},
         QStringLiteral("m"),
         QStringLiteral("World")},
        {QStringLiteral("DirectionWorld"), QStringLiteral("element.CoveredDirection"), {}, {}, QStringLiteral("World")},
        {QStringLiteral("Side"), QStringLiteral("element.Domain"), {}, {}, {}},
    };
    return entry;
}

/// Two planar masks, of which the left one is a double slit, and their boundary rows.
struct ScreenFixture final
{
    explicit ScreenFixture(const QString& preset = QStringLiteral("Analytic Planar Mask")) : World(preset) {}

    WorldDataTestWorld World;
    WorldDocumentScreens Screens{World.Data};
    WorldDataEntry Entry = MakeBoundaryEntry();
    WorldDataLayout Layout = MakeEdgeLayout(CAPACITY);
    WorldDataPoses Poses;
    WorldDataPreview Preview;

    void SetSurface(const QString& entity, const QString& property, const QJsonValue& value)
    {
        World.SetProperty(entity, SURFACE, property, value);
    }

    [[nodiscard]] bool Refresh()
    {
        const QString target = QStringLiteral("metal");
        const QString key = QStringLiteral("room");
        return Preview.Refresh(
        {
            .World = World.Data,
            .WorldKey = key,
            .Entry = Entry,
            .Layout = Layout,
            .Target = target,
            .ProviderOrNull = &Screens.GetProvider(),
            .Poses = Poses,
        });
    }

    void RequireRefresh()
    {
        const bool isRefreshed = Refresh();
        INFO(Preview.GetSnapshot().Problem.toStdString());
        REQUIRE(isRefreshed == true);
    }

    /// Element keys of one screen's rows.
    [[nodiscard]] QSet<QString> GetKeys(const QString& entity) const
    {
        QSet<QString> keys;
        for (int64 row = 0; row < Preview.GetSnapshot().ActiveCount; ++row)
        {
            const WorldDataRow record = Preview.GetRow(row);
            if (record.Entity == entity)
            {
                keys.insert(record.Element);
            }
        }
        return keys;
    }
};
} // namespace

TEST_CASE("A saved construction gives World Data its surviving edges", "[editor][world-data][planar-csg]")
{
    ScreenFixture fixture;
    fixture.SetSurface(fixture.World.Left, WORLD_PLANAR_SCREEN, MakeSlitConstruction());
    fixture.SetSurface(fixture.World.Right, u"enabled"_s, false);
    fixture.RequireRefresh();
    const WorldDataSnapshot& snapshot = fixture.Preview.GetSnapshot();
    CHECK(snapshot.MatchedCount == 2);
    CHECK(snapshot.ActiveCount == DOUBLE_SLIT_EDGES);
    const QSet<QString> keys = fixture.GetKeys(fixture.World.Left);
    CHECK(keys.size() == DOUBLE_SLIT_EDGES);
    CHECK(fixture.GetKeys(fixture.World.Right).isEmpty() == true);

    // Motion and spacing keep every identity. Only spacing evaluates the construction again.
    const QByteArray records = snapshot.Bytes;
    const uint64 evaluations = fixture.Screens.GetProvider().GetEvaluationCount();
    fixture.World.SetProperty(fixture.World.Left, u"transform"_s, u"x"_s, 3);
    fixture.RequireRefresh();
    CHECK(snapshot.Bytes != records);
    CHECK(fixture.GetKeys(fixture.World.Left) == keys);
    CHECK(fixture.Screens.GetProvider().GetEvaluationCount() == evaluations);
    constexpr double WIDE_PITCH = 0.4;
    fixture.SetSurface(fixture.World.Left, WORLD_PLANAR_SCREEN, MakeSlitConstruction(WIDE_PITCH));
    fixture.RequireRefresh();
    CHECK(fixture.GetKeys(fixture.World.Left) == keys);
    CHECK(fixture.Screens.GetProvider().GetEvaluationCount() == evaluations + 1);

    // Both screens switched off leave an empty, valid set.
    fixture.SetSurface(fixture.World.Left, u"enabled"_s, false);
    fixture.RequireRefresh();
    CHECK(snapshot.ActiveCount == 0);
}

TEST_CASE("The line provider rejects a rectangular aperture and recovers on a slit",
          "[editor][world-data][planar-csg][rectangle]")
{
    ScreenFixture fixture;
    fixture.SetSurface(fixture.World.Right, u"enabled"_s, false);
    fixture.SetSurface(fixture.World.Left, WORLD_PLANAR_SCREEN, MakeSlitConstruction());
    fixture.RequireRefresh();
    const WorldDataSnapshot& snapshot = fixture.Preview.GetSnapshot();
    const uint64 version = snapshot.Version;
    const QByteArray records = snapshot.Bytes;
    fixture.SetSurface(fixture.World.Left, WORLD_PLANAR_SCREEN, MakeRectangleScreen(false));
    REQUIRE(fixture.Refresh() == false);
    CHECK(snapshot.Place == WorldDataProblemPlace::Extraction);
    CHECK(snapshot.ProblemEntity == fixture.World.Left);
    CHECK(snapshot.Version == version);
    CHECK(snapshot.Bytes == records);
    fixture.SetSurface(fixture.World.Left, WORLD_PLANAR_SCREEN, MakeSlitConstruction());
    fixture.RequireRefresh();
    CHECK(snapshot.Problem.isEmpty() == true);
    CHECK(snapshot.ActiveCount == DOUBLE_SLIT_EDGES);
}

TEST_CASE("A turned screen with three slits lists the edges of its scene surfaces", "[editor][world-data][planar-csg]")
{
    constexpr int32 SLITS = 3;
    constexpr float32 TOLERANCE_METRES = 0.000001F;
    ScreenFixture fixture;
    QJsonObject screen = MakeSlitConstruction();
    screen.insert(u"version"_s, SCREEN_ARRAY_VERSION);
    screen.insert(u"angleDegrees"_s, 30);
    QJsonArray nodes = screen.value(u"nodes"_s).toArray();
    for (qsizetype index = 0; index < nodes.size(); ++index)
    {
        QJsonObject node = nodes.at(index).toObject();
        if (node.value(u"operation"_s) == u"linearArray"_s)
        {
            node.insert(u"count"_s, SLITS);
            nodes.replace(index, node);
        }
    }
    screen.insert(u"nodes"_s, nodes);
    fixture.SetSurface(fixture.World.Left, WORLD_PLANAR_SCREEN, screen);
    fixture.SetSurface(fixture.World.Right, u"enabled"_s, false);
    fixture.RequireRefresh();
    const WorldDataSnapshot& snapshot = fixture.Preview.GetSnapshot();
    REQUIRE(snapshot.ActiveCount == 2 * SLITS);

    const RenderScene scene = LoadScene(fixture.World.Document);
    REQUIRE(scene.AnalyticSurfaces.size() == SLITS + 1);
    const QByteArray entity = fixture.World.Left.toUtf8();
    const renderer::EvaluatedWorldScreen* evaluationOrNull = fixture.Screens.GetProvider().GetEvaluationOrNull(
        {entity.constData(), static_cast<ludus::foundation::usize>(entity.size())});
    REQUIRE(evaluationOrNull != nullptr);
    int64 row = 0;
    for (const PreviewAnalyticSurface& shown : scene.AnalyticSurfaces)
    {
        renderer::AnalyticSurface surface;
        surface.SourceId = shown.SourceId;
        surface.Kind = shown.Kind;
        surface.Mask = shown.Mask;
        surface.ShapeToWorld = shown.ShapeToWorld;
        for (ludus::foundation::uint32 index = 0; index < renderer::GetAnalyticEdgeCount(surface); ++index, ++row)
        {
            renderer::AnalyticEdge edge;
            REQUIRE(renderer::TryGetAnalyticEdge({&surface, 1}, 0, index, edge) == true);
            const renderer::WorldBoundary& boundary =
                evaluationOrNull->Boundaries[static_cast<ludus::foundation::usize>(row)];
            CHECK(boundary.SourceId == shown.SourceId);
            CHECK(boundary.BoundaryId == edge.BoundaryId);
            std::array<float32, 2> origin{};
            std::memcpy(origin.data(), snapshot.Bytes.constData() + row * snapshot.Stride, sizeof(origin));
            CHECK(qAbs(origin[0] - static_cast<float32>(edge.PointWorld.X)) < TOLERANCE_METRES);
            CHECK(qAbs(origin[1] - static_cast<float32>(edge.PointWorld.Y)) < TOLERANCE_METRES);
        }
    }
    CHECK(row == snapshot.ActiveCount);
}

TEST_CASE("Half-planes and unbounded planes give one edge and none", "[editor][world-data][analytic-surface]")
{
    ScreenFixture fixture(QStringLiteral("Analytic Half-Plane"));
    fixture.SetSurface(fixture.World.Right, u"shape"_s, u"plane"_s);
    fixture.RequireRefresh();
    const WorldDataSnapshot& snapshot = fixture.Preview.GetSnapshot();
    REQUIRE(snapshot.ActiveCount == 1);
    const WorldDataRow authored = fixture.Preview.GetRow(0);
    CHECK(authored.Entity == fixture.World.Left);

    // The other side is covered, so the vector into the screen turns around and the line stays.
    fixture.SetSurface(fixture.World.Left, u"flipCoveredSide"_s, true);
    fixture.RequireRefresh();
    const WorldDataRow flipped = fixture.Preview.GetRow(0);
    CHECK(flipped.Element == authored.Element);
    CHECK(flipped.Values[0] == authored.Values[0]);
    CHECK(flipped.Values[1] != authored.Values[1]);

    // A sphere has no straight edge. The refusal names it and keeps the last version.
    const uint64 version = snapshot.Version;
    fixture.SetSurface(fixture.World.Right, u"shape"_s, u"sphere"_s);
    CHECK(fixture.Refresh() == false);
    CHECK(snapshot.Place == WorldDataProblemPlace::Extraction);
    CHECK(snapshot.ProblemEntity == fixture.World.Right);
    CHECK(snapshot.Version == version);
}

TEST_CASE("World Data reads the World state of the shown scene", "[editor][world-data]")
{
    WorldDataTestWorld world;
    world.Data.FollowDocument();
    const QJsonObject saved = world.Document.Draft();
    const QSharedPointer<const WorldDocument> scene = QSharedPointer<const WorldDocument>::create(world.Document);
    CHECK(world.Data.IsShownBy(scene) == true);
    CHECK(world.Data.IsShownBy({}) == true);

    // The document changes first. Its records wait for the scene of the edit.
    world.SetProperty(world.Left, u"transform"_s, u"x"_s, 3);
    world.Data.FollowDocument();
    CHECK(world.Data.GetDraft() == world.Document.Draft());
    CHECK(world.Data.IsShownBy(scene) == false);

    // A scene of an earlier state brings its own World along, and an unrelated notification keeps it.
    world.Data.FollowScene(scene);
    CHECK(world.Data.GetDraft() == saved);
    CHECK(world.Data.IsShownBy(scene) == true);
    world.Data.FollowDocument();
    CHECK(world.Data.GetDraft() == saved);

    // The next edit reads the document again.
    world.SetProperty(world.Left, u"transform"_s, u"x"_s, 4);
    world.Data.FollowDocument();
    CHECK(world.Data.GetDraft() == world.Document.Draft());
}
