#include "internal/document_well.h"
#include "internal/editor_commands.h"
#include "internal/editor_style.h"
#include "internal/flow_layout.h"
#include "internal/gpu_recording_dialog.h"
#include "internal/graphics_capture_panel.h"
#include "internal/hosted_profiling_session.h"
#include "internal/main_window.h"
#include "internal/panel_layout.h"
#include "internal/profiling_panel.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/theme_fonts.h"
#include "internal/world_graph_view.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/profiling/integration.hpp>
#include <ludus/foundation/profiling/perfetto_export.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/profiling/trace_system.hpp>

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QGroupBox>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QPoint>
#include <QProxyStyle>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalSpy>
#include <QSizePolicy>
#include <QStatusBar>
#include <QStringList>
#include <QStyleFactory>
#include <QStyleOptionButton>
#include <QStyleOptionComboBox>
#include <QStyleOptionGroupBox>
#include <QTemporaryDir>
#include <QTest>
#include <QToolBar>
#include <QToolButton>
#include <QtTest/qtestkeyboard.h>

#include <cmath>
#include <cstring>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace profile = ludus::foundation::profiling;
#if LUDUS_PROFILING_ENABLED
namespace
{
bool FinishRecording(ProfilingController& inoutController)
{
    QElapsedTimer timer;
    timer.start();
    while (inoutController.GetState() == ProfilingState::Finalizing && timer.elapsed() < 10000)
    {
        QTest::qWait(1);
    }
    return inoutController.GetState() != ProfilingState::Finalizing;
}
#    if defined(LUDUS_EDITOR_GPU_PREVIEW)
RenderScene MakeProfilingScene()
{
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("profiling-triangle");
    scene.AssetsIdentity = scene.Identity;
    PreviewMesh mesh;
    mesh.Id = QStringLiteral("triangle");
    mesh.Positions = {{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}};
    mesh.Indices = {0, 1, 2};
    // The default graph's forward scene path needs a shading normal per vertex.
    mesh.Normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    scene.Meshes.append(mesh);
    PreviewObject object;
    object.Id = QStringLiteral("object");
    object.Mesh = 0;
    object.Tint = {1, 0, 0, 1};
    scene.Objects.append(object);
    return scene;
}
#    endif
/// A hosted game's recording channel, scripted by the test.
class ScriptedRecordingTarget final : public QObject, public HostedRecordingTarget
{
public:
    static constexpr uint64 PROCESS_ID = 4321;
    QList<ludus::platform::HostedRecordingRequest> Requests;
    bool IsConnected = true;
    uint64 ConsumedFrames = 0;

    [[nodiscard]] bool IsRecordingConnected() const noexcept override
    {
        return IsConnected;
    }
    [[nodiscard]] ludus::platform::HostedEndpointStatus
    SendRecordingRequest(const ludus::platform::HostedRecordingRequest& request) noexcept override
    {
        if (IsConnected == false)
        {
            return ludus::platform::HostedEndpointStatus::NotConnected;
        }
        Requests.append(request);
        return ludus::platform::HostedEndpointStatus::Ok;
    }
    [[nodiscard]] uint64 GetProducerProcessId() const noexcept override
    {
        return PROCESS_ID;
    }
    [[nodiscard]] uint64 GetConsumedFrames() const noexcept override
    {
        return ConsumedFrames;
    }
    [[nodiscard]] uint64 GetDroppedRecordingEvents() const noexcept override
    {
        return 0;
    }
    void SetRecordingSink(HostedRecordingSink* sinkOrNull) noexcept override
    {
        mSinkOrNull = sinkOrNull;
    }
    /// Answer `request`; a successful Start reports per-pass counters unless
    /// `isPassTimingSupported` is false, as from a device without them.
    void Acknowledge(const ludus::platform::HostedRecordingRequest& request,
                     ludus::platform::HostedRecordingResult result,
                     uint64 frame,
                     const ludus::platform::HostedRecordingCoverage& coverage = {},
                     bool isPassTimingSupported = true)
    {
        REQUIRE(mSinkOrNull != nullptr);
        ludus::platform::HostedRecordingEvent event;
        event.Kind = ludus::platform::HostedRecordingEventKind::Acknowledgement;
        event.Acknowledgement.Kind = request.Kind;
        event.Acknowledgement.Result = result;
        event.Acknowledgement.Recording = request.Recording;
        event.Acknowledgement.Request = request.Request;
        event.Acknowledgement.Frame = frame;
        event.Acknowledgement.Ticks = frame * 1000;
        event.Acknowledgement.Coverage = coverage;
        event.Acknowledgement.IsPassTimingSupported =
            isPassTimingSupported == true && request.Kind == ludus::platform::HostedRecordingRequestKind::Start &&
            result == ludus::platform::HostedRecordingResult::Ok;
        std::memcpy(event.Acknowledgement.ProducerName.GetData(), "scripted game", 13);
        mSinkOrNull->AcceptRecordingEvent(event);
    }
    // Recording then frame, as in HostedRecordingSample.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    void SendSample(uint64 recording, uint64 frame)
    {
        REQUIRE(mSinkOrNull != nullptr);
        ludus::platform::HostedRecordingEvent event;
        event.Kind = ludus::platform::HostedRecordingEventKind::Sample;
        ludus::platform::HostedRecordingSample& sample = event.Sample;
        sample.Recording = recording;
        sample.Frame = frame;
        sample.SubmissionTicks = frame * 1000;
        sample.CollectionTicks = frame * 1000 + 10;
        sample.DurationNanoseconds = 500;
        sample.ScopeIdentity = 9;
        sample.LogicalPassCount = 1;
        sample.Statistics = { .FragmentInvocations = 99, .HasFragmentInvocations = true, .HasPassingSamples = true };
        std::memcpy(sample.Name.GetData(), "Game/Surface", 12);
        mSinkOrNull->AcceptRecordingEvent(event);
    }
    /// Send one whole-frame sample, as a device without per-pass counters does.
    // Recording then frame, as in HostedRecordingSample.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    void SendFrameSample(uint64 recording, uint64 frame)
    {
        REQUIRE(mSinkOrNull != nullptr);
        ludus::platform::HostedRecordingEvent event;
        event.Kind = ludus::platform::HostedRecordingEventKind::Sample;
        ludus::platform::HostedRecordingSample& sample = event.Sample;
        sample.Recording = recording;
        sample.Frame = frame;
        sample.SubmissionTicks = frame * 1000;
        sample.CollectionTicks = frame * 1000 + 10;
        sample.DurationNanoseconds = 700;
        sample.IsFrame = true;
        mSinkOrNull->AcceptRecordingEvent(event);
    }
    void Disconnect()
    {
        IsConnected = false;
        HostedRecordingSink* sinkOrNull = mSinkOrNull;
        mSinkOrNull = nullptr;
        if (sinkOrNull != nullptr)
        {
            sinkOrNull->EndRecordingChannel();
        }
    }

private:
    HostedRecordingSink* mSinkOrNull = nullptr;
};

bool AwaitState(ProfilingController& inoutController, ProfilingState state)
{
    QElapsedTimer timer;
    timer.start();
    while (inoutController.GetState() != state && timer.elapsed() < 10000)
    {
        QTest::qWait(1);
    }
    return inoutController.GetState() == state;
}

QJsonObject ReadTrace(const QString& path)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return {};
    }
    return QJsonDocument::fromJson(file.readAll()).object();
}
} // namespace

TEST_CASE("GPU-only Perfetto export preserves CPU data and attributes zero duration to submission",
          "[profiling][editor]")
{
    REQUIRE(profile::BeginCapture(1) == true);
    {
        LUDUS_PROFILE_SCOPE(CpuMustRemain);
    }
    profile::EndCapture();
    const profile::GpuTraceSample sample
    {
        .SubmissionTicks = 1000,
        .CollectionTicks = 9000,
        .DurationNanoseconds = 0,
        .FrameId = 7,
        .DeviceSession = 3,
        .PassName = {},
    };
    Array<uint8> bytes;
    REQUIRE(profile::SerializePerfettoTrace(bytes, {&sample, 1}, { .EligibleFrames = 4 }, false) == true);
    const QByteArray json(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize()));
    const QJsonObject trace = QJsonDocument::fromJson(json).object();
    REQUIRE(trace.isEmpty() == false);
    CHECK(json.contains("CpuMustRemain") == false);
    CHECK(trace.value(QStringLiteral("ludusGpuTiming")).toObject().value(QStringLiteral("sampleCount")).toInt() == 1);
    bool hasCounter = false;
    for (const QJsonValue& value : trace.value(QStringLiteral("traceEvents")).toArray())
    {
        const QJsonObject event = value.toObject();
        if (event.value(QStringLiteral("ph")).toString() == QStringLiteral("C"))
        {
            hasCounter = true;
            CHECK(event.value(QStringLiteral("ts")).toDouble() == 1);
            CHECK(event.value(QStringLiteral("args")).toObject().value(QStringLiteral("value")).toDouble() == 0);
        }
        CHECK(event.value(QStringLiteral("ph")).toString() != QStringLiteral("X"));
    }
    CHECK(hasCounter == true);
    REQUIRE(profile::SerializePerfettoTrace(bytes) == true);
    CHECK(QByteArray(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize()))
              .contains("CpuMustRemain") == true);
}

TEST_CASE("recorded groups resolve Perfetto counters across repeated names and raster statistics",
          "[profiling][editor]")
{
    constexpr char PASS[] = "Main/West/draw";
    const profile::GpuTraceSample sample
    {
        .SubmissionTicks = 1000,
        .CollectionTicks = 9000,
        .DurationNanoseconds = 7300,
        .FrameId = 7,
        .DeviceSession = 3,
        .PassName = {PASS, sizeof(PASS) - 1},
        .ScopeIdentity = 1,
        .LogicalPassCount = 2,
        .Statistics = { .PassingSamples = 987, .HasPassingSamples = true },
    };
    Array<uint8> bytes;
    const profile::GpuTraceCoverage coverage
    {
        .IsGpuRequested = true,
        .IsPassTimingSupported = true,
        .EligibleFrames = 1,
    };
    REQUIRE(profile::SerializePerfettoTrace(bytes, {&sample, 1}, coverage, false) == true);
    const QByteArray json(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize()));
    QJsonObject trace = QJsonDocument::fromJson(json).object();
    const QString runtime = QString::fromLatin1(QCryptographicHash::hash(json, QCryptographicHash::Sha256).toHex());
    const QString west = QString::fromLatin1(PASS);
    const QString east = QStringLiteral("Main/East/draw");
    const QJsonArray scopes{
        QJsonObject{{QStringLiteral("scope_identity"), 1}, {QStringLiteral("operations"), QJsonArray{west}}},
        QJsonObject{{QStringLiteral("scope_identity"), 2}, {QStringLiteral("operations"), QJsonArray{east}}}};
    const QJsonObject plan{{QStringLiteral("runtime_sha256"), runtime}, {QStringLiteral("gpu_scopes"), scopes}};
    // MSVC copies an array that is the only element of another. QJsonValue keeps the nesting.
    const QJsonObject frame{{QStringLiteral("deviceSession"), 3},
                            {QStringLiteral("frameId"), 7},
                            {QStringLiteral("runtime_sha256"), runtime},
                            {QStringLiteral("mergedScopes"), QJsonArray{QJsonValue(QJsonArray{1, 2})}}};
    trace.insert(QStringLiteral("ludusGpuGraphFrames"), QJsonArray{frame});
    trace.insert(QStringLiteral("ludusGpuGraphPlans"), QJsonObject{{runtime, plan}});
    const QList<RecordedFrame> frames = ReadRecordedFrames(trace);
    REQUIRE(frames.size() == 1);
    REQUIRE(frames.first().Scopes.size() == 1);
    CHECK(frames.first().Scopes.first().Members == QStringList{west, east});
    CHECK(frames.first().Scopes.first().Nanoseconds == 7300);
}

