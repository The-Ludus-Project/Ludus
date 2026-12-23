// The provider process behind the live preview's render scripts (RS5, issue 3894). The real worker needs a source
// build with LUDUS_BUILD_RENDER_SCRIPTS; the process boundary is checked everywhere with a stand-in.
#include "internal/render_script_session.h"
#include "internal/render_script_worker.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
#if defined(Q_OS_UNIX)
constexpr foundation::int32 START_TIMEOUT_MILLISECONDS = 30000;

QString WriteStandIn(const QTemporaryDir& directory, const QByteArray& body)
{
    const QString path = directory.filePath(QStringLiteral("worker"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write("#!/bin/sh\n" + body) > 0);
    file.close();
    REQUIRE(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner) == true);
    return path;
}
#endif
} // namespace

#if defined(Q_OS_UNIX)
TEST_CASE("A provider that ends or answers nonsense is reported once and can start again", "[editor][render-scripts]")
{
    const QTemporaryDir directory;
    RenderScriptWorker worker;
    QStringList reasons;
    int answers = 0;
    QObject::connect(&worker, &RenderScriptWorker::Stopped, [&reasons](const QString& reason) {
        reasons.append(reason);
    });
    QObject::connect(&worker, &RenderScriptWorker::Answered, [&answers](const QJsonObject&) { ++answers; });
    CHECK(worker.Start(QString()) == false);
    SECTION("ends")
    {
        REQUIRE(worker.Start(WriteStandIn(directory, "read line\nexit 3\n")) == true);
    }
    SECTION("answers nonsense")
    {
        REQUIRE(worker.Start(WriteStandIn(directory, "read line\necho nonsense\nread line\n")) == true);
    }
    worker.Send({{QStringLiteral("id"), 1}});
    REQUIRE(QTest::qWaitFor([&reasons]() { return reasons.isEmpty() == false; }, START_TIMEOUT_MILLISECONDS) == true);
    CHECK(reasons.size() == 1);
    CHECK(worker.IsRunning() == false);
    CHECK(answers == 0);

    REQUIRE(worker.Start(WriteStandIn(directory, "while read line; do echo '{\"id\":2}'; done\n")) == true);
    worker.Send({{QStringLiteral("id"), 2}});
    REQUIRE(QTest::qWaitFor([&answers]() { return answers == 1; }, START_TIMEOUT_MILLISECONDS) == true);
    worker.Stop();
    CHECK(reasons.size() == 1);
}
#endif
} // namespace ludus::editor
