// Import preview and report summaries, and the World import preview/report panels.

#include "internal/import_report.h"
#include "internal/level_workspace.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/workspace_style.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>

#include <QAction>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/resources/scene.h>

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <optional>

using namespace ludus::editor;

namespace
{
/// Write a small general pbrt-v4 scene outside the reference profile.
void WriteGeneralScene(const QString& directory, const QString& name)
{
    REQUIRE(QDir().mkpath(directory) == true);
    QFile scene(QDir(directory).filePath(name));
    REQUIRE(scene.open(QIODevice::WriteOnly) == true);
    scene.write("LookAt 0 1 4  0 0 0  0 1 0\nCamera \"perspective\" \"float fov\" [ 45 ]\nWorldBegin\n"
                "LightSource \"infinite\" \"rgb L\" [ .2 .2 .2 ]\n"
                "Material \"diffuse\" \"rgb reflectance\" [ .6 .5 .4 ]\n"
                "Shape \"trianglemesh\" \"point3 P\" [ -1 0 -1  1 0 -1  1 0 1  -1 0 1 ]\n"
                "  \"integer indices\" [ 0 1 2  0 2 3 ]\n"
                "AttributeBegin\nAreaLightSource \"diffuse\" \"rgb L\" [ 4 4 4 ]\n"
                "Shape \"sphere\" \"float radius\" [ .25 ]\nAttributeEnd\n");
    QFile license(QDir(directory).filePath(QStringLiteral("LICENSE.txt")));
    REQUIRE(license.open(QIODevice::WriteOnly) == true);
    license.write("CC0 synthetic fixture\n");
}

/// Process events until isDone holds or ten seconds pass.
[[nodiscard]] bool WaitUntil(const std::function<bool()>& isDone)
{
    QElapsedTimer timer;
    timer.start();
    while (isDone() == false && timer.elapsed() < 10000)
    {
        QTest::qWait(10);
    }
    return isDone();
}

[[nodiscard]] ToolingPaths MakeSceneTools()
{
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    return tools;
}

[[nodiscard]] QJsonObject MakeBestEffortReport(bool isDryRun)
{
    return QJsonDocument::fromJson(QByteArray(R"({"importer":"pbrt-best-effort-v1","entry":"room.pbrt","dry_run":)") +
                                   (isDryRun == true ? "true" : "false") +
                                   R"(,"source":{"files":2,"placements":40,"vertices":1200,"materials":12,"textures":3,
               "lights":{"area":2,"infinite":1,"point":3,"spot":0,"distant":1,"other":0}},
               "cooked":{"meshes":6,"materials":6,"textures":6,"objects":6,"vertices":1200,
               "bundle_bytes":2097152,"dropped_placements":0},
               "diagnostics":[{"code":"DIRECTIVE_IGNORED","severity":"info","count":1,"message":"Integrator"},
               {"code":"MATERIALS_MERGED","severity":"warning","count":6,"message":"merged into slot 0"}]})")
        .object();
}
} // namespace

TEST_CASE("import sources split into a directory and a pbrt entry", "[editor][import]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const ImportSource reference = SplitImportSource(directory.path());
    CHECK(reference.Entry.isEmpty() == true);
    CHECK(reference.Directory == QDir(directory.path()).absolutePath());
    const ImportSource general = SplitImportSource(QDir(directory.path()).filePath(QStringLiteral("room.pbrt")));
    CHECK(general.Entry == QStringLiteral("room.pbrt"));
    CHECK(general.Directory == QDir(directory.path()).absolutePath());
    const ImportSource gltf = SplitImportSource(QDir(directory.path()).filePath(QStringLiteral("scene.glb")));
    CHECK(gltf.Entry == QStringLiteral("scene.glb"));
}

