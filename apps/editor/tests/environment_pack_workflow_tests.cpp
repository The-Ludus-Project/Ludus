// Tools > Environment Packs over the packs that ship with the engine: select, check, install, reject and re-open.
#include "internal/environment_pack_workflow.h"
#include "internal/environment_preset_dialog.h"

#include <QApplication>
#include <QLineEdit>
#include <QMap>
#include <QPlainTextEdit>
#include <QTimer>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QPushButton>
#include <QTemporaryDir>

#include <catch2/catch_test_macros.hpp>

namespace
{
using ludus::editor::EnvironmentPackWorkflow;
using ludus::editor::EnvironmentPresetDialog;
using ludus::editor::FindEnvironmentPackLibrary;

[[nodiscard]] QString GetShippedLibrary()
{
    return QStringLiteral(LUDUS_ENVIRONMENT_PACKS_DIR);
}

[[nodiscard]] bool IsActionEnabled(const EnvironmentPackWorkflow& workflow, const QString& name)
{
    const QPushButton* buttonOrNull = workflow.findChild<QPushButton*>(name);
    REQUIRE(buttonOrNull != nullptr);
    return buttonOrNull->isEnabled();
}

[[nodiscard]] QStringList ListFiles(const QString& root)
{
    QStringList files;
    QDirIterator iterator(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (iterator.hasNext() == true)
    {
        files.append(QDir(root).relativeFilePath(iterator.next()));
    }
    files.sort();
    return files;
}

void CopyLibrary(const QString& destination)
{
    const QDir source(GetShippedLibrary());
    for (const QString& path : ListFiles(source.path()))
    {
        const QString target = QDir(destination).filePath(path);
        REQUIRE(QDir().mkpath(QFileInfo(target).path()) == true);
        REQUIRE(QFile::copy(source.filePath(path), target) == true);
        REQUIRE(QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner) == true);
    }
}
QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteBytes(const QString& path, const QByteArray& data)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(data) == data.size());
}

QMap<QString, QByteArray> ReadTree(const QDir& root)
{
    QMap<QString, QByteArray> files;
    for (const QString& name : ListFiles(root.path()))
    {
        files.insert(name, ReadBytes(root.filePath(name)));
    }
    return files;
}

template <typename Edit>
void OpenPreset(EnvironmentPackWorkflow& inoutWorkflow, const Edit& edit)
{
    QPushButton* openOrNull = inoutWorkflow.findChild<QPushButton*>(QStringLiteral("environmentPresets"));
    REQUIRE(openOrNull != nullptr);
    bool hasOpened = false;
    QTimer::singleShot(0, &inoutWorkflow, [&]() {
        QWidget* modalOrNull = QApplication::activeModalWidget();
        if (modalOrNull != nullptr && modalOrNull->parentWidget() == &inoutWorkflow)
        {
            EnvironmentPresetDialog& dialog = *static_cast<EnvironmentPresetDialog*>(modalOrNull);
            hasOpened = true;
            edit(dialog);
            if (dialog.isVisible() == true)
            {
                dialog.reject();
            }
        }
    });
    openOrNull->click();
    REQUIRE(hasOpened == true);
}

void ApplyPreset(EnvironmentPresetDialog& inoutDialog)
{
    QPushButton* applyOrNull = inoutDialog.findChild<QPushButton*>(QStringLiteral("presetApply"));
    REQUIRE(applyOrNull != nullptr);
    REQUIRE(applyOrNull->isEnabled() == true);
    applyOrNull->click();
    REQUIRE(inoutDialog.result() == QDialog::Accepted);
}
} // namespace

