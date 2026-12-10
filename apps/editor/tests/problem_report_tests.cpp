#include "internal/problem_report_dialog.h"
#include "internal/tool_process.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QByteArray>
#include <QByteArrayView>
#include <QCheckBox>
#include <QColor>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QHostAddress>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMetaObject>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalSpy>
#include <QSize>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

using namespace ludus::editor;

namespace
{
constexpr int TEST_WAIT_MILLISECONDS = 30'000;
constexpr int ADAPTER_WAIT_MILLISECONDS = 20'000;
constexpr int LOST_REPLY_MILLISECONDS = 8000;
constexpr int POLL_MILLISECONDS = 10;

template <class Predicate>
bool WaitFor(Predicate predicate)
{
    QElapsedTimer timer;
    timer.start();
    while (predicate() == false && timer.elapsed() < TEST_WAIT_MILLISECONDS)
    {
        QTest::qWait(POLL_MILLISECONDS);
    }
    return predicate();
}

template <class Widget>
Widget& FindWidget(const QWidget& parent, const QString& name)
{
    Widget* widgetOrNull = parent.findChild<Widget*>(name);
    REQUIRE(widgetOrNull != nullptr);
    return *widgetOrNull;
}

void Click(const QDialog& dialog, const QString& name)
{
    QPushButton& button = FindWidget<QPushButton>(dialog, name);
    REQUIRE(button.isVisible());
    REQUIRE(button.isEnabled());
    button.click();
}

void FillDraft(const QDialog& dialog)
{
    FindWidget<QPlainTextEdit>(dialog, QStringLiteral("reportDescription"))
        .setPlainText(QStringLiteral("Build Game should compile the selected target."));
    FindWidget<QPlainTextEdit>(dialog, QStringLiteral("reportSteps"))
        .setPlainText(QStringLiteral("1. Build with the original source: succeeds.\n"
                                     "2. Add INVALID_TOKEN to main.cpp and build: rejected.\n"
                                     "3. Remove only INVALID_TOKEN. Build Game succeeds."));
}

QJsonObject ReadPreview(const QDialog& dialog)
{
    const QPlainTextEdit& preview = FindWidget<QPlainTextEdit>(dialog, QStringLiteral("reportPreview"));
    return QJsonDocument::fromJson(preview.toPlainText().toUtf8()).object();
}

QString ReadStatus(const QDialog& dialog)
{
    return FindWidget<QLabel>(dialog, QStringLiteral("reportStatus")).text();
}

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
}

void ChooseFile(const QDialog& dialog, const QString& button, const QString& path)
{
    bool wasShown = false;
    QTimer::singleShot(0, &dialog, [&]() {
        QFileDialog* pickerOrNull = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        if (pickerOrNull != nullptr)
        {
            wasShown = true;
            pickerOrNull->selectFile(path);
            QMetaObject::invokeMethod(pickerOrNull, "accept", Qt::DirectConnection);
        }
    });
    Click(dialog, button);
    REQUIRE(wasShown);
}

QByteArray SaveBundle(const QDialog& dialog, const QString& path)
{
    ChooseFile(dialog, QStringLiteral("confirmReport"), path);
    REQUIRE(ReadStatus(dialog).contains(QStringLiteral("sent nothing")));
    return ReadFile(path);
}

QJsonObject CheckPayload(const QByteArray& bytes, const QJsonObject& preview, const QByteArray& expectedAttachment = {})
{
    QJsonObject payload = QJsonDocument::fromJson(bytes).object();
    REQUIRE(payload.isEmpty() == false);
    const QJsonArray attachments = payload.value(QStringLiteral("attachments")).toArray();
    const QJsonArray reviewed = preview.value(QStringLiteral("attachments")).toArray();
    CHECK(attachments.size() == reviewed.size());
    if (expectedAttachment.isEmpty() == false)
    {
        REQUIRE(attachments.size() == 1);
        QJsonObject attachment = attachments.at(0).toObject();
        CHECK(QByteArray::fromBase64(attachment.take(QStringLiteral("content_base64")).toString().toLatin1()) ==
              expectedAttachment);
        CHECK(attachment.value(QStringLiteral("sha256")).toString().toLatin1() ==
              QCryptographicHash::hash(expectedAttachment, QCryptographicHash::Sha256).toHex());
        CHECK(attachment == reviewed.at(0).toObject());
    }
    else
    {
        CHECK(attachments.isEmpty());
    }
    payload.insert(QStringLiteral("attachments"), reviewed);
    CHECK(payload == preview);
    return payload;
}