TEST_CASE("import previews list source and cooked counts, budget and fallbacks", "[editor][import]")
{
    const QJsonObject response{{QStringLiteral("profile"), QStringLiteral("pbrt-best-effort-v1")},
                               {QStringLiteral("report"), MakeBestEffortReport(true)},
                               {QStringLiteral("reference_rejection"), QStringLiteral("unsupported PixelFilter")}};
    const QString text = DescribeImportPreview(response);
    CHECK(text.contains(QStringLiteral("Importer: pbrt-best-effort-v1 (room.pbrt)")) == true);
    CHECK(text.contains(QStringLiteral("40 placements, 1200 vertices, 12 materials, 3 textures")) == true);
    CHECK(text.contains(QStringLiteral("2 area (emissive), 1 environment, 4 punctual/other")) == true);
    CHECK(text.contains(QStringLiteral("Cooked: 6/6 meshes, 6/8 materials, 6/8 textures, 6 objects")) == true);
    CHECK(text.contains(QStringLiteral("source bundle and combined World sizes checked on import")) == true);
    CHECK(text.contains(QStringLiteral("MATERIALS_MERGED ×6: merged into slot 0")) == true);
    CHECK(text.contains(QStringLiteral("DIRECTIVE_IGNORED")) == false); // Informational only.
    CHECK(text.contains(QStringLiteral("unsupported PixelFilter")) == true);
    CHECK(text.contains(QStringLiteral("Cooked material texture payload")) == false);

    const QString stored = DescribeImportReport(MakeBestEffortReport(false));
    CHECK(stored.contains(QStringLiteral("2.0 MiB of 64.0 MiB")) == true);
    CHECK(stored.contains(QStringLiteral("Cooked material texture payload")) == false);

    // glTF and OBJ imports share the best-effort report schema and name their profile.
    QJsonObject gltf = MakeBestEffortReport(false);
    gltf.insert(QStringLiteral("importer"), QStringLiteral("gltf-best-effort-v1"));
    gltf.insert(QStringLiteral("entry"), QStringLiteral("scene.glb"));
    const QString gltfText = DescribeImportReport(gltf);
    CHECK(gltfText.contains(QStringLiteral("Importer: gltf-best-effort-v1 (scene.glb)")) == true);
    CHECK(gltfText.contains(QStringLiteral("2.0 MiB of 64.0 MiB")) == true);
    // So do imports of the Ludus scene source format.
    QJsonObject ludusScene = MakeBestEffortReport(false);
    ludusScene.insert(QStringLiteral("importer"), QStringLiteral("ludus-scene-v1"));
    ludusScene.insert(QStringLiteral("entry"), QStringLiteral("louvre-at-wall.luscene.json"));
    const QString ludusSceneText = DescribeImportReport(ludusScene);
    CHECK(ludusSceneText.contains(QStringLiteral("Importer: ludus-scene-v1 (louvre-at-wall.luscene.json)")) == true);
    CHECK(ludusSceneText.contains(QStringLiteral("2.0 MiB of 64.0 MiB")) == true);

    // Voxel imports add their grid, whose cell size the report states because .vox files carry none.
    QJsonObject voxels = MakeBestEffortReport(false);
    voxels.insert(QStringLiteral("importer"), QStringLiteral("voxel-chunk-mesh-v1"));
    voxels.insert(QStringLiteral("entry"), QStringLiteral("castle.vox"));
    voxels.insert(QStringLiteral("voxels"),
                  QJsonObject{{QStringLiteral("size"), QJsonArray{40, 32, 20}},
                              {QStringLiteral("cell_size_micrometres"), 100000},
                              {QStringLiteral("chunks"), 12},
                              {QStringLiteral("chunks_with_faces"), 9},
                              {QStringLiteral("faces"), 4321}});
    const QString voxelText = DescribeImportReport(voxels);
    CHECK(voxelText.contains(QStringLiteral("Importer: voxel-chunk-mesh-v1 (castle.vox)")) == true);
    CHECK(voxelText.contains(
              QStringLiteral("Voxels: 40 × 32 × 20 cells of 0.1 m, 4321 exposed faces in 9 of 12 chunks")) == true);
    CHECK(gltfText.contains(QStringLiteral("Voxels:")) == false);

    // Version 5 reports show the import profile's limits.
    QJsonObject imported = MakeBestEffortReport(false);
    QJsonObject cooked = imported.value(QStringLiteral("cooked")).toObject();
    cooked.insert(QStringLiteral("scene_format_version"), 5);
    imported.insert(QStringLiteral("cooked"), cooked);
    const QString importedText = DescribeImportReport(imported);
    CHECK(importedText.contains(QStringLiteral("Cooked: 6/256 meshes, 6/256 materials, 6/256 textures")) == true);
    CHECK(importedText.contains(QStringLiteral("1200 vertices (bundle byte budget)")) == true);
    CHECK(importedText.contains(QStringLiteral("2.0 MiB of 384.0 MiB")) == true);

    const QJsonObject manifest{{QStringLiteral("source"), QStringLiteral("Modern Hall / staircase2")},
                               {QStringLiteral("meshes"), 6},
                               {QStringLiteral("materials"), 8},
                               {QStringLiteral("items"), 17},
                               {QStringLiteral("approximations"), QJsonArray{QStringLiteral("fog skipped")}}};
    const QString reference = DescribeImportReport(manifest);
    CHECK(reference.contains(QStringLiteral("Importer: pbrt-reference-v1 (Modern Hall / staircase2)")) == true);
    CHECK(reference.contains(QStringLiteral("  fog skipped")) == true);

    CHECK(DescribeImportReports({}).isEmpty() == true);
    const QJsonObject reports{
        {QStringLiteral("import_reports"), QJsonObject{{QStringLiteral("scene/1"), MakeBestEffortReport(false)}}}};
    CHECK(DescribeImportReports(reports).startsWith(QStringLiteral("Import scene/1\nImporter:")) == true);
}

TEST_CASE("Level preview of a general pbrt scene writes nothing, then imports with a stored report", "[editor][import]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    const QString source = QDir(directory.path()).filePath(QStringLiteral("external"));
    REQUIRE(QDir().mkpath(root) == true);
    WriteGeneralScene(source, QStringLiteral("room.pbrt"));
    const QString scene = QDir(source).filePath(QStringLiteral("room.pbrt"));
    LevelWorkspace workspace(MakeSceneTools());
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("scenes/main.lulevel"))) == true);

    REQUIRE(workspace.PreviewImport(scene) == true);
    CHECK(workspace.CanCancel() == true);
    REQUIRE(WaitUntil([&workspace]() { return workspace.Busy() == false; }) == true);
    const QJsonObject preview = workspace.ImportPreview();
    INFO(workspace.StatusText().toStdString());
    REQUIRE(preview.value(QStringLiteral("profile")).toString() == QStringLiteral("pbrt-best-effort-v1"));
    const QJsonObject previewReport = preview.value(QStringLiteral("report")).toObject();
    CHECK(previewReport.value(QStringLiteral("dry_run")).toBool() == true);
    CHECK(previewReport.value(QStringLiteral("cooked"))
              .toObject()
              .contains(QStringLiteral("material_texture_payload_bytes")) == false);
    CHECK(QFileInfo::exists(QDir(root).filePath(QStringLiteral("assets"))) == false);

    REQUIRE(workspace.Import(scene) == true);
    REQUIRE(WaitUntil([&workspace]() { return workspace.Busy() == false; }) == true);
    INFO(workspace.StatusText().toStdString());
    CHECK(workspace.Document().value(QStringLiteral("objects")).toArray().isEmpty() == false);
    REQUIRE(workspace.ImportReports().isEmpty() == false);
    const QString report =
        DescribeImportReports(QJsonObject{{QStringLiteral("import_reports"), workspace.ImportReports()}});
    CHECK(report.contains(QStringLiteral("ENVIRONMENT_FALLBACK")) == true);
    // The diffuse surface and emitter have distinct 4 x 4 RGBA8 swatches.
    CHECK(report.contains(QStringLiteral("Cooked material texture payload: 128 bytes")) == true);
}