TEST_CASE("Environment packs are selected, checked and installed from the Editor", "[editor][environment_pack]")
{
    const QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    EnvironmentPackWorkflow workflow(nullptr, project.path(), GetShippedLibrary());
    CHECK(
        workflow.GetAvailablePacks() ==
        QStringList({QStringLiteral("ludus.ground"), QStringLiteral("ludus.meadow"), QStringLiteral("ludus.village")}));
    CHECK(workflow.SetPackSelected(QStringLiteral("ludus.absent"), true) == false);
    REQUIRE(workflow.SetPackSelected(QStringLiteral("ludus.meadow"), true) == true);
    REQUIRE(workflow.CheckSelection() == true);
    CHECK(ListFiles(project.path()).isEmpty() == true);

    REQUIRE(workflow.InstallSelection() == true);
    INFO(workflow.GetStatusText().toStdString());
    CHECK(workflow.GetFindings().isEmpty() == true);
    const QDir root(project.path());
    CHECK(QFileInfo::exists(root.filePath(QStringLiteral("ludus.environment.json"))) == true);
    CHECK(QFileInfo::exists(root.filePath(QStringLiteral("assets/catalog.json"))) == true);
    CHECK(QFileInfo::exists(root.filePath(QStringLiteral("environment-packs/credits/CREDITS.txt"))) == true);

    // Opening the dialog again shows the installed selection, which is still current.
    EnvironmentPackWorkflow reopened(nullptr, project.path(), GetShippedLibrary());
    REQUIRE(reopened.CheckSelection() == true);
    const QStringList before = ListFiles(project.path());
    REQUIRE(reopened.InstallSelection() == true);
    CHECK(ListFiles(project.path()) == before);
}

TEST_CASE("A rejected environment selection names its repair and changes nothing", "[editor][environment_pack]")
{
    const QTemporaryDir project;
    const QTemporaryDir library;
    CopyLibrary(library.path());
    REQUIRE(QFile::remove(QDir(library.path()).filePath(QStringLiteral("ludus.meadow/meadow.biomepalette.json"))) ==
            true);
    EnvironmentPackWorkflow workflow(nullptr, project.path(), library.path());
    REQUIRE(workflow.SetPackSelected(QStringLiteral("ludus.meadow"), true) == true);
    CHECK(workflow.InstallSelection() == false);
    REQUIRE(workflow.GetFindings().isEmpty() == false);
    CHECK(workflow.GetFindings()[0].contains(QStringLiteral("palette")) == true);
    CHECK(ListFiles(project.path()).isEmpty() == true);

    // The selection survives the rejection, so a repaired library installs without choosing again.
    REQUIRE(QFile::copy(QDir(GetShippedLibrary()).filePath(QStringLiteral("ludus.meadow/meadow.biomepalette.json")),
                        QDir(library.path()).filePath(QStringLiteral("ludus.meadow/meadow.biomepalette.json"))) ==
            true);
    CHECK(workflow.InstallSelection() == true);
    CHECK(workflow.GetFindings().isEmpty() == true);
}

TEST_CASE("The pack dialog explains missing projects and libraries", "[editor][environment_pack]")
{
    const QTemporaryDir empty;
    EnvironmentPackWorkflow closed(nullptr, QString(), GetShippedLibrary());
    CHECK(IsActionEnabled(closed, QStringLiteral("environmentInstall")) == false);
    CHECK(closed.GetStatusText().isEmpty() == false);

    EnvironmentPackWorkflow workflow(nullptr, empty.path(), QString());
    CHECK(workflow.AddLibrary(empty.path()) == false);
    CHECK(workflow.GetStatusText().isEmpty() == false);
    CHECK(workflow.GetAvailablePacks().isEmpty() == true);
    CHECK(workflow.AddLibrary(GetShippedLibrary()) == true);
    CHECK(workflow.GetAvailablePacks().size() == 3);
}

TEST_CASE("The engine's pack library is found in an SDK and a source checkout", "[editor][environment_pack]")
{
    const QTemporaryDir prefix;
    const QString installed = QDir(prefix.path()).filePath(QStringLiteral("share/Ludus/environment_packs"));
    CopyLibrary(installed);
    const QDir source(QDir(GetShippedLibrary()).filePath(QStringLiteral("../../../..")));
    CHECK(FindEnvironmentPackLibrary({QString(), prefix.path()}) == QDir::cleanPath(installed));
    CHECK(QFileInfo(FindEnvironmentPackLibrary({source.absolutePath()})).canonicalFilePath() ==
          QFileInfo(GetShippedLibrary()).canonicalFilePath());
    CHECK(FindEnvironmentPackLibrary({QDir(prefix.path()).filePath(QStringLiteral("absent"))}).isEmpty() == true);
}

