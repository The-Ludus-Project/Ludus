// One sculpt stroke across a terrain page boundary, through the World viewport (issue #1201, T4). The stroke must
// recook exactly the pages whose core or halo holds an edited sample, keep every other page's prepared revision, and
// agree with a full rebuild of the same recipe in heights, seam samples and normals. Cancel, undo and a superseded
// live preview must leave the correct last drawable view. The hidden timing case measures edit-to-first-visible-
// preview latency on the native World viewport. See docs/architecture/terrain.md#measure-a-seam-crossing-stroke.
//
// Thanks to Guillaume Marquerie, Álvaro Rodriguez, Daniel Garcia, Ricardo Marques and Josep Blat, who group edits into
// strokes and map each stroke's influence to a bounded spatial region before rebaking only that region: "Rooms: Sparse
// Baking Pipeline", pp. 32–45, Figs. 8–9 (https://xplorestaging.ieee.org/document/11615279/). Ludus applies the idea
// to cooked height pages and their one-sample halo dependencies.

#include "terrain_stream_route.h"
#include "viewport_fixture.h"

#include "entropy_fixture.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_cook.h"
#include "internal/world_terrain_stroke.h"
#include "internal/world_workspace.h"

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QList>
#include <QPushButton>
#include <QRectF>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QWindow>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
namespace terrain = content::terrain;
namespace math = foundation::math;
using foundation::float64;
using foundation::int32;
using foundation::int64;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

constexpr int32 TERRAIN_WAIT_MILLISECONDS = 15000;
/// Viewport frame used to map brush pixels in the Top axis view.
constexpr float64 FRAME_WIDTH_PIXELS = 800;
constexpr float64 FRAME_HEIGHT_PIXELS = 600;
/// Horizontal half-length of the stroke in pixels. The default terrain is framed about the page seam at local X = 0.
constexpr float64 STROKE_HALF_LENGTH_PIXELS = 40;
/// Vertical offset from the frame centre, so the stroke runs inside page rows rather than along a row seam.
constexpr float64 STROKE_ROW_OFFSET_PIXELS = 12;
/// Brush radius in metres: small against an eight-metre page, so most pages lie outside the dependency closure.
constexpr float64 STROKE_RADIUS_METRES = 1;
/// Raise / Lower offset in metres.
constexpr float64 STROKE_OFFSET_METRES = 2;
/// Inspection revisions are one-based; the first stroke publishes the second.
constexpr uint64 FIRST_STROKE_REVISION = TERRAIN_INSPECTION_REVISION + 1;
/// Pages of the default terrain: 32 cells per side in pages of eight cells.
constexpr qsizetype DEFAULT_TERRAIN_PAGES = 16;
/// Smallest cosine between a normal from decoded page codes and the viewport's binary32 normal. Each decoded height
/// lies within half a quantum (1/1024 m) of its source, so a central difference over two metres moves the slope by
/// at most one quantum / 2 m, about 4.9e-4 rad; 1 - cos of that is about 1.2e-7. The bound leaves room for binary32.
constexpr float64 MINIMUM_NORMAL_COSINE = 1 - 1e-6;
/// Radius of the brush whose ring is measured, wide enough to cross the hills of the default terrain.
constexpr float64 RING_RADIUS_METRES = 5;
/// Relief that gives the default terrain slopes a brush ring must follow.
constexpr float64 RING_RELIEF_METRES = 6;
/// Reading a ring point back by clicking it is this exact: the 32-bit pick ray steps by up to 7 cm on the ground at the
/// default view's distance and grazing angle. A level ring misses by 2.8 m.
constexpr float64 RING_TOLERANCE_METRES = 0.15;

/// Normals of a decoded height field and the samples that have one.
struct FieldNormals final
{
    QList<math::Vector3d> NormalsTerrain;
    QList<bool> HasNormal;
};

[[nodiscard]] QJsonObject GetTerrainRecipe(const WorldDocument& world, const QString& key)
{
    return world.Entity(key).value(QStringLiteral("components")).toObject().value(GetTerrainComponentId()).toObject();
}

/// Central-difference normal from the four neighbours of a sample, in binary64 like the cooked codec.
/// The four grid neighbours of a sample, in metres: -X, +X, -Z and +Z.
struct NeighbourHeights final
{
    float64 LeftMetres = 0;
    float64 RightMetres = 0;
    float64 BackMetres = 0;
    float64 FrontMetres = 0;
};

[[nodiscard]] math::Vector3d ComputeCentralNormal(float64 spacingMetres, const NeighbourHeights& neighbours)
{
    const math::Vector3d tangentX{2 * spacingMetres, neighbours.RightMetres - neighbours.LeftMetres, 0};
    const math::Vector3d tangentZ{0, neighbours.FrontMetres - neighbours.BackMetres, 2 * spacingMetres};
    const math::Vector3d normal = math::Cross(tangentZ, tangentX);
    return normal * (1 / math::Length(normal));
}

[[nodiscard]] bool IsInteriorSample(const terrain::TerrainFieldGrid& grid, int64 column, int64 row)
{
    return column > 0 && row > 0 && column + 1 < static_cast<int64>(grid.Columns) &&
           row + 1 < static_cast<int64>(grid.Rows);
}

[[nodiscard]] terrain::TerrainManifest ReadManifest(const TerrainCookedInspection& inspection)
{
    terrain::TerrainManifest manifest;
    REQUIRE(terrain::TryReadTerrainManifest(inspection.Revision.GetManifestBytes(), manifest) ==
            terrain::TerrainCookStatus::Success);
    return manifest;
}

