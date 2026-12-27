#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/level_workspace.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_graph_preview.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_analytic_surface.h"
#include "internal/voxel_edit_session.h"
#include "internal/world_document.h"
#include "internal/world_voxel_panel.h"
#include "internal/world_workspace.h"

#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/content/voxel_format/limits.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/graphics/rhi/device.h>

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>

namespace ludus::editor::tests
{
namespace
{
using namespace foundation;
namespace voxel = content::voxel;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;

constexpr int32 TIMEOUT_MILLISECONDS = 120000;
constexpr int32 VIEW_WIDTH = 640;
constexpr int32 VIEW_HEIGHT = 480;

QByteArray ReadSchema()
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    return schema;
}

void WriteBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

void WriteSeamLuvox(const QString& path)
{
    voxel::VoxelGrid grid;
    REQUIRE(voxel::TryParseVoxelSource(R"({
        "format": "ludus.voxel-source",
        "version": 1,
        "cellSizeMetres": 0.25,
        "size": [32, 32, 16],
        "palette": [
            {"baseColor": [180, 170, 160]},
            {"baseColor": [60, 130, 220], "roughness": 0.4},
            {"baseColor": [255, 210, 100], "emission": 15}
        ],
        "boxes": [
            {"minimum": [12, 12, 4], "maximum": [20, 20, 10], "material": 1}
        ]
    })",
                                       grid)
                .IsSuccess() == true);
    Array<uint8> cooked;
    REQUIRE(voxel::TryCookVoxelGrid(grid, cooked).IsSuccess() == true);
    WriteBytes(path,
               QByteArray(reinterpret_cast<const char*>(cooked.GetData()), static_cast<qsizetype>(cooked.GetSize())));
}

QString WriteVoxelWorld(const QDir& project,
                        const QString& assetRelativePath,
                        QString& outVoxelEntityKey,
                        QString* outOtherKeyOrNull = nullptr,
                        uint8 firstByte = 1)
{
    QString error;
    WorldDocument world;
    REQUIRE(world.LoadSchema(ReadSchema(), error) == true);
    REQUIRE(world.New(error) == true);
    SequentialEntropy entropy;
    entropy.NextByte = firstByte;
    const identity::EntropySource source = MakeSequentialEntropySource(entropy);
    REQUIRE(CreateWorldObject(world, source, QStringLiteral("Voxel Grid"), outVoxelEntityKey, error) == true);
    const QJsonObject entity = world.Entity(outVoxelEntityKey);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject voxelValues = components.value(GetVoxelComponentId()).toObject();
    voxelValues.insert(QStringLiteral("asset"), assetRelativePath);
    components.insert(GetVoxelComponentId(), voxelValues);
    REQUIRE(world.Edit(outVoxelEntityKey, components, entity.value(QStringLiteral("name")).toString(), error) == true);
    if (outOtherKeyOrNull != nullptr)
    {
        REQUIRE(CreateWorldObject(world, source, QStringLiteral("Voxel Grid"), *outOtherKeyOrNull, error) == true);
        voxelValues.insert(QStringLiteral("asset"), QStringLiteral("other.luvox"));
        components.insert(GetVoxelComponentId(), voxelValues);
        REQUIRE(world.Edit(*outOtherKeyOrNull, components, QStringLiteral("Other grid"), error) == true);
    }
    QString sunKey;
    REQUIRE(CreateWorldObject(world, source, QStringLiteral("Directional Light"), sunKey, error) == true);
    const QString worldPath = project.filePath(QStringLiteral("voxel-edit.world.json"));
    WriteBytes(worldPath, world.Encode());
    return worldPath;
}

QByteArray ReadAsset(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void ClickButton(QWidget& inoutParent, const QString& name)
{
    QPushButton* buttonOrNull = inoutParent.findChild<QPushButton*>(name);
    REQUIRE(buttonOrNull != nullptr);
    REQUIRE(buttonOrNull->isEnabled() == true);
    buttonOrNull->click();
}

void EditSeam(WorldVoxelPanel& inoutPanel)
{
    inoutPanel.InspectPickedCell({ .X = 15, .Y = 2, .Z = 5 });
    ClickButton(inoutPanel, QStringLiteral("worldVoxelApply"));
    REQUIRE(voxel::GetVoxelCell(inoutPanel.GetSession().GetPublishedGrid(), 15, 2, 5) == 1);
    REQUIRE(inoutPanel.GetSession().GetLastReport().RebuiltChunkCount == 2);
}

void ChooseDecision(WorldVoxelPanel& inoutPanel, QMessageBox::StandardButton choice, const QString& corruptPath = {})
{
    const QString asset = inoutPanel.GetSession().GetProjectRelativePath();
    REQUIRE(asset.isEmpty() == false);
    QTimer::singleShot(0, &inoutPanel, [choice, corruptPath, asset]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(boxOrNull != nullptr);
        CHECK(boxOrNull->defaultButton() == boxOrNull->button(QMessageBox::Cancel));
        CHECK(boxOrNull->text().contains(asset) == true);
        REQUIRE(boxOrNull->button(choice) != nullptr);
        if (corruptPath.isEmpty() == false)
        {
            WriteBytes(corruptPath, QByteArrayLiteral("{damaged"));
        }
        boxOrNull->button(choice)->click();
    });
}