TEST_CASE("editor CPU recording retains a failed save for retry and refuses replacement", "[profiling][editor]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    QFile blocker(directory.filePath(QStringLiteral("blocker")));
    REQUIRE(blocker.open(QIODevice::WriteOnly) == true);
    blocker.close();
    RenderPreview preview;
    ProfilingController controller(&preview);
    REQUIRE(controller.Start(ProfilingMode::Cpu, blocker.fileName() + QStringLiteral("/trace.json")) == true);
    {
        LUDUS_PROFILE_SCOPE(EditorRetryEvidence);
        const ViewportTraceToken token =
            BeginViewportTrace("Retained viewport span", ViewportTraceLane::Stage, {1, 1, 1});
        EndViewportTrace(token);
    }
    CHECK(preview.HasGpuProfilingPending() == false);
    CHECK(controller.Start(ProfilingMode::Cpu, directory.filePath(QStringLiteral("other.json"))) == false);
    controller.Stop();
    REQUIRE(FinishRecording(controller) == true);
    REQUIRE(controller.GetState() == ProfilingState::Failed);
    REQUIRE(controller.HasUnsavedSnapshot() == true);
    CHECK(controller.Start(ProfilingMode::Cpu, directory.filePath(QStringLiteral("other.json"))) == false);
    const QString path = directory.filePath(QStringLiteral("saved.json"));
    REQUIRE(controller.RetrySave(path) == true);
    REQUIRE(FinishRecording(controller) == true);
    REQUIRE(controller.GetState() == ProfilingState::Complete);
    CHECK(controller.HasUnsavedSnapshot() == false);
    const QJsonObject trace = ReadTrace(path);
    REQUIRE(trace.isEmpty() == false);
    CHECK(trace.value(QStringLiteral("ludusGpuTiming")).toObject().value(QStringLiteral("sampleCount")).toInt() == 0);
    CHECK(QJsonDocument(trace).toJson().contains("EditorRetryEvidence") == true);
    CHECK(QJsonDocument(trace).toJson().contains("Retained viewport span") == true);
    CHECK(controller.Start(ProfilingMode::Cpu, path) == false);
    CHECK(ReadTrace(path) == trace);
}

TEST_CASE("profiling controls share F9 action and refuse GPU mode without a device", "[profiling][editor]")
{
    QTemporaryDir directory;
    RenderPreview preview;
    QAction* action = CreateEditorCommand(PROFILING_RECORD_COMMAND, &preview);
    ProfilingPanel panel(&preview, action);
    panel.SetProjectRoot(directory.path());
    panel.addAction(action);
    QComboBox* modes = panel.findChild<QComboBox*>(QStringLiteral("profilingMode"));
    REQUIRE(modes != nullptr);
    // Record Profiling moved from F9 to Ctrl+Alt+F9 so F9 can toggle a breakpoint
    // in a code editor (shortcut resolution decided 2026-11-03).
    CHECK(action->shortcut() == QKeySequence(QStringLiteral("Ctrl+Alt+F9")));
    CHECK(modes->count() == 3);
    modes->setCurrentIndex(1);
    action->trigger();
    CHECK(panel.GetController().GetState() != ProfilingState::Recording);
    modes->setCurrentIndex(0);
    action->trigger();
    REQUIRE(panel.GetController().GetState() == ProfilingState::Recording);
    CHECK(action->isChecked() == true);
    CHECK(modes->isEnabled() == false);
    {
        LUDUS_PROFILE_SCOPE(PanelRecording);
    }
    action->trigger();
    REQUIRE(FinishRecording(panel.GetController()) == true);
    CHECK(panel.GetController().GetState() == ProfilingState::Complete);
    CHECK(action->isChecked() == false);
    CHECK(modes->isEnabled() == true);
}

TEST_CASE("recorded GPU navigation hands off to live capture controls without arming", "[profiling][editor]")
{
    RenderPreview preview;
    QAction* action = CreateEditorCommand(PROFILING_RECORD_COMMAND, &preview);
    ProfilingPanel panel(&preview, action);
    panel.show();
    QPushButton* inspect = panel.findChild<QPushButton*>(QStringLiteral("inspectGpuCosts"));
    REQUIRE(inspect != nullptr);
    QTest::keyClick(inspect, Qt::Key_Space);
    QDialog* viewer = panel.findChild<QDialog*>(QStringLiteral("gpuRecording"));
    REQUIRE(viewer != nullptr);
    REQUIRE(viewer->isVisible() == true);
    QPushButton* capture = viewer->findChild<QPushButton*>(QStringLiteral("recordedCaptureControls"));
    REQUIRE(capture != nullptr);
    QTest::keyClick(capture, Qt::Key_Space);
    CHECK(viewer->isMinimized() == true);
    CHECK(panel.GetCapturePanel().GetController().IsBusy() == false);
    CHECK(panel.GetController().GetState() != ProfilingState::Recording);
}

TEST_CASE("profiling reports the failed prerequisite without starting a recording", "[profiling][editor]")
{
    QTemporaryDir directory;
    RenderPreview preview;
    ProfilingController controller(&preview);
    CHECK(controller.Start(ProfilingMode::Cpu, {}) == false);
    CHECK(controller.GetStatus().contains(QStringLiteral("output path")) == true);
    const QString existingPath = directory.filePath(QStringLiteral("existing.json"));
    QFile existing(existingPath);
    REQUIRE(existing.open(QIODevice::WriteOnly) == true);
    existing.close();
    CHECK(controller.Start(ProfilingMode::Cpu, existingPath) == false);
    CHECK(controller.GetStatus().contains(QStringLiteral("already exists")) == true);
    CHECK(controller.Start(ProfilingMode::Both, directory.filePath(QStringLiteral("both.json"))) == false);
    CHECK(controller.GetStatus().contains(QStringLiteral("GPU timing")) == true);
    CHECK(controller.GetStatus().contains(QStringLiteral("CPU")) == true);
    CHECK(profile::IsCaptureActive() == false);
}

TEST_CASE("profiling disconnects a previous viewport and preserves the source of an active capture",
          "[profiling][editor]")
{
    QTemporaryDir directory;
    RenderPreview selectedPreview;
    ProfilingController controller(&selectedPreview);
    {
        RenderPreview previousPreview;
        REQUIRE(controller.SetPreviewSource(&previousPreview) == true);
        REQUIRE(controller.SetPreviewSource(&selectedPreview) == true);
        REQUIRE(controller.Start(ProfilingMode::Cpu, directory.filePath(QStringLiteral("selected.json"))) == true);
        CHECK(controller.SetPreviewSource(&previousPreview) == false);
    }
    CHECK(controller.GetState() == ProfilingState::Recording);
    controller.Stop();
    REQUIRE(FinishRecording(controller) == true);
    CHECK(controller.GetState() == ProfilingState::Complete);
    CHECK(ReadTrace(controller.GetLastPath()).isEmpty() == false);
}

TEST_CASE("repeated profiling toggles save distinct traces and enable revealing the last capture",
          "[profiling][editor]")
{
    QTemporaryDir directory;
    RenderPreview preview;
    QAction* action = CreateEditorCommand(PROFILING_RECORD_COMMAND, &preview);
    ProfilingPanel panel(&preview, action);
    panel.SetProjectRoot(directory.path());
    QLabel* status = panel.findChild<QLabel*>(QStringLiteral("profilingStatus"));
    QPushButton* reveal = panel.findChild<QPushButton*>(QStringLiteral("profilingReveal"));
    REQUIRE(status != nullptr);
    REQUIRE(reveal != nullptr);
    CHECK(reveal->isEnabled() == false);
    QString previousPath;
    constexpr usize CAPTURE_COUNT = 8;
    for (usize index = 0; index < CAPTURE_COUNT; ++index)
    {
        action->trigger();
        REQUIRE(panel.GetController().GetState() == ProfilingState::Recording);
        CHECK(action->text() == QStringLiteral("Stop Profiling"));
        CHECK(status->text().contains(QStringLiteral("Recording")) == true);
        action->trigger();
        CHECK(panel.GetController().GetState() == ProfilingState::Finalizing);
        CHECK(action->isEnabled() == false);
        action->trigger();
        REQUIRE(FinishRecording(panel.GetController()) == true);
        INFO(panel.GetController().GetStatus().toStdString());
        REQUIRE(panel.GetController().GetState() == ProfilingState::Complete);
        const QString path = panel.GetController().GetLastPath();
        CHECK(path != previousPath);
        const QByteArray trace = QJsonDocument(ReadTrace(path)).toJson();
        CHECK(trace.contains("EditorRecordingStarted") == true);
        CHECK(trace.contains("EditorRecordingStopped") == true);
        CHECK(reveal->isEnabled() == true);
        CHECK(status->text().contains(path) == true);
        previousPath = path;
    }
}

namespace
{
/// The widgets of a panel that draw text or take input; the containers around them are left out.
[[nodiscard]] QList<QWidget*> CollectControls(const QWidget& root)
{
    QList<QWidget*> controls;
    for (QWidget* child : root.findChildren<QWidget*>())
    {
        const bool isControl =
            qobject_cast<QLabel*>(child) != nullptr || qobject_cast<QPushButton*>(child) != nullptr ||
            qobject_cast<QComboBox*>(child) != nullptr || qobject_cast<QLineEdit*>(child) != nullptr ||
            qobject_cast<QCheckBox*>(child) != nullptr || qobject_cast<QToolButton*>(child) != nullptr;
        if (isControl == true && child->isVisibleTo(&root) == true)
        {
            controls.append(child);
        }
    }
    return controls;
}

[[nodiscard]] QRect RectIn(const QWidget& widget, const QWidget& root)
{
    return QRect(widget.mapTo(&root, QPoint(0, 0)), widget.size());
}

/// The longest texts the panel shows, as a Mac with Metal capture switched off shows them.
void ShowLongestTexts(ProfilingPanel& inoutPanel)
{
    const QString relaunch = QStringLiteral(
        "Metal capture is not enabled in this process. Quit the editor and relaunch it with MTL_CAPTURE_ENABLED=1 in "
        "its environment.");
    inoutPanel.findChild<QLabel*>(QStringLiteral("profilingStatus"))->setText(relaunch);
    inoutPanel.findChild<QLabel*>(QStringLiteral("profilingTarget"))
        ->setText(QStringLiteral("GPU: the game playing in the World viewport (process 4294967295). CPU: editor "
                                 "process."));
    inoutPanel.findChild<QLabel*>(QStringLiteral("graphicsCaptureCapability"))
        ->setText(QStringLiteral("Metal - Metal capture (Xcode) - unavailable"));
    inoutPanel.findChild<QLabel*>(QStringLiteral("graphicsCaptureStatus"))->setText(relaunch);
}

/// A platform style that opens combo boxes as menus laid over the field, as the macOS style does.
class MenuPopupStyle final : public QProxyStyle
{
public:
    explicit MenuPopupStyle(QStyle* baseStyle) : QProxyStyle(baseStyle) {}