[[nodiscard]] QList<terrain::TerrainPageRecord> CopyPageRecords(const TerrainCookedInspection& inspection)
{
    const terrain::TerrainManifest manifest = ReadManifest(inspection);
    QList<terrain::TerrainPageRecord> records;
    for (const terrain::TerrainPageRecord& record : manifest.GetPageRecords())
    {
        records.append(record);
    }
    return records;
}

/// Normals at every interior sample, each computed from one page's own bytes: its core and one-sample halo. A seam
/// sample lies in the core of every page that shares it; each page must give the same normal there.
[[nodiscard]] FieldNormals ComputePageNormals(const TerrainCookedInspection& inspection)
{
    const terrain::TerrainManifest manifest = ReadManifest(inspection);
    const terrain::TerrainRevisionLayout& layout = manifest.GetLayout();
    const terrain::TerrainFieldGrid& grid = inspection.Grid;
    const foundation::BorrowedView<const foundation::uint8> pack = inspection.Revision.GetPagePackBytes();
    const qsizetype sampleCount = static_cast<qsizetype>(grid.Columns) * grid.Rows;
    FieldNormals normals;
    normals.NormalsTerrain.resize(sampleCount);
    normals.HasNormal.fill(false, sampleCount);
    const int32 cells = static_cast<int32>(layout.CellsPerPage);
    for (usize page = 0; page < manifest.GetPageRecords().GetSize(); ++page)
    {
        const terrain::TerrainPageRecord& record = manifest.GetPageRecords()[page];
        REQUIRE(pack.GetDataOrNull() != nullptr);
        REQUIRE(record.ByteOffset + record.ByteSize <= pack.GetSize());
        terrain::TerrainPage decoded;
        REQUIRE(terrain::TryReadTerrainPage(manifest,
                                            page,
                                            {pack.GetDataOrNull() + record.ByteOffset, record.ByteSize},
                                            decoded) == terrain::TerrainCookStatus::Success);
        const auto readHeight = [&decoded](int32 column, int32 row) {
            float64 height = 0;
            REQUIRE(terrain::TryGetTerrainPageHeight(decoded, column, row, height) ==
                    terrain::TerrainCookStatus::Success);
            return height;
        };
        for (int32 row = 0; row <= cells; ++row)
        {
            for (int32 column = 0; column <= cells; ++column)
            {
                const int64 globalColumn = ((record.Address.X - layout.FirstPage.X) * cells) + column;
                const int64 globalRow = ((record.Address.Z - layout.FirstPage.Z) * cells) + row;
                if (IsInteriorSample(grid, globalColumn, globalRow) == false)
                {
                    continue;
                }
                const NeighbourHeights neighbours
                {
                    .LeftMetres = readHeight(column - 1, row),
                    .RightMetres = readHeight(column + 1, row),
                    .BackMetres = readHeight(column, row - 1),
                    .FrontMetres = readHeight(column, row + 1),
                };
                const math::Vector3d normal =
                    ComputeCentralNormal(static_cast<float64>(layout.SpacingMetres), neighbours);
                const qsizetype sample = static_cast<qsizetype>((globalRow * grid.Columns) + globalColumn);
                if (normals.HasNormal[sample] == true)
                {
                    INFO("Seam sample " << globalColumn << ", " << globalRow << " of page " << page);
                    CHECK(normals.NormalsTerrain[sample] == normal);
                }
                normals.NormalsTerrain[sample] = normal;
                normals.HasNormal[sample] = true;
            }
        }
    }
    return normals;
}

/// Normals at every interior sample of a full rebuild's decoded heights.
[[nodiscard]] FieldNormals ComputeFieldNormals(const TerrainCookedInspection& inspection)
{
    const terrain::TerrainFieldGrid& grid = inspection.Grid;
    const qsizetype sampleCount = static_cast<qsizetype>(grid.Columns) * grid.Rows;
    FieldNormals normals;
    normals.NormalsTerrain.resize(sampleCount);
    normals.HasNormal.fill(false, sampleCount);
    const auto heightAt = [&inspection, &grid](int64 column, int64 row) {
        return inspection.HeightsMetres[static_cast<qsizetype>((row * grid.Columns) + column)];
    };
    for (int64 row = 0; row < grid.Rows; ++row)
    {
        for (int64 column = 0; column < grid.Columns; ++column)
        {
            if (IsInteriorSample(grid, column, row) == false)
            {
                continue;
            }
            const qsizetype sample = static_cast<qsizetype>((row * grid.Columns) + column);
            const NeighbourHeights neighbours
            {
                .LeftMetres = heightAt(column - 1, row),
                .RightMetres = heightAt(column + 1, row),
                .BackMetres = heightAt(column, row - 1),
                .FrontMetres = heightAt(column, row + 1),
            };
            normals.NormalsTerrain[sample] =
                ComputeCentralNormal(static_cast<float64>(grid.SpacingXMetres), neighbours);
            normals.HasNormal[sample] = true;
        }
    }
    return normals;
}

