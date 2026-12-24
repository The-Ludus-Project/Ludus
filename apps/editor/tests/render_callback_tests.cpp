// The Logic window (RV4) against the fixture that the installed tooling generates: its real preview worker and static
// replay, and stand-in workers for the failures a well-behaved program does not show.

#include "internal/controller.h"
#include "internal/error_list.h"
#include "internal/render_callback_dialogs.h"
#include "internal/render_callback_generation.h"
#include "internal/render_callback_panel.h"
#include "internal/render_callback_preview.h"

#include <ludus/foundation/base/types.h>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

#include <catch2/catch_test_macros.hpp>

namespace
{
namespace callbacks = ludus::runtime::render_callbacks;
using ludus::editor::RenderCallbackGeneration;
using ludus::editor::RenderCallbackPanel;
using ludus::editor::RenderCallbackPreview;
using ludus::editor::RenderCallbackPreviewState;
using ludus::foundation::int32;
using ludus::foundation::uint32;

constexpr int WAIT_MILLISECONDS = 30000;

#if defined(Q_OS_WIN)
const QString PROGRAM_SUFFIX = QStringLiteral(".exe");
#else
constexpr int32 SHORT_DEADLINE_MILLISECONDS = 400;
const QString PROGRAM_SUFFIX;
#endif

/// A worker that announces the plan in its manifest, then does what MODE says with each evaluation.
constexpr const char* STAND_IN_WORKER = R"(#!%1
import json, pathlib, struct, sys, time
MODE = "%2"
HEADER = struct.Struct("<5IQ")
plan = json.loads((pathlib.Path(__file__).parent / "manifest.json").read_text())
def send(kind, operation, run, payload):
    sys.stdout.buffer.write(HEADER.pack(0x4243524C, 1, kind, operation, len(payload), run) + payload)
    sys.stdout.buffer.flush()
if MODE == "silent":
    time.sleep(60)
digest = plan["digest"] if MODE != "schema" else "0" * 64
send(0, 0, 0, digest.encode() + struct.pack("<I", len(plan["operations"])))
while True:
    head = sys.stdin.buffer.read(HEADER.size)
    if len(head) != HEADER.size:
        break
    _, _, _, operation, size, run = HEADER.unpack(head)
    sys.stdin.buffer.read(size)
    if MODE == "crash":
        print("about to stop", file=sys.stderr, flush=True)
        sys.exit(3)
    if MODE == "hang":
        time.sleep(60)
    if MODE == "late":
        send(3, operation, run + 40, struct.pack("<4I", 0, 0, 0, 0) + bytes(36))
        time.sleep(60)
    send(3, operation, run, struct.pack("<4I", 3, 7, 6, 0) + b"broken")
)";

class Fixture final
{
public:
    Fixture() : mRoot(QFileInfo(mDirectory.path()).canonicalFilePath())
    {
        REQUIRE(mDirectory.isValid() == true);
    }

    [[nodiscard]] QString GetPath(const QString& name) const
    {
        return mRoot.filePath(name);
    }

    void Write(const QString& path, const QByteArray& bytes) const
    {
        REQUIRE(QDir().mkpath(QFileInfo(path).path()) == true);
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
    }

    [[nodiscard]] static QJsonObject ReadManifest()
    {
        QFile file(QStringLiteral(LUDUS_CALLBACK_FIXTURE_DIR "/generated/manifest.json"));
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    /// A published generation with the real programs.
    [[nodiscard]] QString Publish(const QString& name, const QJsonObject& manifest = ReadManifest()) const
    {
        const QString directory = GetPath(name);
        Write(directory + QStringLiteral("/manifest.json"), QJsonDocument(manifest).toJson());
        REQUIRE(QFile::copy(QStringLiteral(LUDUS_CALLBACK_FIXTURE_WORKER),
                            directory + QStringLiteral("/worker") + PROGRAM_SUFFIX) == true);
        REQUIRE(QFile::copy(QStringLiteral(LUDUS_CALLBACK_FIXTURE_REPLAY),
                            directory + QStringLiteral("/replay") + PROGRAM_SUFFIX) == true);
        return directory;
    }

    /// A published generation whose worker is a stand-in.
    [[nodiscard]] QString PublishStandIn(const QString& mode) const
    {
        const QString directory = GetPath(mode);
        Write(directory + QStringLiteral("/manifest.json"), QJsonDocument(ReadManifest()).toJson());
        const QString worker = directory + QStringLiteral("/worker");
        Write(worker, QString::fromLatin1(STAND_IN_WORKER).arg(QStringLiteral(LUDUS_TEST_PYTHON), mode).toUtf8());
        REQUIRE(QFile::setPermissions(worker, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner) == true);
        return directory;
    }

    /// A copy of the generated example project.
    [[nodiscard]] QString CopyProject() const
    {
        const QDir source(QStringLiteral(LUDUS_CALLBACK_FIXTURE_DIR "/project"));
        const QString project = GetPath(QStringLiteral("project"));
        QDirIterator iterator(source.path(), QDir::Files, QDirIterator::Subdirectories);
        while (iterator.hasNext() == true)
        {
            const QString path = iterator.next();
            const QString target = QDir(project).filePath(source.relativeFilePath(path));
            REQUIRE(QDir().mkpath(QFileInfo(target).path()) == true);
            REQUIRE(QFile::copy(path, target) == true);
            REQUIRE(QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner) == true);
        }
        return project;
    }

private:
    QTemporaryDir mDirectory;
    QDir mRoot;
};

