#include "internal/render_callback_panel.h"
#include "design_tokens.h"
#include "internal/flow_layout.h"
#include "internal/panel_layout.h"
#include "internal/render_callback_dialogs.h"

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStringList>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QVariant>

namespace ludus::editor
{
namespace callbacks = runtime::render_callbacks;
using foundation::int32;
using foundation::uint32;

namespace
{
constexpr int TARGET_CHARACTERS = 20;
constexpr int NAME_COLUMN = 0;
constexpr int VALUE_COLUMN = 1;
constexpr int TYPE_COLUMN = 2;
constexpr int OWNER_COLUMN = 3;
constexpr int TRACE_LABEL_COLUMN = 1;
constexpr int TRACE_VALUE_COLUMN = 2;
constexpr int TRACE_SOURCE_COLUMN = 3;
constexpr int NAME_COLUMN_WIDTH = 130;
constexpr int VALUE_COLUMN_WIDTH = 140;
constexpr int TYPE_COLUMN_WIDTH = 90;
constexpr int TRACE_COLUMN_WIDTH = 110;
constexpr int TRACE_VALUE_COLUMN_WIDTH = 70;
/// Item data: the callback or variable ID, and whether the row is a callback.
constexpr int ID_ROLE = Qt::UserRole;
constexpr int CALLBACK_ROLE = Qt::UserRole + 1;
constexpr int FILE_ROLE = Qt::UserRole;
constexpr int LINE_ROLE = Qt::UserRole + 1;
constexpr int DECLARATIONS_STRETCH = 3;
constexpr int TRACE_STRETCH = 2;
constexpr foundation::float64 MILLISECONDS_PER_SECOND = 1000.0;
constexpr int SECONDS_DECIMALS = 1;
constexpr const char* DECLARATION_FILE = "ludus.render-scripts.json";
constexpr const char* TRUST_SETTING = "renderCallbacks/trustedProjects";
constexpr const char* PROJECT_OWNER = "Project";

[[nodiscard]] QString MakeText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

[[nodiscard]] QString MakeLocation(const QString& file, int32 line)
{
    return line > 0 ? QStringLiteral("%1:%2").arg(file).arg(line) : file;
}

[[nodiscard]] QString DescribeSeconds(int32 milliseconds)
{
    return QString::number(milliseconds / MILLISECONDS_PER_SECOND, 'f', SECONDS_DECIMALS);
}

[[nodiscard]] QTreeWidget*
MakeTree(const QString& name, const QString& label, const QStringList& headers, QWidget* parent)
{
    QTreeWidget* tree = new QTreeWidget(parent);
    tree->setObjectName(name);
    tree->setAccessibleName(label);
    tree->setHeaderLabels(headers);
    tree->setUniformRowHeights(true);
    tree->setSelectionMode(QAbstractItemView::SingleSelection);
    return tree;
}

[[nodiscard]] QStringList MakeStrings(const QJsonArray& values)
{
    QStringList strings;
    for (const QJsonValue& value : values)
    {
        strings.append(value.toString());
    }
    return strings;
}
} // namespace

RenderCallbackPanel::RenderCallbackPanel(QWidget* parentOrNull)
    : QWidget(parentOrNull), mTarget(new QComboBox(this)),
      mTree(MakeTree(QStringLiteral("renderCallbackTree"),
                     QStringLiteral("Callbacks and variables"),
                     {QStringLiteral("Name"), QStringLiteral("Value"), QStringLiteral("Type"), QStringLiteral("Owner")},
                     this)),
      mTrace(MakeTree(
          QStringLiteral("renderCallbackTrace"),
          QStringLiteral("Trace of the last run"),
          {QStringLiteral("Callback"), QStringLiteral("Trace"), QStringLiteral("Value"), QStringLiteral("Source")},
          this)),
      mStatus(new WrappingLabel(QString(), this)), mRepairButton(new QPushButton(this)),
      mNew(new QPushButton(QStringLiteral("New C++ Callback..."), this)),
      mBuild(new QPushButton(QStringLiteral("Build && Apply"), this)),
      mRun(new QPushButton(QStringLiteral("Run"), this)), mCancel(new QPushButton(QStringLiteral("Cancel"), this)),
      mRetry(new QAction(QStringLiteral("Re&try"), this)), mReset(new QAction(QStringLiteral("Re&set State"), this)),
      mCheckPlayer(new QAction(QStringLiteral("Compare with &Player"), this)),
      mNewVariable(new QAction(QStringLiteral("New &Variable..."), this)),
      mEditAction(new QAction(QStringLiteral("&Edit..."), this)),
      mOpen(new QAction(QStringLiteral("&Go to Source"), this)),
      mRemove(new QAction(QStringLiteral("Re&move..."), this)),
      mAddSource(new QAction(QStringLiteral("Read &Declarations from C++..."), this)),
      mRefresh(new QAction(QStringLiteral("Re&fresh"), this))
{
    setObjectName(QStringLiteral("renderCallbackPanel"));
    buildActions();
    buildLayout();
    connect(&mJob, &RenderGraphJob::Finished, this, &RenderCallbackPanel::finishJob);
    connect(&mPreview, &RenderCallbackPreview::Changed, this, [this]() {
        renderTree();
        renderTrace();
        renderActions();
        renderEntries();
    });
    connect(&mPreview,
            &RenderCallbackPreview::Applied,
            this,
            [this](const QStringList& kept, const QStringList& reset) {
                QString text = mBuildSummary;
                if (kept.isEmpty() == false)
                {
                    text += QStringLiteral(" Kept %1.").arg(kept.join(QStringLiteral(", ")));
                }
                if (reset.isEmpty() == false)
                {
                    text += QStringLiteral(" Reset %1, whose declaration changed or was removed.")
                                .arg(reset.join(QStringLiteral(", ")));
                }
                showStatus(text);
            });
    connect(&mPreview, &RenderCallbackPreview::CandidateRejected, this, [this](const QString& reason) {
        showStatus(mPreview.GetGenerationOrNull() == nullptr
                       ? reason
                       : QStringLiteral("%1 The last accepted build stays active.").arg(reason));
    });
    connect(&mPreview, &RenderCallbackPreview::PlayerPathChecked, this, [this](bool, const QString& message) {
        showStatus(message);
    });
    renderActions();
}

void RenderCallbackPanel::buildActions()
{
    struct Command final
    {
        QAction* Action;
        const char* Name;
        const char* Help;
        void (RenderCallbackPanel::*Function)();
    };
    const Command commands[] = {
        {mNewVariable, "renderCallback.newVariable", "Declare a variable that the project file owns.", nullptr},
        {mEditAction,
         "renderCallback.edit",
         "Change the inputs and outputs of a callback, or a variable's declaration.",
         &RenderCallbackPanel::editSelected},
        {mOpen,
         "renderCallback.open",
         "Open the callback source or the C++ declaration.",
         &RenderCallbackPanel::openSelected},
        {mRemove,
         "renderCallback.remove",
         "Remove the selected declaration. Source files stay on disk.",
         &RenderCallbackPanel::removeSelected},
        {mAddSource,
         "renderCallback.addSource",
         "List variables that a C++ file declares with ludus-variable-v1 comments. That file stays their owner.",
         &RenderCallbackPanel::addDeclarationSource},
        {mRetry, "renderCallback.retry", "Run the failed callback again with its current inputs.", nullptr},
        {mReset, "renderCallback.reset", "Return every variable to its default and evaluate again.", nullptr},
        {mCheckPlayer,
         "renderCallback.checkPlayer",
         "Compare every value of the preview with the callbacks registered statically, as in a shipped player.",
         nullptr},
        {mRefresh, "renderCallback.refresh", "Read the declarations again.", &RenderCallbackPanel::Refresh},
    };
    for (const Command& command : commands)
    {
        command.Action->setObjectName(QString::fromLatin1(command.Name));
        command.Action->setToolTip(QString::fromLatin1(command.Help));
        if (command.Function != nullptr)
        {
            connect(command.Action, &QAction::triggered, this, command.Function);
        }
    }
    connect(mNewVariable, &QAction::triggered, this, [this]() { showVariableDialog({}); });
    connect(mRetry, &QAction::triggered, this, [this]() {
        bool isCallback = false;
        static_cast<void>(mPreview.Retry(getSelectedRow(isCallback).value(QStringLiteral("id")).toString()));
    });
    connect(mReset, &QAction::triggered, this, [this]() {
        if (mPreview.Reset() == true)
        {
            showStatus(QStringLiteral("Reset every variable to its default."));
        }
    });
    connect(mCheckPlayer, &QAction::triggered, this, [this]() {
        if (mPreview.CheckPlayerPath() == true && mPreview.GetState() == RenderCallbackPreviewState::Comparing)
        {
            showStatus(QStringLiteral("Comparing with the statically registered callbacks..."));
        }
    });
}

void RenderCallbackPanel::buildLayout()
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setSpacing(design::SPACING_SMALL);
    mTarget->setObjectName(QStringLiteral("renderCallbackTarget"));
    mTarget->setToolTip(QStringLiteral("World or scene, render graph and configuration that the callbacks serve."));
    ConfigureChoice(*mTarget, TARGET_CHARACTERS);
    QFormLayout* form = new QFormLayout;
    ConfigureForm(*form);
    form->addRow(QStringLiteral("&Target"), mTarget);
    layout->addLayout(form);