/// The pages a height edit invalidates: those whose core or halo holds a changed finest sample.
[[nodiscard]] QList<uint32> CollectDependencyClosure(const TerrainCookedInspection& inspection,
                                                     const QList<foundation::float32>& previousHeightsMetres)
{
    const terrain::TerrainFieldGrid& grid = inspection.Grid;
    REQUIRE(previousHeightsMetres.size() == inspection.SourceHeightsMetres.size());
    terrain::TerrainSampleRegion region;
    region.Minimum = {grid.Columns, grid.Rows};
    bool hasChange = false;
    for (int64 row = 0; row < grid.Rows; ++row)
    {
        for (int64 column = 0; column < grid.Columns; ++column)
        {
            const qsizetype sample = static_cast<qsizetype>((row * grid.Columns) + column);
            if (previousHeightsMetres[sample] != inspection.SourceHeightsMetres[sample])
            {
                hasChange = true;
                region.Minimum.X = math::Min(region.Minimum.X, column);
                region.Minimum.Z = math::Min(region.Minimum.Z, row);
                region.Maximum.X = math::Max(region.Maximum.X, column);
                region.Maximum.Z = math::Max(region.Maximum.Z, row);
            }
        }
    }
    REQUIRE(hasChange == true);
    const int64 cells = inspection.Layout.CellsPerPage;
    INFO("Edited samples " << region.Minimum.X << ", " << region.Minimum.Z << " through " << region.Maximum.X << ", "
                           << region.Maximum.Z);
    // The edited samples straddle a page edge, so the stroke crosses a tile boundary.
    CHECK(((region.Minimum.X / cells) != (region.Maximum.X / cells) ||
           (region.Minimum.Z / cells) != (region.Maximum.Z / cells)));
    QList<uint32> pages(static_cast<qsizetype>(inspection.Layout.PagesX) * inspection.Layout.PagesZ);
    usize count = 0;
    REQUIRE(terrain::TryCollectTerrainEditPages(inspection.Layout,
                                                region,
                                                {pages.data(), static_cast<usize>(pages.size())},
                                                count) == terrain::TerrainCookStatus::Success);
    pages.resize(static_cast<qsizetype>(count));
    return pages;
}

/// Check one recook: exactly the closure was rebuilt at the new revision, every other page kept its prepared record,
/// and every page payload equals a full rebuild of the same recipe.
void CheckRecook(const TerrainCookedInspection& inspection,
                 const QList<terrain::TerrainPageRecord>& previousRecords,
                 const QList<uint32>& closure,
                 const QJsonObject& recipe)
{
    const QList<terrain::TerrainPageRecord> records = CopyPageRecords(inspection);
    REQUIRE(records.size() == previousRecords.size());
    CHECK(inspection.Summary.RecookedPages == static_cast<usize>(closure.size()));
    CHECK(inspection.Summary.ReusedPages == static_cast<usize>(records.size() - closure.size()));
    TerrainCookedInspection full;
    QString error;
    REQUIRE(CookTerrainForInspection(recipe, full, error) == true);
    const QList<terrain::TerrainPageRecord> fullRecords = CopyPageRecords(full);
    for (qsizetype page = 0; page < records.size(); ++page)
    {
        INFO("Page " << page);
        if (closure.contains(static_cast<uint32>(page)) == true)
        {
            CHECK(records[page].ContentRevision == inspection.Layout.Revision);
        }
        else
        {
            CHECK(records[page].ContentRevision == previousRecords[page].ContentRevision);
            CHECK(records[page].PayloadDigest == previousRecords[page].PayloadDigest);
        }
        // The payload holds the page core and its halo, so equal digests mean equal seam samples.
        CHECK(records[page].PayloadDigest == fullRecords[page].PayloadDigest);
    }
    CHECK(inspection.HeightsMetres == full.HeightsMetres);
    CHECK(inspection.SourceHeightsMetres == full.SourceHeightsMetres);
    CHECK(inspection.BorderLinesMesh == full.BorderLinesMesh);
    const FieldNormals pageNormals = ComputePageNormals(inspection);
    const FieldNormals fullNormals = ComputeFieldNormals(full);
    CHECK(pageNormals.HasNormal == fullNormals.HasNormal);
    CHECK(pageNormals.NormalsTerrain == fullNormals.NormalsTerrain);
}

/// Check that the viewport shows a full rebuild of the recipe, and that its normals agree with the cooked pages
/// within the codec's slope bound.
void CheckViewportMesh(const RenderPreview& preview,
                       const QJsonObject& recipe,
                       const TerrainCookedInspection& inspection)
{
    const RenderScene& scene = preview.Scene();
    REQUIRE(scene.Objects.size() == 1);
    const PreviewMesh& shown = scene.Meshes[scene.Objects.first().Mesh];
    PreviewMesh rebuilt;
    QString error;
    REQUIRE(BuildTerrainMesh(recipe, rebuilt, error) == true);
    CHECK(shown.Positions == rebuilt.Positions);
    CHECK(shown.Normals == rebuilt.Normals);
    const FieldNormals pageNormals = ComputePageNormals(inspection);
    REQUIRE(shown.Normals.size() == pageNormals.NormalsTerrain.size());
    float64 smallestCosine = 1;
    for (qsizetype sample = 0; sample < shown.Normals.size(); ++sample)
    {
        if (pageNormals.HasNormal[sample] == true)
        {
            const math::Vector3 normal = shown.Normals[sample];
            const math::Vector3d shownNormal{static_cast<float64>(normal.X),
                                             static_cast<float64>(normal.Y),
                                             static_cast<float64>(normal.Z)};
            smallestCosine = math::Min(smallestCosine, math::Dot(shownNormal, pageNormals.NormalsTerrain[sample]));
        }
    }
    CHECK(smallestCosine >= MINIMUM_NORMAL_COSINE);
}