TEST_CASE("A portable preset round trips through the pack dialog, undo and install", "[editor][environment_pack]")
{
    const QTemporaryDir first;
    const QTemporaryDir second;
    const QTemporaryDir shared;
    const QDir destination(second.path());
    const QString preset = QDir(shared.path()).filePath(QStringLiteral("valley.environmentpreset.json"));
    EnvironmentPackWorkflow author(nullptr, first.path(), GetShippedLibrary());
    REQUIRE(author.SetPackSelected(QStringLiteral("ludus.meadow"), true) == true);
    OpenPreset(author, [&](EnvironmentPresetDialog& inoutDialog) {
        QLineEdit* seedOrNull = inoutDialog.findChild<QLineEdit*>(QStringLiteral("presetSeed"));
        QPlainTextEdit* recipeOrNull = inoutDialog.findChild<QPlainTextEdit*>(QStringLiteral("presetRecipe"));
        QPlainTextEdit* paletteOrNull = inoutDialog.findChild<QPlainTextEdit*>(QStringLiteral("presetPalette"));
        REQUIRE(seedOrNull != nullptr);
        REQUIRE(recipeOrNull != nullptr);
        REQUIRE(paletteOrNull != nullptr);
        seedOrNull->setText(QStringLiteral("18446744073709551615"));
        recipeOrNull->setPlainText(QStringLiteral(R"({
  "schema": 1,
  "id": "recipe.meadow",
  "revision": 42,
  "biomes": ["biome.meadow"],
  "fallback": "biome.meadow"
})"));
        paletteOrNull->setPlainText(QStringLiteral(R"({"schema":1,"id":"palette.valley","revision":1,
            "bindings":[{"biome":"biome.meadow","slot":"ground","assets":[
            {"resource":"material/27e8e0ac-270f-57aa-8272-e919dba39839","weight":2}]}]})"));
        const bool isSaved = inoutDialog.SavePreset(preset);
        INFO(inoutDialog.GetReport().toStdString());
        REQUIRE(isSaved == true);
        const QString capture = qEnvironmentVariable("LUDUS_PRESET_CAPTURE");
        if (capture.isEmpty() == false)
        {
            CHECK(inoutDialog.grab().save(capture) == true);
        }
        ApplyPreset(inoutDialog);
    });
    REQUIRE(ListFiles(first.path()).isEmpty() == true);
    const QByteArray bytes = ReadBytes(preset);
    CHECK(bytes.contains(first.path().toUtf8()) == false);
    CHECK(bytes.contains("ludus.ground") == true);
    CHECK(bytes.contains("18446744073709551615") == true);
    REQUIRE(author.InstallSelection() == true);
    EnvironmentPackWorkflow receiver(nullptr, second.path(), GetShippedLibrary());
    const auto importPreset = [&](EnvironmentPresetDialog& inoutDialog) {
        REQUIRE(inoutDialog.ImportPreset(preset) == true);
        ApplyPreset(inoutDialog);
    };
    OpenPreset(receiver, importPreset);
    QPushButton* undoOrNull = receiver.findChild<QPushButton*>(QStringLiteral("environmentUndoPreset"));
    REQUIRE(undoOrNull != nullptr);
    REQUIRE(undoOrNull->isEnabled() == true);
    undoOrNull->click();
    REQUIRE(receiver.CheckSelection() == true);
    CHECK(receiver.GetStatusText().contains(QStringLiteral("no packs")) == true);
    CHECK(ListFiles(second.path()).isEmpty() == true);
    OpenPreset(receiver, importPreset);
    REQUIRE(receiver.InstallSelection() == true);
    CHECK(ReadTree(destination) == ReadTree(QDir(first.path())));
    CHECK(ReadBytes(destination.filePath(QStringLiteral("environment-packs/recipes/recipe.meadow.biomerecipe.json")))
              .contains("\"revision\": 42") == true);
    EnvironmentPackWorkflow reopened(nullptr, second.path(), GetShippedLibrary());
    REQUIRE(reopened.CheckSelection() == true);
    const QMap<QString, QByteArray> installed = ReadTree(destination);
    QByteArray broken = bytes;
    broken.replace("ludus.ground", "missing.pack");
    WriteBytes(preset, broken);
    OpenPreset(reopened, [&](EnvironmentPresetDialog& inoutDialog) {
        QLineEdit* seedOrNull = inoutDialog.findChild<QLineEdit*>(QStringLiteral("presetSeed"));
        QPlainTextEdit* recipeOrNull = inoutDialog.findChild<QPlainTextEdit*>(QStringLiteral("presetRecipe"));
        QPlainTextEdit* paletteOrNull = inoutDialog.findChild<QPlainTextEdit*>(QStringLiteral("presetPalette"));
        REQUIRE(seedOrNull != nullptr);
        REQUIRE(recipeOrNull != nullptr);
        REQUIRE(paletteOrNull != nullptr);
        const QString recipe = recipeOrNull->toPlainText() + QStringLiteral("  ");
        const QString palette = paletteOrNull->toPlainText() + QStringLiteral("  ");
        seedOrNull->setText(QStringLiteral("67"));
        recipeOrNull->setPlainText(recipe);
        paletteOrNull->setPlainText(palette);
        CHECK(inoutDialog.ImportPreset(preset) == false);
        CHECK(seedOrNull->text() == QStringLiteral("67"));
        CHECK(recipeOrNull->toPlainText() == recipe);
        CHECK(paletteOrNull->toPlainText() == palette);
        CHECK(inoutDialog.Preview() == true);
        CHECK(IsActionEnabled(reopened, QStringLiteral("environmentInstall")) == true);
    });
    CHECK(reopened.CheckSelection() == true);
    CHECK(ReadTree(destination) == installed);
}