void SetActionSummary(const QDialog& dialog)
{
    FindWidget<QCheckBox>(dialog, QStringLiteral("includeActionSummary")).setChecked(true);
    FindWidget<QPlainTextEdit>(dialog, QStringLiteral("reportActionSummary"))
        .setPlainText(QStringLiteral("1. Build Game — accepted\n2. Build Game — rejected\n3. Build Game — accepted"));
}

void RunBuild(const QTemporaryDir& directory, const QString& adapter, ludus::foundation::uint64 job)
{
    ToolProcess tool;
    QSignalSpy finished(&tool, &ToolProcess::Finished);
    ToolLaunch launch;
    launch.PythonPath = QStringLiteral(LUDUS_REPORT_TEST_PYTHON);
    launch.AdapterPath = adapter;
    launch.ToolingRoot = directory.path();
    launch.ProjectPath = directory.filePath(QStringLiteral("main.cpp"));
    launch.Operation = ToolOperation::Build;
    launch.Job = job;
    REQUIRE(tool.Start(launch));
    REQUIRE(finished.wait(ADAPTER_WAIT_MILLISECONDS));
}

enum class IntakeOutcome
{
    Confirm,
    Refuse,
    LoseAcknowledgement,
    Redirect,
};

class TestIntake
{
public:
    explicit TestIntake(IntakeOutcome outcome) : mOutcome(outcome)
    {
        REQUIRE(mServer.listen(QHostAddress::LocalHost));
        QObject::connect(&mServer, &QTcpServer::newConnection, &mServer, [this]() {
            QTcpSocket* socketOrNull = mServer.nextPendingConnection();
            if (socketOrNull != nullptr)
            {
                QObject::connect(socketOrNull, &QTcpSocket::readyRead, socketOrNull, [this, socketOrNull]() {
                    readRequest(*socketOrNull);
                });
                readRequest(*socketOrNull);
            }
        });
    }

    QUrl GetEndpoint() const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1/private-incidents").arg(mServer.serverPort()));
    }

    QByteArray Request;
    int RequestCount = 0;
    int ReceiptCount = 0;

private:
    void readRequest(QTcpSocket& inoutSocket)
    {
        mPending += inoutSocket.readAll();
        const qsizetype delimiter = mPending.indexOf("\r\n\r\n");
        if (delimiter < 0)
        {
            return;
        }
        const QByteArray headers = mPending.left(delimiter).toLower();
        constexpr QByteArrayView CONTENT_LENGTH("content-length:");
        const qsizetype start = headers.indexOf(CONTENT_LENGTH);
        if (start < 0)
        {
            return;
        }
        const qsizetype length = headers.mid(start + CONTENT_LENGTH.size()).split('\n').first().trimmed().toLongLong();
        const qsizetype bodyStart = delimiter + QByteArrayView("\r\n\r\n").size();
        if (length <= 0 || mPending.size() - bodyStart < length)
        {
            return;
        }
        Request = mPending.mid(bodyStart, length);
        mPending.clear();
        ++RequestCount;
        if (mOutcome == IntakeOutcome::Redirect)
        {
            inoutSocket.write("HTTP/1.1 307 Temporary Redirect\r\nLocation: /other-recipient\r\n"
                              "Content-Length: 0\r\nConnection: close\r\n\r\n");
            inoutSocket.disconnectFromHost();
            return;
        }
        const bool isAccepted = mOutcome != IntakeOutcome::Refuse;
        if (isAccepted == true)
        {
            ++ReceiptCount;
        }
        if (mOutcome == IntakeOutcome::LoseAcknowledgement)
        {
            return; // The payload is committed; the intake stays silent until the Editor deadline.
        }
        const QJsonObject request = QJsonDocument::fromJson(Request).object();
        const QJsonObject receipt{{QStringLiteral("report_id"), request.value(QStringLiteral("report_id"))},
                                  {QStringLiteral("accepted"), isAccepted}};
        const QByteArray body = QJsonDocument(receipt).toJson(QJsonDocument::Compact);
        const QByteArray status = isAccepted == true ? QByteArrayLiteral("200 OK") : QByteArrayLiteral("403 Forbidden");
        inoutSocket.write(
            QByteArrayLiteral("HTTP/1.1 ") + status +
            QByteArrayLiteral("\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: ") +
            QByteArray::number(body.size()) + QByteArrayLiteral("\r\n\r\n") + body);
        inoutSocket.disconnectFromHost();
    }

    QTcpServer mServer;
    QByteArray mPending;
    IntakeOutcome mOutcome;
};
} // namespace