void ImportThroughPanel(WorldVoxelPanel& inoutPanel, const QString& path, QMessageBox::StandardButton choice)
{
    const bool hasNonNativeDialogs = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
    const QScopeGuard restoreDialogs(
        [hasNonNativeDialogs]() { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, hasNonNativeDialogs); });
    QTimer::singleShot(0, &inoutPanel, [&inoutPanel, path, choice]() {
        QFileDialog* pickerOrNull = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        REQUIRE(pickerOrNull != nullptr);
        pickerOrNull->selectFile(path);
        REQUIRE(QMetaObject::invokeMethod(pickerOrNull, "accept") == true);
        if (choice != QMessageBox::NoButton)
        {
            ChooseDecision(inoutPanel, choice);
        }
    });
    ClickButton(inoutPanel, QStringLiteral("worldVoxelImport"));
}

bool HasRasterAdapter()
{
    rhi::Shutdown();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus status =
        rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, device, surface, &startup);
    rhi::Shutdown();
    return status == rhi::DeviceStatus::Ready;
}

float64 ComputePercentile95(Array<float64>& inoutValues)
{
    if (inoutValues.IsEmpty() == true)
    {
        return 0.0;
    }
    foundation::Sort(inoutValues.GetData(), inoutValues.GetSize(), [](float64 left, float64 right) noexcept {
        return left < right;
    });
    const usize index =
        std::min(inoutValues.GetSize() - 1, static_cast<usize>((inoutValues.GetSize() * 95 + 99) / 100) - 1);
    return inoutValues[index];
}
} // namespace

