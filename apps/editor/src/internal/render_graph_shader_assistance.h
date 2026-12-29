#pragma once

#include <ludus/foundation/base/compiler.h>

#include "internal/code_assistance.h"
#include "internal/code_workspace_edit.h"
#include "internal/render_graph_build_settings.h"
#include "internal/render_graph_job.h"
#include "internal/render_graph_target_code.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
class RenderGraphDocument;
struct RenderGraphLuslContext;
/// Renderer-specific context provider. Captures draft packages, asks the shared
/// compiler owner to prepare sources, and supplies the reusable editing controller.
/// Temporary/generated files never enter the project package or its history.
class RenderGraphShaderAssistance final : public QWidget, public CodeWorkspaceEditHost
{
    Q_OBJECT
public:
    RenderGraphShaderAssistance(RenderGraphDocument& inoutDocument,
                                CodeEditor& inoutEditor,
                                CodeDocumentController& inoutController,
                                const ToolingPaths& tooling,
                                QWidget* parentOrNull = nullptr);
    /// Choose how LUSL contexts are prepared and served. In process, the Editor builds them from the draft
    /// (MakeRenderGraphLuslContext) and runs the language service itself, starting no program; Slang sources and
    /// target code then have no assistance. This is the browser Editor's only mode and its default; elsewhere the
    /// default runs the project tooling and `luslc lsp`. Call before the first Update.
    void SetInProcess(bool isInProcess) noexcept
    {
        mIsInProcess = isInProcess;
    }
    void Update(const QString& project,
                foundation::uint64 epoch,
                const QString& manifest,
                const QString& file,
                const RenderGraphBuildSettings& settings);

    /// Width needed to show the context label and a readable context selector.
    [[nodiscard]] foundation::int32 GetContextControlsWidth() const;

    /// The one-line status of shader assistance. It is not part of this widget's own layout: the host places it
    /// (under the editor) so the controls above the code stay on one row.
    [[nodiscard]] QLabel* GetStatusLabel() noexcept
    {
        return mStatus;
    }

    /// Apply a rename or other workspace edit to the package drafts as one undo
    /// step (code editor M4, CE11), then emit WorkspaceEditApplied. A change for
    /// the edited source names an empty file; every change's text must still be
    /// its file's draft.
    [[nodiscard]] CodeEditStatus ApplyWorkspaceEdit(const CodeDocumentIdentity& expected,
                                                    const QList<CodeWorkspaceFileChange>& changes,
                                                    foundation::int32 caret,
                                                    const char* name) override;

    /// Whether the context picker currently permits a visit to this program's pass bindings.
    [[nodiscard]] bool MatchesProgram(const QString& program) const;
    /// True only after preparing the selected context against this revision.
    [[nodiscard]] bool HasCurrentResourceApi() const;

    /// Prepare the connected Buffer interface while Shader API is open.
    void RequestResourceApi();
    [[nodiscard]] QJsonArray GetResourceApi() const;

    /// Select the source's program context for shader assistance and Target Code.
    /// For a LUSL header, choose among the programs that include it.
    /// Analyze the source in context `identity` (one of the last accepted preparation's
    /// context IDs), as the Shader context row and the status bar's picker do, then prepare it at once. Cancels any
    /// preparation still running for the previous context, so its late result is never published for the new one. An
    /// empty identity keeps the selection and prepares the list. No document or file changes; GUI thread only.
    void SelectContext(const QString& identity);

    /// Prefer the context of authored program or linked context `identity` (RW2 stage navigation):
    /// select it now when the accepted list holds it, otherwise when the next preparation lists it.
    /// A context ID matches exactly before an authored program ID listed by a context. The
    /// preference is used once and is dropped by a file/project change or when no listed context
    /// matches; an explicit SelectContext choice wins. No document or file changes; GUI thread only.
    void PreferContext(const QString& identity);
    /// The selected context ID, or empty before the first accepted preparation.
    [[nodiscard]] LUDUS_INLINE const QString& GetSelectedContext() const noexcept
    {
        return mSelectedContext;
    }
    /// The context PreferContext is still waiting for, or empty.
    [[nodiscard]] LUDUS_INLINE const QString& GetPreferredContext() const noexcept
    {
        return mPreferredContext;
    }

