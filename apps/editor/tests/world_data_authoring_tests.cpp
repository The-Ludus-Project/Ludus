#include "internal/world_data_declaration.h"
#include "internal/world_data_document.h"
#include "internal/world_data_live_set.h"
#include "internal/world_data_mapping.h"
#include "internal/world_data_preview.h"
#include "world_data_fixture.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#if defined(Q_OS_WIN)
#    include <ludus/foundation/filesystem/filesystem.hpp>
#endif

// World Data declarations, their project file, field mapping and packed preview (issue 4207), without widgets.

namespace
{
using namespace ludus::editor;
using namespace ludus::editor::tests;
using ludus::foundation::int32;
using ludus::foundation::int64;
using ludus::foundation::uint64;
using ludus::runtime::render_script_staging::ValueType;
using ludus::runtime::world_data::WorldElementComparison;
using ludus::runtime::world_data::WorldElementSpace;
using ludus::runtime::world_data::tests::FenceWorld;

constexpr int32 CAPACITY = 8;

/// One preview with its inputs.
struct PreviewFixture final
{
    explicit PreviewFixture(const QString& preset = QStringLiteral("Analytic Half-Plane")) : World(preset) {}

    WorldDataTestWorld World;
    FenceWorld Fences;
    WorldDataEntry Entry = MakeSurfaceEntry();
    WorldDataLayout Layout = MakeEdgeLayout(CAPACITY);
    QString WorldKey = QStringLiteral("room");
    WorldDataPoses Poses;
    WorldDataPreview Preview;

    [[nodiscard]] bool Refresh()
    {
        const QString target = QStringLiteral("metal");
        return Preview.Refresh(
        {
            .World = World.Data,
            .WorldKey = WorldKey,
            .Entry = Entry,
            .Layout = Layout,
            .Target = target,
            .ProviderOrNull = &Fences,
            .Poses = Poses,
        });
    }
};

[[nodiscard]] QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

[[nodiscard]] QList<WorldDataSourceField> ListSurfaceSources(const WorldDataTestWorld& world,
                                                             const WorldDataEntry& entry)
{
    return ListWorldDataSources(world.Data.GetSchema(), entry, nullptr);
}
} // namespace

TEST_CASE("World Data declarations keep every choice through their project file", "[editor][world-data]")
{
    WorldDataEntry fence = MakeFenceEntry();
    fence.Id = QStringLiteral("fence");
    fence.Name = QStringLiteral("Fence");
    fence.Input = QStringLiteral("Main/fence");
    fence.Extraction.Predicates = {{QStringLiteral("Edge.Side"), 0, WorldElementComparison::Equal, 1}};
    fence.Selection.IsExactlyOne = true;
    WorldDataProject project;
    project.Entries = {MakeSurfaceEntry(), fence};
    REQUIRE(FindWorldDataProblem(project).isEmpty() == true);
    const QByteArray bytes = WriteWorldDataProject(project);
    WorldDataProject decoded;
    QString error;
    const bool isRead = ReadWorldDataProject(bytes, decoded, error);
    INFO(error.toStdString());
    REQUIRE(isRead == true);
    CHECK((decoded == project) == true);
    CHECK(WriteWorldDataProject(decoded) == bytes);

    // Two declarations cannot fill one input, and a refused read keeps the previous project.
    project.Entries[1].Input = project.Entries[0].Input;
    CHECK(FindWorldDataProblem(project).isEmpty() == false);
    CHECK(ReadWorldDataProject("{", decoded, error) == false);
    CHECK(error.isEmpty() == false);
    CHECK(decoded.Entries.size() == 2);
}