TEST_CASE("A successful Build Game retry preserves the first rejected attempt in the reviewed bundle")
{
    const QTemporaryDir directory;
    const QString adapter = directory.filePath(QStringLiteral("fixture.py"));
    const QString input = directory.filePath(QStringLiteral("main.cpp"));
    WriteFile(adapter,
              "import json, sys\n"
              "print(json.dumps(dict(protocol=1, type='ready')), flush=True)\n"
              "request = json.loads(sys.stdin.readline())\n"
              "with open(request['project'], encoding='utf-8') as source:\n"
              "    failed = 'INVALID_TOKEN' in source.read()\n"
              "print(json.dumps(dict(protocol=1, type='result', job=request['job'], "
              "outcome='failed' if failed else 'success', code='BuildFailed' if failed else 'Ok', "
              "message='private /path and project marker', cleanup_confirmed=True)), flush=True)\n");
    WriteFile(input, "int main() {}\n");
    RunBuild(directory, adapter, 1);
    WriteFile(input, "INVALID_TOKEN\nint main() {}\n");
    RunBuild(directory, adapter, 2);
    WriteFile(input, "int main() {}\n");
    RunBuild(directory, adapter, 3);
    REQUIRE(GetLastToolFailure().Attempt == 2);

    QWidget parent;
    QDialog& dialog = MakeProblemReportDialog(parent, {}, TEST_WAIT_MILLISECONDS);
    dialog.show();
    FillDraft(dialog);
    SetActionSummary(dialog);
    Click(dialog, QStringLiteral("confirmReport"));
    const QJsonObject reviewed = ReadPreview(dialog);
    const QJsonObject diagnostics = reviewed.value(QStringLiteral("diagnostics")).toObject();
    const QJsonObject failure = diagnostics.value(QStringLiteral("last_failed_tool_attempt")).toObject();
    CHECK(failure.value(QStringLiteral("operation")).toString() == QStringLiteral("build"));
    CHECK(failure.value(QStringLiteral("attempt")).toString() == QStringLiteral("2"));
    CHECK(failure.value(QStringLiteral("phase")).toString() == QStringLiteral("failed"));
    CHECK(
        diagnostics.value(QStringLiteral("build")).toObject().value(QStringLiteral("revision")).toString().isEmpty() ==
        false);
    CHECK(diagnostics.value(QStringLiteral("platform")).toObject().value(QStringLiteral("os")).toString().isEmpty() ==
          false);
    const QByteArray withSummary = SaveBundle(dialog, directory.filePath(QStringLiteral("with-summary.json")));
    (void)CheckPayload(withSummary, reviewed);
    CHECK_FALSE(withSummary.contains("project marker"));
    CHECK_FALSE(withSummary.contains("content_base64"));

    QDialog& comparison = MakeProblemReportDialog(parent, {}, TEST_WAIT_MILLISECONDS);
    comparison.show();
    FillDraft(comparison);
    SetActionSummary(comparison);
    FindWidget<QCheckBox>(comparison, QStringLiteral("includeActionSummary")).setChecked(false);
    Click(comparison, QStringLiteral("confirmReport"));
    const QJsonObject withoutSummary = ReadPreview(comparison);
    CHECK(withoutSummary.value(QStringLiteral("reproduction_steps")) ==
          reviewed.value(QStringLiteral("reproduction_steps")));
    CHECK_FALSE(withoutSummary.contains(QStringLiteral("action_summary")));
    (void)CheckPayload(SaveBundle(comparison, directory.filePath(QStringLiteral("steps-only.json"))), withoutSummary);
}