    mNew->setObjectName(QStringLiteral("renderCallbackNew"));
    mBuild->setObjectName(QStringLiteral("renderCallbackBuild"));
    mBuild->setProperty("visualRole", QStringLiteral("primary"));
    mRun->setObjectName(QStringLiteral("renderCallbackRun"));
    mCancel->setObjectName(QStringLiteral("renderCallbackCancel"));
    QToolButton* more = new QToolButton(this);
    more->setObjectName(QStringLiteral("renderCallbackMore"));
    more->setText(QStringLiteral("More"));
    more->setPopupMode(QToolButton::InstantPopup);
    QMenu* menu = new QMenu(more);
    menu->setToolTipsVisible(true);
    menu->addActions({mNewVariable, mAddSource});
    menu->addSeparator();
    menu->addActions({mOpen, mEditAction, mRemove});
    menu->addSeparator();
    menu->addActions({mRetry, mReset, mCheckPlayer, mRefresh});
    more->setMenu(menu);
    FlowLayout* buttons = new FlowLayout(nullptr, design::SPACING_SMALL);
    buttons->SetKeepsNaturalWidths(true);
    for (QWidget* button : {static_cast<QWidget*>(mNew),
                            static_cast<QWidget*>(mBuild),
                            static_cast<QWidget*>(mRun),
                            static_cast<QWidget*>(mCancel),
                            static_cast<QWidget*>(more)})
    {
        buttons->addWidget(button);
    }
    layout->addLayout(buttons);
    mStatus->setObjectName(QStringLiteral("renderCallbackStatus"));
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(mStatus);
    mRepairButton->setObjectName(QStringLiteral("renderCallbackRepair"));
    mRepairButton->hide();
    layout->addWidget(mRepairButton, 0, Qt::AlignLeft);

