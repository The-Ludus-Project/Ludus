#include "internal/render_graph_document.h"
#include "internal/render_graph_live_build.h"

#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace ludus::editor;
using ludus::foundation::int32;
using ludus::foundation::int64;
namespace
{
const QString ROOT_GRAPH = QStringLiteral("main.lurender.json");
const QString CONFIGURATION = QStringLiteral("Default");
void Write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
} // namespace
TEST_CASE("Live shader build identity excludes layout and includes source and configuration", "[editor][shader]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QByteArray source = QByteArrayLiteral(
        R"({"version":1,"id":"Main","default":"Default","configurations":[{"id":"Default","inputs":[],"outputs":[],"nodes":[],"edges":[]}]})");
    Write(QDir(directory.path()).filePath(ROOT_GRAPH), source);
    Write(QDir(directory.path()).filePath(QStringLiteral("color.slang")), QByteArrayLiteral("float4 Color();"));
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = ComputeRenderGraphBuildIdentity(document, CONFIGURATION);
    QJsonObject graph;
    REQUIRE(document.GetGraph(ROOT_GRAPH, graph) == true);
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    QJsonObject selected = configurations[0].toObject();
    selected.insert(QStringLiteral("layout"), QJsonObject{{QStringLiteral("positions"), QJsonArray()}});
    configurations[0] = selected;
    graph.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(document.SetText(ROOT_GRAPH, QJsonDocument(graph).toJson()) == RenderGraphDocumentStatus::Ok);
    CHECK(ComputeRenderGraphBuildIdentity(document, CONFIGURATION) == original);
    CHECK(ComputeRenderGraphBuildIdentity(document, QStringLiteral("Other")) != original);
    REQUIRE(document.SetText(QStringLiteral("color.slang"), QByteArrayLiteral("float4 Changed();")) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(ComputeRenderGraphBuildIdentity(document, CONFIGURATION) != original);
}
TEST_CASE("Live shader builds debounce, retain only the newest edit and stop on cancellation", "[editor][shader]")
{
    RenderGraphLiveBuild live;
    QSignalSpy requested(&live, &RenderGraphLiveBuild::BuildRequested);
    live.SetEnabled(true);
    live.SetBusy(true);
    live.Schedule(QByteArrayLiteral("old"));
    live.Schedule(QByteArrayLiteral("newest"));
    CHECK(requested.wait(600) == false);
    live.SetBusy(false);
    REQUIRE(requested.wait(1000) == true);
    CHECK(requested.count() == 1);
    live.MarkRequested(QByteArrayLiteral("newest"));
    live.Schedule(QByteArrayLiteral("newest"));
    CHECK(requested.wait(600) == false);
    live.Schedule(QByteArrayLiteral("cancelled"));
    live.SetEnabled(false);
    CHECK(requested.wait(600) == false);
    CHECK(requested.count() == 1);
}
TEST_CASE("Debounced source changes queue once without a second delay", "[editor][shader]")
{
    RenderGraphLiveBuild live;
    QSignalSpy requested(&live, &RenderGraphLiveBuild::BuildRequested);
    live.SetEnabled(true);
    live.Schedule(QByteArrayLiteral("old"), true);
    live.Schedule(QByteArrayLiteral("newest"), true);
    CHECK(requested.count() == 0);
    QCoreApplication::processEvents();
    REQUIRE(requested.count() == 1);
    live.MarkRequested(QByteArrayLiteral("newest"));
    live.Schedule(QByteArrayLiteral("newest"), true);
    QCoreApplication::processEvents();
    CHECK(requested.count() == 1);
    live.SetBusy(true);
    live.Schedule(QByteArrayLiteral("pending"), true);
    QCoreApplication::processEvents();
    CHECK(requested.count() == 1);
    live.SetBusy(false);
    QCoreApplication::processEvents();
    CHECK(requested.count() == 2);
    live.Schedule(QByteArrayLiteral("cancelled"), true);
    live.SetEnabled(false);
    QCoreApplication::processEvents();
    CHECK(requested.count() == 2);
}

TEST_CASE("Live shader build reset discards work from the previous document", "[editor][shader]")
{
    RenderGraphLiveBuild live;
    QSignalSpy requested(&live, &RenderGraphLiveBuild::BuildRequested);
    live.SetEnabled(true);
    live.Schedule(QByteArrayLiteral("closed document"));
    live.Reset();
    CHECK(requested.wait(600) == false);
    live.Schedule(QByteArrayLiteral("new document"));
    REQUIRE(requested.wait(1000) == true);
}

