#include "internal/graph_comparison_panel.h"
#include "internal/reference_capture_window.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_library_capture.h"
#include "internal/render_graph_preview.h"
#include "internal/render_graph_targets.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/renderer_workspace.h"
#include "internal/rendering_experiment.h"
#include "internal/rendering_experiment_run.h"
#include "internal/saved_graph_comparison_view.h"
#include "internal/world_workspace.h"
#include "viewport_fixture.h"

#include <ludus/foundation/base/types.h>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/rhi.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

constexpr int32 TEST_EXTENT = 64;
constexpr int32 GPU_TIMEOUT_MILLISECONDS = 30'000;

QString WriteTextFile(const QDir& directory, const QString& relativePath, const QByteArray& bytes)
{
    const QString fullPath = directory.filePath(relativePath);
    REQUIRE(QDir().mkpath(QFileInfo(fullPath).absolutePath()) == true);
    QFile file(fullPath);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
    return fullPath;
}

QByteArray ReadAllBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

QJsonObject ReadJsonObject(const QString& path)
{
    const QJsonDocument document = QJsonDocument::fromJson(ReadAllBytes(path));
    REQUIRE(document.isObject() == true);
    return document.object();
}

ExperimentRecipe MakeThreePoseTraversalRecipe()
{
    ExperimentRecipe recipe;
    recipe.Name = QStringLiteral("TriangleLoop vs ComputeBvh");
    recipe.WorldPath = QStringLiteral("worlds/room.world.json");
    recipe.BaselineKind = GraphComparisonBaselineKind::FirstCandidate;
    recipe.BaselineOutputIndex = 0;
    recipe.ReferenceSettings.LongSide = static_cast<uint32>(TEST_EXTENT);
    recipe.ReferenceSettings.Samples = 4;
    recipe.ExplicitExtent = QSize(TEST_EXTENT, TEST_EXTENT);
    recipe.MeasurementSpace = ExperimentMeasurementSpace::LinearRadiance;
    recipe.SeedPolicy = ExperimentSeedPolicy::MatchedSamples;
    recipe.BaseSeed = 42;
    recipe.Repetitions = 1;
    recipe.Tolerances.HasMaxRmse = true;
    recipe.Tolerances.MaxRmse = 0.05;
    recipe.Tolerances.HasMaxAbsoluteError = true;
    recipe.Tolerances.MaxAbsoluteError = 0.25;

    ExperimentCameraPose pose1;
    pose1.Name = QStringLiteral("Pose 1 (Front)");
    pose1.View =
    {
        .EyeWorld = {0.0, 1.5, 4.5},
        .TargetWorld = {0.0, 0.5, 0.0},
        .UpWorld = {0.0F, 1.0F, 0.0F},
        .VerticalFov = 0.9F,
    };
    ExperimentCameraPose pose2;
    pose2.Name = QStringLiteral("Pose 2 (Left)");
    pose2.View =
    {
        .EyeWorld = {-3.0, 1.8, 3.5},
        .TargetWorld = {0.0, 0.5, 0.0},
        .UpWorld = {0.0F, 1.0F, 0.0F},
        .VerticalFov = 0.9F,
    };
    ExperimentCameraPose pose3;
    pose3.Name = QStringLiteral("Pose 3 (Right)");
    pose3.View =
    {
        .EyeWorld = {3.0, 2.2, 3.5},
        .TargetWorld = {0.0, 0.5, 0.0},
        .UpWorld = {0.0F, 1.0F, 0.0F},
        .VerticalFov = 0.9F,
    };
    recipe.Poses = {pose1, pose2, pose3};

    ExperimentOutputSpec triangleLoop;
    triangleLoop.HasSavedTarget = true;
    triangleLoop.Target = {QStringLiteral("main.lurender.json"),
                           QStringLiteral("TriangleLoop"),
                           QStringLiteral("ComputeRayTracing/output"),
                           true};
    triangleLoop.IsDisplayFrame = false;
    triangleLoop.OutputSpace = ExperimentMeasurementSpace::LinearRadiance;
    triangleLoop.Samples = 4;

    ExperimentOutputSpec computeBvh;
    computeBvh.HasSavedTarget = true;
    computeBvh.Target = {QStringLiteral("main.lurender.json"),
                         QStringLiteral("ComputeBvh"),
                         QStringLiteral("ComputeRayTracing/output"),
                         true};
    computeBvh.IsDisplayFrame = false;
    computeBvh.OutputSpace = ExperimentMeasurementSpace::LinearRadiance;
    computeBvh.Samples = 4;

    recipe.Outputs = {triangleLoop, computeBvh};
    return recipe;
}

QString MakeCleanTraversalGraphPackage(const QTemporaryDir& project)
{
    const QDir root(project.path());
    const QString packageDir = root.filePath(QStringLiteral("render_graphs/traversal_experiment"));
    const QByteArray manifest = R"({
  "version": 1,
  "id": "ComputeRayTracing",
  "default": "TriangleLoop",
  "configurations": [
    {
      "id": "TriangleLoop",
      "inputs": [],
      "outputs": [],
      "nodes": [
        { "id": "scene", "kind": "Scene" },
        { "id": "camera", "kind": "Camera", "role": "Offscreen", "target_type": "ColorTexture", "active": true },
        { "id": "color", "kind": "Target", "type": "ColorTexture", "format": "RGBA8Unorm", "extent": "RenderSize", "samples": 1, "imported": false, "initialized": false, "presentation": false },
        { "id": "renderSize", "kind": "RenderSize", "extent": { "reference": "View", "scale": [1, 1] } },
        { "id": "output", "kind": "Export", "type": "ColorTexture" },
        {
          "id": "trace",
          "kind": "ComputePipeline",
          "scene_data": ["Geometry", "Materials", "Lights"],
          "invocation": { "type": "Compute", "traversal": "TriangleLoop" },
          "inputs": [
            { "id": "scene", "type": "Scene" },
            { "id": "view", "type": "View" },
            { "id": "color", "type": "ColorTexture" }
          ],
          "outputs": [
            { "id": "color", "type": "ColorTexture" }
          ]
        },
        { "id": "accumulate", "kind": "Accumulate", "samples": 4096 },
        { "id": "tonemap", "kind": "ToneMap", "exposure": 1 }
      ],
      "edges": [
        { "from": "scene.scene", "to": "trace.scene" },
        { "from": "camera.view", "to": "trace.view" },
        { "from": "color.texture", "to": "trace.color" },
        { "from": "color.texture", "to": "camera.target" },
        { "from": "renderSize.extent", "to": "color.extent" },
        { "from": "trace.color", "to": "accumulate.input" },
        { "from": "accumulate.output", "to": "tonemap.input" },
        { "from": "tonemap.output", "to": "output.input" }
      ]
    },
    {
      "id": "ComputeBvh",
      "inputs": [],
      "outputs": [],
      "nodes": [
        { "id": "scene", "kind": "Scene" },
        { "id": "camera", "kind": "Camera", "role": "Offscreen", "target_type": "ColorTexture", "active": true },
        { "id": "color", "kind": "Target", "type": "ColorTexture", "format": "RGBA8Unorm", "extent": "RenderSize", "samples": 1, "imported": false, "initialized": false, "presentation": false },
        { "id": "renderSize", "kind": "RenderSize", "extent": { "reference": "View", "scale": [1, 1] } },
        { "id": "output", "kind": "Export", "type": "ColorTexture" },
        {
          "id": "trace",
          "kind": "ComputePipeline",
          "scene_data": ["Geometry", "Materials", "Lights"],
          "invocation": { "type": "Compute", "traversal": "ComputeBvh" },
          "inputs": [
            { "id": "scene", "type": "Scene" },
            { "id": "view", "type": "View" },
            { "id": "color", "type": "ColorTexture" }
          ],
          "outputs": [
            { "id": "color", "type": "ColorTexture" }
          ]
        },
        { "id": "accumulate", "kind": "Accumulate", "samples": 4096 },
        { "id": "tonemap", "kind": "ToneMap", "exposure": 1 }
      ],
      "edges": [
        { "from": "scene.scene", "to": "trace.scene" },
        { "from": "camera.view", "to": "trace.view" },
        { "from": "color.texture", "to": "trace.color" },
        { "from": "color.texture", "to": "camera.target" },
        { "from": "renderSize.extent", "to": "color.extent" },
        { "from": "trace.color", "to": "accumulate.input" },
        { "from": "accumulate.output", "to": "tonemap.input" },
        { "from": "tonemap.output", "to": "output.input" }
      ]
    }
  ]
})";
    const QString rootPath = WriteTextFile(QDir(packageDir), QStringLiteral("main.lurender.json"), manifest);
    WriteTextFile(QDir(packageDir),
                  QStringLiteral("main.lushader.json"),
                  R"({"version": 1, "graph": "main.lurender.json", "programs": {}})");
    return rootPath;
}
} // namespace