    [[nodiscard]] int styleHint(StyleHint hint,
                                const QStyleOption* optionOrNull,
                                const QWidget* widgetOrNull,
                                QStyleHintReturn* outReturnDataOrNull) const override
    {
        if (hint == SH_ComboBox_Popup)
        {
            return 1;
        }
        return QProxyStyle::styleHint(hint, optionOrNull, widgetOrNull, outReturnDataOrNull);
    }
};
} // namespace

TEST_CASE("profiling panel lays no text over other text at dock widths from narrow to wide",
          "[profiling][layout][editor]")
{
    RenderPreview preview;
    QAction* record = CreateEditorCommand(PROFILING_RECORD_COMMAND, &preview);
    ProfilingPanel panel(&preview, record);
    ShowLongestTexts(panel);
    QScrollArea* scroll = panel.findChild<QScrollArea*>(QStringLiteral("profilingScroll"));
    QWidget* content = panel.findChild<QWidget*>(QStringLiteral("profilingContent"));
    REQUIRE(scroll != nullptr);
    REQUIRE(content != nullptr);
    constexpr int NARROW_DOCK_WIDTH = 360;
    constexpr int MEDIUM_DOCK_WIDTH = 560;
    constexpr int WIDE_DOCK_WIDTH = 1000;
    // A short dock holds a few rows, a tall one all of them.
    constexpr int SHORT_DOCK_HEIGHT = 160;
    constexpr int TALL_DOCK_HEIGHT = 1400;
    panel.show();
    for (const int width : {NARROW_DOCK_WIDTH, MEDIUM_DOCK_WIDTH, WIDE_DOCK_WIDTH})
    {
        for (const int height : {SHORT_DOCK_HEIGHT, TALL_DOCK_HEIGHT})
        {
            INFO("dock " << width << " x " << height);
            panel.resize(width, height);
            QTest::qWait(0);
            QApplication::processEvents();
            const QList<QWidget*> controls = CollectControls(*content);
            REQUIRE(controls.size() > 10);
            for (const QWidget* control : controls)
            {
                INFO(control->metaObject()->className()
                     << " " << control->objectName().toStdString() << " " << control->geometry().x() << ","
                     << control->geometry().y() << " " << control->width() << "x" << control->height());
                const QRect rectangle = RectIn(*control, *content);
                // Inside the panel's width, with nothing to scroll sideways.
                CHECK(rectangle.left() >= 0);
                CHECK(rectangle.right() < content->width());
                // Never squeezed below the height its own text needs at its own width.
                CHECK(control->height() >= control->minimumSizeHint().height());
                if (const QLabel* label = qobject_cast<const QLabel*>(control); label != nullptr)
                {
                    if (label->wordWrap() == true)
                    {
                        CHECK(label->height() >= label->heightForWidth(label->width()));
                    }
                }
            }
            for (qsizetype first = 0; first < controls.size(); ++first)
            {
                for (qsizetype second = first + 1; second < controls.size(); ++second)
                {
                    INFO(controls[first]->objectName().toStdString()
                         << " " << controls[first]->metaObject()->className() << " overlaps "
                         << controls[second]->objectName().toStdString() << " "
                         << controls[second]->metaObject()->className());
                    CHECK(RectIn(*controls[first], *content).intersects(RectIn(*controls[second], *content)) == false);
                }
            }
            CHECK(content->height() >= content->layout()->heightForWidth(content->width()));
            CHECK(scroll->horizontalScrollBar()->isVisible() == false);
            // A dock shorter than its text scrolls; the rows are never pressed into one another.
            if (height == SHORT_DOCK_HEIGHT)
            {
                CHECK(scroll->verticalScrollBar()->isVisible() == true);
            }
        }
    }
}

TEST_CASE("profiling panel puts its two sections side by side when wide and stacks them when narrow",
          "[profiling][layout][editor]")
{
    RenderPreview preview;
    QAction* record = CreateEditorCommand(PROFILING_RECORD_COMMAND, &preview);
    ProfilingPanel panel(&preview, record);
    panel.show();
    const QWidget* recording = panel.findChild<QWidget*>(QStringLiteral("profilingRecordGroup"));
    const QWidget* capture = panel.findChild<QWidget*>(QStringLiteral("graphicsCaptureGroup"));
    REQUIRE(recording != nullptr);
    REQUIRE(capture != nullptr);
    constexpr int NARROW_DOCK_WIDTH = 360;
    constexpr int WIDE_DOCK_WIDTH = 1000;
    constexpr int DOCK_HEIGHT = 700;
    panel.resize(NARROW_DOCK_WIDTH, DOCK_HEIGHT);
    QApplication::processEvents();
    CHECK(capture->geometry().top() >= recording->geometry().bottom());
    CHECK(recording->width() == capture->width());
    panel.resize(WIDE_DOCK_WIDTH, DOCK_HEIGHT);
    QApplication::processEvents();
    CHECK(capture->geometry().left() >= recording->geometry().right());
    CHECK(capture->geometry().top() == recording->geometry().top());
    // Beside one another the panel is about as tall as its taller section, not as tall as both.
    const int stackedHeight = recording->height() + capture->height();
    CHECK(recording->height() < stackedHeight * 3 / 4);
    CHECK(panel.sizeHint().height() < stackedHeight);
}

TEST_CASE("profiling panel asks a dock for little height so the viewport above it keeps its room",
          "[profiling][layout][editor]")
{
    RenderPreview preview;
    QAction* record = CreateEditorCommand(PROFILING_RECORD_COMMAND, &preview);
    ProfilingPanel panel(&preview, record);
    ShowLongestTexts(panel);
    // The panel scrolls, so the least height it needs is a few rows, never its whole wrapped text.
    CHECK(panel.minimumSizeHint().height() <= panel.sizeHint().height() / 2);
    CHECK(panel.minimumSizeHint().width() <= panel.sizeHint().width() / 2);
}

TEST_CASE("profiling choices open as a list under their field instead of a menu over the rows below",
          "[profiling][layout][editor]")
{
    RenderPreview preview;
    QAction* record = CreateEditorCommand(PROFILING_RECORD_COMMAND, &preview);
    ProfilingPanel panel(&preview, record);
    QComboBox* mode = panel.findChild<QComboBox*>(QStringLiteral("profilingMode"));
    QComboBox* target = panel.findChild<QComboBox*>(QStringLiteral("graphicsCaptureTarget"));
    REQUIRE(mode != nullptr);
    REQUIRE(target != nullptr);
    CHECK(mode->property(LIST_POPUP_PROPERTY).toBool() == true);
    CHECK(target->property(LIST_POPUP_PROPERTY).toBool() == true);
    // Over a style that would open a menu over the field, the editor style opens these as lists and leaves every
    // other combo box as the platform style has it.
    EditorStyle style(new MenuPopupStyle(QStyleFactory::create(QStringLiteral("Fusion"))));
    QComboBox other;
    other.setStyle(&style);
    mode->setStyle(&style);
    QStyleOptionComboBox option;
    CHECK(style.styleHint(QStyle::SH_ComboBox_Popup, &option, &other, nullptr) != 0);
    CHECK(style.styleHint(QStyle::SH_ComboBox_Popup, &option, mode, nullptr) == 0);
    // The list shows all three choices at once, opaque, under the field.
    panel.resize(560, 700);
    panel.show();
    QApplication::processEvents();
    mode->showPopup();
    QApplication::processEvents();
    const QWidget* popup = mode->view()->window();
    REQUIRE(popup->isVisible() == true);
    CHECK(popup->testAttribute(Qt::WA_TranslucentBackground) == false);
    CHECK(mode->view()->viewport()->height() >= mode->count() * mode->view()->sizeHintForRow(0));
    CHECK(popup->mapToGlobal(QPoint(0, 0)).y() >= mode->mapToGlobal(QPoint(0, mode->height())).y() - 1);
    mode->hidePopup();
    mode->setStyle(nullptr);
}

TEST_CASE("a group title is never cut into an ellipsis by the editor style", "[profiling][layout][editor]")
{
    EditorStyle style(QStyleFactory::create(QStringLiteral("Fusion")));
    for (const QString& title : {QStringLiteral("Recording"),
                                 QStringLiteral("Frame capture"),
                                 QStringLiteral("Profiling"),
                                 QStringLiteral("Capture target"),
                                 QStringLiteral("Output file")})
    {
        INFO(title.toStdString());
        QGroupBox group(title);
        group.setStyle(&style);
        QStyleOptionGroupBox option;
        option.initFrom(&group);
        option.text = title;
        option.subControls = QStyle::SC_GroupBoxFrame | QStyle::SC_GroupBoxLabel;
        const QRect label = style.subControlRect(QStyle::CC_GroupBox, &option, QStyle::SC_GroupBoxLabel, &group);
        const QFont titleFont = MakeTypeFont(group.font(), TypeRole::Title);
        // The title is drawn elided to the label's width, so the label must hold its whole width, fractions included.
        CHECK(QFontMetrics(titleFont).elidedText(title, Qt::ElideRight, label.width()) == title);
    }
}

TEST_CASE("profiling panel buttons are never narrower than their text and padding in either theme",
          "[profiling][layout][editor]")
{
    constexpr int NARROW_DOCK_WIDTH = 360;
    constexpr int MEDIUM_DOCK_WIDTH = 560;
    constexpr int WIDE_DOCK_WIDTH = 1000;
    constexpr int DOCK_HEIGHT = 1400;
    InstallEditorStyle();
    const QPalette original = QApplication::palette();
    for (const bool isDark : {true, false})
    {
        QApplication::setPalette(MakeEditorPalette(original, isDark, false));
        GetEditorStyleOrNull()->Refresh();
        RenderPreview preview;
        QAction* record = CreateEditorCommand(PROFILING_RECORD_COMMAND, &preview);
        ProfilingPanel panel(&preview, record);
        panel.show();
        for (const int width : {NARROW_DOCK_WIDTH, MEDIUM_DOCK_WIDTH, WIDE_DOCK_WIDTH})
        {
            INFO((isDark == true ? "dark" : "light") << " dock " << width);
            panel.resize(width, DOCK_HEIGHT);
            QApplication::processEvents();
            const QList<QPushButton*> buttons = panel.findChildren<QPushButton*>();
            qsizetype shown = 0;
            for (const QPushButton* button : buttons)
            {
                if (button->isVisibleTo(&panel) == false)
                {
                    continue;
                }
                ++shown;
                INFO(button->text().toStdString() << " " << button->width() << "x" << button->height());
                // The style's own size for the text plus its padding is the least a button may be given.
                CHECK(button->width() >= button->sizeHint().width());
                CHECK(button->width() >= button->minimumSizeHint().width());
                CHECK(button->height() >= button->sizeHint().height());
                QStyleOptionButton option;
                option.initFrom(button);
                option.text = button->text();
                const QRect contents = button->style()->subElementRect(QStyle::SE_PushButtonContents, &option, button);
                // The label is drawn elided to the contents, so its whole width, fractions included, must fit.
                const int textWidth =
                    static_cast<int>(std::ceil(QFontMetricsF(button->font()).horizontalAdvance(button->text())));
                CHECK(textWidth <= contents.width());
                CHECK(QFontMetrics(button->font()).elidedText(button->text(), Qt::ElideRight, contents.width()) ==
                      button->text());
            }
            // Retry Save, Discard, Reveal Last Trace, Open Perfetto, Capture Frame, Cancel, Reveal Capture, Open in
            // Viewer.
            CHECK(shown >= 8);
        }
    }
    QApplication::setPalette(original);
    GetEditorStyleOrNull()->Refresh();
}

