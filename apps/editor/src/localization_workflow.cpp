#include "internal/localization_workflow.h"

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using foundation::int32;
using foundation::int64;

constexpr int32 DIALOG_WIDTH = 980;
constexpr int32 DIALOG_HEIGHT = 720;
constexpr int64 MAX_REPORT_BYTES = 64LL * 1024 * 1024;

enum class Operation
{
    Inspect,
    Export,
    Preview,
    Import,
    SaveDraft,
    Review,
    Approve,
};

class LocalizationDialog final : public QDialog
{
public:
    LocalizationDialog(QWidget& inoutParent, const QString& projectRoot, const QString& pythonPath)
        : QDialog(&inoutParent), mProjectRoot(projectRoot), mPythonPath(pythonPath)
    {
        setWindowTitle(QStringLiteral("Localization"));
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName(QStringLiteral("localizationWorkflow"));
        QVBoxLayout* layout = new QVBoxLayout(this);
        QFormLayout* paths = new QFormLayout();
        mSource = addPath(*paths, QStringLiteral("Source catalog"), QStringLiteral("JSON (*.json)"));
        mTranslation = addPath(*paths, QStringLiteral("Translation catalog"), QStringLiteral("JSON (*.json)"));
        mExchange = addPath(*paths, QStringLiteral("XLIFF file"), QStringLiteral("XLIFF (*.xlf *.xliff)"));
        mChecker = addPath(*paths, QStringLiteral("ICU profile checker"), QStringLiteral("All files (*)"));
        layout->addLayout(paths);

        QHBoxLayout* commands = new QHBoxLayout();
        addAction(*commands, QStringLiteral("Load catalogs"), Operation::Inspect);
        addAction(*commands, QStringLiteral("Export XLIFF"), Operation::Export);
        addAction(*commands, QStringLiteral("Preview import"), Operation::Preview);
        mApply = addAction(*commands, QStringLiteral("Apply as drafts"), Operation::Import);
        layout->addLayout(commands);

        mMessages = new QListWidget();
        mMessages->setObjectName(QStringLiteral("localizationMessageKeys"));
        layout->addWidget(mMessages, 1);
        QHBoxLayout* comparison = new QHBoxLayout();
        QFormLayout* earlier = new QFormLayout();
        mPreviousSource = addText(*earlier, QStringLiteral("Exported source and context"), true);
        mPreviousTarget = addText(*earlier, QStringLiteral("Imported target"), true);
        QFormLayout* current = new QFormLayout();
        mCurrentSource = addText(*current, QStringLiteral("Current source and context"), true);
        mCurrentTarget = addText(*current, QStringLiteral("Target pattern"), false);
        comparison->addLayout(earlier, 1);
        comparison->addLayout(current, 1);
        layout->addLayout(comparison, 2);

        QHBoxLayout* review = new QHBoxLayout();
        mSaveDraft = addAction(*review, QStringLiteral("Save fresh draft"), Operation::SaveDraft);
        mMarkReviewed = addAction(*review, QStringLiteral("Mark reviewed"), Operation::Review);
        mApprove = addAction(*review, QStringLiteral("Approve"), Operation::Approve);
        layout->addLayout(review);
        mStatus = new QLabel(QStringLiteral("Choose the source and translation catalogs to begin."));
        mStatus->setTextFormat(Qt::PlainText);
        mStatus->setWordWrap(true);
        mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(mStatus);

        connect(mMessages, &QListWidget::currentRowChanged, this, &LocalizationDialog::displayMessage);
        connect(mCurrentTarget, &QPlainTextEdit::textChanged, this, &LocalizationDialog::updateActions);
        connect(&mProcess, &QProcess::readyReadStandardOutput, this, [this]() {
            mOutput += mProcess.readAllStandardOutput();
            if (mOutput.size() > MAX_REPORT_BYTES)
            {
                mOutput.clear();
                mHasOversizedReport = true;
                mProcess.kill();
            }
        });
        connect(&mProcess, &QProcess::readyReadStandardError, this, [this]() {
            mError += mProcess.readAllStandardError();
        });
        connect(&mProcess, &QProcess::finished, this, &LocalizationDialog::finish);
        connect(&mProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
            {
                mStatus->setText(QStringLiteral("Python could not start. Install Python 3.10 or newer and retry."));
                setRunning(false);
            }
        });
        resize(DIALOG_WIDTH, DIALOG_HEIGHT);
        updateActions();
    }

