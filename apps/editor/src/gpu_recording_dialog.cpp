#include "internal/gpu_recording_dialog.h"

#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
constexpr int SOURCE_ROLE = Qt::UserRole;
constexpr int DETAILS_ROLE = Qt::UserRole + 1;
constexpr int DIGEST_ROLE = Qt::UserRole + 2;
constexpr int STATE_COLUMN = 2;
constexpr int DIALOG_WIDTH_CHARACTERS = 114;
constexpr int DIALOG_HEIGHT_LINES = 34;
constexpr qint64 MAX_TRACE_BYTES = 64 * 1024 * 1024;

void SetSource(QTreeWidgetItem& inoutItem, const QJsonObject& source, const QString& details)
{
    const QString path = source.value(QStringLiteral("path")).toString();
    const QString digest = source.value(QStringLiteral("sha256")).toString();
    inoutItem.setData(0, SOURCE_ROLE, path);
    inoutItem.setData(0, DIGEST_ROLE, digest);
    inoutItem.setData(0,
                      DETAILS_ROLE,
                      details + (digest.isEmpty() == true
                                     ? QStringLiteral("\nSource unavailable. Rebuild and record with source metadata.")
                                     : QStringLiteral("\n%1\nSHA-256 %2").arg(path, digest)));
}

void AddMember(QTreeWidgetItem& inoutParent, const QString& operation, const QJsonObject& context)
{
    const QJsonObject source = context.value(QStringLiteral("contexts")).toObject().value(operation).toObject();
    QTreeWidgetItem* member =
        new QTreeWidgetItem(&inoutParent, {operation, QString(), QStringLiteral("Plan operation")});
    const QString details = QStringLiteral("%1\nGraph configuration  %2\nShader manifest  %3")
                                .arg(operation,
                                     source.value(QStringLiteral("configuration")).toString(),
                                     context.value(QStringLiteral("manifest")).toString());
    SetSource(*member, source, details);
    for (const QJsonValue& value : source.value(QStringLiteral("stages")).toArray())
    {
        const QJsonObject stage = value.toObject();
        const QString label = QStringLiteral("%1  ·  %2")
                                  .arg(stage.value(QStringLiteral("stage")).toString(),
                                       stage.value(QStringLiteral("program")).toString());
        const QString profile = stage.value(QStringLiteral("profile")).toString();
        QTreeWidgetItem* shader = new QTreeWidgetItem(member, {label, QString(), profile});
        SetSource(*shader,
                  stage,
                  details +
                      QStringLiteral("\n%1  ·  %2  ·  %3\nCooked binding only. Use frame capture to check execution.")
                          .arg(label, profile, stage.value(QStringLiteral("function")).toString()));
    }
}

QString DescribeScope(const RecordedScope& scope)
{
    if (scope.Problem.isEmpty() == false)
    {
        return QStringLiteral("Unmapped scope");
    }
    if (scope.Members.isEmpty() == true)
    {
        return QStringLiteral("Plan unavailable");
    }
    if (scope.Nanoseconds < 0)
    {
        return QStringLiteral("Missing timing");
    }
    return scope.LogicalCount > 1 ? QStringLiteral("Group only") : QStringLiteral("Measured");
}
} // namespace

