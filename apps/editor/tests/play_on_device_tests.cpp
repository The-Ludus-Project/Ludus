// Play on Device Editor integration tests (#3613): local settings isolation, CLI event parsing, snapshot
// precondition checks, real QProcess job orchestration (prepare -> deploy, failure recovery, unknown install,
// reinstall, cancellation) and PlayOnDeviceDialog summary/mismatch/keyboard checks.
#include "internal/play_on_device.h"
#include "internal/play_on_device_dialog.h"
#include "internal/world_document.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace Qt::StringLiterals;
using foundation::int32;

constexpr foundation::uint32 TEST_WIDTH = 1640;
constexpr foundation::uint32 TEST_HEIGHT = 1180;
constexpr foundation::float32 TEST_FOV = 0.85F;
// Longer than the 15 s that a cancelled job gives its process. Windows has no request that stops a console process, so
// there each cancellation lasts until the job kills the process.
constexpr int32 JOB_WAIT_MILLISECONDS = 25000;
constexpr int32 CANCEL_DELAY_MILLISECONDS = 150;

bool WriteTextFile(const QString& path, const QByteArray& content)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) == true && file.write(content) == content.size();
}

QByteArray ReadTextFile(const QString& path)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return {};
    }
    return file.readAll();
}

bool EnsureDirectory(const QString& path)
{
    return QDir().mkpath(path);
}

QString FindPythonInterpreter()
{
    const QString path = QStandardPaths::findExecutable(QStringLiteral("python3"));
    return path.isEmpty() == false ? path : QStringLiteral("python3");
}

struct TestFixture final
{
    QTemporaryDir Root;
    QString ProjectRoot;
    QString ToolingRoot;
    QString OutputDirectory;
    QString StateDirectory;
    QString PlayerAppPath;
    QString ProfilePath;
    QString EditorExecutable;
    QString DeployScriptPath;
    QString ArgumentsLogPath;
    PlayOnDeviceSnapshot Snapshot;
    PlayOnDeviceSettings Settings;
    WorldDocument World;
};

void BuildValidFixture(TestFixture& outFixture)
{
    REQUIRE(outFixture.Root.isValid() == true);
    outFixture.ProjectRoot = outFixture.Root.filePath(QStringLiteral("project"));
    outFixture.ToolingRoot = outFixture.Root.filePath(QStringLiteral("tooling"));
    outFixture.OutputDirectory = outFixture.Root.filePath(QStringLiteral("demo-output"));
    outFixture.StateDirectory = outFixture.Root.filePath(QStringLiteral("deploy-state"));
    outFixture.PlayerAppPath = outFixture.Root.filePath(QStringLiteral("ludus_device_player.app"));
    outFixture.ProfilePath = outFixture.Root.filePath(QStringLiteral("dev.mobileprovision"));
    outFixture.EditorExecutable = outFixture.Root.filePath(QStringLiteral("fake_editor"));
    outFixture.ArgumentsLogPath = outFixture.Root.filePath(QStringLiteral("args.jsonl"));
    outFixture.DeployScriptPath =
        QDir(outFixture.ToolingRoot).filePath(QStringLiteral("scripts/python/mobile_deploy.py"));

    REQUIRE(EnsureDirectory(outFixture.ProjectRoot) == true);
    REQUIRE(EnsureDirectory(outFixture.OutputDirectory) == true);
    REQUIRE(EnsureDirectory(outFixture.PlayerAppPath) == true);
    REQUIRE(WriteTextFile(outFixture.ProfilePath, "fake-profile") == true);
    REQUIRE(WriteTextFile(outFixture.EditorExecutable, "#!/bin/sh\nexit 0\n") == true);
    REQUIRE(QFile::setPermissions(outFixture.EditorExecutable,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner) == true);

    const QString packageDir = QDir(outFixture.ToolingRoot).filePath(QStringLiteral("scripts/python/ludus_tools"));
    REQUIRE(WriteTextFile(QDir(packageDir).filePath(QStringLiteral("__init__.py")), "") == true);
    const QByteArray fakePrepareMain = R"PY(
import json, os, sys, time
from pathlib import Path

log_path = os.environ.get("LUDUS_TEST_ARGS_LOG")
if log_path:
    with open(log_path, "a", encoding="utf-8") as handle:
        handle.write(json.dumps({"tool": "prepare", "argv": sys.argv[1:]}) + "\n")

mode = os.environ.get("LUDUS_TEST_PREPARE_MODE", "ok")
if mode == "hang":
    time.sleep(30)
    sys.exit(130)
if mode == "fail":
    print(json.dumps({"error": {"code": "DeviceDemoUnsupported", "message": "RayTracing pass is not supported yet."}}))
    sys.exit(1)

output = Path(sys.argv[sys.argv.index("prepare") + 2])
output.mkdir(parents=True, exist_ok=True)
(output / "current.json").write_text('{"generation":"abc123def456"}', encoding="utf-8")
applied = sys.argv[sys.argv.index("--applied-world") + 1] if "--applied-world" in sys.argv else ""
has_applied = bool(applied) and Path(applied).is_file()
print(json.dumps({
    "device_package": {
        "identity": "abc123def4567890fedcba9876543210",
        "package": str(output / "generations" / "abc123def4567890fedcba9876543210"),
        "previous": "",
        "target": "ipados-metal",
        "world": {"path": "authoring/demo.world.json", "applied_edits": has_applied},
        "graph": {
            "manifest": "renderer/main.lushader.json",
            "configuration": "Showcase",
            "generation": "gen-42",
            "settings": {"exposure": 1.5, "tint": True},
        },
        "shaders": 2,
    }
}))
)PY";
    REQUIRE(WriteTextFile(QDir(packageDir).filePath(QStringLiteral("__main__.py")), fakePrepareMain) == true);

    const QByteArray fakeDeploy = R"PY(