TEST_CASE("Editor edits voxel cells across chunk seams with undo, redo, save and reopen",
          "[editor][voxel][edit][voxel-edit]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    WriteSeamLuvox(project.filePath(QStringLiteral("grid.luvox")));
    QString entityKey;
    const QString worldPath = WriteVoxelWorld(project, QStringLiteral("grid.luvox"), entityKey);

    WorldWorkspace workspace;
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.Open(worldPath) == true);

    QString error;
    REQUIRE(workspace.OpenVoxelEditor(entityKey, error) == true);
    WorldVoxelPanel* panelOrNull = workspace.GetVoxelPanelOrNull();
    REQUIRE(panelOrNull != nullptr);
    REQUIRE(panelOrNull->IsOpen() == true);
    REQUIRE(panelOrNull->GetSession().VerifyPublishedCacheMatchesCleanCook(error) == true);

    // 1. Add a single cell on the X=15 seam -> rebuilds 2 of 4 chunks.
    const voxel::VoxelEditRequest seamAdd
    {
        .Operation = voxel::VoxelEditOperation::Add,
        .Box = voxel::VoxelCellBox::Single(15, 2, 5),
        .Material = 2,
    };
    REQUIRE(panelOrNull->ApplyEdit(seamAdd, error, true) == true);
    CHECK(panelOrNull->GetSession().GetLastReport().RebuiltChunkCount == 2);
    CHECK(panelOrNull->GetSession().VerifyPublishedCacheMatchesCleanCook(error) == true);
    CHECK(workspace.Dirty() == true);
    CHECK(workspace.CanUndo() == true);

    // 2. Paint a box spanning across both X and Y chunk seams -> rebuilds all 4 chunks.
    const voxel::VoxelEditRequest boxPaint
    {
        .Operation = voxel::VoxelEditOperation::Paint,
        .Box = voxel::VoxelCellBox{ .Minimum = { .X = 14, .Y = 14, .Z = 4 }, .Maximum = { .X = 17, .Y = 17, .Z = 6 } },
        .Material = 3,
    };
    REQUIRE(panelOrNull->ApplyEdit(boxPaint, error, true) == true);
    CHECK(panelOrNull->GetSession().GetLastReport().RebuiltChunkCount == 4);
    CHECK(panelOrNull->GetSession().VerifyPublishedCacheMatchesCleanCook(error) == true);

    // 3. Remove a single cell inside chunk (1, 0, 0) after adding one there -> rebuilds 1 chunk.
    const voxel::VoxelEditRequest interiorAdd
    {
        .Operation = voxel::VoxelEditOperation::Add,
        .Box = voxel::VoxelCellBox::Single(22, 4, 4),
        .Material = 2,
    };
    REQUIRE(panelOrNull->ApplyEdit(interiorAdd, error, true) == true);
    CHECK(panelOrNull->GetSession().GetLastReport().RebuiltChunkCount == 1);
    const voxel::VoxelEditRequest interiorRemove
    {
        .Operation = voxel::VoxelEditOperation::Remove,
        .Box = voxel::VoxelCellBox::Single(22, 4, 4),
    };
    REQUIRE(panelOrNull->ApplyEdit(interiorRemove, error, true) == true);
    CHECK(panelOrNull->GetSession().GetLastReport().RebuiltChunkCount == 1);
    CHECK(panelOrNull->GetSession().VerifyPublishedCacheMatchesCleanCook(error) == true);

    // 4. Undo and redo through WorldWorkspace.
    workspace.Undo();
    CHECK(voxel::GetVoxelCell(panelOrNull->GetSession().GetPublishedGrid(), 22, 4, 4) == 2);
    CHECK(panelOrNull->GetSession().VerifyPublishedCacheMatchesCleanCook(error) == true);
    workspace.Redo();
    CHECK(voxel::GetVoxelCell(panelOrNull->GetSession().GetPublishedGrid(), 22, 4, 4) == 0);
    CHECK(panelOrNull->GetSession().VerifyPublishedCacheMatchesCleanCook(error) == true);

    // 5. Inspect cell, block, chunk, material and bounds status.
    panelOrNull->InspectPickedCell({ .X = 17, .Y = 17, .Z = 5 });
    const QString inspection = panelOrNull->GetInspectionText();
    CHECK(inspection.contains(QStringLiteral("Cell (17, 17, 5)")) == true);
    CHECK(inspection.contains(QStringLiteral("block (4, 4, 1)")) == true);
    CHECK(inspection.contains(QStringLiteral("chunk (1, 1, 0)")) == true);
    CHECK(inspection.contains(QStringLiteral("material 3")) == true);
    CHECK(inspection.contains(QStringLiteral("bounds: none (LUVOX v1)")) == true);

    // 6. Save and reopen: verify persisted cells and clean cook equality.
    REQUIRE(workspace.Save() == true);
    CHECK(workspace.Dirty() == false);

    // Verify extraction omits chunk meshes when native VoxelGrids are enabled and includes them otherwise.
    RenderScene extractedScene;
    REQUIRE(RenderScene::Load(project.path(), workspace.Document(), extractedScene, error, false) == true);
    rr::ViewDescription view;
    REQUIRE(extractedScene.View({ .Width = VIEW_WIDTH, .Height = VIEW_HEIGHT }, view, error) == true);
    view.InfiniteFar = false;
    RenderGraphExtraction rasterExtraction;
    REQUIRE(MakeRenderGraphExtraction(extractedScene,
                                      view,
                                      1,
                                      rasterExtraction,
                                      error,
                                      {},
                                      RenderGraphMaterialSource::Preview,
                                      false) == true);
    CHECK(rasterExtraction.Items.isEmpty() == false);
    RenderGraphExtraction nativeExtraction;
    REQUIRE(MakeRenderGraphExtraction(extractedScene,
                                      view,
                                      1,
                                      nativeExtraction,
                                      error,
                                      {},
                                      RenderGraphMaterialSource::Preview,
                                      true) == true);
    CHECK(nativeExtraction.Items.isEmpty() == true);
    CHECK(nativeExtraction.ShaderInputs.Voxels.GetSize() == 1);

    WorldWorkspace reopened;
    reopened.SetProject(project.path(), 2);
    REQUIRE(reopened.Open(worldPath) == true);
    REQUIRE(reopened.OpenVoxelEditor(entityKey, error) == true);
    const voxel::VoxelGrid& reopenedGrid = reopened.GetVoxelPanelOrNull()->GetSession().GetPublishedGrid();
    CHECK(voxel::GetVoxelCell(reopenedGrid, 15, 2, 5) == 2);
    CHECK(voxel::GetVoxelCell(reopenedGrid, 17, 17, 5) == 3);
    CHECK(voxel::GetVoxelCell(reopenedGrid, 22, 4, 4) == 0);
    CHECK(reopened.GetVoxelPanelOrNull()->GetSession().VerifyPublishedCacheMatchesCleanCook(error) == true);
}