    /// Compile the edited source's selected context from the current drafts to `target` (a
    /// name from GetRenderGraphTargetName) with its line map
    /// (code editor M7, CE14), through the real build stage compiler. Cancels a target compile
    /// still running, so a late result for an older draft, context or target is never shown.
    /// TargetCodeChanged reports the outcome; a failure keeps the last code and sets the
    /// message. Available for Slang and LUSL package sources in the native editor.
    void RequestTargetCode(const QString& target);
    /// The last accepted target code; check IsTargetCodeCurrent before mapping lines with it.
    [[nodiscard]] LUDUS_INLINE const RenderGraphTargetCode& GetTargetCode() const noexcept
    {
        return mTargetCode;
    }
    /// Why the target code view has no current code (a compile failure, a stale draft or an
    /// unsupported source), or empty.
    [[nodiscard]] QString GetTargetCodeMessage() const;
    /// True while a target compile runs or waits for a cancelled one to exit.
    [[nodiscard]] bool IsTargetCodePending() const noexcept;
    /// True when the last accepted target code was compiled from the current draft revision of
    /// the edited source in the selected context for the last requested target, so its line map
    /// is valid both ways.
    [[nodiscard]] bool IsTargetCodeCurrent() const;
    /// The current draft text of package source `file`, or empty when the package has none.
    [[nodiscard]] QString GetDraftText(const QString& file) const;
    /// The package-relative source this assistance edits, or empty.
    [[nodiscard]] LUDUS_INLINE const QString& GetFile() const noexcept
    {
        return mFile;
    }

Q_SIGNALS:
    void ResourceApiChanged();
    /// The status line's text changed; the host shows the line only while it says something.
    void StatusTextChanged();
    /// A workspace edit changed package drafts; views refresh as after Undo.
    void WorkspaceEditApplied();
    /// A target compile started, finished, failed or was invalidated by a source, context or
    /// project change.
    void TargetCodeChanged();

private:
    void setStatus(const QString& message);
    void setContexts(const QJsonObject& payload);
    /// The context of `payload` that mPreferredContext names, or empty.
    [[nodiscard]] QString findPreferredContext(const QJsonObject& payload) const;
    void publishContexts();
    void prepare();
    /// Whether this host can assist the edited source's language.
    [[nodiscard]] bool canAssist() const;
    /// Build, stage and publish the edited LUSL source's context without starting a program.
    void prepareInProcess();
    /// Write `context` below mTemporary and describe it in mResult as the project tooling's payload does. False when
    /// a file cannot be written.
    [[nodiscard]] bool stageInProcess(const RenderGraphLuslContext& context);
    /// Prepare again when an edit elsewhere in the draft, such as a graph port or a manifest setting, changed what the
    /// in-process context generates, or to say why the draft no longer supplies it. A source edit that cannot be
    /// described for now keeps the last context.
    void refreshInProcess();
    /// Build the in-process context of program `identity`, or of the first program that fits when it is empty.
    [[nodiscard]] bool
    makeInProcessContext(const QString& identity, RenderGraphLuslContext& outContext, QString& outError) const;
    void cancelPreparation();
    void updateDependencies();
    void accept(const RenderGraphJobResult& result);
    void acceptTarget(const RenderGraphJobResult& result);
    void cancelTarget();
    [[nodiscard]] bool makeDraftRequest(const QString& action,
                                        const QString& inputPrefix,
                                        const QString& output,
                                        foundation::uint64 requestId,
                                        RenderGraphJobRequest& outRequest,
                                        QString& outError) const;
    void publish();
    [[nodiscard]] QByteArray getIdentity() const;
    RenderGraphDocument& mDocument;
    CodeEditor& mEditor;
    CodeDocumentController& mController;
    QTemporaryDir mTemporary;
    CodeAssistance mAssistance;
    ToolingPaths mTooling;
    RenderGraphJob mJob;
    QTimer mDeadline;
    QTimer mDependencyDelay;
    /// Runs refreshInProcess once edits pause.
    QTimer mContextCheckDelay;
    /// Authored inputs of this tab's compiler snapshot, shared with the draft until edited.
    QMap<QString, QByteArray> mDependencies;
    // Graph links, variants and registrations also determine the generated language-server overlay.
    QMap<QString, QByteArray> mInterfaces;
    QByteArray mSourceDraft;
    QStringList mDirectIncludes;
    /// Generated headers and service arguments of the staged in-process context; empty without one.
    QMap<QString, QByteArray> mGeneratedHeaders;
    QStringList mContextArguments;
    /// The edited source's text when the in-process context was last built or checked.
    QByteArray mContextSource;
    /// Draft revision the in-process context was last built or checked for.
    foundation::uint64 mContextRevision = 0;
    /// An in-process context was requested for this source, whether or not it could be built.
    bool mHasInProcessRequest = false;
    /// This preparation must publish even without a live completion or navigation request.
    bool mShouldStartAnalysis = false;
    RenderGraphJob mTargetJob;
    QTimer mTargetDeadline;
    RenderGraphTargetCode mTargetCode;
    QString mTargetMessage;
    /// The target the last RequestTargetCode named.
    QString mRequestedTarget;
    QComboBox* mContexts;
    QLabel* mContextLabelOrNull = nullptr;
    QPushButton* mRetry;
    QLabel* mStatus;
    QString mProject;
    QString mManifest;
    QString mFile;
    QString mSelectedContext;
    QString mPreferredContext;
    RenderGraphBuildSettings mSettings;
    QJsonObject mResult;
    foundation::uint64 mEpoch = 0;
    foundation::uint64 mNextRequest = 0;
    foundation::uint64 mNextTargetRequest = 0;
#if defined(Q_OS_WASM)
    bool mIsInProcess = true;
#else
    bool mIsInProcess = false;
#endif
    bool mIsTargetRunning = false;
    /// A target request waits for a cancelled compile to exit (cancellation is asynchronous).
    bool mHasTargetPending = false;
    foundation::uint64 mResourceApiRevision = 0;
    foundation::uint64 mRequestedResourceRevision = 0;
    bool mHasPending = false;
};
} // namespace ludus::editor