TEST_CASE("Explicit submission distinguishes confirmed, refused, and lost receipts")
{
    const QTemporaryDir directory;
    const QString logPath = directory.filePath(QStringLiteral("ticket.log"));
    const QByteArray log("synthetic log marker\n");
    WriteFile(logPath, log);
    constexpr ludus::foundation::usize OUTCOME_COUNT = 4;
    const ludus::foundation::StaticArray<IntakeOutcome, OUTCOME_COUNT> outcomes{IntakeOutcome::Confirm,
                                                                                IntakeOutcome::Refuse,
                                                                                IntakeOutcome::LoseAcknowledgement,
                                                                                IntakeOutcome::Redirect};
    for (const IntakeOutcome outcome : outcomes)
    {
        CAPTURE(static_cast<int>(outcome));
        TestIntake intake(outcome);
        QWidget parent;
        const int deadline =
            outcome == IntakeOutcome::LoseAcknowledgement ? LOST_REPLY_MILLISECONDS : TEST_WAIT_MILLISECONDS;
        QDialog& dialog = MakeProblemReportDialog(parent, intake.GetEndpoint(), deadline);
        dialog.show();
        FillDraft(dialog);
        ChooseFile(dialog, QStringLiteral("chooseLog"), logPath);
        Click(dialog, QStringLiteral("confirmReport"));
        const QJsonObject reviewed = ReadPreview(dialog);
        FindWidget<QRadioButton>(dialog, QStringLiteral("privateReportDestination")).setChecked(true);
        const QLabel& destination = FindWidget<QLabel>(dialog, QStringLiteral("reportDestination"));
        CHECK(destination.text().contains(intake.GetEndpoint().toDisplayString()));
        Click(dialog, QStringLiteral("confirmReport"));
        REQUIRE(WaitFor([&]() { return ReadStatus(dialog).contains(QStringLiteral("Waiting")) == false; }));
        INFO(ReadStatus(dialog).toStdString());
        REQUIRE(intake.RequestCount == 1);
        (void)CheckPayload(intake.Request, reviewed, log);

        if (outcome == IntakeOutcome::Confirm)
        {
            CHECK(intake.ReceiptCount == 1);
            CHECK(ReadStatus(dialog).contains(QStringLiteral("confirmed receipt")));
            continue;
        }
        const bool wasStored = outcome == IntakeOutcome::LoseAcknowledgement;
        CHECK(intake.ReceiptCount == (wasStored == true ? 1 : 0));
        CHECK(ReadStatus(dialog).contains(outcome == IntakeOutcome::Refuse ? QStringLiteral("declined")
                                                                           : QStringLiteral("unconfirmed")));
        CHECK(FindWidget<QRadioButton>(dialog, QStringLiteral("localReportDestination")).isChecked());
        CHECK(destination.text().contains(QStringLiteral("sends nothing")));
        CHECK(ReadPreview(dialog) == reviewed);
        const QString output = directory.filePath(QStringLiteral("fallback-%1.json").arg(static_cast<int>(outcome)));
        CHECK(SaveBundle(dialog, output) == intake.Request);
        QCoreApplication::processEvents();
        CHECK(intake.RequestCount == 1);
    }
}

