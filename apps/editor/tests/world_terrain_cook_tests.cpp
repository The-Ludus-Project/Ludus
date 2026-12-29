// Show cooked pages: the Terrain panel cooks the ready terrain into versioned height pages, reads each page back and
// draws the page borders. The corpus recipe must cook to the manifest the installed SDK consumer cooks and reads
// (tests/sdk_consumer/terrain_readback_corpus.h), and the World preview's mesh must agree with that readback.

#include "viewport_fixture.h"

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_object_overlay.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_cook.h"
#include "internal/world_terrain_geography.h"
#include "internal/world_terrain_sampled_heights.h"
#include "internal/world_terrain_stroke.h"
#include "internal/world_workspace.h"
#include "terrain_drainage_fixtures.h"
#include "terrain_readback_corpus.h"

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain/terrain_noise.h>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/hash/hash.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRectF>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
namespace terrain = content::terrain;
namespace corpus = content::terrain::testing;
using foundation::float64;
using foundation::uint32;
using foundation::usize;

constexpr foundation::int32 TERRAIN_WAIT_MILLISECONDS = 15000;

[[nodiscard]] WorldDocument MakeWorld()
{
    QByteArray schema;
    QString error;
    INFO(error.toStdString());
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    return world;
}

/// The built-in terrain's defaults with the corpus recipe's values.
[[nodiscard]] QJsonObject MakeCorpusRecipe(const WorldDocument& world, terrain::TerrainNoiseLayout layout)
{
    QJsonObject recipe;
    for (const QJsonValue value :
         world.Component(GetTerrainComponentId()).value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        recipe.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
    }
    recipe.insert(GetTerrainNoiseLayoutKey(), static_cast<foundation::int32>(layout));
    recipe.insert(QStringLiteral("shape"), QStringLiteral("Rolling Hills"));
    recipe.insert(QStringLiteral("seed"), static_cast<qint64>(corpus::READBACK_SEED));
    recipe.insert(QStringLiteral("width"), corpus::READBACK_EXTENT_METRES);
    recipe.insert(QStringLiteral("depth"), corpus::READBACK_EXTENT_METRES);
    recipe.insert(QStringLiteral("minimumElevation"), corpus::READBACK_MINIMUM_ELEVATION_METRES);
    recipe.insert(QStringLiteral("maximumElevation"), corpus::READBACK_MAXIMUM_ELEVATION_METRES);
    recipe.insert(QStringLiteral("featureSize"), corpus::READBACK_FEATURE_SIZE_METRES);
    recipe.insert(QStringLiteral("roughness"), corpus::READBACK_ROUGHNESS);
    recipe.insert(QStringLiteral("samples"), static_cast<foundation::int32>(corpus::READBACK_SAMPLES_PER_SIDE));
    recipe.insert(QStringLiteral("surface"), QStringLiteral("Plain"));
    recipe.insert(QStringLiteral("rivers"), false);
    return recipe;
}

[[nodiscard]] foundation::Fingerprint128 GetManifestDigest(const terrain::TerrainCookedRevision& revision)
{
    const foundation::BorrowedView<const foundation::uint8> bytes = revision.GetManifestBytes();
    return foundation::StableFingerprint128(foundation::MakeSpan(bytes));
}

[[nodiscard]] QJsonObject MakeSampledSource(const corpus::TerrainReadbackField& field)
{
    QJsonArray rows;
    for (uint32 z = 0; z < field.Grid.Rows; ++z)
    {
        QJsonArray row;
        for (uint32 x = 0; x < field.Grid.Columns; ++x)
        {
            row.append(static_cast<float64>(field.ElevationsMetres[(static_cast<usize>(z) * field.Grid.Columns) + x]));
        }
        rows.append(row);
    }
    return {{QStringLiteral("rows"), rows},
            {QStringLiteral("spacingMetres"), static_cast<float64>(field.Grid.SpacingXMetres)},
            {QStringLiteral("cellsPerPage"), static_cast<qint64>(corpus::DRAINAGE_PAGE_CELLS)},
            {QStringLiteral("quantumMetres"), static_cast<float64>(corpus::DRAINAGE_QUANTUM_METRES)}};
}

