#include "internal/renderer_workspace.h"

#include "design_tokens.h"
#include "internal/automatic_shader_format.h"
#include "internal/code_conflict_banner.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor_area.h"
#include "internal/code_reference_assistance.h"
#include "internal/code_references_window.h"
#include "internal/code_text.h"
#include "internal/code_whitespace_map.h"
#include "internal/render_graph_history.h"
#include "internal/render_graph_json_references.h"
#include "internal/render_graph_live_build.h"
#include "internal/render_graph_preview_sources.h"
#include "internal/render_graph_shader_assistance.h"
#include "internal/render_graph_shader_language.h"
#include "internal/render_graph_shader_navigation.h"
#include "internal/render_graph_shader_usages.h"

#include <QAction>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMap>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStringList>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariant>
#include <QWidget>

namespace ludus::editor
{
namespace
{
const QString SHADER_TAB_PREFIX = QStringLiteral("shader:");
const QString GENERATED_TAB_PREFIX = QStringLiteral("generated:");
constexpr const char* SHADER_API_FILE_PROPERTY = "shaderApiFile";

class ShaderTabBinding final : public QObject
{
public:
    ShaderTabBinding(RenderGraphDocument& inoutDocument, CodeDocumentTab& inoutTab)
        : QObject(&inoutTab), Document(inoutDocument)
    {
    }

    RenderGraphCodeDocument Document;
};

/// Package references of a graph or manifest tab (code editor M7): the provider and the editor
/// assistance that uses it, which live and die with the tab.
class GraphReferenceBinding final : public QObject
{
public:
    GraphReferenceBinding(const RenderGraphDocument& document,
                          const QString& file,
                          RenderGraphReferenceHost& inoutHost,
                          CodeDocumentTab& inoutTab)
        : QObject(&inoutTab), Provider(document, file, inoutHost),
          Assistance(inoutTab.GetEditor(), inoutTab.GetController(), Provider)
    {
        setObjectName(QStringLiteral("renderGraphPackageReferences"));
    }

    RenderGraphJsonReferences Provider;
    CodeReferenceAssistance Assistance;
};
/// Moves shader actions into the existing tools menu when the tab is too narrow to show every label.
class ShaderToolbarLayout final : public QObject
{
public:
    ShaderToolbarLayout(QWidget& inoutControls,
                        RenderGraphShaderAssistance& inoutAssistance,
                        QToolButton& inoutTools,
                        const QList<QPushButton*>& buttons,
                        bool isRenderingWorkspace)
        : QObject(&inoutControls), mControls(inoutControls), mAssistance(inoutAssistance), mTools(inoutTools),
          mButtons(buttons), mIsRenderingWorkspace(isRenderingWorkspace)
    {
        mControls.installEventFilter(this);
    }

    void SetRenderingWorkspace(bool isRenderingWorkspace)
    {
        mIsRenderingWorkspace = isRenderingWorkspace;
        Update();
    }

    void Update()
    {
        if (mIsUpdating == true)
        {
            return;
        }
        mIsUpdating = true;
        const foundation::int32 gap = design::SPACING_EXTRA_SMALL;
        const foundation::int32 base = mAssistance.GetContextControlsWidth();
        const foundation::int32 available = mControls.contentsRect().width();
        foundation::int32 full = base;
        for (QPushButton* button : mButtons)
        {
            full += gap + button->sizeHint().width();
        }
        const bool shouldCollapse = mIsRenderingWorkspace == true || full > available;
        foundation::int32 used = full;
        if (shouldCollapse == true)
        {
            used += gap + mTools.sizeHint().width();
        }
        // Keep the earlier, more frequent actions in the row while they fit.
        foundation::int32 visibleCount = static_cast<foundation::int32>(mButtons.size());
        if (mIsRenderingWorkspace == true)
        {
            visibleCount = 0;
        }
        else if (shouldCollapse == true)
        {
            while (visibleCount > 0 && used > available)
            {
                --visibleCount;
                used -= gap + mButtons.at(visibleCount)->sizeHint().width();
            }
        }
        for (foundation::int32 index = 0; index < mButtons.size(); ++index)
        {
            mButtons.at(index)->setVisible(index < visibleCount);
        }
        mTools.setVisible(shouldCollapse);
        mIsUpdating = false;
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == &mControls &&
            (event->type() == QEvent::Resize || event->type() == QEvent::Show || event->type() == QEvent::FontChange ||
             event->type() == QEvent::StyleChange || event->type() == QEvent::LayoutRequest))
        {
            Update();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QWidget& mControls;
    RenderGraphShaderAssistance& mAssistance;
    QToolButton& mTools;
    QList<QPushButton*> mButtons;
    bool mIsRenderingWorkspace = false;
    bool mIsUpdating = false;
};

/// Combines location navigation and source selection while both fit without clipping.
class CodeHeaderLayout final : public QObject
{
public:
    CodeHeaderLayout(QWidget& inoutUpper,
                     QBoxLayout& inoutLayout,
                     RenderGraphShaderNavigationBar& inoutNavigation,
                     QWidget& inoutSource,
                     QComboBox& inoutFile)
        : QObject(&inoutUpper), mUpper(inoutUpper), mLayout(inoutLayout), mNavigation(inoutNavigation),
          mSource(inoutSource), mFile(inoutFile)
    {
        mUpper.installEventFilter(this);
        connect(&mFile, &QComboBox::currentTextChanged, this, [this]() { Update(); });
    }