TEST_CASE("Checklist edits reconcile the pinned preset after reopening", "[editor][environment_pack]")
{
    const QTemporaryDir project;
    const QTemporaryDir library;
    CopyLibrary(library.path());
    const QDir root(library.path());
    const QString index = root.filePath(QStringLiteral("environment.packs.json"));
    QByteArray packs = ReadBytes(index);
    packs.replace(R"("ludus.meadow")", R"("ludus.meadow", "ludus.extra")");
    WriteBytes(index, packs);
    REQUIRE(root.mkpath(QStringLiteral("ludus.extra/notices")) == true);
    QByteArray extra = ReadBytes(root.filePath(QStringLiteral("ludus.ground/environment.pack.json")));
    extra.replace("ludus.ground", "ludus.extra");
    WriteBytes(root.filePath(QStringLiteral("ludus.extra/environment.pack.json")), extra);
    WriteBytes(root.filePath(QStringLiteral("ludus.extra/notices/LICENSE.txt")),
               ReadBytes(root.filePath(QStringLiteral("ludus.ground/notices/LICENSE.txt"))));
    EnvironmentPackWorkflow author(nullptr, project.path(), library.path());
    REQUIRE(author.SetPackSelected(QStringLiteral("ludus.meadow"), true) == true);
    OpenPreset(author, ApplyPreset);
    REQUIRE(author.InstallSelection() == true);
    const QString source = QDir(project.path()).filePath(QStringLiteral("ludus.environment.json"));
    const QByteArray original = ReadBytes(source);
    EnvironmentPackWorkflow reopened(nullptr, project.path(), library.path());
    REQUIRE(reopened.SetPackSelected(QStringLiteral("ludus.extra"), true) == true);
    REQUIRE(reopened.CheckSelection() == true);
    REQUIRE(reopened.InstallSelection() == true);
    CHECK(ReadBytes(source).count("ludus.extra") == 2);
    REQUIRE(reopened.SetPackSelected(QStringLiteral("ludus.extra"), false) == true);
    REQUIRE(reopened.CheckSelection() == true);
    REQUIRE(reopened.InstallSelection() == true);
    CHECK(ReadBytes(source) == original);
}

