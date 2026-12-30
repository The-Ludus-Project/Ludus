#pragma once

// Runs the variables and events of the live graph preview (RV3). The same render_callbacks session drives a cooked
// player (apps/first_person_player/player_render_logic.cpp); this one hands each Luau event to the provider process and
// records what an author needs to see. See docs/architecture/render-graph-authoring.md#user-defined-render-variables.

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/runtime/render_callbacks/session.hpp>

#include "internal/render_logic_tables.h"
#include "internal/render_script_session.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
/// Where the value or the last run of a row stands.
enum class RenderLogicState : foundation::uint8
{
    Unset,    ///< No value yet, or the event has not run.
    Current,  ///< Produced from the newest inputs.
    Previous, ///< An accepted value from before the last edit or change; its producer has not run again.
    Pending,  ///< The producer is running or queued.
    Failed,   ///< The last run failed. The accepted value stays in use.
    Blocked,  ///< An input is unavailable. Repair its producer.
};
[[nodiscard]] QString DescribeRenderLogicState(RenderLogicState state);
/// The enumerator's name, as the project tools spell it.
[[nodiscard]] QString GetRenderLogicStateName(RenderLogicState state);

/// One project value in the live preview.
struct RenderLogicValue final
{
    QString Id;
    /// Display text, empty before a value exists.
    QString Text;
    RenderLogicState State = RenderLogicState::Unset;
    /// Event that produced the value, or empty for a default or an input.
    QString Writer;
    /// Why the value changed last, such as "Sun · intensity changed" or "Default".
    QString Reason;
    /// Problem of an input the World cannot supply, with its repair.
    QString Problem;
    /// Render during which the value was produced or confirmed.
    RenderScriptRender Source;
    foundation::uint64 Version = 0;
    foundation::uint32 Bytes = 0;
};

/// Runs one event remembers.
inline constexpr qsizetype MAX_LOGGED_RUNS = 64;

/// What one run reported.
struct RenderLogicEntry final
{
    RenderScriptRender Source;
    QString Reason;
    QVector<foundation::float64> Values;
};

/// One event in the live preview.
struct RenderLogicReport final
{
    QString Id;
    RenderLogicState State = RenderLogicState::Unset;
    /// Cause and next step of Failed or Blocked.
    QString Message;
    /// Why it ran last.
    QString Reason;
    /// Change since that run that this event does not depend on, so its result was reused.
    QString SkipReason;
    RenderScriptRender Source;
    foundation::uint64 Runs = 0;
    /// Renders that reused the last result.
    foundation::uint64 Reused = 0;
    /// Packed inputs, results and outputs of the last run.
    foundation::uint32 Bytes = 0;
    foundation::int64 HeapBytes = 0;
    /// Time from handing the last run to the provider until its answer. No GPU query is involved.
    foundation::float64 LatencyMilliseconds = 0;
    /// Diagnostic values of the last accepted run.
    QVector<foundation::float64> Reports;
    /// Accepted runs that reported something, oldest first and at most MAX_LOGGED_RUNS.
    QVector<RenderLogicEntry> Log;
    /// Frozen inputs, results and outputs of the last finished run, in the order the script numbers them.
    QVector<foundation::float64> Inputs;
    QVector<foundation::float64> Results;
    QVector<foundation::float64> Outputs;
};

/// Values copied from one completed render, by event ID.
using RenderLogicResults = QMap<QString, QVector<foundation::float64>>;

/// A private run of one event with the frozen inputs of its last live run. It publishes nothing.
struct RenderLogicReplay final
{
    QString Id;
    /// Render the frozen inputs came from.
    RenderScriptRender Source;
    QVector<foundation::float64> Inputs;
    QVector<foundation::float64> Results;
    QVector<foundation::float64> Outputs;
    QVector<foundation::float64> Reports;
    /// Cause of a failed replay.
    QString Message;
    bool IsRunning = false;
};