/// Wait for Show cooked pages to describe the given inspection revision.
[[nodiscard]] const TerrainCookedInspection* WaitForInspection(const WorldWorkspace& workspace, uint64 revision)
{
    const bool isReady = QTest::qWaitFor(
        [&workspace, revision]() {
            const TerrainCookedInspection* inspectionOrNull = workspace.GetTerrainCookedInspectionOrNull();
            return inspectionOrNull != nullptr && inspectionOrNull->Layout.Revision == revision;
        },
        TERRAIN_WAIT_MILLISECONDS);
    REQUIRE(isReady == true);
    return workspace.GetTerrainCookedInspectionOrNull();
}

/// The Terrain panel controls a stroke needs.
struct TerrainPanelControls final
{
    QPushButton* CommitOrNull = nullptr;
    QPushButton* RefreshOrNull = nullptr;
    QCheckBox* CookedPagesOrNull = nullptr;
    QComboBox* BrushOrNull = nullptr;
    QDoubleSpinBox* RadiusOrNull = nullptr;
    QDoubleSpinBox* DeltaOrNull = nullptr;
};

[[nodiscard]] TerrainPanelControls FindTerrainPanelControls(const WorldWorkspace& workspace)
{
    const QWidget* panelOrNull = workspace.findChild<QWidget*>(QStringLiteral("worldTerrainPanel"));
    REQUIRE(panelOrNull != nullptr);
    TerrainPanelControls controls;
    controls.CommitOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainCommit"));
    controls.RefreshOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainRefresh"));
    controls.CookedPagesOrNull = panelOrNull->findChild<QCheckBox*>(QStringLiteral("worldTerrainCookedPages"));
    controls.BrushOrNull = panelOrNull->findChild<QComboBox*>(QStringLiteral("worldTerrainSculptBrush"));
    controls.RadiusOrNull = panelOrNull->findChild<QDoubleSpinBox*>(QStringLiteral("worldTerrainBrushRadius"));
    controls.DeltaOrNull = panelOrNull->findChild<QDoubleSpinBox*>(QStringLiteral("worldTerrainBrushDelta"));
    REQUIRE(controls.CommitOrNull != nullptr);
    REQUIRE(controls.RefreshOrNull != nullptr);
    REQUIRE(controls.CookedPagesOrNull != nullptr);
    REQUIRE(controls.BrushOrNull != nullptr);
    REQUIRE(controls.RadiusOrNull != nullptr);
    REQUIRE(controls.DeltaOrNull != nullptr);
    return controls;
}

/// Select the Raise / Lower brush with the measured radius and offset.
void SelectRaiseLower(const TerrainPanelControls& controls)
{
    controls.BrushOrNull->setCurrentIndex(controls.BrushOrNull->findData(static_cast<int32>(TerrainBrush::RaiseLower)));
    controls.RadiusOrNull->setValue(STROKE_RADIUS_METRES);
    controls.DeltaOrNull->setValue(STROKE_OFFSET_METRES);
}

[[nodiscard]] qsizetype CountSculptStrokes(const WorldWorkspace& workspace, const QString& key)
{
    return GetTerrainRecipe(workspace.Document(), key).value(QStringLiteral("sculptStrokes")).toArray().size();
}
} // namespace