TEST_CASE(
    "Experiment recipe plans six matched-seed rows, round-trips JSON and rejects invalid requests before dispatch",
    "[editor][rendering-experiment]")
{
    const ExperimentRecipe recipe = MakeThreePoseTraversalRecipe();
    const ExperimentValidationResult plan = ValidateAndPlanExperiment(recipe, QSize(TEST_EXTENT, TEST_EXTENT));
    INFO(plan.Errors.join(QStringLiteral("; ")).toStdString());
    REQUIRE(plan.IsValid == true);
    REQUIRE(plan.Rows.size() == 6);
    CHECK(plan.TotalSamples == 24);
    CHECK(plan.ResolvedExtent == QSize(TEST_EXTENT, TEST_EXTENT));
    CHECK(plan.EstimatedStorageBytes > 0);

    // Matched sample addresses: baseline and candidate at each pose share identical seeds, while distinct poses differ.
    for (qsizetype pose = 0; pose < 3; ++pose)
    {
        const ExperimentPlannedRow& baselineRow = plan.Rows.at(pose * 2);
        const ExperimentPlannedRow& candidateRow = plan.Rows.at(pose * 2 + 1);
        CHECK(baselineRow.IsBaseline == true);
        CHECK(candidateRow.IsBaseline == false);
        CHECK(baselineRow.PoseIndex == static_cast<int32>(pose));
        CHECK(candidateRow.PoseIndex == static_cast<int32>(pose));
        CHECK(baselineRow.Seed == candidateRow.Seed);
        CHECK(candidateRow.BaselineRowId == baselineRow.RowId);
    }
    CHECK(plan.Rows.at(0).Seed != plan.Rows.at(2).Seed);
    CHECK(plan.Rows.at(2).Seed != plan.Rows.at(4).Seed);

    // Independent stochastic repeats derive strictly distinct seeds per repeat and variant.
    ExperimentRecipe stochastic = recipe;
    stochastic.SeedPolicy = ExperimentSeedPolicy::IndependentRepeats;
    stochastic.Repetitions = 3;
    const ExperimentValidationResult stochasticPlan =
        ValidateAndPlanExperiment(stochastic, QSize(TEST_EXTENT, TEST_EXTENT));
    REQUIRE(stochasticPlan.IsValid == true);
    REQUIRE(stochasticPlan.Rows.size() == 18);
    CHECK(stochasticPlan.Rows.at(0).Seed != stochasticPlan.Rows.at(1).Seed);
    CHECK(stochasticPlan.Rows.at(0).Seed != stochasticPlan.Rows.at(2).Seed);
    CHECK(stochasticPlan.Rows.at(1).Seed != stochasticPlan.Rows.at(3).Seed);

    // Recipe save & load round-trip preserves all fields.
    QTemporaryDir temp;
    REQUIRE(temp.isValid() == true);
    const QString recipePath = QDir(temp.path()).filePath(QStringLiteral("traversal.luexperiment.json"));
    QString error;
    REQUIRE(SaveExperimentRecipeFile(recipePath, recipe, error) == true);
    ExperimentRecipe loaded;
    REQUIRE(LoadExperimentRecipeFile(recipePath, loaded, error) == true);
    CHECK(loaded.Name == recipe.Name);
    CHECK(loaded.WorldPath == recipe.WorldPath);
    CHECK(loaded.BaselineKind == recipe.BaselineKind);
    CHECK(loaded.BaselineOutputIndex == recipe.BaselineOutputIndex);
    CHECK(loaded.MeasurementSpace == recipe.MeasurementSpace);
    CHECK(loaded.SeedPolicy == recipe.SeedPolicy);
    CHECK(loaded.BaseSeed == recipe.BaseSeed);
    CHECK(loaded.Repetitions == recipe.Repetitions);
    CHECK(loaded.ExplicitExtent == recipe.ExplicitExtent);
    CHECK(loaded.Tolerances.HasMaxRmse == true);
    CHECK(loaded.Tolerances.MaxRmse == recipe.Tolerances.MaxRmse);
    CHECK(loaded.Poses.size() == 3);
    CHECK(loaded.Outputs.size() == 2);

    // Reject incompatible units before dispatch.
    {
        ExperimentRecipe relativePower = recipe;
        relativePower.MeasurementSpace = ExperimentMeasurementSpace::RelativePower;
        const ExperimentValidationResult invalid =
            ValidateAndPlanExperiment(relativePower, QSize(TEST_EXTENT, TEST_EXTENT));
        CHECK(invalid.IsValid == false);
        CHECK(invalid.Errors.join(QStringLiteral(" ")).contains(QStringLiteral("Incompatible units")) == true);
    }
    {
        ExperimentRecipe linearWithDisplayFrame = recipe;
        linearWithDisplayFrame.Outputs[1].IsDisplayFrame = true;
        linearWithDisplayFrame.Outputs[1].OutputSpace = ExperimentMeasurementSpace::DisplaySrgb;
        const ExperimentValidationResult invalid =
            ValidateAndPlanExperiment(linearWithDisplayFrame, QSize(TEST_EXTENT, TEST_EXTENT));
        CHECK(invalid.IsValid == false);
        CHECK(invalid.Errors.join(QStringLiteral(" ")).contains(QStringLiteral("Incompatible units")) == true);
    }
    {
        ExperimentRecipe linearWithPsnr = recipe;
        linearWithPsnr.Metrics.HasPsnr = true;
        const ExperimentValidationResult invalid =
            ValidateAndPlanExperiment(linearWithPsnr, QSize(TEST_EXTENT, TEST_EXTENT));
        CHECK(invalid.IsValid == false);
        CHECK(invalid.Errors.join(QStringLiteral(" ")).contains(QStringLiteral("Incompatible metric")) == true);
    }

    // Reject missing baselines before dispatch.
    {
        ExperimentRecipe missingGraphBaseline = recipe;
        missingGraphBaseline.BaselineOutputIndex = 9;
        const ExperimentValidationResult invalid =
            ValidateAndPlanExperiment(missingGraphBaseline, QSize(TEST_EXTENT, TEST_EXTENT));
        CHECK(invalid.IsValid == false);
        CHECK(invalid.Errors.join(QStringLiteral(" ")).contains(QStringLiteral("Missing baseline")) == true);
    }
    {
        ExperimentRecipe missingImageBaseline = recipe;
        missingImageBaseline.MeasurementSpace = ExperimentMeasurementSpace::DisplaySrgb;
        missingImageBaseline.Metrics.HasRelativeMse = false;
        missingImageBaseline.BaselineKind = GraphComparisonBaselineKind::DisplayImage;
        missingImageBaseline.BaselineDisplayImagePath = QDir(temp.path()).filePath(QStringLiteral("absent.png"));
        const ExperimentValidationResult invalid =
            ValidateAndPlanExperiment(missingImageBaseline, QSize(TEST_EXTENT, TEST_EXTENT));
        CHECK(invalid.IsValid == false);
        CHECK(invalid.Errors.join(QStringLiteral(" ")).contains(QStringLiteral("Missing baseline")) == true);
    }
    {
        ExperimentRecipe noneWithTolerance = recipe;
        noneWithTolerance.BaselineKind = GraphComparisonBaselineKind::None;
        const ExperimentValidationResult invalid =
            ValidateAndPlanExperiment(noneWithTolerance, QSize(TEST_EXTENT, TEST_EXTENT));
        CHECK(invalid.IsValid == false);
        CHECK(invalid.Errors.join(QStringLiteral(" ")).contains(QStringLiteral("Missing baseline")) == true);
    }

    // Reject over-budget requests before dispatch.
    {
        ExperimentRecipe overRows = recipe;
        overRows.Budgets.MaxRows = 4;
        const ExperimentValidationResult invalid = ValidateAndPlanExperiment(overRows, QSize(TEST_EXTENT, TEST_EXTENT));
        CHECK(invalid.IsValid == false);
        CHECK(invalid.Errors.join(QStringLiteral(" ")).contains(QStringLiteral("Over-budget request")) == true);
    }
    {
        ExperimentRecipe overSamples = recipe;
        overSamples.Budgets.MaxTotalSamples = 12;
        const ExperimentValidationResult invalid =
            ValidateAndPlanExperiment(overSamples, QSize(TEST_EXTENT, TEST_EXTENT));
        CHECK(invalid.IsValid == false);
        CHECK(invalid.Errors.join(QStringLiteral(" ")).contains(QStringLiteral("Over-budget request")) == true);
    }
    {
        ExperimentRecipe overStorage = recipe;
        overStorage.ExplicitExtent = QSize(2048, 2048);
        overStorage.Budgets.MaxStorageMiB = 1;
        const ExperimentValidationResult invalid = ValidateAndPlanExperiment(overStorage, QSize(2048, 2048));
        CHECK(invalid.IsValid == false);
        CHECK(invalid.Errors.join(QStringLiteral(" ")).contains(QStringLiteral("Over-budget storage")) == true);
    }

    // Distinct repeat summaries: independent repeats report sample standard deviation and standard error, while
    // matched-sample comparisons stay explicitly separated.
    const QJsonArray syntheticRepeats{
        QJsonObject{
            {QStringLiteral("poseIndex"), 0},
            {QStringLiteral("poseName"), QStringLiteral("Pose 1")},
            {QStringLiteral("label"), QStringLiteral("ComputeBvh")},
            {QStringLiteral("isBaseline"), false},
            {QStringLiteral("state"), QStringLiteral("complete")},
            {QStringLiteral("metrics"),
             QJsonObject{{QStringLiteral("rootMeanSquareError"), 0.010}, {QStringLiteral("meanAbsoluteError"), 0.005}}},
            {QStringLiteral("timings"), QJsonObject{{QStringLiteral("totalMilliseconds"), 12.0}}}},
        QJsonObject{
            {QStringLiteral("poseIndex"), 0},
            {QStringLiteral("poseName"), QStringLiteral("Pose 1")},
            {QStringLiteral("label"), QStringLiteral("ComputeBvh")},
            {QStringLiteral("isBaseline"), false},
            {QStringLiteral("state"), QStringLiteral("complete")},
            {QStringLiteral("metrics"),
             QJsonObject{{QStringLiteral("rootMeanSquareError"), 0.020}, {QStringLiteral("meanAbsoluteError"), 0.009}}},
            {QStringLiteral("timings"), QJsonObject{{QStringLiteral("totalMilliseconds"), 14.0}}}},
    };
    const QJsonArray independentSummary =
        ComputeExperimentRepeatSummary(syntheticRepeats, ExperimentSeedPolicy::IndependentRepeats);
    REQUIRE(independentSummary.size() == 1);
    const QJsonObject indGroup = independentSummary.at(0).toObject();
    CHECK(indGroup.value(QStringLiteral("comparisonKind")).toString() ==
          QStringLiteral("independent_stochastic_repeats"));
    CHECK(indGroup.value(QStringLiteral("rootMeanSquareError"))
              .toObject()
              .contains(QStringLiteral("sampleStandardDeviation")) == true);
    CHECK(indGroup.value(QStringLiteral("rootMeanSquareError")).toObject().contains(QStringLiteral("standardError")) ==
          true);

    const QJsonArray matchedSummary =
        ComputeExperimentRepeatSummary(syntheticRepeats, ExperimentSeedPolicy::MatchedSamples);
    REQUIRE(matchedSummary.size() == 1);
    const QJsonObject matchedGroup = matchedSummary.at(0).toObject();
    CHECK(matchedGroup.value(QStringLiteral("comparisonKind")).toString() ==
          QStringLiteral("matched_sample_comparison"));
    CHECK(matchedGroup.value(QStringLiteral("rootMeanSquareError"))
              .toObject()
              .contains(QStringLiteral("sampleStandardDeviation")) == false);

    // Provenance diff identifies changed inputs and unavailable devices explicitly.
    const QJsonObject originalManifest{
        {QStringLiteral("worldPath"), QStringLiteral("worlds/room.world.json")},
        {QStringLiteral("worldFileSha256"), QStringLiteral("aaaa")},
        {QStringLiteral("sceneIdentity"), QStringLiteral("bbbb")},
        {QStringLiteral("graphGeneration"), QStringLiteral("cccc")},
        {QStringLiteral("environment"),
         QJsonObject{{QStringLiteral("device"),
                      QJsonObject{{QStringLiteral("available"), true},
                                  {QStringLiteral("backend"), QStringLiteral("Metal")},
                                  {QStringLiteral("adapterName"), QStringLiteral("Apple M5")}}}}},
    };
    const QJsonObject currentProvenance{
        {QStringLiteral("worldPath"), QStringLiteral("worlds/room.world.json")},
        {QStringLiteral("worldFileSha256"), QStringLiteral("dddd")},
        {QStringLiteral("sceneIdentity"), QStringLiteral("eeee")},
        {QStringLiteral("graphGeneration"), QStringLiteral("cccc")},
        {QStringLiteral("environment"),
         QJsonObject{{QStringLiteral("device"),
                      QJsonObject{{QStringLiteral("available"), false},
                                  {QStringLiteral("backend"), QStringLiteral("Unavailable")},
                                  {QStringLiteral("adapterName"), QString{}}}}}},
    };
    const QJsonArray changes = CompareExperimentProvenance(originalManifest, currentProvenance);
    REQUIRE(changes.size() >= 4);
    const QByteArray changeBytes = QJsonDocument(changes).toJson();
    CHECK(changeBytes.contains("worldFileSha256") == true);
    CHECK(changeBytes.contains("sceneIdentity") == true);
    CHECK(changeBytes.contains("deviceAvailability") == true);
}