import json, os, sys

log_path = os.environ.get("LUDUS_TEST_ARGS_LOG")
if log_path:
    with open(log_path, "a", encoding="utf-8") as handle:
        handle.write(json.dumps({"tool": "deploy", "argv": sys.argv[1:]}) + "\n")

action = "devices"
for token in sys.argv[1:]:
    if token in ("devices", "deploy", "reinstall"):
        action = token
        break

if action == "devices":
    print(json.dumps({
        "event": "result",
        "status": "passed",
        "devices": [
            {"handle": "ipad-11223344", "marketingName": "iPad Pro 11-inch (M4)", "model": "iPad16,3",
             "osVersion": "27.2.1", "ready": True, "problems": []}
        ],
    }), flush=True)
    sys.exit(0)

mode = os.environ.get("LUDUS_TEST_DEPLOY_MODE", "ok")
if action == "reinstall":
    print(json.dumps({"event": "stage", "stage": "install", "status": "passed", "seconds": 0.2}), flush=True)
    print(json.dumps({
        "event": "result", "status": "passed", "stage": "first-frame",
        "build": "prevbuild1234567", "launch": "nonce01", "retained": "prevbuild1234567",
        "deviceChanges": {"install": "replaced", "launch": "started"},
    }), flush=True)
    sys.exit(0)

if mode == "blocked":
    print(json.dumps({"event": "stage", "stage": "select", "status": "blocked", "message": "locked"}), flush=True)
    print(json.dumps({
        "event": "result", "status": "blocked", "stage": "select",
        "reason": "The iPad is locked.", "repair": "Unlock the iPad and retry.",
        "deviceChanges": {"install": "none", "launch": "none"},
    }), flush=True)
    sys.exit(4)

if mode == "unknown":
    print(json.dumps({"event": "stage", "stage": "install", "status": "failed", "message": "cable lost"}), flush=True)
    print(json.dumps({
        "event": "result", "status": "unknown", "stage": "install",
        "reason": "The connection dropped after installation started.",
        "repair": "Reconnect and choose Reinstall Previous Demo.",
        "deviceChanges": {"install": "unknown", "launch": "none"},
    }), flush=True)
    sys.exit(5)

if mode == "install-interrupt":
    import signal, time
    def stop_without_result(signum, frame):
        sys.exit(130)
    signal.signal(signal.SIGTERM, stop_without_result)
    print(json.dumps({"event": "stage", "stage": "install", "status": "started", "message": "installing"}), flush=True)
    time.sleep(30)
    sys.exit(130)