TEST_CASE("A seam-crossing stroke through the World viewport recooks only its page closure",
          "[editor][world][terrain][terrain-layers][terrain-stream]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    WorldWorkspace workspace;
    workspace.SetEntropySource(tests::MakeFixedEntropySource());
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("terrain.world.json"))) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    workspace.show();
    RenderPanel* renderOrNull = workspace.findChild<RenderPanel*>();
    REQUIRE(renderOrNull != nullptr);
    RenderPreview& preview = renderOrNull->Preview();
    PreviewViewport& viewport = renderOrNull->GetViewport();
    const TerrainPanelControls controls = FindTerrainPanelControls(workspace);

    // The default terrain: 32 cells per side, cooked into 4 × 4 pages of eight cells.
    viewport.GetAddTerrainAction().trigger();
    REQUIRE(QTest::qWaitFor([&controls]() { return controls.CommitOrNull->isEnabled(); }, TERRAIN_WAIT_MILLISECONDS));
    REQUIRE(preview.Scene().Objects.size() == 1);
    const QString key = preview.Scene().Objects.first().Id;
    controls.CommitOrNull->click();
    REQUIRE(workspace.SelectEntity(key) == true);
    viewport.GetEditTerrainAction().trigger();
    REQUIRE(QTest::qWaitFor([&controls]() { return controls.BrushOrNull->isEnabled(); }, TERRAIN_WAIT_MILLISECONDS));
    controls.CookedPagesOrNull->setChecked(true);
    const TerrainCookedInspection* initialOrNull = WaitForInspection(workspace, TERRAIN_INSPECTION_REVISION);
    REQUIRE(static_cast<qsizetype>(initialOrNull->Layout.PagesX) * initialOrNull->Layout.PagesZ ==
            DEFAULT_TERRAIN_PAGES);
    const QList<foundation::float32> initialHeights = initialOrNull->SourceHeightsMetres;
    const QList<terrain::TerrainPageRecord> initialRecords = CopyPageRecords(*initialOrNull);
    const QJsonObject initialRecipe = GetTerrainRecipe(workspace.Document(), key);
    TerrainCookedInspection original;
    QString cookError;
    REQUIRE(CookTerrainForInspection(initialRecipe, original, cookError) == true);
    const QJsonObject initialWorld = workspace.Document().Draft();
    const RenderScene initialScene = preview.Scene();

    SelectRaiseLower(controls);
    ViewportObjectInteraction& interaction = viewport.GetObjectInteraction();
    interaction.SetActive(true);
    interaction.SetTool(ViewportObjectInteraction::Tool::Select);
    preview.SetAxisView(EditorAxisView::Top);
    const QRectF framePixel(0, 0, FRAME_WIDTH_PIXELS, FRAME_HEIGHT_PIXELS);
    const QPointF startPixel = framePixel.center() + QPointF(-STROKE_HALF_LENGTH_PIXELS, STROKE_ROW_OFFSET_PIXELS);
    const QPointF middlePixel = framePixel.center() + QPointF(0, STROKE_ROW_OFFSET_PIXELS);
    const QPointF endPixel = framePixel.center() + QPointF(STROKE_HALF_LENGTH_PIXELS, STROKE_ROW_OFFSET_PIXELS);

    // Cancel: the live preview reshapes the viewport, then cancelling restores the committed view and pages.
    REQUIRE(interaction.Press(startPixel, framePixel) == true);
    REQUIRE(interaction.Move(endPixel, false) == true);
    REQUIRE(QTest::qWaitFor([&preview, &initialScene]() { return preview.Scene().Identity != initialScene.Identity; },
                            TERRAIN_WAIT_MILLISECONDS));
    CHECK(preview.Scene().Meshes[initialScene.Objects.first().Mesh].Positions !=
          initialScene.Meshes[initialScene.Objects.first().Mesh].Positions);
    interaction.Cancel();
    CHECK(preview.Scene().Identity == initialScene.Identity);
    CHECK(workspace.Document().Draft() == initialWorld);
    REQUIRE(workspace.GetTerrainCookedInspectionOrNull() != nullptr);
    CHECK(workspace.GetTerrainCookedInspectionOrNull()->Layout.Revision == TERRAIN_INSPECTION_REVISION);

    // A drag whose second point supersedes the first live preview commits one stroke with every point.
    REQUIRE(interaction.Press(startPixel, framePixel) == true);
    REQUIRE(interaction.Move(middlePixel, false) == true);
    REQUIRE(interaction.Move(endPixel, false) == true);
    QElapsedTimer publication;
    publication.start();
    REQUIRE(interaction.Release() == true);
    REQUIRE(QTest::qWaitFor([&workspace, &key]() { return CountSculptStrokes(workspace, key) == 1; },
                            TERRAIN_WAIT_MILLISECONDS));
    const QJsonObject strokedRecipe = GetTerrainRecipe(workspace.Document(), key);
    const QJsonArray strokePoints = strokedRecipe.value(QStringLiteral("sculptStrokes"))
                                        .toArray()
                                        .first()
                                        .toObject()
                                        .value(QStringLiteral("points"))
                                        .toArray();
    INFO("Stroke points " << QJsonDocument(strokePoints).toJson(QJsonDocument::Compact).toStdString());
    CHECK(strokePoints.size() >= 2);
    const TerrainCookedInspection* strokedOrNull = WaitForInspection(workspace, FIRST_STROKE_REVISION);
    const uint64 publicationNanoseconds = static_cast<uint64>(publication.nsecsElapsed());
    gameplay::terrain::testing::ReturnTrace trace;
    REQUIRE(gameplay::terrain::testing::TryReturnToBorder(original.Revision, strokedOrNull->Revision, trace) == true);
    CAPTURE(publicationNanoseconds,
            original.CookNanoseconds,
            strokedOrNull->CookNanoseconds,
            trace.Replacement.IoNanoseconds,
            trace.Replacement.Work.DecodeNanoseconds,
            trace.Replacement.Work.CollisionNanoseconds,
            trace.Replacement.Work.Retired,
            trace.Cold.IoNanoseconds,
            trace.Cold.Work.DecodeNanoseconds,
            trace.Cold.TotalNanoseconds,
            trace.Warm.TotalNanoseconds);
    CHECK(trace.Cold.Work.Reads == 2);
    CHECK(trace.Warm.Work.Reads == 0);
    const QList<uint32> closure = CollectDependencyClosure(*strokedOrNull, initialHeights);
    INFO("Closure of " << closure.size() << " pages");
    CHECK(closure.size() >= 2);
    CHECK(closure.size() < DEFAULT_TERRAIN_PAGES);
    CheckRecook(*strokedOrNull, initialRecords, closure, strokedRecipe);
    CheckViewportMesh(preview, strokedRecipe, *strokedOrNull);
    const QList<foundation::float32> strokedHeights = strokedOrNull->SourceHeightsMetres;
    const QList<terrain::TerrainPageRecord> strokedRecords = CopyPageRecords(*strokedOrNull);
    const QJsonObject strokedWorld = workspace.Document().Draft();

    // Undo restores the previous surface. Refresh Draft re-reads the World and recooks the same closure.
    workspace.Undo();
    CHECK(workspace.Document().Draft() == initialWorld);
    controls.RefreshOrNull->click();
    const TerrainCookedInspection* undoneOrNull = WaitForInspection(workspace, FIRST_STROKE_REVISION + 1);
    CHECK(undoneOrNull->SourceHeightsMetres == initialHeights);
    CHECK(CollectDependencyClosure(*undoneOrNull, strokedHeights) == closure);
    CheckRecook(*undoneOrNull, strokedRecords, closure, initialRecipe);
    REQUIRE(QTest::qWaitFor(
        [&preview, &initialScene]() {
            return preview.Scene().Meshes[preview.Scene().Objects.first().Mesh].Positions ==
                   initialScene.Meshes[initialScene.Objects.first().Mesh].Positions;
        },
        TERRAIN_WAIT_MILLISECONDS));
    CheckViewportMesh(preview, initialRecipe, *undoneOrNull);
    const QList<terrain::TerrainPageRecord> undoneRecords = CopyPageRecords(*undoneOrNull);
    for (qsizetype page = 0; page < undoneRecords.size(); ++page)
    {
        INFO("Page " << page);
        CHECK(undoneRecords[page].PayloadDigest == initialRecords[page].PayloadDigest);
    }

    // Redo publishes the stroke again.
    workspace.Redo();
    CHECK(workspace.Document().Draft() == strokedWorld);
    controls.RefreshOrNull->click();
    const TerrainCookedInspection* redoneOrNull = WaitForInspection(workspace, FIRST_STROKE_REVISION + 2);
    CHECK(redoneOrNull->SourceHeightsMetres == strokedHeights);
    CheckRecook(*redoneOrNull, undoneRecords, closure, strokedRecipe);
    REQUIRE(QTest::qWaitFor(
        [&preview, &strokedRecipe]() {
            PreviewMesh rebuilt;
            QString error;
            return BuildTerrainMesh(strokedRecipe, rebuilt, error) == true &&
                   preview.Scene().Meshes[preview.Scene().Objects.first().Mesh].Positions == rebuilt.Positions;
        },
        TERRAIN_WAIT_MILLISECONDS));
    CheckViewportMesh(preview, strokedRecipe, *redoneOrNull);
}