TEST_CASE("a flow layout that keeps natural widths wraps its buttons like words", "[profiling][layout][editor]")
{
    constexpr int BUTTON_WIDTH = 100;
    constexpr int BUTTON_HEIGHT = 30;
    constexpr int SPACING = 8;
    constexpr int ROW_FITS_TWO_WIDTH = BUTTON_WIDTH * 2 + SPACING + 20;
    QWidget host;
    FlowLayout* flow = new FlowLayout(&host, SPACING);
    flow->SetKeepsNaturalWidths(true);
    QList<QPushButton*> buttons;
    for (const QString& text : {QStringLiteral("One"), QStringLiteral("Two"), QStringLiteral("Three")})
    {
        QPushButton* button = new QPushButton(text, &host);
        button->setFixedSize(BUTTON_WIDTH, BUTTON_HEIGHT);
        flow->addWidget(button);
        buttons.append(button);
    }
    host.resize(ROW_FITS_TWO_WIDTH, flow->heightForWidth(ROW_FITS_TWO_WIDTH));
    host.show();
    QApplication::processEvents();
    // Two buttons on the first row and one on the second, none stretched.
    CHECK(flow->heightForWidth(ROW_FITS_TWO_WIDTH) == BUTTON_HEIGHT * 2 + SPACING);
    CHECK(buttons[0]->geometry() == QRect(0, 0, BUTTON_WIDTH, BUTTON_HEIGHT));
    CHECK(buttons[1]->geometry() == QRect(BUTTON_WIDTH + SPACING, 0, BUTTON_WIDTH, BUTTON_HEIGHT));
    CHECK(buttons[2]->geometry() == QRect(0, BUTTON_HEIGHT + SPACING, BUTTON_WIDTH, BUTTON_HEIGHT));
    // Wide enough for all three, they share one row.
    CHECK(flow->heightForWidth(BUTTON_WIDTH * 3 + SPACING * 2) == BUTTON_HEIGHT);
}

TEST_CASE("a flow layout gives its flexible widget the spare room and keeps the others whole",
          "[profiling][layout][editor]")
{
    constexpr int BUTTON_WIDTH = 100;
    constexpr int BUTTON_HEIGHT = 30;
    constexpr int TALL_HEIGHT = 40;
    constexpr int LABEL_MINIMUM = 50;
    constexpr int SPACING = 8;
    constexpr int WIDE_WIDTH = 500;
    constexpr int ROW_FITS_ONE_BUTTON_WIDTH = LABEL_MINIMUM + SPACING + BUTTON_WIDTH + 20;
    QWidget host;
    FlowLayout* flow = new FlowLayout(&host, SPACING);
    flow->SetKeepsNaturalWidths(true);
    flow->SetCentresItemsVertically(true);
    QLabel* label = new QLabel(QStringLiteral("breadcrumb"), &host);
    label->setMinimumWidth(LABEL_MINIMUM);
    label->setFixedHeight(BUTTON_HEIGHT);
    flow->addWidget(label);
    flow->SetFlexibleWidget(label);
    QPushButton* first = new QPushButton(QStringLiteral("One"), &host);
    first->setFixedSize(BUTTON_WIDTH, BUTTON_HEIGHT);
    flow->addWidget(first);
    QPushButton* tall = new QPushButton(QStringLiteral("Two"), &host);
    tall->setFixedSize(BUTTON_WIDTH, TALL_HEIGHT);
    QPushButton* inserted = new QPushButton(QStringLiteral("Inserted"), &host);
    inserted->setFixedSize(BUTTON_WIDTH, BUTTON_HEIGHT);
    flow->InsertWidget(1, inserted);
    flow->addWidget(tall);
    CHECK(flow->IndexOfWidget(inserted) == 1);
    CHECK(flow->IndexOfWidget(tall) == 3);
    CHECK(flow->IndexOfWidget(&host) == -1);
    // Everything fits: the label takes the room left, the buttons keep their widths at the far end, and the shorter
    // items sit in the middle of the taller row.
    host.resize(WIDE_WIDTH, flow->heightForWidth(WIDE_WIDTH));
    host.show();
    QApplication::processEvents();
    CHECK(flow->heightForWidth(WIDE_WIDTH) == TALL_HEIGHT);
    CHECK(label->width() == WIDE_WIDTH - 3 * (BUTTON_WIDTH + SPACING));
    CHECK(tall->geometry().right() + 1 == WIDE_WIDTH);
    CHECK(first->width() == BUTTON_WIDTH);
    CHECK(tall->y() == 0);
    CHECK(first->y() == (TALL_HEIGHT - BUTTON_HEIGHT) / 2);
    // Narrow: the label keeps its minimum on the first row beside one button, the other buttons wrap whole.
    host.resize(ROW_FITS_ONE_BUTTON_WIDTH, flow->heightForWidth(ROW_FITS_ONE_BUTTON_WIDTH));
    QApplication::processEvents();
    CHECK(label->width() == ROW_FITS_ONE_BUTTON_WIDTH - SPACING - BUTTON_WIDTH);
    CHECK(label->width() >= LABEL_MINIMUM);
    CHECK(inserted->geometry().right() + 1 == ROW_FITS_ONE_BUTTON_WIDTH);
    CHECK(first->width() == BUTTON_WIDTH);
    CHECK(tall->width() == BUTTON_WIDTH);
    CHECK(first->y() > inserted->y());
    CHECK(tall->y() > first->y());
    CHECK(flow->heightForWidth(ROW_FITS_ONE_BUTTON_WIDTH) == BUTTON_HEIGHT + 2 * SPACING + BUTTON_HEIGHT + TALL_HEIGHT);
}

TEST_CASE("a flow layout keeps the height of a hidden widget that retains its size and closes up around it",
          "[profiling][layout][editor]")
{
    constexpr int BUTTON_WIDTH = 100;
    constexpr int BUTTON_HEIGHT = 30;
    constexpr int SPACING = 8;
    // Room for two buttons on a row: three wrap onto a second row.
    constexpr int ROW_FITS_TWO_WIDTH = BUTTON_WIDTH * 2 + SPACING + 20;
    QWidget host;
    FlowLayout* flow = new FlowLayout(&host, SPACING);
    flow->SetKeepsNaturalWidths(true);
    QPushButton* first = new QPushButton(QStringLiteral("One"), &host);
    first->setFixedSize(BUTTON_WIDTH, BUTTON_HEIGHT);
    QPushButton* transient = new QPushButton(QStringLiteral("Cancel"), &host);
    transient->setFixedSize(BUTTON_WIDTH, BUTTON_HEIGHT);
    QSizePolicy policy = transient->sizePolicy();
    policy.setRetainSizeWhenHidden(true);
    transient->setSizePolicy(policy);
    QPushButton* last = new QPushButton(QStringLiteral("Two"), &host);
    last->setFixedSize(BUTTON_WIDTH, BUTTON_HEIGHT);
    flow->addWidget(first);
    flow->addWidget(transient);
    flow->addWidget(last);
    transient->hide();
    constexpr int TWO_ROWS = BUTTON_HEIGHT * 2 + SPACING;
    host.resize(ROW_FITS_TWO_WIDTH, flow->heightForWidth(ROW_FITS_TWO_WIDTH));
    host.show();
    QApplication::processEvents();
    // Hidden, it leaves no gap: the button after it takes its place on the first row. The layout keeps the height
    // the row needs with it shown.
    CHECK(flow->heightForWidth(ROW_FITS_TWO_WIDTH) == TWO_ROWS);
    CHECK(first->geometry() == QRect(0, 0, BUTTON_WIDTH, BUTTON_HEIGHT));
    CHECK(last->geometry() == QRect(BUTTON_WIDTH + SPACING, 0, BUTTON_WIDTH, BUTTON_HEIGHT));
    // Shown, it takes its place and pushes the next button onto the second row, and the height does not change.
    transient->show();
    QApplication::processEvents();
    CHECK(flow->heightForWidth(ROW_FITS_TWO_WIDTH) == TWO_ROWS);
    CHECK(transient->geometry() == QRect(BUTTON_WIDTH + SPACING, 0, BUTTON_WIDTH, BUTTON_HEIGHT));
    CHECK(last->geometry() == QRect(0, BUTTON_HEIGHT + SPACING, BUTTON_WIDTH, BUTTON_HEIGHT));
    // Hidden again, the others close up once more.
    transient->hide();
    QApplication::processEvents();
    CHECK(last->geometry() == QRect(BUTTON_WIDTH + SPACING, 0, BUTTON_WIDTH, BUTTON_HEIGHT));
    // A hidden widget that does not retain its size still takes no room at all.
    policy.setRetainSizeWhenHidden(false);
    transient->setSizePolicy(policy);
    CHECK(flow->heightForWidth(ROW_FITS_TWO_WIDTH) == BUTTON_HEIGHT);
}

