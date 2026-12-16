#include "internal/biome_workflow.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QStringView>
#include <QTemporaryDir>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace
{
using ludus::editor::BiomeRepairConsent;
using ludus::editor::BiomeWorkflow;
namespace procedural = ludus::content::procedural;

constexpr QStringView DRY_UPLAND = u"dry_upland.biome.json";
constexpr QStringView TEMPERATE_LOWLAND = u"temperate_lowland.biome.json";
constexpr QStringView LEGACY_MEADOW = u"legacy_meadow.biome.json";
constexpr QStringView PALETTE = u"environment.biomepalette.json";

/// Copy the engine's biome fixtures (two definitions, a schema-1 definition and two projects) into a scratch folder.
void CopyFixtures(const QString& destination)
{
    const QDir source(QStringLiteral(LUDUS_BIOME_FIXTURES_DIR));
    QDirIterator iterator(source.path(), QDir::Files, QDirIterator::Subdirectories);
    while (iterator.hasNext() == true)
    {
        const QString path = iterator.next();
        const QString target = QDir(destination).filePath(source.relativeFilePath(path));
        REQUIRE(QDir().mkpath(QFileInfo(target).path()) == true);
        REQUIRE(QFile::copy(path, target) == true);
        REQUIRE(QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner) == true);
    }
}

[[nodiscard]] QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

[[nodiscard]] QJsonObject ReadSourceObject(const BiomeWorkflow& workflow)
{
    const QJsonDocument document = QJsonDocument::fromJson(workflow.GetSourceText().toUtf8());
    REQUIRE(document.isObject() == true);
    return document.object();
}

void ReplaceSourceObject(BiomeWorkflow& inoutWorkflow, const QJsonObject& object)
{
    inoutWorkflow.ReplaceSourceText(QString::fromUtf8(QJsonDocument(object).toJson()));
}

[[nodiscard]] qsizetype FindFinding(const BiomeWorkflow& workflow, procedural::BiomeDiagnosticCode code)
{
    const QList<BiomeWorkflow::Finding>& findings = workflow.GetFindings();
    for (qsizetype i = 0; i < findings.size(); ++i)
    {
        if (findings[i].Diagnostic.Code == code)
        {
            return i;
        }
    }
    return -1;
}

/// Answer the next modal message box with Cancel, recording whether one appeared.
void CancelNextDialog(bool& outWasPrompted)
{
    outWasPrompted = false;
    QTimer::singleShot(0, [&outWasPrompted]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull != nullptr)
        {
            outWasPrompted = true;
            boxOrNull->button(QMessageBox::Cancel)->click();
        }
    });
}
} // namespace

TEST_CASE("Biome Definitions loads, checks and saves both projects' sources", "[editor][biome]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CopyFixtures(directory.path());
    const QDir root(directory.path());

    for (const QString& project : {QStringLiteral("project_a"), QStringLiteral("project_b")})
    {
        BiomeWorkflow workflow(nullptr, root.filePath(project));
        REQUIRE(workflow.GetSourcePaths().size() == 1);
        REQUIRE(workflow.AddLibraryFolder(root.path()) == true);
        REQUIRE(workflow.GetSourcePaths().size() == 4);
        CHECK(workflow.CheckSources() == 0);
        CHECK(workflow.GetStatusText().contains(QStringLiteral("Library digest")) == true);
    }

    BiomeWorkflow workflow(nullptr, root.filePath(QStringLiteral("project_a")));
    REQUIRE(workflow.AddLibraryFolder(root.path()) == true);
    // Both contrasting definitions are canonical sources: loading and saving them is the identity.
    for (const QStringView name : {DRY_UPLAND, TEMPERATE_LOWLAND})
    {
        const QString path = root.filePath(name.toString());
        const QByteArray original = ReadBytes(path);
        REQUIRE(workflow.SelectSource(path) == true);
        CHECK(workflow.GetSourceText().toUtf8() == original);
        REQUIRE(workflow.SaveSelectedSource() == true);
        CHECK(ReadBytes(path) == original);
    }
    const QString dryUpland = root.filePath(DRY_UPLAND.toString());

    REQUIRE(workflow.SelectSource(dryUpland) == true);
    QJsonObject edited = ReadSourceObject(workflow);
    edited.insert(QStringLiteral("weight"), 2.5);
    ReplaceSourceObject(workflow, edited);
    REQUIRE(workflow.SaveSelectedSource() == true);
    CHECK(workflow.GetSourceText().toUtf8() == ReadBytes(dryUpland));

    BiomeWorkflow reopened(nullptr, root.filePath(QStringLiteral("project_a")));
    REQUIRE(reopened.AddLibraryFolder(root.path()) == true);
    REQUIRE(reopened.SelectSource(dryUpland) == true);
    CHECK(ReadSourceObject(reopened).value(QStringLiteral("weight")).toDouble() == 2.5);
    CHECK(reopened.CheckSources() == 0);
}

TEST_CASE("Biome Definitions upgrades a schema-1 definition on save", "[editor][biome]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CopyFixtures(directory.path());
    BiomeWorkflow workflow(nullptr, directory.path());
    const QString legacy = QDir(directory.path()).filePath(LEGACY_MEADOW.toString());
    REQUIRE(workflow.SelectSource(legacy) == true);
    REQUIRE(workflow.SaveSelectedSource() == true);
    CHECK(workflow.GetStatusText().contains(QStringLiteral("upgraded from schema 1")) == true);
    const QJsonDocument saved = QJsonDocument::fromJson(ReadBytes(legacy));
    CHECK(saved.object().value(QStringLiteral("schema")).toInt() == 2);
    CHECK(saved.object().value(QStringLiteral("suitability")).isArray() == true);
}