TEST_CASE("A failed Level preview leaves no preview", "[editor][import]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    WriteGeneralScene(directory.path(), QStringLiteral("room.pbrt"));
    LevelWorkspace workspace(MakeSceneTools());
    workspace.SetProject(directory.path(), 1);
    REQUIRE(workspace.Create(QDir(directory.path()).filePath(QStringLiteral("main.lulevel"))) == true);
    REQUIRE(workspace.PreviewImport(QDir(directory.path()).filePath(QStringLiteral("missing.pbrt"))) == true);
    REQUIRE(WaitUntil([&workspace]() { return workspace.Busy() == false; }) == true);
    CHECK(workspace.ImportPreview().isEmpty() == true);
}

TEST_CASE("World import preview selects an environment and can restore source lighting",
          "[editor][import][environment]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString source = QDir(root).filePath(QStringLiteral("external"));
    WriteGeneralScene(source, QStringLiteral("room.pbrt"));
    const QString entry = QDir(source).filePath(QStringLiteral("room.pbrt"));
    QFile scene(entry);
    REQUIRE(scene.open(QIODevice::ReadOnly) == true);
    QByteArray bytes = scene.readAll();
    scene.close();
    bytes.replace("LightSource \"infinite\" \"rgb L\" [ .2 .2 .2 ]\n", "");
    REQUIRE(scene.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(scene.write(bytes) == bytes.size());
    scene.close();
    const QString environment = QDir(source).filePath(QStringLiteral("sky.pfm"));
    QFile map(environment);
    REQUIRE(map.open(QIODevice::WriteOnly) == true);
    constexpr ludus::foundation::usize SAMPLE_COUNT = 3;
    const ludus::foundation::StaticArray<ludus::foundation::float32, SAMPLE_COUNT> samples{{2, 3, 4}};
    map.write("PF\n1 1\n-1\n");
    map.write(reinterpret_cast<const char*>(samples.GetData()), samples.GetSize() * sizeof(samples[0]));
    map.close();
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("main.world.json"))) == true);
    QPlainTextEdit* preview = workspace.findChild<QPlainTextEdit*>(QStringLiteral("worldImportPreview"));
    QPushButton* sourceLighting = workspace.findChild<QPushButton*>(QStringLiteral("worldImportSourceLighting"));
    QPushButton* environmentButton = workspace.findChild<QPushButton*>(QStringLiteral("worldImportEnvironment"));
    REQUIRE(preview != nullptr);
    REQUIRE(sourceLighting != nullptr);
    REQUIRE(environmentButton != nullptr);
    REQUIRE(workspace.PreviewImportScene(entry, environment) == true);
    REQUIRE(WaitUntil([preview]() { return preview->isHidden() == false; }) == true);
    CHECK(preview->toPlainText().contains(QStringLiteral("sky.pfm")) == true);
    CHECK(environmentButton->isHidden() == false);
    sourceLighting->click();
    REQUIRE(WaitUntil([preview]() { return preview->isHidden() == false; }) == true);
    CHECK(preview->toPlainText().contains(QStringLiteral("sky.pfm")) == false);
    REQUIRE(workspace.PreviewImportScene(entry, environment) == true);
    REQUIRE(WaitUntil([preview]() { return preview->isHidden() == false; }) == true);
    REQUIRE(workspace.ConfirmImportPreview() == true);
    QPushButton* cancel = workspace.findChild<QPushButton*>(QStringLiteral("worldCancelScene"));
    REQUIRE(cancel != nullptr);
    REQUIRE(WaitUntil([cancel]() { return cancel->isHidden() == true; }) == true);
    QPlainTextEdit* report = workspace.findChild<QPlainTextEdit*>(QStringLiteral("worldImportReport"));
    REQUIRE(report != nullptr);
    CHECK(report->toPlainText().contains(QStringLiteral("sky.pfm")) == true);
    CHECK(QFileInfo::exists(QDir(root).filePath(QStringLiteral("assets/catalog.json"))) == true);
}

namespace
{
/// Write a one-texel PFM lighting image.
void WriteEnvironment(const QString& path, const ludus::foundation::StaticArray<ludus::foundation::float32, 3>& rgb)
{
    QFile map(path);
    REQUIRE(map.open(QIODevice::WriteOnly) == true);
    map.write("PF\n1 1\n-1\n");
    map.write(reinterpret_cast<const char*>(rgb.GetData()),
              static_cast<qint64>(rgb.GetSize()) * static_cast<qint64>(sizeof(rgb[0])));
}

/// Read a whole file, or an empty array when it cannot be opened.
[[nodiscard]] QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) == true ? file.readAll() : QByteArray();
}