print(json.dumps({"event": "stage", "stage": "demo", "status": "passed", "message": "verified"}), flush=True)
print(json.dumps({"event": "stage", "stage": "first-frame", "status": "passed", "message": "presented"}), flush=True)
print(json.dumps({
    "event": "result", "status": "passed", "build": "build00011122233", "launch": "nonce99",
    "demo": {"package": "abc123def4567890", "graph": "gen-42"}, "retained": "build00011122233",
    "deviceChanges": {"install": "replaced", "launch": "started"},
}), flush=True)
)PY";
    REQUIRE(WriteTextFile(outFixture.DeployScriptPath, fakeDeploy) == true);

    outFixture.Snapshot =
    {
        .ProjectRoot = outFixture.ProjectRoot,
        .RelativeWorld = QStringLiteral("authoring/demo.world.json"),
        .StartingWorld = QStringLiteral("authoring/start.world.json"),
        .HasUnsavedAppliedEdits = true,
        .HasUnappliedEdits = false,
        .UnappliedEditCount = 0,
        .IsSceneBusy = false,
        .HasCamera = true,
        .IsPerspectiveCamera = true,
        .Camera =
        {
            .View =
            {
                .EyeWorld = {4.0, 2.0, 6.0},
                .TargetWorld = {0.0, 1.0, 0.0},
                .UpWorld = {0.0, 1.0, 0.0},
                .VerticalFov = TEST_FOV,
            },
            .Width = TEST_WIDTH,
            .Height = TEST_HEIGHT,
        },
        .Graph =
        {
            .IsLoaded = true,
            .IsBuiltIn = false,
            .IsDirty = false,
            .IsJobActive = false,
            .IsBuildPending = false,
            .IsPreviewPresented = true,
            .IsPreviewCurrent = true,
            .IsPreviewFallback = false,
            .PresentedGeneration = 7,
            .PresentedSourceRevision = 12,
            .PresentedInputIdentity = QByteArray::fromHex("0123456789abcdef"),
            .GraphManifestPath = QStringLiteral("renderer/main.lushader.json"),
            .RootGraphPath = QStringLiteral("renderer/main.lurender.json"),
            .Configuration = QStringLiteral("Showcase"),
            .PresentedBuildTreePath =
                QDir(outFixture.ProjectRoot).filePath(QStringLiteral("out/render-graph/main/build")),
            .BuildProblem = {},
            .SettingsSummary = QStringLiteral("exposure=1.5, tint=true"),
            .BuildSettings = {},
        },
        .EditorExecutable = outFixture.EditorExecutable,
        .OutputDirectory = outFixture.OutputDirectory,
        .PythonPath = FindPythonInterpreter(),
        .ToolingRoot = outFixture.ToolingRoot,
        .DeployStateDirectory = outFixture.StateDirectory,
        .DeployScriptPath = outFixture.DeployScriptPath,
    };

    outFixture.Settings =
    {
        .DeviceHandle = QStringLiteral("ipad-11223344"),
        .ProfilePath = outFixture.ProfilePath,
        .PlayerAppPath = outFixture.PlayerAppPath,
        .AndroidPlayerPath = {},
        .BundleId = QStringLiteral("com.example.ludus.demo"),
        .OutputDirectory = outFixture.OutputDirectory,
        .LastDemoIdentity = {},
        .LastDemoWorld = {},
        .LastDemoGraph = {},
        .LastDemoConfiguration = {},
        .LastDemoRevision = {},
        .LastVerifiedAt = {},
    };

    QString loadError;
    const QByteArray minimalWorld = R"JSON({
        "format": "LudusWorld",
        "version": 1,
        "entities": []
    })JSON";
    if (outFixture.World.Load(minimalWorld, loadError) == false)
    {
        // Fall back to empty default document if minimal schema requires extra fields.
        outFixture.World = WorldDocument{};
    }
}

