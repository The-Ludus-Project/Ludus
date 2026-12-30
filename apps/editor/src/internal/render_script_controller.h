#pragma once

// Runs the render scripts of the graph that the live preview draws (RS5). It joins the graph draft, the project tools'
// describe-scripts, the provider process and the preview. The attachments themselves are edited through
// RenderGraphDocument (render_graph_scripts.h). See docs/architecture/render-graph-authoring.md.

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/result_readback.hpp>

#include "internal/graph_bindings.h"
#include "internal/render_graph_job.h"
#include "internal/render_graph_result_reader.h"
#include "internal/render_graph_scripts.h"
#include "internal/render_logic_session.h"
#include "internal/render_logic_sources.h"
#include "internal/render_result_capture.h"
#include "internal/render_script_session.h"
#include "internal/render_script_sources.h"
#include "internal/render_script_worker.h"

#include <QJsonArray>
#include <QMap>
#include <QObject>
#include <QScopedPointer>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QVector>
#if !defined(Q_OS_WASM)
#    include <QFileSystemWatcher>
#endif

namespace ludus::editor
{
class RenderGraphDocument;

/// What the live preview offers to scripts. The workspace implements it over RenderGraphPreview.
class RenderScriptPreview
{
public:
    RenderScriptPreview() = default;
    virtual ~RenderScriptPreview() = default;
    RenderScriptPreview(const RenderScriptPreview&) = delete;
    RenderScriptPreview& operator=(const RenderScriptPreview&) = delete;

    /// Use these pass values and render once more with the retained scene and camera.
    /// @return World revision of that render, or zero when nothing is drawn yet.
    [[nodiscard]] virtual foundation::uint64 RenderPassValues(const QVector<RenderScriptValue>& values) = 0;
    /// Order a copy of the completed render's results. Called only from OfferResults.
    [[nodiscard]] virtual bool
    RequestResults(foundation::uint64 request, const QJsonArray& ports, QString& outProblem) = 0;
    virtual void CancelResults(foundation::uint64 request) = 0;
    /// Service the preview soon, so an idle viewport offers its last completed render.
    virtual void Wake() = 0;
    /// Describe what the preview draws now, for a frozen result.
    [[nodiscard]] virtual RenderResultSource DescribeResult() const = 0;
};

/// The graph and target the scripts belong to.
struct RenderScriptContext final
{
    QString ProjectRoot;
    /// Declared binding key of the graph, or its root path in a project without bindings; empty when undeclared.
    QString Graph;
    /// Project-relative path of the root graph; empty for a graph outside a project.
    QString Root;
    QString Configuration;
    /// Outer World or scene of the viewport; an empty path when none is open.
    GraphBindingScope Target;
    /// True while the viewport draws this graph and configuration.
    bool IsDrawing = false;

    [[nodiscard]] bool operator==(const RenderScriptContext& other) const = default;
};

/// One source location of a compile problem.
struct RenderScriptSite final
{
    foundation::int32 Line = 0;
    foundation::int32 Column = 0;
    QString Message;
};

/// One attachment as the canvas, Scripts and Details show it.
struct RenderScriptRow final
{
    RenderScriptAttachment Attachment;
    RenderScriptReport Report;
    /// Repair the problem offers: Rebind, ChooseSource, GoToCode or empty.
    QString Action;
    /// Port a Rebind problem names; empty for the whole attachment.
    QString Port;
    QVector<RenderScriptSite> Sites;
    /// Attached to the shown graph and configuration.
    bool IsInConfiguration = false;
    /// Also runs for the viewport's World or scene.
    bool IsEligible = false;
};

/// GUI thread only.
class RenderScriptController final : public QObject
{
    Q_OBJECT
public:
    /// document and preview must outlive this controller.
    RenderScriptController(const ToolingPaths& tooling,
                           const RenderGraphDocument& document,
                           RenderScriptPreview& inoutPreview,
                           QObject* parentOrNull = nullptr);
    ~RenderScriptController() override;

    /// Follow the shown graph, configuration and viewport target. Another target or graph starts a new activation.
    void SetContext(const RenderScriptContext& context);
    [[nodiscard]] const RenderScriptContext& GetContext() const noexcept
    {
        return mContext;
    }
    /// The viewport opened or reopened a World or scene, possibly the same one: nothing of the old activation carries
    /// over.
    void RestartTarget();
    /// The graph, an attachment or a source draft changed. Checks coalesce; nothing is built.
    void Refresh();
    /// Check once more with the project tools even without a script, so an author can pick an endpoint.
    void RequestCandidates();