/// @brief Schedules one target's variables and events against the provider process.
///
/// Accept receives the `logic` member of describe-scripts. A valid draft is prepared beside the live one and replaces
/// it only after the provider loaded every changed script, so a rejected or failing draft leaves the live values alone.
/// Nothing here polls: work starts from an edit, a World or camera change, a completed render or a command.
/// Requests and answers use the messages of RenderScriptSession. GUI thread only.
class RenderLogicSession final : public QObject, private runtime::render_callbacks::Executor
{
    Q_OBJECT
public:
    explicit RenderLogicSession(QObject* parentOrNull = nullptr);
    ~RenderLogicSession() override;

    /// Start another activation. Only Project values of the previous one carry over, as in a player.
    void BeginTarget();
    /// Use the described draft: tables, a problem, or null without variables. Labels alone replace nothing.
    void Accept(const QJsonValue& logic);
    /// Supply the World field values that variables follow, by variable ID. A field that is absent uses its default.
    /// origins names each field for people, such as "Sun · intensity".
    void SetFields(const QMap<QString, foundation::float64>& values, const QMap<QString, QString>& origins);
    /// Report committed changes of watched sources: channel key to a readable cause, such as "Slit · width changed".
    void Change(const QMap<QString, QString>& channels);
    /// Run changed derived events now, for a change that draws nothing.
    void Update();
    /// A render is about to be submitted. Runs changed, HostFrame and BeforeRender events.
    /// @param cause What changed for this render, shown for the events it does not concern.
    void PrepareRender(const RenderScriptRender& render, const QString& cause);

    /// Completion events with their saved cadence keys.
    [[nodiscard]] QVector<RenderScriptProgram> GetReaders() const;
    /// Completion events that read what these events write, directly or through each other.
    [[nodiscard]] QStringList GetCompletionConsumers(const QStringList& events) const;
    /// Deliver the due results of one completed render together. An older render than the newest one changes nothing.
    /// @param results Values by event ID. An event whose copy failed is left out and keeps its last result.
    /// @return False when the render is no longer current or another completion still runs.
    [[nodiscard]] bool DeliverResults(const RenderScriptRender& producer, const RenderLogicResults& results);
    /// Show why a copy could not be delivered.
    void FailResult(const QString& id, const QString& message);
    [[nodiscard]] bool IsFinishing() const noexcept
    {
        return mStage == Stage::Finish || mFinishing.isEmpty() == false;
    }

    /// Run one event now. A Completion event reads the last completed render first (ReadRequested).
    [[nodiscard]] bool Run(const QString& id);
    [[nodiscard]] bool Cancel();
    /// Evaluate id again with its frozen inputs in a separate script host. False before its first finished run.
    [[nodiscard]] bool Replay(const QString& id);
    void ReturnToLive();
    /// The shown replay. An empty Id means live values.
    [[nodiscard]] const RenderLogicReplay& GetReplay() const noexcept
    {
        return mReplay;
    }
    /// Draw the authored graph inputs of one event for this session. The event still runs.
    void SetBypassed(const QString& id, bool isBypassed);
    [[nodiscard]] bool IsBypassed(const QString& id) const
    {
        return mBypassed.contains(id);
    }

    void Receive(const QJsonObject& answer);
    void StopProvider(const QString& reason);
    /// Load every script again in a new provider process.
    void RestartProvider();