bool WaitForOutcome(PlayOnDeviceJob& inoutJob, PlayOnDeviceOutcome& outOutcome)
{
    QEventLoop loop;
    bool hasOutcome = false;
    const QMetaObject::Connection connection =
        QObject::connect(&inoutJob, &PlayOnDeviceJob::Finished, &loop, [&](const PlayOnDeviceOutcome& outcome) {
            outOutcome = outcome;
            hasOutcome = true;
            loop.quit();
        });
    QTimer::singleShot(JOB_WAIT_MILLISECONDS, &loop, &QEventLoop::quit);
    if (inoutJob.IsActive() == true)
    {
        loop.exec();
    }
    QObject::disconnect(connection);
    return hasOutcome;
}
} // namespace

TEST_CASE("Play on Device settings persist locally without touching project files", "[editor][play-on-device]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString iniPath = temporary.filePath(QStringLiteral("editor.ini"));
    QSettings settings(iniPath, QSettings::IniFormat);
    const PlayOnDeviceSettings original
    {
        .DeviceHandle = QStringLiteral("ipad-11223344"),
        .ProfilePath = QStringLiteral("/local/dev.mobileprovision"),
        .PlayerAppPath = QStringLiteral("/local/ludus_device_player.app"),
        .AndroidPlayerPath = QStringLiteral("/local/ludus-device-player-debug.apk"),
        .BundleId = QStringLiteral("com.example.demo"),
        .OutputDirectory = QStringLiteral("/local/out"),
        .LastDemoIdentity = QStringLiteral("abcdef012345"),
        .LastDemoWorld = QStringLiteral("authoring/demo.world.json"),
        .LastDemoGraph = QStringLiteral("renderer/main.lushader.json"),
        .LastDemoConfiguration = QStringLiteral("Showcase"),
        .LastDemoRevision = QStringLiteral("gen 7 · source rev 12"),
        .LastVerifiedAt = QStringLiteral("2026-12-29T16:00:00Z"),
    };
    WritePlayOnDeviceSettings(settings, original);
    settings.sync();
    CHECK(ReadPlayOnDeviceSettings(settings) == original);
}

TEST_CASE("Play on Device parsers handle devices, events and prepare output", "[editor][play-on-device]")
{
    QList<PlayOnDeviceDevice> devices;
    QString error;
    const QByteArray devicesJson =
        R"({"event":"stage","stage":"devices","status":"passed"})"
        "\n"
        R"({"event":"result","status":"passed","devices":[{"handle":"ipad-1","marketingName":"iPad Pro","model":"iPad16,3","osVersion":"27.2","ready":true,"problems":[]},{"handle":"ipad-2","marketingName":"iPad Air","model":"iPad15,1","osVersion":"27.1","ready":false,"problems":["not connected"]}]})"
        "\n";
    REQUIRE(ParseMobileDeployDevicesOutput(devicesJson, devices, error) == true);
    REQUIRE(devices.size() == 2);
    CHECK(devices[0].IsReady == true);
    CHECK(devices[1].IsReady == false);
    CHECK(devices[1].DescribeDisplay().contains(QStringLiteral("not connected")) == true);
    CHECK(error.isEmpty() == true);

    // A computer with the tools of one platform lists its devices and says how to get the others.
    const QByteArray androidJson =
        R"({"event":"result","status":"passed","devices":[{"handle":"android-1","platform":"Android","marketingName":"Samsung SM-F731N","model":"SM-F731N","osVersion":"17","ready":false,"problems":["not authorized for USB debugging"]}],"unavailable":[{"platform":"iOS","reason":"Not installed: xcrun.","repair":"Install Xcode."}]})";
    REQUIRE(ParseMobileDeployDevicesOutput(androidJson, devices, error) == true);
    REQUIRE(devices.size() == 1);
    CHECK(devices[0].DescribeDisplay() ==
          QStringLiteral("android-1 — Samsung SM-F731N (Android 17) · Not ready: not authorized for USB debugging"));
    CHECK(error == QStringLiteral("iOS devices are not listed: Not installed: xcrun. Install Xcode."));
    error.clear();

    PlayOnDeviceEvent stageEvent;
    REQUIRE(
        ParseMobileDeployEventLine(R"({"event":"stage","stage":"first-frame","status":"passed","message":"presented"})",
                                   stageEvent) == true);
    CHECK(stageEvent.IsStage == true);
    CHECK(stageEvent.Stage == QStringLiteral("first-frame"));

    PlayOnDevicePreparedResult prepared;
    const QByteArray prepareJson =
        R"({"device_package":{"identity":"deadbeef","package":"/p","previous":"old","target":"ipados-metal","world":{"path":"a.world.json","applied_edits":true},"graph":{"manifest":"r/main.lushader.json","configuration":"Custom","generation":"g1","settings":{"bias":0.25}},"shaders":2}})";
    REQUIRE(ParseDevicePrepareOutput(prepareJson, prepared, error) == true);
    CHECK(prepared.Identity == QStringLiteral("deadbeef"));
    CHECK(prepared.HasAppliedEdits == true);
    CHECK(prepared.SettingsSummary.contains(QStringLiteral("bias=0.25")) == true);

    const QByteArray prepareError = R"({"error":{"code":"DeviceDemoUnsupported","message":"Compute unsupported"}})";
    CHECK(ParseDevicePrepareOutput(prepareError, prepared, error) == false);
    CHECK(error.contains(QStringLiteral("Compute unsupported")) == true);
}