    QSplitter* splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);
    splitter->addWidget(mTree);
    splitter->addWidget(mTrace);
    splitter->setStretchFactor(0, DECLARATIONS_STRETCH);
    splitter->setStretchFactor(1, TRACE_STRETCH);
    mTree->header()->resizeSection(NAME_COLUMN, NAME_COLUMN_WIDTH);
    mTree->header()->resizeSection(VALUE_COLUMN, VALUE_COLUMN_WIDTH);
    mTree->header()->resizeSection(TYPE_COLUMN, TYPE_COLUMN_WIDTH);
    mTrace->header()->resizeSection(NAME_COLUMN, TRACE_COLUMN_WIDTH);
    mTrace->header()->resizeSection(TRACE_LABEL_COLUMN, TRACE_COLUMN_WIDTH);
    mTrace->header()->resizeSection(TRACE_VALUE_COLUMN, TRACE_VALUE_COLUMN_WIDTH);
    mTree->setContextMenuPolicy(Qt::CustomContextMenu);
    mTrace->setRootIsDecorated(false);
    layout->addWidget(splitter, 1);

    connect(mNew, &QPushButton::clicked, this, [this]() { showCallbackDialog({}); });
    connect(mBuild, &QPushButton::clicked, this, &RenderCallbackPanel::build);
    connect(mRun, &QPushButton::clicked, this, [this]() {
        bool isCallback = false;
        static_cast<void>(mPreview.Run(getSelectedRow(isCallback).value(QStringLiteral("id")).toString()));
    });
    connect(mCancel, &QPushButton::clicked, this, [this]() {
        if (mIsBuilding == true)
        {
            Q_EMIT BuildCancelRequested();
        }
        else
        {
            // A stopped check or comparison reports its own outcome.
            const bool isRunning = mPreview.GetState() == RenderCallbackPreviewState::Running;
            if (mPreview.Cancel() == true && isRunning == true)
            {
                showStatus(QStringLiteral("Stopped. Published values are unchanged."));
            }
        }
    });
    connect(mRepairButton, &QPushButton::clicked, this, &RenderCallbackPanel::runRepair);
    connect(mTarget, &QComboBox::activated, this, [this]() {
        // Another target has other values. The next build shows them.
        mPreview.Clear();
        mBuildEntries.clear();
        renderEntries();
        showStatus(QStringLiteral("Choose Build & Apply to preview this target."));
        renderActions();
    });
    connect(mTree, &QTreeWidget::itemSelectionChanged, this, &RenderCallbackPanel::renderActions);
    connect(mTree, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        if (item->data(NAME_COLUMN, ID_ROLE).toString().isEmpty() == false)
        {
            openSelected();
        }
    });
    connect(mTree, &QTreeWidget::customContextMenuRequested, this, [this, menu](const QPoint& position) {
        menu->popup(mTree->viewport()->mapToGlobal(position));
    });
    connect(mTrace, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        openSource(item->data(TRACE_SOURCE_COLUMN, FILE_ROLE).toString(),
                   item->data(TRACE_SOURCE_COLUMN, LINE_ROLE).toInt());
    });
}

void RenderCallbackPanel::SetProject(const QString& root, const QString& preset, const ToolingPaths& tooling)
{
    mTooling = tooling;
    if (mRoot == root && mPreset == preset)
    {
        return;
    }
    const bool isNewRoot = mRoot != root;
    mRoot = root;
    mPreset = preset;
    mPreview.Clear();
    mBuildEntries.clear();
    mIsBuilding = false;
    if (isNewRoot == true)
    {
        mJob.Cancel();
        mHasEdit = false;
        mShouldProbeRepair = false;
        mDescription = {};
        if (mDialog != nullptr)
        {
            mDialog->reject();
        }
    }
    showStatus({});
    renderTarget();
    renderTree();
    renderEntries();
    renderActions();
    mShouldDescribe = root.isEmpty() == false;
    if (isVisible() == true)
    {
        startNextJob();
    }
}

void RenderCallbackPanel::SetBuildBlocker(const QString& reason)
{
    if (mBuildBlocker != reason)
    {
        mBuildBlocker = reason;
        renderActions();
    }
}

void RenderCallbackPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    startNextJob();
}

void RenderCallbackPanel::Refresh()
{
    mShouldDescribe = mRoot.isEmpty() == false;
    startNextJob();
}

void RenderCallbackPanel::startNextJob()
{
    if (mJob.IsActive() == true || mRoot.isEmpty() == true)
    {
        return;
    }
    RenderGraphJobRequest request;
    request.Arguments.append(QStringLiteral("--project=") + mRoot);
    if (mHasEdit == true)
    {
        request.Action = QStringLiteral("edit-callbacks");
        request.StandardInput = QJsonDocument(mEdit).toJson(QJsonDocument::Compact);
        if (mJobKind == JobKind::ApplyEdit)
        {
            request.Arguments.append(QStringLiteral("--apply"));
        }
    }
    else if (mShouldDescribe == true)
    {
        mJobKind = JobKind::Describe;
        mShouldDescribe = false;
        request.Action = QStringLiteral("describe-callbacks");
    }
    else if (mShouldProbeRepair == true)
    {
        mJobKind = JobKind::ProbeRepair;
        mShouldProbeRepair = false;
        request.Action = QStringLiteral("edit-callbacks");
        request.StandardInput = QByteArrayLiteral("{\"action\":\"rebind\"}");
    }
    else
    {
        return;
    }
    if (mJob.Start(mTooling, request) == false)
    {
        mHasEdit = false;
        showStatus(QStringLiteral("The Ludus tools are missing. Set up the project to use the Logic window."),
                   Repair::SetUpProject);
    }
    renderActions();
}

void RenderCallbackPanel::finishJob(const RenderGraphJobResult& result)
{
    const JobKind kind = mJobKind;
    if (result.IsCancelled == true)
    {
        startNextJob();
        return;
    }
    if (kind == JobKind::PreviewEdit || kind == JobKind::ApplyEdit)
    {
        finishEdit(result);
    }
    else if (kind == JobKind::ProbeRepair)
    {
        if (result.IsSuccessful == true && result.Payload.value(QStringLiteral("callbacks"))
                                                   .toObject()
                                                   .value(QStringLiteral("changes"))
                                                   .toArray()
                                                   .isEmpty() == false)
        {
            showStatus(QStringLiteral("A C++ declaration changed, so callbacks still name its previous type, scope or "
                                      "unit."),
                       Repair::RepairBindings);
        }
    }
    else if (result.IsSuccessful == false)
    {
        showStatus(result.Message);
    }
    else
    {
        mDescription = result.Payload.value(QStringLiteral("callbacks")).toObject();
        const QJsonObject error = mDescription.value(QStringLiteral("error")).toObject();
        renderTarget();
        renderTree();
        if (error.isEmpty() == false)
        {
            showStatus(error.value(QStringLiteral("message")).toString(), Repair::OpenProblem);
            mShouldProbeRepair = true;
        }
        else if (mTarget->count() == 0)
        {
            showStatus(QStringLiteral("No World or scene in this project uses a project render graph. Create a render "
                                      "graph with File > New Render Graph, then bind it to a World in Project "
                                      "Settings."),
                       Repair::OpenProjectSettings);
        }
        else if (getPresetProblem().isEmpty() == false)
        {
            showStatus(getPresetProblem(), Repair::OpenProjectSettings);
        }
        else
        {
            const QString hint =
                QStringLiteral("This project has no render callbacks yet. Choose New C++ Callback to create one.");
            const bool hasCallbacks = mDescription.value(QStringLiteral("callbacks")).toArray().isEmpty() == false;
            if (hasCallbacks == false && GetStatus().isEmpty() == true)
            {
                showStatus(hint);
            }
            else if (hasCallbacks == true && GetStatus() == hint)
            {
                showStatus({});
            }
        }
    }
    startNextJob();
    renderActions();
}