TEST_CASE("editor shell records through the shortcut and menu without changing the viewport layout",
          "[profiling][editor]")
{
    QTemporaryDir directory;
    EditorController controller({}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
    REQUIRE(descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json")) > 0);
    descriptor.close();
    controller.OpenProject(descriptor.fileName());
    REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
    QAction* action = window.findChild<QAction*>(QStringLiteral("profiling.record"));
    ProfilingPanel* panel = window.findChild<ProfilingPanel*>(QStringLiteral("profilingPanel"));
    REQUIRE(action != nullptr);
    REQUIRE(panel != nullptr);
    QToolBar* toolbar = panel->findChild<QToolBar*>();
    QMenu* tools = window.findChild<QMenu*>(QStringLiteral("toolsMenu"));
    REQUIRE(toolbar != nullptr);
    REQUIRE(tools != nullptr);
    CHECK(toolbar->actions().contains(action) == true);
    CHECK(tools->actions().contains(action) == true);
    QLineEdit* destination = panel->findChild<QLineEdit*>(QStringLiteral("profilingDestination"));
    REQUIRE(destination != nullptr);
    destination->setText(directory.filePath(QStringLiteral("shell.json")));
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(world != nullptr);
    REQUIRE(world->Create(QFileInfo(directory.path()).canonicalFilePath() + QStringLiteral("/profiling.world.json")) ==
            true);
    REQUIRE(world->Save() == true);
    REQUIRE(window.GetDocumentWell().OpenDocument(world) == true);
    QWidget* viewport = world->findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    window.show();
    QDockWidget* dock = window.findChild<QDockWidget*>(QStringLiteral("profilingDock"));
    REQUIRE(dock != nullptr);
    dock->hide();
    window.activateWindow();
    QTest::qWait(20);
    REQUIRE(viewport->isVisible() == true);
    viewport->setFocus();
    REQUIRE(window.focusWidget() == viewport);
    const QRect viewportGeometry = viewport->geometry();
    QTest::keyClick(viewport, Qt::Key_F9, Qt::ControlModifier | Qt::AltModifier);
    REQUIRE(panel->GetController().GetState() == ProfilingState::Recording);
    QCoreApplication::processEvents();
    CHECK(dock->isVisible() == false);
    CHECK(viewport->geometry() == viewportGeometry);
    CHECK(window.focusWidget() == viewport);
    {
        LUDUS_PROFILE_SCOPE(EditorF9Evidence);
    }
    QTest::keyClick(viewport, Qt::Key_F9, Qt::ControlModifier | Qt::AltModifier);
    REQUIRE(FinishRecording(panel->GetController()) == true);
    CHECK(panel->GetController().GetState() == ProfilingState::Complete);
    CHECK(ReadTrace(destination->text()).isEmpty() == false);
    CHECK(dock->isVisible() == false);
    CHECK(viewport->geometry() == viewportGeometry);
    CHECK(window.focusWidget() == viewport);

    // Reusing the saved destination rejects the start and reports the problem without opening the dock.
    action->trigger();
    CHECK(panel->GetController().GetState() == ProfilingState::Complete);
    CHECK(dock->isVisible() == false);
    CHECK(window.statusBar()->currentMessage().contains(QStringLiteral("already exists")) == true);

    const QString menuPath = directory.filePath(QStringLiteral("menu.json"));
    destination->setText(menuPath);
    const auto clickRecordMenuItem = [&window, tools, action]() {
        tools->popup(window.mapToGlobal(QPoint{}));
        QTest::mouseClick(tools, Qt::LeftButton, Qt::NoModifier, tools->actionGeometry(action).center());
    };
    clickRecordMenuItem();
    REQUIRE(panel->GetController().GetState() == ProfilingState::Recording);
    QCoreApplication::processEvents();
    CHECK(dock->isVisible() == false);
    CHECK(viewport->geometry() == viewportGeometry);
    clickRecordMenuItem();
    REQUIRE(FinishRecording(panel->GetController()) == true);
    CHECK(panel->GetController().GetState() == ProfilingState::Complete);
    CHECK(ReadTrace(menuPath).isEmpty() == false);
    CHECK(dock->isVisible() == false);
    CHECK(viewport->geometry() == viewportGeometry);

    QAction* viewProfiling = window.findChild<QAction*>(QStringLiteral("view.profiling"));
    REQUIRE(viewProfiling != nullptr);
    viewProfiling->trigger();
    CHECK(dock->isVisible() == true);
    const QString screenshot = qEnvironmentVariable("LUDUS_EDITOR_PROFILING_SCREENSHOT");
    if (screenshot.isEmpty() == false)
    {
        REQUIRE(window.grab().save(screenshot) == true);
    }
    destination->setText(directory.filePath(QStringLiteral("closing.json")));
    QWidget* recordButton = toolbar->widgetForAction(action);
    REQUIRE(recordButton != nullptr);
    QTest::mouseClick(recordButton, Qt::LeftButton);
    REQUIRE(panel->GetController().GetState() == ProfilingState::Recording);
    {
        LUDUS_PROFILE_SCOPE(EditorClosingEvidence);
    }
    CHECK(window.close() == false);
    REQUIRE(FinishRecording(panel->GetController()) == true);
    CHECK(panel->GetController().GetState() == ProfilingState::Complete);
    CHECK(QJsonDocument(ReadTrace(destination->text())).toJson().contains("EditorClosingEvidence") == true);
}
#endif

#if LUDUS_PROFILING_ENABLED && defined(LUDUS_EDITOR_GPU_PREVIEW)
TEST_CASE("real viewport GPU timing exports GPU-only and combined traces with Stats hidden", "[.profiling-gpu]")
{
    QTemporaryDir directory;
    RenderPreview preview;
    preview.SetPresentationVisible(true);
    preview.Resize(64, 64);
    const RenderScene scene = MakeProfilingScene();
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);
    REQUIRE(preview.AdmitOffscreenDevice() == true);
    const bool hasFrame = QTest::qWaitFor([&preview]() { return preview.FrameAvailable(); }, 10000);
    INFO(preview.Status().toStdString());
    REQUIRE(hasFrame == true);
    ProfilingController controller(&preview);
    for (const ProfilingMode mode : {ProfilingMode::Gpu, ProfilingMode::Both})
    {
        const QString path =
            directory.filePath(mode == ProfilingMode::Gpu ? QStringLiteral("gpu.json") : QStringLiteral("both.json"));
        REQUIRE(controller.Start(mode, path) == true);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 500)
        {
            {
                LUDUS_PROFILE_SCOPE(GpuModeCpuEvidence);
                preview.Tick();
            }
            ludus::graphics::renderer::ViewportFrame frame;
            ludus::graphics::renderer::ViewportImage image;
            if (preview.TakeFrame(frame, image) == true)
            {
                preview.ReleaseFrame(frame);
            }
            QTest::qWait(1);
        }
        controller.Stop();
        REQUIRE(FinishRecording(controller) == true);
        INFO(controller.GetStatus().toStdString());
        REQUIRE(controller.GetState() == ProfilingState::Complete);
        const QString evidence = qEnvironmentVariable("LUDUS_EDITOR_PROFILING_CAPTURE");
        if (evidence.isEmpty() == false)
        {
            REQUIRE(QFile::copy(path,
                                evidence + (mode == ProfilingMode::Gpu ? QStringLiteral("-gpu.json")
                                                                       : QStringLiteral("-both.json"))) == true);
        }
        const QJsonObject trace = ReadTrace(path);
        const QJsonObject coverage = trace.value(QStringLiteral("ludusGpuTiming")).toObject();
        CHECK(coverage.value(QStringLiteral("sampleCount")).toInt() > 0);
        if (preview.CanProfileGpuPasses() == true)
        {
            CHECK(coverage.value(QStringLiteral("passTimingSupported")).toBool() == true);
            CHECK(coverage.value(QStringLiteral("passSampleCount")).toInt() > 0);
            CHECK(QJsonDocument(trace).toJson().contains("GPU/Pass/Viewport/Scene") == true);
            CHECK(QJsonDocument(trace).toJson().contains("GPU/Pass/Viewport/Composite") == true);
#    if defined(LUDUS_PLATFORM_MACOS)
            // Metal calibrates pass timestamps onto the CPU clock, so passes become named slices.
            CHECK(coverage.value(QStringLiteral("executionSliceCount")).toInt() > 0);
            CHECK(
                QJsonDocument(trace).toJson(QJsonDocument::Compact).contains("\"name\":\"Viewport/Scene (Raster)\"") ==
                true);
#    endif
        }
        CHECK(coverage.value(QStringLiteral("eligibleFrames")).toInt() >=
              coverage.value(QStringLiteral("frameSampleCount")).toInt());
        CHECK(QJsonDocument(trace).toJson().contains("GpuModeCpuEvidence") == (mode == ProfilingMode::Both));
        CHECK(trace.contains(QStringLiteral("ludusViewportTiming")) == (mode == ProfilingMode::Both));
    }
    preview.Stop();
}
TEST_CASE("delegated project graph Stats and GPU recording share the viewport sampler", "[.profiling-gpu]")
{
    QTemporaryDir directory;
    RenderPreview initialPreview;
    ProfilingController controller(&initialPreview);
    CHECK(controller.CanRecordGpu() == false);
    RendererWorkspace workspace({});
    RenderPreview preview;
    preview.UseProjectGraph();
    workspace.SetPreviewSource(&preview);
    workspace.EnableWorldRendering();
    workspace.SetProject(directory.path(), 1);
    REQUIRE(preview.SetScene(MakeProfilingScene()) == true);
    preview.SetStatisticsVisible(true);
    REQUIRE(preview.Start() == true);
    REQUIRE(preview.AdmitOffscreenDevice() == true);
    REQUIRE(controller.SetPreviewSource(&preview) == true);
    CHECK(controller.CanRecordGpu() == true);
    WorldGraphView view(workspace, nullptr);
    view.resize(320, 180);
    view.show();
    REQUIRE(workspace.GetPreviewOrNull() != nullptr);
    QElapsedTimer timer;
    timer.start();
    while (workspace.GetPreviewOrNull()->GetImage().isNull() == true && timer.elapsed() < 10000)
    {
        workspace.ServicePreview();
        QTest::qWait(1);
    }
    REQUIRE(workspace.GetPreviewOrNull()->GetImage().isNull() == false);
    const QString path = directory.filePath(QStringLiteral("graph.json"));
    REQUIRE(controller.Start(ProfilingMode::Both, path) == true);
    CHECK(controller.SetPreviewSource(&initialPreview) == false);
    timer.restart();
    while (timer.elapsed() < 1000)
    {
        preview.Look(1, 0);
        workspace.ServicePreview();
        QTest::qWait(1);
    }
    controller.Stop();
    REQUIRE(FinishRecording(controller) == true);
    INFO(controller.GetStatus().toStdString());
    REQUIRE(controller.GetState() == ProfilingState::Complete);
    const QJsonObject trace = ReadTrace(path);
    CHECK(trace.value(QStringLiteral("ludusGpuTiming")).toObject().value(QStringLiteral("sampleCount")).toInt() > 0);
    CHECK(QJsonDocument(trace).toJson().contains("EditorRenderGraphTick") == true);
    CHECK(QJsonDocument(trace).toJson().contains("Await producer completion (observed)") == true);
    CHECK(QJsonDocument(trace).toJson().contains("Readback requests and wait (observed)") == true);
    CHECK(QJsonDocument(trace).toJson().contains("CPU display image conversion") == true);
    CHECK(QJsonDocument(trace).toJson().contains("Frame to Qt paint complete") == true);
    CHECK(trace.value(QStringLiteral("ludusViewportTiming")).toObject().value(QStringLiteral("droppedSpans")).toInt() ==
          0);
    const QJsonArray graphFrames = trace.value(QStringLiteral("ludusGpuGraphFrames")).toArray();
    REQUIRE(graphFrames.isEmpty() == false);
    QFile cookedPackage(workspace.GetPreviewOrNull()->GetActivePackagePath());
    REQUIRE(cookedPackage.open(QIODevice::ReadOnly) == true);
    const QByteArray cookedIdentity =
        QCryptographicHash::hash(cookedPackage.readAll(), QCryptographicHash::Sha256).toHex();
    for (const QJsonValue& frameValue : graphFrames)
    {
        CHECK(frameValue.toObject().value(QStringLiteral("runtime_sha256")).toString().toLatin1() == cookedIdentity);
    }
    bool hasMatchedGpuFrame = false;
    for (const QJsonValue& wallValue : trace.value(QStringLiteral("traceEvents")).toArray())
    {
        const QJsonObject wall = wallValue.toObject();
        if (wall.value(QStringLiteral("name")).toString() != QStringLiteral("Frame to Qt paint complete"))
        {
            continue;
        }
        const QJsonObject identity = wall.value(QStringLiteral("args")).toObject();
        for (const QJsonValue& gpuValue : trace.value(QStringLiteral("traceEvents")).toArray())
        {
            const QJsonObject gpu = gpuValue.toObject();
            const QJsonObject arguments = gpu.value(QStringLiteral("args")).toObject();
            if (gpu.value(QStringLiteral("name")).toString() == QStringLiteral("GPU sample identity") &&
                identity.value(QStringLiteral("frameId")) == arguments.value(QStringLiteral("frameId")) &&
                identity.value(QStringLiteral("deviceSession")) == arguments.value(QStringLiteral("deviceSession")))
            {
                hasMatchedGpuFrame = true;
                const float64 submitted = gpu.value(QStringLiteral("ts")).toDouble();
                const float64 frameBegin = wall.value(QStringLiteral("ts")).toDouble();
                CHECK(submitted >= frameBegin);
                CHECK(submitted <= frameBegin + wall.value(QStringLiteral("dur")).toDouble());
            }
        }
    }
    CHECK(hasMatchedGpuFrame == true);
    const QString evidence = qEnvironmentVariable("LUDUS_EDITOR_PROFILING_CAPTURE");
    if (evidence.isEmpty() == false)
    {
        REQUIRE(QFile::copy(path, evidence + QStringLiteral("-graph.json")) == true);
    }
    if (preview.CanProfileGpuPasses() == true)
    {
        CHECK(
            trace.value(QStringLiteral("ludusGpuTiming")).toObject().value(QStringLiteral("passSampleCount")).toInt() >
            0);
        CHECK(QJsonDocument(trace).toJson().contains("GPU/Pass/Main/raster/draw") == true);
    }
    CHECK(workspace.GetPreviewOrNull()->GetImage().isNull() == false);
    CHECK(preview.GetStatistics().GpuState == ViewportGpuTimeState::Available);
    CHECK(preview.GetStatistics().GpuMilliseconds.GetCount() > 0);
    CHECK(workspace.GetPreviewOrNull()->GetStatistics().GetCpuMilliseconds().GetCount() > 0);
    CHECK(workspace.GetPreviewOrNull()->GetStatistics().GetReadbackMilliseconds().GetCount() > 0);
    preview.Stop();
    workspace.SetPreviewSource(nullptr);
}

