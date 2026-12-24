// Tools > Environment Packs over the packs that ship with the engine: select, check, install, reject and re-open.
#include "internal/environment_pack_workflow.h"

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
} // namespace

TEST_CASE("Environment packs are selected, checked and installed from the Editor", "[editor][environment_pack]")
{
    const QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    EnvironmentPackWorkflow workflow(nullptr, project.path(), GetShippedLibrary());
    CHECK(workflow.GetAvailablePacks() ==
          QStringList({QStringLiteral("ludus.ground"), QStringLiteral("ludus.meadow")}));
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
    CHECK(workflow.GetAvailablePacks().size() == 2);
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