TEST_CASE("Reviewing a same-name replacement or excluding a screenshot controls the exact exported bytes")
{
    const QTemporaryDir directory;
    REQUIRE(QDir(directory.path()).mkpath(QStringLiteral("crop")));
    const QString screenshotPath = directory.filePath(QStringLiteral("evidence.png"));
    const QString croppedPath = directory.filePath(QStringLiteral("crop/evidence.png"));
    const QString logPath = directory.filePath(QStringLiteral("excluded.log"));
    QImage screenshot(1024, 768, QImage::Format_RGB32);
    screenshot.fill(QColor(QStringLiteral("#243448")));
    {
        QPainter painter(&screenshot);
        painter.setPen(Qt::white);
        painter.drawRect(24, 24, 240, 120);
        painter.drawText(40, 70, QStringLiteral("BUILD-042"));
        painter.drawText(600, 500, QStringLiteral("SECOND REPORTER"));
    }
    screenshot.setText(QStringLiteral("marker"), QStringLiteral("original image"));
    REQUIRE(screenshot.save(screenshotPath));
    QImage crop = screenshot.copy(0, 0, 280, 180);
    crop.setText(QStringLiteral("marker"), QStringLiteral("cropped replacement"));
    REQUIRE(crop.save(croppedPath));
    WriteFile(logPath, "EXCLUDED_LOG_MARKER");

    QWidget parent;
    for (const bool shouldReplace : {false, true})
    {
        TestIntake intake(IntakeOutcome::Confirm);
        QDialog& dialog = MakeProblemReportDialog(parent, intake.GetEndpoint(), TEST_WAIT_MILLISECONDS);
        dialog.show();
        FillDraft(dialog);
        ChooseFile(dialog, QStringLiteral("chooseScreenshot"), screenshotPath);
        ChooseFile(dialog, QStringLiteral("chooseLog"), logPath);
        Click(dialog, QStringLiteral("confirmReport"));
        REQUIRE(ReadPreview(dialog).value(QStringLiteral("attachments")).toArray().size() == 2);
        QSize fittedSize;
        QSize fullSize;
        QTimer::singleShot(0, &dialog, [&]() {
            QDialog* imageDialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (imageDialogOrNull == nullptr)
            {
                return;
            }
            const QLabel* imageOrNull = imageDialogOrNull->findChild<QLabel*>(QStringLiteral("reviewedScreenshot"));
            QCheckBox* actualSizeOrNull =
                imageDialogOrNull->findChild<QCheckBox*>(QStringLiteral("actualScreenshotSize"));
            if (imageOrNull != nullptr && actualSizeOrNull != nullptr)
            {
                fittedSize = imageOrNull->pixmap().size();
                actualSizeOrNull->setChecked(true);
                fullSize = imageOrNull->pixmap().size();
            }
            imageDialogOrNull->reject();
        });
        Click(dialog, QStringLiteral("inspectIncludedScreenshot"));
        CHECK(fittedSize.isValid());
        CHECK(fittedSize.width() < screenshot.width());
        CHECK(fullSize == screenshot.size());

        Click(dialog, QStringLiteral("editReport"));
        Click(dialog, QStringLiteral("removeScreenshot"));
        Click(dialog, QStringLiteral("removeLog"));
        if (shouldReplace == true)
        {
            ChooseFile(dialog, QStringLiteral("chooseScreenshot"), croppedPath);
        }
        Click(dialog, QStringLiteral("confirmReport"));
        const QJsonObject reviewed = ReadPreview(dialog);
        FindWidget<QRadioButton>(dialog, QStringLiteral("privateReportDestination")).setChecked(true);
        FindWidget<QRadioButton>(dialog, QStringLiteral("localReportDestination")).setChecked(true);
        const QLabel& destination = FindWidget<QLabel>(dialog, QStringLiteral("reportDestination"));
        CHECK(destination.text().contains(QStringLiteral("sends nothing")));
        CHECK_FALSE(destination.text().contains(intake.GetEndpoint().toDisplayString()));
        const QByteArray expected = shouldReplace == true ? ReadFile(croppedPath) : QByteArray();
        const QByteArray bytes = SaveBundle(dialog,
                                            directory.filePath(shouldReplace == true ? QStringLiteral("cropped.json")
                                                                                     : QStringLiteral("omitted.json")));
        (void)CheckPayload(bytes, reviewed, expected);
        CHECK_FALSE(bytes.contains(ReadFile(screenshotPath).toBase64()));
        CHECK_FALSE(bytes.contains(QByteArrayLiteral("EXCLUDED_LOG_MARKER").toBase64()));
        CHECK(intake.RequestCount == 0);
        dialog.close();

        QDialog& submit = MakeProblemReportDialog(parent, intake.GetEndpoint(), TEST_WAIT_MILLISECONDS);
        submit.show();
        FillDraft(submit);
        if (shouldReplace == true)
        {
            ChooseFile(submit, QStringLiteral("chooseScreenshot"), croppedPath);
        }
        Click(submit, QStringLiteral("confirmReport"));
        const QJsonObject outgoing = ReadPreview(submit);
        FindWidget<QRadioButton>(submit, QStringLiteral("privateReportDestination")).setChecked(true);
        Click(submit, QStringLiteral("confirmReport"));
        REQUIRE(WaitFor([&]() { return ReadStatus(submit).contains(QStringLiteral("confirmed receipt")); }));
        (void)CheckPayload(intake.Request, outgoing, expected);
        CHECK_FALSE(intake.Request.contains(ReadFile(screenshotPath).toBase64()));
    }
}

