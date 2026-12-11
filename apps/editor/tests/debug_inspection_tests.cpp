#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/dap_client.h"
#include "internal/debug_inspection.h"
#include "internal/luau_debug_adapter.h"
#include "internal/script_code_document.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTreeWidget>

using namespace ludus::editor;

#if !defined(Q_OS_WASM)
namespace
{
constexpr int DAP_START_TIMEOUT_MILLISECONDS = 5000;

bool AwaitProcessStarts(const QSignalSpy& started, qsizetype expectedStarts)
{
    // QProcess can emit started synchronously on Windows. Count an already delivered signal.
    return QTest::qWaitFor([&started, expectedStarts]() { return started.size() >= expectedStarts; },
                           DAP_START_TIMEOUT_MILLISECONDS);
}
} // namespace
#endif

TEST_CASE("Debugger watches only project the current selected frame", "[editor][debugger]")
{
    DebugInspection inspection;
    QLineEdit* names = inspection.findChild<QLineEdit*>();
    REQUIRE(names != nullptr);
    names->setText(QStringLiteral("amount, missing"));
    const QList<DebugFrameLocation> frames{
        {
            .Function = QStringLiteral("helper"),
            .Path = QStringLiteral("/project/door.luau"),
            .Line = 4,
            .Detail = {},
            .Node = {},
        },
        {
            .Function = QStringLiteral("caller"),
            .Path = QStringLiteral("/project/door.luau"),
            .Line = 9,
            .Detail = {},
            .Node = {},
        },
    };
    inspection.SetStop(
        { .Identity = QStringLiteral("run1/stop1"), .Summary = QStringLiteral("Luau invocation"), .Announcement = {} },
        frames);
    inspection.SetValues({{ .Name = QStringLiteral("amount"), .Value = QStringLiteral("42") }}, {});
    CHECK(inspection.GetInlineValues() == QStringLiteral("amount = 42   missing = unavailable"));
    QTreeWidget* stack = inspection.findChild<QTreeWidget*>(QStringLiteral("debugStack"));
    REQUIRE(stack != nullptr);
    stack->setCurrentItem(stack->topLevelItem(1));
    CHECK(inspection.GetFrameIndex() == 1);
    CHECK(inspection.GetInlineValues() == QStringLiteral("amount = unavailable   missing = unavailable"));
    inspection.SetStop(
        { .Identity = QStringLiteral("run1/stop2"), .Summary = QStringLiteral("Luau step"), .Announcement = {} },
        frames);
    CHECK(inspection.GetFrameIndex() == 0);
    inspection.SetValues({{ .Name = QStringLiteral("amount"), .Value = QStringLiteral("43") }}, {});
    CHECK(inspection.GetInlineValues() == QStringLiteral("amount = 43   missing = unavailable"));
    inspection.Clear(QStringLiteral("Disconnected"));
    CHECK(inspection.GetInlineValues().isEmpty());
}

TEST_CASE("Debugger decorations and F9 leave source revision and history intact", "[editor][debugger]")
{
    ScriptCodeDocument source;
    const QByteArray sourceBytes = QByteArrayLiteral("local amount = 41\namount += 1\n");
    source.SetBaseline(sourceBytes);
    CodeEditor editor;
    CodeDocumentController controller(editor);
    controller.Bind(&source);
    const CodeDocumentIdentity identity = source.GetSnapshot().Identity;
    const bool canUndo = source.CanUndo();
    QSignalSpy toggle(&editor, &CodeEditor::ToggleBreakpointRequested);
    editor.SetBreakpointMarkers({{ .Line = 2, .IsVerified = true, .Description = QStringLiteral("Bound") }}, true);
    editor.SetDebugLocation(2, QStringLiteral("amount = 41"));
    CHECK(editor.GetDebugLine() == 2);
    editor.show();
    editor.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&editor) == true);
    editor.setFocus();
    QTest::keyClick(&editor, Qt::Key_F9);
    CHECK(toggle.size() == 1);
    QSignalSpy gutterToggle(&editor, &CodeEditor::BreakpointLineRequested);
    QWidget* gutter = editor.findChild<QWidget*>(QStringLiteral("codeEditorGutter"));
    REQUIRE(gutter != nullptr);
    const QTextCursor secondLine(editor.document()->findBlockByNumber(1));
    QTest::mouseClick(gutter, Qt::LeftButton, Qt::NoModifier, QPoint(1, editor.cursorRect(secondLine).center().y()));
    REQUIRE(gutterToggle.size() == 1);
    CHECK(gutterToggle.first().first().toInt() == 2);
    editor.SetDebugLocation(0, {});
    CHECK(editor.GetDebugLine() == 0);
    CHECK(editor.toPlainText() == QStringLiteral("local amount = 41\namount += 1\n"));
    CHECK(source.GetDraft() == sourceBytes);
    CHECK(source.GetSnapshot().Identity == identity);
    CHECK(source.CanUndo() == canUndo);
    CHECK(source.IsDirty() == false);
}