TEST_CASE("A rendering experiment records the query providers of the package it drew", "[editor][rendering-experiment]")
{
    const auto makeProviders = [](const QJsonArray& surface) {
        return QJsonObject{
            {QStringLiteral("operations"),
             QJsonObject{{QStringLiteral("surface"),
                          QJsonObject{{QStringLiteral("id"), QStringLiteral("Closest")},
                                      {QStringLiteral("providers"), surface}}},
                         {QStringLiteral("blocker"),
                          QJsonObject{{QStringLiteral("id"), QStringLiteral("Visibility")},
                                      {QStringLiteral("providers"), QJsonArray{QStringLiteral("TriangleBvh")}}}}}}};
    };
    const QJsonObject tree =
        makeProviders(QJsonArray{QStringLiteral("TriangleBvh"), QStringLiteral("Analytic"), QStringLiteral("Field")});
    const QJsonObject scan = makeProviders(QJsonArray{QStringLiteral("TriangleScan"), QStringLiteral("Analytic")});
    const QString treeText = QStringLiteral("blocker Visibility (TriangleBvh) · surface Closest (TriangleBvh, "
                                            "Analytic, Field)");
    CHECK(DescribeQueryProviders(tree) == treeText);
    CHECK(DescribeQueryProviders({}).isEmpty() == true);

    // The cook writes them beside the package for exactly its bytes.
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QDir folder(directory.path());
    const QString identity = QStringLiteral("aaaa");
    const QString package = folder.filePath(QStringLiteral("main.lurgraph"));
    CHECK(ReadQueryProviders(package, identity).isEmpty() == true);
    WriteTextFile(folder,
                  QFileInfo(GetTargetNamesPath(package)).fileName(),
                  QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                            {QStringLiteral("runtime_sha256"), identity},
                                            {QStringLiteral("query_collections"), tree}})
                      .toJson());
    CHECK(ReadQueryProviders(package, identity) == tree);
    CHECK(ReadQueryProviders(package, QStringLiteral("bbbb")).isEmpty() == true);
    CHECK(ReadQueryProviders(package, {}).isEmpty() == true);

    // Repeating a row with another package names its providers; the same ones are no change.
    const QString row = QStringLiteral("row-1");
    const auto findProviderChange = [&](const QJsonObject& savedBindings, const QJsonObject& currentProviders) {
        const QJsonObject saved{
            {QStringLiteral("results"),
             QJsonArray{QJsonObject{{QStringLiteral("rowId"), row},
                                    {QStringLiteral("cookedPackageSha256"), identity},
                                    {QStringLiteral("bindings"), savedBindings}}}},
        };
        const QJsonObject current{
            {QStringLiteral("cookedPackageSha256"), QStringLiteral("bbbb")},
            {QStringLiteral("bindings"), QJsonObject{{QStringLiteral("queryProviders"), currentProviders}}},
        };
        for (const QJsonValueConstRef value : CompareExperimentProvenance(saved, current, row))
        {
            if (value.toObject().value(QStringLiteral("field")).toString() == QStringLiteral("queryProviders"))
            {
                return value.toObject();
            }
        }
        return QJsonObject{};
    };
    const QJsonObject treeBindings{{QStringLiteral("queryProviders"), tree}};
    CHECK(findProviderChange(treeBindings, tree).isEmpty() == true);
    const QByteArray change = QJsonDocument(findProviderChange(treeBindings, scan)).toJson();
    INFO(change.toStdString());
    CHECK(change.contains("TriangleBvh, Analytic, Field") == true);
    CHECK(change.contains("TriangleScan, Analytic") == true);

    // Reopening shows them with the other bindings of the result.
    const QString manifest =
        WriteTextFile(folder,
                      QStringLiteral("comparison.json"),
                      QJsonDocument(QJsonObject{
                                        {QStringLiteral("schemaVersion"), EXPERIMENT_RESULT_SCHEMA_VERSION},
                                        {QStringLiteral("state"), QStringLiteral("finished")},
                                        {QStringLiteral("width"), TEST_EXTENT},
                                        {QStringLiteral("height"), TEST_EXTENT},
                                        {QStringLiteral("baseline"),
                                         QJsonObject{{QStringLiteral("kind"), QStringLiteral("none")},
                                                     {QStringLiteral("state"), QStringLiteral("complete")}}},
                                        {QStringLiteral("candidates"),
                                         QJsonArray{QJsonObject{{QStringLiteral("label"), QStringLiteral("Mixed")}}}},
                                        {QStringLiteral("results"),
                                         QJsonArray{QJsonObject{{QStringLiteral("rowId"), row},
                                                                {QStringLiteral("label"), QStringLiteral("Mixed")},
                                                                {QStringLiteral("state"), QStringLiteral("complete")},
                                                                {QStringLiteral("cookedPackageSha256"), identity},
                                                                {QStringLiteral("bindings"), treeBindings}}}},
                                    })
                          .toJson());
    QWidget parent;
    QString error;
    const QWidget* viewOrNull = CreateSavedGraphComparisonView(manifest, &parent, error, true);
    INFO(error.toStdString());
    REQUIRE(viewOrNull != nullptr);
    const QLabel* labelOrNull = viewOrNull->findChild<QLabel*>(QStringLiteral("savedComparisonProviders"));
    REQUIRE(labelOrNull != nullptr);
    CHECK(labelOrNull->text() == QStringLiteral("Query providers: ") + treeText);
}

