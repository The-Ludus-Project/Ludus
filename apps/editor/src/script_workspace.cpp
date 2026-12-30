#include "internal/script_workspace.h"
#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_reference_assistance.h"
#include "internal/editor_file_write.h"
#include "internal/editor_icons.h"
#include "internal/flow_layout.h"
#include "internal/item_selection.h"
#include "internal/luau_script_references.h"
#include "internal/play_capture_panel.h"
#include "internal/script_language_service.h"
#include "internal/state_view.h"

#include "design_tokens.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/sort.hpp>

#include <utility>

#include <QAbstractItemDelegate>
#include <QAction>
#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QTabBar>
#include <QTableWidget>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
/// Largest script source, sidecar or evidence file the workspace reads.
constexpr qint64 MAX_SCRIPT_DOCUMENT_BYTES = 131072;
/// Longest accepted script project name, in UTF-16 code units.
constexpr qsizetype MAX_SCRIPT_NAME_CHARACTERS = 64;
/// Script project names are ASCII; code points from here on are rejected.
constexpr char16_t FIRST_NON_ASCII_CODE_POINT = 128;
/// Members of a `ludus.scripts.json` sidecar: version, name, contract and package.
constexpr qsizetype SCRIPT_SIDECAR_FIELD_COUNT = 4;
/// Rows of header height the editor pane keeps, so the script text never collapses to a line or two.
constexpr foundation::int32 EDITOR_PANE_MINIMUM_ROWS = 4;
/// Rows of row height the call stack and variables keep, so their headers never collapse to a sliver.
constexpr foundation::int32 DEBUG_INSPECTION_MINIMUM_ROWS = 8;
/// Control rows the expanded debugger and replay pane keeps before it scrolls.
constexpr foundation::int32 TOOLS_PANE_EXPANDED_ROWS = 5;
/// Indices of the lower pane's tabs.
constexpr foundation::int32 DEBUGGER_TAB = 0;
constexpr foundation::int32 REPLAY_TAB = 1;
/// Shares of the splitter when a lower group is expanded: the editor keeps the larger share.
constexpr foundation::int32 EDITOR_EXPANDED_SHARE = 3;
constexpr foundation::int32 TOOLS_EXPANDED_SHARE = 2;
constexpr foundation::int32 SPLITTER_SHARES = EDITOR_EXPANDED_SHARE + TOOLS_EXPANDED_SHARE;
/// What a disabled control says while no script is chosen.
const QString NO_SCRIPT_TOOLTIP = QStringLiteral("Choose a script first. This needs a script to act on.");
QByteArray Read(const QString& path)
{
    QFile file(path);
    if (QFileInfo(path).isSymLink() || file.open(QIODevice::ReadOnly) == false ||
        file.size() > MAX_SCRIPT_DOCUMENT_BYTES)
    {
        return {};
    }
    return file.readAll();
}
QString Within(const QString& root, const QString& relative)
{
    if (relative.isEmpty() || QDir::isAbsolutePath(relative))
    {
        return {};
    }
    const QFileInfo info(QDir(root).filePath(relative));
    const auto path = info.canonicalFilePath();
    const auto base = QFileInfo(root).canonicalFilePath();
    return info.isSymLink() == false && path.startsWith(base + QLatin1Char('/')) ? path : QString();
}
QJsonObject Object(const QByteArray& bytes)
{
    return QJsonDocument::fromJson(bytes).object();
}
} // namespace
ScriptWorkspace::ScriptWorkspace(EditorController* controller, QWidget* parent)
    : QWidget(parent), Controller_(controller)
{
    setObjectName(QStringLiteral("scriptWorkspace"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setSpacing(design::SPACING_SMALL);
    Assets_ = new QComboBox(this);
    Assets_->setObjectName(QStringLiteral("scriptAssets"));
    layout->addWidget(Assets_);
    // The asset actions wrap onto another row in a narrow window instead of clipping their labels.
    mAssetActions = new QWidget(this);
    mAssetActions->setObjectName(QStringLiteral("scriptAssetActions"));
    FlowLayout* actions = new FlowLayout(mAssetActions, design::SPACING_SMALL);
    actions->setContentsMargins(0, 0, 0, 0);
    actions->SetKeepsNaturalWidths(true);
    auto button = [this, actions](const QString& text, auto callback) {
        auto* value = new QPushButton(text, this);
        actions->addWidget(value);
        mScriptControls.append(value);
        connect(value, &QPushButton::clicked, this, callback);
        return value;
    };
    button(QStringLiteral("Save asset"), [this]() { (void)Save(); });
    button(QStringLiteral("Reload asset"), [this]() { OpenSelected(); });
    button(QStringLiteral("Undo"), [this]() { History(false); });
    button(QStringLiteral("Redo"), [this]() { History(true); });
    Cook_ = button(QStringLiteral("Cook scripts"), [this]() {
        if (Dirty_ == false)
        {
            Controller_->CookScripts();
        }
    });
    Reload_ = button(QStringLiteral("Build / Reload"), [this]() {
        if (Dirty_ == false)
        {
            if (Controller_->CanBuildReload())
            {
                Controller_->BuildReload();
            }
            else if (Controller_->Caps().CanBuild)
            {
                Controller_->Build();
            }
        }
    });
    layout->addWidget(mAssetActions);
    // The editor sits above the debugger and replay panels in a splitter, so it keeps most of the height and the
    // panels below can be dragged taller or scrolled instead of being crushed to slivers.
    mSplitter = new QSplitter(Qt::Vertical, this);
    mSplitter->setObjectName(QStringLiteral("scriptSplitter"));
    mSplitter->setChildrenCollapsible(false);
    layout->addWidget(mSplitter, 1);
    QWidget* editorPane = new QWidget(mSplitter);
    editorPane->setObjectName(QStringLiteral("scriptEditorPane"));
    QVBoxLayout* editorLayout = new QVBoxLayout(editorPane);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->setSpacing(design::SPACING_SMALL);
    mSplitter->addWidget(editorPane);
    Text_ = new CodeEditor(editorPane);
    Text_->setObjectName(QStringLiteral("scriptText"));
    Text_->SetLanguage(CodeLanguage::Luau);
    SourceController_ = new CodeDocumentController(*Text_, this);
    editorLayout->addWidget(Text_, 1);
    // With no script chosen the code editor would be a blank page with a lone line number, so a state view
    // takes its place and says what to do (the same pattern as the Project Explorer with no project).
    mEmptyPage = new QWidget(editorPane);
    mEmptyPage->setObjectName(QStringLiteral("scriptEmptyPage"));
    QVBoxLayout* emptyPageLayout = new QVBoxLayout(mEmptyPage);
    emptyPageLayout->setContentsMargins(design::SPACING_SMALL,
                                        design::SPACING_EXTRA_LARGE,
                                        design::SPACING_SMALL,
                                        design::SPACING_SMALL);
    mEmptyState = new StateView(mEmptyPage);
    mEmptyState->setObjectName(QStringLiteral("scriptEmptyState"));
    // In a row, not aligned, so the wrapped text gets the height it needs at the panel's width.
    QHBoxLayout* emptyStateRow = new QHBoxLayout;
    emptyStateRow->addStretch();
    emptyStateRow->addWidget(mEmptyState, 1);
    emptyStateRow->addStretch();
    emptyPageLayout->addStretch();
    emptyPageLayout->addLayout(emptyStateRow);
    emptyPageLayout->addStretch();
    connect(mEmptyState, &StateView::ActionTriggered, this, &ScriptWorkspace::NewScriptRequested);
    editorLayout->addWidget(mEmptyPage, 1);
    Assistance_ = new ScriptLanguageService(*Text_,
                                            *SourceController_,
                                            {
                                                .PythonPath = Controller_->Tooling().PythonPath,
                                                .ToolingRoot = Controller_->Tooling().ToolingRoot,
                                            });
    LanguageTools_ = new QToolButton(this);
    LanguageTools_->setText(QStringLiteral("Luau tools"));
    actions->addWidget(LanguageTools_);
    connect(LanguageTools_, &QToolButton::clicked, this, [this]() { Assistance_->ShowTools(*LanguageTools_); });
    QPushButton* example = button(QStringLiteral("Binding example"), [this]() {
        Assistance_->ShowBindingExample(*this, Controller_->State().EnginePin.Installation);
    });
    example->setObjectName(QStringLiteral("scriptBindingExample"));
    mUsedByActionOrNull = new QAction(QStringLiteral("Used By"), Text_);
    mUsedByActionOrNull->setObjectName(QStringLiteral("codeEditor.scriptUsedBy"));
    mUsedByActionOrNull->setToolTip(
        QStringLiteral("List the Worlds and scripts that use the asset or entity reference at the caret."));
    mUsedByActionOrNull->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    Text_->addAction(mUsedByActionOrNull);
    connect(mUsedByActionOrNull, &QAction::triggered, this, [this]() {
        QString message;
        if (ShowUsedByAtCaret(message) == false && message.isEmpty() == false)
        {
            Status_->setText(message);
        }
    });
    QLabel* languageStatus = new QLabel(editorPane);
    languageStatus->setObjectName(QStringLiteral("scriptLanguageStatus"));
    languageStatus->setWordWrap(true);
    editorLayout->addWidget(languageStatus);
    connect(Text_, &CodeEditor::LanguageServerStatusChanged, this, [this, languageStatus]() {
        languageStatus->setText(Text_->GetLanguageServerStatus());
        languageStatus->setVisible(languageStatus->text().isEmpty() == false);
    });
    languageStatus->hide();
    Nodes_ = new QTableWidget(editorPane);
    ConfigureItemSelection(*Nodes_);
    Nodes_->setObjectName(QStringLiteral("scriptNodes"));
    Nodes_->setColumnCount(4);
    Nodes_->setHorizontalHeaderLabels({QStringLiteral("Node ID"),
                                       QStringLiteral("Kind"),
                                       QStringLiteral("Value"),
                                       QStringLiteral("Ordered children")});
    Nodes_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    Nodes_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    editorLayout->addWidget(Nodes_, 1);
    mShowGeneratedSource = new QPushButton(QStringLiteral("Show Generated Luau"), editorPane);
    editorLayout->addWidget(mShowGeneratedSource, 0, Qt::AlignLeft);
    editorPane->setMinimumHeight(design::SIZE_HEADER * EDITOR_PANE_MINIMUM_ROWS);

    // Lower pane: the debugger and the replay controls share one tab bar, leaving the editor most of the height.
    mToolsPane = new QWidget(mSplitter);
    mToolsPane->setObjectName(QStringLiteral("scriptToolsPane"));
    mSplitter->addWidget(mToolsPane);
    QVBoxLayout* lowerLayout = new QVBoxLayout(mToolsPane);
    lowerLayout->setContentsMargins(0, 0, 0, 0);
    lowerLayout->setSpacing(design::SPACING_EXTRA_SMALL);
    QHBoxLayout* tabsRow = new QHBoxLayout;
    tabsRow->setContentsMargins(0, 0, 0, 0);
    tabsRow->setSpacing(design::SPACING_EXTRA_SMALL);
    mToolsToggle = new QToolButton(mToolsPane);
    mToolsToggle->setObjectName(QStringLiteral("scriptToolsToggle"));
    mToolsToggle->setAutoRaise(true);
    tabsRow->addWidget(mToolsToggle);
    mToolsTabs = new QTabBar(mToolsPane);
    mToolsTabs->setObjectName(QStringLiteral("scriptToolsTabs"));
    mToolsTabs->setExpanding(false);
    mToolsTabs->setDrawBase(false);
    mToolsTabs->addTab(GetEditorIcon(EditorIcon::Debug), QStringLiteral("Debugger"));
    mToolsTabs->addTab(QStringLiteral("Replay and capture"));
    tabsRow->addWidget(mToolsTabs);
    tabsRow->addStretch();
    lowerLayout->addLayout(tabsRow);
    QScrollArea* toolsScroll = new QScrollArea(mToolsPane);
    toolsScroll->setObjectName(QStringLiteral("scriptToolsScroll"));
    toolsScroll->setWidgetResizable(true);
    toolsScroll->setFrameShape(QFrame::NoFrame);
    toolsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mToolsScroll = toolsScroll;
    lowerLayout->addWidget(toolsScroll, 1);
    QWidget* tools = new QWidget(toolsScroll);
    tools->setObjectName(QStringLiteral("scriptTools"));
    QVBoxLayout* toolsLayout = new QVBoxLayout(tools);
    toolsLayout->setContentsMargins(0, 0, 0, 0);
    toolsLayout->setSpacing(design::SPACING_SMALL);
    toolsScroll->setWidget(tools);
    connect(mShowGeneratedSource, &QPushButton::clicked, this, &ScriptWorkspace::showGeneratedSource);
    mDebugger = new QWidget(tools);
    mDebugger->setObjectName(QStringLiteral("scriptDebuggerSection"));
    toolsLayout->addWidget(mDebugger);
    QVBoxLayout* debugLayout = new QVBoxLayout(mDebugger);
    debugLayout->setContentsMargins(0, 0, 0, 0);
    debugLayout->setSpacing(design::SPACING_SMALL);
    // The debugger buttons wrap onto another row in a narrow pane instead of clipping their labels.
    FlowLayout* debugActions = new FlowLayout(nullptr, design::SPACING_SMALL);
    debugActions->setContentsMargins(0, 0, 0, 0);
    debugActions->SetKeepsNaturalWidths(true);
    debugLayout->addLayout(debugActions);
    auto control = [this](FlowLayout* row, const std::pair<QString, QString>& spec) {
        const auto& [name, action] = spec;
        auto* value = new QPushButton(name, this);
        row->addWidget(value);
        value->setProperty("scriptAction", action);
        DebugControls_.append(value);
        connect(value, &QPushButton::clicked, this, [this, action]() { Send(action); });
        return value;
    };
    control(debugActions, {QStringLiteral("Inspect"), QStringLiteral("inspect")});
    Amount_ = new QSpinBox(this);
    Amount_->setRange(1, 10);
    Amount_->setAccessibleName(QStringLiteral("Interaction amount"));
    debugActions->addWidget(Amount_);
    control(debugActions, {QStringLiteral("Interact"), QStringLiteral("interact")});
    Break_ = new QPushButton(QStringLiteral("Set breakpoint"), this);
    debugActions->addWidget(Break_);
    connect(Break_, &QPushButton::clicked, this, [this]() { Breakpoint(); });
    ClearBreak_ = new QPushButton(QStringLiteral("Clear breakpoint"), this);
    debugActions->addWidget(ClearBreak_);
    connect(ClearBreak_, &QPushButton::clicked, this, [this]() { Breakpoint(false); });
    // One wrapping row keeps the debugger compact in a wide window.
    FlowLayout* steps = debugActions;
    for (const auto& pair : {std::pair{QStringLiteral("Continue"), QStringLiteral("continue")},
                             std::pair{QStringLiteral("Into"), QStringLiteral("into")},
                             std::pair{QStringLiteral("Over"), QStringLiteral("over")},
                             std::pair{QStringLiteral("Out"), QStringLiteral("out")},
                             std::pair{QStringLiteral("Restart behavior"), QStringLiteral("restart")}})
    {
        control(steps, pair);
    }
    mStepOverNode = new QPushButton(QStringLiteral("Step Over Node"), this);
    mStepOverNode->setToolTip(
        QStringLiteral("Advance to the next authored node. Use Over for one compiled Luau step."));
    steps->addWidget(mStepOverNode);
    connect(mStepOverNode, &QPushButton::clicked, this, &ScriptWorkspace::stepOverNode);
    mRunToCursor = new QPushButton(QStringLiteral("Run to Cursor"), this);
    steps->addWidget(mRunToCursor);
    connect(mRunToCursor, &QPushButton::clicked, this, &ScriptWorkspace::runToCursor);
    Break_->setToolTip(QStringLiteral(
        "Luau supports line and node breakpoints. Conditions, hit counts and logpoints are unavailable."));
    mPlayCapture = new PlayCapturePanel(*Controller_, this);
    mPlayCapture->setObjectName(QStringLiteral("playCapture"));
    mDebugInspection = new DebugInspection(this);
    mDebugInspection->setObjectName(QStringLiteral("scriptDebug"));
    mDebugInspection->BindStackShortcut(*Text_);
    connect(mDebugInspection, &DebugInspection::FrameChanged, this, [this](foundation::int32 index) {
        if (index >= 0 && index < mFrames.size() && mFrames.at(index).Path != Path_ && Dirty_ == false &&
            mFrameAssets.at(index).isEmpty() == false)
        {
            static_cast<void>(OpenAsset(mFrameAssets.at(index)));
        }
        showDebugFrame(true);
    });
    connect(mDebugInspection, &DebugInspection::ValuesChanged, this, [this]() {
        const foundation::int32 index = mDebugInspection->GetFrameIndex();
        const foundation::int32 line =
            index >= 0 && index < mFrames.size() && mFrames.at(index).Path == Path_ && MapsMatch() == true
                ? mFrames.at(index).Line
                : 0;
        Text_->SetDebugLocation(Graph_ == false ? line : 0, mDebugInspection->GetInlineValues());
    });
    connect(Text_, &CodeEditor::ToggleBreakpointRequested, this, [this]() {
        toggleSourceBreakpoint(Text_->textCursor().blockNumber() + 1);
    });
    connect(Text_, &CodeEditor::BreakpointLineRequested, this, &ScriptWorkspace::toggleSourceBreakpoint);
    debugLayout->addWidget(mDebugInspection);
    mDebugInspection->setMinimumHeight(design::SIZE_ROW * DEBUG_INSPECTION_MINIMUM_ROWS);
    mReplay = new QWidget(tools);
    mReplay->setObjectName(QStringLiteral("scriptReplaySection"));
    toolsLayout->addWidget(mReplay);
    QVBoxLayout* replayLayout = new QVBoxLayout(mReplay);
    replayLayout->setContentsMargins(0, 0, 0, 0);
    replayLayout->setSpacing(design::SPACING_SMALL);
    replayLayout->addWidget(mPlayCapture);
    toolsLayout->addStretch();
    // Status stays below the scrolling groups so cooking and debugging messages remain readable.
    Status_ = new QLabel(QStringLiteral("Open a project with ludus.scripts.json."), this);
    Status_->setObjectName(QStringLiteral("scriptStatus"));
    Status_->setWordWrap(true);
    layout->addWidget(Status_);
    showTools(DEBUGGER_TAB, false);
    arrangeTools(false);
    connect(mToolsToggle, &QToolButton::clicked, this, [this]() {
        showTools(mToolsTabs->currentIndex(), mAreToolsExpanded == false);
    });
    connect(mToolsTabs, &QTabBar::currentChanged, this, [this](foundation::int32 index) { showTools(index, true); });
    connect(mToolsTabs, &QTabBar::tabBarClicked, this, [this](foundation::int32 index) { showTools(index, true); });
    connect(Assets_, &QComboBox::currentIndexChanged, this, [this]() {
        if (Rendering_ == false)
        {
            OpenSelected();
        }
    });
    connect(SourceController_, &CodeDocumentController::TextAccepted, this, [this]() {
        // A source edit went through the script host; recompute the unsaved draft
        // state and refresh, exactly as the former textChanged path did (S5).
        if (Rendering_ == false && Graph_ == false)
        {
            Dirty_ = SourceDocument_.IsDirty();
            refreshCookDiagnostics();
            RenderGraph();
            Refresh();
        }
    });
    connect(Nodes_, &QTableWidget::cellChanged, this, &ScriptWorkspace::ChangeNode);
    connect(&Text_->GetNavigation(), &CodeNavigation::FileRequested, this, [this](const QString& path) {
        const QString package = Within(Root_, Sidecar_.value(QStringLiteral("package")).toString());
        const QString directory = QFileInfo(package).absolutePath();
        for (foundation::int32 index = 0; index < Assets_->count(); ++index)
        {
            const QJsonObject program = Assets_->itemData(index).toJsonObject();
            if (Within(directory, program.value(QStringLiteral("source")).toString()) == path)
            {
                Assets_->setCurrentIndex(index);
                return;
            }
        }
    });
    connect(Controller_, &EditorController::StateChanged, this, &ScriptWorkspace::Refresh);
    connect(Controller_,
            &EditorController::ScriptCookDiagnosticsReady,
            this,
            [this](const QString& diagnostics, bool isSuccessful) {
                CookDiagnostics_.clear();
                const QString marker = QStringLiteral("LUDUS_BEHAVIOR_DIAGNOSTIC ");
                for (const QString& line : diagnostics.split(QLatin1Char('\n')))
                {
                    if (line.startsWith(marker) == true)
                    {
                        CookDiagnostics_.append(Object(line.mid(marker.size()).toUtf8()));
                    }
                }
                if (isSuccessful == true)
                {
                    Assistance_->InvalidateContract();
                    if (mLuauReferencesOrNull != nullptr && Graph_ == false)
                    {
                        const QString contract = Within(Root_, Sidecar_.value(QStringLiteral("contract")).toString());
                        mLuauReferencesOrNull->SetContract(Read(contract));
                        if (mReferenceAssistanceOrNull != nullptr)
                        {
                            mReferenceAssistanceOrNull->Refresh();
                        }
                    }
                }
                refreshCookDiagnostics();
            });
    RenderGraph();
    applyScriptAvailability();
}
ScriptWorkspace::~ScriptWorkspace()
{
    delete mReferenceAssistanceOrNull;
    mReferenceAssistanceOrNull = nullptr;
    delete mLuauReferencesOrNull;
    mLuauReferencesOrNull = nullptr;
    delete Assistance_;
    delete SourceController_;
    SourceController_ = nullptr;
}

void ScriptWorkspace::SetProject(const QString& root, const QString& source, const QString& preset)
{
    if (Root_ == root && Source_ == source)
    {
        if (Preset_ != preset)
        {
            Preset_ = preset;
            Assistance_->InvalidateContract();
            Refresh();
        }
        return;
    }
    mBreakpoints.clear();
    mTemporaryBreakpointPath.clear();
    mPendingBreakpointPath.clear();
    Root_ = root;
    Source_ = source;
    Preset_ = preset;
    Path_.clear();
    Selected_ = -1;
    Disk_.clear();
    Baseline_.clear();
    Dirty_ = false;
    CookDiagnostics_.clear();
    Q_EMIT CookDiagnosticsChanged();
    Sidecar_ = Object(Read(QDir(root).filePath(QStringLiteral("ludus.scripts.json"))));
    const auto name = Sidecar_.value(QStringLiteral("name")).toString();
    const bool isNameValid =
        name.isEmpty() == false && name.size() <= MAX_SCRIPT_NAME_CHARACTERS && name.at(0).isLetter() && [&name]() {
            for (QChar c : name)
            {
                if (c.unicode() >= FIRST_NON_ASCII_CODE_POINT ||
                    (c.isLetterOrNumber() == false && c != QLatin1Char('_')))
                {
                    return false;
                }
            }
            return true;
        }();
    if (Sidecar_.size() != SCRIPT_SIDECAR_FIELD_COUNT || Sidecar_.value(QStringLiteral("version")).toInt() != 1 ||
        isNameValid == false || Within(root, Sidecar_.value(QStringLiteral("contract")).toString()).isEmpty())
    {
        Sidecar_ = {};
    }
    Rendering_ = true;
    // A dropdown with a placeholder does not choose its first item, so the placeholder goes while it fills.
    Assets_->setPlaceholderText(QString{});
    Assets_->clear();
    const auto packagePath = Within(root, Sidecar_.value(QStringLiteral("package")).toString());
    const auto package = Object(Read(packagePath));
    const auto programs = package.value(QStringLiteral("programs")).toArray();
    for (const auto& entry : programs.size() <= 8 ? programs : QJsonArray{})
    {
        const auto program = entry.toObject();
        const auto path = Within(
            QFileInfo(packagePath).absolutePath(),
            program
                .value(program.contains(QStringLiteral("graph")) ? QStringLiteral("graph") : QStringLiteral("source"))
                .toString());
        if (path.isEmpty() == false)
        {
            Assets_->addItem(QFileInfo(path).fileName(), program);
        }
    }
    Rendering_ = false;
    OpenSelected();
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): one-based line and column match the editor's position order.
bool ScriptWorkspace::OpenAsset(const QString& asset, int line, int column)
{
    for (foundation::int32 index = 0; index < Assets_->count(); ++index)
    {
        const QJsonObject program = Assets_->itemData(index).toJsonObject();
        if (program.value(QStringLiteral("asset")).toString() == asset)
        {
            Assets_->setCurrentIndex(index);
            if (Selected_ == index && line > 0 && Graph_ == false)
            {
                QTextCursor cursor(Text_->document()->findBlockByNumber(line - 1));
                if (cursor.isNull() == false)
                {
                    if (column > 1)
                    {
                        cursor.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, column - 1);
                    }
                    Text_->RevealTextCursor(cursor);
                    Text_->setFocus();
                }
                else
                {
                    Text_->GoToLine(line);
                }
            }
            return Selected_ == index;
        }
    }
    return false;
}

void ScriptWorkspace::SetReferenceHost(LuauReferenceHost* hostOrNull)
{
    if (mReferenceHostOrNull == hostOrNull)
    {
        return;
    }
    delete mReferenceAssistanceOrNull;
    mReferenceAssistanceOrNull = nullptr;
    delete mLuauReferencesOrNull;
    mLuauReferencesOrNull = nullptr;
    mReferenceHostOrNull = hostOrNull;
    if (mReferenceHostOrNull != nullptr)
    {
        mLuauReferencesOrNull = new LuauScriptReferences(*mReferenceHostOrNull);
        mReferenceAssistanceOrNull =
            new CodeReferenceAssistance(*Text_, *SourceController_, *mLuauReferencesOrNull, this);
        connect(mReferenceAssistanceOrNull,
                &CodeReferenceAssistance::StatusChanged,
                this,
                [this](const QString& message) {
                    if (message.isEmpty() == false)
                    {
                        Status_->setText(message);
                    }
                });
        if (Graph_ == false && Sidecar_.isEmpty() == false)
        {
            const QString contract = Within(Root_, Sidecar_.value(QStringLiteral("contract")).toString());
            mLuauReferencesOrNull->SetContract(Read(contract));
            mReferenceAssistanceOrNull->Refresh();
        }
    }
}

bool ScriptWorkspace::ShowUsedByAtCaret(QString& outMessage)
{
    if (mReferenceHostOrNull == nullptr || mReferenceAssistanceOrNull == nullptr || Graph_ == true ||
        Path_.isEmpty() == true)
    {
        outMessage = QStringLiteral("Open a Luau script with a reference host, then place the caret in an asset or "
                                    "World entity reference.");
        return false;
    }
    mReferenceAssistanceOrNull->Refresh();
    const foundation::int32 position = Text_->textCursor().position();
    for (const CodeReference& reference : mReferenceAssistanceOrNull->GetReferences())
    {
        if (position >= reference.Start && position <= reference.End && reference.Value.isEmpty() == false)
        {
            if (LuauScriptReferences::IsEntityReference(reference) == true)
            {
                return mReferenceHostOrNull->ShowEntityUsages(reference.Value, outMessage);
            }
            return mReferenceHostOrNull->ShowContentUsages(reference.Value, outMessage);
        }
    }
    outMessage = QStringLiteral("Used By lists the Worlds and scripts that use an asset or World entity. Place the "
                                "caret in a contract-typed string literal, then run Used By again.");
    return false;
}

QString ScriptWorkspace::GetCurrentText() const
{
    return Graph_ == false && Path_.isEmpty() == false ? Text_->toPlainText() : QString();
}

void ScriptWorkspace::OpenSelected()
{
    if (Dirty_ && ConfirmDiscard() == false)
    {
        const QSignalBlocker blocker(Assets_);
        Assets_->setCurrentIndex(Selected_);
        return;
    }
    if (mBreakpoints.contains(Path_) == true)
    {
        for (ScriptBreakpoint& point : mBreakpoints[Path_])
        {
            if (point.Anchor.isNull() == false)
            {
                point.Line = point.Anchor.blockNumber() + 1;
                point.Anchor = {};
            }
        }
    }
    Selected_ = Assets_->currentIndex();
    Program_ = Assets_->currentData().toJsonObject();
    Graph_ = Program_.contains(QStringLiteral("graph"));
    const auto package = Within(Root_, Sidecar_.value(QStringLiteral("package")).toString());
    Path_ = Within(QFileInfo(package).absolutePath(),
                   Program_.value(Graph_ ? QStringLiteral("graph") : QStringLiteral("source")).toString());
    Disk_ = Read(Path_);
    Undo_.clear();
    Redo_.clear();
    Dirty_ = false;
    Rendering_ = true;
    // Load the draft into the script host and let the controller project it into
    // the shared CodeEditor. The baseline is the on-disk content, so the host's
    // dirty rule matches the former Text_/Baseline_ comparison.
    const QString contract = Within(Root_, Sidecar_.value(QStringLiteral("contract")).toString());
    const QString source = Graph_ == false ? Path_ : QString{};
    Text_->setReadOnly(source.isEmpty() == true);
    Assistance_->SetSource(package, contract, source);
    if (mLuauReferencesOrNull != nullptr)
    {
        mLuauReferencesOrNull->SetContract(source.isEmpty() == false ? Read(contract) : QByteArray{});
    }
    LanguageTools_->setEnabled(source.isEmpty() == false && CodeFormatter::IsAvailable() == true);
    QStringList sources;
    for (foundation::int32 index = 0; index < Assets_->count(); ++index)
    {
        const QJsonObject program = Assets_->itemData(index).toJsonObject();
        const QString file =
            Within(QFileInfo(package).absolutePath(), program.value(QStringLiteral("source")).toString());
        if (file.isEmpty() == false)
        {
            sources.append(file);
        }
    }
    Text_->GetNavigation().BeginSource(package, source, sources);
    SourceDocument_.SetBaseline(Disk_);
    Baseline_ = Disk_;
    // The controller edits source text through the host; a graph asset uses the
    // Nodes table instead, so the source editor is unbound and read-only there.
    SourceController_->Bind(Graph_ == false && Path_.isEmpty() == false ? &SourceDocument_ : nullptr);
    Text_->SetDocumentHistory(Graph_ == false && Path_.isEmpty() == false);
    if (SourceController_->IsBound() == true)
    {
        SourceController_->Synchronize(true);
    }
    else
    {
        Text_->setPlainText(QString::fromUtf8(Disk_));
    }
    if (Graph_ == false && mBreakpoints.contains(Path_) == true)
    {
        for (ScriptBreakpoint& point : mBreakpoints[Path_])
        {
            point.Anchor = QTextCursor(Text_->document()->findBlockByNumber(point.Line - 1));
        }
    }
    Text_->GetNavigation().EndSource();
    Text_->SetHistoryAvailability(SourceDocument_.CanUndo(), SourceDocument_.CanRedo());
    if (mReferenceAssistanceOrNull != nullptr)
    {
        mReferenceAssistanceOrNull->Refresh();
    }
    refreshCookDiagnostics();
    Rendering_ = false;
    RenderGraph();
    Refresh();
}
void ScriptWorkspace::Commit(const QByteArray& bytes)
{
    Undo_.append(Text_->toPlainText().toUtf8());
    if (Undo_.size() > 64)
    {
        Undo_.removeFirst();
    }
    Redo_.clear();
    Rendering_ = true;
    Text_->setPlainText(QString::fromUtf8(bytes));
    Rendering_ = false;
    Dirty_ = bytes != Baseline_;
    RenderGraph();
    Refresh();
}
void ScriptWorkspace::History(bool redo)
{
    if (Graph_ == false)
    {
        // Source history now runs through the script host and the shared editor.
        const bool didChange = redo ? SourceDocument_.Redo() : SourceDocument_.Undo();
        if (didChange == true)
        {
            Rendering_ = true;
            SourceController_->Synchronize(true);
            Rendering_ = false;
            Text_->SetHistoryAvailability(SourceDocument_.CanUndo(), SourceDocument_.CanRedo());
            Dirty_ = SourceDocument_.IsDirty();
            refreshCookDiagnostics();
            Refresh();
        }
        return;
    }
    auto& from = redo ? Redo_ : Undo_;
    auto& to = redo ? Undo_ : Redo_;
    if (from.isEmpty())
    {
        return;
    }
    to.append(Text_->toPlainText().toUtf8());
    const auto bytes = from.takeLast();
    Rendering_ = true;
    Text_->setPlainText(QString::fromUtf8(bytes));
    Rendering_ = false;
    Dirty_ = bytes != Baseline_;
    RenderGraph();
    Refresh();
}
QList<ErrorListEntry> ScriptWorkspace::GetCookEntries() const
{
    QList<ErrorListEntry> entries;
    for (foundation::int32 index = 0; index < CookDiagnostics_.size(); ++index)
    {
        const QJsonObject& diagnostic = CookDiagnostics_.at(index);
        const QString file = diagnostic.value(QStringLiteral("file")).toString();
        const QString message = diagnostic.value(QStringLiteral("message")).toString();
        const foundation::int32 line = diagnostic.value(QStringLiteral("line")).toInt();
        if (file.isEmpty() == true || message.isEmpty() == true || line < 1)
        {
            continue;
        }
        const QString node = diagnostic.value(QStringLiteral("node")).toString();
        const foundation::int32 column = diagnostic.value(QStringLiteral("column")).toInt();
        const QString location = node.isEmpty() == false ? node
                                                         : (column > 0 ? QStringLiteral("%1:%2").arg(line).arg(column)
                                                                       : QString::number(line));
        entries.append(
        {
            .Severity = ErrorListSeverity::Error,
            .Producer = ErrorListProducer::ScriptCook,
            .Code = {},
            .Description = message,
            .File = file,
            .Location = location,
            .Origin = QStringLiteral("Build (Behavior cook)"),
            .SourceIndex = index,
            .Details = {},
            .Backends = {},
        });
    }
    return entries;
}

bool ScriptWorkspace::ActivateCookDiagnostic(foundation::int32 index)
{
    if (index < 0 || index >= CookDiagnostics_.size())
    {
        return false;
    }
    const QJsonObject& diagnostic = CookDiagnostics_.at(index);
    const QString relative = diagnostic.value(QStringLiteral("file")).toString();
    const QString package = Within(Root_, Sidecar_.value(QStringLiteral("package")).toString());
    const QString target = Within(QFileInfo(package).absolutePath(), relative);
    if (target.isEmpty() == true)
    {
        return false;
    }
    for (foundation::int32 row = 0; row < Assets_->count(); ++row)
    {
        const QJsonObject program = Assets_->itemData(row).toJsonObject();
        if (program.value(QStringLiteral("graph")).toString() == relative)
        {
            Assets_->setCurrentIndex(row);
            const QString node = diagnostic.value(QStringLiteral("node")).toString();
            if (Path_ != target || Dirty_ == true || node.isEmpty() == true)
            {
                return false;
            }
            for (foundation::int32 nodeRow = 0; nodeRow < Nodes_->rowCount(); ++nodeRow)
            {
                const QTableWidgetItem* itemOrNull = Nodes_->item(nodeRow, 0);
                if (itemOrNull != nullptr && itemOrNull->text() == node)
                {
                    Nodes_->setCurrentCell(nodeRow, 0);
                    Nodes_->setFocus();
                    return true;
                }
            }
            return false;
        }
        if (program.value(QStringLiteral("source")).toString() == relative)
        {
            Assets_->setCurrentIndex(row);
            if (Path_ != target || Dirty_ == true)
            {
                return false;
            }
            const foundation::int32 targetLine = diagnostic.value(QStringLiteral("line")).toInt();
            const foundation::int32 targetColumn = diagnostic.value(QStringLiteral("column")).toInt();
            for (foundation::int32 marker = 0; marker < Text_->GetDiagnosticCount(); ++marker)
            {
                const QTextCursor cursor = Text_->GetDiagnosticRange(marker);
                const qsizetype column = cursor.block().text().left(cursor.positionInBlock()).toUcs4().size() + 1;
                if (cursor.blockNumber() + 1 == targetLine && (targetColumn == 0 || targetColumn == column))
                {
                    Text_->RevealTextCursor(cursor);
                    Text_->setFocus();
                    return true;
                }
            }
            return false;
        }
    }
    return false;
}

void ScriptWorkspace::refreshCookDiagnostics()
{
    QList<CodeDiagnostic> markers;
    if (Graph_ == false && Path_.isEmpty() == false)
    {
        const QString package = Within(Root_, Sidecar_.value(QStringLiteral("package")).toString());
        const QDir directory(QFileInfo(package).absolutePath());
        const QByteArray normalized = QByteArray(Disk_).replace("\r\n", "\n").replace("\r", "\n");
        const QString hash =
            QString::fromLatin1(QCryptographicHash::hash(normalized, QCryptographicHash::Sha256).toHex());
        for (const QJsonObject& diagnostic : CookDiagnostics_)
        {
            const QString file = Within(directory.path(), diagnostic.value(QStringLiteral("file")).toString());
            if (file == Path_ && diagnostic.value(QStringLiteral("source")).toString() == hash)
            {
                markers.append(
                {
                    .Line = diagnostic.value(QStringLiteral("line")).toInt(),
                    .Column = diagnostic.value(QStringLiteral("column")).toInt(),
                    .Message = diagnostic.value(QStringLiteral("message")).toString(),
                });
            }
        }
    }
    Text_->SetDiagnostics(markers, Dirty_ == false);
}

void ScriptWorkspace::EnableScriptCreation()
{
    mCanCreateScript = true;
    renderEmptyState();
}
void ScriptWorkspace::showTools(foundation::int32 tab, bool isExpanded)
{
    {
        const QSignalBlocker blocker(mToolsTabs);
        mToolsTabs->setCurrentIndex(tab);
    }
    mDebugger->setVisible(tab == DEBUGGER_TAB);
    mReplay->setVisible(tab == REPLAY_TAB);
    mToolsScroll->setVisible(isExpanded == true);
    mToolsToggle->setArrowType(isExpanded == true ? Qt::DownArrow : Qt::RightArrow);
    const QString caption =
        isExpanded == true ? QStringLiteral("Collapse script tools") : QStringLiteral("Expand script tools");
    mToolsToggle->setToolTip(caption);
    mToolsToggle->setAccessibleName(caption);
    if (isExpanded != mAreToolsExpanded)
    {
        arrangeTools(isExpanded);
    }
}
void ScriptWorkspace::arrangeTools(bool isExpanded)
{
    mAreToolsExpanded = isExpanded;
    if (isExpanded == false)
    {
        // The collapsed pane takes only the height of its tab bar and gives the rest to the editor.
        const foundation::int32 collapsedHeight =
            qMax(design::SIZE_HEADER, qMax(mToolsTabs->sizeHint().height(), mToolsToggle->sizeHint().height()));
        mToolsPane->setFixedHeight(collapsedHeight);
        mSplitter->setStretchFactor(0, 1);
        mSplitter->setStretchFactor(1, 0);
        return;
    }
    mToolsPane->setMaximumHeight(QWIDGETSIZE_MAX);
    const foundation::int32 minimumHeight = design::SIZE_CONTROL * TOOLS_PANE_EXPANDED_ROWS;
    mToolsPane->setMinimumHeight(minimumHeight);
    mSplitter->setStretchFactor(0, EDITOR_EXPANDED_SHARE);
    mSplitter->setStretchFactor(1, TOOLS_EXPANDED_SHARE);
    const foundation::int32 available = mSplitter->height();
    const foundation::int32 proportional = available * TOOLS_EXPANDED_SHARE / SPLITTER_SHARES;
    const foundation::int32 toolsHeight = proportional > minimumHeight ? proportional : minimumHeight;
    mSplitter->setSizes({available - toolsHeight, toolsHeight});
}
void ScriptWorkspace::renderEmptyState()
{
    const bool hasScript = Path_.isEmpty() == false;
    mEmptyPage->setVisible(hasScript == false);
    // With no script chosen, the asset, debugger and replay controls have nothing to act on, so the empty state
    // stands alone instead of sitting above a wall of disabled buttons and a stale-source-map warning.
    mAssetActions->setVisible(hasScript == true);
    mToolsPane->setVisible(hasScript == true);
    Status_->setVisible(hasScript == true);
    // A dropdown with nothing in it has nothing to choose, so it says why instead of staying blank.
    Assets_->setEnabled(Assets_->count() > 0);
    Assets_->setPlaceholderText(Assets_->count() > 0 ? QString{} : QStringLiteral("No scripts in this project"));
    if (hasScript == true)
    {
        return;
    }
    StateViewContent content;
    content.Icon = EditorIcon::Code;
    content.Message = QStringLiteral("No script selected");
    if (Assets_->count() > 0)
    {
        content.Cause = QStringLiteral("Choose a script from the list above to edit it here.");
    }
    else if (Root_.isEmpty() == true)
    {
        content.Cause =
            QStringLiteral("Open a project from the File menu, then choose a script from Project Explorer.");
    }
    else
    {
        content.Cause = QStringLiteral("This project has no scripts yet. In Project Explorer, right-click Scripts and "
                                       "choose New Script... or Add Existing File... to add one.");
        content.Fix = QStringLiteral("Register the script in the project's script package to edit it here.");
        if (mCanCreateScript == true)
        {
            content.ActionLabel = QStringLiteral("New Script...");
        }
    }
    mEmptyState->SetContent(content);
}
void ScriptWorkspace::applyScriptAvailability()
{
    const bool hasScript = Path_.isEmpty() == false;
    const QString tooltip = hasScript == true ? QString{} : NO_SCRIPT_TOOLTIP;
    // The actions that need a script. Cook and Build / Reload add their own rules after this.
    for (QPushButton* control : mScriptControls)
    {
        control->setVisible(hasScript);
        control->setEnabled(hasScript);
        control->setToolTip(tooltip);
    }
    // With a script chosen, Refresh decides the debugger controls from the play state; without one, they all rest.
    for (QPushButton* control : DebugControls_)
    {
        control->setToolTip(tooltip);
        if (hasScript == false)
        {
            control->setEnabled(false);
        }
    }
    Break_->setToolTip(tooltip);
    ClearBreak_->setToolTip(tooltip);
    if (hasScript == false)
    {
        Break_->setEnabled(false);
        ClearBreak_->setEnabled(false);
    }
    Amount_->setEnabled(hasScript);
    Amount_->setToolTip(tooltip);
    mDebugInspection->setEnabled(hasScript);
    mDebugInspection->setToolTip(tooltip);
    LanguageTools_->setVisible(hasScript == true && Graph_ == false);
    mToolsPane->setVisible(hasScript == true);
    // Reveal controls on entry to Play or a new stop. Refreshing a draft respects a manual collapse.
    const PlaySnapshot& play = Controller_->PlayState();
    const bool isPlaying = hasScript == true && (play.Phase == PlayPhase::Running || play.Phase == PlayPhase::Paused);
    const bool isPaused = isPlaying == true && play.ScriptPaused == true;
    if ((isPlaying == true && mWasPlaying == false) || (isPaused == true && mWasScriptPaused == false))
    {
        showTools(DEBUGGER_TAB, true);
    }
    mWasPlaying = isPlaying;
    mWasScriptPaused = isPaused;
    LanguageTools_->setToolTip(tooltip);
    LanguageTools_->setEnabled(hasScript == true && Graph_ == false && CodeFormatter::IsAvailable() == true);
}
void ScriptWorkspace::RenderGraph()
{
    const bool hasScript = Path_.isEmpty() == false;
    Text_->setVisible(hasScript == true && Graph_ == false);
    Nodes_->setVisible(hasScript == true && Graph_ == true);
    renderEmptyState();
    if (Graph_ == false || hasScript == false)
    {
        return;
    }
    Rendering_ = true;
    const auto nodes = Object(Text_->toPlainText().toUtf8()).value(QStringLiteral("nodes")).toArray();
    if (nodes.size() > 64)
    {
        Nodes_->setRowCount(0);
        Rendering_ = false;
        return;
    }
    Nodes_->setRowCount(static_cast<foundation::int32>(nodes.size()));
    for (foundation::int32 row = 0; row < nodes.size(); ++row)
    {
        const auto node = nodes.at(row).toObject();
        const auto kind = node.value(QStringLiteral("kind")).toString();
        const QString key = kind == QStringLiteral("Increment") ? QStringLiteral("amount")
                            : kind == QStringLiteral("If")      ? QStringLiteral("threshold")
                            : kind == QStringLiteral("Repeat")  ? QStringLiteral("count")
                                                                : QString();
        const auto value = node.value(key);
        QStringList children;
        for (const auto& child : node.value(QStringLiteral("children")).toArray())
        {
            children.append(child.toString());
        }
        const QStringList columns{node.value(QStringLiteral("id")).toString(),
                                  kind,
                                  value.isString() ? value.toString()
                                  : key.isEmpty()  ? QString()
                                                   : QString::number(value.toInt()),
                                  children.join(QLatin1Char(','))};
        for (foundation::int32 col = 0; col < 4; ++col)
        {
            auto* item = new QTableWidgetItem(columns.at(col));
            if (col != 2 || key.isEmpty())
            {
                item->setFlags(item->flags() & ~Qt::ItemIsEditable);
            }
            Nodes_->setItem(row, col, item);
        }
    }
    Rendering_ = false;
}
void ScriptWorkspace::ChangeNode(foundation::int32 row, foundation::int32 column)
{
    if (Rendering_ || column != 2 || row < 0)
    {
        return;
    }
    auto document = Object(Text_->toPlainText().toUtf8());
    auto nodes = document.value(QStringLiteral("nodes")).toArray();
    if (row >= nodes.size())
    {
        return;
    }
    auto node = nodes.at(row).toObject();
    const auto kind = node.value(QStringLiteral("kind")).toString();
    const QString key = kind == QStringLiteral("Increment") ? QStringLiteral("amount")
                        : kind == QStringLiteral("If")      ? QStringLiteral("threshold")
                        : kind == QStringLiteral("Repeat")  ? QStringLiteral("count")
                                                            : QString();
    const auto text = Nodes_->item(row, column)->text();
    bool ok = false;
    const foundation::int32 number = text.toInt(&ok);
    if (key.isEmpty() ||
        (ok == false && (key == QStringLiteral("amount") && text == QStringLiteral("event")) == false) ||
        (ok && (number < 1 || number > (key == QStringLiteral("count") ? 4 : 10))))
    {
        RenderGraph();
        return;
    }
    node.insert(key, ok ? QJsonValue(number) : QJsonValue(text));
    nodes[row] = node;
    document.insert(QStringLiteral("nodes"), nodes);
    Commit(QJsonDocument(document).toJson(QJsonDocument::Indented));
}
bool ScriptWorkspace::CanSave() const noexcept
{
    return Path_.isEmpty() == false;
}
bool ScriptWorkspace::CanUndo() const
{
    return Graph_ ? Undo_.isEmpty() == false : SourceDocument_.CanUndo();
}
bool ScriptWorkspace::CanRedo() const
{
    return Graph_ ? Redo_.isEmpty() == false : SourceDocument_.CanRedo();
}
void ScriptWorkspace::Undo()
{
    History(false);
}
void ScriptWorkspace::Redo()
{
    History(true);
}
void ScriptWorkspace::CommitPending()
{
    auto* edit = qobject_cast<QLineEdit*>(QApplication::focusWidget());
    if (edit != nullptr && Nodes_->isAncestorOf(edit) && Nodes_->currentIndex().isValid())
    {
        Nodes_->itemDelegate()->setModelData(edit, Nodes_->model(), Nodes_->currentIndex());
    }
}
bool ScriptWorkspace::Save()
{
    CommitPending();
    if (Path_.isEmpty() || QFileInfo(Path_).isFile() == false || QFileInfo(Path_).canonicalFilePath() != Path_ ||
        Read(Path_) != Disk_ || QFileInfo(Path_).isSymLink())
    {
        Status_->setText(QStringLiteral("Asset changed on disk; reopen or merge explicitly."));
        return false;
    }
    const QByteArray bytes = Graph_ == false ? SourceDocument_.GetDraft() : Text_->toPlainText().toUtf8();
    if (bytes.size() > MAX_SCRIPT_DOCUMENT_BYTES)
    {
        return false;
    }
    QString error;
    if (WriteEditorFileAtomically(Path_, bytes, error) == false)
    {
        Status_->setText(QStringLiteral("Could not save the asset: %1. Close other programs using the file or "
                                        "check its permissions, then save again.")
                             .arg(error));
        return false;
    }
    Disk_ = bytes;
    Baseline_ = bytes;
    // Re-baseline the source host so the saved draft becomes clean (S5).
    if (Graph_ == false)
    {
        SourceDocument_.MarkSaved();
        Rendering_ = true;
        SourceController_->Synchronize(true);
        Rendering_ = false;
        Text_->SetHistoryAvailability(SourceDocument_.CanUndo(), SourceDocument_.CanRedo());
    }
    Dirty_ = false;
    refreshCookDiagnostics();
    Refresh();
    return true;
}
bool ScriptWorkspace::ConfirmDiscard()
{
    CommitPending();
    if (Dirty_ == false)
    {
        return true;
    }
    const auto answer = QMessageBox::question(this,
                                              QStringLiteral("Unsaved script asset"),
                                              QStringLiteral("Save this asset before continuing?"),
                                              QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                                              QMessageBox::Cancel);
    if (answer == QMessageBox::Save)
    {
        return Save();
    }
    if (answer == QMessageBox::Discard)
    {
        Rendering_ = true;
        if (Graph_ == false)
        {
            SourceDocument_.SetBaseline(Baseline_);
            SourceController_->Synchronize(true);
            Text_->SetHistoryAvailability(SourceDocument_.CanUndo(), SourceDocument_.CanRedo());
        }
        else
        {
            Text_->setPlainText(QString::fromUtf8(Baseline_));
        }
        Rendering_ = false;
        Undo_.clear();
        Redo_.clear();
        Dirty_ = false;
        RenderGraph();
        Refresh();
        return true;
    }
    return false;
}
QJsonObject ScriptWorkspace::Cursor(const QString& action) const
{
    QJsonObject command{{QStringLiteral("version"), 1}, {QStringLiteral("action"), action}};
    if (action != QStringLiteral("inspect"))
    {
        const auto& status = Controller_->PlayState().ScriptStatus;
        for (const auto& key : {QStringLiteral("session"), QStringLiteral("execution"), QStringLiteral("stop")})
        {
            command.insert(key, status.value(key));
        }
    }
    return command;
}
foundation::int64 ScriptWorkspace::getBookmarkLine() const
{
    if (Graph_ == false)
    {
        return Text_->textCursor().blockNumber() + 1;
    }
    const foundation::int32 row = Nodes_->currentRow();
    const QJsonObject program = getCookedProgram(Program_.value(QStringLiteral("asset")));
    if (row < 0 || Nodes_->item(row, 0) == nullptr)
    {
        return 0;
    }
    for (const QJsonValue entry : program.value(QStringLiteral("maps")).toArray())
    {
        const QJsonObject span = entry.toObject();
        if (span.value(QStringLiteral("node")).toString() == Nodes_->item(row, 0)->text())
        {
            return span.value(QStringLiteral("compiled_line")).toInteger();
        }
    }
    return 0;
}
void ScriptWorkspace::Send(const QString& action)
{
    mNodeStep = {};
    mNodeStepMessage.clear();
    if (action == QStringLiteral("continue") || action == QStringLiteral("restart"))
    {
        sendDebugExecution(action);
        return;
    }
    if (action == QStringLiteral("into") || action == QStringLiteral("over") || action == QStringLiteral("out"))
    {
        const QString command = action == QStringLiteral("into")   ? QStringLiteral("stepIn")
                                : action == QStringLiteral("over") ? QStringLiteral("next")
                                                                   : QStringLiteral("stepOut");
        sendDebugExecution(command);
        return;
    }
    QJsonObject command = Cursor(action);
    if (action == QStringLiteral("interact"))
    {
        command.insert(QStringLiteral("asset"), Program_.value(QStringLiteral("asset")));
        command.insert(QStringLiteral("amount"), Amount_->value());
    }
    Controller_->ScriptCommand(command);
}
void ScriptWorkspace::Breakpoint(bool enabled)
{
    if (Graph_ == false)
    {
        const foundation::int32 line = Text_->textCursor().blockNumber() + 1;
        const QList<ScriptBreakpoint> points = mBreakpoints.value(Path_);
        for (const ScriptBreakpoint& point : points)
        {
            const foundation::int32 anchoredLine =
                point.Anchor.isNull() == false ? point.Anchor.blockNumber() + 1 : point.Line;
            if ((anchoredLine == line || point.ResolvedLine == line) && point.ShouldRemove == false)
            {
                if (enabled == false)
                {
                    toggleSourceBreakpoint(line);
                }
                return;
            }
        }
        if (enabled == true)
        {
            toggleSourceBreakpoint(line);
        }
        return;
    }
    const auto& status = Controller_->PlayState().ScriptStatus;
    if (MapsMatch() == false || status.value(QStringLiteral("package")) != Evidence_.value(QStringLiteral("key")))
    {
        return;
    }
    for (const auto& value : Evidence_.value(QStringLiteral("programs")).toArray())
    {
        const auto program = value.toObject();
        if (program.value(QStringLiteral("asset")) != Program_.value(QStringLiteral("asset")))
        {
            continue;
        }
        const foundation::int32 row = Nodes_->currentRow();
        if (row < 0 || Nodes_->item(row, 0) == nullptr)
        {
            return;
        }
        for (const QJsonValue entry : program.value(QStringLiteral("maps")).toArray())
        {
            const QJsonObject span = entry.toObject();
            if (span.value(QStringLiteral("node")).toString() == Nodes_->item(row, 0)->text())
            {
                const QJsonObject breakpoint{{QStringLiteral("line"), span.value(QStringLiteral("compiled_line"))}};
                const QString asset = Program_.value(QStringLiteral("asset")).toString();
                Controller_->ScriptCommand(LuauDebugAdapter::MakeBreakpointChange(asset, breakpoint, enabled, status));
                break;
            }
        }
        return;
    }
}
bool ScriptWorkspace::MapsMatch() const
{
    if (Dirty_ || Path_.isEmpty())
    {
        return false;
    }
    auto bytes = Text_->toPlainText().toUtf8();
    if (Graph_)
    {
        auto value = Object(bytes);
        value.remove(QStringLiteral("layout"));
        for (const auto& key : {QStringLiteral("nodes"), QStringLiteral("variables")})
        {
            auto entries = value.value(key).toArray().toVariantList();
            foundation::Sort(entries.data(),
                             static_cast<foundation::usize>(entries.size()),
                             [](const QVariant& a, const QVariant& b) {
                                 return a.toMap().value(QStringLiteral("id")).toString() <
                                        b.toMap().value(QStringLiteral("id")).toString();
                             });
            value.insert(key, QJsonArray::fromVariantList(entries));
        }
        bytes = QJsonDocument(value).toJson(QJsonDocument::Compact);
    }
    const auto hash = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    for (const auto& entry : Evidence_.value(QStringLiteral("programs")).toArray())
    {
        const auto program = entry.toObject();
        if (program.value(QStringLiteral("asset")) == Program_.value(QStringLiteral("asset")))
        {
            return program.value(QStringLiteral("authored")).toString() == hash;
        }
    }
    return false;
}
void ScriptWorkspace::showGeneratedSource()
{
    if (mGeneratedDialogOrNull == nullptr)
    {
        mGeneratedDialogOrNull = new QDialog(this);
        mGeneratedDialogOrNull->setWindowTitle(QStringLiteral("Generated Luau"));
        QVBoxLayout* layout = new QVBoxLayout(mGeneratedDialogOrNull);
        mGeneratedStatusOrNull = new QLabel(mGeneratedDialogOrNull);
        mGeneratedStatusOrNull->setTextFormat(Qt::PlainText);
        mGeneratedStatusOrNull->setWordWrap(true);
        layout->addWidget(mGeneratedStatusOrNull);
        mGeneratedSourceOrNull = new CodeEditor(mGeneratedDialogOrNull);
        mGeneratedSourceOrNull->setObjectName(QStringLiteral("scriptGeneratedSource"));
        mGeneratedSourceOrNull->setAccessibleName(QStringLiteral("Generated Luau source"));
        mGeneratedSourceOrNull->setReadOnly(true);
        layout->addWidget(mGeneratedSourceOrNull);
        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, mGeneratedDialogOrNull);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, mGeneratedDialogOrNull, &QDialog::close);
    }
    mGeneratedDialogOrNull->show();
    refreshGeneratedSource();
}