GpuRecordingDialog::GpuRecordingDialog(QWidget* parentOrNull)
    : QDialog(parentOrNull), mFrame(new QComboBox(this)), mScopes(new QTreeWidget(this)),
      mDetails(new QPlainTextEdit(this)), mMessage(new QLabel(this)),
      mSource(new QPushButton(QStringLiteral("Verify source…"), this)),
      mCapture(new QPushButton(QStringLiteral("Frame capture controls"), this))
{
    setObjectName(QStringLiteral("gpuRecording"));
    setWindowTitle(QStringLiteral("Recorded GPU costs"));
    resize(fontMetrics().averageCharWidth() * DIALOG_WIDTH_CHARACTERS,
           fontMetrics().lineSpacing() * DIALOG_HEIGHT_LINES);
    QVBoxLayout* layout = new QVBoxLayout(this);
    QHBoxLayout* toolbar = new QHBoxLayout;
    QPushButton* open = new QPushButton(QStringLiteral("Open trace…"), this);
    mFrame->setAccessibleName(QStringLiteral("Recorded device and frame"));
    mFrame->setObjectName(QStringLiteral("recordedFrame"));
    mFrame->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    toolbar->addWidget(open);
    toolbar->addWidget(mFrame, 1);
    mCapture->setObjectName(QStringLiteral("recordedCaptureControls"));
    toolbar->addWidget(mCapture);
    layout->addLayout(toolbar);
    mMessage->setText(QStringLiteral("Open a saved Editor GPU or Both recording to inspect its World graph."));
    mMessage->setObjectName(QStringLiteral("recordedStatus"));
    mMessage->setTextFormat(Qt::PlainText);
    mMessage->setWordWrap(true);
    layout->addWidget(mMessage);
    QSplitter* splitter = new QSplitter(Qt::Vertical, this);
    mScopes->setObjectName(QStringLiteral("recordedScopes"));
    mScopes->setAccessibleName(QStringLiteral("Recorded GPU scopes and cooked sources"));
    mScopes->setHeaderLabels(
        {QStringLiteral("Scope / operation / stage"), QStringLiteral("GPU (ns)"), QStringLiteral("Evidence")});
    mScopes->header()->setStretchLastSection(false);
    mScopes->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    mScopes->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    mScopes->header()->setSectionResizeMode(STATE_COLUMN, QHeaderView::ResizeToContents);
    mScopes->setAlternatingRowColors(true);
    mDetails->setObjectName(QStringLiteral("recordedDetails"));
    mDetails->setAccessibleName(QStringLiteral("Recorded source and identity"));
    mDetails->setReadOnly(true);
    splitter->addWidget(mScopes);
    splitter->addWidget(mDetails);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);
    QHBoxLayout* footer = new QHBoxLayout;
    QLabel* help = new QLabel(QStringLiteral("One duration per physical pass. CPU preparation is separate in Perfetto. "
                                             "Expand a row to inspect its cooked bindings."),
                              this);
    help->setWordWrap(true);
    footer->addWidget(help, 1);
    mSource->setEnabled(false);
    footer->addWidget(mSource);
    layout->addLayout(footer);
    for (QPushButton* button : {open, mCapture, mSource})
    {
        button->setAutoDefault(false);
    }
    connect(open, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(this,
                                                          QStringLiteral("Open GPU recording"),
                                                          mDirectory,
                                                          QStringLiteral("Perfetto JSON (*.json)"));
        if (path.isEmpty() == false)
        {
            Load(path);
        }
    });
    connect(mFrame, &QComboBox::currentIndexChanged, this, &GpuRecordingDialog::showFrame);
    connect(mScopes, &QTreeWidget::currentItemChanged, this, &GpuRecordingDialog::showSelection);
    connect(mSource, &QPushButton::clicked, this, [this]() {
        const QString file = mScopes->currentItem()->data(0, SOURCE_ROLE).toString();
        const QString path =
            QFileDialog::getOpenFileName(this, QStringLiteral("Locate recorded source %1").arg(file), mDirectory);
        if (path.isEmpty() == false)
        {
            RevealSource(path);
        }
    });
}

QPushButton* GpuRecordingDialog::GetCaptureButton() const noexcept
{
    return mCapture;
}

void GpuRecordingDialog::Load(const QString& path)
{
    QFile file(path);
    if (QFileInfo(path).isFile() == false || file.open(QIODevice::ReadOnly) == false || file.size() > MAX_TRACE_BYTES)
    {
        mMessage->setText(
            QStringLiteral("Choose a readable Editor trace up to 64 MiB. Record a shorter interval if needed."));
        return;
    }
    const QByteArray bytes = file.read(MAX_TRACE_BYTES + 1);
    const QJsonObject trace = QJsonDocument::fromJson(bytes).object();
    if (bytes.size() > MAX_TRACE_BYTES || file.error() != QFileDevice::NoError ||
        trace.value(QStringLiteral("traceEvents")).isArray() == false)
    {
        mMessage->setText(QStringLiteral("Invalid trace. Open an original Editor Perfetto JSON export."));
        return;
    }
    mDirectory = QFileInfo(path).absolutePath();
    setWindowTitle(QStringLiteral("Recorded GPU costs — %1").arg(QFileInfo(path).fileName()));
    mFrames = ReadRecordedFrames(trace);
    const QSignalBlocker blocker(mFrame);
    mFrame->clear();
    constexpr qsizetype SHORT_ID_LENGTH = 12;
    int firstMeasured = -1;
    for (const RecordedFrame& frame : mFrames)
    {
        for (const RecordedScope& scope : frame.Scopes)
        {
            if (firstMeasured < 0 && scope.Nanoseconds >= 0)
            {
                firstMeasured = mFrame->count();
            }
        }
        mFrame->addItem(QStringLiteral("Device %1   ·   Frame %2   ·   %3")
                            .arg(frame.Device)
                            .arg(frame.Frame)
                            .arg(frame.Runtime.left(SHORT_ID_LENGTH)));
    }
    if (firstMeasured >= 0)
    {
        mFrame->setCurrentIndex(firstMeasured);
    }
    showFrame(mFrame->currentIndex());
    const QJsonObject coverage = trace.value(QStringLiteral("ludusGpuTiming")).toObject();
    if (mFrames.isEmpty() == true && coverage.value(QStringLiteral("gpuRequested")).toBool() == true &&
        coverage.value(QStringLiteral("passTimingSupported")).toBool(true) == false)
    {
        mMessage->setText(
            QStringLiteral("Pass timing unsupported on this device. Try a device with timestamp queries."));
    }
    mScopes->setFocus();
}