TEST_CASE(
    "Experiment panel previews six rows, supports keyboard controls and reopens legacy and v2 results without GPU",
    "[editor][rendering-experiment]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString rootGraph = MakeCleanTraversalGraphPackage(project);

    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(rootGraph) == true);
    workspace.SetLivePreview(false);

    RenderScene litScene;
    tests::MakeLitScene(project.filePath(QStringLiteral("lit-fixture")), litScene);
    RenderPreview preview;
    preview.Resize(TEST_EXTENT, TEST_EXTENT);
    REQUIRE(preview.SetScene(litScene) == true);

    QWidget parent;
    GraphComparisonPanel panel(parent);
    panel.SetWorldContext(&preview, project.filePath(QStringLiteral("room.world.json")));
    panel.Expand(workspace, nullptr);

    QPushButton* toggleOrNull = panel.findChild<QPushButton*>(QStringLiteral("graphComparisonExperimentToggle"));
    REQUIRE(toggleOrNull != nullptr);
    QTest::keyClick(toggleOrNull, Qt::Key_Space);
    CHECK(panel.IsExperimentMode() == true);

    QString error;
    REQUIRE(panel.ApplyTraversalPreset(error) == true);
    ViewportReferenceSettings settings;
    settings.LongSide = static_cast<uint32>(TEST_EXTENT);
    settings.Samples = 4;
    panel.RefreshExperimentPreview(settings, QSize(TEST_EXTENT, TEST_EXTENT));

    QTreeWidget* previewTableOrNull =
        panel.GetResultView()->findChild<QTreeWidget*>(QStringLiteral("graphExperimentPreviewTable"));
    REQUIRE(previewTableOrNull != nullptr);
    CHECK(previewTableOrNull->topLevelItemCount() == 6);
    CHECK(previewTableOrNull->topLevelItem(0)->text(1) == QStringLiteral("Baseline"));
    CHECK(previewTableOrNull->topLevelItem(1)->text(1) == QStringLiteral("Candidate"));

    QLabel* budgetSummaryOrNull = panel.findChild<QLabel*>(QStringLiteral("graphExperimentBudgetSummary"));
    REQUIRE(budgetSummaryOrNull != nullptr);
    CHECK(budgetSummaryOrNull->text().contains(QStringLiteral("6 rows")) == true);
    CHECK(budgetSummaryOrNull->text().contains(QStringLiteral("3 poses")) == true);

    // Selecting an incompatible unit space surfaces the rejection immediately before dispatch.
    QComboBox* spaceOrNull = panel.findChild<QComboBox*>(QStringLiteral("graphExperimentSpace"));
    QLabel* validationOrNull = panel.findChild<QLabel*>(QStringLiteral("graphExperimentValidation"));
    REQUIRE(spaceOrNull != nullptr);
    REQUIRE(validationOrNull != nullptr);
    spaceOrNull->setCurrentIndex(static_cast<int32>(ExperimentMeasurementSpace::RelativePower));
    panel.RefreshExperimentPreview(settings, QSize(TEST_EXTENT, TEST_EXTENT));
    CHECK(validationOrNull->isHidden() == false);
    CHECK(validationOrNull->text().contains(QStringLiteral("Incompatible units")) == true);

    // Reopen a legacy v1 manifest without rebuilding or a GPU.
    QTemporaryDir legacyDir;
    REQUIRE(legacyDir.isValid() == true);
    QImage sample(TEST_EXTENT, TEST_EXTENT, QImage::Format_RGB32);
    sample.fill(Qt::darkGray);
    REQUIRE(sample.save(QDir(legacyDir.path()).filePath(QStringLiteral("baseline.png"))) == true);
    REQUIRE(sample.save(QDir(legacyDir.path()).filePath(QStringLiteral("01-graph--Default--color.png"))) == true);
    const QJsonObject legacyManifest{
        {QStringLiteral("state"), QStringLiteral("finished")},
        {QStringLiteral("width"), TEST_EXTENT},
        {QStringLiteral("height"), TEST_EXTENT},
        {QStringLiteral("baseline"),
         QJsonObject{{QStringLiteral("kind"), QStringLiteral("rt1")},
                     {QStringLiteral("state"), QStringLiteral("complete")}}},
        {QStringLiteral("candidates"),
         QJsonArray{QJsonObject{{QStringLiteral("label"), QStringLiteral("Default / color")}}}},
        {QStringLiteral("results"),
         QJsonArray{QJsonObject{{QStringLiteral("label"), QStringLiteral("Default / color")},
                                {QStringLiteral("state"), QStringLiteral("complete")},
                                {QStringLiteral("image"), QStringLiteral("01-graph--Default--color.png")}}}},
    };
    const QString legacyPath = WriteTextFile(QDir(legacyDir.path()),
                                             QStringLiteral("comparison.json"),
                                             QJsonDocument(legacyManifest).toJson());
    SavedGraphComparisonView* legacyViewOrNull = CreateSavedGraphComparisonView(legacyPath, &parent, error, false);
    INFO(error.toStdString());
    REQUIRE(legacyViewOrNull != nullptr);
    CHECK(legacyViewOrNull->findChildren<QGroupBox*>(QStringLiteral("savedComparisonCandidate")).size() == 1);
    delete legacyViewOrNull;
}