TEST_CASE("Live Preview requests a shader draft once typing has paused", "[editor][shader][live-draft]")
{
    // Qt may fire a coarse timer up to 5% early.
    constexpr int32 EARLIEST_IDLE_MILLISECONDS = 450;
    constexpr int32 TYPING_GAP_MILLISECONDS = 300;
    constexpr int32 WAIT_MILLISECONDS = 2000;
    RenderGraphLiveBuild live;
    QSignalSpy drafts(&live, &RenderGraphLiveBuild::DraftBuildRequested);
    QSignalSpy saved(&live, &RenderGraphLiveBuild::BuildRequested);
    CHECK(RenderGraphLiveBuild::GetDraftIdleMilliseconds() == 500);
    // Off: typing never builds.
    live.ScheduleDraft();
    CHECK(drafts.wait(WAIT_MILLISECONDS / 2) == false);
    live.SetEnabled(true);
    live.ScheduleDraft();
    QTest::qWait(TYPING_GAP_MILLISECONDS);
    // Another keystroke restarts the delay.
    live.ScheduleDraft();
    QElapsedTimer clock;
    clock.start();
    REQUIRE(drafts.wait(WAIT_MILLISECONDS) == true);
    CHECK(clock.elapsed() >= EARLIEST_IDLE_MILLISECONDS);
    CHECK(drafts.count() == 1);
    CHECK(saved.count() == 0);
}

TEST_CASE("A shader draft due during a build is requested when the build ends", "[editor][shader][live-draft]")
{
    constexpr int32 WAIT_MILLISECONDS = 1000;
    RenderGraphLiveBuild live;
    QSignalSpy drafts(&live, &RenderGraphLiveBuild::DraftBuildRequested);
    live.SetEnabled(true);
    live.SetBusy(true);
    live.ScheduleDraft();
    CHECK(drafts.wait(WAIT_MILLISECONDS) == false);
    live.SetBusy(false);
    QCoreApplication::processEvents();
    CHECK(drafts.count() == 1);
    // Turning Live Preview off drops a draft that was waiting.
    live.SetBusy(true);
    live.ScheduleDraft();
    CHECK(drafts.wait(WAIT_MILLISECONDS) == false);
    live.SetEnabled(false);
    live.SetBusy(false);
    QCoreApplication::processEvents();
    CHECK(drafts.wait(WAIT_MILLISECONDS / 2) == false);
    CHECK(drafts.count() == 1);
}

TEST_CASE("Live Preview follows a scrub or color-picker gesture without waiting for a pause",
          "[editor][shader][live-draft]")
{
    constexpr int32 EDIT_GAP_MILLISECONDS = 50;
    constexpr int32 WAIT_MILLISECONDS = 2000;
    RenderGraphLiveBuild live;
    QSignalSpy drafts(&live, &RenderGraphLiveBuild::DraftBuildRequested);
    CHECK(RenderGraphLiveBuild::GetDraftGestureMilliseconds() < RenderGraphLiveBuild::GetDraftIdleMilliseconds());
    live.SetEnabled(true);
    // Edits keep arriving for longer than the idle delay; typing would never build, a gesture does.
    QElapsedTimer clock;
    clock.start();
    const int64 gestureMilliseconds = static_cast<int64>(RenderGraphLiveBuild::GetDraftIdleMilliseconds()) * 2;
    while (clock.elapsed() < gestureMilliseconds)
    {
        live.ScheduleDraft(RenderGraphDraftTiming::Gesture);
        QTest::qWait(EDIT_GAP_MILLISECONDS);
    }
    CHECK(drafts.count() >= 1);
    // While a build runs the gesture's edits wait for it, then build once.
    REQUIRE(QTest::qWaitFor([&]() { return drafts.count() >= 1; }, WAIT_MILLISECONDS) == true);
    const qsizetype before = drafts.count();
    live.SetBusy(true);
    live.ScheduleDraft(RenderGraphDraftTiming::Gesture);
    QTest::qWait(2 * RenderGraphLiveBuild::GetDraftGestureMilliseconds());
    live.ScheduleDraft(RenderGraphDraftTiming::Gesture);
    CHECK(drafts.count() == before);
    live.SetBusy(false);
    QCoreApplication::processEvents();
    CHECK(drafts.count() == before + 1);
    CHECK(drafts.wait(WAIT_MILLISECONDS / 2) == false);
}