TEST_CASE("Pending, failed and stale voxel rebuilds keep the previous revision and report rejected edits",
          "[editor][voxel][edit][voxel-edit]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    WriteSeamLuvox(project.filePath(QStringLiteral("grid.luvox")));
    QString entityKey;
    const QString worldPath = WriteVoxelWorld(project, QStringLiteral("grid.luvox"), entityKey);

    WorldWorkspace workspace;
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.Open(worldPath) == true);
    QString error;
    REQUIRE(workspace.OpenVoxelEditor(entityKey, error) == true);
    WorldVoxelPanel* panelOrNull = workspace.GetVoxelPanelOrNull();
    REQUIRE(panelOrNull != nullptr);

    const uint64 initialRevision = panelOrNull->GetSession().GetPublishedRevision();
    CHECK(initialRevision == 1);

    // Request edit without immediate publish -> pending, published stays rev 1.
    uint64 secondRevision = 0;
    REQUIRE(panelOrNull->ApplyEdit(
                {
                    .Operation = voxel::VoxelEditOperation::Add,
                    .Box = voxel::VoxelCellBox::Single(2, 2, 2),
                    .Material = 2,
                },
                error,
                false,
                &secondRevision) == true);
    CHECK(secondRevision == 2);
    CHECK(panelOrNull->GetSession().HasPendingRebuild() == true);
    CHECK(panelOrNull->GetSession().GetPublishedRevision() == 1);
    CHECK(voxel::GetVoxelCell(panelOrNull->GetSession().GetPublishedGrid(), 2, 2, 2) == 0);

    // Simulated rebuild failure keeps published rev 1 intact and reports reason + fix in panel.
    CHECK(panelOrNull->TryPublishRebuild(secondRevision, error, true) == false);
    CHECK(panelOrNull->GetSession().GetPublishedRevision() == 1);
    CHECK(panelOrNull->GetStatusText().contains(QStringLiteral("keeping published revision 1")) == true);

    // Queue a newer edit (rev 3) and reject stale rev 2.
    uint64 thirdRevision = 0;
    REQUIRE(panelOrNull->ApplyEdit(
                {
                    .Operation = voxel::VoxelEditOperation::Add,
                    .Box = voxel::VoxelCellBox::Single(15, 2, 2),
                    .Material = 3,
                },
                error,
                false,
                &thirdRevision) == true);
    CHECK(thirdRevision == 3);
    CHECK(panelOrNull->TryPublishRebuild(secondRevision, error, false) == false);
    CHECK(panelOrNull->GetSession().GetPublishedRevision() == 1);
    CHECK(panelOrNull->GetStatusText().contains(QStringLiteral("stale")) == true);

    // Publish rev 3 -> succeeds and matches clean cook.
    REQUIRE(panelOrNull->TryPublishRebuild(thirdRevision, error, false) == true);
    CHECK(panelOrNull->GetSession().GetPublishedRevision() == 3);
    CHECK(panelOrNull->GetSession().HasPendingRebuild() == false);
    CHECK(voxel::GetVoxelCell(panelOrNull->GetSession().GetPublishedGrid(), 2, 2, 2) == 2);
    CHECK(voxel::GetVoxelCell(panelOrNull->GetSession().GetPublishedGrid(), 15, 2, 2) == 3);
    CHECK(panelOrNull->GetSession().VerifyPublishedCacheMatchesCleanCook(error) == true);

    // Rejected edit reports cause and fix directly in the panel.
    CHECK(panelOrNull->ApplyEdit(
              {
                  .Operation = voxel::VoxelEditOperation::Add,
                  .Box = voxel::VoxelCellBox::Single(15, 2, 2),
                  .Material = 2,
              },
              error,
              true) == false);
    CHECK(panelOrNull->GetStatusText().contains(QStringLiteral("already filled")) == true);
    CHECK(panelOrNull->GetStatusText().contains(QStringLiteral("Remove cells first")) == true);
    CHECK(panelOrNull->GetSession().GetPublishedRevision() == 3);
}

TEST_CASE("Voxel Close and entity replacement preserve the seam until the decision commits",
          "[editor][voxel][edit][voxel-edit]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    const QString asset = project.filePath(QStringLiteral("grid.luvox"));
    const QString other = project.filePath(QStringLiteral("other.luvox"));
    WriteSeamLuvox(asset);
    WriteSeamLuvox(other);
    const QByteArray baseline = ReadAsset(asset);
    QString key;
    QString otherKey;
    const QString worldPath = WriteVoxelWorld(project, QStringLiteral("grid.luvox"), key, &otherKey);
    WorldWorkspace workspace;
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.Open(worldPath) == true);
    REQUIRE(workspace.SelectEntity(key) == true);
    ClickButton(workspace, QStringLiteral("worldEditVoxels"));
    WorldVoxelPanel& panel = *workspace.GetVoxelPanelOrNull();
    REQUIRE(panel.IsOpen() == true);
    EditSeam(panel);
    QSpinBox* cellOrNull = panel.findChild<QSpinBox*>(QStringLiteral("worldVoxelMinX"));
    REQUIRE(cellOrNull != nullptr);
    cellOrNull->setFocus();
    const QString inspection = panel.GetInspectionText();
    const auto checkRetained = [&]() {
        CHECK(panel.GetSession().GetEntityKey() == key);
        CHECK(panel.GetInspectionText() == inspection);
        CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 15, 2, 5) == 1);
        CHECK(panel.IsDirty() == true);
        CHECK(workspace.CanUndo() == true);
        CHECK(workspace.Document().GetHistory().GetCursor() == 1);
        CHECK(ReadAsset(asset) == baseline);
    };

    ChooseDecision(panel, QMessageBox::Cancel);
    ClickButton(panel, QStringLiteral("worldVoxelClose"));
    checkRetained();
    CHECK(workspace.focusWidget() == cellOrNull);
    REQUIRE(workspace.SelectEntity(otherKey) == true);
    ChooseDecision(panel, QMessageBox::Cancel);
    ClickButton(workspace, QStringLiteral("worldEditVoxels"));
    checkRetained();
    WriteBytes(other, QByteArrayLiteral("damaged"));
    ChooseDecision(panel, QMessageBox::Discard);
    ClickButton(workspace, QStringLiteral("worldEditVoxels"));
    checkRetained();
    CHECK(panel.GetStatusText().contains(QStringLiteral("Cannot decode")) == true);
    WriteBytes(other, baseline);

    SECTION("Discard opens the other grid without inheriting undo")
    {
        ChooseDecision(panel, QMessageBox::Discard);
        ClickButton(workspace, QStringLiteral("worldEditVoxels"));
        CHECK(panel.GetSession().GetEntityKey() == otherKey);
        CHECK(workspace.CanUndo() == false);
        CHECK(ReadAsset(asset) == baseline);
        EditSeam(panel);
        ChooseDecision(panel, QMessageBox::Discard);
        ClickButton(panel, QStringLiteral("worldVoxelClose"));
        CHECK(ReadAsset(other) == baseline);
    }
    SECTION("Save on Close persists the cells")
    {
        ChooseDecision(panel, QMessageBox::Save);
        ClickButton(panel, QStringLiteral("worldVoxelClose"));
        REQUIRE(panel.IsOpen() == false);
        CHECK(ReadAsset(asset) != baseline);
        QString error;
        REQUIRE(workspace.OpenVoxelEditor(key, error) == true);
        CHECK(voxel::GetVoxelCell(panel.GetSession().GetPublishedGrid(), 15, 2, 5) == 1);
        ClickButton(panel, QStringLiteral("worldVoxelClose"));
    }
    SECTION("Save before switching grids persists only the original grid")
    {
        ChooseDecision(panel, QMessageBox::Save);
        ClickButton(workspace, QStringLiteral("worldEditVoxels"));
        REQUIRE(panel.GetSession().GetEntityKey() == otherKey);
        CHECK(ReadAsset(asset) != baseline);
        CHECK(ReadAsset(other) == baseline);
        ClickButton(panel, QStringLiteral("worldVoxelClose"));
    }
    CHECK(panel.IsOpen() == false);
    CHECK(workspace.Dirty() == false);
    CHECK(workspace.CanUndo() == false);
}