/// SceneCook's canonical JSON (sorted keys, compact separators, trailing newline). QJsonObject keeps its keys sorted,
/// and the catalog holds only ASCII strings and integers, so compact Qt output matches it byte for byte.
[[nodiscard]] QByteArray WriteCanonical(const QJsonObject& object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

/// Turn the project into one made before import options were recorded: drop `settings.import_options` from every
/// build record and recompute the exact artifact keys that depend on it, so the catalog still validates.
void StripRecordedImportOptions(const QString& root)
{
    const QString path = QDir(root).filePath(QStringLiteral("assets/catalog.json"));
    QJsonObject catalog = QJsonDocument::fromJson(ReadBytes(path)).object();
    QJsonObject resources = catalog.value(QStringLiteral("resources")).toObject();
    for (const QString& identity : resources.keys())
    {
        QJsonObject record = resources.value(identity).toObject();
        QJsonObject build = record.value(QStringLiteral("build")).toObject();
        QJsonObject settings = build.value(QStringLiteral("settings")).toObject();
        settings.remove(QStringLiteral("import_options"));
        build.insert(QStringLiteral("settings"), settings);
        record.insert(QStringLiteral("build"), build);
        resources.insert(identity, record);
    }
    // Each pass settles one more dependency level; SceneCook admits a closure at most eight deep.
    constexpr int KEY_PASSES = 10;
    for (int pass = 0; pass < KEY_PASSES; ++pass)
    {
        for (const QString& identity : resources.keys())
        {
            QJsonObject record = resources.value(identity).toObject();
            QJsonObject dependencyKeys;
            for (const QJsonValue child : record.value(QStringLiteral("dependencies")).toArray())
            {
                dependencyKeys.insert(child.toString(),
                                      resources.value(child.toString()).toObject().value(QStringLiteral("key")));
            }
            record.insert(QStringLiteral("dependency_keys"), dependencyKeys);
            const QJsonObject key{
                {QStringLiteral("schema"), 1},
                {QStringLiteral("kind"), record.value(QStringLiteral("kind"))},
                {QStringLiteral("content"), record.value(QStringLiteral("sha256"))},
                {QStringLiteral("dependencies"), record.value(QStringLiteral("dependencies"))},
                {QStringLiteral("dependency_keys"), dependencyKeys},
                {QStringLiteral("build"), record.value(QStringLiteral("build"))},
            };
            record.insert(
                QStringLiteral("key"),
                QString::fromLatin1(QCryptographicHash::hash(WriteCanonical(key), QCryptographicHash::Sha256).toHex()));
            resources.insert(identity, record);
        }
    }
    catalog.insert(QStringLiteral("resources"), resources);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    const QByteArray bytes = WriteCanonical(catalog);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Trigger the World menu's Reimport scene entry for the only import, as the author would.
[[nodiscard]] bool TriggerOnlyReimport(WorldWorkspace& inoutWorkspace)
{
    QMenu* menuOrNull = inoutWorkspace.findChild<QMenu*>(QStringLiteral("worldReimportSceneMenu"));
    if (menuOrNull == nullptr)
    {
        return false;
    }
    Q_EMIT menuOrNull->aboutToShow();
    const QList<QAction*> actions = menuOrNull->actions();
    if (actions.size() != 1)
    {
        return false;
    }
    actions.front()->trigger();
    return true;
}
} // namespace

TEST_CASE("A verified save survives a lost reply and rejects a later external edit", "[editor][scene-publication]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("scene.lulevel"));
    LevelWorkspace workspace(MakeSceneTools());
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(path) == true);
    const QJsonObject draft = workspace.Document();
    workspace.DropNextPublicationResponseForTest();
    REQUIRE(workspace.Save() == true);
    REQUIRE(WaitUntil([&workspace]() { return workspace.Busy() == false; }) == true);
    CHECK(workspace.GetPublicationNotice().contains(QStringLiteral("Verified")) == true);
    CHECK(workspace.Dirty() == false);
    CHECK(workspace.Document() == draft);
    const QByteArray saved = ReadBytes(path);
    REQUIRE(QJsonDocument::fromJson(saved).object() == draft);
    // The accepted digest must now match this file, even though no JSON reply reached Completed.
    REQUIRE(workspace.Save() == true);
    REQUIRE(WaitUntil([&workspace]() { return workspace.Busy() == false; }) == true);
    CHECK(workspace.StatusText().contains(QStringLiteral("Scene saved")) == true);
    CHECK(ReadBytes(path) == saved);

    QFile external(path);
    REQUIRE(external.open(QIODevice::WriteOnly | QIODevice::Append) == true);
    REQUIRE(external.write(" ") == 1);
    external.close();
    REQUIRE(workspace.Save() == true);
    REQUIRE(WaitUntil([&workspace]() { return workspace.Busy() == false; }) == true);
    CHECK(workspace.StatusText().contains(QStringLiteral("changed on disk")) == true);
    CHECK(ReadBytes(path) == saved + ' ');
    CHECK(workspace.Document() == draft);
    LevelWorkspace reopened(MakeSceneTools());
    reopened.SetProject(root, 2);
    REQUIRE(reopened.Open(path) == true);
    REQUIRE(WaitUntil([&reopened]() { return reopened.Busy() == false; }) == true);
    CHECK(reopened.Document() == draft);
    CHECK(ReadBytes(path) == saved + ' ');
}

TEST_CASE("A lost catalog reply creates one undoable World edit and never republishes on reopen",
          "[editor][scene-publication]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString source = QDir(root).filePath(QStringLiteral("external"));
    WriteGeneralScene(source, QStringLiteral("room.pbrt"));
    const QString entry = QDir(source).filePath(QStringLiteral("room.pbrt"));
    const QString path = QDir(root).filePath(QStringLiteral("main.world.json"));
    const QString catalog = QDir(root).filePath(QStringLiteral("assets/catalog.json"));
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(path) == true);
    LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    REQUIRE(levelOrNull != nullptr);
    const QJsonObject before = workspace.Document().Draft();
    const ludus::foundation::usize cursor = workspace.Document().GetHistory().GetCursor();
    REQUIRE(workspace.ImportScene(entry) == true);
    levelOrNull->CancelOperation();
    REQUIRE(WaitUntil([&workspace]() { return workspace.CanSave() == true; }) == true);
    CHECK(workspace.Document().Draft() == before);
    CHECK(workspace.Document().GetHistory().GetCursor() == cursor);
    CHECK(QFileInfo::exists(catalog) == false);

    levelOrNull->DropNextPublicationResponseForTest();
    REQUIRE(workspace.ImportScene(entry) == true);
    REQUIRE(WaitUntil([&workspace]() { return workspace.CanUndo() == true; }) == true);
    CHECK(levelOrNull->GetPublicationNotice().contains(QStringLiteral("Verified")) == true);
    const QJsonObject imported = workspace.Document().Draft();
    REQUIRE(imported != before);
    CHECK(workspace.Document().GetHistory().GetCursor() == cursor + 1);
    const QByteArray published = ReadBytes(catalog);
    REQUIRE(published.isEmpty() == false);
    workspace.Undo();
    REQUIRE(WaitUntil([&workspace]() { return workspace.CanRedo() == true; }) == true);
    CHECK(workspace.Document().Draft() == before);
    workspace.Redo();
    REQUIRE(WaitUntil([&workspace]() { return workspace.CanSave() == true; }) == true);
    CHECK(workspace.Document().Draft() == imported);
    REQUIRE(workspace.Save() == true);
    REQUIRE(WaitUntil([&workspace]() { return workspace.Dirty() == false && workspace.CanSave() == true; }) == true);
    CHECK(ReadBytes(catalog) == published);
    WorldWorkspace reopened(MakeSceneTools(), nullptr);
    reopened.SetProject(root, 2);
    REQUIRE(reopened.Open(path) == true);
    REQUIRE(WaitUntil([&reopened]() { return reopened.CanSave() == true; }) == true);
    CHECK(reopened.Document().Draft() == imported);
    CHECK(ReadBytes(catalog) == published);
}