void WriteJsonFile(const QString& path, const QJsonObject& object)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    REQUIRE(file.write(bytes) == bytes.size());
}
} // namespace

TEST_CASE("Terrain inspection pages leave at most four pages per axis", "[editor][world][terrain]")
{
    CHECK(ChooseTerrainInspectionPageCells(63, 63) == corpus::READBACK_CELLS_PER_PAGE);
    CHECK(ChooseTerrainInspectionPageCells(32, 32) == 8);
    CHECK(ChooseTerrainInspectionPageCells(64, 32) == 16);
    CHECK(ChooseTerrainInspectionPageCells(2, 2) == 1);
    // A prime cell count has no smaller divisor, so the whole domain is one page.
    CHECK(ChooseTerrainInspectionPageCells(31, 31) == 31);
    // Coprime counts share only one-cell pages.
    CHECK(ChooseTerrainInspectionPageCells(63, 62) == 1);
}

TEST_CASE("World terrain cooks to the SDK readback corpus and the preview agrees with its pages",
          "[editor][world][terrain]")
{
    for (const terrain::TerrainNoiseLayout layout :
         {terrain::TerrainNoiseLayout::CubicFade, terrain::TerrainNoiseLayout::QuinticFade})
    {
        INFO("noise layout " << static_cast<foundation::int32>(layout));
        WorldDocument world = MakeWorld();
        const QJsonObject recipe = MakeCorpusRecipe(world, layout);
        QString error;
        TerrainCookedInspection inspection;
        {
            INFO(error.toStdString());
            REQUIRE(CookTerrainForInspection(recipe, inspection, error) == true);
        }
        // The Editor writes the bytes the installed SDK consumer cooks and reads.
        CHECK(GetManifestDigest(inspection.Revision) == corpus::GetExpectedReadbackManifestDigest(layout));
        CHECK(inspection.Layout.RecipeVersion == static_cast<uint32>(layout));
        CHECK(inspection.Layout.CellsPerPage == corpus::READBACK_CELLS_PER_PAGE);
        CHECK(inspection.Layout.PagesX == corpus::READBACK_PAGES_PER_AXIS);
        CHECK(inspection.Layout.PagesZ == corpus::READBACK_PAGES_PER_AXIS);
        CHECK(inspection.LargestErrorMetres <= 0.5F * TERRAIN_INSPECTION_QUANTUM_METRES);
        CHECK(DescribeTerrainCookedInspection(inspection).contains(QStringLiteral("3 × 3 pages of 21 cells")) == true);
        // The Terrain panel states the cost against the landscape budget table; editor terrain fits it.
        CHECK(DescribeTerrainBudget(inspection, 0)
                  .contains(QStringLiteral("Within the native desktop resident budget")) == true);

        corpus::TerrainReadback readback;
        REQUIRE(corpus::TryReadTerrainReadback(corpus::GetRevisionBytes(inspection.Revision), readback) == true);
        REQUIRE(static_cast<usize>(inspection.HeightsMetres.size()) == readback.HeightsMetres.GetSize());
        for (usize i = 0; i < readback.HeightsMetres.GetSize(); ++i)
        {
            REQUIRE(inspection.HeightsMetres[static_cast<qsizetype>(i)] == readback.HeightsMetres[i]);
        }

        // The World preview extracts the same terrain; its vertices are the source field and its normals the
        // derivative-derived normals the cooked heights must reproduce within the quantization bound.
        QString key;
        REQUIRE(EditWorldTerrain(world, tests::MakeFixedEntropySource(), {}, recipe, key, error) == true);
        QTemporaryDir root;
        REQUIRE(root.isValid() == true);
        RenderScene scene;
        REQUIRE(RenderScene::Load(root.path(), world, scene, error, false) == true);
        REQUIRE(scene.Objects.size() == 1);
        const PreviewMesh& mesh = scene.Meshes[scene.Objects[0].Mesh];
        REQUIRE(static_cast<usize>(mesh.Positions.size()) == readback.HeightsMetres.GetSize());
        const float64 halfQuantum = 0.5 * static_cast<float64>(readback.QuantumMetres);
        const float64 tolerance =
            corpus::GetReadbackNormalToleranceRadians(readback.QuantumMetres, readback.Grid.SpacingXMetres);
        float64 largestAngle = 0;
        for (usize i = 0; i < readback.HeightsMetres.GetSize(); ++i)
        {
            const qsizetype index = static_cast<qsizetype>(i);
            REQUIRE(foundation::math::Abs(readback.HeightsMetres[i] - static_cast<float64>(mesh.Positions[index].Y)) <=
                    halfQuantum);
            const foundation::math::Vector3 normal = mesh.Normals[index];
            largestAngle = foundation::math::Max(
                largestAngle,
                corpus::GetAngleRadians(
                    {static_cast<float64>(normal.X), static_cast<float64>(normal.Y), static_cast<float64>(normal.Z)},
                    readback.Normals[i]));
        }
        INFO("largest normal angle " << largestAngle << " rad, tolerance " << tolerance);
        CHECK(largestAngle <= tolerance);

        // Page borders run through the decoded heights at the mesh's horizontal positions.
        REQUIRE(inspection.BorderLinesMesh.size() == 2 * (static_cast<qsizetype>(corpus::READBACK_PAGES_PER_AXIS) + 1));
        const QList<foundation::math::Vector3>& interiorColumn = inspection.BorderLinesMesh[1];
        REQUIRE(interiorColumn.size() == corpus::READBACK_SAMPLES_PER_SIDE);
        for (uint32 row = 0; row < corpus::READBACK_SAMPLES_PER_SIDE; ++row)
        {
            const qsizetype index =
                (static_cast<qsizetype>(row) * corpus::READBACK_SAMPLES_PER_SIDE) + corpus::READBACK_CELLS_PER_PAGE;
            CHECK(interiorColumn[row].X == mesh.Positions[index].X);
            CHECK(interiorColumn[row].Z == mesh.Positions[index].Z);
            CHECK(interiorColumn[row].Y == static_cast<foundation::float32>(inspection.HeightsMetres[index]));
        }
    }
}

