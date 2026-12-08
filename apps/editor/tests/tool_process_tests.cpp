// Offscreen tests for ToolProcess protocol framing, credit accounting and event
// dispatch (design 8, 10). The adapter is a tiny controlled program (python) that
// emits protocol frames, so framing/decoding is exercised against a real process
// without a compiler toolchain. These use an event loop, never waitFor*.

#include "internal/controller.h"
#include "internal/play_process.h"
#include "internal/tool_process.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <QTimer>

using namespace ludus::editor;

namespace
{
template <typename Predicate>
bool WaitForPlay(Predicate&& predicate)
{
    QElapsedTimer timer;
    timer.start();
    while (predicate() == false && timer.elapsed() < 5000)
    {
        QTest::qWait(10);
    }
    return predicate();
}
} // namespace

TEST_CASE("Debugger stop notifications disable reload until Continue", "[editor][play][debugger]")
{
    QTemporaryDir dir;
    REQUIRE(QDir().mkpath(dir.filePath(QStringLiteral("scripts/python"))));
    QFile adapter(dir.filePath(QStringLiteral("scripts/python/play_tool.py")));
    REQUIRE(adapter.open(QIODevice::WriteOnly));
    adapter.write(
        "import sys, json\n"
        "print(json.dumps({'protocol':1,'type':'ready'}), flush=True)\n"
        "request = json.loads(sys.stdin.readline())\n"
        "epoch = request['epoch']\n"
        "print(json.dumps({'protocol':1,'type':'result','epoch':epoch,'request':'0000000000000001',"
        "'status':'Ok','host':{'state':'Paused'}}), flush=True)\n"
        "print(json.dumps({'protocol':1,'type':'debugger_state','epoch':epoch,'stopped':True,'pid':123}), flush=True)\n"
        "request = json.loads(sys.stdin.readline())\n"
        "if request['type'] == 'ack': request = json.loads(sys.stdin.readline())\n"
        "assert request['type'] == 'command' and request['command']['command'] == 'Status', request\n"
        "print(json.dumps({'protocol':1,'type':'debugger_state','epoch':epoch,'stopped':False,'pid':123}), "
        "flush=True)\n"
        "request = json.loads(sys.stdin.readline())\n"
        "assert request['type'] == 'close', request\n"
        "print(json.dumps({'protocol':1,'type':'ended','epoch':epoch,'cleanup_confirmed':True,'reason':'Stopped'}), "
        "flush=True)\n");
    adapter.close();
    EditorController controller({});
    QFile project(dir.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(project.open(QIODevice::WriteOnly));
    project.write("{\"version\":1,\"name\":\"debug guard\",\"provider\":\"cmake\",\"source_dir\":\".\","
                  "\"preset\":\"linux-clang-debug\",\"target\":\"game\",\"run\":{\"cwd\":\".\",\"args\":[]}}");
    project.close();
    controller.OpenProject(project.fileName());
    REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
    auto* play = controller.findChild<PlayProcess*>();
    REQUIRE(play != nullptr);
    PlayLaunch launch;
    launch.Python = QStringLiteral("python3");
    launch.ToolingRoot = dir.path();
    launch.Epoch = 1;
    launch.StartRequest = {{QStringLiteral("type"), QStringLiteral("start")}};
    REQUIRE(play->Start(launch));
    REQUIRE(WaitForPlay([&]() { return controller.PlayState().DebuggerStopped; }));
    CHECK_FALSE(controller.CanBuildReload());
    CHECK_FALSE(controller.CanEditProperties());
    controller.PlayCommand(QStringLiteral("Resume"));
    controller.RefreshSessionDetails();
    REQUIRE(WaitForPlay([&]() { return controller.PlayState().DebuggerStopped == false; }));
    CHECK(controller.CanBuildReload());
    play->Close();
    REQUIRE(WaitForPlay([&]() { return play->Active() == false; }));
}

TEST_CASE("Trusted host cleanup uncertainty blocks edits and permits explicit Stop", "[editor][play][recovery]")
{
    QTemporaryDir dir;
    REQUIRE(QDir().mkpath(dir.filePath(QStringLiteral("scripts/python"))));
    QFile adapter(dir.filePath(QStringLiteral("scripts/python/play_tool.py")));
    REQUIRE(adapter.open(QIODevice::WriteOnly));
    adapter.write(
        "import sys, json\n"
        "print(json.dumps({'protocol':1,'type':'ready'}), flush=True)\n"
        "request = json.loads(sys.stdin.readline())\n"
        "epoch = request['epoch']\n"
        "print(json.dumps({'protocol':1,'type':'result','epoch':epoch,'request':'0000000000000001',"
        "'status':'RestartRequired','host':{'state':'CleanupUnknown','generation':'0000000000000002'}}), flush=True)\n"
        "stop = json.loads(sys.stdin.readline())\n"
        "if stop['type'] == 'ack': stop = json.loads(sys.stdin.readline())\n"
        "assert stop['command']['command'] == 'Stop', stop\n"
        "print(json.dumps({'protocol':1,'type':'ended','epoch':epoch,'cleanup_confirmed':True,'reason':'Stopped'}), "
        "flush=True)\n"
        "sys.stdin.readline()\n");
    adapter.close();
    EditorController controller({});
    auto* play = controller.findChild<PlayProcess*>();
    REQUIRE(play != nullptr);
    PlayLaunch launch;
    launch.Python = QStringLiteral("python3");
    launch.ToolingRoot = dir.path();
    launch.Epoch = 1;
    launch.StartRequest = {{QStringLiteral("type"), QStringLiteral("start")}};
    REQUIRE(play->Start(launch));
    REQUIRE(WaitForPlay([&]() { return controller.PlayState().Phase == PlayPhase::CleanupUnknown; }));
    CHECK_FALSE(controller.CanEditProperties());
    CHECK_FALSE(controller.CanBuildReload());
    CHECK_FALSE(controller.Caps().CanOpen);
    CHECK(controller.Caps().CanStop);
    controller.Stop();
    REQUIRE(WaitForPlay([&]() { return controller.Caps().CanOpen; }));
    CHECK(controller.PlayState().Phase == PlayPhase::Stopped);
}

TEST_CASE("Unexpected Play owner teardown retires callbacks before member destruction", "[editor][play][lifetime]")
{
    QTemporaryDir dir;
    REQUIRE(QDir().mkpath(dir.filePath(QStringLiteral("scripts/python"))));
    QFile adapter(dir.filePath(QStringLiteral("scripts/python/play_tool.py")));
    REQUIRE(adapter.open(QIODevice::WriteOnly));
    adapter.write(
        "import sys, json\n"
        "print(json.dumps({'protocol':1,'type':'ready'}), flush=True)\n"
        "request = json.loads(sys.stdin.readline())\n"
        "print(json.dumps({'protocol':1,'type':'phase','epoch':request['epoch'],'phase':'Running'}), flush=True)\n"
        "sys.stdin.read()\n");
    adapter.close();
    QObject observation;
    bool tearingDown = false;
    int lateCallbacks = 0;
    {
        PlayProcess play;
        QObject::connect(&play, &PlayProcess::Finished, &observation, [&](bool) {
            if (tearingDown)
            {
                ++lateCallbacks;
            }
        });
        QObject::connect(&play, &PlayProcess::Event, &observation, [&](const QJsonObject&) {
            if (tearingDown)
            {
                ++lateCallbacks;
            }
        });
        QSignalSpy events(&play, &PlayProcess::Event);
        PlayLaunch launch;
        launch.Python = QStringLiteral("python3");
        launch.ToolingRoot = dir.path();
        launch.Epoch = 1;
        launch.StartRequest = {{QStringLiteral("type"), QStringLiteral("start")}};
        REQUIRE(play.Start(launch));
        REQUIRE(WaitForPlay([&]() { return events.isEmpty() == false; }));
        REQUIRE(play.Active());
        tearingDown = true;
    }
    CHECK(lateCallbacks == 0);
}

namespace
{
// Write a small python adapter that emits the given frames (one per line) after
// `ready`, echoing the job id. It reads the request but ignores its contents
// beyond the job. This stands in for editor_tool.py's wire behavior only.
QString WriteFakeAdapter(QTemporaryDir& dir, const QString& body)
{
    const QString path = dir.filePath(QStringLiteral("fake_adapter.py"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    QTextStream stream(&file);
    stream << body;
    file.close();
    return path;
}

ludus::foundation::Array<ProtocolEvent> RunAdapter(const QString& adapterBody,
                                                   ToolOperation op = ToolOperation::Configure,
                                                   const QString& hostedWindowAddress = {},
                                                   bool shouldWaitForGameWindow = false)
{
    QTemporaryDir dir;
    const QString adapter = WriteFakeAdapter(dir, adapterBody);

    ToolProcess tool;
    ludus::foundation::Array<ProtocolEvent> events;
    QObject::connect(&tool, &ToolProcess::Event, &tool, [&events](const ProtocolEvent& e) { events.Add(e); });

    ToolLaunch launch;
    launch.PythonPath = QStringLiteral("python3");
    launch.AdapterPath = adapter;
    launch.ToolingRoot = dir.path();
    launch.ProjectPath = dir.filePath(QStringLiteral("ludus.project.json"));
    launch.ExpectedSha256 = QString(64, QLatin1Char('a'));
    launch.Operation = op;
    launch.HostedWindowAddress = hostedWindowAddress;
    launch.ShouldWaitForGameWindow = shouldWaitForGameWindow;
    launch.Job = 1;

    REQUIRE(tool.Start(launch));

    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&tool, &ToolProcess::Event, &loop, [&](const ProtocolEvent& e) {
        if (e.Kind == ProtocolEvent::Type::Result || e.Kind == ProtocolEvent::Type::Error)
        {
            QTimer::singleShot(50, &loop, &QEventLoop::quit);
        }
    });
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    guard.start(10000);
    loop.exec();
    return events;
}
} // namespace

TEST_CASE("Ready then a well-formed result is dispatched in order", "[editor][tool]")
{
    const QString body = QStringLiteral(
        "import sys, json\n"
        "sys.stdout.write(json.dumps({'protocol':1,'type':'ready'})+'\\n'); sys.stdout.flush()\n"
        "line = sys.stdin.readline()\n"
        "job = json.loads(line)['job']\n"
        "sys.stdout.write(json.dumps({'protocol':1,'job':job,'type':'phase','stage':'configuring'})+'\\n')\n"
        "sys.stdout.write(json.dumps({'protocol':1,'job':job,'type':'result','outcome':'success',"
        "'stage':'configuring','code':'Ok','message':'done','cleanup_confirmed':True,"
        "'exit_code':0,'signal':None})+'\\n')\n"
        "sys.stdout.flush()\n");
    const auto events = RunAdapter(body);
    REQUIRE(events.GetSize() >= 3);
    CHECK(events.GetFirst().Kind == ProtocolEvent::Type::Ready);
    bool sawResult = false;
    for (const ProtocolEvent& e : events)
    {
        if (e.Kind == ProtocolEvent::Type::Result)
        {
            sawResult = true;
            CHECK(e.Outcome == QStringLiteral("success"));
            CHECK(e.Code == ResultCode::Ok);
            CHECK(e.CleanupConfirmed);
        }
    }
    CHECK(sawResult);
}

TEST_CASE("Only Build and Run carries the game's hosted-window address", "[editor][tool][play]")
{
    // The fake adapter reports the request's hosted_window field (or null) as its result message.
    const QString body = QStringLiteral(
        "import sys, json\n"
        "sys.stdout.write(json.dumps({'protocol':1,'type':'ready'})+'\\n'); sys.stdout.flush()\n"
        "request = json.loads(sys.stdin.readline())\n"
        "sys.stdout.write(json.dumps({'protocol':1,'job':request['job'],'type':'result','outcome':'success',"
        "'stage':'running','code':'Ok','message':json.dumps(request.get('hosted_window')),"
        "'cleanup_confirmed':True,'exit_code':0,'signal':None})+'\\n')\n"
        "sys.stdout.flush()\n");
    const QString address = QStringLiteral("1:") + QString(64, QLatin1Char('e')) + QStringLiteral(":/tmp/w");
    const auto messageOf = [](const ludus::foundation::Array<ProtocolEvent>& events) {
        for (const ProtocolEvent& event : events)
        {
            if (event.Kind == ProtocolEvent::Type::Result)
            {
                return event.Message;
            }
        }
        return QString();
    };
    CHECK(messageOf(RunAdapter(body, ToolOperation::BuildRun, address)) ==
          QLatin1Char('"') + address + QLatin1Char('"'));
    // Without an address the game opens in its own window; other operations never carry one.
    CHECK(messageOf(RunAdapter(body, ToolOperation::BuildRun)) == QStringLiteral("null"));
    CHECK(messageOf(RunAdapter(body, ToolOperation::Build, address)) == QStringLiteral("null"));
}

TEST_CASE("A job mismatch is a protocol error", "[editor][tool]")
{
    const QString body =
        QStringLiteral("import sys, json\n"
                       "sys.stdout.write(json.dumps({'protocol':1,'type':'ready'})+'\\n'); sys.stdout.flush()\n"
                       "sys.stdin.readline()\n"
                       "sys.stdout.write(json.dumps({'protocol':1,'job':'000000000000ffff','type':'phase',"
                       "'stage':'configuring'})+'\\n'); sys.stdout.flush()\n");
    const auto events = RunAdapter(body);
    bool sawError = false;
    for (const ProtocolEvent& e : events)
    {
        if (e.Kind == ProtocolEvent::Type::Error && e.Code == ResultCode::ProtocolError)
        {
            sawError = true;
        }
    }
    CHECK(sawError);
}

TEST_CASE("A ready timer delivered after an editor stall reads the queued ready line first", "[editor][tool]")
{
    // The adapter reports ready, leaves a marker saying so, then answers the request.
    QTemporaryDir dir;
    const QString marker = dir.filePath(QStringLiteral("ready-written"));
    const QString adapter = WriteFakeAdapter(
        dir,
        QStringLiteral("import sys, json\n"
                       "sys.stdout.write(json.dumps({'protocol':1,'type':'ready'})+'\\n'); sys.stdout.flush()\n"
                       "open(%1, 'w').close()\n"
                       "job = json.loads(sys.stdin.readline())['job']\n"
                       "sys.stdout.write(json.dumps({'protocol':1,'job':job,'type':'result','outcome':'success',"
                       "'stage':'configuring','code':'Ok','message':'done','cleanup_confirmed':True,"
                       "'exit_code':0,'signal':None})+'\\n'); sys.stdout.flush()\n")
            .arg(QStringLiteral("'%1'").arg(marker)));
    ToolProcess tool;
    ludus::foundation::Array<ProtocolEvent> events;
    QObject::connect(&tool, &ToolProcess::Event, &tool, [&events](const ProtocolEvent& e) { events.Add(e); });
    ToolLaunch launch;
    launch.PythonPath = QStringLiteral("python3");
    launch.AdapterPath = adapter;
    launch.ToolingRoot = dir.path();
    launch.ProjectPath = dir.filePath(QStringLiteral("ludus.project.json"));
    launch.ExpectedSha256 = QString(64, QLatin1Char('a'));
    launch.Operation = ToolOperation::Configure;
    launch.Job = 1;
    REQUIRE(tool.Start(launch) == true);

    // A stalled GUI thread: the ready line reaches the pipe while the event loop does not run...
    constexpr qint64 ADAPTER_START_LIMIT_MILLISECONDS = 30'000;
    QElapsedTimer waited;
    waited.start();
    while (QFileInfo::exists(marker) == false && waited.elapsed() < ADAPTER_START_LIMIT_MILLISECONDS)
    {
        ludus::foundation::threading::SleepFor(ludus::foundation::time::Milliseconds(10));
    }
    REQUIRE(QFileInfo::exists(marker) == true);
    // ...and when it runs again, the overdue ready timer is delivered before the stdout notification.
    QTimer* readyTimer = tool.findChild<QTimer*>(QStringLiteral("toolProcessReadyTimer"));
    REQUIRE(readyTimer != nullptr);
    REQUIRE(QMetaObject::invokeMethod(readyTimer, "timeout") == true);

    const auto hasEnded = [&events]() {
        for (const ProtocolEvent& e : events)
        {
            if (e.Kind == ProtocolEvent::Type::Result || e.Kind == ProtocolEvent::Type::Error)
            {
                return true;
            }
        }
        return false;
    };
    REQUIRE(QTest::qWaitFor(hasEnded, 10'000) == true);
    REQUIRE(events.GetSize() >= 2);
    CHECK(events.GetFirst().Kind == ProtocolEvent::Type::Ready);
    for (const ProtocolEvent& e : events)
    {
        INFO(e.Message.toStdString());
        CHECK(e.Kind != ProtocolEvent::Type::Error);
    }
    CHECK(events.GetLast().Kind == ProtocolEvent::Type::Result);
    CHECK(events.GetLast().Code == ResultCode::Ok);
}

TEST_CASE("An adapter that fails before reading its request reports why, not a job mismatch", "[editor][tool]")
{
    // editor_tool.py answers a missing or malformed request with a result that cannot echo a job.
    const QString body = QStringLiteral(
        "import sys, json\n"
        "sys.stdout.write(json.dumps({'protocol':1,'type':'ready'})+'\\n'); sys.stdout.flush()\n"
        "sys.stdin.readline()\n"
        "sys.stdout.write(json.dumps({'protocol':1,'type':'result','outcome':'failed','stage':'configuring',"
        "'code':'ProtocolError','message':'no request received within 60 seconds','cleanup_confirmed':True,"
        "'exit_code':None,'signal':None})+'\\n'); sys.stdout.flush()\n");
    const auto events = RunAdapter(body);
    bool hasReason = false;
    for (const ProtocolEvent& e : events)
    {
        if (e.Kind == ProtocolEvent::Type::Error && e.Code == ResultCode::ProtocolError)
        {
            CHECK(e.Message.contains(QStringLiteral("job mismatch")) == false);
            hasReason = hasReason == true || e.Message.contains(QStringLiteral("no request received")) == true;
        }
    }
    CHECK(hasReason == true);
}

TEST_CASE("Unknown event type is rejected in version 1", "[editor][tool]")
{
    const QString body = QStringLiteral(
        "import sys, json\n"
        "sys.stdout.write(json.dumps({'protocol':1,'type':'ready'})+'\\n'); sys.stdout.flush()\n"
        "job = json.loads(sys.stdin.readline())['job']\n"
        "sys.stdout.write(json.dumps({'protocol':1,'job':job,'type':'mystery'})+'\\n'); sys.stdout.flush()\n");
    const auto events = RunAdapter(body);
    bool sawError = false;
    for (const ProtocolEvent& e : events)
    {
        if (e.Kind == ProtocolEvent::Type::Error && e.Code == ResultCode::ProtocolError)
        {
            sawError = true;
        }
    }
    CHECK(sawError);
}

TEST_CASE("Exit without a terminal result is never success", "[editor][tool]")
{
    const QString body =
        QStringLiteral("import sys, json\n"
                       "sys.stdout.write(json.dumps({'protocol':1,'type':'ready'})+'\\n'); sys.stdout.flush()\n"
                       "sys.stdin.readline()\n"
                       "sys.exit(0)\n");
    const auto events = RunAdapter(body);
    bool sawCleanupUnknown = false;
    for (const ProtocolEvent& e : events)
    {
        if (e.Kind == ProtocolEvent::Type::Error && e.Code == ResultCode::CleanupUnknown)
        {
            sawCleanupUnknown = true;
            CHECK_FALSE(e.CleanupConfirmed);
        }
    }
    CHECK(sawCleanupUnknown);
}

TEST_CASE("Output frames carry text and a monotonic end_offset", "[editor][tool]")
{
    const QString body =
        QStringLiteral("import sys, json\n"
                       "sys.stdout.write(json.dumps({'protocol':1,'type':'ready'})+'\\n'); sys.stdout.flush()\n"
                       "job = json.loads(sys.stdin.readline())['job']\n"
                       "sys.stdout.write(json.dumps({'protocol':1,'job':job,'type':'output','stage':'building',"
                       "'stream':'stdout','text':'hello','end_offset':'0000000000000010'})+'\\n')\n"
                       "sys.stdout.write(json.dumps({'protocol':1,'job':job,'type':'result','outcome':'success',"
                       "'stage':'building','code':'Ok','message':'','cleanup_confirmed':True,'exit_code':0,"
                       "'signal':None})+'\\n'); sys.stdout.flush()\n");
    const auto events = RunAdapter(body, ToolOperation::Build);
    bool sawOutput = false;
    for (const ProtocolEvent& e : events)
    {
        if (e.Kind == ProtocolEvent::Type::Output)
        {
            sawOutput = true;
            CHECK(e.Text == QStringLiteral("hello"));
            CHECK(e.EndOffset == 0x10);
        }
    }
    CHECK(sawOutput);
}

TEST_CASE("A debugger frame cannot claim game Running or escape its operation", "[editor][debug][protocol]")
{
    const QString prefix = QStringLiteral("import json, sys\n"
                                          "print(json.dumps({'protocol':1, 'type':'ready'}), flush=True)\n"
                                          "r=json.loads(sys.stdin.readline())\n"
                                          "e={'protocol':1, 'job':r['job'], 'pid':123, 'executable':'/game'}\n");
    for (const QString& body : {
             QStringLiteral("e['type']='runtime_started'\n"),
             QStringLiteral("e.update(type='debugger_started', pid=-1)\n"),
             QStringLiteral("e.update(type='debugger_started', pid=1.5)\n"),
         })
    {
        const auto events =
            RunAdapter(prefix + body + QStringLiteral("print(json.dumps(e), flush=True)\n"), ToolOperation::BuildDebug);
        bool rejected = false;
        for (const auto& event : events)
        {
            rejected = rejected || event.Kind == ProtocolEvent::Type::Error;
            CHECK(event.Kind != ProtocolEvent::Type::DebuggerStarted);
            CHECK(event.Kind != ProtocolEvent::Type::RuntimeStarted);
        }
        CHECK(rejected);
    }
    const auto events =
        RunAdapter(prefix + QStringLiteral("e['type']='debugger_started'\nprint(json.dumps(e), flush=True)\n"));
    bool rejected = false;
    for (const auto& event : events)
    {
        rejected = rejected || event.Kind == ProtocolEvent::Type::Error;
    }
    CHECK(rejected);
}

TEST_CASE("World Play and window-waiting Launch report runtime readiness", "[editor][tool][play][protocol]")
{
    const QString body = QStringLiteral("import json, sys\n"
                                        "print(json.dumps({'protocol':1,'type':'ready'}), flush=True)\n"
                                        "r=json.loads(sys.stdin.readline())\n"
                                        "print(json.dumps({'protocol':1,'job':r['job'],'type':'runtime_ready'}), "
                                        "flush=True)\n"
                                        "print(json.dumps({'protocol':1,'job':r['job'],'type':'result',"
                                        "'outcome':'success','code':'Ok','message':'runtime exited cleanly',"
                                        "'cleanup_confirmed':True}), flush=True)\n");
    struct ReadinessCase
    {
        ToolOperation Operation;
        bool ShouldWaitForGameWindow;
        bool ShouldAcceptReadiness;
    };
    for (const ReadinessCase scenario : {ReadinessCase{ToolOperation::PlayWorld, false, true},
                                         ReadinessCase{ToolOperation::BuildRun, true, true},
                                         ReadinessCase{ToolOperation::BuildRun, false, false},
                                         ReadinessCase{ToolOperation::BuildDebug, false, false}})
    {
        INFO(ToolOperationName(scenario.Operation) << " with window wait " << scenario.ShouldWaitForGameWindow);
        bool isReady = false;
        bool isRejected = false;
        for (const ProtocolEvent& event : RunAdapter(body, scenario.Operation, {}, scenario.ShouldWaitForGameWindow))
        {
            isReady = isReady || event.Kind == ProtocolEvent::Type::RuntimeReady;
            isRejected = isRejected || event.Kind == ProtocolEvent::Type::Error;
        }
        CHECK(isReady == scenario.ShouldAcceptReadiness);
        CHECK(isRejected != scenario.ShouldAcceptReadiness);
    }
}

TEST_CASE("Setup identity is bounded and belongs to a setup operation", "[editor][project][protocol]")
{
    const QString prefix = QStringLiteral("import json, sys\n"
                                          "print(json.dumps({'protocol':1,'type':'ready'}), flush=True)\n"
                                          "r=json.loads(sys.stdin.readline())\n"
                                          "e={'protocol':1,'job':r['job'],'type':'setup_details'}\n");
    const QString suffix = QStringLiteral("print(json.dumps(e), flush=True)\n"
                                          "print(json.dumps({'protocol':1,'job':r['job'],'type':'result',"
                                          "'outcome':'success','code':'Ok','message':'Setup checked',"
                                          "'cleanup_confirmed':True}), flush=True)\n");
    const auto valid = RunAdapter(prefix + QStringLiteral("e['text']='Installation: /' + '日本語/' * 100\n") + suffix,
                                  ToolOperation::ProjectCheck);
    bool sawDetails = false;
    for (const auto& event : valid)
    {
        CHECK(event.Kind != ProtocolEvent::Type::Error);
        if (event.Kind == ProtocolEvent::Type::SetupDetails)
        {
            CHECK(event.Text.endsWith(QStringLiteral("日本語/")));
            CHECK(event.Text.toUtf8().size() > 256);
            sawDetails = true;
        }
    }
    CHECK(sawDetails);
    for (const auto& operation : {ToolOperation::ProjectCheck, ToolOperation::Build})
    {
        const auto rejected = RunAdapter(prefix + QStringLiteral("e['text']='日' * 6000\n") + suffix, operation);
        bool sawError = false;
        for (const auto& event : rejected)
        {
            CHECK(event.Kind != ProtocolEvent::Type::SetupDetails);
            sawError = sawError || event.Kind == ProtocolEvent::Type::Error;
        }
        CHECK(sawError);
    }
    const auto unrelated = RunAdapter(prefix + QStringLiteral("e['text']='identity'\n") + suffix, ToolOperation::Build);
    bool sawError = false;
    for (const auto& event : unrelated)
    {
        CHECK(event.Kind != ProtocolEvent::Type::SetupDetails);
        sawError = sawError || event.Kind == ProtocolEvent::Type::Error;
    }
    CHECK(sawError);
}

TEST_CASE("Engine pin reports are bounded, typed and belong to a setup check", "[editor][project][protocol]")
{
    const QString prefix = QStringLiteral("import json, sys\n"
                                          "print(json.dumps({'protocol':1,'type':'ready'}), flush=True)\n"
                                          "r=json.loads(sys.stdin.readline())\n"
                                          "e={'protocol':1,'job':r['job'],'type':'engine_pin','state':'stale',"
                                          "'installation':'/checkout/out/install/x','pinned_revision':'0361c59',"
                                          "'editor_revision':'5c74c12','editor_owned':True,'message':'drift'}\n");
    const QString suffix = QStringLiteral("print(json.dumps(e), flush=True)\n"
                                          "print(json.dumps({'protocol':1,'job':r['job'],'type':'result',"
                                          "'outcome':'success','code':'Ok','message':'Setup checked',"
                                          "'cleanup_confirmed':True}), flush=True)\n");
    const ludus::foundation::Array<ProtocolEvent> valid = RunAdapter(prefix + suffix, ToolOperation::ProjectCheck);
    bool hasSeenPin = false;
    for (const ProtocolEvent& event : valid)
    {
        CHECK(event.Kind != ProtocolEvent::Type::Error);
        if (event.Kind == ProtocolEvent::Type::EnginePin)
        {
            CHECK(event.Pin.State == EnginePinState::Stale);
            CHECK(event.Pin.IsEditorOwned);
            CHECK(event.Pin.PinnedRevision == QStringLiteral("0361c59"));
            CHECK(event.Pin.EditorRevision == QStringLiteral("5c74c12"));
            hasSeenPin = true;
        }
    }
    CHECK(hasSeenPin);
    struct RejectedCase
    {
        QString Body;
        ToolOperation Operation;
    };
    const RejectedCase rejectedCases[] = {
        {QString(), ToolOperation::Build},
        {QString(), ToolOperation::ProjectSetup},
        {QStringLiteral("e['state']='drifted'\n"), ToolOperation::ProjectCheck},
        {QStringLiteral("e['message']=''\n"), ToolOperation::ProjectCheck},
        {QStringLiteral("e['message']='m' * 9000\n"), ToolOperation::ProjectCheck},
    };
    for (const RejectedCase& rejectedCase : rejectedCases)
    {
        const ludus::foundation::Array<ProtocolEvent> rejected =
            RunAdapter(prefix + rejectedCase.Body + suffix, rejectedCase.Operation);
        bool hasSeenError = false;
        for (const ProtocolEvent& event : rejected)
        {
            CHECK(event.Kind != ProtocolEvent::Type::EnginePin);
            hasSeenError = hasSeenError || event.Kind == ProtocolEvent::Type::Error;
        }
        CHECK(hasSeenError);
    }
}

TEST_CASE("CI pin offers belong to a project repair", "[editor][project][protocol]")
{
    // Any repair may offer to move CI to the engine it selected: Use this editor's engine, or an
    // Automatic repair that moved the engine or failed on the project's pin check. A read-only
    // check may not, and verification_failed must be a boolean when present.
    const auto makeBody = [](const QString& extra) {
        return QStringLiteral("import json, sys\n"
                              "print(json.dumps({'protocol':1,'type':'ready'}), flush=True)\n"
                              "r=json.loads(sys.stdin.readline())\n"
                              "print(json.dumps({'protocol':1,'job':r['job'],'type':'ci_pin_offer','tools_ref':'c'*40,"
                              "'previous':'a'*40,'refresh':False,'files':['config/ludus-tools-revision.txt'],"
                              "'message':'move'%1}), flush=True)\n"
                              "print(json.dumps({'protocol':1,'job':r['job'],'type':'result','outcome':'failed',"
                              "'code':'ConfigureFailed','message':'configuring failed','cleanup_confirmed':True}), "
                              "flush=True)\n")
            .arg(extra);
    };
    bool hasOffer = false;
    for (const ProtocolEvent& event :
         RunAdapter(makeBody(QStringLiteral(",'verification_failed':True")), ToolOperation::ProjectSetup))
    {
        if (event.Kind == ProtocolEvent::Type::CiPinOffer)
        {
            hasOffer = true;
            CHECK(event.CiPin.IsAfterFailedVerification == true);
            CHECK(event.CiPin.Previous == QString(40, QLatin1Char('a')));
        }
        CHECK(event.Kind != ProtocolEvent::Type::Error);
    }
    CHECK(hasOffer == true);
    struct RejectedOffer
    {
        QString Extra;
        ToolOperation Operation;
    };
    for (const RejectedOffer& rejectedOffer :
         {RejectedOffer{QString(), ToolOperation::ProjectCheck},
          RejectedOffer{QStringLiteral(",'verification_failed':'yes'"), ToolOperation::ProjectSetup}})
    {
        bool hasSeenError = false;
        for (const ProtocolEvent& event : RunAdapter(makeBody(rejectedOffer.Extra), rejectedOffer.Operation))
        {
            CHECK(event.Kind != ProtocolEvent::Type::CiPinOffer);
            hasSeenError = hasSeenError || event.Kind == ProtocolEvent::Type::Error;
        }
        CHECK(hasSeenError == true);
    }
}