namespace
{
constexpr QLatin1StringView PREPASS_OPERATION{"Main/prepass/draw"};
constexpr QLatin1StringView COLOR_OPERATION{"Main/raster/draw"};
constexpr QLatin1StringView CULLED_OPERATION{"Main/unused/draw"};

QJsonObject FindById(const QJsonArray& values, const QString& identity)
{
    for (const QJsonValue value : values)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return value.toObject();
        }
    }
    return {};
}

QJsonArray ReplaceById(const QJsonArray& values, const QJsonObject& replacement)
{
    QJsonArray replaced;
    for (const QJsonValue value : values)
    {
        const bool isReplaced = value.toObject().value(QStringLiteral("id")) == replacement.value(QStringLiteral("id"));
        replaced.append(isReplaced == true ? QJsonValue(replacement) : value);
    }
    return replaced;
}

QJsonObject MakeEdge(const QString& from, const QString& to)
{
    return {{QStringLiteral("from"), from}, {QStringLiteral("to"), to}};
}

QJsonObject MakeSubgraph(const QString& identity, const QString& configuration)
{
    return {
        {QStringLiteral("asset"), QStringLiteral("rasterize.lurender.json")},
        {QStringLiteral("configuration"), configuration},
        {QStringLiteral("id"), identity},
        {QStringLiteral("kind"), QStringLiteral("Subgraph")},
    };
}

/// Split the customized default World graph's depth prepass into its own subgraph instance, so
/// two instances author a pass named `draw`: Main/prepass/draw writes depth and Main/raster/draw
/// loads it. A third instance, Main/unused/draw, writes a target that nothing reads, so the graph
/// compiler culls it.
void SplitDepthPrepassIntoInstances(RenderGraphDocument& inoutDocument)
{
    const QString library = QStringLiteral("rasterize.lurender.json");
    QJsonObject subgraph = QJsonDocument::fromJson(inoutDocument.GetDraft(library)).object();
    QJsonArray configurations = subgraph.value(QStringLiteral("configurations")).toArray();
    QJsonObject afterPrepass = FindById(configurations, QStringLiteral("ColorAndDepthWithPrepass"));
    REQUIRE(afterPrepass.isEmpty() == false);
    afterPrepass.insert(QStringLiteral("id"), QStringLiteral("ColorAfterPrepass"));
    const QJsonObject draw = FindById(afterPrepass.value(QStringLiteral("nodes")).toArray(), QStringLiteral("draw"));
    REQUIRE(draw.isEmpty() == false);
    afterPrepass.insert(QStringLiteral("nodes"), QJsonArray{draw});
    QJsonArray drawEdges{MakeEdge(QStringLiteral("input.depth"), QStringLiteral("draw.depth"))};
    for (const QJsonValue value : afterPrepass.value(QStringLiteral("edges")).toArray())
    {
        const QJsonObject edge = value.toObject();
        if (edge.value(QStringLiteral("from")).toString().startsWith(QStringLiteral("prepass.")) == false &&
            edge.value(QStringLiteral("to")).toString().startsWith(QStringLiteral("prepass.")) == false)
        {
            drawEdges.append(edge);
        }
    }
    afterPrepass.insert(QStringLiteral("edges"), drawEdges);
    configurations.append(afterPrepass);
    subgraph.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(inoutDocument.SetText(library, EncodeCanonicalJson(subgraph)) == RenderGraphDocumentStatus::Ok);

    const QString main = QStringLiteral("main.lurender.json");
    QJsonObject root = QJsonDocument::fromJson(inoutDocument.GetDraft(main)).object();
    QJsonArray rootConfigurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject configuration = FindById(rootConfigurations, QStringLiteral("Default"));
    REQUIRE(configuration.isEmpty() == false);
    QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    QJsonObject raster = FindById(nodes, QStringLiteral("raster"));
    QJsonObject scratchDepth = FindById(nodes, QStringLiteral("depth"));
    REQUIRE(raster.isEmpty() == false);
    REQUIRE(scratchDepth.isEmpty() == false);
    raster.insert(QStringLiteral("configuration"), QStringLiteral("ColorAfterPrepass"));
    nodes = ReplaceById(nodes, raster);
    scratchDepth.insert(QStringLiteral("id"), QStringLiteral("scratchDepth"));
    nodes.append(scratchDepth);
    nodes.append(MakeSubgraph(QStringLiteral("prepass"), QStringLiteral("DepthOnly")));
    nodes.append(MakeSubgraph(QStringLiteral("unused"), QStringLiteral("DepthOnly")));
    QJsonArray edges{
        MakeEdge(QStringLiteral("scene.scene"), QStringLiteral("prepass.scene")),
        MakeEdge(QStringLiteral("camera.view"), QStringLiteral("prepass.view")),
        MakeEdge(QStringLiteral("depth.texture"), QStringLiteral("prepass.depth")),
        MakeEdge(QStringLiteral("prepass.depth"), QStringLiteral("raster.depth")),
        MakeEdge(QStringLiteral("scene.scene"), QStringLiteral("unused.scene")),
        MakeEdge(QStringLiteral("camera.view"), QStringLiteral("unused.view")),
        MakeEdge(QStringLiteral("scratchDepth.texture"), QStringLiteral("unused.depth")),
        MakeEdge(QStringLiteral("renderSize.size"), QStringLiteral("scratchDepth.size")),
    };
    for (const QJsonValue value : configuration.value(QStringLiteral("edges")).toArray())
    {
        if (value.toObject().value(QStringLiteral("to")).toString() != QStringLiteral("raster.depth"))
        {
            edges.append(value);
        }
    }
    configuration.insert(QStringLiteral("nodes"), nodes);
    configuration.insert(QStringLiteral("edges"), edges);
    root.insert(QStringLiteral("configurations"), ReplaceById(rootConfigurations, configuration));
    REQUIRE(inoutDocument.SetText(main, EncodeCanonicalJson(root)) == RenderGraphDocumentStatus::Ok);
}

/// Change the tone-map exposure: a new cooked plan revision with the same operation names.
void SetToneMapExposure(RenderGraphDocument& inoutDocument, float64 exposure)
{
    const QString main = QStringLiteral("main.lurender.json");
    QJsonObject root = QJsonDocument::fromJson(inoutDocument.GetDraft(main)).object();
    const QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject configuration = FindById(configurations, QStringLiteral("Default"));
    QJsonObject toneMap = FindById(configuration.value(QStringLiteral("nodes")).toArray(), QStringLiteral("tonemap"));
    REQUIRE(toneMap.isEmpty() == false);
    toneMap.insert(QStringLiteral("exposure"), exposure);
    configuration.insert(QStringLiteral("nodes"),
                         ReplaceById(configuration.value(QStringLiteral("nodes")).toArray(), toneMap));
    root.insert(QStringLiteral("configurations"), ReplaceById(configurations, configuration));
    REQUIRE(inoutDocument.SetText(main, EncodeCanonicalJson(root)) == RenderGraphDocumentStatus::Ok);
}

/// Saved GPU scope mapping of one cooked package revision.
struct SavedPlan final
{
    QByteArray RuntimeIdentity;
    QByteArray Generation;
    /// Copy of the cooked runtime package, so an installed-SDK app can run the same bytes.
    QString Package;
    QString Sidecar;
    QHash<qint64, QStringList> Operations;
};

/// Build and cook the saved graph, then keep copies of the cooked package and its sidecar: the next
/// cook replaces both.
SavedPlan CookAndKeepPlan(RendererWorkspace& inoutWorkspace, const QTemporaryDir& directory)
{
    constexpr int32 COOK_TIMEOUT_MILLISECONDS = 180000;
    QSignalSpy finished(&inoutWorkspace, &RendererWorkspace::JobFinished);
    const bool hasStarted = inoutWorkspace.BuildAndPreview();
    INFO(inoutWorkspace.GetStatusText().toStdString());
    REQUIRE(hasStarted == true);
    REQUIRE((finished.isEmpty() == false || finished.wait(COOK_TIMEOUT_MILLISECONDS) == true));
    INFO(inoutWorkspace.GetLastResult().Message.toStdString());
    REQUIRE(inoutWorkspace.GetLastResult().IsSuccessful == true);
    const QString package = inoutWorkspace.GetRuntimePackagePath();
    QFile cooked(package);
    REQUIRE(cooked.open(QIODevice::ReadOnly) == true);
    SavedPlan plan;
    plan.RuntimeIdentity = QCryptographicHash::hash(cooked.readAll(), QCryptographicHash::Sha256).toHex();
    plan.Package = directory.filePath(QString::fromLatin1(plan.RuntimeIdentity) + QStringLiteral(".lurgrt"));
    plan.Sidecar = plan.Package + QStringLiteral(".resources.json");
    REQUIRE(QFile::copy(package, plan.Package) == true);
    REQUIRE(QFile::copy(package + QStringLiteral(".resources.json"), plan.Sidecar) == true);
    QFile sidecar(plan.Sidecar);
    REQUIRE(sidecar.open(QIODevice::ReadOnly) == true);
    const QJsonObject names = QJsonDocument::fromJson(sidecar.readAll()).object();
    plan.Generation = names.value(QStringLiteral("generation")).toString().toLatin1();
    REQUIRE(plan.Generation.isEmpty() == false);
    CHECK(names.value(QStringLiteral("runtime_sha256")).toString().toLatin1() == plan.RuntimeIdentity);
    for (const QJsonValue value : names.value(QStringLiteral("gpu_scopes")).toArray())
    {
        const QJsonObject scope = value.toObject();
        QStringList operations;
        for (const QJsonValue operation : scope.value(QStringLiteral("operations")).toArray())
        {
            operations.append(operation.toString());
        }
        plan.Operations.insert(scope.value(QStringLiteral("scope_identity")).toInteger(), operations);
    }
    return plan;
}
} // namespace