#if !defined(Q_OS_WASM)
TEST_CASE("Earth terrain can be cancelled without tooling or a network request", "[editor][world][terrain][geography]")
{
    REQUIRE(QFile::exists(QStringLiteral(":/terrain/copernicus.py")) == true);
    QWidget parent;
    QJsonObject source{{QStringLiteral("existing"), true}};
    bool hasDisabledDownload = false;
    QTimer::singleShot(0, &parent, [&]() {
        QDialog* dialogOrNull = parent.findChild<QDialog*>();
        if (dialogOrNull != nullptr)
        {
            const QPushButton* buttonOrNull =
                dialogOrNull->findChild<QPushButton*>(QStringLiteral("terrainGeographicDownload"));
            hasDisabledDownload = buttonOrNull != nullptr && buttonOrNull->isEnabled() == false;
            dialogOrNull->reject();
        }
    });
    CHECK(ChooseGeographicTerrain(parent, {}, {}, source) == false);
    CHECK(hasDisabledDownload == true);
    CHECK(source.value(QStringLiteral("existing")).toBool() == true);
}
#endif

TEST_CASE("An Earth crop keeps the source, world scale and cooked samples offline",
          "[editor][world][terrain][geography]")
{
    WorldDocument world = MakeWorld();
    QJsonArray rows;
    for (uint32 z = 0; z < 33; ++z)
    {
        QJsonArray row;
        for (uint32 x = 0; x < 33; ++x)
        {
            row.append(static_cast<foundation::int32>(x) - 16);
        }
        rows.append(row);
    }
    QJsonObject geography{{QStringLiteral("latitude"), 46.5},
                          {QStringLiteral("longitude"), 12.5},
                          {QStringLiteral("datumMetres"), 2000},
                          {QStringLiteral("notice"), QStringLiteral("Sample credit")},
                          {QStringLiteral("tile"), QStringLiteral("Copernicus_DSM_COG_10_N46_00_E012_00_DEM")},
                          {QStringLiteral("terms"), QStringLiteral("https://dataspace.copernicus.eu/")},
                          {QStringLiteral("sourceDigest"), QString(64, QLatin1Char('a'))}};
    QJsonObject source{{QStringLiteral("rows"), rows},
                       {QStringLiteral("cellsPerPage"), 8},
                       {QStringLiteral("spacingMetres"), 4},
                       {QStringLiteral("quantumMetres"), 1.0 / 1024},
                       {QStringLiteral("copernicus"), geography}};
    QJsonObject recipe = MakeCorpusRecipe(world, terrain::TerrainNoiseLayout::QuinticFade);
    SetSampledTerrainSource(source, recipe);
    QString key;
    QString error;
    INFO(error.toStdString());
    REQUIRE(EditWorldTerrain(world, tests::MakeFixedEntropySource(), {}, recipe, key, error) == true);
    WorldDocument reopened = MakeWorld();
    REQUIRE(reopened.Load(QJsonDocument(world.Draft()).toJson(), error) == true);
    const QJsonObject components = reopened.Entity(key).value(QStringLiteral("components")).toObject();
    const QJsonObject saved = components.value(GetTerrainComponentId()).toObject();
    CHECK(saved.value(SAMPLED_TERRAIN_FIELD).toObject() == source);
    for (const QString& axis : {QStringLiteral("sx"), QStringLiteral("sy"), QStringLiteral("sz")})
    {
        CHECK(components.value(QStringLiteral("transform")).toObject().value(axis).toDouble() == 8);
    }
    TerrainCookedInspection inspection;
    REQUIRE(CookTerrainForInspection(saved, inspection, error) == true);
    CHECK(inspection.HeightsMetres.size() == 1089);
    CHECK(inspection.HeightsMetres.first() == -16);
    CHECK(world.Undo() == true);
    CHECK(world.Entity(key).isEmpty() == true);
    geography.remove(QStringLiteral("notice"));
    source.insert(QStringLiteral("copernicus"), geography);
    SampledTerrainHeights heights;
    CHECK(ReadSampledTerrainHeights(source, heights, error) == false);
}

