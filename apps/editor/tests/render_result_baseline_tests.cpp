// Editor integration tests for RV5 render-variable result baselines (issue 3921).
// Exercises the same headless comparator as the CLI (`ludus render-graph save-baseline /
// list-baselines / compare-baseline`) including replay refusal, overwrite conflict,
// project relocation, capture comparison linkage, method allowlisting, corrupt files,
// zero denominator guards and deliberate energy bias.
#include "internal/render_result_baselines.h"
#include "render_script_fixture.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

namespace ludus::editor
{
namespace
{
using namespace render_script_tests;
using namespace foundation;

RenderScriptContext MakeContext(const QString& projectRoot)
{
    RenderScriptContext context;
    context.ProjectRoot = projectRoot;
    context.Graph = QStringLiteral("Main");
    context.Root = ROOT_PATH;
    context.Configuration = QStringLiteral("Default");
    context.Target = {GraphBindingTarget::World, WORLD_A};
    context.IsDrawing = true;
    return context;
}

RenderEvent MakeEvent()
{
    RenderEvent event;
    event.Attachment.Id = QStringLiteral("integrate_opening");
    event.Attachment.Source = QStringLiteral("scripts/integrate.luau");
    RenderEventBinding binding;
    binding.Variable = QStringLiteral("aperture_power");
    binding.Access = RenderVariableAccess::Write;
    event.Bindings.append(binding);
    return event;
}

QVector<RenderVariable> MakeVariables()
{
    RenderVariable variable;
    variable.Id = QStringLiteral("aperture_power");
    variable.Namespace = QStringLiteral("Aperture");
    variable.Name = QStringLiteral("Power");
    variable.Type = QStringLiteral("Float64");
    variable.Unit = QStringLiteral("W");
    return {variable};
}

RenderLogicReport MakeReport(float64 value, RenderLogicState state = RenderLogicState::Current, uint32 frame = 41)
{
    RenderLogicReport report;
    report.Id = QStringLiteral("integrate_opening");
    report.State = state;
    report.Runs = state == RenderLogicState::Unset ? 0 : 1;
    report.Source.Frame = frame;
    report.Source.Render = 17;
    report.Source.Revision = 7;
    report.Source.Generation = 3;
    report.Source.Sample = 256;
    report.Source.Epoch = 1;
    report.Outputs = {value};
    return report;
}

RenderBaselineMetadata MakeMetadata(const QString& name, const QString& methodId = QStringLiteral("exhaustive"))
{
    RenderBaselineMetadata metadata;
    metadata.Name = name;
    metadata.Label = QStringLiteral("Aperture power reference");
    metadata.MethodId = methodId;
    metadata.MethodRevision = 1;
    metadata.SceneFingerprint = QString(64, QLatin1Char('a'));
    metadata.DomainFingerprint = QString(64, QLatin1Char('b'));
    metadata.HasWavelengthNm = true;
    metadata.WavelengthNm = 550.0;
    metadata.Polarization = QStringLiteral("TE");
    metadata.ReceiverExtent = {1.0, 1.0};
    metadata.Quadrature = QStringLiteral("midpoint");
    metadata.HasSampleCount = true;
    metadata.SampleCount = 256;
    metadata.HasSeed = true;
    metadata.Seed = 42;
    return metadata;
}
} // namespace

TEST_CASE("Render baseline builder refuses replays, incomplete runs and nonfinite values", "[editor][render-baselines]")
{
    const RenderScriptContext context = MakeContext(QStringLiteral("/tmp/fake-project"));
    const RenderEvent event = MakeEvent();
    const QVector<RenderVariable> variables = MakeVariables();
    QJsonObject record;
    QString error;

    // Replay cannot be saved as a baseline.
    REQUIRE(BuildRenderBaselineRecord(context,
                                      event,
                                      MakeReport(0.5),
                                      variables,
                                      MakeMetadata(QStringLiteral("from-replay")),
                                      true,
                                      true,
                                      record,
                                      error) == false);
    CHECK(error.contains(QStringLiteral("replay"), Qt::CaseInsensitive) == true);

    // Incomplete states cannot be saved as baselines.
    for (const RenderLogicState state :
         {RenderLogicState::Unset, RenderLogicState::Pending, RenderLogicState::Failed, RenderLogicState::Blocked})
    {
        REQUIRE(BuildRenderBaselineRecord(context,
                                          event,
                                          MakeReport(0.5, state),
                                          variables,
                                          MakeMetadata(QStringLiteral("incomplete")),
                                          false,
                                          true,
                                          record,
                                          error) == false);
    }

    // Nonfinite value is rejected.
    REQUIRE(BuildRenderBaselineRecord(context,
                                      event,
                                      MakeReport(std::numeric_limits<float64>::quiet_NaN()),
                                      variables,
                                      MakeMetadata(QStringLiteral("nan-value")),
                                      false,
                                      true,
                                      record,
                                      error) == false);

    // Valid completed run maps variable ID and unit without live contexts or absolute paths.
    REQUIRE(BuildRenderBaselineRecord(context,
                                      event,
                                      MakeReport(0.42),
                                      variables,
                                      MakeMetadata(QStringLiteral("valid")),
                                      false,
                                      true,
                                      record,
                                      error) == true);
    const QJsonArray fields = record.value(QStringLiteral("fields")).toArray();
    REQUIRE(fields.size() == 1);
    CHECK(fields.at(0).toObject().value(QStringLiteral("id")).toString() == QStringLiteral("aperture_power"));
    CHECK(fields.at(0).toObject().value(QStringLiteral("unit")).toString() == QStringLiteral("W"));
    CHECK(record.contains(QStringLiteral("deviceHandle")) == false);
    CHECK(record.value(QStringLiteral("provenance")).toObject().value(QStringLiteral("target")).toString() == WORLD_A);
}

TEST_CASE("Render baseline name suggestion avoids collisions", "[editor][render-baselines]")
{
    RenderBaselineEntry entry;
    entry.Name = QStringLiteral("integrate_opening-f41");
    entry.IsValid = true;
    RenderScriptRender render;
    render.Frame = 41;
    const QString suggested = SuggestRenderBaselineName(QStringLiteral("integrate_opening"), {entry}, render);
    CHECK(suggested != entry.Name);
    CHECK(suggested == QStringLiteral("integrate_opening-f41-2"));
}

TEST_CASE("Render baseline dialogs render and enforce replay guard", "[editor][render-baselines]")
{
    QTemporaryDir container;
    REQUIRE(container.isValid() == true);
    const QString projectPath = container.filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const ToolingPaths tooling = GetRealTooling();
    const RenderScriptContext context = MakeContext(projectPath);
    const RenderEvent event = MakeEvent();
    const QVector<RenderVariable> variables = MakeVariables();
    const RenderLogicReport report = MakeReport(0.42);

    RenderBaselineMetadata metadata;
    metadata.Name = QStringLiteral("exhaustive-pec");
    metadata.Fields = BuildRenderBaselineFields(event, report, variables);
    metadata.Fields[0].HasAbsoluteTolerance = true;
    metadata.Fields[0].AbsoluteTolerance = 0.01;
    metadata.Fields[0].HasRelativeTolerance = true;
    metadata.Fields[0].RelativeTolerance = 0.02;
    QJsonObject record;
    QString error;
    REQUIRE(BuildRenderBaselineRecord(context, event, report, variables, metadata, false, true, record, error) == true);
    QString savedPath;
    bool hasConflict = false;
    REQUIRE(SaveRenderResultBaseline(tooling,
                                     projectPath,
                                     record,
                                     metadata.Name,
                                     false,
                                     QString(),
                                     savedPath,
                                     error,
                                     hasConflict) == true);

    RenderBaselineSaveDialog saveDialog(tooling, context, event, report, variables, false);
    saveDialog.show();
    QLineEdit* nameEditOrNull = saveDialog.findChild<QLineEdit*>(QStringLiteral("renderBaselineName"));
    REQUIRE(nameEditOrNull != nullptr);
    CHECK(nameEditOrNull->text() == QStringLiteral("integrate_opening-f41"));

    RenderBaselineCompareDialog compareDialog(tooling, context, event, report, variables, false);
    compareDialog.show();
    QPushButton* compareButtonOrNull =
        compareDialog.findChild<QPushButton*>(QStringLiteral("renderBaselineCompareAccept"));
    REQUIRE(compareButtonOrNull != nullptr);
    compareButtonOrNull->click();
    QPlainTextEdit* outputOrNull =
        compareDialog.findChild<QPlainTextEdit*>(QStringLiteral("renderBaselineCompareOutput"));
    REQUIRE(outputOrNull != nullptr);
    INFO(outputOrNull->toPlainText().toStdString());
    CHECK(outputOrNull->toPlainText().contains(QStringLiteral("Verdict: Pass")) == true);
}

TEST_CASE("Render baseline round trips across project relocation and compares via shared CLI",
          "[editor][render-baselines]")
{
    QTemporaryDir container;
    REQUIRE(container.isValid() == true);
    const QString projectPath = container.filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    WriteFixture(QDir(projectPath).filePath(QStringLiteral("captures/run-01/comparison.json")),
                 QByteArrayLiteral("{\"schemaVersion\":1,\"baseline\":{\"kind\":\"rt1\"}}"));

    const ToolingPaths tooling = GetRealTooling();
    const RenderScriptContext context = MakeContext(projectPath);
    const RenderEvent event = MakeEvent();
    const QVector<RenderVariable> variables = MakeVariables();
    RenderBaselineMetadata metadata = MakeMetadata(QStringLiteral("exhaustive-pec"));
    metadata.Fields = BuildRenderBaselineFields(event, MakeReport(0.5), variables);
    REQUIRE(metadata.Fields.size() == 1);
    metadata.Fields[0].HasAbsoluteTolerance = true;
    metadata.Fields[0].AbsoluteTolerance = 0.01;
    metadata.Fields[0].HasRelativeTolerance = true;
    metadata.Fields[0].RelativeTolerance = 0.02;
    metadata.Fields[0].HasUncertainty = true;
    metadata.Fields[0].Uncertainty = 0.001;

    QJsonObject baselineRecord;
    QString error;
    REQUIRE(BuildRenderBaselineRecord(context,
                                      event,
                                      MakeReport(0.5),
                                      variables,
                                      metadata,
                                      false,
                                      true,
                                      baselineRecord,
                                      error) == true);

    QString savedPath;
    bool hasConflict = false;
    REQUIRE(SaveRenderResultBaseline(tooling,
                                     projectPath,
                                     baselineRecord,
                                     metadata.Name,
                                     false,
                                     QStringLiteral("captures/run-01/comparison.json"),
                                     savedPath,
                                     error,
                                     hasConflict) == true);
    CHECK(hasConflict == false);

    // Saving again without replace reports a conflict and keeps the existing record.
    REQUIRE(SaveRenderResultBaseline(tooling,
                                     projectPath,
                                     baselineRecord,
                                     metadata.Name,
                                     false,
                                     QString(),
                                     savedPath,
                                     error,
                                     hasConflict) == false);
    CHECK(hasConflict == true);

    // Relocate the project directory.
    const QString movedPath = container.filePath(QStringLiteral("moved-project"));
    REQUIRE(QDir().rename(projectPath, movedPath) == true);

    QVector<RenderBaselineEntry> entries;
    REQUIRE(ListRenderResultBaselines(tooling, movedPath, entries, error) == true);
    REQUIRE(entries.size() == 1);
    CHECK(entries.first().IsValid == true);
    CHECK(entries.first().HasCaptureComparison == true);

    // Matching control passes.
    RenderBaselineComparisonOptions options;
    options.BaselineNameOrPath = QStringLiteral("exhaustive-pec");
    const RenderBaselineComparisonResult match =
        CompareRenderResultBaseline(tooling, movedPath, baselineRecord, options);
    REQUIRE(match.IsOk == true);
    CHECK(match.Verdict == QStringLiteral("Pass"));

    // Method change rejected without allowlist, accepted when allowlisted.
    RenderBaselineMetadata sliceMetadata = MakeMetadata(QStringLiteral("slice-run"), QStringLiteral("slice"));
    sliceMetadata.SampleCount = 128;
    sliceMetadata.Seed = 99;
    QJsonObject sliceRecord;
    REQUIRE(BuildRenderBaselineRecord(MakeContext(movedPath),
                                      event,
                                      MakeReport(0.502),
                                      variables,
                                      sliceMetadata,
                                      false,
                                      false,
                                      sliceRecord,
                                      error) == true);
    const RenderBaselineComparisonResult blocked =
        CompareRenderResultBaseline(tooling, movedPath, sliceRecord, options);
    REQUIRE(blocked.IsOk == true);
    CHECK(blocked.Verdict == QStringLiteral("Incompatible"));
    options.AllowedMethods = {QStringLiteral("slice")};
    const RenderBaselineComparisonResult allowed =
        CompareRenderResultBaseline(tooling, movedPath, sliceRecord, options);
    REQUIRE(allowed.IsOk == true);
    CHECK(allowed.Verdict == QStringLiteral("Pass"));
    CHECK(allowed.SummaryText.contains(QStringLiteral("allowed_method_change")) == true);

    // Deliberate energy bias fails and reports signed and absolute difference.
    options.AllowedMethods.clear();
    QJsonObject biasedRecord;
    REQUIRE(BuildRenderBaselineRecord(MakeContext(movedPath),
                                      event,
                                      MakeReport(0.44),
                                      variables,
                                      MakeMetadata(QStringLiteral("biased")),
                                      false,
                                      false,
                                      biasedRecord,
                                      error) == true);
    const RenderBaselineComparisonResult biased =
        CompareRenderResultBaseline(tooling, movedPath, biasedRecord, options);
    REQUIRE(biased.IsOk == true);
    CHECK(biased.Verdict == QStringLiteral("Fail"));
    CHECK(biased.SummaryText.contains(QStringLiteral("signed=-0.06")) == true);
    CHECK(biased.SummaryText.contains(QStringLiteral("abs=0.06")) == true);

    // Tampered baseline is flagged invalid on list and rejected on compare.
    const QString savedFull = QDir(movedPath).filePath(savedPath);
    QFile tampered(savedFull);
    REQUIRE(tampered.open(QIODevice::ReadOnly) == true);
    QJsonObject parsed = QJsonDocument::fromJson(tampered.readAll()).object();
    tampered.close();
    QJsonArray tamperedFields = parsed.value(QStringLiteral("fields")).toArray();
    QJsonObject firstField = tamperedFields.at(0).toObject();
    firstField.insert(QStringLiteral("value"), 999.0);
    tamperedFields.replace(0, firstField);
    parsed.insert(QStringLiteral("fields"), tamperedFields);
    WriteFixture(savedFull, QJsonDocument(parsed).toJson());

    REQUIRE(ListRenderResultBaselines(tooling, movedPath, entries, error) == true);
    REQUIRE(entries.size() == 1);
    CHECK(entries.first().IsValid == false);
    const RenderBaselineComparisonResult corrupt =
        CompareRenderResultBaseline(tooling, movedPath, baselineRecord, options);
    CHECK(corrupt.IsOk == false);
    CHECK(corrupt.Error.contains(QStringLiteral("integrity"), Qt::CaseInsensitive) == true);
}
} // namespace ludus::editor