TEST_CASE("Play on Device validates preconditions and detects mismatches", "[editor][play-on-device]")
{
    TestFixture fixture;
    BuildValidFixture(fixture);
    QString problem;

    CHECK(fixture.Snapshot.HasWorldDiffersFromStart() == true);
    CHECK(fixture.Snapshot.HasGraphMismatch() == false);
    CHECK(fixture.Snapshot.CanStartDeploy(fixture.Settings, problem) == true);
    CHECK(problem.isEmpty() == true);

    PlayOnDeviceSnapshot unapplied = fixture.Snapshot;
    unapplied.HasUnappliedEdits = true;
    unapplied.UnappliedEditCount = 2;
    CHECK(unapplied.CanStartDeploy(fixture.Settings, problem) == false);
    CHECK(problem.contains(QStringLiteral("2 unapplied World edits")) == true);

    PlayOnDeviceSnapshot builtIn = fixture.Snapshot;
    builtIn.Graph.IsBuiltIn = true;
    CHECK(builtIn.CanStartDeploy(fixture.Settings, problem) == false);
    CHECK(problem.contains(QStringLiteral("Engine Raster")) == true);

    PlayOnDeviceSnapshot stale = fixture.Snapshot;
    stale.Graph.IsPreviewCurrent = false;
    CHECK(stale.HasGraphMismatch() == true);
    CHECK(stale.CanOfferBuildAndPreview() == true);
    CHECK(stale.CanStartDeploy(fixture.Settings, problem) == false);
    CHECK(problem.contains(QStringLiteral("Build & Preview")) == true);

    PlayOnDeviceSnapshot ortho = fixture.Snapshot;
    ortho.IsPerspectiveCamera = false;
    CHECK(ortho.CanStartDeploy(fixture.Settings, problem) == false);
    CHECK(problem.contains(QStringLiteral("Perspective")) == true);

    PlayOnDeviceSettings missingDevice = fixture.Settings;
    missingDevice.DeviceHandle.clear();
    CHECK(fixture.Snapshot.CanStartDeploy(missingDevice, problem) == false);
    CHECK(problem.contains(QStringLiteral("never picks a device automatically")) == true);
}

