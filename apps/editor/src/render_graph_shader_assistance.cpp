#include "internal/render_graph_shader_assistance.h"
#include "internal/render_graph_shader_edits.h"

#include <ludus/foundation/base/core.h>

#include "design_tokens.h"
#include "internal/code_text.h"
#include "internal/flow_layout.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_lusl_context.h"
#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_language.h"

#include <QByteArrayView>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QUrl>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// The read-only field of the shader context chooser. A line edit keeps its caret at the end of a text it was given,
/// so a context name wider than the field showed its tail ("uteWithNamedTextures1…"). The field reads from the start
/// instead, and while it is not being used shortens the name at its end with an ellipsis; focusing it (to select and
/// copy the whole ID) shows the text itself, scrolled to its start.
class ContextLineEdit final : public QLineEdit
{
public:
    explicit ContextLineEdit(QWidget* parentOrNull) : QLineEdit(parentOrNull)
    {
        setReadOnly(true);
        connect(this, &QLineEdit::textChanged, this, [this]() { home(false); });
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        const QRect room = contentsRect().marginsRemoved(textMargins());
        if (hasFocus() == true || hasSelectedText() == true || text().isEmpty() == true ||
            fontMetrics().horizontalAdvance(text()) <= room.width())
        {
            QLineEdit::paintEvent(event);
            return;
        }
        QPainter painter(this);
        painter.setPen(palette().color(isEnabled() == true ? QPalette::Normal : QPalette::Disabled, QPalette::Text));
        painter.setFont(font());
        painter.drawText(room,
                         Qt::AlignLeft | Qt::AlignVCenter,
                         fontMetrics().elidedText(text(), Qt::ElideRight, room.width()));
    }
    void resizeEvent(QResizeEvent* event) override
    {
        QLineEdit::resizeEvent(event);
        home(false);
    }
    void focusOutEvent(QFocusEvent* event) override
    {
        QLineEdit::focusOutEvent(event);
        deselect();
        home(false);
    }
};

constexpr int32 PREPARATION_TIMEOUT_MILLISECONDS = 15000;
/// Characters of context text kept readable before shader actions move into the overflow menu.
constexpr int32 CONTEXT_READABLE_CHARACTERS = 16;
/// The selector may shrink to this many characters before the assistance row wraps.
constexpr int32 CONTEXT_MINIMUM_CHARACTERS = 8;
/// Coalesce edits before capturing and staging a new package for each consumer.
constexpr int32 DEPENDENCY_DELAY_MILLISECONDS = 250;
/// A target compile runs the real build stage compiler, which takes longer than preparing a
/// language context.
constexpr int32 TARGET_CODE_TIMEOUT_MILLISECONDS = 60000;
/// The context chooser's item role holding the status bar's shorter label.
constexpr int32 SHORT_LABEL_ROLE = Qt::UserRole + 1;
/// Below mTemporary: the contexts the language server reads.
const QString CONTEXT_ROOT = QStringLiteral("language");
/// The authored program IDs a context item lists, for PreferContext.
constexpr int32 PROGRAMS_ROLE = Qt::UserRole + 2;
#if !defined(Q_OS_WASM)
constexpr isize MAX_DRAFT_INPUT_BYTES = LUDUS_EDITOR_SHADER_CONTEXT_INPUT_BYTES;
constexpr isize JSON_CONTAINER_EDGE_BYTES = 2;
constexpr isize JSON_STRING_EDGE_BYTES = 2;
constexpr isize JSON_SEPARATOR_BYTES = 1;
#endif
} // namespace