TEST_CASE("The World Data document undoes, saves, reopens and survives a failed reload", "[editor][world-data]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).canonicalPath();
    const QString path = QDir(root).filePath(GetWorldDataFileName());
    WorldDataDocument document;
    document.SetProject(root);
    REQUIRE(document.IsOpen() == true);
    CHECK(document.GetDraft().Entries.isEmpty() == true);
    WorldDataProject project;
    project.Entries = {MakeSurfaceEntry()};
    QString error;
    REQUIRE(document.Edit(project, "Add World Data", error) == true);
    CHECK(document.IsDirty() == true);
    CHECK(QFile::exists(path) == false);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft().Entries.isEmpty() == true);
    REQUIRE(document.Redo() == true);
    REQUIRE(document.Save() == true);
    CHECK(document.IsDirty() == false);

    WorldDataDocument reopened;
    reopened.SetProject(root);
    CHECK((reopened.GetDraft() == project) == true);

    // An unreadable file keeps the declarations in memory and offers to restore them.
    const QByteArray saved = ReadFile(path);
    WriteFile(path, "{ not JSON");
    CHECK(document.Reload() == false);
    CHECK(document.HasFailed() == true);
    CHECK(document.IsFileInvalid() == true);
    CHECK((document.GetDraft() == project) == true);
    CHECK(document.Save() == false);
    CHECK(ReadFile(path) == QByteArray("{ not JSON"));
    const bool isReplaced = document.Save(true);
    INFO(document.GetMessage().toStdString());
    REQUIRE(isReplaced == true);
    CHECK(ReadFile(path) == saved);

    // Another program's edit replaces a clean draft, but never a dirty one.
    WorldDataProject other = project;
    other.Entries[0].Name = QStringLiteral("Outside");
    WriteFile(path, WriteWorldDataProject(other));
    document.CheckForExternalChanges();
    CHECK(document.GetDraft().Entries[0].Name == QStringLiteral("Outside"));
    WorldDataProject mine = other;
    mine.Entries[0].Name = QStringLiteral("Mine");
    REQUIRE(document.Edit(mine, "Rename World Data", error) == true);
    WriteFile(path, saved);
    document.CheckForExternalChanges();
    CHECK(document.HasExternalChange() == true);
    CHECK(document.GetDraft().Entries[0].Name == QStringLiteral("Mine"));
    CHECK(document.Save() == false);
    CHECK(document.HasFailed() == true);
    REQUIRE(document.Save(true) == true);
    CHECK(document.HasExternalChange() == false);
}

#if defined(Q_OS_WIN)
TEST_CASE("World Data saves while another Windows program reads the file", "[editor][world-data][windows]")
{
    using ludus::foundation::usize;
    namespace filesystem = ludus::foundation::filesystem;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    WorldDataDocument document;
    document.SetProject(QDir(directory.path()).canonicalPath());
    WorldDataProject project;
    project.Entries = {MakeSurfaceEntry()};
    QString error;
    REQUIRE(document.Edit(project, "Add World Data", error) == true);
    REQUIRE(document.Save() == true);

    // A virus scanner opens a file that was just written, and shares deletion as this reader does.
    const QByteArray root = document.GetProjectRoot().toUtf8();
    const QByteArray name = GetWorldDataFileName().toUtf8();
    filesystem::Directory reader;
    REQUIRE(reader.Open({root.constData(), static_cast<usize>(root.size())}).Succeeded() == true);
    filesystem::File previous;
    REQUIRE(reader.OpenRead({name.constData(), static_cast<usize>(name.size())}, previous).Succeeded() == true);

    project.Entries[0].Name = QStringLiteral("Renamed");
    REQUIRE(document.Edit(project, "Rename World Data", error) == true);
    const bool isSaved = document.Save();
    INFO(document.GetMessage().toStdString());
    REQUIRE(isSaved == true);
    CHECK(document.IsDirty() == false);
}
#endif