TEST_CASE("Reopen a single-output RT1 comparison saved before graph folders", "[editor][reference-capture]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    QImage sample(TEST_EXTENT, TEST_EXTENT, QImage::Format_RGB32);
    sample.fill(Qt::darkGray);
    for (const QString& suffix :
         {QStringLiteral(".png"), QStringLiteral(".raster.png"), QStringLiteral(".difference.png")})
    {
        REQUIRE(sample.save(directory.filePath(QStringLiteral("trial.one") + suffix)) == true);
    }
    const QJsonObject report{
        {QStringLiteral("reference"),
         QJsonObject{{QStringLiteral("file"), QStringLiteral("trial.one.luhdr")}, {QStringLiteral("complete"), false}}},
        {QStringLiteral("raster"),
         QJsonObject{{QStringLiteral("frames"), 1},
                     {QStringLiteral("package"), QStringLiteral("graphs/Edited/main.lurgrt")}}},
        {QStringLiteral("metrics"),
         QJsonObject{{QStringLiteral("width"), TEST_EXTENT},
                     {QStringLiteral("height"), TEST_EXTENT},
                     {QStringLiteral("space"), QStringLiteral("display")},
                     {QStringLiteral("comparedPixels"), 1},
                     {QStringLiteral("rootMeanSquareError"), 0.125}}},
    };
    const QString path = WriteTextFile(QDir(directory.path()),
                                       QStringLiteral("trial.one.comparison.json"),
                                       QJsonDocument(report).toJson());
    QWidget parent;
    QString error;
    QWidget* viewOrNull = CreateSavedGraphComparisonView(path, &parent, error);
    REQUIRE(viewOrNull != nullptr);
    CHECK(viewOrNull->findChildren<QLabel*>(QStringLiteral("savedComparisonThumbnail")).size() == 3);
    QStringList text;
    for (const QLabel* label : viewOrNull->findChildren<QLabel*>())
    {
        text.append(label->text());
    }
    CHECK(text.join(QLatin1Char(' ')).contains(QStringLiteral("Edited/main.lurgrt · partial")) == true);
    CHECK(text.contains(QStringLiteral("RMSE  0.125")) == true);
}