RenderGraphShaderAssistance::RenderGraphShaderAssistance(RenderGraphDocument& inoutDocument,
                                                         CodeEditor& inoutEditor,
                                                         CodeDocumentController& inoutController,
                                                         const ToolingPaths& tooling,
                                                         QWidget* parentOrNull)
    : QWidget(parentOrNull), mDocument(inoutDocument), mEditor(inoutEditor), mController(inoutController),
      mAssistance(inoutEditor, inoutController, this), mTooling(tooling), mJob(this), mTargetJob(this),
      mContexts(new QComboBox(this)), mRetry(new QPushButton(QStringLiteral("Retry assistance"), this)),
      mStatus(new QLabel(this))
{
    setObjectName(QStringLiteral("renderGraphShaderAssistance"));
    mAssistance.SetWorkspaceEditHost(this);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    FlowLayout* row = new FlowLayout(nullptr, design::SPACING_EXTRA_SMALL);
    row->SetKeepsNaturalWidths(true);
    row->SetCentresItemsVertically(true);
    row->SetFlexibleWidget(mContexts);
    QLabel* label = new QLabel(QStringLiteral("Shader context"), this);
    mContextLabelOrNull = label;
    label->setObjectName(QStringLiteral("shaderProgramContextLabel"));
    label->setBuddy(mContexts);
    row->addWidget(label);
    mContexts->setObjectName(QStringLiteral("shaderProgramContext"));
    mContexts->setAccessibleName(QStringLiteral("Shader program context"));
    mContexts->setEditable(true);
    mContexts->setLineEdit(new ContextLineEdit(mContexts));
    mContexts->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mContexts->setMinimumWidth(fontMetrics().averageCharWidth() * CONTEXT_MINIMUM_CHARACTERS);
    mContexts->setPlaceholderText(QStringLiteral("Ctrl+Space: complete · Ctrl+Shift+Space: signature help"));
    row->addWidget(mContexts);
    mRetry->setToolTip(
        QStringLiteral("Recreate the current draft's compiler context and restart failed shader assistance."));
    row->addWidget(mRetry);
    // Show Log (CE20): the language server's retained diagnostic output.
    QPushButton* log = new QPushButton(QStringLiteral("Show Log"), this);
    log->setObjectName(QStringLiteral("shaderAssistanceLog"));
    log->setToolTip(QStringLiteral("Show the language server's diagnostic output since it last started."));
    row->addWidget(log);
    layout->addLayout(row);
    connect(log, &QPushButton::clicked, this, [this]() {
        const QString text = mAssistance.GetServerLog();
        QMessageBox box(QMessageBox::Information,
                        QStringLiteral("Language server log"),
                        text.isEmpty() == true
                            ? QStringLiteral("The language server has written no diagnostic output since it started.")
                            : QStringLiteral("The language server's diagnostic output is in Show Details."),
                        QMessageBox::Close,
                        this);
        if (text.isEmpty() == false)
        {
            box.setDetailedText(text);
        }
        box.exec();
    });
    mStatus->setObjectName(QStringLiteral("shaderAssistanceStatus"));
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setWordWrap(false);
    mStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mStatus->setFixedHeight(mStatus->fontMetrics().height());
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    // The host places the status line (GetStatusLabel), under the editor, so the header stays one row.
    connect(&mAssistance, &CodeAssistance::StatusChanged, this, &RenderGraphShaderAssistance::setStatus);
    connect(&mAssistance, &CodeAssistance::ContextRequested, this, &RenderGraphShaderAssistance::prepare);
    mDependencyDelay.setSingleShot(true);
    mDependencyDelay.setInterval(DEPENDENCY_DELAY_MILLISECONDS);
    connect(&mDependencyDelay, &QTimer::timeout, this, &RenderGraphShaderAssistance::prepare);
    mContextCheckDelay.setSingleShot(true);
    mContextCheckDelay.setInterval(DEPENDENCY_DELAY_MILLISECONDS);
    connect(&mContextCheckDelay, &QTimer::timeout, this, &RenderGraphShaderAssistance::refreshInProcess);
    connect(&mAssistance, &CodeAssistance::ContextCancelled, this, [this]() {
        // Dismissing completion must not discard a pending dependency refresh.
        if (mShouldStartAnalysis == false)
        {
            cancelPreparation();
        }
    });
    connect(mContexts, &QComboBox::activated, this, [this](int32 index) {
        SelectContext(mContexts->itemData(index).toString());
    });
    // The status bar's picker (code editor M7) chooses through the editor it mirrors.
    connect(&inoutEditor, &CodeEditor::ShaderContextRequested, this, &RenderGraphShaderAssistance::SelectContext);
    connect(mRetry, &QPushButton::clicked, this, [this, &inoutEditor]() {
        mSelectedContext.clear();
        mContexts->clear();
        publishContexts();
        inoutEditor.setFocus();
        mAssistance.Request(false);
    });
    connect(&mJob, &RenderGraphJob::Finished, this, &RenderGraphShaderAssistance::accept);
    mDeadline.setSingleShot(true);
    mDeadline.setInterval(PREPARATION_TIMEOUT_MILLISECONDS);
    connect(&mDeadline, &QTimer::timeout, this, [this]() {
        mShouldStartAnalysis = false;
        mAssistance.Cancel();
        setStatus(QStringLiteral("Shader context preparation timed out. Check the graph and Retry assistance."));
    });
    connect(&mTargetJob, &RenderGraphJob::Finished, this, &RenderGraphShaderAssistance::acceptTarget);
    mTargetDeadline.setSingleShot(true);
    mTargetDeadline.setInterval(TARGET_CODE_TIMEOUT_MILLISECONDS);
    connect(&mTargetDeadline, &QTimer::timeout, this, [this]() {
        cancelTarget();
        mTargetMessage = QStringLiteral("Target code compilation timed out. Check the shader tools and Refresh.");
        Q_EMIT TargetCodeChanged();
    });
#if defined(Q_OS_WASM)
    // No server process, so no log of one.
    log->setEnabled(false);
#endif
}

foundation::int32 RenderGraphShaderAssistance::GetContextControlsWidth() const
{
    const foundation::int32 labelWidth =
        mContextLabelOrNull != nullptr ? mContextLabelOrNull->sizeHint().width() + design::SPACING_EXTRA_SMALL : 0;
    const foundation::int32 contextWidth =
        qMax(mContexts->minimumSizeHint().width(), fontMetrics().averageCharWidth() * CONTEXT_READABLE_CHARACTERS);
    return labelWidth + contextWidth;
}

void RenderGraphShaderAssistance::cancelPreparation()
{
    ++mNextRequest;
    mHasPending = false;
    mDeadline.stop();
    mJob.Cancel();
}

void RenderGraphShaderAssistance::SelectContext(const QString& identity)
{
    if (mFile.isEmpty() == true || canAssist() == false)
    {
        return;
    }
    if (identity.isEmpty() == false)
    {
        cancelPreparation();
        mResult = {};
        mDependencyDelay.stop();
        mShouldStartAnalysis = false;
        mAssistance.ClearContext();
        cancelTarget();
        mSelectedContext = identity;
        mShouldStartAnalysis = true;
        mPreferredContext.clear();
        const QSignalBlocker blocker(mContexts);
        const int32 index = mContexts->findData(identity);
        if (index >= 0)
        {
            mContexts->setCurrentIndex(index);
        }
        publishContexts();
        Q_EMIT ResourceApiChanged();
        Q_EMIT TargetCodeChanged();
    }
    prepare();
}

bool RenderGraphShaderAssistance::canAssist() const
{
    return mIsInProcess == true ? IsLuslShaderSource(mFile) : IsRenderGraphShaderSource(mFile);
}

void RenderGraphShaderAssistance::publishContexts()
{
    CodeShaderContextState state;
    state.IsAvailable = canAssist();
    state.Selected = mSelectedContext;
    state.Message = mStatus->toolTip();
    for (int32 index = 0; index < mContexts->count(); ++index)
    {
        state.Contexts.append({mContexts->itemData(index).toString(),
                               mContexts->itemData(index, SHORT_LABEL_ROLE).toString(),
                               mContexts->itemData(index, Qt::ToolTipRole).toString()});
    }
    mEditor.SetShaderContextState(state);
}

void RenderGraphShaderAssistance::setStatus(const QString& message)
{
    mStatus->setText(message.simplified());
    mStatus->setToolTip(message);
    // The status bar's picker shows the same outcome and repair in its tooltip.
    publishContexts();
    Q_EMIT StatusTextChanged();
}