/// Replace members of the manifest row named id in table.
[[nodiscard]] QJsonObject
ChangeRow(QJsonObject manifest, const QString& table, const QString& id, const QJsonObject& members)
{
    QJsonArray rows = manifest.value(table).toArray();
    for (qsizetype index = 0; index < rows.size(); ++index)
    {
        QJsonObject row = rows.at(index).toObject();
        if (row.value(QStringLiteral("id")).toString() == id)
        {
            for (const QString& key : members.keys())
            {
                row.insert(key, members.value(key));
            }
            rows.replace(index, row);
        }
    }
    manifest.insert(table, rows);
    return manifest;
}

/// Apply directory and wait for its outcome. The rejection text, or empty when it was accepted.
[[nodiscard]] QString ApplyAndWait(RenderCallbackPreview& inoutPreview, const QString& directory)
{
    QString reason;
    bool isFinished = false;
    const QMetaObject::Connection applied =
        QObject::connect(&inoutPreview, &RenderCallbackPreview::Applied, &inoutPreview, [&isFinished]() {
            isFinished = true;
        });
    const QMetaObject::Connection rejected = QObject::connect(&inoutPreview,
                                                              &RenderCallbackPreview::CandidateRejected,
                                                              &inoutPreview,
                                                              [&](const QString& text) {
                                                                  reason = text;
                                                                  isFinished = true;
                                                              });
    inoutPreview.Apply(directory);
    REQUIRE(QTest::qWaitFor([&isFinished]() { return isFinished; }, WAIT_MILLISECONDS) == true);
    QObject::disconnect(applied);
    QObject::disconnect(rejected);
    return reason;
}

[[nodiscard]] bool WaitUntilReady(RenderCallbackPreview& inoutPreview)
{
    return QTest::qWaitFor([&]() { return inoutPreview.GetState() == RenderCallbackPreviewState::Ready; },
                           WAIT_MILLISECONDS);
}

[[nodiscard]] bool HasTrace(const RenderCallbackPreview& preview, const QString& label)
{
    for (const ludus::editor::RenderCallbackTrace& trace : preview.GetTrace())
    {
        if (trace.Label == label)
        {
            return true;
        }
    }
    return false;
}

/// Answer the next message box with the button whose text is given, recording what the box said.
void AnswerNext(const QString& button, QString& outText, QWidget& inoutContext)
{
    QTimer* timer = new QTimer(&inoutContext);
    QObject::connect(timer, &QTimer::timeout, &inoutContext, [timer, button, &outText]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull == nullptr)
        {
            return;
        }
        timer->deleteLater();
        outText = boxOrNull->text() + QLatin1Char('\n') + boxOrNull->informativeText();
        for (QAbstractButton* choice : boxOrNull->buttons())
        {
            if (choice->text().remove(QLatin1Char('&')) == button)
            {
                choice->click();
                return;
            }
        }
        boxOrNull->reject();
    });
    timer->start(5);
}

[[nodiscard]] ludus::editor::ToolingPaths MakeTooling()
{
    ludus::editor::ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral(LUDUS_TEST_PYTHON);
    tooling.ToolingRoot = QStringLiteral(LUDUS_SOURCE_DIR);
    return tooling;
}