TEST_CASE("The terrain brush ring marks the ground at its radius on slopes", "[editor][world][terrain][terrain-brush]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    WorldWorkspace workspace;
    workspace.SetEntropySource(tests::MakeFixedEntropySource());
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("terrain.world.json"))) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    workspace.show();
    RenderPanel* renderOrNull = workspace.findChild<RenderPanel*>();
    REQUIRE(renderOrNull != nullptr);
    PreviewViewport& viewport = renderOrNull->GetViewport();
    const TerrainPanelControls controls = FindTerrainPanelControls(workspace);
    QLineEdit* reliefOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldTerrainField:relief"));
    REQUIRE(reliefOrNull != nullptr);
    viewport.GetAddTerrainAction().trigger();
    REQUIRE(QTest::qWaitFor([&controls]() { return controls.CommitOrNull->isEnabled(); }, TERRAIN_WAIT_MILLISECONDS));
    reliefOrNull->setText(QString::number(RING_RELIEF_METRES));
    REQUIRE(QTest::qWaitFor([&controls]() { return controls.CommitOrNull->isEnabled(); }, TERRAIN_WAIT_MILLISECONDS));
    const QString key = renderOrNull->Preview().Scene().Objects.first().Id;
    controls.CommitOrNull->click();
    REQUIRE(workspace.SelectEntity(key) == true);

    // Drive the brush itself, with the default perspective camera that looks down at the terrain at an angle.
    ViewportObjectInteraction& interaction = viewport.GetObjectInteraction();
    interaction.SetActive(true);
    interaction.ClearPresentedView();
    interaction.SetTerrainBrush(key, static_cast<foundation::float32>(RING_RADIUS_METRES), true, false, true);
    QSignalSpy picks(&interaction, &ViewportObjectInteraction::TerrainPointPicked);
    const QRectF framePixel(0, 0, FRAME_WIDTH_PIXELS, FRAME_HEIGHT_PIXELS);
    const auto pickGround = [&](QPointF positionPixel) -> math::Vector3 {
        picks.clear();
        interaction.SetTerrainBrush(key, static_cast<foundation::float32>(RING_RADIUS_METRES), true, false, true);
        REQUIRE(interaction.Press(positionPixel, framePixel) == true);
        REQUIRE(picks.size() == 1);
        return picks.first().first().value<math::Vector3>();
    };
    const math::Vector3 centreMesh = pickGround(framePixel.center());
    ViewportObjectOverlay overlay;
    interaction.SetTerrainBrush(key, static_cast<foundation::float32>(RING_RADIUS_METRES), true, false, true);
    REQUIRE(interaction.Hover(framePixel.center(), framePixel) == true);
    interaction.BuildOverlay(framePixel, overlay);
    REQUIRE(overlay.HandleStrokes.IsEmpty() == false);
    REQUIRE(overlay.HandleStrokes.GetSize() <= ViewportObjectOverlay::MAX_HANDLE_STROKES);
    float64 largestErrorMetres = 0;
    float64 lowestMetres = static_cast<float64>(centreMesh.Y);
    float64 highestMetres = lowestMetres;
    for (const ViewportHandleStroke& stroke : overlay.HandleStrokes)
    {
        const math::Vector3 groundMesh = pickGround(stroke.LinePixel.p1());
        const math::Vector2 offsetMesh{groundMesh.X - centreMesh.X, groundMesh.Z - centreMesh.Z};
        largestErrorMetres = math::Max(largestErrorMetres,
                                       math::Abs(static_cast<float64>(math::Length(offsetMesh)) - RING_RADIUS_METRES));
        lowestMetres = math::Min(lowestMetres, static_cast<float64>(groundMesh.Y));
        highestMetres = math::Max(highestMetres, static_cast<float64>(groundMesh.Y));
    }
    CAPTURE(largestErrorMetres, lowestMetres, highestMetres);
    // The fixture must slope, or a level ring would pass too.
    CHECK(highestMetres - lowestMetres > 1);
    CHECK(largestErrorMetres <= RING_TOLERANCE_METRES);
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
namespace
{
/// Deadline for a World's first native graph frame, which prepares the project graph's pipelines cold.
constexpr int32 TERRAIN_COLD_GRAPH_WAIT_MILLISECONDS = 60000;
/// Strokes per run; the first may include cold pipeline and allocation work.
constexpr int32 TIMED_STROKES = 8;
/// How long the World must stay idle, with an unchanged scene and no new frame, before the next stroke starts.
constexpr int32 QUIET_MILLISECONDS = 250;
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1e6;

/// Visible windows that the platform reports exposed. The native viewport paints only an exposed window, so 0 means
/// a covered window, a locked screen or another Space is holding frames back, not the editor.
[[nodiscard]] int32 CountExposedWindows()
{
    int32 exposed = 0;
    for (const QWindow* window : QGuiApplication::allWindows())
    {
        exposed += window->isVisible() == true && window->isExposed() == true ? 1 : 0;
    }
    return exposed;
}

/// Process events and service the project graph until the predicate holds, without Qt's 10 ms wait granularity.
template <typename Predicate>
[[nodiscard]] bool ServiceUntil(RendererWorkspace& inoutRenderer, Predicate predicate, int32 timeoutMilliseconds)
{
    QElapsedTimer deadline;
    deadline.start();
    while (deadline.elapsed() < timeoutMilliseconds)
    {
        inoutRenderer.ServicePreview();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (predicate() == true)
        {
            return true;
        }
        QTest::qSleep(1);
    }
    return predicate();
}

[[nodiscard]] float64 GetMilliseconds(const QElapsedTimer& timer)
{
    return static_cast<float64>(timer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
}
} // namespace

TEST_CASE("Seam-crossing terrain stroke latency on the native World viewport",
          "[editor][world][terrain][.terrain-stroke-timing]")
{
#    if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#    endif
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("Requires a native rendered World viewport.");
    }
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    RendererWorkspace renderer({});
    WorldWorkspace world;
    world.UseProjectGraph(renderer);
    renderer.SetPreviewSource(&world.GetRenderPreview());
    renderer.EnableWorldRendering();
    renderer.SetProject(root, 1);
    world.SetProject(root, 1);
    world.resize(1000, 700);
    world.show();
    world.raise();
    world.activateWindow();
    REQUIRE(world.Create(QDir(root).filePath(QStringLiteral("terrain.world.json"))) == true);
    RenderPanel* renderOrNull = world.findChild<RenderPanel*>();
    REQUIRE(renderOrNull != nullptr);
    PreviewViewport& viewport = renderOrNull->GetViewport();
    // The native viewport paints only an exposed window: a covered window, a locked screen or another Space holds
    // every taken frame unpainted, which reads as a stalled preview rather than a slow one.
    INFO("The World window must stay on screen and uncovered while the strokes run.");
    REQUIRE(QTest::qWaitForWindowExposed(&world) == true);
    const TerrainPanelControls controls = FindTerrainPanelControls(world);
    viewport.GetAddTerrainAction().trigger();
    REQUIRE(ServiceUntil(
        renderer,
        [&controls, &viewport]() {
            return controls.CommitOrNull->isEnabled() == true && viewport.PresentedFrames() > 0;
        },
        TERRAIN_COLD_GRAPH_WAIT_MILLISECONDS));
    const QString key = world.GetRenderPreview().Scene().Objects.first().Id;
    controls.CommitOrNull->click();
    REQUIRE(world.SelectEntity(key) == true);
    viewport.GetEditTerrainAction().trigger();
    REQUIRE(
        ServiceUntil(renderer, [&controls]() { return controls.BrushOrNull->isEnabled(); }, TERRAIN_WAIT_MILLISECONDS));
    controls.CookedPagesOrNull->setChecked(true);
    REQUIRE(ServiceUntil(
        renderer,
        [&world]() { return world.GetTerrainCookedInspectionOrNull() != nullptr; },
        TERRAIN_WAIT_MILLISECONDS));
    SelectRaiseLower(controls);
    ViewportObjectInteraction& interaction = viewport.GetObjectInteraction();
    interaction.SetActive(true);
    interaction.SetTool(ViewportObjectInteraction::Tool::Select);
    // The Top view keeps the current pivot and visible height, so frame the terrain first.
    QPushButton* frameOrNull = world.findChild<QPushButton*>(QStringLiteral("worldTerrainFrame"));
    REQUIRE(frameOrNull != nullptr);
    REQUIRE(frameOrNull->isEnabled() == true);
    frameOrNull->click();
    renderOrNull->Preview().SetAxisView(EditorAxisView::Top);
    const QRectF framePixel(0, 0, FRAME_WIDTH_PIXELS, FRAME_HEIGHT_PIXELS);