TEST_CASE("Import over an edited voxel asset requires an explicit replacement", "[editor][voxel][edit][voxel-edit]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    const QString asset = project.filePath(QStringLiteral("grid.luvox"));
    WriteSeamLuvox(asset);
    const QByteArray original = ReadAsset(asset);
    QString key;
    const QString worldPath = WriteVoxelWorld(project, QStringLiteral("grid.luvox"), key);
    WorldWorkspace workspace;
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.Open(worldPath) == true);
    QString error;
    REQUIRE(workspace.OpenVoxelEditor(key, error) == true);
    WorldVoxelPanel& panel = *workspace.GetVoxelPanelOrNull();
    EditSeam(panel);
    const QString source = project.filePath(QStringLiteral("replacement.luvox.json"));
    WriteBytes(source, QByteArrayLiteral("{bad"));
    ImportThroughPanel(panel, source, QMessageBox::NoButton);
    CHECK(panel.GetStatusText().contains(QStringLiteral("Cannot import")) == true);
    WriteBytes(source, QByteArrayLiteral(R"({
        "format":"ludus.voxel-source", "version":1, "cellSizeMetres":0.25, "size":[16,16,16],
        "palette":[{"baseColor":[180,170,160]}],
        "boxes":[{"minimum":[1,1,1],"maximum":[2,2,2],"material":1}]
    })"));
    ImportThroughPanel(panel, source, QMessageBox::Cancel);
    CHECK(panel.IsDirty() == true);
    CHECK(ReadAsset(asset) == original);
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 15, 2, 5) == 1);
    REQUIRE(workspace.CanUndo() == true);
    ImportThroughPanel(panel, source, QMessageBox::Save);
    CHECK(panel.IsDirty() == false);
    CHECK(ReadAsset(asset) != original);
    CHECK(panel.GetSession().GetWorkingGrid().SizeX == 32);
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 15, 2, 5) == 1);
    workspace.Undo();
    REQUIRE(panel.IsDirty() == true);
    ImportThroughPanel(panel, source, QMessageBox::Discard);
    CHECK(panel.GetSession().GetPublishedGrid().SizeX == 16);
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetPublishedGrid(), 1, 1, 1) == 1);
    CHECK(workspace.CanUndo() == false);
    CHECK(workspace.CanRedo() == false);
    CHECK(workspace.Dirty() == false);
    ClickButton(panel, QStringLiteral("worldVoxelClose"));
    REQUIRE(workspace.OpenVoxelEditor(key, error) == true);
    CHECK(panel.GetSession().GetWorkingGrid().SizeX == 16);
}