[[nodiscard]] QStringList ListRows(const RenderCallbackPanel& panel)
{
    QStringList rows;
    const QTreeWidget* tree = panel.findChild<QTreeWidget*>(QStringLiteral("renderCallbackTree"));
    for (int group = 0; group < tree->topLevelItemCount(); ++group)
    {
        for (int row = 0; row < tree->topLevelItem(group)->childCount(); ++row)
        {
            const QTreeWidgetItem* item = tree->topLevelItem(group)->child(row);
            rows.append(item->text(0) + QLatin1Char('=') + item->text(1));
        }
    }
    return rows;
}

[[nodiscard]] bool WaitForRow(const RenderCallbackPanel& panel, const QString& start)
{
    return QTest::qWaitFor(
        [&]() {
            for (const QString& row : ListRows(panel))
            {
                if (row.startsWith(start) == true)
                {
                    return true;
                }
            }
            return false;
        },
        WAIT_MILLISECONDS);
}

/// A shown panel with the copied example project read.
void OpenProject(RenderCallbackPanel& inoutPanel, const QString& project)
{
    inoutPanel.SetProject(project, QStringLiteral("linux-clang-development"), MakeTooling());
    inoutPanel.show();
    REQUIRE(WaitForRow(inoutPanel, QStringLiteral("meter=")) == true);
}

void Trigger(RenderCallbackPanel& inoutPanel, const char* name)
{
    QAction* action = inoutPanel.findChild<QAction*>(QString::fromLatin1(name));
    REQUIRE(action != nullptr);
    REQUIRE(action->isEnabled() == true);
    action->trigger();
}

[[nodiscard]] QPushButton& GetButton(RenderCallbackPanel& inoutPanel, const char* name)
{
    QPushButton* button = inoutPanel.findChild<QPushButton*>(QString::fromLatin1(name));
    REQUIRE(button != nullptr);
    return *button;
}
} // namespace

TEST_CASE("A callback generation describes values and leads generated lines to their owner", "[render-callbacks]")
{
    const Fixture fixture;
    QString error;
    const ludus::foundation::core::UniquePtr<RenderCallbackGeneration> generation =
        RenderCallbackGeneration::Load(fixture.Publish(QStringLiteral("one")), error);
    INFO(error.toStdString());
    REQUIRE(generation.Get() != nullptr);
    CHECK(generation->FindVariable(QStringLiteral("meter_scale")) == 2);
    CHECK(generation->FindOperation(QStringLiteral("missing")) == -1);
    const QString view = QStringLiteral("include/ludus_render/meter.hpp");
    REQUIRE(generation->FindReferenceOrNull(view, 13) != nullptr);
    CHECK(generation->FindReferenceOrNull(view, 13)->Id == QStringLiteral("meter_samples"));
    CHECK(generation->FindReferenceOrNull(view, 40)->IsOperation == true);
    CHECK(generation->FindReferenceOrNull(QStringLiteral("other.hpp"), 5) == nullptr);

    QJsonObject newer = Fixture::ReadManifest();
    newer.insert(QStringLiteral("schema"), 99);
    CHECK(RenderCallbackGeneration::Load(fixture.Publish(QStringLiteral("newer"), newer), error).Get() == nullptr);
    CHECK(error.isEmpty() == false);
    CHECK(RenderCallbackGeneration::Load(fixture.GetPath(QStringLiteral("absent")), error).Get() == nullptr);
    CHECK(error.isEmpty() == false);
}

TEST_CASE("The preview runs, traces and matches the statically registered callbacks", "[render-callbacks]")
{
    const Fixture fixture;
    RenderCallbackPreview preview;
    CHECK(preview.GetState() == RenderCallbackPreviewState::Empty);
    REQUIRE(ApplyAndWait(preview, fixture.Publish(QStringLiteral("one"))).isEmpty() == true);
    CHECK(preview.DescribeValue(QStringLiteral("meter_average")) == QStringLiteral("4.5"));
    CHECK(preview.DescribeValue(QStringLiteral("meter_samples")).startsWith(QStringLiteral("8 of 8")) == true);
    CHECK(HasTrace(preview, QStringLiteral("meter_samples mean")) == true);
    REQUIRE(preview.Run(QStringLiteral("meter")) == true);
    CHECK(preview.Run(QStringLiteral("meter")) == false);
    REQUIRE(WaitUntilReady(preview) == true);

    QSignalSpy checked(&preview, &RenderCallbackPreview::PlayerPathChecked);
    REQUIRE(preview.CheckPlayerPath() == true);
    REQUIRE(QTest::qWaitFor([&checked]() { return checked.isEmpty() == false; }, WAIT_MILLISECONDS) == true);
    INFO(checked.first().at(1).toString().toStdString());
    CHECK(checked.first().at(0).toBool() == true);
    CHECK(preview.GetState() == RenderCallbackPreviewState::Ready);
}