TEST_CASE("A pending shader draft supersedes the saved lane and covers a later save of the same bytes",
          "[editor][shader][live-draft]")
{
    constexpr int32 WAIT_MILLISECONDS = 1000;
    RenderGraphLiveBuild live;
    QSignalSpy drafts(&live, &RenderGraphLiveBuild::DraftBuildRequested);
    QSignalSpy saved(&live, &RenderGraphLiveBuild::BuildRequested);
    live.SetEnabled(true);
    // A save during typing: the draft already holds the saved bytes, so only the draft builds.
    live.ScheduleDraft();
    live.Schedule(QByteArrayLiteral("saved while typing"));
    REQUIRE(drafts.wait(WAIT_MILLISECONDS) == true);
    QTest::qWait(WAIT_MILLISECONDS / 2);
    CHECK(saved.count() == 0);
    live.MarkRequested(QByteArrayLiteral("older saved"));
    live.MarkDraftRequested(QByteArrayLiteral("draft"));
    CHECK(live.IsRequested(QByteArrayLiteral("draft")) == true);
    CHECK(live.IsRequested(QByteArrayLiteral("older saved")) == true);
    CHECK(live.IsRequested(QByteArrayLiteral("other")) == false);
    CHECK(live.IsRequested({}) == false);
    // Only the draft is the latest request: an Undo back to the older saved bytes builds them.
    CHECK(live.IsLatestRequest(QByteArrayLiteral("draft")) == true);
    CHECK(live.IsLatestRequest(QByteArrayLiteral("older saved")) == false);
    CHECK(live.IsLatestRequest({}) == false);
    // Saving the built draft does not build the same bytes again.
    live.Schedule(QByteArrayLiteral("draft"));
    CHECK(saved.wait(WAIT_MILLISECONDS) == false);
    live.Reset();
    CHECK(live.IsRequested(QByteArrayLiteral("draft")) == false);
    CHECK(live.IsLatestRequest(QByteArrayLiteral("draft")) == false);
    live.ScheduleDraft();
    live.Reset();
    CHECK(drafts.wait(WAIT_MILLISECONDS) == false);
    CHECK(drafts.count() == 1);
}

TEST_CASE("saved preview identity and snapshots exclude later draft edits", "[editor][shader][save-preview]")
{
    QTemporaryDir directory;
    const QString shader = QStringLiteral("color.slang");
    Write(
        QDir(directory.path()).filePath(ROOT_GRAPH),
        QByteArrayLiteral(
            R"({"version":1,"id":"Main","default":"Default","configurations":[{"id":"Default","inputs":[],"outputs":[],"nodes":[],"edges":[]}]})"));
    Write(QDir(directory.path()).filePath(shader), QByteArrayLiteral("original"));
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = ComputeRenderGraphBuildIdentity(document, CONFIGURATION, RenderGraphSource::Saved);
    REQUIRE(document.SetText(shader, QByteArrayLiteral("saved edit")) == RenderGraphDocumentStatus::Ok);
    CHECK(ComputeRenderGraphBuildIdentity(document, CONFIGURATION, RenderGraphSource::Saved) == original);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    const QByteArray savedIdentity = ComputeRenderGraphBuildIdentity(document, CONFIGURATION, RenderGraphSource::Saved);
    CHECK(savedIdentity != original);
    const ludus::foundation::uint64 savedRevision = document.GetRevision();
    REQUIRE(document.SetText(shader, QByteArrayLiteral("unsaved edit")) == RenderGraphDocumentStatus::Ok);
    CHECK(ComputeRenderGraphBuildIdentity(document, CONFIGURATION, RenderGraphSource::Saved) == savedIdentity);
    CHECK(ComputeRenderGraphBuildIdentity(document, CONFIGURATION) != savedIdentity);
    CHECK(document.GetRevision(RenderGraphSource::Saved) == savedRevision);
    REQUIRE(document.CreateSubgraph(ROOT_GRAPH, CONFIGURATION, QStringLiteral("new"), QStringLiteral("New")) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(document.GetFiles().contains(QStringLiteral("New.lurender.json")) == true);
    CHECK(document.GetFiles(RenderGraphSource::Saved).contains(QStringLiteral("New.lurender.json")) == false);
    QTemporaryDir snapshot;
    REQUIRE(document.WriteSnapshot(snapshot.path(), RenderGraphSource::Saved) == RenderGraphDocumentStatus::Ok);
    QFile captured(QDir(snapshot.path()).filePath(shader));
    REQUIRE(captured.open(QIODevice::ReadOnly) == true);
    CHECK(captured.readAll() == QByteArrayLiteral("saved edit"));
    CHECK(QFileInfo::exists(QDir(snapshot.path()).filePath(QStringLiteral("New.lurender.json"))) == false);
    REQUIRE(document.Undo() == true);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetRevision(RenderGraphSource::Saved) == savedRevision);
    CHECK(document.GetDraft(shader) == document.GetSaved(shader));
}