TEST_CASE("An accepted World retires the old grid even with identical entity keys", "[editor][voxel][edit][voxel-edit]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    const QString asset = project.filePath(QStringLiteral("grid.luvox"));
    const QString other = project.filePath(QStringLiteral("other.luvox"));
    WriteSeamLuvox(asset);
    WriteSeamLuvox(other);
    const QByteArray baseline = ReadAsset(asset);
    QString key;
    QString otherKey;
    const QString second = project.filePath(QStringLiteral("second.world.json"));
    uint8 firstByte = 1;
    SECTION("Different entity keys")
    {
        firstByte = 2;
    }
    SECTION("Identical entity keys")
    {
        firstByte = 1;
    }
    REQUIRE(QFile::rename(WriteVoxelWorld(project, QStringLiteral("other.luvox"), otherKey, nullptr, firstByte),
                          second) == true);
    const QString first = WriteVoxelWorld(project, QStringLiteral("grid.luvox"), key);
    REQUIRE((key == otherKey) == (firstByte == 1));
    const QByteArray originalWorld = ReadAsset(first);
    const QByteArray replacement = ReadAsset(second);
    WorldWorkspace workspace;
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.Open(first) == true);
    QString error;
    REQUIRE(workspace.OpenVoxelEditor(key, error) == true);
    WorldVoxelPanel& panel = *workspace.GetVoxelPanelOrNull();
    EditSeam(panel);
    const voxel::VoxelEditRequest add
    {
        .Operation = voxel::VoxelEditOperation::Add,
        .Box = voxel::VoxelCellBox::Single(16, 2, 5),
        .Material = 2,
    };
    uint64 lateRevision = 0;
    REQUIRE(panel.ApplyEdit(add, error, false, &lateRevision) == true);
    ChooseDecision(panel, QMessageBox::Cancel);
    CHECK(workspace.Open(second) == false);
    ChooseDecision(panel, QMessageBox::Discard, second);
    CHECK(workspace.Open(second) == false);
    CHECK(workspace.Open(second) == false);
    REQUIRE(workspace.Path() == first);
    CHECK(panel.IsDirty() == true);
    CHECK(panel.GetSession().GetRequestedRevision() == lateRevision);
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 16, 2, 5) == 2);
    CHECK(workspace.Document().GetHistory().GetCursor() == 2);
    WriteBytes(second, replacement);
    ChooseDecision(panel, QMessageBox::Discard);
    REQUIRE(workspace.Open(second) == true);
    CHECK(panel.IsOpen() == false);
    CHECK(workspace.CanUndo() == false);
    CHECK(workspace.CanRedo() == false);
    REQUIRE(workspace.Save() == true);
    REQUIRE(workspace.OpenVoxelEditor(otherKey, error) == true);
    // Both Worlds now request their second edit. A per-load revision starting at one would collide.
    panel.InspectPickedCell({ .X = 17, .Y = 2, .Z = 5 });
    ClickButton(panel, QStringLiteral("worldVoxelApply"));
    uint64 currentRevision = 0;
    REQUIRE(panel.ApplyEdit(add, error, false, &currentRevision) == true);
    const QString pendingStatus = panel.GetStatusText();
    const uint64 publishedBefore = panel.GetSession().GetPublishedRevision();
    CHECK(panel.TryPublishRebuild(lateRevision, error) == false);
    CHECK(panel.GetStatusText() == pendingStatus);
    CHECK(panel.GetSession().GetPublishedRevision() == publishedBefore);
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetPublishedGrid(), 15, 2, 5) == 0);
    CHECK(panel.GetSession().HasPendingRebuild() == true);
    REQUIRE(panel.TryPublishRebuild(currentRevision, error) == true);
    REQUIRE(workspace.Save() == true);
    workspace.Undo();
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 17, 2, 5) == 1);
    workspace.Undo();
    CHECK(workspace.CanUndo() == false);
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 15, 2, 5) == 0);
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 16, 2, 5) == 0);
    CHECK(ReadAsset(first) == originalWorld);
    CHECK(ReadAsset(asset) == baseline);
    CHECK(ReadAsset(other) != baseline);
}

