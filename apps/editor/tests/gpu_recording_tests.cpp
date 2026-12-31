#include "internal/gpu_recording.h"
#include "internal/gpu_recording_dialog.h"

#include <QComboBox>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QtTest/qtestkeyboard.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
constexpr qsizetype DIGEST_LENGTH = 64;

QJsonObject MakeRecording()
{
    const QString revision(DIGEST_LENGTH, QLatin1Char('a'));
    const QString replacement(DIGEST_LENGTH, QLatin1Char('b'));
    const QString digest = QString::fromLatin1(
        QCryptographicHash::hash(QByteArrayLiteral("void Shade() {}"), QCryptographicHash::Sha256).toHex());
    const QByteArray document = QByteArrayLiteral(R"({
        "ludusGpuGraphFrames":[
            {"deviceSession":7,"frameId":14,"runtime_sha256":"FIRST","mergedScopes":[[1,2]]},
            {"deviceSession":7,"frameId":15,"runtime_sha256":"SECOND"}],
        "ludusGpuGraphPlans":{"FIRST":{
            "runtime_sha256":"FIRST",
            "gpu_scopes":[{"scope_identity":1,"operations":["Main/West/draw"]},
                          {"scope_identity":2,"operations":["Main/East/draw"]},
                          {"scope_identity":3,"operations":["Main/Overlay/draw"]}],
            "timing_context":{"manifest":"main.lushader.json","configuration":"Default","omitted":["Main/unused"],
                "contexts":{"Main/West/draw":{"path":"west.lurender.json","configuration":"Opaque","stages":[
                    {"stage":"fragment","profile":"spirv","program":"WestColor","function":"Shade","path":"west.slang","sha256":"HASH"}]},
                            "Main/East/draw":{"path":"east.lurender.json","configuration":"DepthOnly","stages":[]}}}
        }},
        "traceEvents":[
            {"pid":2,"tid":1,"ph":"C","ts":8,"name":"GPU/Pass/Main/West/draw [1:0:Raster]/DurationNanoseconds","args":{"value":73120}},
            {"pid":2,"tid":1,"ph":"C","ts":8,"name":"GPU/Pass/Main/West/draw [1:0:Raster]/PassingSamples","args":{"value":987}},
            {"pid":2,"tid":1,"ph":"i","ts":8,"name":"GPU sample identity","args":{"frameId":14,"deviceSession":7,"scopeIdentity":1,
                "scopePassIndex":0,"logicalPassCount":2,"passName":"Main/West/draw"}},
            {"pid":2,"tid":1,"ph":"C","ts":9,"name":"GPU/Pass/Main/West/draw [1:0:Raster]/DurationNanoseconds","args":{"value":0}},
            {"pid":2,"tid":1,"ph":"i","ts":9,"name":"GPU sample identity","args":{"frameId":15,"deviceSession":7,"scopeIdentity":1,
                "scopePassIndex":0,"logicalPassCount":2,"passName":"Main/West/draw"}}]
    })");
    QByteArray resolved = document;
    resolved.replace("FIRST", revision.toLatin1())
        .replace("SECOND", replacement.toLatin1())
        .replace("HASH", digest.toLatin1());
    return QJsonDocument::fromJson(resolved).object();
}

void WriteFixture(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
} // namespace

TEST_CASE("GPU recording keeps group costs separate from membership, statistics and missing samples",
          "[profiling][editor]")
{
    QJsonObject recording = MakeRecording();
    QList<RecordedFrame> frames = ReadRecordedFrames(recording);
    REQUIRE(frames.size() == 2);
    REQUIRE(frames.first().Scopes.size() == 2);
    const RecordedScope group = frames.first().Scopes.first();
    CHECK(group.Nanoseconds == 73120);
    CHECK(group.Members == QStringList{QStringLiteral("Main/West/draw"), QStringLiteral("Main/East/draw")});
    CHECK(frames.first().Scopes.last().Nanoseconds == -1);
    CHECK(frames.first().Scopes.last().Members.size() == 1);
    REQUIRE(frames.last().Scopes.size() == 1);
    CHECK(frames.last().Scopes.first().Nanoseconds == 0);
    CHECK(frames.last().Scopes.first().Members.isEmpty() == true);
    CHECK(frames.last().Problem.contains(QStringLiteral("unavailable")) == true);

    QJsonArray events = recording.value(QStringLiteral("traceEvents")).toArray();
    events.removeFirst();
    recording.insert(QStringLiteral("traceEvents"), events);
    frames = ReadRecordedFrames(recording);
    CHECK(frames.first().Scopes.first().Nanoseconds == -1);
    QJsonObject identity = events.at(1).toObject();
    QJsonObject arguments = identity.value(QStringLiteral("args")).toObject();
    arguments.insert(QStringLiteral("logicalPassCount"), 1);
    identity.insert(QStringLiteral("args"), arguments);
    events[1] = identity;
    recording.insert(QStringLiteral("traceEvents"), events);
    frames = ReadRecordedFrames(recording);
    CHECK(frames.first().Scopes.first().Members.isEmpty() == true);
    CHECK(frames.first().Scopes.first().Problem.contains(QStringLiteral("Unmapped")) == true);
    events.append(identity);
    recording.insert(QStringLiteral("traceEvents"), events);
    CHECK(ReadRecordedFrames(recording).first().Problem.contains(QStringLiteral("Ambiguous")) == true);
}