QByteArray RenderGraphShaderAssistance::getIdentity() const
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const QJsonObject scope{{QStringLiteral("project"), mProject},
                            {QStringLiteral("epoch"), QStringLiteral("%1").arg(mEpoch)},
                            {QStringLiteral("manifest"), mManifest},
                            {QStringLiteral("source"), mFile},
                            {QStringLiteral("helper"), mSettings.Tools.Helper},
                            {QStringLiteral("compiler"), mSettings.Tools.Compiler},
                            {QStringLiteral("override"), mSettings.ShouldOverrideTools}};
    hash.addData(QJsonDocument(scope).toJson(QJsonDocument::Compact));
    for (const QString& file : mDocument.GetFiles())
    {
        hash.addData(file.toUtf8());
        hash.addData(QByteArrayView("\0", 1));
        hash.addData(mDocument.GetDraft(file));
    }
    return hash.result();
}

CodeEditStatus RenderGraphShaderAssistance::ApplyWorkspaceEdit(const CodeDocumentIdentity& expected,
                                                               const QList<CodeWorkspaceFileChange>& changes,
                                                               int32 caret,
                                                               const char* name)
{
    if (mFile.isEmpty() == true || expected != mController.Capture().Identity)
    {
        return CodeEditStatus::Conflict;
    }
    // Every file is checked and rebuilt before the package changes anything.
    QMap<QString, QByteArray> files;
    for (const CodeWorkspaceFileChange& change : changes)
    {
        const QString file = change.File.isEmpty() == true ? mFile : change.File;
        const QByteArray draft = mDocument.GetDraft(file);
        QString text;
        if (mDocument.GetFiles().contains(file) == false || DecodeCodeText(draft, text) == false ||
            text != change.Text || files.contains(file) == true)
        {
            return CodeEditStatus::Conflict;
        }
        QByteArray result;
        if (ApplyCodeWorkspaceEditBytes(draft, change.Edits, result) == false)
        {
            return CodeEditStatus::InvalidText;
        }
        files.insert(file, result);
    }
    const QByteArray current = files.value(mFile, mDocument.GetDraft(mFile));
    usize caretBytes = 0;
    if (GetCodeByteOffset(current, caret, caretBytes) == false)
    {
        caretBytes = 0;
    }
    const CodeEditStatus status = mDocument.ReplaceTexts(expected.Revision,
                                                         files,
                                                         name,
                                                         {mFile, mController.CaptureSelection()},
                                                         {mFile, {caretBytes, caretBytes}});
    if (status == CodeEditStatus::Ok)
    {
        Q_EMIT WorkspaceEditApplied();
    }
    return status;
}

void RenderGraphShaderAssistance::Update(const QString& project,
                                         uint64 epoch,
                                         const QString& manifest,
                                         const QString& file,
                                         const RenderGraphBuildSettings& settings)
{
    if (project != mProject || epoch != mEpoch || manifest != mManifest || file != mFile || settings != mSettings)
    {
        mDependencyDelay.stop();
        cancelPreparation();
        mShouldStartAnalysis = false;
        mAssistance.ClearContext();
        cancelTarget();
        mTargetCode = {};
        mTargetMessage.clear();
        mResult = {};
        mResourceApiRevision = 0;
        mRequestedResourceRevision = 0;
        mSelectedContext.clear();
        mPreferredContext.clear();
        mContexts->clear();
        mProject = project;
        mEpoch = epoch;
        mManifest = manifest;
        mFile = file;
        mSettings = settings;
        mContextCheckDelay.stop();
        mGeneratedHeaders.clear();
        mContextArguments.clear();
        mContextSource.clear();
        mHasInProcessRequest = false;
        mDependencies.clear();
        mInterfaces.clear();
        mSourceDraft.clear();
        mDirectIncludes.clear();
        mContexts->setEnabled(canAssist());
        mRetry->setEnabled(canAssist());
        setStatus(canAssist() == false && IsRenderGraphShaderSource(mFile) == true
                      ? QStringLiteral("Slang completion and signature help are available in the native editor. LUSL "
                                       "sources have them here.")
                      : QString());
        Q_EMIT TargetCodeChanged();
    }
    if (canAssist() == true)
    {
        updateDependencies();
        if (mHasInProcessRequest == true && mContextRevision != mDocument.GetRevision())
        {
            mContextRevision = mDocument.GetRevision();
            mContextCheckDelay.start();
        }
    }
    setVisible(IsRenderGraphShaderSource(file));
    publishContexts();
}

void RenderGraphShaderAssistance::updateDependencies()
{
    QMap<QString, QByteArray> interfaces;
    // The in-process service already compares generated headers in refreshInProcess.
    if (mIsInProcess == false)
    {
        for (const QString& file : mDocument.GetFiles())
        {
            if (file.endsWith(QStringLiteral(".lurender.json")) == true ||
                file.endsWith(QStringLiteral(".lushader.json")) == true)
            {
                interfaces.insert(file, mDocument.GetDraft(file));
            }
        }
    }
    const bool hasInterfaceChange = mInterfaces.isEmpty() == false && interfaces != mInterfaces;
    mInterfaces = Move(interfaces);
    bool hasIncludeChange = false;
    for (QMap<QString, QByteArray>::const_iterator input = mDependencies.cbegin(); input != mDependencies.cend();
         ++input)
    {
        if (mDocument.GetDraft(input.key()) != input.value())
        {
            hasIncludeChange = true;
            break;
        }
    }
    const bool hasChanged = hasIncludeChange == true || hasInterfaceChange == true;
    const QByteArray source = mDocument.GetDraft(mFile);
    if (hasChanged == false && source == mSourceDraft)
    {
        return;
    }

    // An inactive tab may never have requested a compiler context. Follow
    // literal includes from the draft, stopping at cycles and SDK boundaries.
    const RenderGraphSnapshot draft = mDocument.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    QStringList direct;
    static_cast<void>(GetRenderGraphShaderIncludes(draft.Files, mFile, direct));
    mSourceDraft = source;
    if (hasChanged == false && direct == mDirectIncludes)
    {
        // Ordinary typing only changes the server overlay. Keep the compiler's
        // linked inputs and avoid walking their transitive includes again.
        return;
    }
    // A package edit need not start a language server for every unopened context.
    const bool shouldRefresh = hasIncludeChange == true || mSelectedContext.isEmpty() == false ||
                               mShouldStartAnalysis == true || mJob.IsActive() == true;
    mDirectIncludes = direct;
    QMap<QString, QByteArray> dependencies;
    QStringList pending = direct;
    while (pending.isEmpty() == false)
    {
        const QString file = pending.takeLast();
        if (file == mFile || dependencies.contains(file) == true)
        {
            continue;
        }
        dependencies.insert(file, draft.Files.value(file));
        QStringList includes;
        static_cast<void>(GetRenderGraphShaderIncludes(draft.Files, file, includes));
        pending.append(includes);
    }
    mDependencies = Move(dependencies);
    if (shouldRefresh == true)
    {
        // The consumer's own URI, version and bytes can all match a late report
        // for an obsolete header. Retire that client before the debounce window.
        cancelPreparation();
        mResult = {};
        mShouldStartAnalysis = true;
        mAssistance.ClearContext();
        setStatus(QStringLiteral("Shader inputs changed. Refreshing draft declarations and completion…"));
        mDependencyDelay.start();
    }
}