TEST_CASE("World Data mapping reports a broken field with a local repair", "[editor][world-data]")
{
    const WorldDataTestWorld world;
    const WorldDataEntry entry = MakeSurfaceEntry();
    const WorldDataLayout layout = MakeEdgeLayout(CAPACITY);
    const QList<WorldDataSourceField> sources = ListSurfaceSources(world, entry);
    REQUIRE(FindWorldDataSource(sources, QStringLiteral("pose.position")) >= 0);
    REQUIRE(FindWorldDataSource(sources, QStringLiteral("analyticSurface.roughness")) >= 0);
    CHECK(FindWorldDataIssues(layout, sources, entry.Mappings).isEmpty() == true);

    SECTION("An unmapped field")
    {
        QList<WorldDataMapping> mappings = entry.Mappings;
        mappings.removeFirst();
        const QList<WorldDataIssue> issues = FindWorldDataIssues(layout, sources, mappings);
        REQUIRE(issues.size() == 1);
        CHECK(issues[0].Kind == WorldDataIssueKind::Missing);
        CHECK(issues[0].Destination == QStringLiteral("OriginWorld"));
    }
    SECTION("A renamed shader field")
    {
        WorldDataLayout renamed = layout;
        renamed.Fields[0].Name = QStringLiteral("PointWorld");
        const QList<WorldDataIssue> issues = FindWorldDataIssues(renamed, sources, entry.Mappings);
        bool isReported = false;
        for (const WorldDataIssue& issue : issues)
        {
            isReported = isReported == true || (issue.Kind == WorldDataIssueKind::UnknownField &&
                                                issue.Destination == QStringLiteral("OriginWorld") &&
                                                issue.Repair.isEmpty() == false && issue.Change.isEmpty() == false);
        }
        CHECK(isReported == true);
    }
    SECTION("A retyped shader field")
    {
        WorldDataLayout retyped = layout;
        retyped.Fields[1].Type = ValueType::UInt32;
        const QList<WorldDataIssue> issues = FindWorldDataIssues(retyped, sources, entry.Mappings);
        REQUIRE(issues.isEmpty() == false);
        CHECK(issues[0].Kind == WorldDataIssueKind::TypeMismatch);
        CHECK(issues[0].Destination == QStringLiteral("DirectionWorld"));
    }
    SECTION("A changed unit")
    {
        QList<WorldDataSourceField> changed = sources;
        changed[FindWorldDataSource(changed, QStringLiteral("pose.position"))].Unit = QStringLiteral("cm");
        const QList<WorldDataIssue> issues = FindWorldDataIssues(layout, changed, entry.Mappings);
        REQUIRE(issues.size() == 1);
        CHECK(issues[0].Kind == WorldDataIssueKind::UnitChanged);
        QList<WorldDataMapping> repaired = entry.Mappings;
        SetWorldDataMapping(repaired, issues[0].Destination, issues[0].Replacement);
        CHECK(FindWorldDataIssues(layout, changed, repaired).isEmpty() == true);
    }
}

TEST_CASE("Auto Map proposes compatible sources and never maps by itself", "[editor][world-data]")
{
    const WorldDataTestWorld world;
    WorldDataEntry entry = MakeSurfaceEntry();
    entry.Mappings.clear();
    WorldDataLayout layout = MakeEdgeLayout(CAPACITY);
    layout.Fields.append({QStringLiteral("Roughness"), ValueType::Float32, 1, layout.Stride});
    const QList<WorldDataSuggestion> suggestions =
        SuggestWorldDataMappings(layout, ListSurfaceSources(world, entry), entry.Mappings);
    REQUIRE(suggestions.size() == layout.Fields.size());
    const WorldDataSuggestion& roughness = suggestions.last();
    CHECK(roughness.Source == QStringLiteral("analyticSurface.roughness"));
    CHECK(roughness.IsMatch == true);
    for (const WorldDataSuggestion& suggestion : suggestions)
    {
        CHECK(suggestion.Reason.isEmpty() == false);
        // Several World vectors fit DirectionWorld, so the author decides.
        CHECK((suggestion.Destination != QStringLiteral("DirectionWorld") || suggestion.Source.isEmpty() == true) ==
              true);
    }
}