    void Update()
    {
        if (mIsUpdating == true)
        {
            return;
        }
        mIsUpdating = true;
        QLabel* locationOrNull = mNavigation.findChild<QLabel*>(QStringLiteral("renderGraphShaderLocation"));
        const QString location = mNavigation.GetLocationText();
        const bool isDuplicate = location.isEmpty() == false && location == mFile.currentText();
        const foundation::int32 gap = design::SPACING_SMALL;
        const foundation::int32 character = mUpper.fontMetrics().averageCharWidth();
        foundation::int32 required = gap;
        bool hasExtraRows = false;
        const QList<QWidget*> navigationChildren =
            mNavigation.findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
        for (QWidget* child : navigationChildren)
        {
            if (child == locationOrNull)
            {
                if (isDuplicate == false)
                {
                    required +=
                        qMin(child->fontMetrics().horizontalAdvance(location), character * READABLE_PATH_CHARACTERS) +
                        gap;
                }
                continue;
            }
            if (child->isHidden() == true)
            {
                continue;
            }
            if (child->objectName() == QStringLiteral("renderGraphShaderBack") ||
                child->objectName() == QStringLiteral("renderGraphShaderForward") ||
                child->objectName() == QStringLiteral("renderGraphShaderPin"))
            {
                required += child->sizeHint().width() + gap;
            }
            else
            {
                hasExtraRows = true;
            }
        }
        if (mSource.layout() != nullptr)
        {
            QLayout* sourceLayout = mSource.layout();
            for (foundation::int32 index = 0; index < sourceLayout->count(); ++index)
            {
                QWidget* childOrNull = sourceLayout->itemAt(index)->widget();
                if (childOrNull == nullptr || childOrNull->isHidden() == true)
                {
                    continue;
                }
                if (childOrNull == &mFile)
                {
                    required += qMax(mFile.minimumSizeHint().width(), character * READABLE_PATH_CHARACTERS);
                }
                else
                {
                    required += childOrNull->sizeHint().width();
                }
                required += mSource.layout()->spacing() >= 0 ? mSource.layout()->spacing() : gap;
            }
        }
        const bool shouldCombine = hasExtraRows == false && required <= mUpper.width();
        mLayout.setDirection(shouldCombine == true ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
        mLayout.setStretch(1, shouldCombine == true ? 1 : 0);
        if (locationOrNull != nullptr)
        {
            locationOrNull->setVisible((shouldCombine == true && isDuplicate == true) == false);
        }
        mIsUpdating = false;
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == &mUpper && (event->type() == QEvent::Resize || event->type() == QEvent::Show ||
                                   event->type() == QEvent::LayoutRequest || event->type() == QEvent::FontChange ||
                                   event->type() == QEvent::StyleChange))
        {
            Update();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    static constexpr foundation::int32 READABLE_PATH_CHARACTERS = 28;
    QWidget& mUpper;
    QBoxLayout& mLayout;
    RenderGraphShaderNavigationBar& mNavigation;
    QWidget& mSource;
    QComboBox& mFile;
    bool mIsUpdating = false;
};

} // namespace

void RendererWorkspace::SetCodeEditorArea(CodeEditorArea& inoutArea)
{
    mShaderCodeArea = &inoutArea;
    mSourceController->Bind(nullptr);
    const foundation::int32 sourceView = mViews->indexOf(mSourceSplit->parentWidget());
    if (sourceView >= 0)
    {
        mViews->setTabVisible(sourceView, false);
    }

    QWidget* sourceHeader = mGraphSourceHeader;
    QWidget* header = new QWidget(&inoutArea);
    header->setObjectName(QStringLiteral("renderGraphCodeHeader"));
    QVBoxLayout* headerLayout = new QVBoxLayout(header);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(design::SPACING_EXTRA_SMALL);
    headerLayout->addWidget(mGraphSourceHeader);
    headerLayout->addWidget(mSourceStatus);
    mGraphSourceHeader = header;
    installShaderNavigation(*header);
    if (mShaderNavigation.isNull() == false)
    {
        QWidget* upper = new QWidget(header);
        upper->setObjectName(QStringLiteral("renderGraphCodeUpperHeader"));
        QBoxLayout* upperLayout = new QBoxLayout(QBoxLayout::TopToBottom, upper);
        upperLayout->setContentsMargins(0, 0, 0, 0);
        upperLayout->setSpacing(design::SPACING_EXTRA_SMALL);
        headerLayout->removeWidget(mShaderNavigation);
        headerLayout->removeWidget(sourceHeader);
        upperLayout->addWidget(mShaderNavigation);
        upperLayout->addWidget(sourceHeader, 1);
        headerLayout->insertWidget(0, upper);
        CodeHeaderLayout* responsive =
            new CodeHeaderLayout(*upper, *upperLayout, *mShaderNavigation, *sourceHeader, *mSourceFile);
        responsive->Update();
    }
    mSourceSplit = &inoutArea.InstallSessionWidgets(*header, *mSourceInterface->parentWidget());
    connect(mSourceSplit, &QSplitter::splitterMoved, this, &RendererWorkspace::rememberSourceSplitter);
    mReturnToGraph->show();
    mSourceFile->setPlaceholderText(QStringLiteral("Select package source"));
    QPushButton* sourceActionOrNull = findChild<QPushButton*>(QStringLiteral("renderGraphModeSource"));
    if (sourceActionOrNull != nullptr)
    {
        sourceActionOrNull->setText(QStringLiteral("Open Source"));
        sourceActionOrNull->setToolTip(QStringLiteral("Open a package source in Code"));
        sourceActionOrNull->setCheckable(false);
    }
    connect(mSourceFile, &QComboBox::activated, this, [this](int index) {
        CodeDocumentTab* originOrNull = activeGraphCodeTab();
        const QString file = mSourceFile->itemText(index);
        if (originOrNull != nullptr && originOrNull->GetPath() != file)
        {
            static_cast<void>(originOrNull->GetEditor().GetNavigation().Navigate({file, file, {}, 0, 0, false}));
        }
    });
    connect(&inoutArea, &CodeEditorArea::ActiveTabChanged, this, &RendererWorkspace::updateGraphCodeContext);
    connect(&inoutArea, &CodeEditorArea::SessionActionRequested, this, &RendererWorkspace::returnToBufferSizing);
    updateGraphCodeContext();
}

CodeEditor* RendererWorkspace::findAnalysisEditorOrNull(const QString& file) const
{
    if (mShaderCodeArea.isNull() == true)
    {
        return GetSourceFile() == file ? mSource : nullptr;
    }
    for (CodeDocumentTab* tab : mShaderCodeArea->GetTabs())
    {
        if (tab->GetSessionKey().startsWith(SHADER_TAB_PREFIX) == true && tab->GetPath() == file)
        {
            return &tab->GetEditor();
        }
    }
    return nullptr;
}

QStringList RendererWorkspace::getAnalysisFiles() const
{
    if (mShaderCodeArea.isNull() == true)
    {
        return {GetSourceFile()};
    }
    QStringList files;
    for (CodeDocumentTab* tab : mShaderCodeArea->GetTabs())
    {
        if (tab->GetSessionKey().startsWith(SHADER_TAB_PREFIX) == true)
        {
            files.append(tab->GetPath());
        }
    }
    return files;
}

CodeDocumentTab* RendererWorkspace::activeGraphCodeTab() const
{
    CodeDocumentTab* tabOrNull = mShaderCodeArea.isNull() == true ? nullptr : mShaderCodeArea->GetActiveTabOrNull();
    return tabOrNull != nullptr && tabOrNull->GetSessionKey().isEmpty() == false ? tabOrNull : nullptr;
}

const CodeEditor& RendererWorkspace::activeGraphSourceEditor() const
{
    const CodeDocumentTab* tabOrNull = activeGraphCodeTab();
    return tabOrNull == nullptr ? *mSource : tabOrNull->GetEditor();
}

bool RendererWorkspace::IsGraphCodeActive() const
{
    return activeGraphCodeTab() != nullptr;
}

bool RendererWorkspace::isGraphCodeVisible() const
{
    return mShaderCodeArea.isNull() == false && mShaderCodeArea->isVisible() == true;
}

void RendererWorkspace::SetCodeFocused(bool isFocused)
{
    mIsCodeFocused = isFocused;
    mSourceFocusToggle->setText(isFocused == true ? QStringLiteral("Restore Layout") : QStringLiteral("Focus Source"));
    updateGraphCodeContext();
}

RenderGraphShaderAssistance* RendererWorkspace::activeShaderAssistance() const
{
    if (mShaderCodeArea.isNull() == true)
    {
        return mSourceAssistance;
    }
    CodeDocumentTab* tabOrNull = activeGraphCodeTab();
    return tabOrNull == nullptr ? nullptr : tabOrNull->findChild<RenderGraphShaderAssistance*>();
}

QString RendererWorkspace::shaderInterfaceFile() const
{
    if (mShaderCodeArea.isNull() == true)
    {
        return mSourceFile->currentText();
    }
    const CodeDocumentTab* tabOrNull = activeGraphCodeTab();
    if (tabOrNull == nullptr)
    {
        return {};
    }
    return tabOrNull->GetSessionKey().startsWith(GENERATED_TAB_PREFIX) == true
               ? tabOrNull->property(SHADER_API_FILE_PROPERTY).toString()
               : tabOrNull->GetPath();
}

void RendererWorkspace::updateGraphCodeContext()
{
    if (mShaderCodeArea.isNull() == true)
    {
        return;
    }
    const CodeDocumentTab* tabOrNull = activeGraphCodeTab();
    mGraphSourceHeader->setVisible(tabOrNull != nullptr);
    if (tabOrNull != nullptr && tabOrNull->GetSessionKey().startsWith(SHADER_TAB_PREFIX) == true)
    {
        const QSignalBlocker blocker(mSourceFile);
        mSourceFile->setCurrentText(tabOrNull->GetPath());
    }
    if (tabOrNull != nullptr && tabOrNull->GetSessionKey().startsWith(GENERATED_TAB_PREFIX) == true)
    {
        const QSignalBlocker blocker(mSourceFile);
        mSourceFile->setCurrentIndex(-1);
    }
    mSourceStatus->setVisible(tabOrNull != nullptr);
    updateSourceInterfaceVisibility();
    updateSourceInterfaceContents();
    refreshShaderNavigation();
}

void RendererWorkspace::rememberGraphCodeOrigin()
{
    mGraphCodeOrigin = {mSelectedFile, mSelectedConfiguration, mSelectedNode};
}

bool RendererWorkspace::ShowCanvasAndShader()
{
    const CodeDocumentTab* activeOrNull = activeGraphCodeTab();
    if (activeOrNull == nullptr || activeOrNull->GetSessionKey().startsWith(SHADER_TAB_PREFIX) == false ||
        IsRenderGraphShaderSource(activeOrNull->GetPath()) == false)
    {
        QStringList sources = GetSelectedShaderSources();
        if (sources.isEmpty() == true)
        {
            // Start with an authored program, never an arbitrary include or graph JSON.
            const QJsonArray programs = QJsonDocument::fromJson(mDocument.GetDraft(manifestFile()))
                                            .object()
                                            .value(QStringLiteral("programs"))
                                            .toArray();
            for (const QJsonValueConstRef program : programs)
            {
                const QString file = program.toObject().value(QStringLiteral("source")).toString();
                if (IsRenderGraphShaderSource(file) == true && mDocument.GetFiles().contains(file) == true)
                {
                    sources.append(file);
                    break;
                }
            }
        }
        if (sources.isEmpty() == true || OpenGraphSource(sources.constFirst()) == false)
        {
            return false;
        }
    }
    mViews->setCurrentWidget(mCanvas);
    return true;
}

bool RendererWorkspace::OpenGraphSource(const QString& file, bool isPreview)
{
    if (mDocument.GetFiles().contains(file) == false)
    {
        return false;
    }
    rememberGraphCodeOrigin();
    return openShaderCodeTab(file, isPreview) != nullptr;
}

void RendererWorkspace::returnToGraph()
{
    const RenderGraphNodeSelection origin = mGraphCodeOrigin;
    mGraphCodeOrigin = {};
    mViews->setCurrentWidget(mCanvas);
    QJsonObject graph;
    if (origin.File.isEmpty() == false && mDocument.GetGraph(origin.File, graph) == true)
    {
        static_cast<void>(SelectNode(origin.File, origin.Configuration, origin.Node));
    }
    Q_EMIT GraphWorkspaceRequested();
    FocusActiveView();
}

void RendererWorkspace::openGraphCodeLine(const QString& file, foundation::int32 line, foundation::int32 column)
{
    CodeDocumentTab* originOrNull = isGraphCodeVisible() == true ? activeGraphCodeTab() : nullptr;
    const bool isInCurrentFile = originOrNull != nullptr && originOrNull->GetPath() == file;
    if (originOrNull == nullptr)
    {
        rememberGraphCodeOrigin();
    }
    else if (isInCurrentFile == false)
    {
        originOrNull->GetEditor().GetNavigation().RememberCurrent();
    }
    CodeDocumentTab* tabOrNull = openShaderCodeTab(file, false);
    if (tabOrNull != nullptr)
    {
        tabOrNull->GetEditor().GoToLine(line, column, isInCurrentFile);
    }
}

void RendererWorkspace::refreshGraphCodeDiagnostics()
{
    for (CodeDocumentTab* tab : mShaderCodeArea->GetTabs())
    {
        if (tab->GetSessionKey().startsWith(SHADER_TAB_PREFIX) == true)
        {
            applySourceDiagnostics(tab->GetEditor(), tab->GetPath());
        }
    }
}

void RendererWorkspace::setUpGraphCodeFormatting(CodeDocumentTab& inoutTab)
{
    const CodeLanguage language = inoutTab.GetEditor().GetLanguage();
    if (language != CodeLanguage::Lusl && language != CodeLanguage::Slang)
    {
        return;
    }
    ShaderFormatting* formatting = new ShaderFormatting(inoutTab.GetEditor(),
                                                        inoutTab.GetController(),
                                                        mShaderFormatStyle,
                                                        *this,
                                                        &inoutTab,
                                                        &inoutTab);
    connect(formatting, &ShaderFormatting::MessageChanged, mSourceStatus, &QLabel::setText);
    connect(&inoutTab, &CodeDocumentTab::SessionClosed, formatting, &ShaderFormatting::Cancel);
    formatting->UpdateAvailability();
}

void RendererWorkspace::revealShaderCodeTab(CodeDocumentTab& inoutTab)
{
    // Following a canvas selection (RW2) shows the tab in place: no workspace switch.
    if (mIsFollowingShaderSelection == false)
    {
        Q_EMIT ShaderCodeWorkspaceRequested();
    }
    static_cast<void>(mShaderCodeArea->ActivateTab(inoutTab));
    updateGraphCodeContext();
}

CodeDocumentTab* RendererWorkspace::openShaderCodeTab(const QString& file, bool isPreview)
{
    if (mShaderCodeArea.isNull() == true || mDocument.GetFiles().contains(file) == false)
    {
        return nullptr;
    }

    if (mGraphCodeOrigin.File.isEmpty() == true)
    {
        rememberGraphCodeOrigin();
    }
    const bool shouldPreview = isPreview == true && mDocument.IsFileDirty(file) == false;
    CodeDocumentTab& tab = mShaderCodeArea->OpenSessionTab(SHADER_TAB_PREFIX + file, file, shouldPreview);
    if (tab.GetController().IsBound() == false)
    {
        ShaderTabBinding* binding = new ShaderTabBinding(mDocument, tab);
        binding->Document.Bind(file, mEpoch);
        connect(&tab, &CodeDocumentTab::Failed, &tab, [&tab](const QString& message) {
            tab.GetBanner().ShowExplanation(message);
        });
        tab.BindSessionHost(&binding->Document);

        tab.ShowEditorControls();
        setUpGraphCodeFormatting(tab);
        CodeEditor& editor = tab.GetEditor();
        CodeNavigation& navigation = editor.GetNavigation();
        navigation.BeginSource(mDocument.GetPackageRoot(), file, mDocument.GetFiles());
        navigation.EndSource();
        navigation.SetViewHost(this, &mSource->GetNavigation());
        applySourceDiagnostics(editor, file);
        connect(&editor, &CodeEditor::AnalysisDiagnosticsChanged, this, &RendererWorkspace::AnalysisDiagnosticsChanged);
        // A closed tab takes its rows with it once it is gone from the area.
        connect(&tab, &QObject::destroyed, this, [this]() {
            QTimer::singleShot(0, this, &RendererWorkspace::AnalysisDiagnosticsChanged);
        });
        RenderGraphShaderAssistance* assistance =
            new RenderGraphShaderAssistance(mDocument, editor, tab.GetController(), mTooling, &tab);
        if (IsRenderGraphReferenceDocument(file) == true)
        {
            // Package references (code editor M7): Subgraph assets and configurations, shader
            // programs and sources complete, underline when missing, and open with Ctrl+click.
            GraphReferenceBinding* references = new GraphReferenceBinding(mDocument, file, *this, tab);
            connect(&references->Assistance,
                    &CodeReferenceAssistance::StatusChanged,
                    &tab,
                    [&tab](const QString& message) {
                        if (message.isEmpty() == false)
                        {
                            tab.GetBanner().ShowExplanation(message);
                        }
                        else if (tab.GetBanner().IsShowingConflict() == false)
                        {
                            tab.GetBanner().Dismiss();
                        }
                    });
        }
        // A rename across package files refreshes every view and restores the edited file's caret, as Undo does.
        connect(assistance, &RenderGraphShaderAssistance::WorkspaceEditApplied, this, [this]() {
            restoreSourceHistory(true);
        });
        QWidget* controls = new QWidget(&tab);
        QHBoxLayout* row = new QHBoxLayout(controls);
        controls->setObjectName(QStringLiteral("renderGraphShaderTabControls"));
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(design::SPACING_EXTRA_SMALL);
        row->addWidget(assistance, 1);
        QPushButton* include = new QPushButton(QStringLiteral("Insert Shared Include…"), controls);
        include->setObjectName(QStringLiteral("renderGraphInsertSharedIncludeInTab"));
        row->addWidget(include);
        connect(include, &QPushButton::clicked, &tab, [this, file, &tab]() {
            const QString message = insertSharedShaderInclude(tab, file);
            if (message.isEmpty() == false)
            {
                tab.GetBanner().ShowExplanation(message);
            }
        });
        // Used By (code editor M7): the graphs, nodes and programs that compile this source.
        QAction* usedBy = new QAction(QStringLiteral("Used By"), &editor);
        usedBy->setObjectName(QStringLiteral("codeEditor.shaderUsedBy"));
        usedBy->setToolTip(QStringLiteral("List the graphs, nodes, programs and variants that compile this shader."));
        usedBy->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        editor.addAction(usedBy);
        connect(usedBy, &QAction::triggered, &tab, [this, file, &tab]() {
            if (ShowShaderUsages(file) == false)
            {
                tab.GetBanner().ShowExplanation(
                    QStringLiteral("Used By needs the Used By tool window and a shader of the open render graph."));
            }
        });
        QPushButton* usedByButton = new QPushButton(usedBy->text(), controls);
        usedByButton->setObjectName(QStringLiteral("renderGraphShaderUsedBy"));
        usedByButton->setToolTip(usedBy->toolTip());
        row->addWidget(usedByButton);
        connect(usedByButton, &QPushButton::clicked, usedBy, &QAction::trigger);
        // Shader Explorer (RW2): this source's passes, stages, programs and includes.
        QAction* explore = new QAction(QStringLiteral("Show in Shader Explorer"), &editor);
        explore->setObjectName(QStringLiteral("codeEditor.showInShaderExplorer"));
        explore->setToolTip(QStringLiteral("List the passes and stages that compile this source and its includes."));
        explore->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        editor.addAction(explore);
        connect(explore, &QAction::triggered, &tab, [this, file, &tab]() {
            if (ShowInShaderExplorer(file) == false)
            {
                tab.GetBanner().ShowExplanation(QStringLiteral(
                    "Show in Shader Explorer needs the Shader Explorer tool window and a shader of the open render "
                    "graph."));
            }
        });
        QPushButton* exploreButton = new QPushButton(QStringLiteral("Shader Explorer"), controls);
        exploreButton->setObjectName(QStringLiteral("renderGraphShowInShaderExplorer"));
        exploreButton->setToolTip(explore->toolTip());
        row->addWidget(exploreButton);
        connect(exploreButton, &QPushButton::clicked, explore, &QAction::trigger);
        // Algorithm Library (#3695): the query providers this source declares and the passes that bind them.
        QAction* library = new QAction(QStringLiteral("Show in Algorithm Library"), &editor);
        library->setObjectName(QStringLiteral("codeEditor.showInAlgorithmLibrary"));
        library->setToolTip(QStringLiteral("List the query providers this source declares and the passes that use "
                                           "them."));
        library->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        editor.addAction(library);
        connect(library, &QAction::triggered, &tab, [this, file, &tab]() {
            if (ShowInProviderLibrary(file) == false)
            {
                tab.GetBanner().ShowExplanation(QStringLiteral(
                    "Show in Algorithm Library needs the Algorithm Library tool window and a file of the open render "
                    "graph."));
            }
        });
        // Target Code (code editor M7): the Metal this source's selected context compiles to.
        QAction* targetCode = new QAction(QStringLiteral("Target Code"), &editor);
        targetCode->setObjectName(QStringLiteral("codeEditor.shaderTargetCode"));
        targetCode->setToolTip(
            QStringLiteral("Compile this draft's selected shader context to target code and link it to the source."));
        targetCode->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        editor.addAction(targetCode);
        connect(targetCode, &QAction::triggered, &tab, [this, file, &tab]() {
            if (ShowShaderTargetCode(file) == false)
            {
                tab.GetBanner().ShowExplanation(QStringLiteral(
                    "Target Code needs the Target Code tool window and a shader of the open render graph."));
            }
        });
        QPushButton* targetCodeButton = new QPushButton(targetCode->text(), controls);
        targetCodeButton->setObjectName(QStringLiteral("renderGraphShaderTargetCode"));
        targetCodeButton->setToolTip(targetCode->toolTip());
        targetCodeButton->setEnabled(IsRenderGraphShaderSource(file));
        targetCode->setEnabled(targetCodeButton->isEnabled());
        row->addWidget(targetCodeButton);
        connect(targetCodeButton, &QPushButton::clicked, targetCode, &QAction::trigger);
        // Keep the context selector usable in a narrow split. Route menu entries to the
        // same controls so availability, the selected file and failure reporting stay in sync.
        QToolButton* tools = new QToolButton(controls);
        tools->setObjectName(QStringLiteral("renderingWorkspaceShaderTools"));
        tools->setText(QStringLiteral("Shader tools"));
        tools->setPopupMode(QToolButton::InstantPopup);
        QMenu* menu = new QMenu(tools);
        tools->setMenu(menu);
        row->addWidget(tools);
        const QList<QPushButton*> buttons =
            assistance->findChildren<QPushButton*>(QString(), Qt::FindDirectChildrenOnly) +
            controls->findChildren<QPushButton*>(QString(), Qt::FindDirectChildrenOnly);
        for (QPushButton* button : buttons)
        {
            QAction* entry = menu->addAction(button->text(), button, &QPushButton::click);
            entry->setToolTip(button->toolTip());
            connect(menu, &QMenu::aboutToShow, button, [entry, button]() { entry->setEnabled(button->isEnabled()); });
        }
        menu->setToolTipsVisible(true);
        ShaderToolbarLayout* responsive =
            new ShaderToolbarLayout(*controls, *assistance, *tools, buttons, mIsRenderingWorkspaceVisible);
        connect(this,
                &RendererWorkspace::RenderingWorkspaceVisibilityChanged,
                responsive,
                [responsive](bool isRenderingWorkspace) { responsive->SetRenderingWorkspace(isRenderingWorkspace); });
        responsive->Update();
        QLabel* status = assistance->GetStatusLabel();
        tab.AddSessionControls(*controls, *status);
        controls->setVisible(IsRenderGraphShaderSource(file));
        status->hide();
        connect(assistance, &RenderGraphShaderAssistance::StatusTextChanged, status, [status]() {
            status->setVisible(status->text().isEmpty() == false);
        });
        assistance->Update(mProjectRoot, mEpoch, manifestFile(), file, mBuildSettings);
        connect(assistance, &RenderGraphShaderAssistance::ResourceApiChanged, &tab, [this, &tab]() {
            if (activeGraphCodeTab() == &tab)
            {
                updateSourceInterfaceContents();
            }
        });
        connect(&tab, &CodeDocumentTab::SessionClosed, assistance, [assistance]() {
            assistance->Update({}, 0, {}, {}, {});
        });
        connect(&tab, &CodeDocumentTab::Edited, this, [this, file, &tab, &editor]() {
            tab.GetBanner().Dismiss();
            sourceTextEdited(file, editor.IsAdjustingLiteral());
        });
        connect(&editor, &CodeEditor::UndoRequested, this, [this]() { restoreShaderTabHistory(false); });
        connect(&editor, &CodeEditor::RedoRequested, this, [this]() { restoreShaderTabHistory(true); });
        mShaderCodeArea->RefreshSessionTabs();
    }
    revealShaderCodeTab(tab);
    return &tab;
}

CodeNavigation* RendererWorkspace::OpenNavigationTarget(const CodeNavigationTarget& target)
{
    if (mShaderCodeArea.isNull() == true)
    {
        return nullptr;
    }
    if (target.IsReadOnly == false)
    {
        if (target.Text.isEmpty() == false && QString::fromUtf8(mDocument.GetDraft(target.File)) != target.Text)
        {
            return nullptr;
        }
        CodeDocumentTab* tabOrNull = openShaderCodeTab(target.File, true);
        return tabOrNull == nullptr ? nullptr : &tabOrNull->GetEditor().GetNavigation();
    }

    const QString source = shaderInterfaceFile();
    const QByteArray digest = QCryptographicHash::hash(target.Text.toUtf8(), QCryptographicHash::Sha256).toHex();
    const QString key = GENERATED_TAB_PREFIX + QString::fromLatin1(digest) + QLatin1Char(':') + source;
    CodeDocumentTab& tab = mShaderCodeArea->OpenSessionTab(key, QStringLiteral("Generated shader source.slang"), true);
    tab.setProperty(SHADER_API_FILE_PROPERTY, source);
    const QString explanation = QStringLiteral("Read-only · Generated shader source\n%1").arg(target.Label);
    if (tab.IsReadOnly() == false)
    {
        tab.SetReadOnlySource(target.Text, explanation);
        // Nothing here can be formatted, so the refusal leads to the source that generated it.
        CodeEditor& editor = tab.GetEditor();
        editor.SetFormatSelectionUnavailableReason(QStringLiteral("Generated shader source is read-only."));
        connect(&editor, &CodeEditor::UnavailableCommandRequested, &tab, [&tab, source](const QString& message) {
            tab.GetBanner().ShowOwner(message, source);
        });
        connect(&tab.GetBanner(), &CodeConflictBanner::OwnerRequested, this, [this, source]() {
            static_cast<void>(openShaderCodeTab(source, false));
        });
    }
    else
    {
        tab.GetBanner().ShowExplanation(explanation);
    }
    CodeNavigation& navigation = tab.GetEditor().GetNavigation();
    navigation.SetViewHost(this, &mSource->GetNavigation());
    mShaderCodeArea->RefreshSessionTabs();
    revealShaderCodeTab(tab);
    return &navigation;
}

void RendererWorkspace::SetReferencesWindow(CodeReferencesWindow* windowOrNull)
{
    mReferencesWindow = windowOrNull;
}

bool RendererWorkspace::ShowReferences(CodeNavigation& inoutOrigin, const CodeReferenceResults& results)
{
    if (mReferencesWindow.isNull() == true)
    {
        return false;
    }
    mReferencesWindow->Show(inoutOrigin, results);
    return true;
}

void RendererWorkspace::SetShaderUsagesWindow(RenderGraphShaderUsagesWindow* windowOrNull)
{
    mShaderUsagesWindow = windowOrNull;
}

bool RendererWorkspace::ShowShaderUsages(const QString& file)
{
    if (mShaderUsagesWindow.isNull() == true || IsRenderGraphShaderSource(file) == false ||
        mDocument.GetFiles().contains(file) == false)
    {
        return false;
    }
    CodeDocumentTab* tabOrNull = nullptr;
    for (CodeDocumentTab* tab :
         mShaderCodeArea.isNull() == true ? QList<CodeDocumentTab*>{} : mShaderCodeArea->GetTabs())
    {
        if (tab->GetSessionKey() == SHADER_TAB_PREFIX + file)
        {
            tabOrNull = tab;
        }
    }
    tabOrNull = tabOrNull != nullptr ? tabOrNull : openShaderCodeTab(file, true);
    if (tabOrNull == nullptr)
    {
        return false;
    }
    mShaderUsagesWindow->Show(*this, *this, tabOrNull->GetEditor().GetNavigation(), FindShaderUsages(file));
    return true;
}

void RendererWorkspace::SetShaderTargetWindow(RenderGraphShaderTargetWindow* windowOrNull)
{
    mShaderTargetWindow = windowOrNull;
}

bool RendererWorkspace::ShowShaderTargetCode(const QString& file)
{
    if (mShaderTargetWindow.isNull() == true || IsRenderGraphShaderSource(file) == false ||
        mDocument.GetFiles().contains(file) == false)
    {
        return false;
    }
    CodeDocumentTab* tabOrNull = nullptr;
    for (CodeDocumentTab* tab :
         mShaderCodeArea.isNull() == true ? QList<CodeDocumentTab*>{} : mShaderCodeArea->GetTabs())
    {
        if (tab->GetSessionKey() == SHADER_TAB_PREFIX + file)
        {
            tabOrNull = tab;
        }
    }
    tabOrNull = tabOrNull != nullptr ? tabOrNull : openShaderCodeTab(file, true);
    RenderGraphShaderAssistance* assistanceOrNull =
        tabOrNull == nullptr ? nullptr : tabOrNull->findChild<RenderGraphShaderAssistance*>();
    if (assistanceOrNull == nullptr)
    {
        return false;
    }
    mShaderTargetWindow->Show(*assistanceOrNull, tabOrNull->GetEditor().GetNavigation());
    return true;
}

RenderGraphShaderUsages RendererWorkspace::FindShaderUsages(const QString& source) const
{
    return FindRenderGraphShaderUsages(mDocument, source);
}

bool RendererWorkspace::IsShaderUseCurrent(const RenderGraphShaderUsages& usages, const RenderGraphShaderUse& use) const
{
    return IsRenderGraphShaderUseCurrent(mDocument, usages, use);
}

bool RendererWorkspace::OpenShaderUse(const RenderGraphShaderUse& use)
{
    if (use.Kind == RenderGraphShaderUseKind::Registration)
    {
        // The program's manifest record is its only owner; open it at the record's ID.
        if (mDocument.GetFiles().contains(use.Manifest) == false)
        {
            return false;
        }
        const QStringList lines = QString::fromUtf8(mDocument.GetDraft(use.Manifest)).split(QLatin1Char('\n'));
        const QString identity = QStringLiteral("\"%1\"").arg(use.Program);
        foundation::int32 line = 1;
        for (qsizetype i = 0; i < lines.size(); ++i)
        {
            if (lines.at(i).contains(QStringLiteral("\"id\"")) == true && lines.at(i).contains(identity) == true)
            {
                line = static_cast<foundation::int32>(i + 1);
                break;
            }
        }
        openSourceLine(use.Manifest, line);
        return true;
    }
    QJsonObject graph;
    if (mDocument.GetGraph(use.Graph, graph) == false)
    {
        return false;
    }
    // RW2: the code row's Back returns to the shader and caret Used By was followed from.
    if (mShaderCodeArea.isNull() == false)
    {
        mShaderVisits.Record(captureShaderLocation());
    }
    mCanvas->GetHistory().PrepareDiagnosticVisit();
    mViews->setCurrentWidget(mCanvas);
    if (mShaderCodeArea.isNull() == false)
    {
        Q_EMIT GraphWorkspaceRequested();
    }
    if (SelectNode(use.Graph, use.Configuration, use.Node) == false)
    {
        return false;
    }
    mStatus->setText(QStringLiteral("Used By: %1 in %2").arg(DescribeRenderGraphShaderUse(use), use.Graph));
    FocusActiveView();
    refreshShaderNavigation();
    return true;
}

bool RendererWorkspace::OpenShaderEntry(const QString& file, const QString& function, bool& outHasEntryLine)
{
    outHasEntryLine = false;
    if (IsRenderGraphShaderSource(file) == false || mDocument.GetFiles().contains(file) == false)
    {
        return false;
    }
    const foundation::int32 line = FindRenderGraphEntryFunctionLine(mDocument.GetDraft(file), function);
    outHasEntryLine = line > 0;
    openSourceLine(file, outHasEntryLine == true ? line : 1);
    return true;
}

foundation::uint64 RendererWorkspace::GetDraftRevision() const
{
    return mDocument.GetRevision();
}

bool RendererWorkspace::IsPreviewCurrent(const RenderGraphPreviewIdentity& preview) const
{
    return preview.InputIdentity.isEmpty() == false && mDocument.IsLoaded() == true &&
           preview.RootFile == mDocument.GetRootGraph() &&
           preview.InputIdentity ==
               ComputeRenderGraphBuildIdentity(mDocument, preview.Configuration, RenderGraphSource::Draft);
}

RenderGraphPreviewPrograms RendererWorkspace::FindPreviewPrograms(const RenderGraphPreviewIdentity& preview) const
{
    return FindRenderGraphPreviewPrograms(mDocument, preview.RootFile, preview.Configuration);
}

bool RendererWorkspace::IsPreviewProgramCurrent(const RenderGraphPreviewPrograms& programs,
                                                const RenderGraphPreviewProgram& program) const
{
    return IsRenderGraphPreviewProgramCurrent(mDocument, programs, program);
}

bool RendererWorkspace::OpenReferencedFile(const QString& file, foundation::int32 line)
{
    if (mDocument.GetFiles().contains(file) == false)
    {
        return false;
    }
    openSourceLine(file, line > 0 ? line : 1);
    return true;
}

bool RendererWorkspace::OpenPreviewSource(const RenderGraphPreviewProgram& program, bool& outHasEntryLine)
{
    if (OpenShaderEntry(program.Use.Source, program.Use.Function, outHasEntryLine) == false)
    {
        return false;
    }
    mStatus->setText(QStringLiteral("Preview source: %1").arg(DescribeRenderGraphPreviewProgram(program)));
    return true;
}

bool RendererWorkspace::ShowPreviewNode(const RenderGraphPreviewProgram& program)
{
    QJsonObject graph;
    if (mDocument.GetGraph(program.Use.Graph, graph) == false)
    {
        return false;
    }
    mCanvas->GetHistory().PrepareDiagnosticVisit();
    mViews->setCurrentWidget(mCanvas);
    if (mShaderCodeArea.isNull() == false)
    {
        Q_EMIT GraphWorkspaceRequested();
    }
    if (SelectNode(program.Use.Graph, program.Use.Configuration, program.Use.Node) == false)
    {
        return false;
    }
    mStatus->setText(QStringLiteral("Preview node: %1 in %2 · %3")
                         .arg(program.Instance, program.Use.Graph, program.Use.Configuration));
    FocusActiveView();
    return true;
}

void RendererWorkspace::RequestPreviewBuild()
{
    static_cast<void>(BuildAndPreview());
}

CodeNavigation* RendererWorkspace::ActivateNavigationView(CodeNavigation* viewOrNull, const QString& file)
{
    if (mShaderCodeArea.isNull() == true)
    {
        return nullptr;
    }
    for (CodeDocumentTab* tab : mShaderCodeArea->GetTabs())
    {
        if (&tab->GetEditor().GetNavigation() == viewOrNull)
        {
            revealShaderCodeTab(*tab);
            return viewOrNull;
        }
    }
    CodeDocumentTab* tabOrNull = file.isEmpty() == true ? nullptr : openShaderCodeTab(file, true);
    return tabOrNull == nullptr ? nullptr : &tabOrNull->GetEditor().GetNavigation();
}

QString RendererWorkspace::prepareShaderSave()
{
    // Save owns the entire package, including dirty files whose views have closed. Cancel delayed
    // typing edits even when the user chose Off for Save, so they cannot dirty a just-saved file.
    mSourceFormatting->Cancel();
    if (mShaderCodeArea.isNull() == false)
    {
        for (CodeDocumentTab* tab : mShaderCodeArea->GetTabs())
        {
            ShaderFormatting* formattingOrNull = tab->findChild<ShaderFormatting*>();
            if (tab->GetSessionKey().startsWith(SHADER_TAB_PREFIX) == true && formattingOrNull != nullptr)
            {
                formattingOrNull->Cancel();
            }
        }
    }
    const foundation::uint64 revision = mDocument.GetRevision();
    QMap<QString, QByteArray> replacements;
    QElapsedTimer clock;
    clock.start();
    for (const QString& file : mDocument.GetFiles())
    {
        if (IsRenderGraphShaderSource(file) == false || mDocument.IsFileDirty(file) == false)
        {
            continue;
        }
        ShaderFormatContext context = GetShaderFormatContext(nullptr);
        context.SourcePath = QDir(mDocument.GetPackageRoot()).filePath(file);
        const CodeLanguage language = IsLuslShaderSource(file) == true ? CodeLanguage::Lusl : CodeLanguage::Slang;
        const foundation::int32 remaining =
            static_cast<foundation::int32>(qMax<qint64>(0, mShaderSaveMilliseconds - clock.elapsed()));
        const ShaderSaveLayout layout =
            PrepareShaderSave(language, context, mDocument.GetDraft(file), mDocument.GetSaved(file), remaining);
        if (layout.Warning.isEmpty() == false)
        {
            return file + QStringLiteral(": ") + layout.Warning;
        }
        if (layout.Replacement.isNull() == false)
        {
            replacements.insert(file, layout.Replacement);
        }
    }
    if (replacements.isEmpty() == true)
    {
        return {};
    }
    const CodeDocumentTab* activeOrNull = activeGraphCodeTab();
    const CodeDocumentController& controller =
        activeOrNull == nullptr ? *mSourceController : activeOrNull->GetController();
    const RenderGraphTextState before{activeOrNull == nullptr ? GetSourceFile() : activeOrNull->GetPath(),
                                      controller.CaptureSelection()};
    RenderGraphTextState after = before;
    if (replacements.contains(before.File) == true)
    {
        const QByteArray original = mDocument.GetDraft(before.File);
        const QByteArray formatted = replacements.value(before.File);
        QString oldText;
        QString newText;
        CodeWhitespaceMap map;
        CodeSecondaryCursor cursor;
        if (DecodeCodeText(original, oldText) == true && DecodeCodeText(formatted, newText) == true &&
            CodeWhitespaceMap::MakeForShader(oldText, newText, map) == true &&
            GetCodeCursorPosition(original, before.Selection.AnchorBytes, cursor.Anchor) == true &&
            GetCodeCursorPosition(original, before.Selection.CaretBytes, cursor.Caret) == true)
        {
            cursor = map.MapSelection(cursor);
            static_cast<void>(GetCodeByteOffset(formatted, cursor.Anchor, after.Selection.AnchorBytes));
            static_cast<void>(GetCodeByteOffset(formatted, cursor.Caret, after.Selection.CaretBytes));
        }
    }
    if (mDocument.ReplaceTexts(revision, replacements, "Format shaders on save", before, after) != CodeEditStatus::Ok)
    {
        return QStringLiteral("Saved without formatting. Check shader sizes and run Format Document.");
    }
    mSourceController->Synchronize();
    return {};
}

void RendererWorkspace::refreshShaderCodeTabs()
{
    if (mShaderCodeArea.isNull() == true)
    {
        return;
    }
    const QStringList files = mDocument.GetFiles();
    for (CodeDocumentTab* tab : mShaderCodeArea->GetTabs())
    {
        if (tab->GetSessionKey().startsWith(SHADER_TAB_PREFIX) == false)
        {
            continue;
        }
        const QString& file = tab->GetPath();
        if (files.contains(file) == false)
        {
            mShaderCodeArea->CloseSessionTab(*tab);
            continue;
        }
        tab->MirrorFromHost();
        CodeNavigation& navigation = tab->GetEditor().GetNavigation();
        navigation.BeginSource(mDocument.GetPackageRoot(), file, files);
        navigation.EndSource();
        RenderGraphShaderAssistance* assistanceOrNull = tab->findChild<RenderGraphShaderAssistance*>();
        if (assistanceOrNull != nullptr)
        {
            assistanceOrNull->Update(mProjectRoot, mEpoch, manifestFile(), file, mBuildSettings);
        }
    }
    mShaderCodeArea->RefreshSessionTabs();
}

void RendererWorkspace::resetShaderCodeTabs()
{
    clearBufferSizingReturn();
    resetShaderNavigation();
    mGraphCodeOrigin = {};
    if (mShaderCodeArea.isNull() == false)
    {
        mShaderCodeArea->CloseSessionTabs();
    }
}

void RendererWorkspace::restoreShaderTabHistory(bool shouldRedo)
{
    if ((shouldRedo == true ? mDocument.Redo() : mDocument.Undo()) == false)
    {
        return;
    }
    restoreSourceHistory(false);
    restoreGraphCodeSelection(mDocument.GetHistoryTextState());
}

void RendererWorkspace::restoreGraphCodeSelection(const RenderGraphTextState& state)
{
    if (state.File.isEmpty() == false)
    {
        CodeDocumentTab* tabOrNull = openShaderCodeTab(state.File, false);
        if (tabOrNull != nullptr)
        {
            tabOrNull->GetController().RestoreSelection(state.Selection);
        }
    }
}
} // namespace ludus::editor
