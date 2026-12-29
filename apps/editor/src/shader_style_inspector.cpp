#include "internal/shader_style_inspector.h"

#include <ludus/foundation/base/core.h>

#include "internal/editor_file_write.h"
#include "internal/shader_style_preview.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#if !defined(Q_OS_WASM)
#    include <QFutureWatcher>
#    include <QtConcurrentRun>
#endif

namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr int32 INITIAL_WIDTH = 1120;
constexpr int32 INITIAL_HEIGHT = 720;
constexpr int32 HISTORY_LINES = 5;
constexpr int32 EXAMPLE_FUNCTION = 0;
constexpr int32 EXAMPLE_CALL = 1;
constexpr int32 CURRENT_FILE = 2;
constexpr int32 SELECTION = 3;

QLabel* MakeLabel(const QString& text)
{
    QLabel* label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

QPlainTextEdit* MakeText(const QString& name)
{
    QPlainTextEdit* text = new QPlainTextEdit;
    text->setObjectName(name);
    text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    text->setReadOnly(true);
    text->setTabChangesFocus(true);
    text->setLineWrapMode(QPlainTextEdit::NoWrap);
    return text;
}

QString DescribeLanguage(const QString& name, bool isSlang)
{
    if (isSlang == true)
    {
        return QStringLiteral("Slang uses the clang-format adapter. Check translation warnings in Preview.");
    }
    if (name == QStringLiteral("IndentWidth") || name == QStringLiteral("ContinuationIndentWidth") ||
        name == QStringLiteral("TabWidth") || name == QStringLiteral("PPIndentWidth") ||
        name == QStringLiteral("ColumnLimit") || name == QStringLiteral("MaxEmptyLinesToKeep") ||
        name == QStringLiteral("Ludus.Wrapping.MaxAlignmentColumn") || name == QStringLiteral("ReflowComments") ||
        name == QStringLiteral("AlignTrailingComments.Kind") || name == QStringLiteral("AlignConsecutiveMacros") ||
        name == QStringLiteral("SpacesBeforeTrailingComments") ||
        name == QStringLiteral("Ludus.Comments.ReflowDocumentation") ||
        name == QStringLiteral("Ludus.Comments.AlignParameterDescriptions") ||
        name == QStringLiteral("Ludus.Comments.SeparateDocumentationSections") ||
        name.startsWith(QStringLiteral("Ludus.Overrides.")) == true)
    {
        return QStringLiteral("LUSL layout · Local overrides appear first.");
    }
    return QStringLiteral("Resolved for compatibility. The LUSL printer does not use this setting.");
}

class ShaderStyleInspector final : public QDialog
{
public:
    ShaderStyleInspector(const ShaderStyleInput& input, QWidget& inoutParent)
        : QDialog(&inoutParent), mInput(input),
          mSettingsGroup(input.IsSlang == true ? QStringLiteral("codeEditor/slang/")
                                               : QStringLiteral("codeEditor/lusl/"))
    {
        setObjectName(QStringLiteral("shaderStyleInspector"));
        setWindowTitle(QStringLiteral("Shader Formatting — %1").arg(QFileInfo(input.Paths.SourcePath).fileName()));
        resize(INITIAL_WIDTH, INITIAL_HEIGHT);
        QVBoxLayout* layout = new QVBoxLayout(this);
        QHBoxLayout* top = new QHBoxLayout;
        top->addWidget(new QLabel(QStringLiteral("Project style")));
        mBase->addItems(
            {QStringLiteral("Ludus"), QStringLiteral("InheritParentConfig"), QStringLiteral("InheritClangFormat")});
        mBase->setObjectName(QStringLiteral("styleBase"));
        mBase->setAccessibleName(QStringLiteral("Project base style"));
        top->addWidget(mBase);
        top->addWidget(mPath, 1);
        QPushButton* reload = new QPushButton(QStringLiteral("&Reload from disk"));
        top->addWidget(reload);
        layout->addLayout(top);
        QSplitter* split = new QSplitter;
        split->addWidget(makeProperties());
        split->addWidget(makePreview());
        split->setStretchFactor(0, 1);
        split->setStretchFactor(1, 1);
        layout->addWidget(split, 1);
        layout->addWidget(makePreferences());
        mStatus->setObjectName(QStringLiteral("styleStatus"));
        layout->addWidget(mStatus);
        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        buttons->addButton(mExport, QDialogButtonBox::ActionRole);
        buttons->addButton(mExpanded, QDialogButtonBox::ActionRole);
        buttons->addButton(mApply, QDialogButtonBox::ApplyRole);
        layout->addWidget(buttons);
        for (QPushButton* button : findChildren<QPushButton*>())
        {
            button->setAutoDefault(false);
        }
        mReset->setObjectName(QStringLiteral("resetStyle"));
        mOverride->setObjectName(QStringLiteral("overrideStyle"));
        reload->setObjectName(QStringLiteral("reloadStyle"));
        mExport->setObjectName(QStringLiteral("exportOverrides"));
        mExpanded->setObjectName(QStringLiteral("exportExpanded"));
        mApply->setObjectName(QStringLiteral("applyStyle"));
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(reload, &QPushButton::clicked, this, [this]() { load(); });
        connect(mApply, &QPushButton::clicked, this, [this]() { apply(); });
        connect(mExport, &QPushButton::clicked, this, [this]() { exportStyle(false); });
        connect(mExpanded, &QPushButton::clicked, this, [this]() { exportStyle(true); });
        connect(mBase, &QComboBox::activated, this, [this]() {
            stage(QStringLiteral("BasedOnStyle"), mBase->currentText());
        });
        connect(mSource, &QComboBox::currentIndexChanged, this, [this]() { schedule(); });
        connect(mDraft, &QPlainTextEdit::textChanged, this, [this]() { schedule(); });
        mQueue.setSingleShot(true);
        connect(&mQueue, &QTimer::timeout, this, [this]() { start(); });
#if !defined(Q_OS_WASM)
        connect(&mWorker, &QFutureWatcher<ShaderStylePreview>::finished, this, [this]() { publish(mWorker.result()); });
#endif
        load();
    }

private:
    QWidget* makeProperties()
    {
        QTabWidget* tabs = new QTabWidget;
        QWidget* page = new QWidget;
        QVBoxLayout* layout = new QVBoxLayout(page);
        QLineEdit* search = new QLineEdit;
        search->setObjectName(QStringLiteral("searchStyle"));
        search->setPlaceholderText(QStringLiteral("Filter properties"));
        search->setClearButtonEnabled(true);
        layout->addWidget(search);
        mTable->setObjectName(QStringLiteral("styleProperties"));
        mTable->setHeaderLabels({QStringLiteral("Property"), QStringLiteral("Effective"), QStringLiteral("Origin")});
        mTable->setRootIsDecorated(false);
        mTable->setAlternatingRowColors(true);
        mTable->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        mTable->setColumnWidth(
            0,
            mTable->fontMetrics().horizontalAdvance(QStringLiteral("Ludus.Wrapping.MaxAlignmentColumn    ")));
        mTable->setColumnWidth(1, mTable->fontMetrics().horizontalAdvance(QStringLiteral("OnePerLine        ")));
        mTable->header()->setStretchLastSection(true);
        layout->addWidget(mTable, 1);
        mHistory->setMaximumHeight(mHistory->fontMetrics().height() * HISTORY_LINES);
        mHistory->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        layout->addWidget(mHistory);
        QHBoxLayout* edit = new QHBoxLayout;
        mValue->setObjectName(QStringLiteral("styleValue"));
        mValue->setAccessibleName(QStringLiteral("Local override value"));
        edit->addWidget(mValue, 1);
        edit->addWidget(mOverride);
        edit->addWidget(mReset);
        layout->addLayout(edit);
        tabs->addTab(page, QStringLiteral("&Inspect"));
        mDraft->setReadOnly(false);
        tabs->addTab(mDraft, QStringLiteral("Local &YAML"));
        connect(search, &QLineEdit::textChanged, this, [this](const QString& text) {
            mFilter = text;
            filter();
        });
        connect(mTable, &QTreeWidget::currentItemChanged, this, [this]() { select(); });
        connect(mValue, &QLineEdit::returnPressed, mOverride, &QPushButton::click);
        connect(mOverride, &QPushButton::clicked, this, [this]() {
            if (mValue->text().trimmed().isEmpty() == false)
            {
                stage(selectedKey(), mValue->text().trimmed());
            }
        });
        connect(mReset, &QPushButton::clicked, this, [this]() { stage(selectedKey(), {}); });
        return tabs;
    }

    QWidget* makePreview()
    {
        QGroupBox* page = new QGroupBox(QStringLiteral("Preview"));
        QVBoxLayout* layout = new QVBoxLayout(page);
        mSource->setObjectName(QStringLiteral("previewSource"));
        mSource->addItems({QStringLiteral("Example · Function"),
                           QStringLiteral("Example · Call"),
                           QStringLiteral("Current draft"),
                           QStringLiteral("Selection")});
        layout->addWidget(mSource);
        QTabWidget* views = new QTabWidget;
        views->addTab(mBefore, QStringLiteral("&Before"));
        views->addTab(mAfter, QStringLiteral("A&fter"));
        views->addTab(mDiff, QStringLiteral("&Diff"));
        views->setCurrentWidget(mAfter);
        layout->addWidget(views);
        return page;
    }

    QWidget* makePreferences()
    {
        QGroupBox* group = new QGroupBox(mInput.IsSlang == true ? QStringLiteral("Personal triggers · Slang")
                                                                : QStringLiteral("Personal triggers · LUSL"));
        QHBoxLayout* layout = new QHBoxLayout(group);
        layout->addWidget(new QLabel(QStringLiteral("On save")));
        mSave->setObjectName(QStringLiteral("shaderOnSave"));
        mSave->addItems({QStringLiteral("Off"),
                         QStringLiteral("Modified regions"),
                         QStringLiteral("Modified functions"),
                         QStringLiteral("Entire document")});
        QSettings settings;
        // Match the automatic formatting commands. Off preserves the last enabled scope.
        const bool isEnabled = settings.value(mSettingsGroup + QStringLiteral("formatOnSave"), false).toBool();
        const int32 scope = settings.value(mSettingsGroup + QStringLiteral("saveScope"), 2).toInt();
        mSave->setCurrentIndex(isEnabled == true && scope > 0 && scope < mSave->count() ? scope : 0);
        mStatement->setChecked(settings.value(mSettingsGroup + QStringLiteral("onSemicolon"), false).toBool());
        mBlock->setChecked(settings.value(mSettingsGroup + QStringLiteral("onBrace"), false).toBool());
        layout->addWidget(mSave);
        layout->addWidget(mStatement);
        layout->addWidget(mBlock);
        layout->addWidget(MakeLabel(QStringLiteral("Stored on this device. Excluded from project exports.")), 1);
        return group;
    }

    void load()
    {
        mFile = ReadShaderStyleFile(mInput.Paths);
        mPath->setText(mFile.Error.isEmpty() == false
                           ? mFile.Error
                           : mFile.Path + (mFile.IsWritable == true
                                               ? QString()
                                               : QStringLiteral(" (read-only · export an override)")));
        mInitial = mFile.IsPresent == true
                       ? mFile.Bytes
                       : (mFile.Path.isEmpty() == true ? QByteArrayLiteral("BasedOnStyle: Ludus\n")
                                                       : QByteArrayLiteral("BasedOnStyle: InheritParentConfig\n"));
        mDraft->setPlainText(QString::fromUtf8(mInitial));
        mDraft->document()->setModified(false);
        schedule();
    }

    QByteArray captureDraft() const
    {
        if (mDraft->document()->isModified() == false &&
            mDraft->toPlainText() == QString::fromUtf8(mInitial).replace(QStringLiteral("\r\n"), QStringLiteral("\n")))
        {
            return mInitial;
        }
        QByteArray draft =
            mDraft->document()->toRawText().replace(QChar::ParagraphSeparator, QLatin1Char('\n')).toUtf8();
        if (mInitial.startsWith("\xef\xbb\xbf") == true)
        {
            draft.prepend("\xef\xbb\xbf");
        }
        if (mInitial.contains("\r\n") == true)
        {
            draft.replace("\n", "\r\n");
        }
        return draft;
    }

    void schedule()
    {
        mIsPending = true;
        mValue->setEnabled(false);
        mIsCurrent = false;
        mApply->setEnabled(false);
        mExpanded->setEnabled(false);
        mOverride->setEnabled(false);
        mReset->setEnabled(false);
        mBase->setEnabled(false);
        mStatus->setText(QStringLiteral("Updating preview…"));
        if (mIsRunning == false)
        {
            mQueue.start(0);
        }
    }

    void start()
    {
        mIsPending = false;
        mIsRunning = true;
        ShaderStyleInput request = mInput;
        request.Draft = captureDraft();
        const int32 source = mSource->currentIndex();
        request.Paths.IsSelection = source == SELECTION;
        if (source == EXAMPLE_FUNCTION)
        {
            request.Source = QByteArrayLiteral("float3 Shade(float3 normal,float3 light,float3 color){\n"
                                               "float intensity=saturate(dot(normal,light));\n"
                                               "float3 diffuse=color*intensity;\nreturn diffuse;\n}\n");
        }
        else if (source == EXAMPLE_CALL)
        {
            request.Source =
                QByteArrayLiteral("void Sample(){\nconst bool valid=TryComputeSensorFootprint(launch,origin,extent,"
                                  "visibleSensorMinWorld,visibleSensorMaxWorld,visibleSensorAreaWorld);\n}\n");
        }
        else if (source == CURRENT_FILE)
        {
            request.Selections.clear();
        }
#if defined(Q_OS_WASM)
        publish(PreviewShaderStyle(request));
#else
        mWorker.setFuture(QtConcurrent::run([request]() { return PreviewShaderStyle(request); }));
#endif
    }

    void publish(const ShaderStylePreview& result)
    {
        mIsRunning = false;
        if (mIsPending == true)
        {
            mQueue.start(0);
            return;
        }
        if (result.Error.isEmpty() == true)
        {
            mBefore->setPlainText(result.Before);
            mAfter->setPlainText(result.After);
            mDiff->setPlainText(result.Difference);
            mStatus->setText(result.Warning.isEmpty() == true
                                 ? QStringLiteral("Preview ready. Shader text is unchanged.")
                                 : result.Warning);
        }
        else
        {
            mStatus->setText(QStringLiteral("Preview unavailable. %1 %2")
                                 .arg(result.Error,
                                      mAfter->document()->isEmpty() == true
                                          ? QString()
                                          : QStringLiteral("Showing the last valid preview.")));
        }
        if (result.IsResolved == false)
        {
            mStatus->setText(mStatus->text() + QStringLiteral(" Repair Local YAML or undo the last override there."));
        }
        if (result.IsResolved == true)
        {
            const QString key = selectedKey();
            const bool hasNewStyle = mPreview.IsResolved == false || mPreview.Revision != result.Revision;
            mPreview = result;
            mIsCurrent = true;
            mBase->setCurrentText(result.Base);
            mBase->setEnabled(true);
            mExpanded->setEnabled(true);
            mApply->setEnabled(mFile.IsWritable == true || captureDraft() == mInitial);
            if (hasNewStyle == false)
            {
                select();
                return;
            }
            const QSignalBlocker blocker(mTable);
            mTable->clear();
            for (const QString& name : result.Options.keys())
            {
                const ShaderStyleOption option = result.Options.value(name);
                QTreeWidgetItem* item = new QTreeWidgetItem(mTable, {name, option.Value, option.Origin});
                item->setToolTip(0, name);
                item->setToolTip(1, option.Value);
                item->setToolTip(2, option.Origin);
                if (name == key || (key.isEmpty() == true && name == QStringLiteral("IndentWidth")))
                {
                    mTable->setCurrentItem(item);
                }
            }
            filter();
            select();
            if (mTable->currentItem() != nullptr)
            {
                mTable->scrollToItem(mTable->currentItem(), QAbstractItemView::PositionAtCenter);
            }
        }
    }

    QString selectedKey() const
    {
        const QTreeWidgetItem* currentOrNull = mTable->currentItem();
        return currentOrNull == nullptr ? QString() : currentOrNull->text(0);
    }

    void filter()
    {
        QTreeWidgetItem* firstOrNull = nullptr;
        for (int32 i = 0; i < mTable->topLevelItemCount(); ++i)
        {
            QTreeWidgetItem* item = mTable->topLevelItem(i);
            const bool isMatch = item->text(0).contains(mFilter, Qt::CaseInsensitive);
            item->setHidden(isMatch == false);
            if (isMatch == true && firstOrNull == nullptr)
            {
                firstOrNull = item;
            }
        }
        if (mTable->currentItem() == nullptr || mTable->currentItem()->isHidden() == true)
        {
            mTable->setCurrentItem(firstOrNull);
        }
    }

    void select()
    {
        const QString name = selectedKey();
        const ShaderStyleOption option = mPreview.Options.value(name);
        mHistory->setPlainText(name.isEmpty() == true ? QString()
                                                      : DescribeLanguage(name, mInput.IsSlang) + QLatin1Char('\n') +
                                                            option.History.join(QLatin1Char('\n')));
        mValue->setEnabled(mIsCurrent == true && option.Value.isEmpty() == false);
        mValue->setText(option.Value);
        mOverride->setEnabled(mIsCurrent == true && option.Value.isEmpty() == false);
        mReset->setEnabled(mIsCurrent == true && mPreview.Bindings.contains(name) == true);
    }

    void stage(const QString& key, const QString& value)
    {
        if (mIsCurrent == true)
        {
            const QByteArray next = EditShaderStyle(captureDraft(), mPreview, key, value);
            QTextCursor cursor(mDraft->document());
            cursor.select(QTextCursor::Document);
            cursor.insertText(QString::fromUtf8(next));
        }
    }

    void apply()
    {
        if (mIsCurrent == false)
        {
            return;
        }
        mInput.Draft = captureDraft();
        if (mInput.Draft != mInitial)
        {
            const QString error = ApplyShaderStyle(mInput, mFile, mPreview);
            if (error.isEmpty() == false)
            {
                mStatus->setText(error);
                return;
            }
        }
        QSettings settings;
        settings.setValue(mSettingsGroup + QStringLiteral("formatOnSave"), mSave->currentIndex() != 0);
        if (mSave->currentIndex() != 0)
        {
            settings.setValue(mSettingsGroup + QStringLiteral("saveScope"), mSave->currentIndex());
        }
        settings.setValue(mSettingsGroup + QStringLiteral("onSemicolon"), mStatement->isChecked());
        settings.setValue(mSettingsGroup + QStringLiteral("onBrace"), mBlock->isChecked());
        accept();
    }

    void exportStyle(bool isExpanded)
    {
        const QByteArray bytes = isExpanded == true ? mPreview.Expanded : captureDraft();
        QFileDialog* dialog =
            new QFileDialog(this, QStringLiteral("Export shader style"), QStringLiteral("shader-style.yaml"));
        dialog->setAcceptMode(QFileDialog::AcceptSave);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &QFileDialog::fileSelected, this, [this, bytes](const QString& path) {
            const QFileInfo target(path);
            const QFileInfo shader(mInput.Paths.SourcePath);
            // Two missing files can compare equal in QFileInfo because neither has a canonical path.
            const bool isShader =
                target.absoluteFilePath() == shader.absoluteFilePath() || (target.exists() == true && target == shader);
            if (target.isSymLink() == true || isShader == true || target.fileName() == QStringLiteral(".lusl-format") ||
                target.fileName() == QStringLiteral(".clang-format"))
            {
                mStatus->setText(QStringLiteral("Export to a separate YAML file. Use Apply for the project style."));
                return;
            }
            QString error;
            mStatus->setText(WriteEditorFileAtomically(path, bytes, error) == true
                                 ? QStringLiteral("Exported %1").arg(path)
                                 : QStringLiteral("Choose a writable destination. %1").arg(error));
        });
        dialog->open();
    }

    ShaderStyleInput mInput;
    QString mSettingsGroup;
    ShaderStyleFile mFile;
    ShaderStylePreview mPreview;
    QByteArray mInitial;
    QString mFilter;
    bool mIsPending = false;
    bool mIsRunning = false;
    bool mIsCurrent = false;
    QTimer mQueue;
#if !defined(Q_OS_WASM)
    QFutureWatcher<ShaderStylePreview> mWorker;
#endif
    QComboBox* mBase = new QComboBox;
    QLabel* mPath = MakeLabel({});
    QTreeWidget* mTable = new QTreeWidget;
    QPlainTextEdit* mHistory = MakeText(QStringLiteral("styleHistory"));
    QLineEdit* mValue = new QLineEdit;
    QPushButton* mOverride = new QPushButton(QStringLiteral("&Override"));
    QPushButton* mReset = new QPushButton(QStringLiteral("Rese&t"));
    QPlainTextEdit* mDraft = MakeText(QStringLiteral("styleDraft"));
    QComboBox* mSource = new QComboBox;
    QPlainTextEdit* mBefore = MakeText(QStringLiteral("styleBefore"));
    QPlainTextEdit* mAfter = MakeText(QStringLiteral("styleAfter"));
    QPlainTextEdit* mDiff = MakeText(QStringLiteral("styleDiff"));
    QComboBox* mSave = new QComboBox;
    QCheckBox* mStatement = new QCheckBox(QStringLiteral("On ;"));
    QCheckBox* mBlock = new QCheckBox(QStringLiteral("On }"));
    QLabel* mStatus = MakeLabel({});
    QPushButton* mExport = new QPushButton(QStringLiteral("Export overrides…"));
    QPushButton* mExpanded = new QPushButton(QStringLiteral("Export expanded…"));
    QPushButton* mApply = new QPushButton(QStringLiteral("&Apply"));
};
} // namespace

QDialog* CreateShaderStyleInspector(const ShaderStyleInput& input, QWidget& inoutParent)
{
    return new ShaderStyleInspector(input, inoutParent);
}
} // namespace ludus::editor