void ScriptWorkspace::refreshGeneratedSource()
{
    if (mGeneratedDialogOrNull == nullptr || mGeneratedDialogOrNull->isVisible() == false)
    {
        return;
    }
    const QJsonObject program = getCookedProgram(Program_.value(QStringLiteral("asset")));
    const QString filename = program.value(QStringLiteral("generated")).toString();
    const QString path = Graph_ == true && MapsMatch() == true && mCookDirectory.isEmpty() == false
                             ? Within(mCookDirectory, filename)
                             : QString();
    const bool hasChangedSource = path != mPreviewPath;
    if (hasChangedSource == true)
    {
        mPreviewPath.clear();
        const QByteArray bytes = Read(path);
        const QString expected = Evidence_.value(QStringLiteral("outputs")).toObject().value(filename).toString();
        const QString digest = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        if (bytes.isEmpty() == false && expected == digest)
        {
            mPreviewPath = path;
        }
        mGeneratedSourceOrNull->setPlainText(mPreviewPath.isEmpty() == true ? QString() : QString::fromUtf8(bytes));
    }
    if (mPreviewPath.isEmpty() == true)
    {
        mGeneratedStatusOrNull->setText(
            QStringLiteral("Generated Luau is unavailable for this draft. Save and cook the "
                           "graph to preview its executable source."));
        mGeneratedSourceOrNull->SetDebugLocation(0, {});
        return;
    }
    const foundation::int32 index = mDebugInspection->GetFrameIndex();
    const bool isCurrentFrame = index >= 0 && index < mFrames.size() && mFrames.at(index).Path == Path_ &&
                                Controller_->PlayState().ScriptStatus.value(QStringLiteral("package")) ==
                                    Evidence_.value(QStringLiteral("key"));
    const foundation::int32 line = isCurrentFrame == true ? mCompiledLines.at(index) : 0;
    mGeneratedStatusOrNull->setText(line > 0 ? QStringLiteral("Current executable line %1").arg(line)
                                             : QStringLiteral("No current frame in this generated source."));
    const bool hasMoved = line != mGeneratedSourceOrNull->GetDebugLine();
    mGeneratedSourceOrNull->SetDebugLocation(line, {});
    if (line > 0 && (hasChangedSource == true || hasMoved == true))
    {
        const QTextBlock block = mGeneratedSourceOrNull->document()->findBlockByNumber(line - 1);
        if (block.isValid() == true)
        {
            mGeneratedSourceOrNull->RevealTextCursor(QTextCursor(block));
        }
    }
}