TEST_CASE("World Reimport starts from stored import options, repairs a missing file and keeps the accepted import",
          "[editor][import][environment][reimport]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString source = QDir(root).filePath(QStringLiteral("external"));
    WriteGeneralScene(source, QStringLiteral("room.pbrt"));
    const QString entry = QDir(source).filePath(QStringLiteral("room.pbrt"));
    QByteArray bytes = ReadBytes(entry);
    // The environment option needs a scene without an authored one.
    bytes.replace("LightSource \"infinite\" \"rgb L\" [ .2 .2 .2 ]\n", "");
    QFile scene(entry);
    REQUIRE(scene.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(scene.write(bytes) == bytes.size());
    scene.close();
    const QString sky = QDir(source).filePath(QStringLiteral("sky.pfm"));
    WriteEnvironment(sky, {{2, 3, 4}});
    const QString catalog = QDir(root).filePath(QStringLiteral("assets/catalog.json"));
    const QString worldPath = QDir(root).filePath(QStringLiteral("main.world.json"));

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(worldPath) == true);
    // Reimport is a World menu and preview panel workflow: nothing below needs the inspector.
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("worldProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    QPlainTextEdit* preview = workspace.findChild<QPlainTextEdit*>(QStringLiteral("worldImportPreview"));
    QPlainTextEdit* report = workspace.findChild<QPlainTextEdit*>(QStringLiteral("worldImportReport"));
    QPushButton* confirm = workspace.findChild<QPushButton*>(QStringLiteral("worldImportConfirm"));
    QPushButton* discard = workspace.findChild<QPushButton*>(QStringLiteral("worldImportDiscard"));
    QPushButton* sourceLighting = workspace.findChild<QPushButton*>(QStringLiteral("worldImportSourceLighting"));
    QPushButton* chooseEnvironment = workspace.findChild<QPushButton*>(QStringLiteral("worldImportEnvironment"));
    QPushButton* cancel = workspace.findChild<QPushButton*>(QStringLiteral("worldCancelScene"));
    REQUIRE(preview != nullptr);
    REQUIRE(report != nullptr);
    REQUIRE(confirm != nullptr);
    REQUIRE(discard != nullptr);
    REQUIRE(sourceLighting != nullptr);
    REQUIRE(chooseEnvironment != nullptr);
    REQUIRE(cancel != nullptr);
    const auto waitForImport = [&workspace, cancel]() {
        return WaitUntil([&workspace, cancel]() { return cancel->isHidden() == true && workspace.CanSave() == true; });
    };

    REQUIRE(workspace.PreviewImportScene(entry, sky) == true);
    REQUIRE(WaitUntil([preview]() { return preview->isHidden() == false; }) == true);
    CHECK(preview->toPlainText().contains(QStringLiteral("Import options: lighting environment sky.pfm")) == true);
    REQUIRE(workspace.ConfirmImportPreview() == true);
    REQUIRE(waitForImport() == true);
    // Inspection: the World's import report names the stored options of the import.
    CHECK(report->toPlainText().contains(QStringLiteral("Import options: lighting environment sky.pfm")) == true);
    const QByteArray accepted = ReadBytes(catalog);
    REQUIRE(accepted.isEmpty() == false);

    // Reimport prefills the stored environment; the preview names it before anything is written.
    REQUIRE(TriggerOnlyReimport(workspace) == true);
    REQUIRE(WaitUntil([preview]() { return preview->isHidden() == false; }) == true);
    CHECK(preview->toPlainText().contains(QStringLiteral("Reimport of room.pbrt, starting from the import options "
                                                         "stored with it")) == true);
    CHECK(preview->toPlainText().contains(QStringLiteral("Import options: lighting environment sky.pfm")) == true);
    // A changed option previews, and Discard keeps the accepted import and its stored options.
    sourceLighting->click();
    REQUIRE(WaitUntil([preview]() {
                return preview->isHidden() == false &&
                       preview->toPlainText().contains(QStringLiteral("Import options: source lighting")) == true;
            }) == true);
    discard->click();
    CHECK(preview->isHidden() == true);
    CHECK(ReadBytes(catalog) == accepted);
    CHECK(report->toPlainText().contains(QStringLiteral("Import options: lighting environment sky.pfm")) == true);

    // A stored image that no longer exists blocks the preview, names the file and offers both repairs.
    REQUIRE(QFile::rename(sky, QDir(source).filePath(QStringLiteral("sky-moved.pfm"))) == true);
    REQUIRE(TriggerOnlyReimport(workspace) == true);
    CHECK(preview->isHidden() == false);
    CHECK(preview->toPlainText().contains(QStringLiteral("The stored lighting environment sky.pfm no longer exists")) ==
          true);
    CHECK(confirm->isHidden() == true);
    CHECK(chooseEnvironment->isHidden() == false);
    CHECK(sourceLighting->isHidden() == false);
    CHECK(workspace.ConfirmImportPreview() == false);
    discard->click();
    CHECK(ReadBytes(catalog) == accepted);
    // Use source lighting repairs it: the preview runs without the image and the commit stores the new choice.
    REQUIRE(TriggerOnlyReimport(workspace) == true);
    sourceLighting->click();
    REQUIRE(WaitUntil([preview, confirm]() { return preview->isHidden() == false && confirm->isHidden() == false; }) ==
            true);
    CHECK(preview->toPlainText().contains(QStringLiteral("Import options: source lighting")) == true);
    REQUIRE(workspace.ConfirmImportPreview() == true);
    REQUIRE(waitForImport() == true);
    CHECK(ReadBytes(catalog) != accepted);
    CHECK(report->toPlainText().contains(QStringLiteral("Import options: source lighting")) == true);
    REQUIRE(workspace.Save() == true);
    REQUIRE(WaitUntil([&workspace]() { return workspace.Dirty() == false && workspace.CanSave() == true; }) == true);

    // A project made before stored options reopens unchanged and reimports with the defaults and a notice.
    StripRecordedImportOptions(root);
    WorldWorkspace reopened(MakeSceneTools(), nullptr);
    reopened.SetProject(root, 2);
    REQUIRE(reopened.Open(worldPath) == true);
    QPlainTextEdit* legacyReport = reopened.findChild<QPlainTextEdit*>(QStringLiteral("worldImportReport"));
    QPlainTextEdit* legacyPreview = reopened.findChild<QPlainTextEdit*>(QStringLiteral("worldImportPreview"));
    REQUIRE(legacyReport != nullptr);
    REQUIRE(legacyPreview != nullptr);
    REQUIRE(WaitUntil([legacyReport]() {
                return legacyReport->toPlainText().contains(QStringLiteral("Import options: not recorded")) == true;
            }) == true);
    REQUIRE(TriggerOnlyReimport(reopened) == true);
    REQUIRE(WaitUntil([legacyPreview]() { return legacyPreview->isHidden() == false; }) == true);
    CHECK(legacyPreview->toPlainText().contains(
              QStringLiteral("It was imported before Ludus stored import options, so this preview uses the default "
                             "options")) == true);
    CHECK(legacyPreview->toPlainText().contains(QStringLiteral("Import options: source lighting")) == true);
}

namespace
{
/// Write a constant sky as a PFM with a one-texel sun of the given radiance, above the horizon.
void WriteSunSky(const QString& path, ludus::foundation::float32 sunRadiance)
{
    constexpr qsizetype SKY_WIDTH = 256;
    constexpr qsizetype SKY_HEIGHT = 128;
    constexpr qsizetype SKY_CHANNELS = 3;
    // PFM rows run from the bottom up, so this row lies 45 degrees above the horizon.
    constexpr qsizetype SUN_ROW = 96;
    constexpr qsizetype SUN_COLUMN = 50;
    QList<ludus::foundation::float32> samples(SKY_WIDTH * SKY_HEIGHT * SKY_CHANNELS, 1);
    for (qsizetype channel = 0; channel < SKY_CHANNELS; ++channel)
    {
        samples[(SUN_ROW * SKY_WIDTH + SUN_COLUMN) * SKY_CHANNELS + channel] = sunRadiance;
    }
    QFile map(path);
    REQUIRE(map.open(QIODevice::WriteOnly) == true);
    map.write("PF\n256 128\n-1\n");
    map.write(reinterpret_cast<const char*>(samples.constData()),
              samples.size() * static_cast<qsizetype>(sizeof(samples[0])));
}
/// The World's only light with an angular size, which is its separated Sun; absent when there is none.
[[nodiscard]] std::optional<ludus::resources::SceneLight> FindSeparatedSun(WorldWorkspace& inoutWorkspace)
{
    REQUIRE(WaitUntil([&inoutWorkspace]() {
                return inoutWorkspace.GetRenderPreview().Scene().Definition.Get() != nullptr;
            }) == true);
    std::optional<ludus::resources::SceneLight> sun;
    for (const ludus::resources::SceneLight& light : inoutWorkspace.GetRenderPreview().Scene().Definition->Lights)
    {
        if (light.AngularRadiusRadians > 0)
        {
            REQUIRE(sun.has_value() == false);
            sun = light;
        }
    }
    return sun;
}
} // namespace

TEST_CASE("World import preview separates an environment's sun and keeps it through save, reopen and reimport",
          "[editor][import][environment][reimport]")
{
    constexpr ludus::foundation::float32 SUN_RADIANCE = 50000;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString source = QDir(root).filePath(QStringLiteral("external"));
    WriteGeneralScene(source, QStringLiteral("room.pbrt"));
    const QString entry = QDir(source).filePath(QStringLiteral("room.pbrt"));
    QByteArray bytes = ReadBytes(entry);
    bytes.replace("LightSource \"infinite\" \"rgb L\" [ .2 .2 .2 ]\n", "");
    QFile scene(entry);
    REQUIRE(scene.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(scene.write(bytes) == bytes.size());
    scene.close();
    const QString sunny = QDir(source).filePath(QStringLiteral("sunny.pfm"));
    const QString overcast = QDir(source).filePath(QStringLiteral("overcast.pfm"));
    WriteSunSky(sunny, SUN_RADIANCE);
    WriteSunSky(overcast, 2);
    const QString worldPath = QDir(root).filePath(QStringLiteral("main.world.json"));
    const QString separated = QStringLiteral("Sun: separated into a directional light, elevation 45");
    const QString sunOption =
        QStringLiteral("Import options: lighting environment sunny.pfm; separate the environment's sun");

    ludus::foundation::uint64 sunId = 0;
    {
        WorldWorkspace workspace(MakeSceneTools(), nullptr);
        workspace.SetProject(root, 1);
        REQUIRE(workspace.Create(worldPath) == true);
        QPlainTextEdit* preview = workspace.findChild<QPlainTextEdit*>(QStringLiteral("worldImportPreview"));
        QPlainTextEdit* report = workspace.findChild<QPlainTextEdit*>(QStringLiteral("worldImportReport"));
        QCheckBox* separateSun = workspace.findChild<QCheckBox*>(QStringLiteral("worldImportSeparateSun"));
        QPushButton* cancel = workspace.findChild<QPushButton*>(QStringLiteral("worldCancelScene"));
        REQUIRE(preview != nullptr);
        REQUIRE(report != nullptr);
        REQUIRE(separateSun != nullptr);
        REQUIRE(cancel != nullptr);
        const auto waitForPreview = [preview](const QString& text) {
            return WaitUntil([preview, &text]() {
                return preview->isHidden() == false && preview->toPlainText().contains(text) == true;
            });
        };
        // A scene without an environment image offers no option.
        REQUIRE(workspace.PreviewImportScene(entry) == true);
        REQUIRE(waitForPreview(QStringLiteral("Import options: source lighting")) == true);
        CHECK(separateSun->isHidden() == true);

        // An overcast map shows why it gets no Sun, and the user can still import it.
        REQUIRE(workspace.PreviewImportScene(entry, overcast) == true);
        REQUIRE(waitForPreview(QStringLiteral("overcast.pfm")) == true);
        CHECK(separateSun->isHidden() == false);
        CHECK(separateSun->isChecked() == false);
        CHECK(preview->toPlainText().contains(QStringLiteral("Sun:")) == false);
        separateSun->click();
        REQUIRE(waitForPreview(QStringLiteral("no compact peak dominates the environment")) == true);
        CHECK(separateSun->isChecked() == true);
        CHECK(preview->toPlainText().contains(separated) == false);

        // Another image keeps the choice, and the preview reports the light before anything is written.
        REQUIRE(workspace.PreviewImportScene(entry, sunny, separateSun->isChecked()) == true);
        REQUIRE(waitForPreview(separated) == true);
        CHECK(preview->toPlainText().contains(sunOption) == true);
        // Clearing the box previews the whole image again.
        separateSun->click();
        REQUIRE(WaitUntil([preview, &separated]() {
                    return preview->isHidden() == false && preview->toPlainText().contains(separated) == false;
                }) == true);
        separateSun->click();
        REQUIRE(waitForPreview(separated) == true);

        REQUIRE(workspace.ConfirmImportPreview() == true);
        REQUIRE(WaitUntil([&workspace, cancel]() {
                    return cancel->isHidden() == true && workspace.CanSave() == true;
                }) == true);
        CHECK(report->toPlainText().contains(separated) == true);
        CHECK(report->toPlainText().contains(sunOption) == true);
        const std::optional<ludus::resources::SceneLight> sun = FindSeparatedSun(workspace);
        REQUIRE(sun.has_value() == true);
        CHECK(sun->IsEnabled == true);
        CHECK(sun->Kind == ludus::resources::SceneLightKind::Directional);
        CHECK(sun->DirectionWorld.Y < 0);
        sunId = sun->SourceId;
        REQUIRE(workspace.Save() == true);
        REQUIRE(WaitUntil([&workspace]() { return workspace.Dirty() == false && workspace.CanSave() == true; }) ==
                true);
    }

    WorldWorkspace reopened(MakeSceneTools(), nullptr);
    reopened.SetProject(root, 2);
    REQUIRE(reopened.Open(worldPath) == true);
    const std::optional<ludus::resources::SceneLight> loaded = FindSeparatedSun(reopened);
    REQUIRE(loaded.has_value() == true);
    CHECK(loaded->SourceId == sunId);
    QPlainTextEdit* preview = reopened.findChild<QPlainTextEdit*>(QStringLiteral("worldImportPreview"));
    QCheckBox* separateSun = reopened.findChild<QCheckBox*>(QStringLiteral("worldImportSeparateSun"));
    QPushButton* cancel = reopened.findChild<QPushButton*>(QStringLiteral("worldCancelScene"));
    REQUIRE(preview != nullptr);
    REQUIRE(separateSun != nullptr);
    REQUIRE(cancel != nullptr);
    REQUIRE(WaitUntil([&reopened]() { return reopened.CanSave() == true; }) == true);
    REQUIRE(TriggerOnlyReimport(reopened) == true);
    REQUIRE(WaitUntil([preview, &separated]() {
                return preview->isHidden() == false && preview->toPlainText().contains(separated) == true;
            }) == true);
    CHECK(separateSun->isChecked() == true);
    CHECK(preview->toPlainText().contains(sunOption) == true);
    REQUIRE(reopened.ConfirmImportPreview() == true);
    REQUIRE(WaitUntil([&reopened, cancel]() { return cancel->isHidden() == true && reopened.CanSave() == true; }) ==
            true);
    const std::optional<ludus::resources::SceneLight> reimported = FindSeparatedSun(reopened);
    REQUIRE(reimported.has_value() == true);
    CHECK(reimported->SourceId == sunId);
}

TEST_CASE("World shows the import preview, imports on confirmation and shows the stored report",
          "[editor][import][world]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString source = QDir(root).filePath(QStringLiteral("external"));
    WriteGeneralScene(source, QStringLiteral("room.pbrt"));
    QWidget layoutHost;
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("main.world.json"))) == true);
    QPlainTextEdit* preview = workspace.findChild<QPlainTextEdit*>(QStringLiteral("worldImportPreview"));
    QPlainTextEdit* report = workspace.findChild<QPlainTextEdit*>(QStringLiteral("worldImportReport"));
    QToolButton* reportToggle = workspace.findChild<QToolButton*>(QStringLiteral("worldImportReportToggle"));
    REQUIRE(preview != nullptr);
    REQUIRE(report != nullptr);
    REQUIRE(reportToggle != nullptr);

    REQUIRE(workspace.PreviewImportScene(QDir(source).filePath(QStringLiteral("room.pbrt"))) == true);
    REQUIRE(WaitUntil([preview]() { return preview->isHidden() == false; }) == true);
    CHECK(preview->toPlainText().contains(QStringLiteral("pbrt-best-effort-v1")) == true);
    CHECK(report->isHidden() == true);

    REQUIRE(workspace.ConfirmImportPreview() == true);
    CHECK(preview->isHidden() == true);
    REQUIRE(WaitUntil([reportToggle]() { return reportToggle->isHidden() == false; }) == true);
    CHECK(report->isHidden() == true);
    reportToggle->click();
    CHECK(report->isHidden() == false);
    CHECK(report->toPlainText().contains(QStringLiteral("Cooked:")) == true);
    reportToggle->click();
    CHECK(report->isHidden() == true);
    CHECK(workspace.ConfirmImportPreview() == false); // The preview is consumed.
    // The imported scene is shown in the World viewport, not left behind the empty World panel.
    QWidget* viewport = workspace.findChild<QWidget*>(QStringLiteral("worldSceneViewport"));
    REQUIRE(viewport != nullptr);
    CHECK(viewport->isHidden() == false);
    QPushButton* cancel = workspace.findChild<QPushButton*>(QStringLiteral("worldCancelScene"));
    REQUIRE(cancel != nullptr);
    // The stored report publishes before the last candidate operation releases
    // its cancel row. Measure report expansion after that operation completes.
    REQUIRE(WaitUntil([cancel]() { return cancel->isHidden() == true; }) == true);
    ApplyWorkspaceStyle(&workspace);
    workspace.setParent(&layoutHost, Qt::Widget);
    layoutHost.show();
    workspace.show();
    QWidget* hierarchy = workspace.findChild<QWidget*>(QStringLiteral("worldHierarchy"));
    REQUIRE(hierarchy != nullptr);
    const QJsonObject original = workspace.Document().Draft();
    for (const QSize size : {QSize(1100, 520), QSize(800, 400)})
    {
        workspace.resize(size);
        reportToggle->setChecked(true);
        QTest::qWait(40);
        CHECK(workspace.size() == size);
        CHECK(viewport->height() >= 160);
        CHECK(workspace.rect().contains(viewport->mapTo(&workspace, viewport->rect().bottomRight())) == true);
        const ludus::foundation::int32 viewportHeight = viewport->height();
        QToolButton* geometryOrNull = workspace.findChild<QToolButton*>(QStringLiteral("worldAddObject"));
        REQUIRE(geometryOrNull != nullptr);
        // The add button sits beside the search at the top of the column, so the report never pushes it away.
        CHECK(geometryOrNull->isVisible() == true);
        CHECK(hierarchy->rect().contains(geometryOrNull->mapTo(hierarchy, geometryOrNull->rect().center())) == true);
        reportToggle->setChecked(false);
        QTest::qWait(40);
        CHECK(viewport->height() == viewportHeight);
    }
    CHECK(workspace.Document().Draft() == original);
    if (PreviewViewport::GetPresentation() == ViewportPresentation::OffscreenReadback)
    {
        // The engine-owned device renders offscreen and the copied frame replaces the placeholder.
        const auto getPresentedFrames = [viewport]() {
            const PreviewViewport* presenter = dynamic_cast<const PreviewViewport*>(viewport);
            return presenter != nullptr ? presenter->PresentedFrames() : 0;
        };
        REQUIRE(WaitUntil([&getPresentedFrames]() { return getPresentedFrames() > 0; }) == true);
        const QWidget* canvas = viewport->findChild<QWidget*>(QStringLiteral("LudusOffscreenViewport"));
        REQUIRE(canvas != nullptr);
        CHECK(canvas->isHidden() == false);
        return;
    }
    // Without any presentation path (offscreen Qt) the viewport explains itself instead of the placeholder.
    bool hasExplanation = false;
    for (const QLabel* label : viewport->findChildren<QLabel*>())
    {
        hasExplanation = hasExplanation == true || label->text().contains(QStringLiteral("Scene ready")) == true;
        CHECK(label->text().contains(QStringLiteral("Import a reference scene")) == false);
    }
    CHECK(hasExplanation == true);
}