TEST_CASE("Play on Device job runs prepare then deploy and handles failures, unknown installs and cancel",
          "[editor][play-on-device]")
{
    TestFixture fixture;
    BuildValidFixture(fixture);
    qunsetenv("LUDUS_TEST_PREPARE_MODE");
    qunsetenv("LUDUS_TEST_DEPLOY_MODE");
    qputenv("LUDUS_TEST_ARGS_LOG", fixture.ArgumentsLogPath.toUtf8());

    // 1. Happy path: prepare -> deploy -> ReadyToUnplug.
    {
        PlayOnDeviceJob job;
        PlayOnDeviceOutcome outcome;
        REQUIRE(job.StartDeploy(fixture.Snapshot, fixture.World, fixture.Settings) == true);
        REQUIRE(WaitForOutcome(job, outcome) == true);
        CHECK(outcome.Status == PlayOnDeviceStatus::ReadyToUnplug);
        CHECK(outcome.DemoIdentity == QStringLiteral("abc123def4567890fedcba9876543210"));
        CHECK(outcome.HasAppliedEdits == true);
        CHECK(outcome.GraphSettings.contains(QStringLiteral("exposure=1.5")) == true);
        const QByteArray log = ReadTextFile(fixture.ArgumentsLogPath);
        CHECK(log.contains("--applied-world") == true);
        CHECK(log.contains("--presented-generation") == true);
        CHECK(log.contains("--bundle-id") == true);
        CHECK(QDir(fixture.OutputDirectory).entryList({QStringLiteral(".request-*")}, QDir::Dirs).isEmpty() == true);
    }

    // 2. Prepare failure never invokes mobile_deploy.
    {
        QFile::remove(fixture.ArgumentsLogPath);
        qputenv("LUDUS_TEST_PREPARE_MODE", "fail");
        PlayOnDeviceJob job;
        PlayOnDeviceOutcome outcome;
        REQUIRE(job.StartDeploy(fixture.Snapshot, fixture.World, fixture.Settings) == true);
        REQUIRE(WaitForOutcome(job, outcome) == true);
        CHECK(outcome.Status == PlayOnDeviceStatus::Failed);
        CHECK(outcome.Summary.contains(QStringLiteral("RayTracing")) == true);
        CHECK(outcome.CanReinstallPrevious == true);
        CHECK(ReadTextFile(fixture.ArgumentsLogPath).contains("\"tool\": \"deploy\"") == false);
        qunsetenv("LUDUS_TEST_PREPARE_MODE");
    }

    // 3. Blocked deploy (exit 4) reports actionable repair.
    {
        qputenv("LUDUS_TEST_DEPLOY_MODE", "blocked");
        PlayOnDeviceJob job;
        PlayOnDeviceOutcome outcome;
        REQUIRE(job.StartDeploy(fixture.Snapshot, fixture.World, fixture.Settings) == true);
        REQUIRE(WaitForOutcome(job, outcome) == true);
        CHECK(outcome.Status == PlayOnDeviceStatus::Blocked);
        CHECK(outcome.Repair.contains(QStringLiteral("Unlock")) == true);
        CHECK(outcome.CanReinstallPrevious == true);
    }

    // 4. Unknown install (exit 5) followed by Reinstall Previous Demo.
    {
        qputenv("LUDUS_TEST_DEPLOY_MODE", "unknown");
        PlayOnDeviceJob job;
        PlayOnDeviceOutcome outcome;
        REQUIRE(job.StartDeploy(fixture.Snapshot, fixture.World, fixture.Settings) == true);
        REQUIRE(WaitForOutcome(job, outcome) == true);
        CHECK(outcome.Status == PlayOnDeviceStatus::InstallUnknown);
        CHECK(outcome.CanReinstallPrevious == true);

        qunsetenv("LUDUS_TEST_DEPLOY_MODE");
        REQUIRE(job.StartReinstall(fixture.Snapshot, fixture.Settings) == true);
        REQUIRE(WaitForOutcome(job, outcome) == true);
        CHECK(outcome.Status == PlayOnDeviceStatus::ReadyToUnplug);
    }

    // 5. Cancellation during prepare discards staging and returns Cancelled.
    {
        qputenv("LUDUS_TEST_PREPARE_MODE", "hang");
        PlayOnDeviceJob job;
        PlayOnDeviceOutcome outcome;
        REQUIRE(job.StartDeploy(fixture.Snapshot, fixture.World, fixture.Settings) == true);
        QTimer::singleShot(CANCEL_DELAY_MILLISECONDS, &job, &PlayOnDeviceJob::Cancel);
        REQUIRE(WaitForOutcome(job, outcome) == true);
        CHECK(outcome.Status == PlayOnDeviceStatus::Cancelled);
        CHECK(QDir(fixture.OutputDirectory).entryList({QStringLiteral(".request-*")}, QDir::Dirs).isEmpty() == true);
        qunsetenv("LUDUS_TEST_PREPARE_MODE");
    }

    // 6. Cancellation after install starts without a final result preserves InstallUnknown and stage.
    {
        qputenv("LUDUS_TEST_DEPLOY_MODE", "install-interrupt");
        PlayOnDeviceJob job;
        PlayOnDeviceOutcome outcome;
        const QMetaObject::Connection cancelOnInstall = QObject::connect(
            &job,
            &PlayOnDeviceJob::StageChanged,
            &job,
            [&job](PlayOnDeviceStage stage, const QString&, const QString& detail) {
                if (stage == PlayOnDeviceStage::Deploying && detail.contains(QStringLiteral("install:")) == true)
                {
                    job.Cancel();
                }
            });
        REQUIRE(job.StartDeploy(fixture.Snapshot, fixture.World, fixture.Settings) == true);
        REQUIRE(WaitForOutcome(job, outcome) == true);
        QObject::disconnect(cancelOnInstall);
        CHECK(outcome.Status == PlayOnDeviceStatus::InstallUnknown);
        CHECK(outcome.Stage == QStringLiteral("install"));
        CHECK(outcome.CanReinstallPrevious == true);
        qunsetenv("LUDUS_TEST_DEPLOY_MODE");
    }
    qunsetenv("LUDUS_TEST_ARGS_LOG");
}