void ScriptWorkspace::Refresh()
{
    const QString selected = Controller_->State().EnginePin.Installation;
    const QString sdk =
        selected.isEmpty() == true
            ? QDir(Controller_->Tooling().ToolingRoot).filePath(QStringLiteral("out/install/") + Preset_)
            : selected;
    const QString profile = QDir(sdk).filePath(QStringLiteral("share/Ludus/behavior/profile.json"));
    Assistance_->SetTargetProfile(QFileInfo(profile).isFile() == true ? profile : QString{});
    const auto output = QDir(Source_).filePath(QStringLiteral("out/build/") + Preset_ + QLatin1Char('/') +
                                               Sidecar_.value(QStringLiteral("name")).toString());
    const auto pointer = Object(Read(QDir(output).filePath(QStringLiteral("current.json"))));
    const auto key = pointer.value(QStringLiteral("key")).toString();
    Evidence_ = {};
    mCookDirectory.clear();
    if (key.size() == 64 && [&key]() {
            for (QChar c : key)
            {
                if (((c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
                     (c >= QLatin1Char('a') && c <= QLatin1Char('f'))) == false)
                {
                    return false;
                }
            }
            return true;
        }())
    {
        const QString evidencePath = Within(output, key + QStringLiteral("/evidence.json"));
        Evidence_ = Object(Read(evidencePath));
        if (Evidence_.value(QStringLiteral("key")).toString() == key)
        {
            mCookDirectory = QFileInfo(evidencePath).absolutePath();
        }
    }
    applyScriptAvailability();
    const auto& play = Controller_->PlayState();
    Cook_->setEnabled(Path_.isEmpty() == false && Sidecar_.isEmpty() == false && Dirty_ == false &&
                      Controller_->State().Busy() == false);
    Reload_->setEnabled(Path_.isEmpty() == false && Dirty_ == false &&
                        (Controller_->CanBuildReload() || Controller_->Caps().CanBuild));
    const bool isReady = Path_.isEmpty() == false && play.CanDebugScripts() == true && play.ScriptBusy == false;
    for (auto* control : DebugControls_)
    {
        const auto action = control->property("scriptAction").toString();
        control->setEnabled(
            isReady && (action == QStringLiteral("inspect") ||
                        (play.ScriptStatus.isEmpty() == false &&
                         (action == QStringLiteral("restart") ||
                          (action == QStringLiteral("interact") ? play.ScriptPaused == false : play.ScriptPaused)))));
    }
    Break_->setEnabled(isReady && MapsMatch() && play.ScriptStatus.isEmpty() == false &&
                       play.ScriptStatus.value(QStringLiteral("package")) == Evidence_.value(QStringLiteral("key")));
    ClearBreak_->setEnabled(Break_->isEnabled());
    mRunToCursor->setEnabled(Break_->isEnabled() == true && Graph_ == false && play.ScriptPaused == true &&
                             mTemporaryBreakpointPath.isEmpty() == true);
    mShowGeneratedSource->setVisible(Graph_ == true && Path_.isEmpty() == false);
    mShowGeneratedSource->setEnabled(Graph_ == true && Path_.isEmpty() == false);
    mStepOverNode->setVisible(Graph_ == true);
    mRunToCursor->setVisible(Graph_ == false);
    mPlayCapture->SetContext(
    {
        .Root = Root_,
        .Package = Evidence_.value(QStringLiteral("key")).toString(),
        .Asset = Program_.value(QStringLiteral("asset")).toString(),
        .BookmarkLine = getBookmarkLine(),
        .IsReady = Break_->isEnabled(),
    });
    refreshDebugInspection();
    refreshGeneratedSource();
#if defined(Q_OS_WASM)
    Cook_->setEnabled(false);
    Reload_->setEnabled(false);
    Break_->setEnabled(false);
    ClearBreak_->setEnabled(false);
#endif
    Status_->setText(
        Path_.isEmpty() == true ? QString()
        : Dirty_ == true        ? QStringLiteral("Unsaved asset draft. Save before cooking.")
        : MapsMatch() == false
            ? QStringLiteral("Source maps are stale; cook, then build/reload before setting breakpoints.")
        : play.IsPausedInScript() == true
            ? QStringLiteral("Paused script under Editor Pause: state/effects are unpublished. Continue or step it to "
                             "finish the tick; Play then stays paused.")
        : play.ScriptPaused
            ? QStringLiteral(
                  "Paused script: state/effects are unpublished. Continue/step or restart before native reload.")
            : QStringLiteral(
                  "Cook prepares a candidate. Build / Reload activates it. Inspect obtains a fresh debugger cursor."));
    Q_EMIT DocumentChanged();
}
} // namespace ludus::editor

QString ludus::editor::ScriptWorkspace::GetPath() const
{
    return Path_;
}
