#include "internal/problem_report_dialog.h"

#include "internal/crash_diagnostics.h"
#include "internal/editor_file_write.h"
#include "internal/tool_process.h"
#include "ludus_editor_incident_config.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QBuffer>
#include <QByteArray>
#include <QChar>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIODevice>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSize>
#include <QStackedWidget>
#include <QString>
#include <QStringConverter>
#include <QSysInfo>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <QVariant>

namespace ludus::editor
{
namespace
{
using foundation::int32;
using foundation::int64;
using foundation::usize;

constexpr int32 REPORT_WIDTH = 760;
constexpr int32 REPORT_HEIGHT = 680;
constexpr int32 SCREENSHOT_WIDTH = 720;
constexpr int32 SCREENSHOT_HEIGHT = 480;
constexpr int64 MAX_SCREENSHOT_PIXELS = 24'000'000;
constexpr qsizetype MAX_NAME_CHARACTERS = 255;
constexpr qsizetype MAX_TEXT_BYTES = 16 * 1024;
constexpr qsizetype MAX_SCREENSHOT_BYTES = 8 * 1024 * 1024;
constexpr qsizetype MAX_LOG_BYTES = 1024 * 1024;
constexpr int64 MAX_RECEIPT_BYTES = 4096;
constexpr int32 REQUEST_DEADLINE_MILLISECONDS = 15'000;
constexpr int32 HTTP_SUCCESS_FIRST = 200;
constexpr int32 HTTP_REDIRECT_FIRST = 300;
constexpr int32 HTTP_CLIENT_ERROR_FIRST = 400;
constexpr int32 HTTP_SERVER_ERROR_FIRST = 500;
constexpr int32 REPORT_VERSION = 1;

QUrl GetApprovedIntake()
{
    const QUrl intake(QString::fromUtf8(incident_config::INTAKE_URL), QUrl::StrictMode);
    if (intake.isValid() == false || intake.scheme() != QStringLiteral("https") || intake.host().isEmpty() == true ||
        intake.authority().contains(QLatin1Char('@')) == true || intake.hasQuery() == true ||
        intake.hasFragment() == true)
    {
        return {};
    }
    return intake;
}

QJsonObject MakeDiagnostics()
{
    crash_diagnostics::CrashEvidence evidence;
    evidence.HasLocator = true;
    evidence.ProcessLocator.IsSourceModified = incident_config::IS_SOURCE_MODIFIED;
    (void)evidence.ProcessLocator.Component.TryAssign("editor");
    (void)evidence.ProcessLocator.Revision.TryAssign(incident_config::REVISION);
    (void)evidence.ProcessLocator.Flavor.TryAssign(incident_config::BUILD_FLAVOR);

    // Use the same build fields, sanitization and byte budget as crash reports.
    // No assertion storage or live log ring is read by the incident reporter.
    foundation::StaticArray<char, crash_diagnostics::MAX_MANIFEST_BYTES> manifest{};
    usize size = 0;
    QJsonObject diagnostics;
    if (crash_diagnostics::WriteManifest(evidence, {manifest.GetData(), manifest.GetSize()}, size) == true)
    {
        const QByteArray json = QByteArray::fromRawData(manifest.GetData(), static_cast<qsizetype>(size));
        diagnostics.insert(QStringLiteral("build"),
                           QJsonDocument::fromJson(json).object().value(QStringLiteral("build")));
    }
    diagnostics.insert(QStringLiteral("platform"),
                       QJsonObject{{QStringLiteral("os"), QSysInfo::kernelType()},
                                   {QStringLiteral("architecture"), QSysInfo::currentCpuArchitecture()}});
    const ToolFailure failure = GetLastToolFailure();
    if (failure.HasFailure == true)
    {
        diagnostics.insert(
            QStringLiteral("last_failed_tool_attempt"),
            QJsonObject{{QStringLiteral("operation"), QString::fromLatin1(ToolOperationName(failure.Operation))},
                        {QStringLiteral("attempt"), QString::number(static_cast<qulonglong>(failure.Attempt))},
                        {QStringLiteral("phase"), QStringLiteral("failed")}});
    }
    return diagnostics;
}

enum class AttachmentKind : foundation::uint8
{
    Screenshot,
    Log,
};

struct Attachment
{
    QString Name;
    QByteArray Bytes;
    QByteArray Sha256;
};

QImage ReadScreenshot(const QByteArray& bytes)
{
    QBuffer buffer;
    buffer.setData(bytes);
    if (buffer.open(QIODevice::ReadOnly) == false)
    {
        return {};
    }
    QImageReader reader(&buffer, QByteArrayLiteral("png"));
    const QSize size = reader.size();
    if (size.isValid() == false || static_cast<int64>(size.width()) * size.height() > MAX_SCREENSHOT_PIXELS)
    {
        return {};
    }
    return reader.read();
}

bool ReadAttachment(const QString& path, AttachmentKind kind, Attachment& outAttachment, QString& outError)
{
    const QFileInfo info(path);
    const bool isScreenshot = kind == AttachmentKind::Screenshot;
    const qsizetype limit = isScreenshot == true ? MAX_SCREENSHOT_BYTES : MAX_LOG_BYTES;
    if (info.isFile() == false || info.fileName().size() > MAX_NAME_CHARACTERS || info.size() > limit)
    {
        outError = isScreenshot == true ? QStringLiteral("Choose a PNG file up to 8 MiB with a shorter filename.")
                                        : QStringLiteral("Choose a UTF-8 log up to 1 MiB with a shorter filename.");
        return false;
    }
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open the attachment. Check its permissions or choose another file.");
        return false;
    }
    const QByteArray bytes = file.read(limit + 1);
    if (bytes.isEmpty() == true || bytes.size() > limit || file.error() != QFileDevice::NoError)
    {
        outError =
            QStringLiteral("The attachment is empty, unreadable or exceeds its size limit. Choose another file.");
        return false;
    }
    if (isScreenshot == true)
    {
        if (ReadScreenshot(bytes).isNull() == true)
        {
            outError = QStringLiteral("Choose a readable PNG screenshot of at most 24 million pixels.");
            return false;
        }
    }
    else
    {
        QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
        const QString decoded = decoder.decode(bytes);
        if (decoder.hasError() == true || decoded.contains(QChar::Null) == true)
        {
            outError = QStringLiteral("Choose a plain-text UTF-8 log.");
            return false;
        }
    }
    outAttachment = {info.fileName(), bytes, QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()};
    outError.clear();
    return true;
}

QJsonObject DescribeAttachment(const Attachment& attachment, AttachmentKind kind)
{
    return {{QStringLiteral("name"), attachment.Name},
            {QStringLiteral("media_type"),
             kind == AttachmentKind::Screenshot ? QStringLiteral("image/png")
                                                : QStringLiteral("text/plain; charset=utf-8")},
            {QStringLiteral("bytes"), attachment.Bytes.size()},
            {QStringLiteral("sha256"), QString::fromLatin1(attachment.Sha256)}};
}

QLabel* MakePlainLabel(const QString& text, QWidget& inoutParent)
{
    QLabel* label = new QLabel(text, &inoutParent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

enum class Receipt : foundation::uint8
{
    Confirmed,
    Refused,
    Unconfirmed,
};

Receipt ReadReceipt(QNetworkReply& inoutReply, const QString& reportIdentifier)
{
    if (inoutReply.isOpen() == false)
    {
        return Receipt::Unconfirmed;
    }
    const QByteArray bytes = inoutReply.read(MAX_RECEIPT_BYTES + 1);
    if (bytes.size() > MAX_RECEIPT_BYTES)
    {
        return Receipt::Unconfirmed;
    }
    const QJsonObject body = QJsonDocument::fromJson(bytes).object();
    const QJsonValue accepted = body.value(QStringLiteral("accepted"));
    if (body.value(QStringLiteral("report_id")).toString() != reportIdentifier || accepted.isBool() == false)
    {
        return Receipt::Unconfirmed;
    }
    const int32 status = inoutReply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (inoutReply.error() == QNetworkReply::NoError && status >= HTTP_SUCCESS_FIRST && status < HTTP_REDIRECT_FIRST &&
        accepted.toBool() == true)
    {
        return Receipt::Confirmed;
    }
    if (status >= HTTP_CLIENT_ERROR_FIRST && status < HTTP_SERVER_ERROR_FIRST && accepted.toBool() == false)
    {
        return Receipt::Refused;
    }
    return Receipt::Unconfirmed;
}

class ProblemReportDialog final : public QDialog
{
public:
    ProblemReportDialog(QWidget& inoutParent, const QUrl& intake, int32 timeoutMilliseconds)
        : QDialog(&inoutParent), mIntake(intake), mTimeoutMilliseconds(timeoutMilliseconds),
          mDiagnostics(MakeDiagnostics())
    {
        setWindowTitle(QStringLiteral("Report a Problem"));
        setObjectName(QStringLiteral("problemReportDialog"));
        resize(REPORT_WIDTH, REPORT_HEIGHT);
        QVBoxLayout* layout = new QVBoxLayout(this);
        mPagesOrNull = new QStackedWidget(this);
        mPagesOrNull->addWidget(makeDraftPage());
        mPagesOrNull->addWidget(makeReviewPage());
        layout->addWidget(mPagesOrNull);

        mStatusOrNull = MakePlainLabel({}, *this);
        mStatusOrNull->setObjectName(QStringLiteral("reportStatus"));
        layout->addWidget(mStatusOrNull);
        QDialogButtonBox* actions = new QDialogButtonBox(this);
        mBackOrNull = actions->addButton(QStringLiteral("Back to Draft"), QDialogButtonBox::ActionRole);
        mBackOrNull->setObjectName(QStringLiteral("editReport"));
        mConfirmOrNull = actions->addButton(QStringLiteral("Review Report"), QDialogButtonBox::ActionRole);
        mConfirmOrNull->setObjectName(QStringLiteral("confirmReport"));
        mCancelOrNull = actions->addButton(QDialogButtonBox::Cancel);
        mCancelOrNull->setDefault(true);
        connect(mConfirmOrNull, &QPushButton::clicked, this, [this]() { confirmAction(); });
        connect(mBackOrNull, &QPushButton::clicked, this, [this]() { showDraft(); });
        connect(actions, &QDialogButtonBox::rejected, this, &ProblemReportDialog::reject);
        layout->addWidget(actions);
        showDraft();
    }

    ~ProblemReportDialog() override
    {
        if (mReplyOrNull != nullptr)
        {
            mReplyOrNull->disconnect(this);
        }
    }

    void reject() override
    {
        if (mReplyOrNull != nullptr)
        {
            mStatusOrNull->setText(QStringLiteral(
                "Waiting for the private intake's reply. You can save locally if receipt is unconfirmed."));
            return;
        }
        QDialog::reject();
    }

private:
    struct AttachmentRow
    {
        Attachment Selected;
        QLabel* LabelOrNull = nullptr;
        QPushButton* ReviewOrNull = nullptr;
        QPushButton* RemoveOrNull = nullptr;
    };

    QWidget* makeDraftPage()
    {
        QWidget* page = new QWidget(mPagesOrNull);
        QVBoxLayout* layout = new QVBoxLayout(page);
        QFormLayout* fields = new QFormLayout;
        mDescriptionOrNull = makeTextField(*page,
                                           QStringLiteral("reportDescription"),
                                           QStringLiteral("Describe the problem and what you expected."));
        fields->addRow(QStringLiteral("&Description"), mDescriptionOrNull);
        mStepsOrNull = makeTextField(
            *page,
            QStringLiteral("reportSteps"),
            QStringLiteral(
                "Enter numbered steps. Include the observed result and what changed on any successful retry."));
        fields->addRow(QStringLiteral("Reproduction &steps"), mStepsOrNull);
        mIncludeSummaryOrNull = new QCheckBox(QStringLiteral("Include an optional ordered action summary"), page);
        mIncludeSummaryOrNull->setObjectName(QStringLiteral("includeActionSummary"));
        fields->addRow(mIncludeSummaryOrNull);
        mSummaryOrNull =
            makeTextField(*page,
                          QStringLiteral("reportActionSummary"),
                          QStringLiteral("List the action labels and accepted or rejected outcomes in order."));
        mSummaryOrNull->hide();
        connect(mIncludeSummaryOrNull, &QCheckBox::toggled, mSummaryOrNull, &QWidget::setVisible);
        fields->addRow(mSummaryOrNull);
        mIncludeFailureOrNull =
            new QCheckBox(QStringLiteral("Include the last failed tool attempt from this session"), page);
        mIncludeFailureOrNull->setChecked(true);
        mIncludeFailureOrNull->setVisible(mDiagnostics.contains(QStringLiteral("last_failed_tool_attempt")));
        fields->addRow(mIncludeFailureOrNull);
        layout->addLayout(fields, 1);
        layout->addWidget(MakePlainLabel(
            QStringLiteral("Optional attachments. Select only files you intend to share in this report."),
            *page));
        layout->addLayout(makeAttachmentRow(*page, mScreenshot, AttachmentKind::Screenshot));
        layout->addLayout(makeAttachmentRow(*page, mLog, AttachmentKind::Log));
        return page;
    }

    QPlainTextEdit* makeTextField(QWidget& inoutParent, const QString& name, const QString& placeholder)
    {
        QPlainTextEdit* field = new QPlainTextEdit(&inoutParent);
        field->setObjectName(name);
        field->setPlaceholderText(placeholder);
        return field;
    }

    QHBoxLayout* makeAttachmentRow(QWidget& inoutParent, AttachmentRow& inoutRow, AttachmentKind kind)
    {
        const QString label = kind == AttachmentKind::Screenshot ? QStringLiteral("Screenshot") : QStringLiteral("Log");
        QHBoxLayout* row = new QHBoxLayout;
        inoutRow.LabelOrNull = MakePlainLabel({}, inoutParent);
        row->addWidget(inoutRow.LabelOrNull, 1);
        QPushButton* choose = new QPushButton(QStringLiteral("Choose %1…").arg(label.toLower()), &inoutParent);
        choose->setObjectName(QStringLiteral("choose%1").arg(label));
        row->addWidget(choose);
        inoutRow.ReviewOrNull = new QPushButton(QStringLiteral("Inspect"), &inoutParent);
        row->addWidget(inoutRow.ReviewOrNull);
        inoutRow.RemoveOrNull = new QPushButton(QStringLiteral("Remove"), &inoutParent);
        inoutRow.RemoveOrNull->setObjectName(QStringLiteral("remove%1").arg(label));
        row->addWidget(inoutRow.RemoveOrNull);
        connect(choose, &QPushButton::clicked, this, [this, &inoutRow, kind]() { chooseAttachment(inoutRow, kind); });
        connect(inoutRow.ReviewOrNull, &QPushButton::clicked, this, [this, &inoutRow, kind]() {
            inspectAttachment(inoutRow.Selected, kind);
        });
        connect(inoutRow.RemoveOrNull, &QPushButton::clicked, this, [this, &inoutRow, kind]() {
            inoutRow.Selected = {};
            refreshAttachmentRow(inoutRow, kind);
            mStatusOrNull->clear();
        });
        refreshAttachmentRow(inoutRow, kind);
        return row;
    }

    void refreshAttachmentRow(AttachmentRow& inoutRow, AttachmentKind kind)
    {
        const bool hasSelection = inoutRow.Selected.Bytes.isEmpty() == false;
        const QString label = kind == AttachmentKind::Screenshot ? QStringLiteral("Screenshot") : QStringLiteral("Log");
        inoutRow.LabelOrNull->setText(
            QStringLiteral("%1 — %2").arg(label,
                                          hasSelection == true ? inoutRow.Selected.Name : QStringLiteral("Excluded")));
        inoutRow.ReviewOrNull->setEnabled(hasSelection);
        inoutRow.RemoveOrNull->setEnabled(hasSelection);
    }

    void chooseAttachment(AttachmentRow& inoutRow, AttachmentKind kind)
    {
        const bool isScreenshot = kind == AttachmentKind::Screenshot;
        const QString path = QFileDialog::getOpenFileName(
            this,
            isScreenshot == true ? QStringLiteral("Choose Screenshot") : QStringLiteral("Choose Log"),
            {},
            isScreenshot == true ? QStringLiteral("PNG images (*.png)") : QStringLiteral("Text files (*.log *.txt)"));
        if (path.isEmpty() == true)
        {
            return;
        }
        QString error;
        if (ReadAttachment(path, kind, inoutRow.Selected, error) == true)
        {
            refreshAttachmentRow(inoutRow, kind);
        }
        mStatusOrNull->setText(error);
    }

    void inspectAttachment(const Attachment& attachment, AttachmentKind kind)
    {
        QDialog dialog(this);
        dialog.setWindowTitle(attachment.Name);
        dialog.resize(REPORT_WIDTH, REPORT_HEIGHT);
        QVBoxLayout* layout = new QVBoxLayout(&dialog);
        if (kind == AttachmentKind::Screenshot)
        {
            QCheckBox* actualSize = new QCheckBox(QStringLiteral("Actual size (scroll to inspect)"), &dialog);
            actualSize->setObjectName(QStringLiteral("actualScreenshotSize"));
            layout->addWidget(actualSize);
            QScrollArea* scroll = new QScrollArea(&dialog);
            QLabel* image = new QLabel(scroll);
            image->setObjectName(QStringLiteral("reviewedScreenshot"));
            scroll->setWidget(image);
            scroll->setAlignment(Qt::AlignCenter);
            layout->addWidget(scroll);
            const QPixmap pixels = QPixmap::fromImage(ReadScreenshot(attachment.Bytes));
            const QPixmap fitted =
                pixels.width() > SCREENSHOT_WIDTH || pixels.height() > SCREENSHOT_HEIGHT
                    ? pixels.scaled(SCREENSHOT_WIDTH, SCREENSHOT_HEIGHT, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                    : pixels;
            image->setPixmap(fitted);
            image->adjustSize();
            connect(actualSize, &QCheckBox::toggled, image, [image, pixels, fitted](bool isActualSize) {
                image->setPixmap(isActualSize == true ? pixels : fitted);
                image->adjustSize();
            });
        }
        else
        {
            QPlainTextEdit* log = new QPlainTextEdit(&dialog);
            log->setReadOnly(true);
            log->setPlainText(QString::fromUtf8(attachment.Bytes));
            layout->addWidget(log);
        }
        QDialogButtonBox* actions = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
        connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(actions);
        dialog.exec();
    }

    QWidget* makeReviewPage()
    {
        QWidget* page = new QWidget(mPagesOrNull);
        QVBoxLayout* layout = new QVBoxLayout(page);
        mLocalOrNull = new QRadioButton(QStringLiteral("Save a local bundle"), page);
        mLocalOrNull->setObjectName(QStringLiteral("localReportDestination"));
        mPrivateOrNull = new QRadioButton(QStringLiteral("Submit to the private intake"), page);
        mPrivateOrNull->setObjectName(QStringLiteral("privateReportDestination"));
        mPrivateOrNull->setVisible(mIntake.isEmpty() == false);
        layout->addWidget(mLocalOrNull);
        layout->addWidget(mPrivateOrNull);
        mDestinationOrNull = MakePlainLabel({}, *page);
        mDestinationOrNull->setObjectName(QStringLiteral("reportDestination"));
        layout->addWidget(mDestinationOrNull);
        mPreviewOrNull = makeTextField(*page, QStringLiteral("reportPreview"), {});
        mPreviewOrNull->setReadOnly(true);
        layout->addWidget(mPreviewOrNull);
        mInspectScreenshotOrNull = new QPushButton(QStringLiteral("Inspect Included Screenshot"), page);
        mInspectLogOrNull = new QPushButton(QStringLiteral("Inspect Included Log"), page);
        mInspectScreenshotOrNull->setObjectName(QStringLiteral("inspectIncludedScreenshot"));
        layout->addWidget(mInspectScreenshotOrNull);
        layout->addWidget(mInspectLogOrNull);
        connect(mInspectScreenshotOrNull, &QPushButton::clicked, this, [this]() {
            inspectAttachment(mScreenshot.Selected, AttachmentKind::Screenshot);
        });
        connect(mInspectLogOrNull, &QPushButton::clicked, this, [this]() {
            inspectAttachment(mLog.Selected, AttachmentKind::Log);
        });
        connect(mLocalOrNull, &QRadioButton::toggled, this, [this]() { updateDestination(); });
        return page;
    }

    void showDraft()
    {
        mReviewedBytes.clear();
        mPagesOrNull->setCurrentIndex(0);
        mConfirmOrNull->setText(QStringLiteral("Review Report"));
        mBackOrNull->hide();
        showUnconfirmedDelivery();
        mDescriptionOrNull->setFocus();
    }

    // Thanks to Tovi Grossman, Justin Matejka and George Fitzmaurice,
    // "Chronicle: Capture, Exploration, and Playback of Document Workflow Histories",
    // UIST 2010. Preserve action order when the reporter opts in. The summary is
    // reporter-authored, with no background capture of editor interactions.
    // https://doi.org/10.1145/1866029.1866054
    void reviewDraft()
    {
        const QString description = mDescriptionOrNull->toPlainText();
        const QString steps = mStepsOrNull->toPlainText();
        const QString summary = mIncludeSummaryOrNull->isChecked() == true ? mSummaryOrNull->toPlainText() : QString();
        if (description.trimmed().isEmpty() == true || steps.trimmed().isEmpty() == true)
        {
            mStatusOrNull->setText(
                QStringLiteral("Enter a description and reproduction steps before reviewing the report."));
            return;
        }
        if (description.toUtf8().size() > MAX_TEXT_BYTES || steps.toUtf8().size() > MAX_TEXT_BYTES ||
            summary.toUtf8().size() > MAX_TEXT_BYTES)
        {
            mStatusOrNull->setText(QStringLiteral("Shorten each text field to at most 16 KiB of UTF-8."));
            return;
        }
        QJsonObject diagnostics = mDiagnostics;
        if (mIncludeFailureOrNull->isChecked() == false)
        {
            diagnostics.remove(QStringLiteral("last_failed_tool_attempt"));
        }
        mReportIdentifier = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QJsonObject preview{{QStringLiteral("format"), QStringLiteral("ludus.editor-incident")},
                            {QStringLiteral("version"), REPORT_VERSION},
                            {QStringLiteral("report_id"), mReportIdentifier},
                            {QStringLiteral("description"), description},
                            {QStringLiteral("reproduction_steps"), steps},
                            {QStringLiteral("diagnostics"), diagnostics}};
        if (mIncludeSummaryOrNull->isChecked() == true)
        {
            preview.insert(QStringLiteral("action_summary"), summary);
        }
        QJsonArray descriptions;
        QJsonArray attachments;
        appendAttachment(mScreenshot.Selected, AttachmentKind::Screenshot, descriptions, attachments);
        appendAttachment(mLog.Selected, AttachmentKind::Log, descriptions, attachments);
        preview.insert(QStringLiteral("attachments"), descriptions);
        QJsonObject payload = preview;
        payload.insert(QStringLiteral("attachments"), attachments);
        mReviewedBytes = QJsonDocument(payload).toJson(QJsonDocument::Indented);
        mPreviewOrNull->setPlainText(QString::fromUtf8(QJsonDocument(preview).toJson(QJsonDocument::Indented)));
        mInspectScreenshotOrNull->setVisible(mScreenshot.Selected.Bytes.isEmpty() == false);
        mInspectLogOrNull->setVisible(mLog.Selected.Bytes.isEmpty() == false);
        mLocalOrNull->setChecked(true);
        mPagesOrNull->setCurrentIndex(1);
        mBackOrNull->show();
        showUnconfirmedDelivery();
        updateDestination();
    }

    void appendAttachment(const Attachment& attachment,
                          AttachmentKind kind,
                          QJsonArray& inoutDescriptions,
                          QJsonArray& inoutAttachments)
    {
        if (attachment.Bytes.isEmpty() == true)
        {
            return;
        }
        QJsonObject object = DescribeAttachment(attachment, kind);
        inoutDescriptions.append(object);
        object.insert(QStringLiteral("content_base64"), QString::fromLatin1(attachment.Bytes.toBase64()));
        inoutAttachments.append(object);
    }

    void updateDestination()
    {
        if (mLocalOrNull->isChecked() == true)
        {
            mDestinationOrNull->setText(
                QStringLiteral("The bundle is saved to the location you choose. Saving sends nothing. "
                               "You can hand the file to a maintainer through an approved private route."));
            mConfirmOrNull->setText(QStringLiteral("Choose Save Location…"));
        }
        else
        {
            mDestinationOrNull->setText(QStringLiteral("Destination: %1\nPeople with access to this private intake can "
                                                       "inspect these fields and the selected attachments for triage.")
                                            .arg(mIntake.toDisplayString()));
            mConfirmOrNull->setText(QStringLiteral("Send Report"));
        }
    }

    void confirmAction()
    {
        if (mReviewedBytes.isEmpty() == true)
        {
            reviewDraft();
        }
        else if (mLocalOrNull->isChecked() == true)
        {
            saveLocally();
        }
        else
        {
            submit();
        }
    }

    void saveLocally()
    {
        const QString path = QFileDialog::getSaveFileName(this,
                                                          QStringLiteral("Save Problem Report"),
                                                          QStringLiteral("ludus-problem-report.json"),
                                                          QStringLiteral("JSON bundles (*.json)"));
        if (path.isEmpty() == true)
        {
            return;
        }
        QString error;
        if (WriteEditorFileAtomically(path, mReviewedBytes, error) == false)
        {
            mStatusOrNull->setText(
                QStringLiteral("Could not save the bundle. Choose a writable location. %1").arg(error));
            return;
        }
        finish(QStringLiteral("Saved to %1. Saving this file sent nothing.").arg(path));
    }

    void submit()
    {
        if (mIntake.isEmpty() == true || mReplyOrNull != nullptr || mUnconfirmedReportIdentifier.isEmpty() == false)
        {
            return;
        }
        QNetworkRequest request(mIntake);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        mReplyOrNull = mNetwork.post(request, mReviewedBytes);
        mReplyOrNull->setReadBufferSize(MAX_RECEIPT_BYTES + 1);
        mConfirmOrNull->setEnabled(false);
        mBackOrNull->setEnabled(false);
        mLocalOrNull->setEnabled(false);
        mPrivateOrNull->setEnabled(false);
        mStatusOrNull->setText(QStringLiteral("Waiting for the private intake to acknowledge the report…"));
        QTimer::singleShot(mTimeoutMilliseconds, mReplyOrNull, [reply = mReplyOrNull]() {
            if (reply->isFinished() == false)
            {
                reply->abort();
            }
        });
        connect(mReplyOrNull, &QNetworkReply::finished, this, [this]() { handleReceipt(); });
    }

    void handleReceipt()
    {
        const Receipt receipt = ReadReceipt(*mReplyOrNull, mReportIdentifier);
        mReplyOrNull->deleteLater();
        mReplyOrNull = nullptr;
        if (receipt == Receipt::Confirmed)
        {
            finish(QStringLiteral("The private intake confirmed receipt of report %1.").arg(mReportIdentifier));
            return;
        }
        mConfirmOrNull->setEnabled(true);
        mBackOrNull->setEnabled(true);
        mLocalOrNull->setEnabled(true);
        mLocalOrNull->setChecked(true);
        if (receipt == Receipt::Refused)
        {
            mPrivateOrNull->setEnabled(true);
            mStatusOrNull->setText(
                QStringLiteral("The private intake declined this report. You can save the reviewed bundle locally."));
            return;
        }
        mUnconfirmedReportIdentifier = mReportIdentifier;
        showUnconfirmedDelivery();
    }

    void showUnconfirmedDelivery()
    {
        if (mUnconfirmedReportIdentifier.isEmpty() == true)
        {
            mStatusOrNull->clear();
            return;
        }
        mStatusOrNull->setText(
            QStringLiteral("Delivery of report %1 is unconfirmed. The intake may already have received it. "
                           "Save the reviewed bundle locally and check that report ID before handing it off.")
                .arg(mUnconfirmedReportIdentifier));
    }

    void finish(const QString& message)
    {
        mStatusOrNull->setText(message);
        mConfirmOrNull->hide();
        mBackOrNull->hide();
        mLocalOrNull->setEnabled(false);
        mPrivateOrNull->setEnabled(false);
        mCancelOrNull->setText(QStringLiteral("Close"));
    }

    const QUrl mIntake;
    const int32 mTimeoutMilliseconds;
    const QJsonObject mDiagnostics;
    QNetworkAccessManager mNetwork;
    QNetworkReply* mReplyOrNull = nullptr;
    QByteArray mReviewedBytes;
    QString mReportIdentifier;
    QString mUnconfirmedReportIdentifier;
    AttachmentRow mScreenshot;
    AttachmentRow mLog;
    QStackedWidget* mPagesOrNull = nullptr;
    QPlainTextEdit* mDescriptionOrNull = nullptr;
    QPlainTextEdit* mStepsOrNull = nullptr;
    QCheckBox* mIncludeSummaryOrNull = nullptr;
    QPlainTextEdit* mSummaryOrNull = nullptr;
    QCheckBox* mIncludeFailureOrNull = nullptr;
    QRadioButton* mLocalOrNull = nullptr;
    QRadioButton* mPrivateOrNull = nullptr;
    QLabel* mDestinationOrNull = nullptr;
    QPlainTextEdit* mPreviewOrNull = nullptr;
    QPushButton* mInspectScreenshotOrNull = nullptr;
    QPushButton* mInspectLogOrNull = nullptr;
    QLabel* mStatusOrNull = nullptr;
    QPushButton* mConfirmOrNull = nullptr;
    QPushButton* mBackOrNull = nullptr;
    QPushButton* mCancelOrNull = nullptr;
};
} // namespace

QDialog& MakeProblemReportDialog(QWidget& inoutParent, const QUrl& intake, int timeoutMilliseconds)
{
    return *new ProblemReportDialog(inoutParent, intake, timeoutMilliseconds);
}

void ShowProblemReport(QWidget& inoutParent)
{
    ProblemReportDialog dialog(inoutParent, GetApprovedIntake(), REQUEST_DEADLINE_MILLISECONDS);
    dialog.exec();
}
} // namespace ludus::editor