// Issue 1815: two subgraph instances author the same pass name, a third is culled, and the graph is
// switched to its recooked revision during recording. Each GPU scope must resolve to one qualified
// operation through the cooked plan that submitted its frame.
TEST_CASE("World graph GPU scopes resolve same-named instances through each frame's cooked plan", "[.profiling-gpu]")
{
    constexpr int32 RECORD_MILLISECONDS = 2000;
    constexpr int32 FRAME_TIMEOUT_MILLISECONDS = 20000;
    constexpr float64 RECOOKED_EXPOSURE = 2;
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    const QString compiler = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    if (QFileInfo(compiler).isExecutable() == false || QFileInfo(python).isExecutable() == false)
    {
        SKIP("pinned shader tools are required to cook the project World graph");
    }
    QTemporaryDir directory;
    QTemporaryDir plans;
    REQUIRE(directory.isValid() == true);
    REQUIRE(plans.isValid() == true);
    RenderPreview initialPreview;
    ProfilingController controller(&initialPreview);
    RendererWorkspace workspace({python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    RenderPreview preview;
    preview.UseProjectGraph();
    workspace.SetPreviewSource(&preview);
    workspace.EnableWorldRendering();
    workspace.SetProject(directory.path(), 1);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.CustomizeBuiltIn() == true);
    // A temporary directory has no project descriptor to resolve an SDK, so the cook uses the pinned tools.
    workspace.SetBuildTools(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                                .filePath(QStringLiteral("helper")),
                            compiler);
    const QString validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
    if (QFileInfo(validator).isExecutable() == true)
    {
        RenderGraphBuildSettings settings = workspace.GetBuildSettings();
        settings.Tools.Validator = validator;
        workspace.SetBuildSettings(settings);
    }
    SplitDepthPrepassIntoInstances(workspace.GetDocument());
    REQUIRE(workspace.Save() == true);
    // A cook can outlast the entire 30-second recording. Keep both real packages so that
    // only the live switch between them, including GPU preparation, runs in the capture.
    const SavedPlan first = CookAndKeepPlan(workspace, plans);
    SetToneMapExposure(workspace.GetDocument(), RECOOKED_EXPOSURE);
    REQUIRE(workspace.Save() == true);
    const SavedPlan recooked = CookAndKeepPlan(workspace, plans);
    REQUIRE(recooked.RuntimeIdentity != first.RuntimeIdentity);

    REQUIRE(preview.SetScene(MakeProfilingScene()) == true);
    REQUIRE(preview.Start() == true);
    REQUIRE(preview.AdmitOffscreenDevice() == true);
    REQUIRE(controller.SetPreviewSource(&preview) == true);
    WorldGraphView view(workspace, nullptr);
    view.resize(320, 180);
    view.show();
    RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    const auto presentPlan = [&](const SavedPlan& plan) {
        const uint64 previousGeneration = graphOrNull->GetPresentedGeneration();
        RenderGraphPreviewSource source;
        source.Generation = plan.Generation;
        source.RuntimeIdentity = plan.RuntimeIdentity;
        const RenderGraphPreviewLoad loaded = graphOrNull->Load(plan.Package, {}, source);
        INFO(plan.RuntimeIdentity.toStdString());
        REQUIRE((loaded == RenderGraphPreviewLoad::Staged || loaded == RenderGraphPreviewLoad::Waiting));
        const auto isPresented = [&]() {
            return graphOrNull->HasPresentedCatalogue() == true &&
                   graphOrNull->GetActiveSource().RuntimeIdentity == plan.RuntimeIdentity;
        };
        QElapsedTimer timer;
        timer.start();
        while (isPresented() == false && timer.elapsed() < FRAME_TIMEOUT_MILLISECONDS)
        {
            preview.Look(1, 0);
            workspace.ServicePreview();
            QTest::qWait(1);
        }
        INFO(graphOrNull->GetDisplayStatus().toStdString());
        REQUIRE(isPresented() == true);
        REQUIRE(graphOrNull->GetImage().isNull() == false);
        REQUIRE(graphOrNull->GetPresentedGeneration() != previousGeneration);
    };
    const auto renderFor = [&](int32 milliseconds) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < milliseconds)
        {
            preview.Look(1, 0);
            workspace.ServicePreview();
            QTest::qWait(1);
        }
    };
    presentPlan(first);
    const QString path = directory.filePath(QStringLiteral("graph.json"));
    REQUIRE(controller.Start(ProfilingMode::Both, path) == true);
    renderFor(RECORD_MILLISECONDS);
    presentPlan(recooked);
    renderFor(RECORD_MILLISECONDS);
    INFO(controller.GetStatus().toStdString());
    REQUIRE(controller.GetState() == ProfilingState::Recording);
    controller.Stop();
    REQUIRE(FinishRecording(controller) == true);
    INFO(controller.GetStatus().toStdString());
    REQUIRE(controller.GetState() == ProfilingState::Complete);

    // Both revisions name the same two scopes, and the culled instance has none.
    const QHash<qint64, QStringList> expected{{1, {QString(PREPASS_OPERATION)}}, {2, {QString(COLOR_OPERATION)}}};
    for (const SavedPlan* savedPlan : {&first, &recooked})
    {
        CHECK(savedPlan->Operations == expected);
        for (const QStringList& operations : savedPlan->Operations)
        {
            CHECK(operations.contains(CULLED_OPERATION) == false);
        }
    }
    const QJsonObject trace = ReadTrace(path);
    const QJsonObject recordedPlans = trace.value(QStringLiteral("ludusGpuGraphPlans")).toObject();
    REQUIRE(recordedPlans.contains(QString::fromLatin1(first.RuntimeIdentity)) == true);
    REQUIRE(recordedPlans.contains(QString::fromLatin1(recooked.RuntimeIdentity)) == true);
    QHash<QByteArray, QSet<qint64>> inspected;
    for (const RecordedFrame& frame : ReadRecordedFrames(trace))
    {
        for (const RecordedScope& scope : frame.Scopes)
        {
            if (scope.PassIndex >= 0)
            {
                REQUIRE(scope.Members == QStringList{scope.Name});
                CHECK(scope.Nanoseconds >= 0);
                CHECK(frame.Context.value(QStringLiteral("contexts")).toObject().contains(scope.Name) == true);
                inspected[frame.Runtime.toLatin1()].insert(scope.Identity);
            }
        }
    }
    const uint64 beforeInspection = workspace.GetDocument().GetRevision();
    const bool wasDirty = workspace.GetDocument().IsDirty();
    GpuRecordingDialog inspector(nullptr);
    inspector.Load(path);
    inspector.show();
    QComboBox* frameChoice = inspector.findChild<QComboBox*>(QStringLiteral("recordedFrame"));
    REQUIRE(frameChoice != nullptr);
    REQUIRE(frameChoice->count() >= 2);
    QTest::keyClick(frameChoice, Qt::Key_End);
    QTest::keyClick(frameChoice, Qt::Key_Home);
    CHECK(workspace.GetDocument().GetRevision() == beforeInspection);
    CHECK(workspace.GetDocument().IsDirty() == wasDirty);
    // Frames keep the revision that submitted them: every first-plan frame precedes the recooked ones.
    QHash<QString, QByteArray> revisions;
    qint64 lastFirstFrame = 0;
    qint64 firstRecookedFrame = 0;
    for (const QJsonValue value : trace.value(QStringLiteral("ludusGpuGraphFrames")).toArray())
    {
        const QJsonObject frame = value.toObject();
        const QByteArray revision = frame.value(QStringLiteral("runtime_sha256")).toString().toLatin1();
        const qint64 frameId = frame.value(QStringLiteral("frameId")).toInteger();
        REQUIRE((revision == first.RuntimeIdentity || revision == recooked.RuntimeIdentity));
        if (revision == first.RuntimeIdentity && frameId > lastFirstFrame)
        {
            lastFirstFrame = frameId;
        }
        if (revision == recooked.RuntimeIdentity && (firstRecookedFrame == 0 || frameId < firstRecookedFrame))
        {
            firstRecookedFrame = frameId;
        }
        revisions.insert(
            QStringLiteral("%1/%2").arg(frame.value(QStringLiteral("deviceSession")).toInteger()).arg(frameId),
            revision);
    }
    REQUIRE(lastFirstFrame != 0);
    REQUIRE(firstRecookedFrame != 0);
    CHECK(lastFirstFrame < firstRecookedFrame);

    // Every scoped sample resolves through its own frame's plan to the operation it was named after.
    QHash<QByteArray, QSet<qint64>> resolved;
    QHash<QString, qint64> lastScopeByFrame;
    for (const QJsonValue value : trace.value(QStringLiteral("traceEvents")).toArray())
    {
        const QJsonObject event = value.toObject();
        if (event.value(QStringLiteral("name")).toString() != QStringLiteral("GPU sample identity"))
        {
            continue;
        }
        const QJsonObject identity = event.value(QStringLiteral("args")).toObject();
        const qint64 scope = identity.value(QStringLiteral("scopeIdentity")).toInteger();
        if (scope == 0)
        {
            continue;
        }
        const QString key = QStringLiteral("%1/%2")
                                .arg(identity.value(QStringLiteral("deviceSession")).toInteger())
                                .arg(identity.value(QStringLiteral("frameId")).toInteger());
        INFO(key.toStdString());
        REQUIRE(revisions.contains(key) == true);
        // The prepass precedes color. Several physical passes can share the color scope.
        CHECK(scope >= lastScopeByFrame.value(key));
        lastScopeByFrame.insert(key, scope);
        const SavedPlan& plan = revisions.value(key) == first.RuntimeIdentity ? first : recooked;
        CHECK(identity.value(QStringLiteral("logicalPassCount")).toInteger() == 1);
        CHECK(plan.Operations.value(scope) == QStringList{identity.value(QStringLiteral("passName")).toString()});
        resolved[plan.RuntimeIdentity].insert(scope);
    }
    CHECK(inspected == resolved);
    if (preview.CanProfileGpuPasses() == true)
    {
        const QSet<qint64> scopes{1, 2};
        CHECK(resolved.value(first.RuntimeIdentity) == scopes);
        CHECK(resolved.value(recooked.RuntimeIdentity) == scopes);
    }
    const QString evidence = qEnvironmentVariable("LUDUS_EDITOR_PROFILING_CAPTURE");
    if (evidence.isEmpty() == false)
    {
        REQUIRE(QFile::copy(path, evidence + QStringLiteral("-instances.json")) == true);
        for (const SavedPlan* savedPlan : {&first, &recooked})
        {
            for (const QString& file : {savedPlan->Package, savedPlan->Sidecar})
            {
                REQUIRE(QFile::copy(file, evidence + QStringLiteral("-") + QFileInfo(file).fileName()) == true);
            }
        }
    }
    preview.Stop();
    workspace.SetPreviewSource(nullptr);
}