    /// Values for the graph inputs that events have produced.
    [[nodiscard]] QVector<RenderScriptValue> GetValues() const;
    [[nodiscard]] QVector<RenderLogicValue> GetVariables() const;
    [[nodiscard]] RenderLogicValue GetVariable(const QString& id) const;
    [[nodiscard]] QVector<RenderLogicReport> GetEvents() const;
    [[nodiscard]] RenderLogicReport GetEvent(const QString& id) const;
    /// Watched source keys of the live and the pending plan, without variables.
    [[nodiscard]] QStringList GetWatchedChannels() const;
    /// Whether a live plan exists.
    /// Copy of a value's packed little-endian bytes; empty before a value exists.
    [[nodiscard]] QByteArray GetPackedValue(const QString& id) const;
    [[nodiscard]] bool HasPlan() const noexcept
    {
        return mLive.Get() != nullptr;
    }
    /// Problem that keeps the newest draft from replacing the live plan. Empty when they are the same.
    [[nodiscard]] const QJsonObject& GetDraftProblem() const noexcept
    {
        return mDraftProblem;
    }
    /// True while a draft is being loaded beside the live plan.
    [[nodiscard]] bool IsPreparingDraft() const noexcept
    {
        return mCandidate.Get() != nullptr;
    }
    /// Plans that went live since construction, for tests of label edits.
    [[nodiscard]] foundation::uint32 GetPlanCount() const noexcept
    {
        return mPlanCount;
    }
    /// Evaluations handed to a provider since construction, for tests of idle work.
    [[nodiscard]] foundation::uint64 GetEvaluationCount() const noexcept
    {
        return mEvaluationCount;
    }

Q_SIGNALS:
    /// The receiver must answer later, never during this signal.
    void SendRequested(const QJsonObject& request);
    /// GetValues changed; the preview needs one more render.
    void ValuesChanged();
    /// A Completion event needs the results of the last completed render. An automatic request, after an edit, waits
    /// for the end of an accumulation when the event does.
    void ReadRequested(const QString& id, bool isAutomatic);
    /// A completed render changed a carried value that only the next render reads. Emitted once per outside change, so
    /// a feedback loop never keeps an idle preview rendering.
    void RenderRequested();
    void ReportsChanged();

private:
    enum class Stage : foundation::uint8
    {
        Idle,
        Update,
        Frame,
        Render,
        Run,
        Finish,
    };

    /// One loaded script. Unchanged scripts keep their host, and with it api.State, across plans.
    struct Host final
    {
        QString Name;
        QByteArray Bytecode;
        QString Trigger;
        QStringList Outputs;
        foundation::uint32 Generation = 0;
        foundation::uint32 Revision = 0;
        bool IsLoaded = false;
    };

    struct Write final
    {
        RenderScriptValue Target;
        foundation::int32 Slot = 0;
        QString Port;
    };

    struct Output final
    {
        runtime::render_callbacks::LayoutKind Kind = runtime::render_callbacks::LayoutKind::Float32;
        /// Slot, and first byte within the packed outputs.
        foundation::int32 Slot = 0;
        qsizetype Offset = 0;
    };

    struct Operation final
    {
        RenderLogicReport Report;
        QString Trigger;
        QString Cadence;
        bool IsNative = false;
        /// Key of mHosts; empty for a C++ callback.
        QString HostName;
        QVector<runtime::render_callbacks::LayoutKind> Inputs;
        /// Channel indices of the current inputs.
        QVector<foundation::int32> Channels;
        /// In the order a script numbers them: graph inputs, then variables.
        QVector<Output> Outputs;
        QVector<Write> Writes;
        /// Serial of each input channel at the last start.
        QMap<QString, foundation::uint64> Seen;
        bool HasRunSinceRender = false;
    };

    struct Slot final
    {
        QString Id;
        QString Name;
        bool IsKept = false;
        bool IsField = false;
        QString Problem;
        /// Render and version last seen, to date a change.
        foundation::uint64 SeenRun = 0;
        RenderScriptRender Source;
        QString Reason;
    };

    /// One plan with its tables. The session borrows the tables, so a plan never moves.
    struct Plan final
    {
        RenderLogicTables Tables;
        QByteArray Digest;
        QVector<Slot> Slots;
        /// Slots that a render reads from the completion before it.
        QVector<foundation::int32> Fed;
        QVector<Operation> Operations;
        QStringList Channels;
        runtime::render_callbacks::Session Session;
    };

    struct Active final
    {
        foundation::uint64 Run = 0;
        foundation::uint32 Request = 0;
        foundation::int32 Operation = 0;
        runtime::render_callbacks::Event Context;
        QVector<foundation::float64> Inputs;
        QVector<foundation::float64> Results;
        QByteArray Outputs;
        bool IsApplying = false;
    };

    [[nodiscard]] bool Start(const runtime::render_callbacks::Request& request,
                             foundation::BorrowedView<foundation::uint8> outOutputs,
                             runtime::render_callbacks::Status& outStatus) noexcept override;
    void Stop(foundation::uint64 run) noexcept override;