TEST_CASE("A new build keeps compatible values and names the ones it resets", "[render-callbacks]")
{
    const Fixture fixture;
    RenderCallbackPreview preview;
    REQUIRE(ApplyAndWait(preview, fixture.Publish(QStringLiteral("one"))).isEmpty() == true);
    QStringList kept;
    QStringList reset;
    QObject::connect(&preview,
                     &RenderCallbackPreview::Applied,
                     &preview,
                     [&](const QStringList& first, const QStringList& second) {
                         kept = first;
                         reset = second;
                     });
    REQUIRE(ApplyAndWait(preview, fixture.Publish(QStringLiteral("two"))).isEmpty() == true);
    CHECK(kept.contains(QStringLiteral("meter_samples")) == true);
    CHECK(reset.isEmpty() == true);

    // Another unit is another contract, so the previous value cannot be reinterpreted.
    const QJsonObject changed = ChangeRow(Fixture::ReadManifest(),
                                          QStringLiteral("slots"),
                                          QStringLiteral("meter_scale"),
                                          {{QStringLiteral("contract"), QStringLiteral("0123456789abcdef")},
                                           {QStringLiteral("default"), QStringLiteral("00000040")}});
    REQUIRE(ApplyAndWait(preview, fixture.Publish(QStringLiteral("three"), changed)).isEmpty() == true);
    CHECK(reset == QStringList{QStringLiteral("meter_scale")});
    CHECK(preview.DescribeValue(QStringLiteral("meter_average")) == QStringLiteral("9"));
    REQUIRE(preview.Reset() == true);
    REQUIRE(WaitUntilReady(preview) == true);
    CHECK(preview.DescribeValue(QStringLiteral("meter_average")) == QStringLiteral("9"));
}

TEST_CASE("A failing candidate keeps the accepted generation and names the next step", "[render-callbacks]")
{
#if defined(Q_OS_WIN)
    SKIP("The stand-in workers are scripts with an interpreter line.");
#else
    const Fixture fixture;
    RenderCallbackPreview preview;
    preview.SetDeadlines({ .ReadyMilliseconds = WAIT_MILLISECONDS });
    const QString accepted = fixture.Publish(QStringLiteral("one"));
    REQUIRE(ApplyAndWait(preview, accepted).isEmpty() == true);

    preview.SetDeadlines(
        { .ReadyMilliseconds = WAIT_MILLISECONDS, .EvaluationMilliseconds = SHORT_DEADLINE_MILLISECONDS });
    for (const char* mode : {"schema", "crash", "hang", "late"})
    {
        CAPTURE(mode);
        const QString reason = ApplyAndWait(preview, fixture.PublishStandIn(QString::fromLatin1(mode)));
        INFO(reason.toStdString());
        CHECK(reason.isEmpty() == false);
        CHECK(preview.GetGenerationOrNull()->GetDirectory() == accepted);
        CHECK(preview.DescribeValue(QStringLiteral("meter_average")) == QStringLiteral("4.5"));
    }
    preview.SetDeadlines({ .ReadyMilliseconds = SHORT_DEADLINE_MILLISECONDS });
    CHECK(ApplyAndWait(preview, fixture.PublishStandIn(QStringLiteral("silent"))).isEmpty() == false);
    CHECK(ApplyAndWait(preview, fixture.GetPath(QStringLiteral("absent"))).isEmpty() == false);

    // A structured failure is a result: the build is accepted and the callback shows its cause.
    preview.SetDeadlines({ .ReadyMilliseconds = WAIT_MILLISECONDS });
    REQUIRE(ApplyAndWait(preview, fixture.PublishStandIn(QStringLiteral("status"))).isEmpty() == true);
    const callbacks::Session& session = *preview.GetSessionOrNull();
    CHECK(session.GetOperationState(0) == callbacks::OperationState::Failed);
    CHECK(session.GetOperationStatus(0).Line == 7);
#endif
}