TEST_CASE("Play on Device dialog shows summary, mismatch repair and keyboard controls", "[editor][play-on-device]")
{
    TestFixture fixture;
    BuildValidFixture(fixture);
    PlayOnDeviceDialog dialog;
    dialog.SetSettings(fixture.Settings);
    dialog.SetSnapshot(fixture.Snapshot);

    CHECK(dialog.GetWorldSummary().contains(QStringLiteral("differs from Starting World")) == true);
    CHECK(dialog.GetWorldSummary().contains(QStringLiteral("unsaved applied edits")) == true);
    CHECK(dialog.GetGraphSummary().contains(QStringLiteral("Showcase")) == true);
    CHECK(dialog.GetGraphSummary().contains(QStringLiteral("exposure=1.5")) == true);
    CHECK(dialog.GetRevisionSummary().contains(QStringLiteral("gen 7")) == true);

    QPushButton* deployButton = dialog.findChild<QPushButton*>(QStringLiteral("playOnDevice.deploy"));
    REQUIRE(deployButton != nullptr);
    CHECK(deployButton->isDefault() == true);
    CHECK(deployButton->isEnabled() == true);

    PlayOnDeviceSnapshot stale = fixture.Snapshot;
    stale.Graph.IsPreviewCurrent = false;
    dialog.SetSnapshot(stale);
    CHECK(deployButton->isEnabled() == false);
    QPushButton* buildButton = dialog.findChild<QPushButton*>(QStringLiteral("playOnDevice.buildAndPreview"));
    REQUIRE(buildButton != nullptr);
    CHECK(buildButton->isHidden() == false);
    bool didRequestBuild = false;
    QObject::connect(&dialog, &PlayOnDeviceDialog::BuildAndPreviewRequested, &dialog, [&]() {
        didRequestBuild = true;
    });
    buildButton->click();
    CHECK(didRequestBuild == true);
}

TEST_CASE("Play on Device prepares and deploys to a selected Android device without Apple signing",
          "[editor][play-on-device]")
{
    TestFixture fixture;
    BuildValidFixture(fixture);
    fixture.Settings.DeviceHandle = QStringLiteral("android-5566aabb");
    fixture.Settings.ProfilePath.clear();

    // The iPad player does not satisfy an Android device.
    QString problem;
    CHECK(HasCompletePlayOnDeviceSetup(fixture.Settings) == false);
    CHECK(fixture.Snapshot.CanStartDeploy(fixture.Settings, problem) == false);
    CHECK(problem.contains(QStringLiteral("android-device-player-development")) == true);

    const QString player = fixture.Root.filePath(QStringLiteral("ludus-device-player-debug.apk"));
    REQUIRE(WriteTextFile(player, "apk") == true);
    fixture.Settings.AndroidPlayerPath = player;
    CHECK(HasCompletePlayOnDeviceSetup(fixture.Settings) == true);
    REQUIRE(fixture.Snapshot.CanStartDeploy(fixture.Settings, problem) == true);

    qunsetenv("LUDUS_TEST_PREPARE_MODE");
    qunsetenv("LUDUS_TEST_DEPLOY_MODE");
    qputenv("LUDUS_TEST_ARGS_LOG", fixture.ArgumentsLogPath.toUtf8());
    PlayOnDeviceJob job;
    PlayOnDeviceOutcome outcome;
    REQUIRE(job.StartDeploy(fixture.Snapshot, fixture.World, fixture.Settings) == true);
    REQUIRE(WaitForOutcome(job, outcome) == true);
    CHECK(outcome.Status == PlayOnDeviceStatus::ReadyToUnplug);
    REQUIRE(job.StartReinstall(fixture.Snapshot, fixture.Settings) == true);
    REQUIRE(WaitForOutcome(job, outcome) == true);
    qunsetenv("LUDUS_TEST_ARGS_LOG");
    const QByteArray log = ReadTextFile(fixture.ArgumentsLogPath);
    CHECK(log.contains(R"("--target", "android-vulkan")") == true);
    CHECK(log.contains(R"("--device", "android-5566aabb")") == true);
    CHECK(log.contains("ludus-device-player-debug.apk") == true);
    CHECK(log.contains("--profile") == false);
    CHECK(log.contains("--bundle-id") == false);
}