TEST_CASE("The packed preview follows a rotating parent, membership and its last member", "[editor][world-data]")
{
    PreviewFixture fixture(QStringLiteral("Cube"));
    fixture.Entry.Selection.Component = QStringLiteral("renderable");
    REQUIRE(fixture.Refresh() == true);
    const WorldDataSnapshot& snapshot = fixture.Preview.GetSnapshot();
    CHECK(snapshot.MatchedCount == 2);
    CHECK(snapshot.ActiveCount == 2);
    CHECK(snapshot.Capacity == CAPACITY);
    CHECK(snapshot.Members == QStringList{fixture.World.Left, fixture.World.Right});
    CHECK(fixture.Preview.GetRow(0).Entity == fixture.World.Left);
    CHECK(fixture.Preview.GetRow(0).Values.first().contains(QStringLiteral("1")) == true);
    CHECK(fixture.Preview.GetRow(snapshot.ActiveCount).Entity.isEmpty() == true);
    const uint64 version = snapshot.Version;

    // Unchanged records keep their version; an unmapped edit is unchanged.
    fixture.World.SetProperty(fixture.World.Left, QStringLiteral("renderable"), QStringLiteral("r"), 0.25);
    REQUIRE(fixture.Refresh() == true);
    CHECK(snapshot.Version == version);

    QString error;
    REQUIRE(fixture.World.Document.SetTransformParent({fixture.World.Left}, fixture.World.Hinge, error) == true);
    REQUIRE(fixture.Refresh() == true);
    const QByteArray attached = snapshot.Bytes;
    constexpr double QUARTER_TURN = 90;
    fixture.World.RotateHinge(QUARTER_TURN);
    REQUIRE(fixture.Refresh() == true);
    CHECK(snapshot.Bytes != attached);
    CHECK(snapshot.Version > version);
    CHECK(snapshot.Reason.isEmpty() == false);
    // The child at X = 1 m now sits at Y = 1 m; the other entity did not move.
    const QStringList origin =
        fixture.Preview.GetRow(0).Values.first().remove(QLatin1Char(' ')).split(QLatin1Char(','));
    REQUIRE(origin.size() == 3);
    CHECK(qAbs(origin[0].toDouble()) < 1e-6);
    CHECK(qAbs(origin[1].toDouble() - 1) < 1e-6);
    CHECK(fixture.Preview.GetRow(1).Values.first().contains(QStringLiteral("2")) == true);

    const uint64 rotated = snapshot.Version;
    REQUIRE(fixture.World.Document.RemoveEntity(fixture.World.Right, error) == true);
    REQUIRE(fixture.Refresh() == true);
    CHECK(snapshot.ActiveCount == 1);
    REQUIRE(fixture.World.Document.RemoveEntity(fixture.World.Left, error) == true);
    REQUIRE(fixture.Refresh() == true);
    // An empty set is a complete version, not a failure.
    CHECK(snapshot.Problem.isEmpty() == true);
    CHECK(snapshot.HasRecords == true);
    CHECK(snapshot.ActiveCount == 0);
    CHECK(snapshot.Bytes.isEmpty() == true);
    CHECK(snapshot.Version > rotated);
}

TEST_CASE("An optical object follows its hinge", "[editor][world-data]")
{
    const bool isLight = GENERATE(false, true);
    CAPTURE(isLight);
    PreviewFixture fixture(isLight == true ? QStringLiteral("Point Light") : QStringLiteral("Analytic Half-Plane"));
    fixture.Entry.Selection.Component = isLight == true ? QStringLiteral("light") : QStringLiteral("analyticSurface");
    QString error;
    REQUIRE(fixture.World.Document.SetTransformParent({fixture.World.Left}, fixture.World.Hinge, error) == true);
    constexpr double QUARTER_TURN = 90;
    fixture.World.RotateHinge(QUARTER_TURN);
    const bool isRefreshed = fixture.Refresh();
    INFO(fixture.Preview.GetSnapshot().Problem.toStdString());
    REQUIRE(isRefreshed == true);
    REQUIRE(fixture.Preview.GetSnapshot().ActiveCount == 2);
    // The child at X = 1 m now sits at Y = 1 m.
    REQUIRE(fixture.Preview.GetRow(0).Entity == fixture.World.Left);
    const QStringList origin =
        fixture.Preview.GetRow(0).Values.first().remove(QLatin1Char(' ')).split(QLatin1Char(','));
    REQUIRE(origin.size() == 3);
    CHECK(qAbs(origin[1].toDouble() - 1) < 1e-6);
}

TEST_CASE("A flipped knife keeps its transform axes and follows the presented pose",
          "[editor][world-data][moving-knife]")
{
    PreviewFixture fixture;
    fixture.Entry.Selection.Kind = QStringLiteral("halfPlane");
    fixture.Entry.Mappings[1].Source = QStringLiteral("analyticSurface.coveredDirectionWorld");
    REQUIRE(fixture.Refresh() == true);
    REQUIRE(fixture.Preview.GetSnapshot().ActiveCount == 2);
    const auto getDirection = [&]() { return fixture.Preview.GetRow(0).Values[1]; };
    CHECK(getDirection().startsWith(QStringLiteral("(1,")) == true);

    fixture.World.SetProperty(fixture.World.Left,
                              fixture.Entry.Selection.Component,
                              QStringLiteral("flipCoveredSide"),
                              true);
    REQUIRE(fixture.Refresh() == true);
    CHECK(getDirection().startsWith(QStringLiteral("(-1,")) == true);
    ludus::foundation::math::Affine3 presented;
    presented.Columns[0] = {0, 1, 0};
    presented.Columns[1] = {-1, 0, 0};
    fixture.Poses.insert(fixture.World.Left, presented);
    REQUIRE(fixture.Refresh() == true);
    CHECK(getDirection().split(QLatin1Char(',')).at(1).toDouble() == -1);
    fixture.Entry.Mappings[1].Source = QStringLiteral("pose.axis-x");
    REQUIRE(fixture.Refresh() == true);
    CHECK(getDirection().split(QLatin1Char(',')).at(1).toDouble() == 1);
}