TEST_CASE("Cancel stops a running evaluation and keeps published values", "[render-callbacks]")
{
#if defined(Q_OS_WIN)
    SKIP("The stand-in workers are scripts with an interpreter line.");
#else
    const Fixture fixture;
    RenderCallbackPreview preview;
    REQUIRE(ApplyAndWait(preview, fixture.Publish(QStringLiteral("one"))).isEmpty() == true);
    QSignalSpy rejected(&preview, &RenderCallbackPreview::CandidateRejected);
    preview.Apply(fixture.PublishStandIn(QStringLiteral("hang")));
    CHECK(preview.GetState() == RenderCallbackPreviewState::Checking);
    REQUIRE(preview.Cancel() == true);
    CHECK(rejected.size() == 1);
    CHECK(preview.GetState() == RenderCallbackPreviewState::Ready);

    REQUIRE(preview.Run(QStringLiteral("meter_sampler")) == true);
    REQUIRE(preview.Cancel() == true);
    CHECK(preview.GetState() == RenderCallbackPreviewState::Ready);
    CHECK(preview.DescribeValue(QStringLiteral("meter_average")) == QStringLiteral("4.5"));
    REQUIRE(preview.Run(QStringLiteral("meter_sampler")) == true);
    REQUIRE(WaitUntilReady(preview) == true);
    CHECK(preview.DescribeValue(QStringLiteral("meter_average")) == QStringLiteral("4.5"));
#endif
}

TEST_CASE("The Logic window edits declarations through the installed tools", "[render-callbacks][panel]")
{
    const Fixture fixture;
    const QString project = fixture.CopyProject();
    RenderCallbackPanel panel;
    OpenProject(panel, project);
    // The fixture's Night configuration has no output, so the tools would reject a callback for it.
    QComboBox* target = panel.findChild<QComboBox*>(QStringLiteral("renderCallbackTarget"));
    const int choice = target->findText(QStringLiteral("slit.world.json — common, Default"));
    REQUIRE(choice >= 0);
    target->setCurrentIndex(choice);

    QSignalSpy opened(&panel, &RenderCallbackPanel::SourceRequested);
    GetButton(panel, "renderCallbackNew").click();
    QPointer<ludus::editor::RenderCallbackDialog> dialog = panel.findChild<ludus::editor::RenderCallbackDialog*>();
    REQUIRE(dialog != nullptr);
    dialog->findChild<QCheckBox*>(QStringLiteral("renderCallbackExample"))->setChecked(false);
    dialog->Submit();
    CHECK(dialog->GetError().isEmpty() == false);
    // The tools reject a taken name inside the dialog, which stays open for the repair.
    dialog->findChild<QLineEdit*>(QStringLiteral("renderCallbackId"))->setText(QStringLiteral("meter"));
    dialog->Submit();
    REQUIRE(QTest::qWaitFor([&]() { return dialog != nullptr && dialog->GetError().isEmpty() == false; },
                            WAIT_MILLISECONDS) == true);
    dialog->findChild<QCheckBox*>(QStringLiteral("renderCallbackExample"))->setChecked(true);
    dialog->findChild<QLineEdit*>(QStringLiteral("renderCallbackId"))->setText(QStringLiteral("exposure"));
    QComboBox* builds = dialog->findChild<QComboBox*>(QStringLiteral("renderCallbackBuilds"));
    REQUIRE(builds != nullptr);
    CHECK(builds->currentData().toString() == QStringLiteral("Required"));
    builds->setCurrentIndex(builds->findData(QStringLiteral("Development")));
    dialog->Submit();
    const bool isCreated = WaitForRow(panel, QStringLiteral("exposure="));
    INFO((dialog.isNull() == true ? panel.GetStatus() : dialog->GetError()).toStdString());
    REQUIRE(isCreated == true);
    CHECK(dialog.isNull() == true);
    REQUIRE(opened.isEmpty() == false);
    CHECK(opened.last().at(0).toString() == project + QStringLiteral("/render/callbacks/exposure.cpp"));
    CHECK(QFileInfo::exists(opened.last().at(0).toString()) == true);
    QFile sidecar(project + QStringLiteral("/ludus.render-scripts.json"));
    REQUIRE(sidecar.open(QIODevice::ReadOnly) == true);
    CHECK(sidecar.readAll().contains("Development") == true);

    // Removing asks first, names the change and keeps the source.
    REQUIRE(panel.SelectItem(QStringLiteral("exposure")) == true);
    QString question;
    AnswerNext(QStringLiteral("Cancel"), question, panel);
    Trigger(panel, "renderCallback.remove");
    REQUIRE(QTest::qWaitFor([&]() { return question.isEmpty() == false; }, WAIT_MILLISECONDS) == true);
    CHECK(question.contains(QStringLiteral("exposure")) == true);
    CHECK(panel.SelectItem(QStringLiteral("exposure")) == true);
    question.clear();
    AnswerNext(QStringLiteral("Remove"), question, panel);
    Trigger(panel, "renderCallback.remove");
    REQUIRE(QTest::qWaitFor([&]() { return panel.SelectItem(QStringLiteral("exposure")) == false; },
                            WAIT_MILLISECONDS) == true);
    CHECK(QFileInfo::exists(project + QStringLiteral("/render/callbacks/exposure.cpp")) == true);
}