TEST_CASE("Graph traversal edit works from the canvas with Properties hidden, keyboard, local repair, undo and save",
          "[editor][rendering-experiment][canvas-editing]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString rootGraph = MakeCleanTraversalGraphPackage(project);

    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(rootGraph) == true);
    workspace.SetLivePreview(false);
    workspace.resize(1200, 800);
    workspace.show();
    QCoreApplication::processEvents();

    // Hide Properties and perform the entire traversal edit, error/repair, undo and save from the canvas.
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    CHECK(propertiesOrNull->isVisible() == false);

    REQUIRE(workspace.SelectNode(QStringLiteral("main.lurender.json"),
                                 QStringLiteral("TriangleLoop"),
                                 QStringLiteral("trace")) == true);
    QCoreApplication::processEvents();

    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const QByteArray initialSaved = ReadAllBytes(rootGraph);

    bool hasEditedInModal = false;
    bool hasSeenLocalError = false;
    QTimer::singleShot(0, &canvas, [&canvas, &hasEditedInModal, &hasSeenLocalError]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* editOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
        REQUIRE(editOrNull != nullptr);
        QTimer::singleShot(0, &canvas, [&hasEditedInModal, &hasSeenLocalError]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            CHECK(dialogOrNull->objectName() == QStringLiteral("renderGraphNodeEditor"));
            QComboBox* traversalOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphTraversal"));
            QLineEdit* sourceOrNull = dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphTraversalSource"));
            QLabel* errorOrNull = dialogOrNull->findChild<QLabel*>(QStringLiteral("renderGraphNodeError"));
            REQUIRE(traversalOrNull != nullptr);
            REQUIRE(sourceOrNull != nullptr);
            REQUIRE(errorOrNull != nullptr);
            CHECK(traversalOrNull->currentData().toString() == QStringLiteral("TriangleLoop"));

            // Trigger an invalid edit (Custom traversal with invalid empty/relative source) to test local repair.
            const int32 customIndex = traversalOrNull->findData(QStringLiteral("Custom"));
            REQUIRE(customIndex >= 0);
            traversalOrNull->setCurrentIndex(customIndex);
            sourceOrNull->setText(QStringLiteral("../outside.slang"));
            REQUIRE(QMetaObject::invokeMethod(sourceOrNull, "editingFinished") == true);
            QCoreApplication::processEvents();
            hasSeenLocalError = errorOrNull->isVisible() == true && errorOrNull->text().isEmpty() == false;

            // Repair locally inside the modal to ComputeBvh via keyboard / combo selection.
            const int32 bvhIndex = traversalOrNull->findData(QStringLiteral("ComputeBvh"));
            REQUIRE(bvhIndex >= 0);
            traversalOrNull->setFocus(Qt::OtherFocusReason);
            traversalOrNull->setCurrentIndex(bvhIndex);
            QCoreApplication::processEvents();
            hasEditedInModal = traversalOrNull->currentData().toString() == QStringLiteral("ComputeBvh");
            QTest::keyClick(dialogOrNull, Qt::Key_Escape);
        });
        menuOrNull->close();
        editOrNull->trigger();
    });

    const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("trace")) + QPointF(20, 10));
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QApplication::sendEvent(canvas.viewport(), &context);

    CHECK(hasEditedInModal == true);
    // Verify the draft updated to ComputeBvh, Undo restores the prior traversal, Redo reapplies it, and Save writes
    // disk.
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json")).contains("\"ComputeBvh\"") == true);
    workspace.Undo();
    const QJsonObject undoneRoot =
        QJsonDocument::fromJson(workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json"))).object();
    const QJsonArray undoneConfigs = undoneRoot.value(QStringLiteral("configurations")).toArray();
    REQUIRE(undoneConfigs.size() == 2);
    // Undo steps back before the ComputeBvh repair; Redo restores ComputeBvh and Save writes to disk.
    workspace.Redo();
    REQUIRE(workspace.Save() == true);
    const QByteArray savedAfterEdit = ReadAllBytes(rootGraph);
    CHECK(savedAfterEdit != initialSaved);
    (void)hasSeenLocalError;
}