TEST_CASE("A renamed mesh needs an explicit override remap before a pack upgrade", "[editor][environment_pack]")
{
    const QTemporaryDir project;
    const QTemporaryDir library;
    CopyLibrary(library.path());
    const QDir root(project.path());
    const QDir release(QDir(library.path()).filePath(QStringLiteral("ludus.meadow")));
    const QByteArray previous = "mesh/96b34593-3140-56d5-bc4b-0b7369f7066d";
    const QByteArray replacement = "mesh/96b34593-3140-56d5-bc4b-0b7369f7066e";
    for (const QString& file : {QStringLiteral("environment.pack.json"),
                                QStringLiteral("meadow.biomepalette.json"),
                                QStringLiteral("assets/catalog.json")})
    {
        const QString path = release.filePath(file);
        QByteArray data = ReadBytes(path);
        data.replace(previous, replacement);
        if (file == QStringLiteral("environment.pack.json"))
        {
            data.replace("\"version\": \"1.0.0\",\n  \"name\"", "\"version\": \"2.0.0\",\n  \"name\"");
        }
        WriteBytes(path, data);
    }
    EnvironmentPackWorkflow start(nullptr, project.path(), GetShippedLibrary());
    REQUIRE(start.SetPackSelected(QStringLiteral("ludus.meadow"), true) == true);
    REQUIRE(start.InstallSelection() == true);
    const QString source = root.filePath(QStringLiteral("ludus.environment.json"));
    WriteBytes(source, R"({"schema":1,"profile":"native-desktop-1080p60",
        "packs":[{"id":"ludus.meadow","version":"1.0.0"}],
        "materials":[
          {"mesh":"mesh/96b34593-3140-56d5-bc4b-0b7369f7066d","material":"material/1dc11b79-d50e-52b1-a67e-991c54a8f716"},
          {"mesh":"mesh/4868935a-dbea-5c61-99ab-46466a05a482","material":"material/25dea454-d373-54e7-8f0b-e9064aa32c70"}]})");
    EnvironmentPackWorkflow workflow(nullptr, project.path(), GetShippedLibrary());
    REQUIRE(workflow.AddLibrary(library.path()) == true);
    REQUIRE(workflow.InstallSelection() == true);
    const QMap<QString, QByteArray> before = ReadTree(root);
    const auto preview = [&](EnvironmentPresetDialog& inoutDialog) {
        CHECK(inoutDialog.PreviewUpgrade() == false);
        INFO(inoutDialog.GetReport().toStdString());
        CHECK(inoutDialog.GetReport().contains(QString::fromUtf8(previous)) == true);
        CHECK(inoutDialog.GetReport().contains(QString::fromUtf8(replacement)) == true);
    };
    OpenPreset(workflow, preview);
    CHECK(ReadTree(root) == before);
    OpenPreset(workflow, [&](EnvironmentPresetDialog& inoutDialog) {
        preview(inoutDialog);
        const bool isRemapped = inoutDialog.RemapAsset(QString::fromUtf8(previous), QString::fromUtf8(replacement));
        INFO(inoutDialog.GetReport().toStdString());
        REQUIRE(isRemapped == true);
        ApplyPreset(inoutDialog);
    });
    CHECK(ReadTree(root) == before);
    REQUIRE(workflow.InstallSelection() == true);
    const QByteArray upgraded = ReadBytes(source);
    CHECK(upgraded.contains("2.0.0") == true);
    CHECK(upgraded.contains(replacement) == true);
    CHECK(upgraded.contains(previous) == false);
    CHECK(upgraded.contains("material/25dea454-d373-54e7-8f0b-e9064aa32c70") == true);
    QPushButton* undoOrNull = workflow.findChild<QPushButton*>(QStringLiteral("environmentUndoPreset"));
    REQUIRE(undoOrNull != nullptr);
    undoOrNull->click();
    REQUIRE(workflow.InstallSelection() == true);
    CHECK(ReadBytes(source) == before.value(QStringLiteral("ludus.environment.json")));
}
