#pragma once

#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QProcess>
#include <QTemporaryDir>

namespace ludus::editor::testing
{
/// Use exactly the nested estimator and dependency chain exercised by the compiler and installed SDK.
[[nodiscard]] inline QString MakeProposalProject(const QTemporaryDir& project)
{
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs/Proposals"));
    QProcess process;
    process.start(QString::fromUtf8(LUDUS_TEST_PYTHON),
                  {QStringLiteral("-B"),
                   QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/apps/editor/tests/stage_proposal_preview.py"),
                   package});
    REQUIRE(process.waitForFinished() == true);
    INFO(process.readAllStandardError().toStdString());
    REQUIRE(process.exitStatus() == QProcess::NormalExit);
    REQUIRE(process.exitCode() == 0);
    return package;
}
} // namespace ludus::editor::testing