TEST_CASE("Sampled World terrain reproduces the SDK drainage revisions", "[editor][world][terrain]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString sourcePath = QDir(root).filePath(QStringLiteral("drainage.json"));
    TerrainCookedInspection basin;
    for (const corpus::DrainageReadbackFixture fixture : corpus::DRAINAGE_READBACK_FIXTURES)
    {
        INFO("drainage fixture " << static_cast<uint32>(fixture));
        corpus::TerrainReadbackField field;
        REQUIRE(corpus::TryBuildDrainageReadbackField(fixture, field) == true);
        WriteJsonFile(sourcePath, MakeSampledSource(field));
        QString error;
        QJsonObject source;
        REQUIRE(ImportSampledTerrainHeights(sourcePath, source, error) == true);

        WorldDocument world = MakeWorld();
        QJsonObject recipe = MakeCorpusRecipe(world, terrain::TerrainNoiseLayout::QuinticFade);
        SetSampledTerrainSource(source, recipe);
        QString key;
        REQUIRE(EditWorldTerrain(world, tests::MakeFixedEntropySource(), {}, recipe, key, error) == true);
        RenderScene scene;
        REQUIRE(RenderScene::Load(root, world, scene, error, false) == true);
        REQUIRE(scene.Objects.size() == 1);
        const PreviewMesh& mesh = scene.Meshes[scene.Objects[0].Mesh];
        REQUIRE(static_cast<usize>(mesh.Positions.size()) == field.ElevationsMetres.GetSize());

        TerrainCookedInspection inspection;
        REQUIRE(CookTerrainForInspection(recipe, inspection, error) == true);
        terrain::TerrainCookedRevision sdkRevision;
        REQUIRE(corpus::TryCookDrainageReadbackRevision(field, sdkRevision) == true);
        CHECK(GetManifestDigest(inspection.Revision) == GetManifestDigest(sdkRevision));
        corpus::TerrainReadback sdkReadback;
        corpus::DrainageReadback sdkDrainage;
        REQUIRE(corpus::TryVerifyDrainageReadback(fixture, sdkReadback, sdkDrainage) == true);
        const foundation::BorrowedView<const float64> previewHeights{
            inspection.HeightsMetres.constData(),
            static_cast<usize>(inspection.HeightsMetres.size())};
        REQUIRE(previewHeights.GetSize() == sdkReadback.HeightsMetres.GetSize());
        const float64 halfQuantumMetres = 0.5 * static_cast<float64>(sdkReadback.QuantumMetres);
        for (usize sample = 0; sample < previewHeights.GetSize(); ++sample)
        {
            const qsizetype index = static_cast<qsizetype>(sample);
            REQUIRE(mesh.Positions[index].Y == field.ElevationsMetres[sample]);
            REQUIRE(previewHeights[sample] == sdkReadback.HeightsMetres[sample]);
            REQUIRE(foundation::math::Abs(static_cast<float64>(mesh.Positions[index].Y) - previewHeights[sample]) <=
                    halfQuantumMetres);
        }
        corpus::DrainageReadback previewDrainage;
        REQUIRE(corpus::TryComputeDrainageReadback(fixture, inspection.Grid, previewHeights, previewDrainage) == true);
        CHECK(previewDrainage.OutletIndex == sdkDrainage.OutletIndex);
        CHECK(previewDrainage.JunctionIndex == sdkDrainage.JunctionIndex);
        CHECK(previewDrainage.Directions == sdkDrainage.Directions);
        CHECK(previewDrainage.Accumulation == sdkDrainage.Accumulation);

        if (fixture == corpus::DrainageReadbackFixture::Basin)
        {
            basin = foundation::Move(inspection);
        }
        else if (fixture == corpus::DrainageReadbackFixture::DammedBasin)
        {
            terrain::TerrainManifest baseManifest;
            REQUIRE(terrain::TryReadTerrainManifest(basin.Revision.GetManifestBytes(), baseManifest) ==
                    terrain::TerrainCookStatus::Success);
            terrain::TerrainRevisionLayout editLayout = inspection.Layout;
            ++editLayout.Revision;
            terrain::TerrainCookedRevision recooked;
            terrain::TerrainRecookSummary summary;
            REQUIRE(terrain::TryRecookTerrainRevision(baseManifest,
                                                      basin.Revision.GetPagePackBytes(),
                                                      editLayout,
                                                      field.Grid,
                                                      field.ElevationsMetres.AsView(),
                                                      corpus::BASIN_DAM_REGION,
                                                      recooked,
                                                      summary) == terrain::TerrainCookStatus::Success);
            CHECK(summary.RecookedPages > 0);
            CHECK(summary.ReusedPages > 0);
            corpus::TerrainReadback damReadback;
            REQUIRE(corpus::TryReadTerrainReadback(corpus::GetRevisionBytes(recooked), damReadback) == true);
            CHECK(damReadback.HeightsMetres == sdkReadback.HeightsMetres);
        }
        if (fixture == corpus::DrainageReadbackFixture::DammedBasin ||
            fixture == corpus::DrainageReadbackFixture::SaddleRedirected)
        {
            // Open the saved sampled source and enable the actual overlay with Properties hidden.
            const QString path = QDir(root).filePath(QStringLiteral("fixture.world.json"));
            WriteJsonFile(path, world.Draft());
#if defined(Q_OS_WIN)
            const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
            WorldWorkspace workspace;
            workspace.SetEntropySource(tests::MakeFixedEntropySource());
            workspace.SetProject(root, 1);
            REQUIRE(workspace.Open(path) == true);
            QWidget properties;
            workspace.TakePropertiesPanel(&properties)->hide();
            workspace.show();
            REQUIRE(workspace.SelectEntity(key) == true);
            RenderPanel* renderOrNull = workspace.findChild<RenderPanel*>();
            REQUIRE(renderOrNull != nullptr);
            PreviewViewport& viewport = renderOrNull->GetViewport();
            viewport.GetEditTerrainAction().trigger();
            QCheckBox* cookedOrNull = workspace.findChild<QCheckBox*>(QStringLiteral("worldTerrainCookedPages"));
            const QLabel* infoOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldTerrainCookedInfo"));
            REQUIRE(cookedOrNull != nullptr);
            REQUIRE(infoOrNull != nullptr);
            cookedOrNull->setChecked(true);
            REQUIRE(QTest::qWaitFor(
                [infoOrNull]() { return infoOrNull->text().contains(QStringLiteral("Sampled heights")); },
                TERRAIN_WAIT_MILLISECONDS));
            CHECK(viewport.GetObjectInteraction().GetTerrainCookedPageLineCount() ==
                  static_cast<usize>(inspection.Layout.PagesX + inspection.Layout.PagesZ + 2));
        }
    }
}