void RenderGraphShaderAssistance::RequestResourceApi()
{
    // Resource access functions come from the build's reflection, which the in-process context has not.
    const uint64 revision = mDocument.GetRevision();
    if (mIsInProcess == false && mRequestedResourceRevision != revision && mResourceApiRevision != revision &&
        (mDocument.GetDraft(mFile).contains("Resources") == true ||
         FindShaderBufferCallbacks(mDocument.GetDraft(mManifest), mFile).isEmpty() == false))
    {
        mRequestedResourceRevision = revision;
        mShouldStartAnalysis = true;
        prepare();
    }
}

bool RenderGraphShaderAssistance::MatchesProgram(const QString& program) const
{
    if (mPreferredContext.isEmpty() == false)
    {
        return mPreferredContext == program;
    }
    if (mSelectedContext.isEmpty() == true || mSelectedContext == program)
    {
        return true;
    }
    // Like findPreferredContext, prefer an exact unit ID. The authored list
    // names every program sharing the file, even those with their own unit.
    return mContexts->findData(program) < 0 &&
           mContexts->itemData(mContexts->findData(mSelectedContext), PROGRAMS_ROLE).toStringList().contains(program) ==
               true;
}

bool RenderGraphShaderAssistance::HasCurrentResourceApi() const
{
    return mResourceApiRevision == mDocument.GetRevision() && mResult.isEmpty() == false &&
           mResult.value(QStringLiteral("context")).toString() == mSelectedContext;
}

QJsonArray RenderGraphShaderAssistance::GetResourceApi() const
{
    return HasCurrentResourceApi() == true ? mResult.value(QStringLiteral("resources")).toArray() : QJsonArray();
}

bool RenderGraphShaderAssistance::stageInProcess(const RenderGraphLuslContext& context)
{
    // One directory per set of inputs other than the edited text, so changed inputs restart the service: it reads
    // headers as they were when it started. The edited text reaches it through the document it opens.
    QCryptographicHash identity(QCryptographicHash::Sha256);
    for (QMap<QString, QByteArray>::const_iterator file = context.Files.cbegin(); file != context.Files.cend(); ++file)
    {
        identity.addData(file.key().toUtf8());
        identity.addData(QByteArrayView("\0", 1));
        if (file.key() != mFile)
        {
            identity.addData(QCryptographicHash::hash(file.value(), QCryptographicHash::Sha256));
        }
    }
    // Use one physical path for the service root and every document URI. The service
    // opens a rooted filesystem, and macOS normally places TMPDIR below the /var link.
    const QString temporary = QFileInfo(mTemporary.path()).canonicalFilePath();
    if (temporary.isEmpty() == true)
    {
        return false;
    }
    const QDir root(QDir(temporary).filePath(CONTEXT_ROOT));
    const QString name = QString::fromLatin1(identity.result().toHex());
    if (root.exists(name) == false && QDir(root).removeRecursively() == false)
    {
        return false;
    }
    const QDir directory(root.filePath(name));
    QJsonArray sources;
    for (QMap<QString, QByteArray>::const_iterator file = context.Files.cbegin(); file != context.Files.cend(); ++file)
    {
        const QString path = directory.filePath(file.key());
        if (QFile::exists(path) == false || file.key() == mFile)
        {
            QFile output(path);
            if (QDir().mkpath(QFileInfo(path).absolutePath()) == false || output.open(QIODevice::WriteOnly) == false ||
                output.write(file.value()) != file.value().size() || output.flush() == false)
            {
                // A later attempt would otherwise take the truncated file for the whole one.
                output.close();
                static_cast<void>(QDir(directory).removeRecursively());
                return false;
            }
        }
        sources.append(QJsonObject{
            {QStringLiteral("uri"), QUrl::fromLocalFile(path).toString()},
            {QStringLiteral("file"), mDocument.GetFiles().contains(file.key()) == true ? file.key() : QString()},
            {QStringLiteral("sha256"),
             QString::fromLatin1(QCryptographicHash::hash(file.value(), QCryptographicHash::Sha256).toHex())},
        });
    }
    QJsonArray arguments{QStringLiteral("lsp"), QStringLiteral("--root"), directory.absolutePath()};
    for (const QString& argument : context.Arguments)
    {
        arguments.append(argument);
    }
    mResult = QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("language"), QStringLiteral("lusl")},
        {QStringLiteral("contexts"), context.Contexts},
        {QStringLiteral("context"), context.Selected},
        {QStringLiteral("uri"), QUrl::fromLocalFile(directory.filePath(mFile)).toString()},
        {QStringLiteral("server"), QStringLiteral("luslc")},
        {QStringLiteral("server_arguments"), arguments},
        {QStringLiteral("navigation_sources"), sources},
    };
    return true;
}

bool RenderGraphShaderAssistance::makeInProcessContext(const QString& identity,
                                                       RenderGraphLuslContext& outContext,
                                                       QString& outError) const
{
    QMap<QString, QByteArray> files;
    for (const QString& file : mDocument.GetFiles())
    {
        files.insert(file, mDocument.GetDraft(file));
    }
    return MakeRenderGraphLuslContext(files, mManifest, mFile, identity, outContext, outError);
}