TEST_CASE("GPU costs apply physical grouping only to the submitting frame", "[profiling][editor]")
{
    QJsonObject trace = MakeRecording();
    QJsonArray rows = trace.value(QStringLiteral("ludusGpuGraphFrames")).toArray();
    QJsonObject second = rows.last().toObject();
    second.insert(QStringLiteral("runtime_sha256"), rows.first().toObject().value(QStringLiteral("runtime_sha256")));
    rows[1] = second;
    trace.insert(QStringLiteral("ludusGpuGraphFrames"), rows);
    QList<RecordedFrame> frames = ReadRecordedFrames(trace);
    REQUIRE(frames.size() == 2);
    CHECK(frames.first().Scopes.first().Members.size() == 2);
    CHECK(frames.last().Scopes.first().Members.isEmpty() == true);
    CHECK(frames.last().Scopes.first().Problem.contains(QStringLiteral("Unmapped")) == true);
    trace.insert(QStringLiteral("ludusGpuTiming"), QJsonObject{{QStringLiteral("passTimingSupported"), false}});
    trace.insert(QStringLiteral("traceEvents"), QJsonArray{});
    frames = ReadRecordedFrames(trace);
    CHECK(frames.first().Problem.contains(QStringLiteral("unsupported")) == true);
    CHECK(frames.first().Scopes.first().Nanoseconds == -1);
    CHECK(frames.last().Scopes.size() == 3);
    second.insert(QStringLiteral("mergedScopes"), QJsonArray{QJsonValue(QJsonArray{1, 1})});
    rows[1] = second;
    trace.insert(QStringLiteral("ludusGpuGraphFrames"), rows);
    frames = ReadRecordedFrames(trace);
    CHECK(frames.last().Problem.contains(QStringLiteral("Stale")) == true);
    CHECK(frames.last().Scopes.isEmpty() == true);
}

TEST_CASE("CPU-only recordings do not imply unsupported device timing", "[profiling][editor]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString trace = directory.filePath(QStringLiteral("coverage.json"));
    GpuRecordingDialog dialog(nullptr);
    QLabel* status = dialog.findChild<QLabel*>(QStringLiteral("recordedStatus"));
    REQUIRE(status != nullptr);
    QJsonObject coverage{{QStringLiteral("gpuRequested"), false}, {QStringLiteral("passTimingSupported"), false}};
    QJsonObject recording{{QStringLiteral("traceEvents"), QJsonArray{}}, {QStringLiteral("ludusGpuTiming"), coverage}};
    WriteFixture(trace, QJsonDocument(recording).toJson());
    dialog.Load(trace);
    CHECK(status->text().contains(QStringLiteral("Record GPU or Both")) == true);
    coverage.insert(QStringLiteral("gpuRequested"), true);
    recording.insert(QStringLiteral("ludusGpuTiming"), coverage);
    WriteFixture(trace, QJsonDocument(recording).toJson());
    dialog.Load(trace);
    CHECK(status->text().contains(QStringLiteral("unsupported")) == true);
}

TEST_CASE("GPU cost navigation pins the trace and opens only matching read-only source", "[profiling][editor]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString trace = directory.filePath(QStringLiteral("recording.json"));
    const QString shader = directory.filePath(QStringLiteral("west.slang"));
    WriteFixture(trace, QJsonDocument(MakeRecording()).toJson());
    GpuRecordingDialog dialog(nullptr);
    dialog.Load(trace);
    dialog.show();
    QTreeWidget* scopes = dialog.findChild<QTreeWidget*>(QStringLiteral("recordedScopes"));
    QPlainTextEdit* details = dialog.findChild<QPlainTextEdit*>(QStringLiteral("recordedDetails"));
    QComboBox* frame = dialog.findChild<QComboBox*>(QStringLiteral("recordedFrame"));
    REQUIRE(scopes != nullptr);
    REQUIRE(details != nullptr);
    REQUIRE(frame != nullptr);
    REQUIRE(scopes->topLevelItemCount() == 3);
    CHECK(scopes->topLevelItem(2)->text(2) == QStringLiteral("Culled"));
    QTreeWidgetItem* group = scopes->topLevelItem(0);
    REQUIRE(group->childCount() == 2);
    CHECK(group->text(1) == QStringLiteral("73120"));
    CHECK(group->text(2) == QStringLiteral("Group only"));
    CHECK(group->child(0)->text(1).isEmpty() == true);
    CHECK(group->child(1)->text(1).isEmpty() == true);
    WriteFixture(trace, QByteArrayLiteral("{}"));
    QTest::keyClick(scopes, Qt::Key_Down);
    REQUIRE(scopes->currentItem() == group->child(0));
    QTest::keyClick(scopes, Qt::Key_Right);
    QTest::keyClick(scopes, Qt::Key_Down);
    REQUIRE(details->toPlainText().contains(QStringLiteral("WestColor")) == true);
    CHECK(details->toPlainText().contains(QStringLiteral("main.lushader.json")) == true);
    WriteFixture(shader, QByteArrayLiteral("new draft"));
    dialog.RevealSource(shader);
    CHECK(details->toPlainText().contains(QStringLiteral("Stale")) == true);
    CHECK(details->toPlainText().contains(QStringLiteral("new draft")) == false);
    QFile draft(shader);
    REQUIRE(draft.open(QIODevice::ReadOnly) == true);
    CHECK(draft.readAll() == QByteArrayLiteral("new draft"));
    draft.close();
    WriteFixture(shader, QByteArrayLiteral("void Shade() {}"));
    dialog.RevealSource(shader);
    CHECK(details->isReadOnly() == true);
    CHECK(details->toPlainText().contains(QStringLiteral("void Shade() {}")) == true);
    QTest::keyClick(frame, Qt::Key_Down);
    REQUIRE(scopes->topLevelItemCount() == 1);
    CHECK(scopes->topLevelItem(0)->childCount() == 0);
    QTest::keyClick(frame, Qt::Key_Up);
    CHECK(scopes->topLevelItemCount() == 3);
    dialog.Load(trace);
    CHECK(scopes->topLevelItemCount() == 3);
}
} // namespace ludus::editor