TEST_CASE("Code-first declarations appear with their C++ owner", "[render-callbacks][panel]")
{
    const Fixture fixture;
    const QString project = fixture.CopyProject();
    const QString source = project + QStringLiteral("/render/state.cpp");
    fixture.Write(source,
                  QByteArrayLiteral("// Camera policy\n// ludus-variable-v1 "
                                    "{\"id\":\"gain\",\"namespace\":\"Camera\",\"name\":\"Gain\","
                                    "\"type\":\"Float32\",\"unit\":\"EV\",\"scope\":\"Target\",\"default\":1.0,"
                                    "\"readers\":[\"meter\"],\"writer\":null}\n"));
    RenderCallbackPanel panel;
    OpenProject(panel, project);
    panel.SubmitEdit({{QStringLiteral("action"), QStringLiteral("add-source")},
                      {QStringLiteral("source"), QStringLiteral("render/state.cpp")}});
    const bool isListed = WaitForRow(panel, QStringLiteral("gain="));
    INFO(panel.GetStatus().toStdString());
    REQUIRE(isListed == true);
    QSignalSpy opened(&panel, &RenderCallbackPanel::SourceRequested);
    REQUIRE(panel.SelectItem(QStringLiteral("gain")) == true);
    Trigger(panel, "renderCallback.open");
    REQUIRE(opened.size() == 1);
    CHECK(opened.first().at(0).toString() == source);
    CHECK(opened.first().at(1).toInt() == 2);
}

TEST_CASE("Build and Apply asks for trust once and applies, reports and repairs builds", "[render-callbacks][panel]")
{
    QSettings().remove(QStringLiteral("renderCallbacks"));
    const Fixture fixture;
    const QString project = fixture.CopyProject();
    RenderCallbackPanel panel;
    OpenProject(panel, project);
    QPushButton& build = GetButton(panel, "renderCallbackBuild");
    panel.SetBuildBlocker(QStringLiteral("busy"));
    CHECK(build.isEnabled() == false);
    panel.SetBuildBlocker({});
    REQUIRE(build.isEnabled() == true);
    int32 requests = 0;
    QObject::connect(&panel,
                     &RenderCallbackPanel::BuildRequested,
                     &panel,
                     [&requests](const ludus::editor::RenderCallbackTarget& target) {
                         ++requests;
                         CHECK(target.Path.isEmpty() == false);
                         CHECK(target.Graph.isEmpty() == false);
                     });
    QString question;
    AnswerNext(QStringLiteral("Cancel"), question, panel);
    build.click();
    CHECK(requests == 0);
    CHECK(question.contains(QStringLiteral("trust")) == true);
    AnswerNext(QStringLiteral("Trust and Build"), question, panel);
    build.click();
    CHECK(requests == 1);
    build.click();
    CHECK(requests == 2);

    panel.ShowBuildStarted();
    CHECK(build.isEnabled() == false);
    CHECK(GetButton(panel, "renderCallbackCancel").isEnabled() == true);
    ludus::editor::RenderCallbackBuildResult result;
    result.IsSuccessful = true;
    result.Build.Directory = fixture.Publish(QStringLiteral("one"));
    result.Build.IsCold = true;
    panel.ShowBuildFinished(result);
    REQUIRE(WaitForRow(panel, QStringLiteral("meter_average=4.5")) == true);
    CHECK(panel.GetEntries().isEmpty() == true);
    CHECK(panel.findChild<QTreeWidget*>(QStringLiteral("renderCallbackTrace"))->topLevelItemCount() > 0);

    // A compile error keeps the accepted values and opens at the callback's own line.
    result = {};
    result.Code = ludus::editor::ResultCode::BuildFailed;
    result.Output = project + QStringLiteral("/render/callbacks/meter.cpp:12:5: error: use of undeclared identifier "
                                             "'typo'\n");
    panel.ShowBuildFinished(result);
    REQUIRE(panel.GetEntries().size() == 1);
    CHECK(panel.GetEntries().first().File == QStringLiteral("render/callbacks/meter.cpp"));
    CHECK(panel.GetStatus().contains(QStringLiteral("last accepted build stays active")) == true);
    CHECK(WaitForRow(panel, QStringLiteral("meter_average=4.5")) == true);
    QSignalSpy opened(&panel, &RenderCallbackPanel::SourceRequested);
    QPushButton& repair = GetButton(panel, "renderCallbackRepair");
    REQUIRE(repair.isHidden() == false);
    repair.click();
    REQUIRE(opened.size() == 1);
    CHECK(opened.first().at(1).toInt() == 12);

    // Missing tools offer the setup.
    result = {};
    result.Code = ludus::editor::ResultCode::MissingTools;
    result.Message = QStringLiteral("The SDK is missing.");
    QSignalSpy setup(&panel, &RenderCallbackPanel::ProjectSetupRequested);
    panel.ShowBuildFinished(result);
    repair.click();
    CHECK(setup.size() == 1);
}