void RenderGraphShaderAssistance::refreshInProcess()
{
    if (canAssist() == false || mIsInProcess == false)
    {
        return;
    }
    const QByteArray source = mDocument.GetDraft(mFile);
    const bool isSourceEdit = source != mContextSource;
    mContextSource = source;
    RenderGraphLuslContext context;
    QString error;
    const bool isDescribed = makeInProcessContext(mSelectedContext, context, error);
    const bool isCurrent = isDescribed == true && GetGeneratedHeaders(context) == mGeneratedHeaders &&
                           context.Arguments == mContextArguments;
    // Half-typed source, such as an unfinished Resources parameter, keeps the context that still describes the rest.
    if (isCurrent == true || (isDescribed == false && isSourceEdit == true))
    {
        return;
    }
    mShouldStartAnalysis = true;
    mAssistance.ClearContext();
    prepare();
}

void RenderGraphShaderAssistance::prepareInProcess()
{
    mResult = {};
    mGeneratedHeaders.clear();
    mContextArguments.clear();
    mContextRevision = mDocument.GetRevision();
    mContextSource = mDocument.GetDraft(mFile);
    mHasInProcessRequest = true;
    RenderGraphLuslContext context;
    QString error;
    bool isPrepared = makeInProcessContext(mSelectedContext, context, error);
    if (context.Contexts.isEmpty() == false && mPreferredContext.isEmpty() == false)
    {
        const QString preferred = findPreferredContext(QJsonObject{{QStringLiteral("contexts"), context.Contexts}});
        mPreferredContext.clear();
        if (preferred.isEmpty() == false && preferred != context.Selected)
        {
            isPrepared = makeInProcessContext(preferred, context, error);
        }
    }
    if (isPrepared == true && (mTemporary.isValid() == false || stageInProcess(context) == false))
    {
        isPrepared = false;
        error = QStringLiteral("Cannot stage the shader context. Free temporary storage, then Retry assistance.");
    }
    if (isPrepared == false)
    {
        // Results of the last context may no longer hold; the syntax colors stay.
        mShouldStartAnalysis = false;
        mAssistance.ClearContext();
        if (context.Contexts.isEmpty() == false)
        {
            // Another program may still be described; let the author choose it.
            setContexts(QJsonObject{
                {QStringLiteral("contexts"), context.Contexts},
                {QStringLiteral("context"), context.Selected},
            });
        }
        setStatus(error);
        return;
    }
    mGeneratedHeaders = GetGeneratedHeaders(context);
    mContextArguments = context.Arguments;
    setStatus({});
    setContexts(mResult);
    publish();
    mShouldStartAnalysis = false;
}

void RenderGraphShaderAssistance::prepare()
{
    mDependencyDelay.stop();
    if (canAssist() == false)
    {
        mAssistance.Cancel();
        return;
    }
    if (mIsInProcess == true)
    {
        prepareInProcess();
        return;
    }
#if !defined(Q_OS_WASM)
    if (mJob.IsActive() == true)
    {
        // Only one captured-package generation runs at once. A later intent is
        // rechecked against the current package after this child exits.
        mHasPending = true;
        return;
    }
    mHasPending = false;
    mResult = {};
    if (mTemporary.isValid() == false)
    {
        mShouldStartAnalysis = false;
        mAssistance.Cancel();
        setStatus(QStringLiteral("Cannot capture the shader draft. Check temporary storage and retry."));
        return;
    }
    RenderGraphJobRequest request;
    QString error;
    if (makeDraftRequest(QStringLiteral("shader-context"),
                         QStringLiteral("input"),
                         CONTEXT_ROOT,
                         ++mNextRequest,
                         request,
                         error) == false)
    {
        mShouldStartAnalysis = false;
        mAssistance.Cancel();
        setStatus(error);
        return;
    }
    setStatus(QStringLiteral("Preparing shader context from this draft…"));
    if (mJob.Start(mTooling, request) == false)
    {
        mShouldStartAnalysis = false;
        mAssistance.Cancel();
        setStatus(QStringLiteral("Cannot run shader context tooling. Repair project setup and retry."));
        return;
    }
    mDeadline.start();
#endif
}

#if !defined(Q_OS_WASM)
// The action, input directory prefix and output directory are distinct named parts of one request.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool RenderGraphShaderAssistance::makeDraftRequest(const QString& action,
                                                   const QString& inputPrefix,
                                                   const QString& output,
                                                   uint64 requestId,
                                                   RenderGraphJobRequest& outRequest,
                                                   QString& outError) const
{
    RenderGraphJobRequest request;
    request.Request = requestId;
    request.Revision = mDocument.GetRevision();
    request.Action = action;
    request.InputIdentity = getIdentity();
    request.ProjectEpoch = mEpoch;
    // Capture owned bytes only. The background compiler-context owner validates,
    // writes and removes its private staging files; typing performs no file writes.
    QJsonObject files;
    isize estimatedBytes =
        QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("files"), QJsonObject{}}})
            .toJson(QJsonDocument::Compact)
            .size();
    bool isFirst = true;
    for (const QString& file : mDocument.GetFiles())
    {
        const QByteArray encoded = mDocument.GetDraft(file).toBase64();
        estimatedBytes += QJsonDocument(QJsonArray{file}).toJson(QJsonDocument::Compact).size() -
                          JSON_CONTAINER_EDGE_BYTES + JSON_SEPARATOR_BYTES + encoded.size() + JSON_STRING_EDGE_BYTES +
                          (isFirst == true ? 0 : JSON_SEPARATOR_BYTES);
        if (estimatedBytes > MAX_DRAFT_INPUT_BYTES)
        {
            outError = QStringLiteral("The captured shader package exceeds assistance's input limit. Reduce its "
                                      "size or path lengths and retry.");
            return false;
        }
        isFirst = false;
        files.insert(file, QString::fromLatin1(encoded));
    }
    request.StandardInput = QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("files"), files}})
                                .toJson(QJsonDocument::Compact);
    if (request.StandardInput.size() > MAX_DRAFT_INPUT_BYTES)
    {
        outError =
            QStringLiteral("The captured shader package exceeds assistance's input limit. Reduce its size and retry.");
        return false;
    }
    const QString input = mTemporary.filePath(QStringLiteral("%1-%2").arg(inputPrefix).arg(request.Request));
    request.Arguments = {QDir(input).filePath(mManifest),
                         mTemporary.filePath(output),
                         QStringLiteral("--root"),
                         input,
                         QStringLiteral("--draft-stdin"),
                         QStringLiteral("--source"),
                         mFile};
    if (mSelectedContext.isEmpty() == false)
    {
        request.Arguments += {QStringLiteral("--context"), mSelectedContext};
    }
    if (mSettings.ShouldOverrideTools == true)
    {
        request.Arguments += {QStringLiteral("--helper"),
                              mSettings.Tools.Helper,
                              QStringLiteral("--compiler"),
                              mSettings.Tools.Compiler};
    }
    else
    {
        request.Arguments +=
            {QStringLiteral("--project"), mProject, QStringLiteral("--tooling-root"), mTooling.ToolingRoot};
    }
    outRequest = Move(request);
    return true;
}
#endif