    QString table = QStringLiteral("stroke | X from (m) | X to (m) | edit to first presented live preview (ms) | "
                                   "release to committed stroke presented (ms) | pages rebuilt | pages reused\n");
    for (int32 stroke = 0; stroke < TIMED_STROKES; ++stroke)
    {
        // Alternate the sign so the terrain returns toward its start and every stroke changes heights.
        controls.DeltaOrNull->setValue(stroke % 2 == 0 ? STROKE_OFFSET_METRES : -STROKE_OFFSET_METRES);
        // The brush edits only while the World is idle; a committed stroke briefly rebuilds the World scene. The
        // native camera can still settle after framing, and a press that misses the terrain does nothing, so press
        // until the brush starts a stroke.
        const QPointF startPixel = framePixel.center() + QPointF(-STROKE_HALF_LENGTH_PIXELS, STROKE_ROW_OFFSET_PIXELS);
        const QPointF endPixel = framePixel.center() + QPointF(STROKE_HALF_LENGTH_PIXELS, STROKE_ROW_OFFSET_PIXELS);
        // Let the previous stroke's World refresh finish: its scene rebuild resets viewport gestures.
        QByteArray quietIdentity;
        uint64 quietFrames = 0;
        QElapsedTimer quiet;
        quiet.start();
        const bool isQuiet = ServiceUntil(
            renderer,
            [&]() {
                if (world.CanSave() == false || world.GetRenderPreview().Scene().Identity != quietIdentity ||
                    viewport.PresentedFrames() != quietFrames)
                {
                    quietIdentity = world.GetRenderPreview().Scene().Identity;
                    quietFrames = viewport.PresentedFrames();
                    quiet.start();
                    return false;
                }
                return quiet.elapsed() >= QUIET_MILLISECONDS;
            },
            TERRAIN_WAIT_MILLISECONDS);
        REQUIRE(isQuiet == true);
        QElapsedTimer live;
        QByteArray before;
        const bool isPressed = ServiceUntil(
            renderer,
            [&]() {
                if (world.CanSave() == false)
                {
                    return false;
                }
                before = world.GetRenderPreview().Scene().Identity;
                live.start();
                if (interaction.Press(startPixel, framePixel) == false)
                {
                    return false;
                }
                if (interaction.IsDragging() == true)
                {
                    return true;
                }
                static_cast<void>(interaction.Release());
                return false;
            },
            TERRAIN_WAIT_MILLISECONDS);
        INFO("Stroke " << stroke + 1 << ": idle " << world.CanSave() << ", brush enabled "
                       << controls.BrushOrNull->isEnabled());
        REQUIRE(isPressed == true);
        const uint64 revision = world.GetTerrainCookedInspectionOrNull()->Layout.Revision;
        REQUIRE(interaction.Move(endPixel, false) == true);
        uint64 framesAtChange = 0;
        const bool isLiveShown = ServiceUntil(
            renderer,
            [&]() {
                if (framesAtChange == 0 && world.GetRenderPreview().Scene().Identity != before)
                {
                    framesAtChange = viewport.PresentedFrames() + 1;
                }
                return framesAtChange != 0 && viewport.PresentedFrames() >= framesAtChange;
            },
            TERRAIN_WAIT_MILLISECONDS);
        INFO("Stroke " << stroke + 1 << ": dragging " << interaction.IsDragging() << ", presented frames "
                       << viewport.PresentedFrames() << ", frames needed " << framesAtChange << ", exposed windows "
                       << CountExposedWindows());
        REQUIRE(isLiveShown == true);
        const float64 liveMs = GetMilliseconds(live);
        QElapsedTimer commit;
        commit.start();
        REQUIRE(interaction.Release() == true);
        // The live preview's surface is already presented. Committing may prepare the same surface again under a new
        // scene identity; the stroke is visible once it is in World history and every later scene has been presented.
        QByteArray shownIdentity = world.GetRenderPreview().Scene().Identity;
        uint64 framesForShown = viewport.PresentedFrames();
        int32 sceneChanges = 0;
        const bool isCommitted = ServiceUntil(
            renderer,
            [&]() {
                const QByteArray& identity = world.GetRenderPreview().Scene().Identity;
                if (identity != shownIdentity)
                {
                    shownIdentity = identity;
                    framesForShown = viewport.PresentedFrames() + 1;
                    ++sceneChanges;
                }
                return CountSculptStrokes(world, key) == stroke + 1 && viewport.PresentedFrames() >= framesForShown;
            },
            TERRAIN_WAIT_MILLISECONDS);
        INFO("Strokes " << CountSculptStrokes(world, key) << ", presented frames " << viewport.PresentedFrames()
                        << " of " << framesForShown << ", scene changes after release " << sceneChanges
                        << ", exposed windows " << CountExposedWindows());
        REQUIRE(isCommitted == true);
        const float64 commitMs = GetMilliseconds(commit);
        REQUIRE(ServiceUntil(
            renderer,
            [&world, revision]() {
                const TerrainCookedInspection* inspectionOrNull = world.GetTerrainCookedInspectionOrNull();
                return inspectionOrNull != nullptr && inspectionOrNull->Layout.Revision == revision + 1;
            },
            TERRAIN_WAIT_MILLISECONDS));
        const terrain::TerrainRecookSummary summary = world.GetTerrainCookedInspectionOrNull()->Summary;
        const QJsonArray points = GetTerrainRecipe(world.Document(), key)
                                      .value(QStringLiteral("sculptStrokes"))
                                      .toArray()
                                      .last()
                                      .toObject()
                                      .value(QStringLiteral("points"))
                                      .toArray();
        REQUIRE(points.isEmpty() == false);
        const float64 firstX = points.first().toArray()[0].toDouble();
        const float64 lastX = points.last().toArray()[0].toDouble();
        CHECK(summary.ReusedPages > 0);
        table += QStringLiteral("%1 | %2 | %3 | %4 | %5 | %6 | %7\n")
                     .arg(stroke + 1)
                     .arg(firstX, 0, 'f', 2)
                     .arg(lastX, 0, 'f', 2)
                     .arg(liveMs, 0, 'f', 1)
                     .arg(commitMs, 0, 'f', 1)
                     .arg(summary.RecookedPages)
                     .arg(summary.ReusedPages);
    }
    world.StopPreview();
    renderer.SetPreviewSource(nullptr);
    WARN(table.toStdString());
}
#endif
} // namespace ludus::editor