TEST_CASE("Unavailable profiles disable the native preview with a repair", "[render-callbacks][panel]")
{
    const Fixture fixture;
    const QString project = fixture.CopyProject();
    RenderCallbackPanel panel;
    panel.SetProject(project, QStringLiteral("web-release"), MakeTooling());
    panel.show();
    REQUIRE(WaitForRow(panel, QStringLiteral("meter=")) == true);
    CHECK(GetButton(panel, "renderCallbackBuild").isEnabled() == false);
    CHECK(GetButton(panel, "renderCallbackBuild").toolTip().contains(QStringLiteral("web-release")) == true);
    QSignalSpy settings(&panel, &RenderCallbackPanel::ProjectSettingsRequested);
    GetButton(panel, "renderCallbackRepair").click();
    CHECK(settings.size() == 1);
}

TEST_CASE("A generated location opens the callback, the C++ declaration or the variable row",
          "[render-callbacks][panel]")
{
    const Fixture fixture;
    const QString project = fixture.CopyProject();
    const QString generated = project + QStringLiteral("/.ludus/render-callbacks/linux-clang-development/generated/");
    const QJsonObject manifest =
        ChangeRow(Fixture::ReadManifest(),
                  QStringLiteral("slots"),
                  QStringLiteral("meter_average"),
                  {{QStringLiteral("owner"), QStringLiteral("render/state.cpp")}, {QStringLiteral("line"), 4}});
    fixture.Write(generated + QStringLiteral("manifest.json"), QJsonDocument(manifest).toJson());
    const QString view = generated + QStringLiteral("include/ludus_render/meter.hpp");
    fixture.Write(view, QByteArrayLiteral("// generated\n"));
    RenderCallbackPanel panel;
    OpenProject(panel, project);
    QSignalSpy opened(&panel, &RenderCallbackPanel::SourceRequested);
    CHECK(panel.OpenGeneratedReference(view, 37) == true);
    REQUIRE(opened.size() == 1);
    CHECK(opened.at(0).at(0).toString() == project + QStringLiteral("/render/callbacks/meter.cpp"));
    CHECK(panel.OpenGeneratedReference(view, 26) == true);
    REQUIRE(opened.size() == 2);
    CHECK(opened.at(1).at(0).toString() == project + QStringLiteral("/render/state.cpp"));
    CHECK(opened.at(1).at(1).toInt() == 4);
    CHECK(panel.OpenGeneratedReference(view, 12) == true);
    CHECK(opened.size() == 2);
    CHECK(panel.GetStatus().contains(QStringLiteral("meter_samples")) == true);
    CHECK(panel.OpenGeneratedReference(project + QStringLiteral("/render/callbacks/meter.cpp"), 3) == false);
}