    [[nodiscard]] static bool readPlan(const QJsonObject& logic, Plan& outPlan);
    [[nodiscard]] bool relabel(const QJsonObject& logic);
    void assignHosts(const QJsonObject& logic, Plan& inoutPlan);
    void prepareCandidate();
    void promoteCandidate();
    void dropCandidate();
    void retireUnusedHosts();
    void sendHostRetire(const QString& name);
    [[nodiscard]] foundation::uint32 send(QJsonObject request, const QString& host);
    [[nodiscard]] QJsonObject
    makeApply(const Host& host, foundation::uint32 capture, const QVector<foundation::float64>& inputs) const;
    [[nodiscard]] QJsonObject makeDispatch(Host& inoutHost,
                                           const RenderScriptRender& render,
                                           const QVector<foundation::float64>& inputs,
                                           const QVector<foundation::float64>& results);
    void applyActive();
    void dispatchActive();
    void finishActive(const QString& failure, const QJsonArray& commands);
    void receiveReplay(const QJsonObject& answer);
    void pump();
    [[nodiscard]] bool startStage();
    void finishStage();
    void applyFields();
    [[nodiscard]] QString describeReason(Operation& inoutOperation, runtime::variables::Reason why);
    [[nodiscard]] foundation::uint64 getCarryVersion() const;
    void publish();
    [[nodiscard]] foundation::int32 findOperation(const QString& id) const;
    [[nodiscard]] foundation::uint64 getSerial(const QString& channel) const;
    [[nodiscard]] RenderLogicReport describeEvent(foundation::int32 position) const;
    [[nodiscard]] RenderLogicValue describeValue(foundation::int32 position) const;

    foundation::core::UniquePtr<Plan> mLive;
    foundation::core::UniquePtr<Plan> mCandidate;
    /// Digest and scripts of mLive or mCandidate, whichever is newer.
    QJsonObject mAccepted;
    QMap<QString, Host> mHosts;
    /// Load requests of the candidate, by request serial.
    QMap<foundation::uint32, QString> mLoading;
    QJsonObject mDraftProblem;
    QMap<QString, foundation::float64> mFields;
    QMap<QString, QString> mFieldOrigins;
    /// Commit serial and last cause of each watched source.
    QMap<QString, foundation::uint64> mSerials;
    QMap<QString, QString> mCauses;
    QStringList mPendingChannels;
    QStringList mBypassed;
    QVector<RenderScriptValue> mPublished;
    Active mActive;
    Stage mStage = Stage::Idle;
    RenderScriptRender mRender;
    RenderScriptRender mNextRender;
    QString mCause;
    QString mNextCause;
    RenderScriptRender mResultRender;
    RenderLogicResults mResults;
    /// Events of the completion that waits for a free session.
    QStringList mFinishing;
    QString mRunRequest;
    RenderLogicReplay mReplay;
    foundation::uint32 mReplayRequest = 0;
    bool mIsReplayApplying = false;
    Host mReplayHost;
    QString mStopReason;
    QElapsedTimer mFrameTimer;
    QElapsedTimer mRunTimer;
    foundation::float64 mFrameDelta = 0;
    foundation::uint32 mRequestSerial = 0;
    foundation::uint32 mGenerationSerial = 0;
    foundation::uint32 mHostSerial = 0;
    foundation::uint32 mTargetSerial = 1;
    foundation::uint32 mCaptureSerial = 0;
    foundation::uint32 mPlanCount = 0;
    foundation::uint64 mEvaluationCount = 0;
    foundation::uint64 mCarryVersion = 0;
    /// The last render was completed and delivered; another sample needs its own admission.
    bool mIsRenderFinished = false;
    bool mHasNextRender = false;
    /// The next, or the current, render only shows a carried value.
    bool mIsFollowNext = false;
    bool mIsFollow = false;
    bool mShouldRequestRender = false;
    bool mShouldUpdate = false;
    bool mShouldKeepOnlyProject = false;
    bool mIsPumping = false;
};
} // namespace ludus::editor