void GpuRecordingDialog::showFrame(int index)
{
    mScopes->clear();
    mDetails->clear();
    mSource->setEnabled(false);
    if (index < 0)
    {
        mMessage->setText(
            QStringLiteral("No World pass data. Record GPU or Both while navigating a World with a cooked graph."));
        return;
    }
    const RecordedFrame& frame = mFrames.at(index);
    mMessage->setText(frame.Problem.isEmpty() == true
                          ? QStringLiteral("Pinned recording  ·  %1  ·  Live edits do not change this view.")
                                .arg(frame.Context.value(QStringLiteral("configuration")).toString())
                          : frame.Problem);
    for (const RecordedScope& scope : frame.Scopes)
    {
        const QString duration = scope.Nanoseconds < 0 ? QStringLiteral("—") : QString::number(scope.Nanoseconds);
        const QString indexText = scope.PassIndex < 0 ? QStringLiteral("—") : QString::number(scope.PassIndex);
        const QString name = QStringLiteral("%1.%2   %3").arg(scope.Identity).arg(indexText, scope.Name);
        QTreeWidgetItem* item = new QTreeWidgetItem(mScopes, {name, duration, DescribeScope(scope)});
        item->setData(0,
                      DETAILS_ROLE,
                      QStringLiteral("%1\n%2\nLogical operations  %3")
                          .arg(name, scope.Problem.isEmpty() == true ? DescribeScope(scope) : scope.Problem)
                          .arg(scope.LogicalCount));
        for (const QString& operation : scope.Members)
        {
            AddMember(*item, operation, frame.Context);
        }
        item->setExpanded(true);
    }
    for (const QJsonValue& omitted : frame.Context.value(QStringLiteral("omitted")).toArray())
    {
        QTreeWidgetItem* item =
            new QTreeWidgetItem(mScopes, {omitted.toString(), QStringLiteral("—"), QStringLiteral("Culled")});
        item->setData(0,
                      DETAILS_ROLE,
                      omitted.toString() + QStringLiteral(" was omitted from this plan. No GPU time is attributed."));
    }
    mScopes->setCurrentItem(mScopes->topLevelItem(0));
}

void GpuRecordingDialog::showSelection()
{
    const QTreeWidgetItem* itemOrNull = mScopes->currentItem();
    if (itemOrNull == nullptr || mFrame->currentIndex() < 0)
    {
        return;
    }
    mSource->setEnabled(itemOrNull->data(0, DIGEST_ROLE).toString().isEmpty() == false);
    mDetails->setPlainText(itemOrNull->data(0, DETAILS_ROLE).toString() +
                           QStringLiteral("\nRuntime  %1").arg(mFrames.at(mFrame->currentIndex()).Runtime));
}

void GpuRecordingDialog::RevealSource(const QString& path)
{
    if (mSource->isEnabled() == false)
    {
        return;
    }
    showSelection();
    QString text;
    if (ReadRecordedSource(path, mScopes->currentItem()->data(0, DIGEST_ROLE).toString(), text) == false)
    {
        mDetails->appendPlainText(QStringLiteral(
            "Stale or unreadable source. Locate the original file from the recorded build (up to 2 MiB)."));
        return;
    }
    mDirectory = QFileInfo(path).absolutePath();
    mDetails->appendPlainText(QStringLiteral("Verified source  ·  Read only\n\n") + text);
    mDetails->moveCursor(QTextCursor::Start);
    mDetails->setFocus();
}
} // namespace ludus::editor