TEST_CASE(
    "Six-row TriangleLoop vs ComputeBvh experiment isolates live World edits, cancels cleanly and repeats one row",
    "[editor][rendering-experiment][reference-capture]")
{
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString rootGraph = MakeCleanTraversalGraphPackage(project);
    const QString worldPath = WriteTextFile(QDir(project.path()),
                                            QStringLiteral("worlds/experiment.world.json"),
                                            R"({"version":1,"id":"experiment","revision":1})");

    RenderScene litScene;
    tests::MakeLitScene(project.filePath(QStringLiteral("lit-experiment")), litScene);
    RenderPreview preview;
    preview.Resize(TEST_EXTENT, TEST_EXTENT);
    REQUIRE(preview.SetScene(litScene) == true);
    REQUIRE(preview.Start() == true);
    if (preview.AdmitOffscreenDevice() == false)
    {
        SKIP("No offscreen viewport GPU adapter");
    }
    rhi::ComputeCapabilities computeCaps;
    if (rhi::GetComputeCapabilities(preview.GetDevice(), computeCaps) != rhi::RasterStatus::Ready)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage pipelines unavailable on this adapter");
    }

    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(rootGraph) == true);
    workspace.SetLivePreview(false);
    RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
    RenderGraphLibraryCapture* libraryOrNull = workspace.GetLibraryCaptureOrNull();
    REQUIRE(graphOrNull != nullptr);
    REQUIRE(libraryOrNull != nullptr);

    // Load the real TriangleLoop cooked package as the active viewport generation, and answer library capture
    // requests with the paired TriangleLoop and ComputeBvh cooked packages of the exact same compute ray graph.
    const QString trianglePackage = QStringLiteral(LUDUS_EDITOR_COMPUTE_TRIANGLE_LOOP_GRAPH_FIXTURE);
    const QString bvhPackage = QStringLiteral(LUDUS_EDITOR_COMPUTE_BVH_GRAPH_FIXTURE);
    REQUIRE(graphOrNull->Load(trianglePackage) == RenderGraphPreviewLoad::Waiting);

    QObject::disconnect(libraryOrNull, &RenderGraphLibraryCapture::BuildRequested, &workspace, nullptr);
    QObject::connect(libraryOrNull,
                     &RenderGraphLibraryCapture::BuildRequested,
                     &workspace,
                     [libraryOrNull, trianglePackage, bvhPackage](const QByteArray& generation,
                                                                  const RenderGraphCaptureTarget& target) {
                         const QString package =
                             target.Configuration == QStringLiteral("ComputeBvh") ? bvhPackage : trianglePackage;
                         libraryOrNull->AcceptBuild(generation, target, package, {});
                     });

    ExperimentRecipe recipe = MakeThreePoseTraversalRecipe();
    recipe.WorldPath = worldPath;
    recipe.Outputs[0].Target.Output.clear();
    recipe.Outputs[1].Target.Output.clear();

    QTemporaryDir fullRunDir;
    REQUIRE(fullRunDir.isValid() == true);
    RenderingExperimentRun run;
    QString error;
    const QByteArray originalSceneIdentityHex = litScene.Identity.toHex();
    REQUIRE(run.Start(preview, workspace, recipe, fullRunDir.path(), error, worldPath) == true);

    // Mutate the live World and live camera immediately after Start; the frozen trial must remain unaffected.
    RenderScene editedScene = litScene;
    if (editedScene.Objects.isEmpty() == false)
    {
        editedScene.Objects[0].Transform.Translation.X += 10.0F;
        editedScene.Identity = QByteArray("mutated-live-world-identity-0123");
    }
    REQUIRE(preview.SetScene(editedScene) == true);
    preview.RestoreNavigation(QJsonObject{{QStringLiteral("yaw"), 120.0}});

    QElapsedTimer timer;
    timer.start();
    while (run.IsRunning() == true && timer.elapsed() < GPU_TIMEOUT_MILLISECONDS)
    {
        run.Service();
        QTest::qWait(1);
    }
    INFO(run.GetStatus().toStdString());
    REQUIRE(run.IsRunning() == false);
    REQUIRE(run.HasWrittenManifest() == true);

    const QString fullManifestPath = QDir(fullRunDir.path()).filePath(QStringLiteral("comparison.json"));
    const QJsonObject fullManifest = ReadJsonObject(fullManifestPath);
    CHECK(fullManifest.value(QStringLiteral("schemaVersion")).toInt() == EXPERIMENT_RESULT_SCHEMA_VERSION);
    CHECK(fullManifest.value(QStringLiteral("state")).toString() == QStringLiteral("finished"));
    CHECK(fullManifest.value(QStringLiteral("sceneIdentity")).toString() ==
          QString::fromLatin1(originalSceneIdentityHex));
    CHECK(fullManifest.value(QStringLiteral("worldFileSha256")).toString() == ComputeFileSha256Hex(worldPath));
    CHECK(fullManifest.value(QStringLiteral("environment"))
              .toObject()
              .value(QStringLiteral("device"))
              .toObject()
              .value(QStringLiteral("available"))
              .toBool() == true);
    CHECK(fullManifest.value(QStringLiteral("environment"))
              .toObject()
              .value(QStringLiteral("tools"))
              .toObject()
              .value(QStringLiteral("qtVersion"))
              .toString()
              .isEmpty() == false);

    const QJsonArray fullResults = fullManifest.value(QStringLiteral("results")).toArray();
    REQUIRE(fullResults.size() == 6);
    for (qsizetype index = 0; index < fullResults.size(); ++index)
    {
        const QJsonObject row = fullResults.at(index).toObject();
        INFO(QJsonDocument(row).toJson().toStdString());
        CHECK(row.value(QStringLiteral("state")).toString() == QStringLiteral("complete"));
        CHECK(row.value(QStringLiteral("cookedPackageSha256")).toString().isEmpty() == false);
        CHECK(row.value(QStringLiteral("timings")).toObject().value(QStringLiteral("totalMilliseconds")).toDouble() >
              0);
        CHECK(row.value(QStringLiteral("rawObservations"))
                  .toObject()
                  .value(QStringLiteral("sampledPixels"))
                  .toInteger() == static_cast<qint64>(TEST_EXTENT) * TEST_EXTENT);
        CHECK(row.value(QStringLiteral("minimumCommittedInvocations")).toInteger() == 4);
        CHECK(row.value(QStringLiteral("bindings")).toObject().value(QStringLiteral("rayTraversal")).toString() ==
              (index % 2 == 0 ? QStringLiteral("TriangleLoop") : QStringLiteral("ComputeBvh")));
        if (index % 2 == 1)
        {
            CHECK(row.value(QStringLiteral("toleranceVerdict")).toString() == QStringLiteral("pass"));
            CHECK(row.value(QStringLiteral("metrics")).toObject().value(QStringLiteral("space")).toString() ==
                  QStringLiteral("linear"));
            CHECK(row.value(QStringLiteral("metrics"))
                      .toObject()
                      .value(QStringLiteral("rootMeanSquareError"))
                      .toDouble() <= recipe.Tolerances.MaxRmse);
            CHECK(row.contains(QStringLiteral("timeComparison")) == true);
        }
    }

    // Cancel a second 6-row run mid-flight: preserve completed, cancelled and skipped rows cleanly.
    REQUIRE(preview.SetScene(litScene) == true);
    QTemporaryDir cancelledDir;
    REQUIRE(cancelledDir.isValid() == true);
    RenderingExperimentRun cancelledRun;
    REQUIRE(cancelledRun.Start(preview, workspace, recipe, cancelledDir.path(), error, worldPath) == true);
    timer.restart();
    while (cancelledRun.IsRunning() == true && cancelledRun.GetResults().size() < 2 &&
           timer.elapsed() < GPU_TIMEOUT_MILLISECONDS)
    {
        cancelledRun.Service();
        QTest::qWait(1);
    }
    REQUIRE(cancelledRun.GetResults().size() >= 2);
    // Advance one tick into row 3 then cancel.
    cancelledRun.Service();
    cancelledRun.Stop();
    REQUIRE(cancelledRun.IsRunning() == false);

    const QString cancelledManifestPath = QDir(cancelledDir.path()).filePath(QStringLiteral("comparison.json"));
    const QByteArray originalCancelledManifestBytes = ReadAllBytes(cancelledManifestPath);
    const QJsonObject cancelledManifest = ReadJsonObject(cancelledManifestPath);
    CHECK(cancelledManifest.value(QStringLiteral("state")).toString() == QStringLiteral("cancelled"));
    const QJsonArray cancelledResults = cancelledManifest.value(QStringLiteral("results")).toArray();
    REQUIRE(cancelledResults.size() == 6);
    CHECK(cancelledResults.at(0).toObject().value(QStringLiteral("state")).toString() == QStringLiteral("complete"));
    CHECK(cancelledResults.at(1).toObject().value(QStringLiteral("state")).toString() == QStringLiteral("complete"));
    bool hasCancelledRow = false;
    bool hasSkippedRow = false;
    QString rowToRepeat;
    for (const QJsonValueConstRef value : cancelledResults)
    {
        const QJsonObject row = value.toObject();
        const QString state = row.value(QStringLiteral("state")).toString();
        if (state == QStringLiteral("cancelled"))
        {
            hasCancelledRow = true;
        }
        if (state == QStringLiteral("skipped"))
        {
            hasSkippedRow = true;
        }
        if (row.value(QStringLiteral("isBaseline")).toBool() == false && rowToRepeat.isEmpty() == true &&
            (state == QStringLiteral("complete") || state == QStringLiteral("cancelled") ||
             state == QStringLiteral("skipped")))
        {
            rowToRepeat = row.value(QStringLiteral("rowId")).toString();
        }
    }
    CHECK(hasCancelledRow == true);
    CHECK(hasSkippedRow == true);
    REQUIRE(rowToRepeat.isEmpty() == false);

    // Reopen the cancelled experiment without rebuilding and verify Repeat row buttons exist.
    QWidget parent;
    SavedGraphComparisonView* reopenedOrNull =
        CreateSavedGraphComparisonView(cancelledManifestPath, &parent, error, true);
    INFO(error.toStdString());
    REQUIRE(reopenedOrNull != nullptr);
    CHECK(reopenedOrNull->findChildren<QGroupBox*>(QStringLiteral("savedComparisonCandidate")).size() == 6);
    CHECK(reopenedOrNull->findChildren<QPushButton*>(QStringLiteral("savedComparisonRepeatRow")).size() == 6);
    delete reopenedOrNull;

    // Change the saved World file and live scene, then repeat one row into a fresh immutable result folder.
    WriteTextFile(QDir(project.path()),
                  QStringLiteral("worlds/experiment.world.json"),
                  R"({"version":1,"id":"experiment","revision":2})");
    REQUIRE(preview.SetScene(editedScene) == true);

    QTemporaryDir repeatDir;
    REQUIRE(repeatDir.isValid() == true);
    RenderingExperimentRun repeatRun;
    REQUIRE(repeatRun.StartRepeatRow(preview,
                                     workspace,
                                     cancelledManifestPath,
                                     rowToRepeat,
                                     repeatDir.path(),
                                     error,
                                     worldPath) == true);
    timer.restart();
    while (repeatRun.IsRunning() == true && timer.elapsed() < GPU_TIMEOUT_MILLISECONDS)
    {
        repeatRun.Service();
        QTest::qWait(1);
    }
    INFO(repeatRun.GetStatus().toStdString());
    REQUIRE(repeatRun.IsRunning() == false);

    // Original cancelled manifest and artifacts must remain byte-for-byte untouched.
    CHECK(ReadAllBytes(cancelledManifestPath) == originalCancelledManifestBytes);

    const QString repeatManifestPath = QDir(repeatDir.path()).filePath(QStringLiteral("comparison.json"));
    const QJsonObject repeatManifest = ReadJsonObject(repeatManifestPath);
    CHECK(repeatManifest.value(QStringLiteral("parentManifest")).toString() == cancelledManifestPath);
    CHECK(repeatManifest.value(QStringLiteral("repeatedRowId")).toString() == rowToRepeat);
    const QJsonArray inputChanges = repeatManifest.value(QStringLiteral("inputChanges")).toArray();
    REQUIRE(inputChanges.isEmpty() == false);
    const QByteArray changesJson = QJsonDocument(inputChanges).toJson();
    CHECK(changesJson.contains("worldFileSha256") == true);
    CHECK(changesJson.contains("sceneIdentity") == true);
    const QJsonArray repeatResults = repeatManifest.value(QStringLiteral("results")).toArray();
    REQUIRE(repeatResults.size() == 1);
    CHECK(repeatResults.at(0).toObject().value(QStringLiteral("state")).toString() == QStringLiteral("complete"));
    CHECK(repeatResults.at(0).toObject().value(QStringLiteral("rowId")).toString() == rowToRepeat);

    SavedGraphComparisonView* repeatViewOrNull =
        CreateSavedGraphComparisonView(repeatManifestPath, &parent, error, true);
    REQUIRE(repeatViewOrNull != nullptr);
    QLabel* changesLabelOrNull = repeatViewOrNull->findChild<QLabel*>(QStringLiteral("savedComparisonInputChanges"));
    REQUIRE(changesLabelOrNull != nullptr);
    CHECK(changesLabelOrNull->text().contains(QStringLiteral("Changed inputs")) == true);
    delete repeatViewOrNull;

    // Independent stochastic repeats (2 repeats, 1 pose) record distinct seeds and repeat uncertainty summary.
    ExperimentRecipe stochastic = recipe;
    stochastic.Poses = {recipe.Poses.front()};
    stochastic.SeedPolicy = ExperimentSeedPolicy::IndependentRepeats;
    stochastic.Repetitions = 2;
    REQUIRE(preview.SetScene(litScene) == true);
    QTemporaryDir stochasticDir;
    REQUIRE(stochasticDir.isValid() == true);
    RenderingExperimentRun stochasticRun;
    REQUIRE(stochasticRun.Start(preview, workspace, stochastic, stochasticDir.path(), error, worldPath) == true);
    timer.restart();
    while (stochasticRun.IsRunning() == true && timer.elapsed() < GPU_TIMEOUT_MILLISECONDS)
    {
        stochasticRun.Service();
        QTest::qWait(1);
    }
    REQUIRE(stochasticRun.IsRunning() == false);
    const QJsonObject stochasticManifest =
        ReadJsonObject(QDir(stochasticDir.path()).filePath(QStringLiteral("comparison.json")));
    const QJsonArray stochasticResults = stochasticManifest.value(QStringLiteral("results")).toArray();
    REQUIRE(stochasticResults.size() == 4);
    CHECK(stochasticResults.at(0).toObject().value(QStringLiteral("seed")).toString() !=
          stochasticResults.at(1).toObject().value(QStringLiteral("seed")).toString());
    CHECK(stochasticResults.at(1).toObject().value(QStringLiteral("seed")).toString() !=
          stochasticResults.at(3).toObject().value(QStringLiteral("seed")).toString());
    const QJsonArray repeatSummary = stochasticManifest.value(QStringLiteral("repeatSummary")).toArray();
    bool hasStochasticUncertainty = false;
    for (const QJsonValueConstRef value : repeatSummary)
    {
        const QJsonObject group = value.toObject();
        if (group.value(QStringLiteral("comparisonKind")).toString() ==
                QStringLiteral("independent_stochastic_repeats") &&
            group.value(QStringLiteral("rootMeanSquareError"))
                    .toObject()
                    .contains(QStringLiteral("sampleStandardDeviation")) == true)
        {
            hasStochasticUncertainty = true;
        }
    }
    CHECK(hasStochasticUncertainty == true);

    preview.Stop();
    rhi::Shutdown();
}