TEST_CASE("Cancelling a submission preview or the save picker leaves the draft and storage alone")
{
    TestIntake intake(IntakeOutcome::Confirm);
    QWidget parent;
    QDialog& dialog = MakeProblemReportDialog(parent, intake.GetEndpoint(), TEST_WAIT_MILLISECONDS);
    dialog.show();
    FillDraft(dialog);
    Click(dialog, QStringLiteral("confirmReport"));
    const QJsonObject reviewed = ReadPreview(dialog);
    QTimer::singleShot(0, &dialog, []() {
        QDialog* pickerOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (pickerOrNull != nullptr)
        {
            pickerOrNull->reject();
        }
    });
    Click(dialog, QStringLiteral("confirmReport"));
    CHECK(ReadPreview(dialog) == reviewed);
    CHECK(ReadStatus(dialog).isEmpty());
    FindWidget<QRadioButton>(dialog, QStringLiteral("privateReportDestination")).setChecked(true);
    dialog.reject();
    QCoreApplication::processEvents();
    CHECK(intake.RequestCount == 0);
}

TEST_CASE("An offline intake preserves the draft for an edited local handoff")
{
    const QTemporaryDir directory;
    QTcpServer unavailable;
    REQUIRE(unavailable.listen(QHostAddress::LocalHost));
    const QUrl endpoint(QStringLiteral("http://127.0.0.1:%1/private-incidents").arg(unavailable.serverPort()));
    unavailable.close();

    QWidget parent;
    QDialog& dialog = MakeProblemReportDialog(parent, endpoint, TEST_WAIT_MILLISECONDS);
    dialog.show();
    FillDraft(dialog);
    const QString log = directory.filePath(QStringLiteral("private.log"));
    WriteFile(log, QByteArrayLiteral("OFFLINE_EXCLUDED_MARKER"));
    ChooseFile(dialog, QStringLiteral("chooseLog"), log);
    Click(dialog, QStringLiteral("confirmReport"));
    const QJsonObject attempted = ReadPreview(dialog);
    FindWidget<QRadioButton>(dialog, QStringLiteral("privateReportDestination")).setChecked(true);
    Click(dialog, QStringLiteral("confirmReport"));
    REQUIRE(WaitFor([&]() { return ReadStatus(dialog).contains(QStringLiteral("unconfirmed")); }));
    CHECK(ReadPreview(dialog) == attempted);
    Click(dialog, QStringLiteral("editReport"));
    Click(dialog, QStringLiteral("removeLog"));
    Click(dialog, QStringLiteral("confirmReport"));
    const QJsonObject revised = ReadPreview(dialog);
    CHECK(revised.value(QStringLiteral("reproduction_steps")) == attempted.value(QStringLiteral("reproduction_steps")));
    CHECK(revised.value(QStringLiteral("report_id")) != attempted.value(QStringLiteral("report_id")));
    CHECK_FALSE(FindWidget<QRadioButton>(dialog, QStringLiteral("privateReportDestination")).isEnabled());
    CHECK(revised.value(QStringLiteral("attachments")).toArray().isEmpty());
    (void)CheckPayload(SaveBundle(dialog, directory.filePath(QStringLiteral("offline.json"))), revised);
}

int main(int argumentCount, char** arguments)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argumentCount, arguments);
    return Catch::Session().run(argumentCount, arguments);
}