void RenderCallbackPanel::SubmitEdit(const QJsonObject& edit, RenderCallbackEditDialog* dialogOrNull)
{
    if (mHasEdit == true)
    {
        if (dialogOrNull != nullptr)
        {
            dialogOrNull->ShowError(QStringLiteral("Another edit is being checked. Try again in a moment."));
        }
        return;
    }
    // A read in progress describes the project before this edit. It runs again afterwards.
    if (mJob.IsActive() == true)
    {
        mShouldDescribe = true;
        mJob.Cancel();
    }
    mEdit = edit;
    mDialog = dialogOrNull;
    mHasEdit = true;
    mJobKind = JobKind::PreviewEdit;
    startNextJob();
}

void RenderCallbackPanel::finishEdit(const RenderGraphJobResult& result)
{
    mHasEdit = false;
    if (result.IsSuccessful == false)
    {
        if (mDialog != nullptr)
        {
            mDialog->ShowError(result.Message);
        }
        else
        {
            showStatus(result.Message);
        }
        return;
    }
    const QJsonObject outcome = result.Payload.value(QStringLiteral("callbacks")).toObject();
    if (mJobKind == JobKind::PreviewEdit)
    {
        if (confirmEdit(outcome) == true)
        {
            mHasEdit = true;
            mJobKind = JobKind::ApplyEdit;
        }
        else if (mDialog != nullptr)
        {
            mDialog->ShowError(QStringLiteral("Nothing was changed."));
        }
        return;
    }
    if (mDialog != nullptr)
    {
        mDialog->accept();
    }
    mShouldDescribe = true;
    showStatus(QStringLiteral("%1 Choose Build & Apply to use the change.")
                   .arg(MakeStrings(outcome.value(QStringLiteral("changes")).toArray()).join(QLatin1Char(' '))));
    if (mEdit.value(QStringLiteral("action")).toString() != QStringLiteral("create-callback"))
    {
        return;
    }
    const QString created = mEdit.value(QStringLiteral("id")).toString();
    for (const QJsonValue& value :
         outcome.value(QStringLiteral("document")).toObject().value(QStringLiteral("attachments")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == created)
        {
            openSource(value.toObject().value(QStringLiteral("source")).toString(), 1);
        }
    }
}

bool RenderCallbackPanel::confirmEdit(const QJsonObject& preview)
{
    const QString action = mEdit.value(QStringLiteral("action")).toString();
    const QStringList resets = MakeStrings(preview.value(QStringLiteral("resets")).toArray());
    if (action.startsWith(QStringLiteral("remove-")) == false && action != QStringLiteral("rebind") &&
        resets.isEmpty() == true)
    {
        return true;
    }
    QMessageBox confirmation(QMessageBox::Question,
                             QStringLiteral("Change render declarations?"),
                             MakeStrings(preview.value(QStringLiteral("changes")).toArray()).join(QLatin1Char('\n')),
                             QMessageBox::Cancel,
                             mDialog != nullptr ? static_cast<QWidget*>(mDialog.data()) : this);
    confirmation.setObjectName(QStringLiteral("renderCallbackEditConfirmation"));
    confirmation.setTextFormat(Qt::PlainText);
    if (resets.isEmpty() == false)
    {
        confirmation.setInformativeText(
            QStringLiteral("The next Build & Apply resets the value of %1.").arg(resets.join(QStringLiteral(", "))));
    }
    QPushButton* accept = confirmation.addButton(action.startsWith(QStringLiteral("remove-")) == true
                                                     ? QStringLiteral("Remove")
                                                     : QStringLiteral("Change Declarations"),
                                                 QMessageBox::AcceptRole);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    const QString root = mRoot;
    confirmation.exec();
    // The project can close while the question is open.
    return confirmation.clickedButton() == accept && root == mRoot;
}

bool RenderCallbackPanel::confirmTrust()
{
    const QString path = QFileInfo(mRoot).canonicalFilePath();
    QStringList trusted = QSettings().value(QString::fromLatin1(TRUST_SETTING)).toStringList();
    if (trusted.contains(path) == true)
    {
        return true;
    }
    QMessageBox confirmation(
        QMessageBox::Warning,
        QStringLiteral("Build and run this project's code?"),
        QStringLiteral("Build & Apply compiles the C++ callbacks of %1 and runs them in a separate "
                       "process.")
            .arg(QDir::toNativeSeparators(path)),
        QMessageBox::Cancel,
        this);
    confirmation.setObjectName(QStringLiteral("renderCallbackTrustConfirmation"));
    confirmation.setTextFormat(Qt::PlainText);
    confirmation.setInformativeText(
        QStringLiteral("The process has your user account's access to files and the network. "
                       "Continue only if you trust the authors of this project. The Editor "
                       "remembers this choice for this folder."));
    QPushButton* accept = confirmation.addButton(QStringLiteral("Trust and Build"), QMessageBox::AcceptRole);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() != accept || QFileInfo(mRoot).canonicalFilePath() != path)
    {
        return false;
    }
    trusted.append(path);
    QSettings().setValue(QString::fromLatin1(TRUST_SETTING), trusted);
    return true;
}

void RenderCallbackPanel::build()
{
    if (mBuild->isEnabled() == false || confirmTrust() == false)
    {
        return;
    }
    const QJsonObject choice = mTarget->currentData().toJsonObject();
    static_cast<void>(mPreview.Cancel());
    Q_EMIT BuildRequested(
    {
        .Kind = choice.value(QStringLiteral("kind")).toString(),
        .Path = choice.value(QStringLiteral("path")).toString(),
        .Graph = choice.value(QStringLiteral("graph")).toString(),
        .Configuration = choice.value(QStringLiteral("configuration")).toString(),
    });
}