TEST_CASE("Sampled terrain import rejects fields it cannot represent", "[editor][world][terrain]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString path = QDir(directory.path()).filePath(QStringLiteral("invalid.json"));
    corpus::TerrainReadbackField field;
    REQUIRE(corpus::TryBuildDrainageReadbackField(corpus::DrainageReadbackFixture::Basin, field) == true);
    QJsonObject invalid = MakeSampledSource(field);
    QString expected;
    SECTION("Too few rows")
    {
        // Append the row: MSVC copies a single array braced inside another instead of nesting it.
        QJsonArray rows;
        rows.append(QJsonArray{0, 1});
        invalid.insert(QStringLiteral("rows"), rows);
        expected = QStringLiteral("2–%1 samples on each axis").arg(MAX_TERRAIN_SAMPLES_PER_AXIS);
    }
    SECTION("Spacing would be rounded")
    {
        invalid.insert(QStringLiteral("spacingMetres"), 0.3);
        expected = QStringLiteral("exact binary32 spacing and positions");
    }
    SECTION("Elevation would be rounded")
    {
        QJsonArray rows = invalid.value(QStringLiteral("rows")).toArray();
        QJsonArray firstRow = rows.first().toArray();
        firstRow[0] = 0.3;
        rows[0] = firstRow;
        invalid.insert(QStringLiteral("rows"), rows);
        expected = QStringLiteral("exact binary32 numbers");
    }
    SECTION("A partial page would be needed")
    {
        invalid.insert(QStringLiteral("cellsPerPage"), static_cast<qint64>(corpus::DRAINAGE_PAGE_CELLS - 1));
        expected = QStringLiteral("common divisor");
    }
    WriteJsonFile(path, invalid);
    const QJsonObject previous{{QStringLiteral("preserved"), true}};
    QJsonObject source = previous;
    QString error;
    CHECK(ImportSampledTerrainHeights(path, source, error) == false);
    INFO(error.toStdString());
    CHECK(error.contains(expected) == true);
    CHECK(source == previous);
}