TEST_CASE("a hosted recording keeps the game's identity across a disconnect and refuses earlier samples",
          "[profiling][editor][hosted]")
{
    namespace platform = ludus::platform;
    QTemporaryDir directory;
    RenderPreview preview;
    ProfilingController controller(&preview);
    ScriptedRecordingTarget game;
    REQUIRE(controller.SetHostedTarget(&game, &game) == true);
    CHECK(controller.GetTargetDescription().contains(QStringLiteral("process 4321")) == true);
    CHECK(controller.Start(ProfilingMode::Both, directory.filePath(QStringLiteral("both.json"))) == false);
    CHECK(controller.GetStatus().contains(QStringLiteral("Both is unavailable")) == true);
    CHECK(game.Requests.isEmpty() == true);

    const QString firstPath = directory.filePath(QStringLiteral("first.json"));
    REQUIRE(controller.Start(ProfilingMode::Gpu, firstPath) == true);
    REQUIRE(game.Requests.size() == 1);
    const platform::HostedRecordingRequest start = game.Requests[0];
    CHECK(start.Kind == platform::HostedRecordingRequestKind::Start);
    // The game's acknowledged start frame bounds what is admitted.
    game.Acknowledge(start, platform::HostedRecordingResult::Ok, 5);
    game.SendSample(start.Recording + 1, 5);
    game.SendSample(start.Recording, 4);
    game.SendSample(start.Recording, 5);
    game.SendSample(start.Recording, 6);
    CHECK(controller.SetHostedTarget(nullptr, nullptr) == false);
    // The game goes away after samples and before acknowledging Stop.
    game.Disconnect();
    REQUIRE(AwaitState(controller, ProfilingState::Complete) == true);
    CHECK(controller.GetStatus().contains(QStringLiteral("disconnected before acknowledging Stop")) == true);
    const QJsonObject first = ReadTrace(firstPath);
    REQUIRE(first.isEmpty() == false);
    const QJsonObject producer = first.value(QStringLiteral("ludusHostedProducer")).toObject();
    CHECK(producer.value(QStringLiteral("processId")).toString() == QStringLiteral("4321"));
    CHECK(producer.value(QStringLiteral("producerName")).toString() == QStringLiteral("scripted game"));
    CHECK(producer.value(QStringLiteral("recording")).toString() == QString::number(start.Recording));
    CHECK(producer.value(QStringLiteral("startFrame")).toString() == QStringLiteral("5"));
    CHECK(producer.value(QStringLiteral("lastSampleFrame")).toString() == QStringLiteral("6"));
    CHECK(producer.value(QStringLiteral("complete")).toBool() == false);
    CHECK(producer.value(QStringLiteral("disconnected")).toBool() == true);
    CHECK(producer.value(QStringLiteral("stopAcknowledged")).toBool() == false);
    CHECK(producer.value(QStringLiteral("rejectedSamples")).toString() == QStringLiteral("2"));
    CHECK(producer.value(QStringLiteral("clockRelationship")).toString().contains(QStringLiteral("game's")) == true);
    CHECK(first.value(QStringLiteral("ludusGpuTiming")).toObject().value(QStringLiteral("sampleCount")).toInt() == 2);
    CHECK(QJsonDocument(first).toJson().contains("hosted game scripted game (pid 4321)") == true);
    CHECK(QJsonDocument(first).toJson().contains("Game/Surface") == true);
    CHECK(QJsonDocument(first).toJson().contains("Game/Surface [9:0:Raster]/FragmentInvocations") == true);
    CHECK(QJsonDocument(first).toJson().contains("Game/Surface [9:0:Raster]/PassingSamples") == true);
    // The game's device reported per-pass counters, and the trace says so.
    CHECK(producer.value(QStringLiteral("passTimingSupported")).toBool() == true);
    CHECK(first.value(QStringLiteral("ludusGpuTiming"))
              .toObject()
              .value(QStringLiteral("passTimingSupported"))
              .toBool() == true);
    CHECK(controller.GetStatus().contains(QStringLiteral("Per-pass counters unavailable")) == false);

    // Reconnected: the next recording refuses the earlier recording's delayed samples even
    // though the new game process numbers its frames from one again.
    game.IsConnected = true;
    const QString secondPath = directory.filePath(QStringLiteral("second.json"));
    REQUIRE(controller.Start(ProfilingMode::Gpu, secondPath) == true);
    REQUIRE(game.Requests.size() == 2);
    const platform::HostedRecordingRequest restart = game.Requests[1];
    CHECK(restart.Recording > start.Recording);
    CHECK(restart.Request > start.Request);
    game.SendSample(start.Recording, 1);
    game.Acknowledge(restart, platform::HostedRecordingResult::Ok, 1);
    game.SendSample(start.Recording, 1);
    game.SendSample(restart.Recording, 1);
    controller.Stop();
    REQUIRE(game.Requests.size() == 3);
    const platform::HostedRecordingRequest stop = game.Requests[2];
    CHECK(stop.Kind == platform::HostedRecordingRequestKind::Stop);
    CHECK(stop.Recording == restart.Recording);
    game.Acknowledge(stop,
                     platform::HostedRecordingResult::Ok,
                     3,
                     { .SubmittedFrames = 3, .MeasuredFrames = 2, .SkippedFrames = 1, .DeliveredSamples = 1 });
    REQUIRE(AwaitState(controller, ProfilingState::Complete) == true);
    const QJsonObject second = ReadTrace(secondPath);
    const QJsonObject restarted = second.value(QStringLiteral("ludusHostedProducer")).toObject();
    CHECK(restarted.value(QStringLiteral("complete")).toBool() == true);
    CHECK(restarted.value(QStringLiteral("stopFrame")).toString() == QStringLiteral("3"));
    CHECK(restarted.value(QStringLiteral("skippedFrames")).toString() == QStringLiteral("1"));
    CHECK(restarted.value(QStringLiteral("rejectedSamples")).toString() == QStringLiteral("2"));
    CHECK(second.value(QStringLiteral("ludusGpuTiming")).toObject().value(QStringLiteral("sampleCount")).toInt() == 1);
    CHECK(second.value(QStringLiteral("ludusGpuTiming")).toObject().value(QStringLiteral("eligibleFrames")).toInt() ==
          3);
}

TEST_CASE("a hosted recording on a game device without per-pass counters records frame timing only",
          "[profiling][editor][hosted]")
{
    namespace platform = ludus::platform;
    QTemporaryDir directory;
    RenderPreview preview;
    ProfilingController controller(&preview);
    ScriptedRecordingTarget game;
    REQUIRE(controller.SetHostedTarget(&game, &game) == true);
    const QString path = directory.filePath(QStringLiteral("frames.json"));
    REQUIRE(controller.Start(ProfilingMode::Gpu, path) == true);
    REQUIRE(game.Requests.size() == 1);
    const platform::HostedRecordingRequest start = game.Requests[0];
    const QString frameTimingOnly =
        QStringLiteral("Per-pass counters unavailable on the game's device; frame timing only.");
    // Before the game answers, nothing is claimed either way.
    CHECK(controller.GetStatus().contains(frameTimingOnly) == false);
    game.Acknowledge(start, platform::HostedRecordingResult::Ok, 2, {}, false);
    CHECK(controller.GetHostedProducer().IsPassTimingSupported == false);
    CHECK(controller.GetStatus().contains(frameTimingOnly) == true);
    // Only the announced kind is admitted: whole frames, not a pass the device cannot time.
    game.SendFrameSample(start.Recording, 2);
    game.SendSample(start.Recording, 2);
    game.SendFrameSample(start.Recording, 3);
    CHECK(controller.GetRecordedSampleCount() == 2);
    controller.Stop();
    REQUIRE(game.Requests.size() == 2);
    game.Acknowledge(game.Requests[1],
                     platform::HostedRecordingResult::Ok,
                     3,
                     { .SubmittedFrames = 2, .MeasuredFrames = 2, .DeliveredSamples = 2 });
    REQUIRE(AwaitState(controller, ProfilingState::Complete) == true);
    CHECK(controller.GetStatus().contains(frameTimingOnly) == true);
    const QJsonObject trace = ReadTrace(path);
    REQUIRE(trace.isEmpty() == false);
    const QJsonObject timing = trace.value(QStringLiteral("ludusGpuTiming")).toObject();
    CHECK(timing.value(QStringLiteral("passTimingSupported")).toBool() == false);
    CHECK(timing.value(QStringLiteral("frameSampleCount")).toInt() == 2);
    CHECK(timing.value(QStringLiteral("passSampleCount")).toInt() == 0);
    const QJsonObject producer = trace.value(QStringLiteral("ludusHostedProducer")).toObject();
    CHECK(producer.value(QStringLiteral("passTimingSupported")).toBool() == false);
    CHECK(producer.value(QStringLiteral("sampleKind")).toString().contains(QStringLiteral("no per-pass counters")) ==
          true);
    CHECK(producer.value(QStringLiteral("rejectedSamples")).toString() == QStringLiteral("1"));
    CHECK(producer.value(QStringLiteral("complete")).toBool() == true);
    CHECK(QJsonDocument(trace).toJson().contains("Game/Surface") == false);
}

TEST_CASE("a hosted game without a recorder fails the recording with its reason", "[profiling][editor][hosted]")
{
    namespace platform = ludus::platform;
    QTemporaryDir directory;
    RenderPreview preview;
    ProfilingController controller(&preview);
    ScriptedRecordingTarget game;
    REQUIRE(controller.SetHostedTarget(&game, &game) == true);
    REQUIRE(controller.Start(ProfilingMode::Gpu, directory.filePath(QStringLiteral("refused.json"))) == true);
    REQUIRE(game.Requests.size() == 1);
    game.Acknowledge(game.Requests[0], platform::HostedRecordingResult::Unsupported, 0);
    REQUIRE(AwaitState(controller, ProfilingState::Failed) == true);
    CHECK(controller.GetStatus().contains(QStringLiteral("cannot record GPU timing")) == true);
    CHECK(controller.HasUnsavedSnapshot() == false);
    CHECK(QFileInfo::exists(directory.filePath(QStringLiteral("refused.json"))) == false);
    // A game that goes away takes the target with it; the editor viewport is targeted again.
    {
        ScriptedRecordingTarget transient;
        REQUIRE(controller.SetHostedTarget(&transient, &transient) == true);
    }
    CHECK(controller.GetTargetDescription().contains(QStringLiteral("World viewport's scene device")) == true);
}
#endif
