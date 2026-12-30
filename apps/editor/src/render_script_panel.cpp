#include "internal/render_script_panel.h"
#include "design_tokens.h"
#include "internal/action_strip.h"
#include "internal/code_document_controller.h"
#include "internal/code_editor.h"

#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int64 BYTES_PER_KIBIBYTE = 1024;
constexpr int32 ID_ROLE = Qt::UserRole;
constexpr int32 VALUE_DIGITS = 6;
/// Values one line shows before it counts the rest.
constexpr qsizetype MAX_SHOWN_VALUES = 8;
constexpr int32 LIST_WIDTH = 420;
constexpr int32 CODE_WIDTH = 560;
constexpr int32 LIST_HEIGHT = 200;
constexpr int32 CARD_HEIGHT = 320;

enum Column : int32
{
    ScriptColumn,
    StateColumn,
    TriggerColumn,
    ValueColumn,
    ColumnCount,
};

[[nodiscard]] QPushButton* MakeButton(const QString& text, const QString& name, QWidget& inoutParent)
{
    QPushButton* button = new QPushButton(text, &inoutParent);
    button->setObjectName(name);
    button->setProperty("visualRole", QStringLiteral("secondary"));
    return button;
}

[[nodiscard]] QLabel* MakeText(const QString& name, QWidget& inoutParent)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

[[nodiscard]] QString GetRepairText(const QString& action)
{
    return action == QStringLiteral("Rebind")         ? QStringLiteral("Rebind...")
           : action == QStringLiteral("ChooseSource") ? QStringLiteral("Choose Another Source...")
                                                      : QStringLiteral("Go to Problem");
}
} // namespace

QString DescribeRenderScriptValues(const QVector<float64>& values)
{
    if (values.isEmpty() == true)
    {
        return QStringLiteral("none");
    }
    QStringList texts;
    for (const float64 value : values.first(qMin(values.size(), MAX_SHOWN_VALUES)))
    {
        texts.append(QString::number(value, 'g', VALUE_DIGITS));
    }
    const QString text = texts.join(QStringLiteral(", "));
    return values.size() > MAX_SHOWN_VALUES
               ? text + QStringLiteral(" and %1 more").arg(values.size() - MAX_SHOWN_VALUES)
               : text;
}

QString DescribeRenderScriptRow(const RenderScriptRow& row)
{
    const RenderScriptAttachment& attachment = row.Attachment;
    QStringList lines;
    int64 bytes = 0;
    for (const QJsonValueConstRef port : attachment.Ports)
    {
        lines.append(DescribeRenderScriptPort(port.toObject()));
        bytes += GetRenderScriptPortBytes(port.toObject());
    }
    QStringList targets;
    for (const GraphBindingScope& target : attachment.Targets)
    {
        targets.append(DescribeGraphBindingScope(target));
    }
    lines.append(QStringLiteral("Trigger: %1")
                     .arg(DescribeRenderScriptTrigger(
                         GetRenderScriptIdentity(attachment).Trigger.section(QLatin1Char('/'), 1))));
    lines.append(QStringLiteral("%1 %2 bytes per run")
                     .arg(attachment.IsReader() == true ? QStringLiteral("Reads") : QStringLiteral("Writes"))
                     .arg(bytes));
    lines.append(QStringLiteral("Runs for: %1")
                     .arg(attachment.IsForAllTargets == true
                              ? QStringLiteral("every World and scene that can use the graph")
                              : targets.join(QStringLiteral(", "))));
    lines.append(QStringLiteral("Included in: %1").arg(DescribeRenderScriptBuilds(attachment.IsDevelopment)));
    lines.append(QStringLiteral("Configuration: %1").arg(attachment.Configuration));
    lines.append(QStringLiteral("Source: %1").arg(attachment.Source));
    if (attachment.HasVariableBindings == true)
    {
        lines.append(QStringLiteral("Uses render variables. The Variables view shows them."));
    }
    if (row.Report.Runs != 0)
    {
        lines.append(QStringLiteral("%1: %2").arg(attachment.IsReader() == true ? QStringLiteral("Last result")
                                                                                : QStringLiteral("Last value"),
                                                  DescribeRenderScriptValues(row.Report.Values)));
        if (row.Report.Reports.isEmpty() == false)
        {
            lines.append(QStringLiteral("Reported: %1").arg(DescribeRenderScriptValues(row.Report.Reports)));
        }
        lines.append(QStringLiteral("From: %1").arg(DescribeRenderScriptRender(row.Report.Producer)));
        lines.append(QStringLiteral("Runs: %1 · %2 KiB of script memory")
                         .arg(row.Report.Runs)
                         .arg((row.Report.HeapBytes + BYTES_PER_KIBIBYTE - 1) / BYTES_PER_KIBIBYTE));
    }
    if (row.Report.Requested.Frame != 0)
    {
        lines.append(QStringLiteral("Requested: %1").arg(DescribeRenderScriptRender(row.Report.Requested)));
    }
    return lines.join(QLatin1Char('\n'));
}