void RenderGraphShaderAssistance::cancelTarget()
{
    ++mNextTargetRequest;
    mIsTargetRunning = false;
    mHasTargetPending = false;
    mTargetDeadline.stop();
    mTargetJob.Cancel();
}

void RenderGraphShaderAssistance::RequestTargetCode(const QString& target)
{
    mRequestedTarget = target;
#if defined(Q_OS_WASM)
    mTargetMessage = QStringLiteral("Target code is available in the native editor.");
    Q_EMIT TargetCodeChanged();
#else
    cancelTarget();
    if (IsRenderGraphShaderSource(mFile) == false)
    {
        mTargetMessage = mFile.isEmpty() == true
                             ? QStringLiteral("Open a shader source to see its target code.")
                             : QStringLiteral("Target code is available for Slang and LUSL shader sources.");
        Q_EMIT TargetCodeChanged();
        return;
    }
    if (mTemporary.isValid() == false)
    {
        mTargetMessage = QStringLiteral("Cannot capture the shader draft. Check temporary storage and Refresh.");
        Q_EMIT TargetCodeChanged();
        return;
    }
    RenderGraphJobRequest request;
    QString error;
    if (makeDraftRequest(QStringLiteral("shader-target"),
                         QStringLiteral("target-input"),
                         QStringLiteral("target"),
                         mNextTargetRequest,
                         request,
                         error) == false)
    {
        mTargetMessage = Move(error);
        Q_EMIT TargetCodeChanged();
        return;
    }
    request.Arguments += {QStringLiteral("--target"), mRequestedTarget};
    if (mSettings.ShouldOverrideTools == true)
    {
        // The manual settings override Slang and the helper, but only the project selects DXC.
        if (target == QStringLiteral("dxil"))
        {
            request.Arguments +=
                {QStringLiteral("--project"), mProject, QStringLiteral("--tooling-root"), mTooling.ToolingRoot};
        }
        if ((target == QStringLiteral("spirv") || target == QStringLiteral("glsl")) &&
            mSettings.Tools.Validator.isEmpty() == false)
        {
            request.Arguments += {QStringLiteral("--validator"), mSettings.Tools.Validator};
        }
        if (target == QStringLiteral("glsl") && mSettings.Tools.SpirvCross.isEmpty() == false)
        {
            request.Arguments += {QStringLiteral("--spirv-cross"), mSettings.Tools.SpirvCross};
        }
    }
    mTargetMessage.clear();
    if (mTargetJob.IsActive() == true)
    {
        // The cancelled compile is still exiting; acceptTarget starts this request after it.
        mHasTargetPending = true;
        Q_EMIT TargetCodeChanged();
        return;
    }
    if (mTargetJob.Start(mTooling, request) == false)
    {
        mTargetMessage = QStringLiteral("Cannot run shader target tooling. Repair project setup and Refresh.");
        Q_EMIT TargetCodeChanged();
        return;
    }
    mIsTargetRunning = true;
    mTargetDeadline.start();
    Q_EMIT TargetCodeChanged();
#endif
}

void RenderGraphShaderAssistance::acceptTarget(const RenderGraphJobResult& result)
{
    if (mHasTargetPending == true)
    {
        // The compile that just exited was cancelled for this newer request; capture the
        // drafts again now, as they may have changed while it exited.
        RequestTargetCode(mRequestedTarget);
        return;
    }
    if (result.IsCancelled == true || result.Request.Request != mNextTargetRequest ||
        result.Request.ProjectEpoch != mEpoch)
    {
        return;
    }
    mTargetDeadline.stop();
    mIsTargetRunning = false;
    if (result.IsSuccessful == false)
    {
        mTargetMessage =
            result.Message + QStringLiteral(" Repair the shader or tool selection, then Refresh the target code.");
        Q_EMIT TargetCodeChanged();
        return;
    }
    RenderGraphTargetCode code;
    QString error;
    if (ParseRenderGraphTargetCode(result.Payload, code, error) == false)
    {
        mTargetMessage = error + QStringLiteral(" Refresh the target code; report the tooling if it repeats.");
        Q_EMIT TargetCodeChanged();
        return;
    }
    code.Source = mFile;
    code.Revision = result.Request.Revision;
    mTargetCode = Move(code);
    mTargetMessage.clear();
    if (mFile.endsWith(QStringLiteral(".luslh")) == true && IsTargetCodeCurrent() == true)
    {
        setContexts(result.Payload);
    }
    Q_EMIT TargetCodeChanged();
}

QString RenderGraphShaderAssistance::GetDraftText(const QString& file) const
{
    return QString::fromUtf8(mDocument.GetDraft(file));
}

bool RenderGraphShaderAssistance::IsTargetCodePending() const noexcept
{
    return mIsTargetRunning == true || mHasTargetPending == true;
}

bool RenderGraphShaderAssistance::IsTargetCodeCurrent() const
{
    return mTargetCode.Text.isEmpty() == false && mTargetCode.Source == mFile &&
           mTargetCode.Revision == mDocument.GetRevision() && mTargetCode.Target == mRequestedTarget &&
           (mSelectedContext.isEmpty() == true || mTargetCode.Context == mSelectedContext);
}