TEST_CASE("Play on Device dialog keeps each platform's player while the device changes", "[editor][play-on-device]")
{
    TestFixture fixture;
    BuildValidFixture(fixture);
    PlayOnDeviceDialog dialog;
    dialog.SetSettings(fixture.Settings);
    dialog.SetSnapshot(fixture.Snapshot);
    dialog.show();
    QComboBox* device = dialog.findChild<QComboBox*>(QStringLiteral("playOnDevice.device"));
    QLineEdit* player = dialog.findChild<QLineEdit*>(QStringLiteral("playOnDevice.playerApp"));
    QLineEdit* profile = dialog.findChild<QLineEdit*>(QStringLiteral("playOnDevice.profile"));
    QLineEdit* bundle = dialog.findChild<QLineEdit*>(QStringLiteral("playOnDevice.bundleId"));
    QLabel* note = dialog.findChild<QLabel*>(QStringLiteral("playOnDevice.signingNote"));
    REQUIRE(device != nullptr);
    REQUIRE(player != nullptr);
    REQUIRE(profile != nullptr);
    REQUIRE(bundle != nullptr);
    REQUIRE(note != nullptr);
    CHECK(player->text() == fixture.PlayerAppPath);
    CHECK(profile->isVisible() == true);

    device->setEditText(QStringLiteral("android-5566aabb"));
    CHECK(player->text().isEmpty() == true);
    CHECK(profile->isVisible() == false);
    CHECK(bundle->isVisible() == false);
    CHECK(note->text().contains(QStringLiteral("debug key")) == true);
    player->setText(QStringLiteral("/local/ludus-device-player-debug.apk"));
    CHECK(dialog.GetSettings().AndroidPlayerPath == QStringLiteral("/local/ludus-device-player-debug.apk"));
    CHECK(dialog.GetSettings().PlayerAppPath == fixture.PlayerAppPath);

    device->setEditText(QStringLiteral("ipad-11223344"));
    CHECK(player->text() == fixture.PlayerAppPath);
    CHECK(profile->isVisible() == true);
    CHECK(profile->text() == fixture.ProfilePath);
}

TEST_CASE("FindDefaultAndroidPlayer locates the built APK", "[editor][play-on-device]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    CHECK(FindDefaultAndroidPlayer(temporary.path(), {}).isEmpty() == true);
    const QString package = temporary.filePath(
        QStringLiteral("apps/device_player/android/build/outputs/apk/debug/ludus-device-player-debug.apk"));
    REQUIRE(WriteTextFile(package, "apk") == true);
    CHECK(FindDefaultAndroidPlayer(temporary.path(), {}) == QFileInfo(package).canonicalFilePath());
}

TEST_CASE("FindDefaultDevicePlayerApp locates built iPad player bundle", "[editor][play-on-device]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString bundle =
        temporary.filePath(QStringLiteral("out/build/ios-device-player-development/apps/device_player/"
                                          "ludus_device_player.app"));
    REQUIRE(EnsureDirectory(bundle) == true);
    const QString found = FindDefaultDevicePlayerApp(temporary.path(), {});
    CHECK(QFileInfo(found).canonicalFilePath() == QFileInfo(bundle).canonicalFilePath());
}
} // namespace ludus::editor::tests