TEST_CASE("Biome Definitions applies safe repairs directly and asks before changing authored data", "[editor][biome]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CopyFixtures(directory.path());
    const QDir root(directory.path());
    BiomeWorkflow workflow(nullptr, root.filePath(QStringLiteral("project_a")));
    REQUIRE(workflow.AddLibraryFolder(root.path()) == true);

    SECTION("Unordered curve points are sorted without a prompt and Undo restores them")
    {
        REQUIRE(workflow.SelectSource(root.filePath(DRY_UPLAND.toString())) == true);
        QJsonObject definition = ReadSourceObject(workflow);
        QJsonArray curves = definition.value(QStringLiteral("suitability")).toArray();
        QJsonObject curve = curves[0].toObject();
        QJsonArray points = curve.value(QStringLiteral("points")).toArray();
        QJsonArray reversed;
        for (qsizetype i = points.size() - 1; i >= 0; --i)
        {
            reversed.append(points[i]);
        }
        curve.insert(QStringLiteral("points"), reversed);
        curves[0] = curve;
        definition.insert(QStringLiteral("suitability"), curves);
        ReplaceSourceObject(workflow, definition);
        const QString unordered = workflow.GetSourceText();

        REQUIRE(workflow.CheckSources() > 0);
        const qsizetype row = FindFinding(workflow, procedural::BiomeDiagnosticCode::InvalidCurve);
        REQUIRE(row >= 0);
        CHECK(workflow.GetFindings()[row].Diagnostic.Repair.IsConfirmationRequired == false);
        bool wasPrompted = true;
        CancelNextDialog(wasPrompted);
        REQUIRE(workflow.ApplyBiomeRepair(row) == true);
        QApplication::processEvents();
        CHECK(wasPrompted == false);
        CHECK(workflow.GetFindings().isEmpty() == true);

        QPlainTextEdit* editor = workflow.findChild<QPlainTextEdit*>(QStringLiteral("biomeSourceText"));
        REQUIRE(editor != nullptr);
        editor->undo();
        CHECK(workflow.GetSourceText() == unordered);
    }

    SECTION("A missing palette asset offers a compatible catalog resource after confirmation")
    {
        const QString palettePath = root.filePath(QStringLiteral("project_a/") + PALETTE.toString());
        REQUIRE(workflow.SelectSource(palettePath) == true);
        QJsonObject palette = ReadSourceObject(workflow);
        QJsonArray bindings = palette.value(QStringLiteral("bindings")).toArray();
        QJsonObject binding = bindings[0].toObject();
        QJsonArray assets = binding.value(QStringLiteral("assets")).toArray();
        QJsonObject asset = assets[0].toObject();
        asset.insert(QStringLiteral("resource"), QStringLiteral("material/removed"));
        assets[0] = asset;
        binding.insert(QStringLiteral("assets"), assets);
        bindings[0] = binding;
        palette.insert(QStringLiteral("bindings"), bindings);
        ReplaceSourceObject(workflow, palette);
        const QString broken = workflow.GetSourceText();

        REQUIRE(workflow.CheckSources() == 1);
        const qsizetype row = FindFinding(workflow, procedural::BiomeDiagnosticCode::MissingAsset);
        REQUIRE(row >= 0);
        const BiomeWorkflow::Finding finding = workflow.GetFindings()[row];
        CHECK(finding.Diagnostic.Repair.Kind == procedural::BiomeRepairKind::ReplaceAsset);
        CHECK(finding.Diagnostic.Repair.IsConfirmationRequired == true);

        bool wasPrompted = false;
        CancelNextDialog(wasPrompted);
        CHECK(workflow.ApplyBiomeRepair(row) == false);
        CHECK(wasPrompted == true);
        CHECK(workflow.GetSourceText() == broken);
        CHECK(workflow.GetStatusText().contains(QStringLiteral("cancelled")) == true);

        REQUIRE(workflow.ApplyBiomeRepair(row, BiomeRepairConsent::Granted) == true);
        CHECK(workflow.GetFindings().isEmpty() == true);
        CHECK(workflow.GetSourceText().contains(QStringLiteral("material/removed")) == false);
    }

    SECTION("A malformed source names the offending property and offers no repair")
    {
        REQUIRE(workflow.SelectSource(root.filePath(DRY_UPLAND.toString())) == true);
        QJsonObject definition = ReadSourceObject(workflow);
        definition.insert(QStringLiteral("colour"), QStringLiteral("green"));
        ReplaceSourceObject(workflow, definition);
        REQUIRE(workflow.CheckSources() > 0);
        const qsizetype row = FindFinding(workflow, procedural::BiomeDiagnosticCode::MalformedSource);
        REQUIRE(row >= 0);
        CHECK(workflow.GetFindings()[row].IsReadFailure == true);
        const std::string_view message = workflow.GetFindings()[row].Diagnostic.Message.View();
        CHECK(QString::fromUtf8(message.data(), static_cast<qsizetype>(message.size()))
                  .contains(QStringLiteral("colour")) == true);
        CHECK(workflow.ApplyBiomeRepair(row) == false);
        CHECK(workflow.SaveSelectedSource() == false);
    }

    SECTION("A file changed on disk is not overwritten")
    {
        const QString dryUpland = root.filePath(DRY_UPLAND.toString());
        REQUIRE(workflow.SelectSource(dryUpland) == true);
        QFile file(dryUpland);
        REQUIRE(file.open(QIODevice::Append) == true);
        REQUIRE(file.write("\n") == 1);
        file.close();
        const QByteArray external = ReadBytes(dryUpland);
        CHECK(workflow.SaveSelectedSource() == false);
        CHECK(workflow.GetStatusText().contains(QStringLiteral("changed on disk")) == true);
        CHECK(ReadBytes(dryUpland) == external);
    }
}