QString RenderGraphShaderAssistance::GetTargetCodeMessage() const
{
    if (mTargetMessage.isEmpty() == false || IsTargetCodePending() == true || mTargetCode.Text.isEmpty() == true)
    {
        return mTargetMessage;
    }
    if (IsTargetCodeCurrent() == false && mTargetCode.Revision != mDocument.GetRevision())
    {
        return QStringLiteral("This target code was compiled from draft r%1 and the draft is now r%2; line mapping "
                              "is off until you Refresh.")
            .arg(mTargetCode.Revision)
            .arg(mDocument.GetRevision());
    }
    if (IsTargetCodeCurrent() == false)
    {
        return QStringLiteral("The shader context or target changed since this target code was compiled; "
                              "line mapping is off until you Refresh.");
    }
    return {};
}

void RenderGraphShaderAssistance::accept(const RenderGraphJobResult& result)
{
    mDeadline.stop();
    if (mHasPending == true)
    {
        mHasPending = false;
        prepare();
        return;
    }
    if (result.IsCancelled == true || result.Request.Request != mNextRequest || result.Request.ProjectEpoch != mEpoch)
    {
        return;
    }
    if (result.Request.Revision != mDocument.GetRevision() || result.Request.InputIdentity != getIdentity())
    {
        if (mShouldStartAnalysis == true)
        {
            mDependencyDelay.start();
            return;
        }
        setStatus(
            QStringLiteral("Shader inputs changed. Request completion or Retry assistance to refresh Shader API."));
        return;
    }
    if (result.IsSuccessful == false)
    {
        mShouldStartAnalysis = false;
        mAssistance.Cancel();
        setStatus(result.Message +
                  QStringLiteral(" Repair the graph/shader inputs or tool selection, then Retry assistance."));
        return;
    }
    const QString preferred = findPreferredContext(result.Payload);
    mPreferredContext.clear();
    if (preferred.isEmpty() == false && preferred != result.Payload.value(QStringLiteral("context")).toString())
    {
        // The stage the user navigated to compiles in another listed context: list them, then
        // prepare that one instead of publishing assistance for the default.
        setContexts(result.Payload);
        SelectContext(preferred);
        return;
    }
    mResult = result.Payload;
    mResourceApiRevision = result.Request.Revision;
    setContexts(mResult);
    Q_EMIT ResourceApiChanged();
    publish();
    mShouldStartAnalysis = false;
}

void RenderGraphShaderAssistance::PreferContext(const QString& identity)
{
    mPreferredContext = mFile.isEmpty() == true ? QString() : identity;
    if (mPreferredContext.isEmpty() == true || mContexts->count() == 0)
    {
        return;
    }
    QJsonArray contexts;
    for (int32 index = 0; index < mContexts->count(); ++index)
    {
        QJsonArray programs;
        for (const QString& program : mContexts->itemData(index, PROGRAMS_ROLE).toStringList())
        {
            programs.append(program);
        }
        contexts.append(QJsonObject{
            {QStringLiteral("id"), mContexts->itemData(index).toString()},
            {QStringLiteral("programs"), programs},
        });
    }
    const QString preferred = findPreferredContext(QJsonObject{{QStringLiteral("contexts"), contexts}});
    mPreferredContext.clear();
    if (preferred.isEmpty() == false && preferred != mSelectedContext)
    {
        SelectContext(preferred);
    }
}

QString RenderGraphShaderAssistance::findPreferredContext(const QJsonObject& payload) const
{
    if (mPreferredContext.isEmpty() == true)
    {
        return {};
    }
    const QJsonArray contexts = payload.value(QStringLiteral("contexts")).toArray();
    for (const QJsonValueConstRef value : contexts)
    {
        const QString identity = value.toObject().value(QStringLiteral("id")).toString();
        if (identity == mPreferredContext)
        {
            return identity;
        }
    }
    for (const QJsonValueConstRef value : contexts)
    {
        const QJsonObject context = value.toObject();
        for (const QJsonValueConstRef program : context.value(QStringLiteral("programs")).toArray())
        {
            if (program.toString() == mPreferredContext)
            {
                return context.value(QStringLiteral("id")).toString();
            }
        }
    }
    return {};
}

void RenderGraphShaderAssistance::setContexts(const QJsonObject& payload)
{
    mSelectedContext = payload.value(QStringLiteral("context")).toString();
    const QSignalBlocker blocker(mContexts);
    mContexts->clear();
    for (const QJsonValueConstRef value : payload.value(QStringLiteral("contexts")).toArray())
    {
        const QJsonObject context = value.toObject();
        const QString identity = context.value(QStringLiteral("id")).toString();
        QStringList programs;
        for (const QJsonValueConstRef program : context.value(QStringLiteral("programs")).toArray())
        {
            programs.append(program.toString());
        }
        const QString authored = programs.join(QStringLiteral(", "));
        const QString stage = context.value(QStringLiteral("stage")).toString();
        const QString label = (authored.isEmpty() == true ? QString() : authored + QStringLiteral(" · ")) + identity +
                              QStringLiteral(" · ") + stage;
        mContexts->addItem(label, identity);
        mContexts->setItemData(mContexts->count() - 1,
                               QStringLiteral("Manifest: %1\nAuthored program IDs: %2\nLinked compiler unit: %3")
                                   .arg(mManifest, authored, identity),
                               Qt::ToolTipRole);
        // The status bar's shorter label: the authored programs (or the unit) and the stage.
        mContexts->setItemData(mContexts->count() - 1,
                               (authored.isEmpty() == true ? identity : authored) + QStringLiteral(" · ") + stage,
                               SHORT_LABEL_ROLE);
        mContexts->setItemData(mContexts->count() - 1, programs, PROGRAMS_ROLE);
        if (identity == mSelectedContext)
        {
            mContexts->setCurrentIndex(mContexts->count() - 1);
        }
    }
    // The field shortens a long name, so its tooltip holds the whole of it.
    mContexts->setToolTip(QStringLiteral("%1%2Linked compiler context in %3. IDs belong to this package-wide "
                                         "manifest; graph node IDs do not scope them. Select and copy the full "
                                         "context ID.")
                              .arg(mContexts->currentText(),
                                   mContexts->currentText().isEmpty() == true ? QString() : QStringLiteral("\n\n"),
                                   mManifest));
    publishContexts();
}