TEST_CASE("World and grid edits share one history and restore the published preview",
          "[editor][voxel][edit][voxel-edit]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    WriteSeamLuvox(project.filePath(QStringLiteral("grid.luvox")));
    QString key;
    const QString path = WriteVoxelWorld(project, QStringLiteral("grid.luvox"), key);
    WorldWorkspace workspace;
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.Open(path) == true);
    REQUIRE(workspace.SelectEntity(key) == true);
    ClickButton(workspace, QStringLiteral("worldEditVoxels"));
    WorldVoxelPanel& panel = *workspace.GetVoxelPanelOrNull();
    EditSeam(panel);
    QLineEdit* nameOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldEntityName"));
    REQUIRE(nameOrNull != nullptr);
    const QString original = nameOrNull->text();
    nameOrNull->selectAll();
    QTest::keyClicks(nameOrNull, QStringLiteral("Renamed"));
    ClickButton(workspace, QStringLiteral("worldApply"));
    const auto getName = [&]() { return workspace.Document().Entity(key).value(QStringLiteral("name")).toString(); };
    REQUIRE(getName() == QStringLiteral("Renamed"));
    panel.InspectPickedCell({ .X = 16, .Y = 2, .Z = 5 });
    ClickButton(panel, QStringLiteral("worldVoxelApply"));
    REQUIRE(workspace.Document().GetHistory().GetCursor() == 3);
    ClickButton(panel, QStringLiteral("worldVoxelUndo"));
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 16, 2, 5) == 0);
    CHECK(getName() == QStringLiteral("Renamed"));
    ClickButton(panel, QStringLiteral("worldVoxelUndo"));
    CHECK(getName() == original);
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 15, 2, 5) == 1);
    RenderPanel* renderOrNull = workspace.findChild<RenderPanel*>();
    REQUIRE(renderOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([&]() { return renderOrNull->IsPresentingWorld(); }) == true);
    const auto checkPreview = [&]() {
        const RenderScene& scene = workspace.GetRenderPreview().Scene();
        REQUIRE(scene.Voxels.size() == 1);
        CHECK(scene.Voxels.first().Id == key);
        CHECK(scene.Voxels.first().Asset.Get() == panel.GetSession().GetPublishedAsset().Get());
        CHECK(scene.Voxels.first().Revision == panel.GetSession().GetPublishedRevision());
    };
    checkPreview();
    workspace.Undo();
    CHECK(workspace.Dirty() == false);
    CHECK(workspace.CanUndo() == false);
    checkPreview();
    ClickButton(panel, QStringLiteral("worldVoxelRedo"));
    CHECK(getName() == original);
    workspace.Redo();
    CHECK(getName() == QStringLiteral("Renamed"));
    workspace.Redo();
    CHECK(voxel::GetVoxelCell(panel.GetSession().GetWorkingGrid(), 16, 2, 5) == 1);
    REQUIRE(workspace.JumpToHistory(0) == true);
    CHECK(workspace.Dirty() == false);
    REQUIRE(workspace.JumpToHistory(3) == true);
    checkPreview();
    workspace.Undo();
    ChooseDecision(panel, QMessageBox::Discard);
    ClickButton(panel, QStringLiteral("worldVoxelClose"));
    REQUIRE(workspace.CanUndo() == true);
    CHECK(workspace.CanRedo() == false);
    workspace.Undo();
    CHECK(getName() == original);
    CHECK(workspace.CanUndo() == false);
}