private:
    QLineEdit* addPath(QFormLayout& inoutForm, const QString& label, const QString& filter)
    {
        QLineEdit* path = new QLineEdit();
        path->setAccessibleName(label);
        QHBoxLayout* row = new QHBoxLayout();
        QPushButton* browse = new QPushButton(QStringLiteral("Browse…"));
        row->addWidget(path, 1);
        row->addWidget(browse);
        inoutForm.addRow(label, row);
        connect(browse, &QPushButton::clicked, this, [this, path, label, filter]() {
            const QString initial = path->text().isEmpty() == true ? mProjectRoot : path->text();
            const QString selected = QFileDialog::getOpenFileName(this, label, initial, filter);
            if (selected.isEmpty() == false)
            {
                path->setText(selected);
            }
        });
        connect(path, &QLineEdit::textChanged, this, [this]() {
            mHasPreview = false;
            mReport = {};
            mMessages->clear();
            updateActions();
        });
        return path;
    }

    QPlainTextEdit* addText(QFormLayout& inoutForm, const QString& label, bool isReadOnly)
    {
        QPlainTextEdit* text = new QPlainTextEdit();
        text->setAccessibleName(label);
        text->setReadOnly(isReadOnly);
        inoutForm.addRow(label, text);
        return text;
    }

    QPushButton* addAction(QHBoxLayout& inoutLayout, const QString& label, Operation operation)
    {
        QPushButton* button = new QPushButton(label);
        inoutLayout.addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, operation]() { run(operation); });
        return button;
    }

    void updateActions()
    {
        const QJsonObject record =
            mReport.value(QStringLiteral("messages")).toArray().at(mMessages->currentRow()).toObject();
        const QString state = record.value(QStringLiteral("review_state")).toString();
        const QString pattern =
            record.value(QStringLiteral("current_target")).toObject().value(QStringLiteral("pattern")).toString();
        const bool isSavedPattern = mCurrentTarget->toPlainText() == pattern;
        const bool hasCurrentSource = record.value(QStringLiteral("current_source")).isObject();
        mApply->setEnabled(mHasPreview == true && mHasImportableDrafts == true);
        mSaveDraft->setEnabled(
            hasCurrentSource == true &&
            (isSavedPattern == false || state == QStringLiteral("stale") || state.isEmpty() == true));
        mMarkReviewed->setEnabled(isSavedPattern == true &&
                                  (state == QStringLiteral("draft") || state == QStringLiteral("translated")));
        mApprove->setEnabled(isSavedPattern == true && state == QStringLiteral("reviewed"));
    }

    static QString describeSource(const QJsonValue& value)
    {
        if (value.isObject() == false)
        {
            return {};
        }
        const QJsonObject source = value.toObject();
        return QStringLiteral("%1\n\n%2\n\nArguments\n%3")
            .arg(source.value(QStringLiteral("pattern")).toString(),
                 source.value(QStringLiteral("context")).toString(),
                 QString::fromUtf8(QJsonDocument(source.value(QStringLiteral("arguments")).toArray()).toJson()));
    }

    void displayMessage(int32 row)
    {
        const QJsonObject record = mReport.value(QStringLiteral("messages")).toArray().at(row).toObject();
        mPreviousSource->setPlainText(describeSource(record.value(QStringLiteral("previous_source"))));
        mPreviousTarget->setPlainText(record.value(QStringLiteral("previous_target")).toString());
        mCurrentSource->setPlainText(describeSource(record.value(QStringLiteral("current_source"))));
        mCurrentTarget->setPlainText(
            record.value(QStringLiteral("current_target")).toObject().value(QStringLiteral("pattern")).toString());
        updateActions();
    }

    bool stageTool()
    {
        if (mTool.isValid() == false)
        {
            return false;
        }
        const QStringList files{QStringLiteral("localization.py"),
                                QStringLiteral("localization_corpus.py"),
                                QStringLiteral("localization_release.py"),
                                QStringLiteral("localization_xliff.py")};
        for (const QString& file : files)
        {
            const QString destination = mTool.filePath(file);
            if (QFile::exists(destination) == false &&
                QFile::copy(QStringLiteral(":/ludus/localization/") + file, destination) == false)
            {
                return false;
            }
        }
        return true;
    }

    void run(Operation operation)
    {
        if (mIsRunning == true)
        {
            return;
        }
        if (operation == Operation::Export)
        {
            const QString initial = mExchange->text().isEmpty() == true ? mProjectRoot : absolutePath(*mExchange);
            const QString destination = QFileDialog::getSaveFileName(this,
                                                                     QStringLiteral("Export XLIFF"),
                                                                     initial,
                                                                     QStringLiteral("XLIFF (*.xlf *.xliff)"));
            if (destination.isEmpty() == true)
            {
                return;
            }
            mExchange->setText(destination);
        }
        const bool isReview =
            operation == Operation::SaveDraft || operation == Operation::Review || operation == Operation::Approve;
        const bool isExchange =
            operation == Operation::Preview || operation == Operation::Import || operation == Operation::Export;
        if (mSource->text().isEmpty() == true || mTranslation->text().isEmpty() == true ||
            (operation != Operation::Inspect && mChecker->text().isEmpty() == true) ||
            (isExchange == true && mExchange->text().isEmpty() == true))
        {
            mStatus->setText(
                QStringLiteral("Choose the source, translation and required XLIFF or ICU checker files, then retry."));
            return;
        }
        const QString python =
            mPythonPath.isEmpty() == true ? QStandardPaths::findExecutable(QStringLiteral("python3")) : mPythonPath;
        if (python.isEmpty() == true || stageTool() == false)
        {
            mStatus->setText(QStringLiteral(
                "The localization tool could not start. Check Python 3.10+ and access to temporary files."));
            return;
        }
        QString command = QStringLiteral("review-list");
        if (isReview == true)
        {
            command = QStringLiteral("review-target");
        }
        else if (isExchange == true)
        {
            command = operation == Operation::Export ? QStringLiteral("xliff-export") : QStringLiteral("xliff-import");
        }
        QStringList arguments{mTool.filePath(QStringLiteral("localization.py")),
                              command,
                              QStringLiteral("--source"),
                              absolutePath(*mSource),
                              QStringLiteral("--translation"),
                              absolutePath(*mTranslation)};
        if (operation != Operation::Inspect)
        {
            arguments << QStringLiteral("--profile-checker") << absolutePath(*mChecker);
        }
        if (isExchange == true)
        {
            arguments << QStringLiteral("--exchange") << absolutePath(*mExchange);
        }
        if (isReview == true || operation == Operation::Import)
        {
            arguments << QStringLiteral("--source-token") << mReport.value(QStringLiteral("source_token")).toString()
                      << QStringLiteral("--translation-token")
                      << mReport.value(QStringLiteral("translation_token")).toString();
        }
        if (operation == Operation::Import)
        {
            arguments << QStringLiteral("--apply") << QStringLiteral("--exchange-token")
                      << mReport.value(QStringLiteral("exchange_token")).toString();
        }
        if (isReview == true)
        {
            const QJsonObject record =
                mReport.value(QStringLiteral("messages")).toArray().at(mMessages->currentRow()).toObject();
            const QString key = record.value(QStringLiteral("key")).toString();
            const QString status = operation == Operation::Review    ? QStringLiteral("reviewed")
                                   : operation == Operation::Approve ? QStringLiteral("approved")
                                                                     : QStringLiteral("draft");
            arguments << QStringLiteral("--key") << key << QStringLiteral("--status") << status;
            if (operation == Operation::SaveDraft)
            {
                QFile draft(mTool.filePath(QStringLiteral("draft.txt")));
                const QByteArray pattern = mCurrentTarget->toPlainText().toUtf8();
                if (draft.open(QIODevice::WriteOnly | QIODevice::Truncate) == false ||
                    draft.write(pattern) != pattern.size() || draft.flush() == false)
                {
                    mStatus->setText(
                        QStringLiteral("The draft could not be staged. Check access to temporary files and retry."));
                    return;
                }
                arguments << QStringLiteral("--pattern-file") << draft.fileName();
            }
        }
        mOperation = operation;
        mOutput.clear();
        mError.clear();
        mHasOversizedReport = false;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("PYTHONUTF8"), QStringLiteral("1"));
        mProcess.setProcessEnvironment(environment);
        setRunning(true);
        mStatus->setText(QStringLiteral("Checking catalog revisions…"));
        mProcess.start(python, arguments);
    }

    QString absolutePath(const QLineEdit& field) const
    {
        return QDir(mProjectRoot).absoluteFilePath(field.text());
    }

    void setRunning(bool isRunning)
    {
        mIsRunning = isRunning;
        setEnabled(isRunning == false);
    }

    void finish(int32 exitCode, QProcess::ExitStatus exitStatus)
    {
        setRunning(false);
        mOutput += mProcess.readAllStandardOutput();
        mError += mProcess.readAllStandardError();
        if (mHasOversizedReport == true || mOutput.size() > MAX_REPORT_BYTES)
        {
            mStatus->setText(
                QStringLiteral("The report exceeds the Editor limit. Split the catalog into smaller domains."));
            return;
        }
        if (exitStatus != QProcess::NormalExit || exitCode != 0)
        {
            mStatus->setText(mError.isEmpty() == true
                                 ? QStringLiteral("The tool stopped. Reload the catalogs and retry.")
                                 : QString::fromUtf8(mError).trimmed());
            return;
        }
        if (mOperation == Operation::Export)
        {
            mStatus->setText(QStringLiteral("XLIFF exported. Open it in your CAT tool."));
            return;
        }
        if (mOperation == Operation::Approve || mOperation == Operation::Review || mOperation == Operation::SaveDraft ||
            mOperation == Operation::Import)
        {
            run(mHasPreview == true ? Operation::Preview : Operation::Inspect);
            return;
        }

        const QJsonDocument document = QJsonDocument::fromJson(mOutput);
        if (document.isObject() == false)
        {
            mStatus->setText(QStringLiteral("The tool returned an unreadable report. Reload the catalogs and retry."));
            return;
        }
        mHasPreview = mOperation == Operation::Preview;
        mHasImportableDrafts = false;
        const QListWidgetItem* selectedOrNull = mMessages->currentItem();
        const QString key = selectedOrNull != nullptr ? selectedOrNull->data(Qt::UserRole).toString() : QString{};
        mReport = document.object();
        mMessages->clear();
        int32 selectedRow = 0;
        for (const QJsonValue value : mReport.value(QStringLiteral("messages")).toArray())
        {
            const QJsonObject record = value.toObject();
            const QString identity = record.value(QStringLiteral("key")).toString();
            QString outcome = record.value(QStringLiteral("outcome")).toString();
            if (outcome.isEmpty() == true)
            {
                outcome = record.value(QStringLiteral("review_state")).toString(QStringLiteral("untranslated"));
            }
            mHasImportableDrafts = mHasImportableDrafts == true || outcome == QStringLiteral("draft");
            if (outcome == QStringLiteral("source-conflict"))
            {
                outcome = QStringLiteral("source changed");
            }
            else if (outcome == QStringLiteral("translation-conflict"))
            {
                outcome = QStringLiteral("translation changed");
            }
            if (identity == key)
            {
                selectedRow = mMessages->count();
            }
            QListWidgetItem* item = new QListWidgetItem(QStringLiteral("%1  ·  %2").arg(identity, outcome), mMessages);
            item->setData(Qt::UserRole, identity);
        }
        mMessages->setCurrentRow(selectedRow);
        mStatus->setText(
            mHasPreview == true
                ? QStringLiteral(
                      "Compare the exported and current context. Applying drafts preserves conflicting records.")
                : QStringLiteral("Select a key to edit its target, review a draft or approve a reviewed translation."));
        updateActions();
    }

    QString mProjectRoot;
    QString mPythonPath;
    QTemporaryDir mTool;
    QProcess mProcess;
    QLineEdit* mSource;
    QLineEdit* mTranslation;
    QLineEdit* mExchange;
    QLineEdit* mChecker;
    QListWidget* mMessages;
    QPlainTextEdit* mPreviousSource;
    QPlainTextEdit* mPreviousTarget;
    QPlainTextEdit* mCurrentSource;
    QPlainTextEdit* mCurrentTarget;
    QPushButton* mApply;
    QPushButton* mSaveDraft;
    QPushButton* mMarkReviewed;
    QPushButton* mApprove;
    QLabel* mStatus;
    QByteArray mOutput;
    QByteArray mError;
    QJsonObject mReport;
    Operation mOperation{Operation::Inspect};
    bool mIsRunning{};
    bool mHasPreview{};
    bool mHasImportableDrafts{};
    bool mHasOversizedReport{};
};
} // namespace

void OpenLocalizationWorkflow(QWidget& inoutParent, const QString& projectRoot, const QString& pythonPath)
{
    LocalizationDialog* dialog = new LocalizationDialog(inoutParent, projectRoot, pythonPath);
    dialog->open();
}
} // namespace ludus::editor