void RenderGraphShaderAssistance::publish()
{
    const QUrl uri(mResult.value(QStringLiteral("uri")).toString());
    const QString path = QFileInfo(uri.toLocalFile()).canonicalFilePath();
    const QString temporary = QFileInfo(mTemporary.path()).canonicalFilePath() + QLatin1Char('/');
    const QString server = mResult.value(QStringLiteral("server")).toString();
    // LUSL sources are served by `luslc lsp` from the project SDK, Slang sources by slangd.
    const bool isLusl = mResult.value(QStringLiteral("language")).toString() == QStringLiteral("lusl");
    if (mResult.value(QStringLiteral("version")).toInt() != 1 || uri.isLocalFile() == false ||
        path.startsWith(temporary) == false)
    {
        mAssistance.Cancel();
        setStatus(isLusl == true
                      ? QStringLiteral("LUSL assistance needs a readable generated context. Repair project tools, then "
                                       "retry.")
                      : QStringLiteral("Shader assistance needs a readable generated context and executable slangd "
                                       "beside the selected slangc. Repair project tools or the compiler override, "
                                       "then retry."));
        return;
    }
    if (mIsInProcess == false && QFileInfo(server).isExecutable() == false)
    {
        mAssistance.Cancel();
        setStatus(isLusl == true
                      ? QStringLiteral("Missing executable luslc in the project SDK's bin directory. Repair project "
                                       "tools or set LUDUS_LUSLC, then Retry assistance.")
                      : QStringLiteral("Missing executable slangd beside the selected slangc. Repair project shader "
                                       "tools or the compiler override, then Retry assistance."));
        return;
    }
    QStringList serverArguments;
    for (const QJsonValueConstRef argument : mResult.value(QStringLiteral("server_arguments")).toArray())
    {
        serverArguments.append(argument.toString());
    }
    QString prefix = mResult.value(QStringLiteral("prefix")).toString();
    QString suffix = mResult.value(QStringLiteral("suffix")).toString();
    prefix.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    prefix.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    suffix.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    suffix.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    QMap<QString, CodeNavigationSource> navigationSources;
    QMap<QString, QByteArray> capturedDependencies;
    QString alternateUri;
    qsizetype totalBytes = 0;
    for (const QJsonValueConstRef value : mResult.value(QStringLiteral("navigation_sources")).toArray())
    {
        const QJsonObject entry = value.toObject();
        const QUrl sourceUri(entry.value(QStringLiteral("uri")).toString());
        const QFileInfo information(sourceUri.toLocalFile());
        const QString capturedPath = information.canonicalFilePath();
        if (sourceUri.isLocalFile() == false || information.isSymLink() == true ||
            capturedPath.startsWith(temporary) == false || information.size() > RenderGraphDocument::MAX_FILE_BYTES)
        {
            continue;
        }
        QFile input(capturedPath);
        if (input.open(QIODevice::ReadOnly) == false)
        {
            continue;
        }
        const QByteArray bytes = input.read(RenderGraphDocument::MAX_FILE_BYTES + 1);
        totalBytes += bytes.size();
        if (input.error() != QFileDevice::NoError || bytes.size() > RenderGraphDocument::MAX_FILE_BYTES ||
            totalBytes > RenderGraphDocument::MAX_TOTAL_BYTES)
        {
            break;
        }
        if (QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() !=
            entry.value(QStringLiteral("sha256")).toString().toLatin1())
        {
            continue;
        }
        const QString authored = entry.value(QStringLiteral("file")).toString();
        const bool isAuthored =
            mDocument.GetFiles().contains(authored) == true && mDocument.GetDraft(authored) == bytes;
        QString text;
        if (DecodeCodeText(bytes, text) == false)
        {
            continue;
        }
        navigationSources.insert(sourceUri.toString(), {isAuthored == true ? authored : QString{}, text});
        // Include inputs supplied by the compiler, such as linked Slang stages.
        if (isAuthored == true && authored != mFile)
        {
            capturedDependencies.insert(authored, mDocument.GetDraft(authored));
        }
        if (isLusl == false && isAuthored == true && authored == mFile)
        {
            // The captured authored file is beside the generated unit. Its
            // language-server overlay uses the same generated surroundings.
            alternateUri = QUrl::fromLocalFile(capturedPath).toString();
        }
    }
    // A different selected program can drop inputs from the previous snapshot.
    if (navigationSources.isEmpty() == false)
    {
        mDependencies = Move(capturedDependencies);
    }
    // The operands each context's generated surroundings declare, for ranking call arguments
    // and marking names some contexts lack (code editor M7, #3039). A context the export
    // leaves out declares unknown names and marks nothing.
    CodeCompletionContexts completionContexts
    {
        .Selected = mResult.value(QStringLiteral("context")).toString(),
        .Contexts = {},
    };
    const QJsonObject operands = mResult.value(QStringLiteral("operands")).toObject();
    for (const QJsonValueConstRef value : mResult.value(QStringLiteral("contexts")).toArray())
    {
        const QString identity = value.toObject().value(QStringLiteral("id")).toString();
        if (operands.contains(identity) == false)
        {
            continue;
        }
        CodeCompletionContext context{ .Identity = identity, .Operands = {} };
        for (const QJsonValueConstRef operand : operands.value(identity).toArray())
        {
            const QJsonObject entry = operand.toObject();
            context.Operands.append(
            {
                .Name = entry.value(QStringLiteral("name")).toString(),
                .Type = entry.value(QStringLiteral("type")).toString(),
                .ValueType = entry.value(QStringLiteral("value_type")).toString(),
                .IsWritable = entry.value(QStringLiteral("writable")).toBool(),
            });
        }
        completionContexts.Contexts.append(context);
    }
    mAssistance.SetContext(server,
                           mTemporary.filePath(CONTEXT_ROOT),
                           uri.toString(),
                           prefix,
                           suffix,
                           serverArguments,
                           navigationSources,
                           mIsInProcess == true ? GetInProcessLuslServerProfile()
                           : isLusl == true     ? GetLuslServerProfile()
                                                : GetSlangServerProfile(),
                           alternateUri,
                           mShouldStartAnalysis,
                           completionContexts);
}
} // namespace ludus::editor