RenderScriptCard::RenderScriptCard(RenderScriptActions& inoutActions, const QString& id, QWidget* parentOrNull)
    : QWidget(parentOrNull), mActions(inoutActions), mId(id),
      mTitle(MakeText(QStringLiteral("renderScriptTitle"), *this)),
      mProblem(MakeText(QStringLiteral("renderScriptProblem"), *this)),
      mFacts(MakeText(QStringLiteral("renderScriptFacts"), *this)),
      mRepair(MakeButton({}, QStringLiteral("renderScriptRepair"), *this)),
      mRun(MakeButton({}, QStringLiteral("renderScriptRun"), *this)),
      mBypass(MakeButton(QStringLiteral("Bypass"), QStringLiteral("renderScriptBypass"), *this)),
      mCode(MakeButton(QStringLiteral("Edit Code"), QStringLiteral("renderScriptCode"), *this)),
      mEdit(MakeButton(QStringLiteral("Edit..."), QStringLiteral("renderScriptEdit"), *this)),
      mRebind(MakeButton(QStringLiteral("Rebind..."), QStringLiteral("renderScriptRebind"), *this)),
      mRemove(MakeButton(QStringLiteral("Remove..."), QStringLiteral("renderScriptRemove"), *this))
{
    setObjectName(QStringLiteral("renderScriptCard"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    QFont bold = mTitle->font();
    bold.setBold(true);
    mTitle->setFont(bold);
    mProblem->setProperty("visualRole", QStringLiteral("error"));
    layout->addWidget(mTitle);
    layout->addWidget(mProblem);
    layout->addWidget(mRepair, 0, Qt::AlignLeft);
    ActionStrip* actions = new ActionStrip(this);
    mBypass->setCheckable(true);
    mBypass->setToolTip(QStringLiteral("Draw with the authored values in this session. The project does not change."));
    mEdit->setToolTip(QStringLiteral("Change the trigger, targets or source file."));
    mRebind->setToolTip(QStringLiteral("Connect the script to another node or result."));
    for (QPushButton* button : {mRun, mBypass, mCode, mEdit, mRebind, mRemove})
    {
        actions->AddAction(*button);
    }
    layout->addWidget(actions);
    layout->addWidget(mFacts);
    connect(mRepair, &QPushButton::clicked, this, [this]() {
        const bool shouldOpenCode = mAction != QStringLiteral("Rebind") && mAction != QStringLiteral("ChooseSource");
        // A dialog's edit may rebuild the surface that shows this card, so only the code path continues after it.
        mActions.Repair(*this, mId);
        if (shouldOpenCode == true)
        {
            Q_EMIT CodeOpened();
        }
    });
    connect(mRun, &QPushButton::clicked, this, [this]() {
        mIsRunning == true ? mActions.Cancel(mId) : mActions.Run(mId);
    });
    connect(mBypass, &QPushButton::clicked, this, [this](bool isBypassed) {
        mActions.GetController().SetBypassed(mId, isBypassed);
    });
    connect(mCode, &QPushButton::clicked, this, [this]() {
        mActions.GoToCode(mId);
        Q_EMIT CodeOpened();
    });
    connect(mEdit, &QPushButton::clicked, this, [this]() { mActions.Edit(*this, mId); });
    connect(mRebind, &QPushButton::clicked, this, [this]() { mActions.Rebind(*this, mId); });
    connect(mRemove, &QPushButton::clicked, this, [this]() { mActions.Remove(*this, mId); });
    connect(&mActions.GetController(), &RenderScriptController::Changed, this, &RenderScriptCard::refresh);
    refresh();
}

void RenderScriptCard::SetScript(const QString& id)
{
    mId = id;
    refresh();
}

void RenderScriptCard::refresh()
{
    const QVector<RenderScriptRow> rows = mActions.GetController().GetRows();
    for (const RenderScriptRow& row : rows)
    {
        if (row.Attachment.Id != mId)
        {
            continue;
        }
        mIsRunning = row.Report.IsRunning;
        mAction = row.Action;
        mTitle->setText(QStringLiteral("%1 — %2").arg(mId, DescribeRenderScriptState(row.Report.State)));
        mProblem->setText(row.Report.Message);
        mProblem->setVisible(row.Report.Message.isEmpty() == false);
        mRepair->setText(GetRepairText(mAction));
        mRepair->setVisible(mAction.isEmpty() == false);
        mRun->setText(mIsRunning == true ? QStringLiteral("Cancel Run") : QStringLiteral("Run"));
        mRun->setEnabled(row.IsInConfiguration);
        mRebind->setEnabled(row.Attachment.Ports.isEmpty() == false);
        mBypass->setChecked(mActions.GetController().IsBypassed(mId));
        mFacts->setText(DescribeRenderScriptRow(row));
        setVisible(true);
        return;
    }
    setVisible(false);
}

RenderScriptPanel::RenderScriptPanel(RenderScriptActions& inoutActions, QWidget* parentOrNull)
    : QWidget(parentOrNull), mActions(inoutActions), mList(new QTreeWidget(this)),
      mEmpty(MakeText(QStringLiteral("renderScriptsEmpty"), *this)),
      mStatus(MakeText(QStringLiteral("renderScriptsStatus"), *this)),
      mSetup(MakeText(QStringLiteral("renderScriptsSetup"), *this)),
      mCopySetup(MakeButton(QStringLiteral("Copy Setup Commands"), QStringLiteral("renderScriptsCopySetup"), *this)),
      mAdd(MakeButton(QStringLiteral("Add Render Script..."), QStringLiteral("renderScriptsAdd"), *this)),
      mCard(new RenderScriptCard(inoutActions, {}, this)),
      mCodeStatus(MakeText(QStringLiteral("renderScriptCodeStatus"), *this)),
      mKeep(MakeButton(QStringLiteral("Keep My Version"), QStringLiteral("renderScriptKeep"), *this)),
      mReload(MakeButton(QStringLiteral("Reload File"), QStringLiteral("renderScriptReload"), *this)),
      mEditor(new CodeEditor(this)), mCode(new CodeDocumentController(*mEditor, this))
{
    setObjectName(QStringLiteral("renderScriptsPanel"));
    mList->setObjectName(QStringLiteral("renderScriptsList"));
    mList->setColumnCount(ColumnCount);
    mList->setHeaderLabels({QStringLiteral("Script"),
                            QStringLiteral("State"),
                            QStringLiteral("Trigger"),
                            QStringLiteral("Last value or result")});
    mList->setRootIsDecorated(false);
    mList->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mEmpty->setText(QStringLiteral("No scripts in this graph. A script can set a ToneMap exposure or an accumulation "
                                   "limit before a render, or read a Buffer or exported image after it."));
    mEmpty->hide();
    mEditor->setObjectName(QStringLiteral("renderScriptCodeEditor"));
    mEditor->SetLanguage(CodeLanguage::Luau);
    mEditor->SetDocumentHistory(true);

    QWidget* scripts = new QWidget(this);
    QVBoxLayout* scriptsLayout = new QVBoxLayout(scripts);
    scriptsLayout->setSpacing(design::SPACING_SMALL);
    scriptsLayout->addWidget(mAdd, 0, Qt::AlignLeft);
    scriptsLayout->addWidget(mStatus);
    scriptsLayout->addWidget(mSetup);
    scriptsLayout->addWidget(mCopySetup, 0, Qt::AlignLeft);
    scriptsLayout->addWidget(mEmpty);
    QLabel* emptyState = new QLabel(scripts);
    emptyState->setObjectName(QStringLiteral("renderScriptsEmptyState"));
    emptyState->setAlignment(Qt::AlignCenter);
    emptyState->setWordWrap(true);
    emptyState->setText(QStringLiteral("No scripts in this graph. Add a render script to set a value "
                                       "before a render or read a result after it."));
    scriptsLayout->addWidget(emptyState, 1, Qt::AlignCenter);
    scriptsLayout->addWidget(mList, 1);
    scriptsLayout->addWidget(mCard);
    mList->setMinimumHeight(LIST_HEIGHT / 2);
    mCard->setMinimumHeight(0);
    mCard->setMaximumHeight(CARD_HEIGHT);

    QWidget* code = new QWidget(this);
    code->setObjectName(QStringLiteral("renderScriptCodePane"));
    QVBoxLayout* codeLayout = new QVBoxLayout(code);
    codeLayout->setSpacing(design::SPACING_SMALL);
    codeLayout->addWidget(mCodeStatus);
    QHBoxLayout* conflict = new QHBoxLayout;
    conflict->addWidget(mKeep);
    conflict->addWidget(mReload);
    conflict->addStretch();
    codeLayout->addLayout(conflict);
    codeLayout->addWidget(mEditor, 1);

    QSplitter* split = new QSplitter(Qt::Horizontal, this);
    split->setObjectName(QStringLiteral("renderScriptsSplit"));
    split->setChildrenCollapsible(false);
    split->addWidget(scripts);
    split->addWidget(code);
    split->setStretchFactor(1, 1);
    split->setSizes({LIST_WIDTH, CODE_WIDTH});
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(split);

    connect(mAdd, &QPushButton::clicked, this, [this]() { mActions.Add(*this); });
    connect(mCopySetup, &QPushButton::clicked, this, [this]() {
        QGuiApplication::clipboard()->setText(mActions.GetController().GetSetupCommands().join(QLatin1Char('\n')));
    });
    connect(mList, &QTreeWidget::currentItemChanged, this, [this]() {
        if (mIsRefreshing == false)
        {
            mProblem.clear();
            mCard->SetScript(GetSelectedScript());
            openSource();
        }
    });
    const auto historyStep = [this](bool isUndo) {
        ScriptCodeDocument* hostOrNull = mActions.GetController().GetSources().FindOrNull(mSource);
        if (hostOrNull != nullptr && (isUndo == true ? hostOrNull->Undo() : hostOrNull->Redo()) == true)
        {
            mCode->Synchronize(true);
            mActions.GetController().GetSources().NotifyEdited(mSource);
        }
    };
    connect(mEditor, &CodeEditor::UndoRequested, this, [historyStep]() { historyStep(true); });
    connect(mEditor, &CodeEditor::RedoRequested, this, [historyStep]() { historyStep(false); });
    connect(mCode, &CodeDocumentController::TextAccepted, this, [this]() {
        mActions.GetController().GetSources().NotifyEdited(mSource);
    });
    connect(mCode, &CodeDocumentController::Failed, this, &RenderScriptPanel::ShowProblem);
    connect(mKeep, &QPushButton::clicked, this, [this]() {
        QString error;
        if (mActions.GetController().GetSources().SaveOver(mSource, error) == false)
        {
            ShowProblem(error);
        }
    });
    connect(mReload, &QPushButton::clicked, this, [this]() {
        QString error;
        if (mActions.GetController().GetSources().Reload(mSource, error) == false)
        {
            ShowProblem(error);
        }
    });
    connect(&mActions.GetController().GetSources(), &RenderScriptSources::Changed, this, [this](const QString& path) {
        if (path == mSource && mCode->IsBound() == true)
        {
            mCode->Synchronize();
            refreshCode();
        }
    });
    connect(&mActions.GetController().GetSources(), &RenderScriptSources::Closing, this, [this]() {
        mCode->Bind(nullptr);
        mEditor->setPlainText({});
        mEditor->setReadOnly(true);
        mSource.clear();
    });
    connect(&mActions, &RenderScriptActions::Edited, this, [this](const QString& id) {
        mProblem.clear();
        refresh();
        ShowScript(id);
    });
    connect(&mActions.GetController(), &RenderScriptController::Changed, this, &RenderScriptPanel::refresh);
    refresh();
}

QString RenderScriptPanel::GetSelectedScript() const
{
    const QTreeWidgetItem* itemOrNull = mList->currentItem();
    return itemOrNull == nullptr ? QString() : itemOrNull->data(ScriptColumn, ID_ROLE).toString();
}

void RenderScriptPanel::ShowProblem(const QString& message)
{
    mProblem = message;
    refresh();
}

void RenderScriptPanel::ShowScript(const QString& id, int32 line, int32 column)
{
    for (int32 index = 0; index < mList->topLevelItemCount(); ++index)
    {
        if (mList->topLevelItem(index)->data(ScriptColumn, ID_ROLE).toString() == id)
        {
            mList->setCurrentItem(mList->topLevelItem(index));
            if (line > 0 && mCode->IsBound() == true)
            {
                mEditor->GoToLine(line, column);
            }
            return;
        }
    }
}

void RenderScriptPanel::refresh()
{
    const RenderScriptController& controller = mActions.GetController();
    const QString selected = GetSelectedScript();
    const QVector<RenderScriptRow> rows = controller.GetRows();
    mIsRefreshing = true;
    while (mList->topLevelItemCount() > rows.size())
    {
        delete mList->takeTopLevelItem(mList->topLevelItemCount() - 1);
    }
    while (mList->topLevelItemCount() < rows.size())
    {
        mList->addTopLevelItem(new QTreeWidgetItem);
    }
    QTreeWidgetItem* currentOrNull = nullptr;
    for (int32 index = 0; index < rows.size(); ++index)
    {
        const RenderScriptRow& row = rows.at(index);
        QTreeWidgetItem& item = *mList->topLevelItem(index);
        item.setData(ScriptColumn, ID_ROLE, row.Attachment.Id);
        item.setText(ScriptColumn, row.Attachment.Id);
        item.setText(StateColumn, DescribeRenderScriptState(row.Report.State));
        item.setText(
            TriggerColumn,
            DescribeRenderScriptTrigger(GetRenderScriptIdentity(row.Attachment).Trigger.section(QLatin1Char('/'), 1)));
        item.setText(ValueColumn,
                     row.Report.Runs == 0 ? QStringLiteral("—") : DescribeRenderScriptValues(row.Report.Values));
        item.setToolTip(StateColumn, row.Report.Message);
        currentOrNull = row.Attachment.Id == selected ||
                                (currentOrNull == nullptr && index + 1 == rows.size() && selected.isEmpty() == true)
                            ? &item
                            : currentOrNull;
    }
    if (currentOrNull == nullptr && rows.isEmpty() == false)
    {
        currentOrNull = mList->topLevelItem(0);
    }
    mList->setCurrentItem(currentOrNull);
    mIsRefreshing = false;
    mList->setVisible(rows.isEmpty() == false);
    mEmpty->setVisible(false);
    if (QLabel* emptyStateOrNull = findChild<QLabel*>(QStringLiteral("renderScriptsEmptyState"));
        emptyStateOrNull != nullptr)
    {
        emptyStateOrNull->setVisible(rows.isEmpty());
    }
    // With no scripts there is nothing to edit, so the callback editor stays away instead of a thin strip.
    if (QWidget* codeOrNull = findChild<QWidget*>(QStringLiteral("renderScriptCodePane")); codeOrNull != nullptr)
    {
        codeOrNull->setVisible(rows.isEmpty() == false);
    }
    const QString status = mProblem.isEmpty() == false                  ? mProblem
                           : controller.GetProblem().isEmpty() == false ? controller.GetProblem()
                           : controller.IsChecking() == true && rows.isEmpty() == false
                               ? QStringLiteral("Checking scripts…")
                               : QString();
    mStatus->setText(status);
    mStatus->setVisible(status.isEmpty() == false);
    const QStringList commands = controller.GetSetupCommands();
    mSetup->setText(controller.GetSetupMessage() + QLatin1Char('\n') + commands.join(QLatin1Char('\n')));
    mSetup->setVisible(commands.isEmpty() == false);
    mCopySetup->setVisible(commands.isEmpty() == false);
    if (mCard->GetScript() != GetSelectedScript())
    {
        mCard->SetScript(GetSelectedScript());
    }
    openSource();
}

void RenderScriptPanel::openSource()
{
    RenderScriptController& controller = mActions.GetController();
    QString source;
    for (const RenderScriptRow& row : controller.GetRows())
    {
        source = row.Attachment.Id == GetSelectedScript() ? row.Attachment.Source : source;
    }
    ScriptCodeDocument* hostOrNull = nullptr;
    QString error;
    if (source.isEmpty() == false)
    {
        const QMap<QString, QByteArray>& staged = mActions.GetDocument().GetScripts().NewSources;
        const bool isOnDisk = QFileInfo::exists(QDir(controller.GetContext().ProjectRoot).filePath(source));
        hostOrNull =
            controller.GetSources().OpenOrNull(source, isOnDisk == true ? QByteArray() : staged.value(source), error);
    }
    const bool isRebinding = source != mSource || (hostOrNull != nullptr) != mCode->IsBound();
    mSource = source;
    if (isRebinding == true)
    {
        mDiagnosticIdentity.clear();
        mCode->Bind(hostOrNull);
        if (hostOrNull == nullptr)
        {
            mEditor->setPlainText({});
        }
        mEditor->setReadOnly(hostOrNull == nullptr);
    }
    refreshCode();
    if (error.isEmpty() == false)
    {
        mCodeStatus->setText(error);
    }
}

void RenderScriptPanel::refreshCode()
{
    const RenderScriptController& controller = mActions.GetController();
    const RenderScriptSources& sources = mActions.GetController().GetSources();
    const ScriptCodeDocument* hostOrNull = sources.FindOrNull(mSource);
    const bool hasConflict = sources.HasConflict(mSource);
    mKeep->setVisible(hasConflict);
    mReload->setVisible(hasConflict);
    if (hostOrNull == nullptr)
    {
        mCodeStatus->setText(mSource.isEmpty() == true ? QStringLiteral("Select a script to edit its callback.")
                                                       : mSource);
        mDiagnosticIdentity.clear();
        mEditor->SetDiagnostics({}, true);
        return;
    }
    mEditor->SetHistoryAvailability(hostOrNull->CanUndo(), hostOrNull->CanRedo());
    mCodeStatus->setText(
        hasConflict == true ? QStringLiteral("%1 changed on disk while you edited it. Your version runs in the "
                                             "preview.")
                                  .arg(mSource)
        : sources.IsDirty(mSource) == true
            ? QStringLiteral("%1 — unsaved. This draft runs in the preview; Save writes the file.").arg(mSource)
            : mSource);
    QList<CodeDiagnostic> diagnostics;
    for (const RenderScriptRow& row : controller.GetRows())
    {
        if (row.Attachment.Source != mSource)
        {
            continue;
        }
        for (const RenderScriptSite& site : row.Sites)
        {
            const CodeDiagnostic diagnostic
            {
                .Line = site.Line,
                .Column = site.Column,
                .Message = site.Message.isEmpty() == true ? row.Report.Message : site.Message,
            };
            bool isListed = false;
            for (const CodeDiagnostic& listed : diagnostics)
            {
                isListed = isListed == true || (listed.Line == diagnostic.Line && listed.Message == diagnostic.Message);
            }
            if (isListed == false)
            {
                diagnostics.append(diagnostic);
            }
        }
    }
    // Reports arrive while the graph renders; the markers change only with a check.
    QString identity = QString::number(static_cast<int32>(controller.IsChecking()));
    for (const CodeDiagnostic& diagnostic : diagnostics)
    {
        identity += QStringLiteral("\n%1:%2:%3").arg(diagnostic.Line).arg(diagnostic.Column).arg(diagnostic.Message);
    }
    if (identity != mDiagnosticIdentity)
    {
        mDiagnosticIdentity = identity;
        mEditor->SetDiagnostics(diagnostics, controller.IsChecking() == false);
    }
}
} // namespace ludus::editor