void RenderCallbackPanel::ShowBuildStarted()
{
    mIsBuilding = true;
    showStatus(QStringLiteral("Building the callbacks..."));
    renderActions();
}

void RenderCallbackPanel::ShowBuildFinished(const RenderCallbackBuildResult& result)
{
    mIsBuilding = false;
    mShouldDescribe = true;
    mBuildEntries = ParseBuildErrorEntries(result.Output);
    for (ErrorListEntry& entry : mBuildEntries)
    {
        entry.Producer = ErrorListProducer::RenderCallback;
        entry.Origin = QStringLiteral("Render callback");
        const QString relative = QDir(mRoot).relativeFilePath(entry.File);
        entry.File = relative.startsWith(QStringLiteral("..")) == true ? entry.File : relative;
    }
    const QString suffix = mPreview.GetGenerationOrNull() == nullptr
                               ? QString()
                               : QStringLiteral(" The last accepted build stays active.");
    if (result.IsSuccessful == true)
    {
        mBuildSummary =
            result.Build.IsReused == true
                ? QStringLiteral("Applied the unchanged build in %1 s.")
                      .arg(DescribeSeconds(result.Build.ConfigureMilliseconds + result.Build.BuildMilliseconds))
                : QStringLiteral("Applied a %1 build in %2 s.")
                      .arg(result.Build.IsCold == true ? QStringLiteral("full") : QStringLiteral("changed"),
                           DescribeSeconds(result.Build.ConfigureMilliseconds + result.Build.BuildMilliseconds));
        showStatus(QStringLiteral("Starting the callbacks..."));
        mPreview.Apply(result.Build.Directory);
    }
    else if (result.IsCancelled == true)
    {
        showStatus(QStringLiteral("Build cancelled.") + suffix);
    }
    else
    {
        int32 errors = 0;
        for (const ErrorListEntry& entry : mBuildEntries)
        {
            errors += entry.Severity == ErrorListSeverity::Error ? 1 : 0;
        }
        if (errors != 0)
        {
            showStatus(QStringLiteral("The callbacks did not compile: %1 error(s) in the Error List.").arg(errors) +
                           suffix,
                       Repair::OpenProblem);
        }
        else
        {
            const Repair repair = result.Code == ResultCode::MissingTools ||
                                          result.Code == ResultCode::BootstrapStale ||
                                          result.Code == ResultCode::ConfigureFailed
                                      ? Repair::SetUpProject
                                      : Repair::None;
            showStatus((result.Message.isEmpty() == true ? QStringLiteral("The build failed. Open Output for its text.")
                                                         : result.Message) +
                           suffix,
                       repair);
            mShouldProbeRepair = true;
        }
    }
    renderEntries();
    startNextJob();
    renderActions();
}

void RenderCallbackPanel::renderEntries()
{
    QList<ErrorListEntry> entries = mBuildEntries;
    const RenderCallbackGeneration* generationOrNull = mPreview.GetGenerationOrNull();
    if (generationOrNull != nullptr)
    {
        const callbacks::Session& session = *mPreview.GetSessionOrNull();
        for (qsizetype index = 0; index < generationOrNull->GetOperations().size(); ++index)
        {
            const RenderCallbackOperation& operation = generationOrNull->GetOperations().at(index);
            const uint32 position = static_cast<uint32>(index);
            if (operation.IsNative == false || session.GetOperationState(position) != callbacks::OperationState::Failed)
            {
                continue;
            }
            const callbacks::Status& status = session.GetOperationStatus(position);
            const QString file = MakeText(status.File.GetView());
            ErrorListEntry entry;
            entry.Severity = ErrorListSeverity::Error;
            entry.Producer = ErrorListProducer::RenderCallback;
            entry.Description = QStringLiteral("%1: %2").arg(operation.Id, MakeText(status.Message.GetView()));
            entry.File = file.isEmpty() == true ? operation.Source : file;
            entry.Location = QString::number(file.isEmpty() == true ? operation.Line : static_cast<int32>(status.Line));
            entry.Origin = QStringLiteral("Render callback");
            entries.append(entry);
        }
    }
    for (qsizetype index = 0; index < entries.size(); ++index)
    {
        entries[index].SourceIndex = static_cast<int32>(index);
    }
    mEntries = entries;
    Q_EMIT ProblemsChanged();
}

void RenderCallbackPanel::ActivateEntry(int32 index)
{
    if (index >= 0 && index < mEntries.size())
    {
        const ErrorListEntry& entry = mEntries.at(index);
        openSource(entry.File, entry.Location.section(QLatin1Char(':'), 0, 0).toInt());
    }
}

void RenderCallbackPanel::openSource(const QString& file, int32 line)
{
    if (file.isEmpty() == true || mRoot.isEmpty() == true)
    {
        return;
    }
    const QString path = QDir(mRoot).absoluteFilePath(file);
    if (OpenGeneratedReference(path, line) == false)
    {
        Q_EMIT SourceRequested(path, line);
    }
}

bool RenderCallbackPanel::OpenGeneratedReference(const QString& path, int32 line)
{
    if (mRoot.isEmpty() == true)
    {
        return false;
    }
    // A failed build has newer generated files than the accepted generation, so read the manifest beside the file.
    const QString base = QFileInfo(mRoot).canonicalFilePath() + QStringLiteral("/.ludus/render-callbacks/");
    const QString file = QFileInfo(path).exists() == true ? QFileInfo(path).canonicalFilePath() : path;
    const QString marker = QStringLiteral("/generated/");
    const qsizetype end = file.startsWith(base) == true ? file.indexOf(marker, base.size()) : -1;
    if (end < 0)
    {
        return false;
    }
    QString error;
    const foundation::core::UniquePtr<RenderCallbackGeneration> generation =
        RenderCallbackGeneration::Load(file.left(end) + marker, error);
    const RenderCallbackReference* referenceOrNull =
        generation.Get() == nullptr ? nullptr : generation->FindReferenceOrNull(file.mid(end + marker.size()), line);
    if (referenceOrNull == nullptr)
    {
        return false;
    }
    if (referenceOrNull->IsOperation == true)
    {
        const RenderCallbackOperation& operation =
            generation->GetOperations().at(generation->FindOperation(referenceOrNull->Id));
        Q_EMIT SourceRequested(QDir(mRoot).absoluteFilePath(operation.Source), operation.Line);
        return true;
    }
    const RenderCallbackVariable& variable =
        generation->GetVariables().at(generation->FindVariable(referenceOrNull->Id));
    if (variable.Owner != QString::fromLatin1(PROJECT_OWNER))
    {
        Q_EMIT SourceRequested(QDir(mRoot).absoluteFilePath(variable.Owner), variable.Line);
    }
    else if (SelectItem(variable.Id) == true)
    {
        showStatus(QStringLiteral("%1 is declared here. Choose More > Edit to change it.").arg(variable.Id));
    }
    return true;
}