TEST_CASE("World import without an open World explains why nothing happened", "[editor][import][world]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    QLabel* status = workspace.findChild<QLabel*>(QStringLiteral("worldStatus"));
    REQUIRE(status != nullptr);
    CHECK(workspace.PreviewImportScene(QDir(root).filePath(QStringLiteral("room.pbrt"))) == false);
    CHECK(status->text().contains(QStringLiteral("open a World")) == true);
    CHECK(workspace.ConfirmImportPreview() == false);
    CHECK(status->text().contains(QStringLiteral("choose Import scene")) == true);
}

TEST_CASE("A failed World import keeps the previous World view", "[editor][import][world]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("main.world.json"))) == true);
    QWidget* viewport = workspace.findChild<QWidget*>(QStringLiteral("worldSceneViewport"));
    QLabel* status = workspace.findChild<QLabel*>(QStringLiteral("worldStatus"));
    REQUIRE(viewport != nullptr);
    REQUIRE(status != nullptr);
    REQUIRE(workspace.ImportScene(QDir(root).filePath(QStringLiteral("missing.pbrt"))) == true);
    REQUIRE(WaitUntil([status]() { return status->text().startsWith(QStringLiteral("Importing")) == false; }) == true);
    CHECK(viewport->isHidden() == true);
    CHECK(status->text().isEmpty() == false);
}

TEST_CASE("An empty default World supports bundled geometry without requiring an import", "[editor][import][world]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    REQUIRE(QDir().mkpath(QDir(root).filePath(QStringLiteral("assets"))) == true);
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("assets/staircase2.world.json"))) == true);
    QTest::qWait(200);
    bool hasImportHint = false;
    for (const QLabel* label : workspace.findChildren<QLabel*>())
    {
        CHECK(label->text().contains(QStringLiteral("Asset must be a regular file")) == false);
        hasImportHint = hasImportHint == true || label->text().contains(QStringLiteral("Use Import scene")) == true;
    }
    CHECK(hasImportHint == false);
}

TEST_CASE("A failed scene import is shown in the empty World viewport", "[editor][import][world]")
{
    RenderPanel panel;
    panel.SetWorld(QString(), nullptr);
    const QString error = QStringLiteral("Project catalog exceeds 64 MiB (MAX_CATALOG_BYTES)");
    panel.ShowSceneFailure(error);
    bool hasStatus = false;
    for (const QLabel* label : panel.findChildren<QLabel*>())
    {
        hasStatus = hasStatus == true || label->text() == QStringLiteral("Scene import failed: ") + error;
    }
    CHECK(hasStatus == true);
}