TEST_CASE("Hosted Luau DAP scopes reject handles from an expired stop", "[editor][debugger][dap]")
{
    LuauDebugAdapter adapter;
    const auto request = [&adapter](const QString& command, const QJsonObject& arguments, const QString& stop) {
        return adapter.Request({{QStringLiteral("type"), QStringLiteral("request")},
                                {QStringLiteral("seq"), 21},
                                {QStringLiteral("command"), command},
                                {QStringLiteral("arguments"), arguments}},
                               stop);
    };
    const QJsonObject firstFrame{{QStringLiteral("source"), QStringLiteral("@asset/42")},
                                 {QStringLiteral("function"), QStringLiteral("keepAmount")},
                                 {QStringLiteral("line"), 27}};
    const QJsonObject caller{{QStringLiteral("source"), QStringLiteral("@asset/42")}, {QStringLiteral("line"), 32}};
    const QJsonObject local{{QStringLiteral("name"), QStringLiteral("amount")},
                            {QStringLiteral("kind"), 2},
                            {QStringLiteral("number"), 41}};
    const QJsonObject paused{{QStringLiteral("partial"), true},
                             {QStringLiteral("frames"), QJsonArray{firstFrame, caller}},
                             {QStringLiteral("locals"), QJsonArray{local}}};
    const QString firstStop = QStringLiteral("run1/stop1");
    adapter.SetSnapshot(firstStop, paused);
    const QJsonObject capabilities =
        request(QStringLiteral("initialize"), {}, {}).value(QStringLiteral("body")).toObject();
    CHECK(capabilities.value(QStringLiteral("supportsConditionalBreakpoints")).toBool() == false);
    CHECK(capabilities.value(QStringLiteral("supportsRestartRequest")).toBool() == true);
    const QJsonObject stack = request(QStringLiteral("stackTrace"), {{QStringLiteral("threadId"), 1}}, firstStop);
    CHECK(stack.value(QStringLiteral("request_seq")).toInt() == 21);
    REQUIRE(stack.value(QStringLiteral("success")).toBool() == true);
    const QJsonArray frames =
        stack.value(QStringLiteral("body")).toObject().value(QStringLiteral("stackFrames")).toArray();
    REQUIRE(frames.size() == 2);
    CHECK(frames.at(0).toObject().value(QStringLiteral("line")).toInt() == 27);
    const QJsonObject callerScope = request(QStringLiteral("scopes"), {{QStringLiteral("frameId"), 2}}, firstStop);
    CHECK(callerScope.value(QStringLiteral("success")).toBool() == false);
    CHECK(callerScope.value(QStringLiteral("message")).toString().contains(QStringLiteral("top frame only")));
    const QJsonObject scope = request(QStringLiteral("scopes"), {{QStringLiteral("frameId"), 1}}, firstStop);
    REQUIRE(scope.value(QStringLiteral("success")).toBool() == true);
    const QJsonValue handle = scope.value(QStringLiteral("body"))
                                  .toObject()
                                  .value(QStringLiteral("scopes"))
                                  .toArray()
                                  .at(0)
                                  .toObject()
                                  .value(QStringLiteral("variablesReference"));
    const QJsonObject arguments{{QStringLiteral("variablesReference"), handle}};
    const QJsonObject values = request(QStringLiteral("variables"), arguments, firstStop);
    CHECK(values.value(QStringLiteral("body"))
              .toObject()
              .value(QStringLiteral("variables"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("value"))
              .toString() == QStringLiteral("41"));

    // A new execution can reuse both the line and the local scope handle.
    const QString newStop = QStringLiteral("run2/stop1");
    QJsonObject newSnapshot = paused;
    newSnapshot.insert(QStringLiteral("locals"), QJsonArray{});
    adapter.SetSnapshot(newStop, newSnapshot);
    CHECK(request(QStringLiteral("variables"), arguments, firstStop).value(QStringLiteral("success")).toBool() ==
          false);
    CHECK(request(QStringLiteral("variables"), arguments, newStop)
              .value(QStringLiteral("body"))
              .toObject()
              .value(QStringLiteral("variables"))
              .toArray()
              .isEmpty() == true);
    CHECK(request(QStringLiteral("evaluate"), {}, newStop).value(QStringLiteral("success")).toBool() == false);

    const QJsonObject conditional{{QStringLiteral("line"), 27},
                                  {QStringLiteral("condition"), QStringLiteral("amount > 1")}};
    CHECK(LuauDebugAdapter::MakeBreakpointChange(QStringLiteral("42"), conditional, true, {}).isEmpty() == true);
    CHECK(LuauDebugAdapter::MakeExecutionCommand(QStringLiteral("next"), {{QStringLiteral("stop"), firstStop}})
              .value(QStringLiteral("stop")) == firstStop);
}

#if !defined(Q_OS_WASM)
TEST_CASE("DAP correlates replies and recovers after disconnect and malformed input", "[editor][debugger][dap]")
{
    DapClient client;
    QSignalSpy started(&client, &DapClient::Started);
    QSignalSpy reply(&client, &DapClient::Reply);
    QSignalSpy event(&client, &DapClient::Event);
    QSignalSpy ended(&client, &DapClient::Ended);
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    const QString fixture = QString::fromUtf8(LUDUS_DAP_FIXTURE);
    client.Start(python, {fixture, QStringLiteral("normal")});
    REQUIRE(AwaitProcessStarts(started, 1));
    const int request = client.Request(QStringLiteral("initialize"));
    REQUIRE(request > 0);
    REQUIRE(reply.wait(5000));
    CHECK(reply.size() == 1);
    CHECK(reply.first().at(0).toInt() == request);
    CHECK(reply.first().at(1).toString() == QStringLiteral("initialize"));
    if (event.isEmpty() == true)
    {
        REQUIRE(event.wait(5000));
    }
    CHECK(event.first().at(0).toString() == QStringLiteral("stopped"));
    client.Disconnect(false);
    REQUIRE(ended.wait(5000));
    CHECK(client.IsActive() == false);

    client.Start(python, {fixture, QStringLiteral("oversize")});
    REQUIRE(AwaitProcessStarts(started, 2));
    REQUIRE(client.Request(QStringLiteral("initialize")) > request);
    REQUIRE(ended.wait(5000));
    CHECK(ended.last().at(0).toString().contains(QStringLiteral("size")));
    CHECK(reply.size() == 1);
}

TEST_CASE("DAP drops a previous run's breakpoint reply after reopening the same source", "[editor][debugger][dap]")
{
    DapClient client;
    QSignalSpy started(&client, &DapClient::Started);
    QSignalSpy reply(&client, &DapClient::Reply);
    QSignalSpy ended(&client, &DapClient::Ended);
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    const QString fixture = QString::fromUtf8(LUDUS_DAP_FIXTURE);
    const QJsonObject source{{QStringLiteral("path"), QStringLiteral("/project/door.cpp")}};
    const QJsonObject arguments{{QStringLiteral("source"), source},
                                {QStringLiteral("breakpoints"), QJsonArray{QJsonObject{{QStringLiteral("line"), 2}}}}};
    client.Start(python, {fixture, QStringLiteral("hold-breakpoints")});
    REQUIRE(AwaitProcessStarts(started, 1));
    const int oldRequest = client.Request(QStringLiteral("setBreakpoints"), arguments);
    REQUIRE(oldRequest > 0);
    client.Disconnect(false);
    REQUIRE(ended.wait(5000));
    REQUIRE(reply.isEmpty());

    client.Start(python, {fixture, QStringLiteral("replay-breakpoints"), QString::number(oldRequest)});
    REQUIRE(AwaitProcessStarts(started, 2));
    const int current = client.Request(QStringLiteral("setBreakpoints"), arguments);
    REQUIRE(current > oldRequest);
    REQUIRE(reply.wait(5000));
    REQUIRE(reply.size() == 1);
    CHECK(reply.first().at(0).toInt() == current);
    const QJsonObject body = reply.first().at(2).toJsonObject();
    const QJsonObject breakpoint = body.value(QStringLiteral("breakpoints")).toArray().at(0).toObject();
    CHECK(breakpoint.value(QStringLiteral("line")).toInt() == 3);
    CHECK(breakpoint.value(QStringLiteral("verified")).toBool() == true);
    client.Disconnect(false);
    REQUIRE(ended.wait(5000));
}
#endif

#if defined(Q_OS_LINUX)
TEST_CASE("lldb-dap resolves a real source breakpoint and reads its live local", "[editor][debugger][lldb-dap]")
{
    const QString adapter = FindPinnedLldbDap();
    if (adapter.isEmpty() == true)
    {
        SKIP("Install lldb-dap from the pinned LLVM toolchain to run the native adapter fixture.");
    }
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const QString source = QString::fromUtf8(LUDUS_NATIVE_DEBUG_FIXTURE);
    const QString executable = directory.filePath(QStringLiteral("native_debug"));
    const QString optimization = GENERATE(QStringLiteral("-O0"), QStringLiteral("-O2"));

    QProcess compiler;
    compiler.start(QString::fromUtf8(LUDUS_TEST_CXX),
                   {QStringLiteral("-g"), optimization, source, QStringLiteral("-o"), executable});
    REQUIRE(compiler.waitForFinished(20000));
    INFO(compiler.readAllStandardError().constData());
    REQUIRE(compiler.exitCode() == 0);

    DapClient client;
    QSignalSpy started(&client, &DapClient::Started);
    QSignalSpy ended(&client, &DapClient::Ended);
    QString error;
    QList<QString> amounts;
    QList<QString> unusedValues;
    QList<int> stoppedLines;
    QList<QString> stoppedSources;
    QJsonValue thread;
    int resolvedLine = 0;
    QFile fixture(source);
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    int anchorLine = 0;
    int currentLine = 0;
    while (fixture.atEnd() == false)
    {
        ++currentLine;
        if (fixture.readLine().contains("Observe(amount)") == true)
        {
            REQUIRE(anchorLine == 0);
            anchorLine = currentLine;
        }
    }
    REQUIRE(anchorLine > 0);
    QObject::connect(
        &client,
        &DapClient::Reply,
        &client,
        [&](int, const QString& command, const QJsonObject& body, const QString& failure) {
            if (failure.isEmpty() == false)
            {
                error = failure;
                client.Disconnect(true);
                return;
            }
            if (command == QStringLiteral("initialize"))
            {
                static_cast<void>(client.Request(
                    QStringLiteral("launch"),
                    {{QStringLiteral("program"), executable},
                     {QStringLiteral("disableASLR"), false},
                     {QStringLiteral("initCommands"),
                      QJsonArray{QStringLiteral("settings set symbols.enable-external-lookup false")}}}));
            }
            else if (command == QStringLiteral("setBreakpoints"))
            {
                const QJsonArray points = body.value(QStringLiteral("breakpoints")).toArray();
                if (points.size() == 1 && points.first().toObject().value(QStringLiteral("verified")).toBool() == true)
                {
                    resolvedLine = points.first().toObject().value(QStringLiteral("line")).toInt();
                }
                static_cast<void>(client.Request(QStringLiteral("configurationDone")));
            }
            else if (command == QStringLiteral("stackTrace"))
            {
                const QJsonArray frames = body.value(QStringLiteral("stackFrames")).toArray();
                if (frames.isEmpty() == false)
                {
                    const QJsonObject frame = frames.first().toObject();
                    stoppedLines.append(frame.value(QStringLiteral("line")).toInt());
                    stoppedSources.append(
                        frame.value(QStringLiteral("source")).toObject().value(QStringLiteral("path")).toString());
                    static_cast<void>(client.Request(QStringLiteral("scopes"),
                                                     {{QStringLiteral("frameId"), frame.value(QStringLiteral("id"))}}));
                }
            }
            else if (command == QStringLiteral("scopes"))
            {
                for (const QJsonValue entry : body.value(QStringLiteral("scopes")).toArray())
                {
                    const QJsonObject scope = entry.toObject();
                    if (scope.value(QStringLiteral("presentationHint")) == QStringLiteral("locals") ||
                        scope.value(QStringLiteral("name")) == QStringLiteral("Locals"))
                    {
                        static_cast<void>(client.Request(QStringLiteral("variables"),
                                                         {{QStringLiteral("variablesReference"),
                                                           scope.value(QStringLiteral("variablesReference"))}}));
                        break;
                    }
                }
            }
            else if (command == QStringLiteral("variables"))
            {
                QString amount;
                QString unused;
                for (const QJsonValue entry : body.value(QStringLiteral("variables")).toArray())
                {
                    const QJsonObject value = entry.toObject();
                    if (value.value(QStringLiteral("name")) == QStringLiteral("amount"))
                    {
                        amount = value.value(QStringLiteral("value")).toString();
                    }
                    else if (value.value(QStringLiteral("name")) == QStringLiteral("unused"))
                    {
                        unused = value.value(QStringLiteral("value")).toString();
                    }
                }
                amounts.append(amount);
                unusedValues.append(unused);
                if (amounts.size() == 1)
                {
                    static_cast<void>(
                        client.Request(QStringLiteral("continue"), {{QStringLiteral("threadId"), thread}}));
                }
                else
                {
                    client.Disconnect(true);
                }
            }
        });
    QObject::connect(&client, &DapClient::Event, &client, [&](const QString& event, const QJsonObject& body) {
        if (event == QStringLiteral("initialized"))
        {
            static_cast<void>(client.Request(
                QStringLiteral("setBreakpoints"),
                {{QStringLiteral("source"), QJsonObject{{QStringLiteral("path"), source}}},
                 {QStringLiteral("breakpoints"), QJsonArray{QJsonObject{{QStringLiteral("line"), anchorLine}}}}}));
        }
        else if (event == QStringLiteral("stopped"))
        {
            thread = body.value(QStringLiteral("threadId"));
            static_cast<void>(client.Request(QStringLiteral("stackTrace"),
                                             {{QStringLiteral("threadId"), thread}, {QStringLiteral("levels"), 8}}));
        }
    });
    client.Start(adapter);
    REQUIRE(AwaitProcessStarts(started, 1));
    REQUIRE(client.Request(
                QStringLiteral("initialize"),
                {{QStringLiteral("adapterID"), QStringLiteral("lldb")}, {QStringLiteral("linesStartAt1"), true}}) > 0);
    REQUIRE(ended.wait(15000));
    INFO(error.toStdString());
    REQUIRE(error.isEmpty());
    CHECK(resolvedLine == anchorLine);
    CHECK(stoppedLines == QList<int>{resolvedLine, resolvedLine});
    CHECK(stoppedSources == QList<QString>{source, source});
    CHECK(amounts == QList<QString>{QStringLiteral("42"), QStringLiteral("47")});
    REQUIRE(unusedValues.size() == 2);
    if (optimization == QStringLiteral("-O0"))
    {
        CHECK(unusedValues == QList<QString>{QStringLiteral("141"), QStringLiteral("146")});
    }
    else
    {
        const QList<QString> expected{QStringLiteral("141"), QStringLiteral("146")};
        for (qsizetype index = 0; index < unusedValues.size(); ++index)
        {
            const QString& observed = unusedValues.at(index);
            CHECK((observed.isEmpty() == true || observed == expected.at(index) ||
                   observed.contains(QStringLiteral("available"), Qt::CaseInsensitive) == true ||
                   observed.contains(QStringLiteral("optimized"), Qt::CaseInsensitive) == true));
        }
    }
}
#endif