QString RenderCallbackPanel::GetStatus() const
{
    return mStatus->text();
}

void RenderCallbackPanel::showStatus(const QString& text, Repair repair)
{
    mStatus->setText(text);
    mStatus->setVisible(text.isEmpty() == false);
    mRepair = repair;
    mRepairButton->setVisible(repair != Repair::None);
    switch (repair)
    {
        case Repair::None:
            break;
        case Repair::SetUpProject:
            mRepairButton->setText(QStringLiteral("Set Up Project..."));
            break;
        case Repair::OpenProjectSettings:
            mRepairButton->setText(QStringLiteral("Open Project Settings"));
            break;
        case Repair::RepairBindings:
            mRepairButton->setText(QStringLiteral("Update Callbacks..."));
            break;
        case Repair::OpenProblem:
            mRepairButton->setText(QStringLiteral("Open Source"));
            break;
    }
}

void RenderCallbackPanel::runRepair()
{
    switch (mRepair)
    {
        case Repair::None:
            break;
        case Repair::SetUpProject:
            Q_EMIT ProjectSetupRequested();
            break;
        case Repair::OpenProjectSettings:
            Q_EMIT ProjectSettingsRequested();
            break;
        case Repair::RepairBindings:
            SubmitEdit({{QStringLiteral("action"), QStringLiteral("rebind")}});
            break;
        case Repair::OpenProblem: {
            for (const ErrorListEntry& entry : mEntries)
            {
                if (entry.Severity == ErrorListSeverity::Error)
                {
                    ActivateEntry(entry.SourceIndex);
                    return;
                }
            }
            const QJsonObject error = mDescription.value(QStringLiteral("error")).toObject();
            openSource(error.value(QStringLiteral("source")).toString(QString::fromLatin1(DECLARATION_FILE)),
                       error.value(QStringLiteral("line")).toInt());
            break;
        }
    }
}

QString RenderCallbackPanel::getPresetProblem() const
{
    static const QStringList LIVE_PRESETS{QStringLiteral("linux-clang-debug"),
                                          QStringLiteral("linux-clang-development"),
                                          QStringLiteral("macos-clang-debug"),
                                          QStringLiteral("macos-clang-development"),
                                          QStringLiteral("windows-msvc-debug"),
                                          QStringLiteral("windows-msvc-development")};
    return LIVE_PRESETS.contains(mPreset) == true
               ? QString()
               : QStringLiteral(
                     "%1 cannot run a native preview. Select a native Debug or Development preset in Project "
                     "Settings.")
                     .arg(mPreset);
}

void RenderCallbackPanel::renderTarget()
{
    const QSignalBlocker blocker(mTarget);
    const QVariant previous = mTarget->currentData();
    mTarget->clear();
    for (const QJsonValue& value : mDescription.value(QStringLiteral("choices")).toArray())
    {
        const QJsonObject choice = value.toObject();
        mTarget->addItem(QStringLiteral("%1 — %2, %3")
                             .arg(choice.value(QStringLiteral("path")).toString(),
                                  choice.value(QStringLiteral("graph")).toString(),
                                  choice.value(QStringLiteral("configuration")).toString()),
                         choice);
        if (QVariant(choice) == previous)
        {
            mTarget->setCurrentIndex(mTarget->count() - 1);
        }
    }
}

QString RenderCallbackPanel::describeOperation(const QString& id) const
{
    const RenderCallbackGeneration* generationOrNull = mPreview.GetGenerationOrNull();
    const int32 index = generationOrNull == nullptr ? -1 : generationOrNull->FindOperation(id);
    if (index < 0)
    {
        return QStringLiteral("Not built");
    }
    if (generationOrNull->GetOperations().at(index).IsNative == false)
    {
        return QStringLiteral("Luau callbacks do not run in this preview");
    }
    const callbacks::Session& session = *mPreview.GetSessionOrNull();
    const callbacks::Status& status = session.GetOperationStatus(static_cast<uint32>(index));
    switch (session.GetOperationState(static_cast<uint32>(index)))
    {
        case callbacks::OperationState::NotRun:
            return QStringLiteral("Not run");
        case callbacks::OperationState::Running:
            return QStringLiteral("Running");
        case callbacks::OperationState::Ready:
            return QStringLiteral("Ready");
        case callbacks::OperationState::Blocked:
            return QStringLiteral("Waiting for an input");
        case callbacks::OperationState::Failed:
            break;
    }
    const QString message = MakeText(status.Message.GetView());
    switch (status.Code)
    {
        case callbacks::Outcome::InvalidInput:
            return QStringLiteral("Invalid input: %1").arg(message);
        case callbacks::Outcome::Unresolved:
            return QStringLiteral("Unresolved: %1").arg(message);
        case callbacks::Outcome::Ready:
        case callbacks::Outcome::Failed:
            break;
    }
    return QStringLiteral("Failed: %1").arg(message);
}