    /// Follow the outer World's draft (an empty object for a scene) and the shown Graph settings, by setting name.
    /// Events run only for a change that a variable follows or an event watches.
    void SetSources(const QJsonObject& world, const QMap<QString, QByteArray>& settings);
    [[nodiscard]] const QJsonObject& GetWorld() const noexcept
    {
        return mWorld;
    }

    /// A scene, camera or graph change will render as revision with the drawing generation.
    /// @param cause What changed, such as "Camera moved", for events that do not depend on it.
    /// @param hasMovedCamera Whether the camera differs from the last prepared render.
    void PrepareRender(foundation::uint64 revision,
                       foundation::uint64 generation,
                       const QString& cause = QString(),
                       bool hasMovedCamera = false);
    /// A replacement graph generation draws next. Values follow it.
    void AcceptGeneration(foundation::uint64 generation);
    /// The preview holds this completed render until its next submission.
    void OfferResults(const RenderGraphCompletedRender& completed);
    void AcceptResults(const RenderGraphResultValues& values);
    /// The preview dropped every outstanding copy.
    void DropResults();

    /// Run one script now, also after a fault or a stopped provider. False with the reason in outError.
    [[nodiscard]] bool Run(const QString& id, QString& outError);
    [[nodiscard]] bool Cancel(const QString& id);
    void SetBypassed(const QString& id, bool isBypassed);
    [[nodiscard]] bool IsBypassed(const QString& id) const;

    [[nodiscard]] RenderScriptSources& GetSources() noexcept
    {
        return mSources;
    }
    /// Every attachment of the graph, in saved order.
    [[nodiscard]] QVector<RenderScriptRow> GetRows() const;
    /// Endpoints of the shown configuration that a script can bind; empty before the first check.
    [[nodiscard]] const QVector<RenderScriptCandidate>& GetCandidates() const noexcept
    {
        return mCandidates;
    }
    [[nodiscard]] bool HasCandidates() const noexcept
    {
        return mHasDescription;
    }
    [[nodiscard]] bool IsChecking() const noexcept;
    /// Problem that keeps every script from being checked, with its repair; empty otherwise.
    [[nodiscard]] const QString& GetProblem() const noexcept
    {
        return mProblem;
    }
    /// Why scripts cannot run in this Editor and how to set the provider up; empty when they can.
    [[nodiscard]] QString GetSetupMessage() const;
    /// Setup commands to run in the engine checkout, in order; empty when the provider is ready.
    [[nodiscard]] const QStringList& GetSetupCommands() const noexcept
    {
        return mSetupCommands;
    }
    /// The value a script supplies to a node's input now, or null when the authored one draws.
    [[nodiscard]] const RenderScriptValue* FindValueOrNull(const QString& producer, const QString& port) const;
    /// Checks that finished since construction, for tests of coalescing.
    [[nodiscard]] foundation::uint32 GetCheckCount() const noexcept
    {
        return mCheckCount;
    }
    [[nodiscard]] const ToolingPaths& GetTooling() const noexcept
    {
        return mTooling;
    }
    [[nodiscard]] const RenderScriptSession& GetSession() const noexcept
    {
        return mSession;
    }
    /// Live variables and events. Run, Cancel and SetBypassed above also accept their IDs.
    [[nodiscard]] RenderLogicSession& GetLogic() noexcept
    {
        return mLogic;
    }
    [[nodiscard]] const RenderLogicSession& GetLogic() const noexcept
    {
        return mLogic;
    }
    /// Copy the live values with the graph, World, view and tools that produced them. Nothing renders or changes.
    /// @return False with the reason and next step in outError while the values do not belong to the current draft.
    [[nodiscard]] bool CaptureResult(RenderResultCapture& outCapture, QString& outError) const;
    /// Problem of one attachment from the last check, with its repair and source sites.
    [[nodiscard]] RenderScriptRow GetEventRow(const QString& id) const;

Q_SIGNALS:
    /// Rows, candidates, problems or setup changed.
    void Changed();

private:
    /// What describe-scripts said about one attachment.
    struct Description final
    {
        QString Message;
        QString Action;
        QString Port;
        QVector<RenderScriptSite> Sites;
        QByteArray Bytecode;
        bool IsActive = false;
    };
    /// A copy ordered for one reader.
    struct Read final
    {
        QString Script;
        RenderScriptRender Producer;
        /// Nonzero for an event of the variable plan, which receives a batch together.
        foundation::uint64 Batch = 0;
    };
    /// Which preview render a World revision stands for.
    struct RevisionRender final
    {
        foundation::uint64 Revision = 0;
        RenderScriptRender Render;
    };