TEST_CASE("A seam-crossing raise recooks only the affected height pages and their halos",
          "[editor][world][terrain][terrain-layers]")
{
    WorldDocument world = MakeWorld();
    QJsonObject recipe = MakeCorpusRecipe(world, terrain::TerrainNoiseLayout::QuinticFade);
    recipe.insert(QStringLiteral("shape"), QStringLiteral("Flat"));
    recipe.insert(QStringLiteral("width"), 32);
    recipe.insert(QStringLiteral("depth"), 32);
    recipe.insert(QStringLiteral("samples"), 33);
    recipe.insert(QStringLiteral("surface"), QStringLiteral("Generated"));
    TerrainCookedInspection inspection;
    QString error;
    REQUIRE(RefreshTerrainCookedInspection(recipe, inspection, error) == true);
    CHECK(inspection.Summary.RecookedPages == 16);
    const QJsonObject original = recipe;
    // X crosses the central seam. The sample row at Z=-1 is inside row 1's core and row 2's halo.
    const QJsonArray points{QJsonArray{-2, -1}, QJsonArray{2, -1}};
    REQUIRE(AppendTerrainStroke(recipe, points, 1, TerrainBrush::RaiseLower, 2, error) == true);
    REQUIRE(RefreshTerrainCookedInspection(recipe, inspection, error) == true);
    REQUIRE(inspection.Summary.RecookedPages == 4);
    CHECK(inspection.Summary.ReusedPages == 12);
    CHECK(inspection.Layout.Revision == 2);

    TerrainCookedInspection full;
    REQUIRE(CookTerrainForInspection(recipe, full, error) == true);
    CHECK(inspection.HeightsMetres == full.HeightsMetres);
    CHECK(inspection.SourceHeightsMetres == full.SourceHeightsMetres);
    CHECK(inspection.BorderLinesMesh == full.BorderLinesMesh);
    terrain::TerrainManifest partialManifest;
    terrain::TerrainManifest fullManifest;
    REQUIRE(terrain::TryReadTerrainManifest(inspection.Revision.GetManifestBytes(), partialManifest) ==
            terrain::TerrainCookStatus::Success);
    REQUIRE(terrain::TryReadTerrainManifest(full.Revision.GetManifestBytes(), fullManifest) ==
            terrain::TerrainCookStatus::Success);
    REQUIRE(partialManifest.GetPageRecords().GetSize() == 16);
    for (usize page = 0; page < partialManifest.GetPageRecords().GetSize(); ++page)
    {
        const terrain::TerrainPageRecord& record = partialManifest.GetPageRecords()[page];
        const bool isDirty = page == 5 || page == 6 || page == 9 || page == 10;
        CHECK(record.ContentRevision == (isDirty == true ? 2U : 1U));
        // Payload includes the one-sample halo used for seam normals.
        CHECK(record.PayloadDigest == fullManifest.GetPageRecords()[page].PayloadDigest);
    }
    const foundation::Fingerprint128 sculpted = GetManifestDigest(inspection.Revision);
    REQUIRE(AppendTerrainStroke(recipe, points, 2, TerrainBrush::Paint, 1, error, terrain_palette::ROCK) == true);
    REQUIRE(RefreshTerrainCookedInspection(recipe, inspection, error) == true);
    CHECK(inspection.Summary.RecookedPages == 0);
    CHECK(inspection.Summary.ReusedPages == 16);
    CHECK(GetManifestDigest(inspection.Revision) == sculpted);

    QJsonObject invalid = recipe;
    invalid.insert(QStringLiteral("depth"), 16);
    CHECK(RefreshTerrainCookedInspection(invalid, inspection, error) == false);
    CHECK(GetManifestDigest(inspection.Revision) == sculpted);
    REQUIRE(RefreshTerrainCookedInspection(original, inspection, error) == true);
    CHECK(inspection.Summary.RecookedPages == 4);
    CHECK(inspection.Layout.Revision == 3);
    REQUIRE(CookTerrainForInspection(original, full, error) == true);
    CHECK(inspection.SourceHeightsMetres == full.SourceHeightsMetres);
    CHECK(inspection.HeightsMetres == full.HeightsMetres);
}