void RenderCallbackPanel::addCallbackRows()
{
    QTreeWidgetItem* group = new QTreeWidgetItem(mTree, {QStringLiteral("Callbacks")});
    group->setFlags(Qt::ItemIsEnabled);
    for (const QJsonValue& value : mDescription.value(QStringLiteral("callbacks")).toArray())
    {
        const QJsonObject row = value.toObject();
        const QString id = row.value(QStringLiteral("id")).toString();
        const QString source = row.value(QStringLiteral("source")).toString();
        const QString state = describeOperation(id);
        QTreeWidgetItem* item = new QTreeWidgetItem(
            group,
            {id, state, DescribeRenderCallbackCadence(row.value(QStringLiteral("cadence")).toString()), source});
        item->setData(NAME_COLUMN, ID_ROLE, id);
        item->setData(NAME_COLUMN, CALLBACK_ROLE, true);
        item->setToolTip(VALUE_COLUMN, state);
        item->setToolTip(OWNER_COLUMN, source);
        QStringList access;
        for (const QJsonValue& binding : row.value(QStringLiteral("bindings")).toArray())
        {
            const QJsonObject request = binding.toObject();
            const QString kind = request.value(QStringLiteral("access")).toString();
            access.append(QStringLiteral("%1 %2").arg(kind == QStringLiteral("Write") ? QStringLiteral("Writes")
                                                      : kind == QStringLiteral("Previous")
                                                          ? QStringLiteral("Reads previous")
                                                          : QStringLiteral("Reads"),
                                                      request.value(QStringLiteral("id")).toString()));
        }
        item->setToolTip(NAME_COLUMN, access.join(QLatin1Char('\n')));
    }
    group->setExpanded(true);
}

void RenderCallbackPanel::addVariableRows()
{
    QTreeWidgetItem* group = new QTreeWidgetItem(mTree, {QStringLiteral("Variables")});
    group->setFlags(Qt::ItemIsEnabled);
    const RenderCallbackGeneration* generationOrNull = mPreview.GetGenerationOrNull();
    for (const QJsonValue& value : mDescription.value(QStringLiteral("variables")).toArray())
    {
        const QJsonObject row = value.toObject();
        const QString id = row.value(QStringLiteral("id")).toString();
        const QString owner = row.value(QStringLiteral("owner")).toString();
        const int32 slot = generationOrNull == nullptr ? -1 : generationOrNull->FindVariable(id);
        QString text = slot < 0 ? QString() : mPreview.DescribeValue(id);
        if (slot >= 0)
        {
            const runtime::variables::State state =
                mPreview.GetSessionOrNull()->GetSlotState(static_cast<uint32>(slot));
            if (text.isEmpty() == true)
            {
                text = QStringLiteral("No value yet");
            }
            else if (state != runtime::variables::State::Ready)
            {
                text += QStringLiteral(" (previous value)");
            }
        }
        const QString unit = row.value(QStringLiteral("unit")).toString();
        const QString type = row.value(QStringLiteral("short_type")).toString(QStringLiteral("Record")) +
                             (unit.isEmpty() == true ? QString() : QStringLiteral(", %1").arg(unit));
        const QString place = owner == QString::fromLatin1(PROJECT_OWNER)
                                  ? QStringLiteral("Editor")
                                  : MakeLocation(owner, row.value(QStringLiteral("line")).toInt());
        QTreeWidgetItem* item = new QTreeWidgetItem(group, {id, text, type, place});
        item->setData(NAME_COLUMN, ID_ROLE, id);
        item->setData(NAME_COLUMN, CALLBACK_ROLE, false);
        item->setToolTip(NAME_COLUMN,
                         QStringLiteral("%1 / %2, one value per %3")
                             .arg(row.value(QStringLiteral("namespace")).toString(),
                                  row.value(QStringLiteral("name")).toString(),
                                  row.value(QStringLiteral("scope")).toString()));
        item->setToolTip(VALUE_COLUMN, text);
        item->setToolTip(OWNER_COLUMN, place);
    }
    group->setExpanded(true);
}

void RenderCallbackPanel::renderTree()
{
    bool isCallback = false;
    const QString selected = getSelectedRow(isCallback).value(QStringLiteral("id")).toString();
    {
        const QSignalBlocker blocker(mTree);
        mTree->clear();
        if (mDescription.isEmpty() == false)
        {
            addCallbackRows();
            addVariableRows();
        }
    }
    if (selected.isEmpty() == false)
    {
        static_cast<void>(SelectItem(selected));
    }
}

void RenderCallbackPanel::renderTrace()
{
    mTrace->clear();
    for (const RenderCallbackTrace& trace : mPreview.GetTrace())
    {
        QTreeWidgetItem* item =
            new QTreeWidgetItem(mTrace,
                                {trace.Operation.isEmpty() == true ? QStringLiteral("Project output") : trace.Operation,
                                 trace.Label,
                                 trace.Value,
                                 MakeLocation(trace.File, trace.Line)});
        item->setToolTip(TRACE_LABEL_COLUMN, trace.Label);
        item->setToolTip(TRACE_VALUE_COLUMN, trace.Value);
        item->setData(TRACE_SOURCE_COLUMN, FILE_ROLE, trace.File);
        item->setData(TRACE_SOURCE_COLUMN, LINE_ROLE, trace.Line);
    }
}

bool RenderCallbackPanel::SelectItem(const QString& id)
{
    for (int group = 0; group < mTree->topLevelItemCount(); ++group)
    {
        QTreeWidgetItem* parent = mTree->topLevelItem(group);
        for (int row = 0; row < parent->childCount(); ++row)
        {
            if (parent->child(row)->data(NAME_COLUMN, ID_ROLE).toString() == id)
            {
                mTree->setCurrentItem(parent->child(row));
                return true;
            }
        }
    }
    return false;
}

QJsonObject RenderCallbackPanel::getSelectedRow(bool& outIsCallback) const
{
    const QList<QTreeWidgetItem*> selected = mTree->selectedItems();
    if (selected.isEmpty() == true)
    {
        return {};
    }
    const QString id = selected.first()->data(NAME_COLUMN, ID_ROLE).toString();
    outIsCallback = selected.first()->data(NAME_COLUMN, CALLBACK_ROLE).toBool();
    const QString table = outIsCallback == true ? QStringLiteral("callbacks") : QStringLiteral("variables");
    for (const QJsonValue& value : mDescription.value(table).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == id)
        {
            return value.toObject();
        }
    }
    return {};
}