TEST_CASE("Entities without a mesh give their authored pose", "[editor][world-data]")
{
    PreviewFixture fixture(QStringLiteral("Cube"));
    constexpr double LIGHT_X = 5;
    static_cast<void>(fixture.World.Create(QStringLiteral("Point Light"), LIGHT_X));
    fixture.Entry.Selection.Component = QStringLiteral("light");
    const bool isRefreshed = fixture.Refresh();
    INFO(fixture.Preview.GetSnapshot().Problem.toStdString());
    REQUIRE(isRefreshed == true);
    REQUIRE(fixture.Preview.GetSnapshot().ActiveCount == 1);
    CHECK(fixture.Preview.GetRow(0).Values.first().startsWith(QStringLiteral("(5,")) == true);
}

TEST_CASE("A failed preview keeps the last complete version and names its repair", "[editor][world-data]")
{
    PreviewFixture fixture;
    REQUIRE(fixture.Refresh() == true);
    const WorldDataSnapshot& snapshot = fixture.Preview.GetSnapshot();
    const QByteArray records = snapshot.Bytes;
    const uint64 version = snapshot.Version;
    SECTION("More records than the capacity")
    {
        fixture.Layout.Capacity = 1;
        CHECK(fixture.Refresh() == false);
        CHECK(snapshot.Problem.isEmpty() == false);
    }
    SECTION("An incompatible field")
    {
        fixture.Layout.Fields[0].Type = ValueType::Int32;
        CHECK(fixture.Refresh() == false);
        CHECK(snapshot.Place == WorldDataProblemPlace::Mapping);
        CHECK(snapshot.Problem.contains(QStringLiteral("OriginWorld")) == true);
    }
    SECTION("A missing entity of an explicit list")
    {
        fixture.Entry.Selection.Source = ludus::content::identity_records::WorldQuerySource::Entities;
        fixture.Entry.Selection.Entities = {QStringLiteral("00000000-0000-4000-8000-000000000000")};
        CHECK(fixture.Refresh() == false);
        CHECK(snapshot.Place == WorldDataProblemPlace::Selection);
    }
    CHECK(snapshot.HasRecords == true);
    CHECK(snapshot.Bytes == records);
    CHECK(snapshot.Version == version);
}