TEST_CASE("Terrain inspection names the square-cell repair for rectangular cells", "[editor][world][terrain]")
{
    WorldDocument world = MakeWorld();
    QJsonObject recipe = MakeCorpusRecipe(world, terrain::TerrainNoiseLayout::QuinticFade);
    recipe.insert(QStringLiteral("depth"), corpus::READBACK_EXTENT_METRES * 0.5);
    TerrainCookedInspection inspection;
    inspection.LargestErrorMetres = 1;
    QString error;
    CHECK(CookTerrainForInspection(recipe, inspection, error) == false);
    INFO(error.toStdString());
    CHECK(error.contains(QStringLiteral("square cells")) == true);
    CHECK(error.contains(QStringLiteral("Set Depth to 31.5 m")) == true);
    CHECK(inspection.LargestErrorMetres == 1);
    CHECK(inspection.Revision.IsEmpty() == true);
}

TEST_CASE("Show cooked pages draws the ready terrain's page borders with Properties hidden",
          "[editor][world][terrain][terrain-probe]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("terrain.world.json"));
    WorldWorkspace workspace;
    workspace.SetEntropySource(tests::MakeFixedEntropySource());
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(path) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    workspace.show();

    RenderPanel* renderOrNull = workspace.findChild<RenderPanel*>();
    QWidget* panelOrNull = workspace.findChild<QWidget*>(QStringLiteral("worldTerrainPanel"));
    REQUIRE(renderOrNull != nullptr);
    REQUIRE(panelOrNull != nullptr);
    QPushButton* commitOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainCommit"));
    QCheckBox* cookedOrNull = panelOrNull->findChild<QCheckBox*>(QStringLiteral("worldTerrainCookedPages"));
    const QLabel* infoOrNull = panelOrNull->findChild<QLabel*>(QStringLiteral("worldTerrainCookedInfo"));
    QLineEdit* depthOrNull = panelOrNull->findChild<QLineEdit*>(QStringLiteral("worldTerrainField:depth"));
    REQUIRE(commitOrNull != nullptr);
    REQUIRE(cookedOrNull != nullptr);
    REQUIRE(infoOrNull != nullptr);
    REQUIRE(depthOrNull != nullptr);

    PreviewViewport& viewport = renderOrNull->GetViewport();
    viewport.GetAddTerrainAction().trigger();
    REQUIRE(QTest::qWaitFor([commitOrNull]() { return commitOrNull->isEnabled(); }, TERRAIN_WAIT_MILLISECONDS));
    ViewportObjectInteraction& interaction = viewport.GetObjectInteraction();
    interaction.SetActive(true);
    interaction.SetTool(ViewportObjectInteraction::Tool::Select);
    renderOrNull->Preview().SetAxisView(EditorAxisView::Top);
    const QRectF framePixel(0, 0, 800, 600);
    ViewportObjectOverlay withoutPages;
    interaction.BuildOverlay(framePixel, withoutPages);
    CHECK(interaction.GetTerrainCookedPageLineCount() == 0);
    CHECK(infoOrNull->isHidden() == true);

    // The default terrain has 32 cells per side: four pages of eight cells along each axis.
    cookedOrNull->setChecked(true);
    CHECK(infoOrNull->isHidden() == false);
    INFO(infoOrNull->text().toStdString());
    CHECK(infoOrNull->text().contains(QStringLiteral("4 × 4 pages of 8 cells")) == true);
    CHECK(interaction.GetTerrainCookedPageLineCount() == 10);
    ViewportObjectOverlay withPages;
    interaction.BuildOverlay(framePixel, withPages);
    CHECK(withPages.OutlineLinesPixel.GetSize() > withoutPages.OutlineLinesPixel.GetSize());

    const QJsonObject authored = workspace.Document().Draft();
    const bool wasDirty = workspace.Dirty();
    QCheckBox* probeOrNull = panelOrNull->findChild<QCheckBox*>(QStringLiteral("worldTerrainProbe"));
    QDoubleSpinBox* endOrNull = panelOrNull->findChild<QDoubleSpinBox*>(QStringLiteral("worldTerrainProbeEnd"));
    REQUIRE(probeOrNull != nullptr);
    REQUIRE(endOrNull != nullptr);
    probeOrNull->setChecked(true);
    ViewportObjectOverlay hit;
    interaction.BuildOverlay(framePixel, hit);
    CHECK(hit.ReadoutText.contains(QStringLiteral("Hit at")) == true);
    CHECK(hit.OutlineLinesPixel.GetSize() > withPages.OutlineLinesPixel.GetSize());
    endOrNull->setValue(endOrNull->maximum() - 0.5);
    ViewportObjectOverlay miss;
    interaction.BuildOverlay(framePixel, miss);
    CHECK(miss.ReadoutText.contains(QStringLiteral("Miss over")) == true);
    probeOrNull->setChecked(false);
    ViewportObjectOverlay hidden;
    interaction.BuildOverlay(framePixel, hidden);
    CHECK(hidden.ReadoutText == withPages.ReadoutText);
    CHECK(hidden.OutlineLinesPixel.GetSize() == withPages.OutlineLinesPixel.GetSize());
    CHECK(workspace.Document().Draft() == authored);
    CHECK(workspace.Dirty() == wasDirty);

    // Rectangular cells cannot be cooked; the summary names the repair and the borders disappear.
    depthOrNull->setText(QStringLiteral("16"));
    REQUIRE(QTest::qWaitFor([infoOrNull]() { return infoOrNull->text().contains(QStringLiteral("square cells")); },
                            TERRAIN_WAIT_MILLISECONDS));
    CHECK(infoOrNull->text().contains(QStringLiteral("Set Depth to 32 m")) == true);
    CHECK(interaction.GetTerrainCookedPageLineCount() == 0);

    // The named repair restores the inspection.
    depthOrNull->setText(QStringLiteral("32"));
    REQUIRE(QTest::qWaitFor([infoOrNull]() { return infoOrNull->text().contains(QStringLiteral("4 × 4 pages")); },
                            TERRAIN_WAIT_MILLISECONDS));
    CHECK(interaction.GetTerrainCookedPageLineCount() == 10);

    cookedOrNull->setChecked(false);
    CHECK(infoOrNull->isHidden() == true);
    CHECK(interaction.GetTerrainCookedPageLineCount() == 0);
}
} // namespace ludus::editor