TEST_CASE("Measure edit-to-visible p95 on Voxel Courtyard", "[.voxel-edit-trial]")
{
    if (HasRasterAdapter() == false)
    {
        SKIP("No GPU adapter on this host");
    }
    const QString scriptPath = qEnvironmentVariable("LUDUS_VOXEL_COURTYARD_SCRIPT");
    REQUIRE(scriptPath.isEmpty() == false);
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    const QString voxPath = project.filePath(QStringLiteral("courtyard.vox"));
    const QString luvoxPath = project.filePath(QStringLiteral("courtyard.luvox"));
    QProcess generator;
    generator.start(QStringLiteral("python3"), {scriptPath, voxPath});
    REQUIRE(generator.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    REQUIRE(generator.exitCode() == 0);

    QString error;
    constexpr uint32 COURTYARD_CELL_MICROMETRES = content::voxel_format::CELL_SIZE_UNITS_PER_METRE / 10;
    REQUIRE(VoxelEditSession::ImportSourceToAsset(voxPath, luvoxPath, COURTYARD_CELL_MICROMETRES, error) == true);
    QString entityKey;
    const QString worldPath = WriteVoxelWorld(project, QStringLiteral("courtyard.luvox"), entityKey);

    RendererWorkspace rendererWorkspace(ToolingPaths{});
    WorldWorkspace world;
    QString lastWorldStatus;
    QObject::connect(&world, &WorldWorkspace::StatusMessage, &world, [&](const QString& message, bool) {
        lastWorldStatus = message;
    });
    world.UseProjectGraph(rendererWorkspace);
    rendererWorkspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &rendererWorkspace, [&]() {
        rendererWorkspace.SetPreviewSource(&world.GetRenderPreview());
    });
    rendererWorkspace.EnableWorldRendering();
    rendererWorkspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(VIEW_WIDTH, VIEW_HEIGHT);
    world.show();
    REQUIRE(world.Open(worldPath) == true);
    world.ResumePreview();
    RenderGraphPreview* graphOrNull = rendererWorkspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    graphOrNull->SetDirectPresentation(false);

    const auto waitForCondition = [&](const auto& isReady) {
        QElapsedTimer timeout;
        timeout.start();
        while (timeout.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            rendererWorkspace.ServicePreview();
            if (isReady() == true)
            {
                return true;
            }
        }
        return false;
    };
    const auto waitForPresented = [&](uint64 minRevision) {
        return waitForCondition([&]() {
            return graphOrNull->GetPresentedRevision() > minRevision && graphOrNull->HasPendingWork() == false;
        });
    };
    const bool hasScene =
        waitForCondition([&]() { return world.GetRenderPreview().Scene().Voxels.isEmpty() == false; });
    INFO(lastWorldStatus.toStdString());
    INFO(rendererWorkspace.GetStatusText().toStdString());
    INFO(world.GetRenderPreview().Status().toStdString());
    REQUIRE(hasScene == true);
    REQUIRE(world.OpenVoxelEditor(entityKey, error) == true);
    WorldVoxelPanel* panelOrNull = world.GetVoxelPanelOrNull();
    REQUIRE(panelOrNull != nullptr);
    math::Aabb3 boundsWorld{};
    if (world.GetRenderPreview().Scene().TryGetBounds(entityKey, boundsWorld) == true)
    {
        static_cast<void>(world.GetRenderPreview().FrameBounds(boundsWorld));
    }
    const bool hasInitialFrame = waitForPresented(0);
    INFO(rendererWorkspace.GetStatusText().toStdString());
    INFO(rendererWorkspace.GetRenderProblem().toStdString());
    INFO(world.GetRenderPreview().Status().toStdString());
    INFO(graphOrNull->GetDisplayStatus().toStdString());
    REQUIRE(hasInitialFrame == true);

    constexpr int32 TRIAL_COUNT = 20;
    const voxel::VoxelGrid& initialGrid = panelOrNull->GetSession().GetPublishedGrid();
    uint32 targetZ = 0;
    uint32 targetY = initialGrid.SizeY - 1;
    bool hasTarget = false;
    for (uint32 y = initialGrid.SizeY; y > 0 && hasTarget == false; --y)
    {
        for (uint32 z = 0; z + (TRIAL_COUNT / 2) < initialGrid.SizeZ; ++z)
        {
            bool areAllEmpty = true;
            for (uint32 offset = 0; offset < (TRIAL_COUNT / 2); ++offset)
            {
                if (voxel::GetVoxelCell(initialGrid, 15, y - 1, z + offset) != 0)
                {
                    areAllEmpty = false;
                    break;
                }
            }
            if (areAllEmpty == true)
            {
                targetY = y - 1;
                targetZ = z;
                hasTarget = true;
                break;
            }
        }
    }
    REQUIRE(hasTarget == true);

    Array<float64> editToVisibleMs;
    Array<float64> cpuRebuildMs;
    REQUIRE(editToVisibleMs.TryEnsureCapacity(TRIAL_COUNT) == true);
    REQUIRE(cpuRebuildMs.TryEnsureCapacity(TRIAL_COUNT) == true);
    usize maxRebuilt = 0;
    for (int32 trial = 0; trial < TRIAL_COUNT; ++trial)
    {
        const uint64 previousPresented = graphOrNull->GetPresentedRevision();
        const bool isAdd = (trial % 2) == 0;
        const voxel::VoxelEditRequest request
        {
            .Operation = isAdd == true ? voxel::VoxelEditOperation::Add : voxel::VoxelEditOperation::Remove,
            .Box = voxel::VoxelCellBox::Single(15, targetY, targetZ + static_cast<uint32>(trial / 2)),
            .Material = 2,
        };
        QElapsedTimer totalTimer;
        totalTimer.start();
        QElapsedTimer cpuTimer;
        cpuTimer.start();
        const bool isApplied = panelOrNull->ApplyEdit(request, error, true);
        INFO(error.toStdString());
        REQUIRE(isApplied == true);
        REQUIRE(cpuRebuildMs.TryAdd(static_cast<float64>(cpuTimer.nsecsElapsed()) / 1.0e6) == true);
        maxRebuilt = std::max(maxRebuilt, panelOrNull->GetSession().GetLastReport().RebuiltChunkCount);
        const bool isPresented = waitForPresented(previousPresented);
        INFO(trial);
        INFO(lastWorldStatus.toStdString());
        INFO(panelOrNull->GetStatusText().toStdString());
        INFO(rendererWorkspace.GetStatusText().toStdString());
        INFO(rendererWorkspace.GetRenderProblem().toStdString());
        INFO(world.GetRenderPreview().Status().toStdString());
        INFO(graphOrNull->GetDisplayStatus().toStdString());
        INFO(graphOrNull->GetPresentedRevision());
        REQUIRE(isPresented == true);
        REQUIRE(editToVisibleMs.TryAdd(static_cast<float64>(totalTimer.nsecsElapsed()) / 1.0e6) == true);
    }
    REQUIRE(panelOrNull->GetSession().VerifyPublishedCacheMatchesCleanCook(error) == true);
    const float64 editP95 = ComputePercentile95(editToVisibleMs);
    const float64 cpuP95 = ComputePercentile95(cpuRebuildMs);
    const float64 editMedian = editToVisibleMs[editToVisibleMs.GetSize() / 2];
    const float64 cpuMedian = cpuRebuildMs[cpuRebuildMs.GetSize() / 2];
    WARN("Voxel Courtyard (128x48x128, 192 chunks) edit-to-visible median: "
         << editMedian << " ms, p95: " << editP95 << " ms | CPU rebuild median: " << cpuMedian << " ms, p95: " << cpuP95
         << " ms | max rebuilt chunks: " << maxRebuilt);
}
} // namespace ludus::editor::tests