TEST_CASE("A variable-length operation compacts elements and names the owner of each row", "[editor][world-data]")
{
    PreviewFixture fixture;
    fixture.Entry = MakeFenceEntry();
    static_cast<void>(fixture.Fences.Add(fixture.World.Left.toStdString(), 2));
    static_cast<void>(fixture.Fences.Add(fixture.World.Right.toStdString(), 1));
    const bool isRefreshed = fixture.Refresh();
    const WorldDataSnapshot& snapshot = fixture.Preview.GetSnapshot();
    INFO(snapshot.Problem.toStdString());
    REQUIRE(isRefreshed == true);
    CHECK(snapshot.MatchedCount == 2);
    CHECK(snapshot.ExtractedCount == 6);
    CHECK(snapshot.ActiveCount == 6);

    fixture.Entry.Extraction.Predicates = {{QStringLiteral("Edge.Side"), 0, WorldElementComparison::Equal, 1}};
    REQUIRE(fixture.Refresh() == true);
    CHECK(snapshot.MatchedCount == 2);
    CHECK(snapshot.ExtractedCount == 6);
    CHECK(snapshot.ActiveCount == 3);
    CHECK(snapshot.Capacity == CAPACITY);
    const WorldDataRow last = fixture.Preview.GetRow(2);
    CHECK(last.Entity == fixture.World.Right);
    CHECK(last.Element.isEmpty() == false);
    CHECK(last.Values.last() == QStringLiteral("1"));
    CHECK(fixture.Preview.GetRow(1).Entity == fixture.World.Left);

    // The target space changes the packed points of a moved source.
    const QByteArray worldRecords = snapshot.Bytes;
    fixture.Entry.Extraction.Space = WorldElementSpace::Local;
    fixture.Entry.Mappings[0].Space = QStringLiteral("Local");
    fixture.Entry.Mappings[1].Space = QStringLiteral("Local");
    fixture.Layout.Fields[0].Name = QStringLiteral("OriginLocal");
    fixture.Layout.Fields[1].Name = QStringLiteral("DirectionLocal");
    fixture.Entry.Mappings[0].Destination = QStringLiteral("OriginLocal");
    fixture.Entry.Mappings[1].Destination = QStringLiteral("DirectionLocal");
    const bool isLocal = fixture.Refresh();
    INFO(snapshot.Problem.toStdString());
    REQUIRE(isLocal == true);
    CHECK(snapshot.Bytes != worldRecords);

    // A source that the provider cannot expand is named, and the last version stays.
    const uint64 version = snapshot.Version;
    fixture.Fences.Get(fixture.World.Left.toStdString()).IsMesh = true;
    fixture.World.SetProperty(fixture.World.Left, QStringLiteral("transform"), QStringLiteral("y"), 1);
    CHECK(fixture.Refresh() == false);
    CHECK(snapshot.Place == WorldDataProblemPlace::Extraction);
    CHECK(snapshot.ProblemEntity == fixture.World.Left);
    CHECK(snapshot.Version == version);
}

TEST_CASE("Opening another World replaces the records of the open graph", "[editor][world-data]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    WorldDataTestWorld room;
    WorldDataTestWorld yard;
    constexpr double YARD_X = 7;
    yard.SetProperty(yard.Left, QStringLiteral("transform"), QStringLiteral("x"), YARD_X);
    WorldDataTestHost host(room);
    WorldDataDocument document;
    document.SetProject(QDir(directory.path()).canonicalPath());
    const WorldDataEntry entry = MakeSurfaceEntry();
    QString error;
    REQUIRE(document.Edit({ .Entries = {entry} }, "Add World Data", error) == true);
    WorldDataLiveSet live(document, host);
    live.Flush();
    const WorldDataSnapshot* snapshotOrNull = live.FindSnapshotOrNull(entry.Id);
    REQUIRE(snapshotOrNull != nullptr);
    REQUIRE(snapshotOrNull->HasRecords == true);
    const QByteArray roomRecords = snapshotOrNull->Bytes;
    const uint64 roomVersion = snapshotOrNull->Version;

    SECTION("Both Worlds pack their first version")
    {
        QSignalSpy changed(&live, &WorldDataLiveSet::Changed);
        host.OpenWorld(yard, QStringLiteral("yard"));
        live.Flush();
        snapshotOrNull = live.FindSnapshotOrNull(entry.Id);
        REQUIRE(snapshotOrNull != nullptr);
        CHECK(snapshotOrNull->Bytes != roomRecords);
        CHECK(snapshotOrNull->Version > roomVersion);
        CHECK(changed.count() == 1);
    }
    SECTION("Both Worlds have the same problem")
    {
        host.Inputs[0].Capacity = 1;
        host.NotifyWorld();
        live.Flush();
        snapshotOrNull = live.FindSnapshotOrNull(entry.Id);
        REQUIRE(snapshotOrNull != nullptr);
        REQUIRE(snapshotOrNull->HasRecords == true);
        const QString problem = snapshotOrNull->Problem;
        REQUIRE(problem.isEmpty() == false);
        QSignalSpy changed(&live, &WorldDataLiveSet::Changed);
        host.OpenWorld(yard, QStringLiteral("yard"));
        live.Flush();
        snapshotOrNull = live.FindSnapshotOrNull(entry.Id);
        REQUIRE(snapshotOrNull != nullptr);
        CHECK(snapshotOrNull->Problem == problem);
        CHECK(snapshotOrNull->HasRecords == false);
        CHECK(changed.count() == 1);
    }
}