    void startCheck();
    /// Copy the graph draft into directory and describe it with its scripts for the project tools.
    [[nodiscard]] bool stageDraft(const QTemporaryDir& directory, QJsonObject& outInput) const;
    void acceptCheck(const RenderGraphJobResult& result);
    void readDescription(const QJsonObject& description);
    void applyScripts();
    void clearDescription();
    [[nodiscard]] bool ensureWorker();
    void acceptWorkerStop(const QString& reason);
    void acceptValues();
    void applyLogic(const QJsonValue& logic);
    [[nodiscard]] bool ensureLogicWorker();
    void acceptLogicStop(const QString& reason);
    void offerLogicResults(const RenderScriptRender& producer, graphics::renderer::ReadbackOpportunity opportunity);
    void acceptLogicResult(const Read& read, const RenderGraphResultValues& values);
    void updateSources();
    void scheduleReport();
    void recordRender(foundation::uint64 revision, const RenderScriptRender& render);
    [[nodiscard]] RenderScriptRender findRender(const RenderGraphCompletedRender& completed) const;
    /// Order one reader's ports. @return False with the cause in outProblem.
    [[nodiscard]] bool orderRead(const Read& read, QString& outProblem);
    void requestRead(const QString& id, const RenderScriptRender& producer);
    void cancelRead(const QString& id);
    void watchSources();
    /// Why the graph cannot use what a writer supplied; its authored value draws instead.
    [[nodiscard]] QString describeValueProblem(const QString& id) const;
    void setSetup(const QString& message, const QStringList& commands);

    ToolingPaths mTooling;
    const RenderGraphDocument& mDocument;
    RenderScriptPreview& mPreview;
    RenderScriptContext mContext;
    RenderScriptSources mSources;
    RenderScriptSession mSession;
    RenderScriptWorker mWorker;
    RenderLogicSession mLogic;
    /// Its own process, so a slow event cannot stop the scripts that only fill graph inputs.
    RenderScriptWorker mLogicWorker;
    RenderLogicSources mSourcesOfLogic;
    QJsonObject mWorld;
    QMap<QString, QByteArray> mSettings;
    // Destroy the job before removing the input tree it reads.
    QScopedPointer<QTemporaryDir> mSnapshotOrNull;
    RenderGraphJob mJob;
#if !defined(Q_OS_WASM)
    QFileSystemWatcher mWatcher;
#endif
    QTimer mCheckTimer;
    /// Joins the reports of successive renders into one Changed.
    QTimer mReportTimer;
    QVector<RenderScriptAttachment> mAttachments;
    /// Attachments that read or write variables.
    QVector<RenderScriptAttachment> mEvents;
    /// Results of one completed render that events are waiting for.
    RenderLogicResults mLogicResults;
    QMap<QString, Description> mDescriptions;
    QVector<RenderScriptCandidate> mCandidates;
    QVector<RenderScriptValue> mValues;
    QMap<QString, graphics::renderer::ReadbackSchedule> mSchedules;
    /// Cadence that each event's schedule was made for.
    QMap<QString, QString> mEventTriggers;
    QMap<foundation::uint64, Read> mReads;
    QStringList mDemandedReads;
    QVector<RevisionRender> mRenders;
    QStringList mSetupCommands;
    QString mSetupMessage;
    QString mProblem;
    foundation::uint64 mCheckSerial = 0;
    foundation::uint64 mReadSerial = 0;
    foundation::uint64 mLogicBatch = 0;
    foundation::uint64 mOfferedSerial = 0;
    foundation::uint64 mEpochRevision = 0;
    foundation::uint64 mEpochGeneration = 0;
    foundation::uint64 mGeneration = 0;
    foundation::uint32 mEpoch = 0;
    foundation::uint32 mCheckCount = 0;
    bool mHasDescription = false;
    bool mShouldListCandidates = false;
    /// One automatic restart after a provider stop; a further one needs Run or an edit.
    bool mCanRestartWorker = true;
    bool mCanRestartLogic = true;
};
} // namespace ludus::editor