void RenderCallbackPanel::renderActions()
{
    bool isCallback = false;
    const QJsonObject row = getSelectedRow(isCallback);
    const QString id = row.value(QStringLiteral("id")).toString();
    const RenderCallbackPreviewState state = mPreview.GetState();
    const bool isReady = state == RenderCallbackPreviewState::Ready && mIsBuilding == false;
    const bool hasTarget = mTarget->currentIndex() >= 0;
    const QJsonArray declared = mDescription.value(QStringLiteral("callbacks")).toArray();
    const RenderCallbackGeneration* generationOrNull = mPreview.GetGenerationOrNull();
    const int32 operation =
        isCallback == true && generationOrNull != nullptr ? generationOrNull->FindOperation(id) : -1;
    const bool isRunnable =
        isReady == true && operation >= 0 && generationOrNull->GetOperations().at(operation).IsNative == true;

    QString blocker = mBuildBlocker;
    if (mRoot.isEmpty() == true)
    {
        blocker = QStringLiteral("Open a project first.");
    }
    else if (hasTarget == false)
    {
        blocker = QStringLiteral("Bind a project render graph to a World or scene first.");
    }
    else if (declared.isEmpty() == true)
    {
        blocker = QStringLiteral("Choose New C++ Callback first.");
    }
    else if (getPresetProblem().isEmpty() == false)
    {
        blocker = getPresetProblem();
    }
    mBuild->setEnabled(blocker.isEmpty() == true && mIsBuilding == false && mHasEdit == false);
    mBuild->setToolTip(
        blocker.isEmpty() == true
            ? QStringLiteral("Save open code, compile the callbacks with the project's SDK and run them in "
                             "a separate process.")
            : blocker);
    mNew->setEnabled(hasTarget);
    mNew->setToolTip(hasTarget == true ? QStringLiteral("Create a C++ callback with typed inputs and outputs.")
                                       : QStringLiteral("Bind a project render graph to a World or scene first."));
    mTarget->setEnabled(mIsBuilding == false);
    mRun->setEnabled(isRunnable);
    mRun->setToolTip(isRunnable == true ? QStringLiteral("Run %1 and the callbacks that use its results.").arg(id)
                                        : QStringLiteral("Select a built callback to run it."));
    mCancel->setEnabled(mIsBuilding == true || state == RenderCallbackPreviewState::Checking ||
                        state == RenderCallbackPreviewState::Running || state == RenderCallbackPreviewState::Comparing);
    mRetry->setEnabled(isRunnable == true && mPreview.GetSessionOrNull()->GetOperationState(
                                                 static_cast<uint32>(operation)) == callbacks::OperationState::Failed);
    mReset->setEnabled(isReady);
    mCheckPlayer->setEnabled(isReady);
    mNewVariable->setEnabled(mRoot.isEmpty() == false);
    mAddSource->setEnabled(mRoot.isEmpty() == false);
    mRefresh->setEnabled(mRoot.isEmpty() == false);
    mEditAction->setEnabled(id.isEmpty() == false);
    mOpen->setEnabled(id.isEmpty() == false);
    mRemove->setEnabled(id.isEmpty() == false);
}

void RenderCallbackPanel::openDialog(RenderCallbackEditDialog* dialog)
{
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &RenderCallbackEditDialog::Submitted, this, [this, dialog](const QJsonObject& edit) {
        SubmitEdit(edit, dialog);
    });
    dialog->open();
}

void RenderCallbackPanel::showCallbackDialog(const QString& callback)
{
    openDialog(new RenderCallbackDialog(mDescription, mTarget->currentData().toJsonObject(), callback, this));
}

void RenderCallbackPanel::showVariableDialog(const QJsonObject& variable)
{
    openDialog(new RenderVariableDialog(mDescription, variable, this));
}

void RenderCallbackPanel::editSelected()
{
    bool isCallback = false;
    const QJsonObject row = getSelectedRow(isCallback);
    if (isCallback == true)
    {
        showCallbackDialog(row.value(QStringLiteral("id")).toString());
    }
    else if (row.value(QStringLiteral("owner")).toString() == QString::fromLatin1(PROJECT_OWNER))
    {
        showVariableDialog(row);
    }
    else if (row.isEmpty() == false)
    {
        // The C++ file owns the declaration, so that is where it changes.
        openSelected();
        showStatus(QStringLiteral("%1 is declared in %2. Edit it there, then choose Build & Apply.")
                       .arg(row.value(QStringLiteral("id")).toString(), row.value(QStringLiteral("owner")).toString()));
    }
}

void RenderCallbackPanel::openSelected()
{
    bool isCallback = false;
    const QJsonObject row = getSelectedRow(isCallback);
    const int32 line = row.value(QStringLiteral("line")).toInt();
    if (isCallback == true)
    {
        openSource(row.value(QStringLiteral("source")).toString(), line);
    }
    else if (row.value(QStringLiteral("owner")).toString() == QString::fromLatin1(PROJECT_OWNER))
    {
        showVariableDialog(row);
    }
    else
    {
        openSource(row.value(QStringLiteral("owner")).toString(), line);
    }
}

void RenderCallbackPanel::removeSelected()
{
    bool isCallback = false;
    const QJsonObject row = getSelectedRow(isCallback);
    const QString owner = row.value(QStringLiteral("owner")).toString();
    if (row.isEmpty() == true)
    {
        return;
    }
    if (isCallback == false && owner != QString::fromLatin1(PROJECT_OWNER))
    {
        SubmitEdit({{QStringLiteral("action"), QStringLiteral("remove-source")}, {QStringLiteral("source"), owner}});
        return;
    }
    SubmitEdit({{QStringLiteral("action"),
                 isCallback == true ? QStringLiteral("remove-callback") : QStringLiteral("remove-variable")},
                {QStringLiteral("id"), row.value(QStringLiteral("id"))}});
}

void RenderCallbackPanel::addDeclarationSource()
{
    const QString path = QFileDialog::getOpenFileName(this,
                                                      QStringLiteral("Read Declarations from C++"),
                                                      mRoot,
                                                      QStringLiteral("C++ sources (*.cpp)"));
    if (path.isEmpty() == true)
    {
        return;
    }
    const QString relative = QDir(mRoot).relativeFilePath(path);
    if (relative.startsWith(QStringLiteral("..")) == true || QDir::isAbsolutePath(relative) == true)
    {
        showStatus(QStringLiteral("Choose a file inside the project folder."));
        return;
    }
    SubmitEdit({{QStringLiteral("action"), QStringLiteral("add-source")}, {QStringLiteral("source"), relative}});
}
} // namespace ludus::editor
