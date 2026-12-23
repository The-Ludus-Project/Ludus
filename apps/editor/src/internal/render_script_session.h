#pragma once

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
/// Where one attachment stands in the live preview.
enum class RenderScriptState : foundation::uint8
{
    Inactive,  ///< Not selected for this target or configuration.
    Problem,   ///< The request, source or compile needs a repair; an earlier accepted version may still run.
    Pending,   ///< Accepted by the Editor, no result from this version yet.
    Live,      ///< The shown values or result belong to the newest request.
    Previous,  ///< A newer request exists, or the provider stopped; the last accepted values stay in use.
    Suspended, ///< The callback failed while running. Its last accepted values stay until it is edited or run again.
    Bypassed,  ///< Switched off for this session; the graph uses its authored values.
};
/// Readable state for the script list and the node badge.
[[nodiscard]] QString DescribeRenderScriptState(RenderScriptState state);

/// One requested port as the session needs it.
struct RenderScriptPortPlan final
{
    QString Id;
    QString Producer;
    QString Port;
    /// Plan pass that consumes a written input.
    QString Pass;
    /// Float32 or UInt32.
    QString Type;

    [[nodiscard]] bool operator==(const RenderScriptPortPlan& other) const = default;
};

/// A compiled attachment of the selected target, from describe-scripts.
struct RenderScriptProgram final
{
    QString Id;
    /// Saved cadence key, such as BeforeRender, OnDemand or every:4.
    QString Trigger;
    bool IsReader = false;
    QVector<RenderScriptPortPlan> Ports;
    QByteArray Bytecode;

    [[nodiscard]] bool operator==(const RenderScriptProgram& other) const = default;
};

/// Request, source or compile problem of one attachment of the selected target.
struct RenderScriptProblem final
{
    QString Id;
    QString Message;
};

/// Value a script supplies to one pass input.
struct RenderScriptValue final
{
    QString Script;
    QString Producer;
    QString Pass;
    QString Port;
    foundation::float64 Value = 0;

    [[nodiscard]] bool operator==(const RenderScriptValue& other) const = default;
};

/// Identity of the render that a request asked about or a result came from.
struct RenderScriptRender final
{
    foundation::uint32 Frame = 0;
    foundation::uint32 Render = 0;
    /// World revision and drawing generation of that render.
    foundation::uint32 Revision = 0;
    foundation::uint32 Generation = 0;
    foundation::uint32 Sample = 0;
    foundation::uint32 Epoch = 0;

    [[nodiscard]] bool operator==(const RenderScriptRender& other) const = default;
};
/// "render 12, revision 7, graph 3" or empty for no render.
[[nodiscard]] QString DescribeRenderScriptRender(const RenderScriptRender& render);

/// Presentation of one attachment.
struct RenderScriptReport final
{
    QString Id;
    RenderScriptState State = RenderScriptState::Inactive;
    /// Cause and next step for Problem and Suspended; empty otherwise.
    QString Message;
    /// Newest render the script was asked about, and the render its shown result actually came from.
    RenderScriptRender Requested;
    RenderScriptRender Producer;
    /// Last accepted writes, or the last delivered results of a reader.
    QVector<foundation::float64> Values;
    /// Diagnostic values the callback reported in that run.
    QVector<foundation::float64> Reports;
    foundation::int64 HeapBytes = 0;
    foundation::uint32 Runs = 0;
    bool IsRunning = false;
};

/// @brief Schedules one graph preview's render scripts against a provider process (RS5).
///
/// Owns activation, coalescing, staleness and faults; it neither renders nor starts a process. Callers send each
/// SendRequested line to the provider and pass each answer line to Receive. Every request carries a `type` (apply,
/// dispatch or retire), a serial `id`, the attachment as `host` and its `generation`. An answer repeats the `id` with
/// the host's `status`, `commands` ({port, value}; port 0 is a report) and live heap `bytes`.
///
/// Each attachment has its own host, so a fault stays local. A replacement that fails keeps the version before it.
/// Answers for an earlier target, version or cancelled run are discarded. GUI thread only.
class RenderScriptSession final : public QObject
{
    Q_OBJECT
public:
    explicit RenderScriptSession(QObject* parentOrNull = nullptr);

    /// Start a new activation of an outer World or scene. Values, results and callback state of the previous one
    /// never carry over, even when the same target returns.
    void BeginTarget(const QString& target);
    [[nodiscard]] const QString& GetTarget() const noexcept
    {
        return mTarget;
    }
    /// Apply the scripts of the selected target. Unchanged programs keep running with their state, and a script with a
    /// problem keeps the version that ran before it. Every script in neither list is retired.
    void SetScripts(const QVector<RenderScriptProgram>& programs, const QVector<RenderScriptProblem>& problems);

    /// Ask the writers about a render the preview is about to submit. Call once per scene, camera or graph change,
    /// not for the further samples of one accumulation, nor for a render that only applies script values.
    /// A script that still answers an earlier render is asked once more about the newest one.
    /// @return render with the Frame and Render serials that results of this render must repeat.
    RenderScriptRender PrepareRender(const RenderScriptRender& render);
    /// Claim a reader for a copy of producer's output. False when it is bypassed, failed, or already reads or runs.
    /// A read that Run requested is already claimed.
    [[nodiscard]] bool BeginRead(const QString& id, const RenderScriptRender& producer);
    /// Deliver a completed readback. current names the newest render, so the callback runs without changing its
    /// state when the result is older.
    void DeliverResult(const QString& id,
                       const RenderScriptRender& producer,
                       const RenderScriptRender& current,
                       const QVector<foundation::float64>& results);
    /// Report a readback that failed or cannot be requested, with its repair.
    void FailResult(const QString& id, const QString& message);

    /// Run one script now: a writer against the newest render, a reader against the last completed one
    /// (ReadRequested). False when the script has no accepted version or already runs.
    [[nodiscard]] bool Run(const QString& id);
    /// Discard the outstanding run or read; its late answer changes nothing.
    [[nodiscard]] bool Cancel(const QString& id);
    /// Session-only switch back to the authored values. It never edits the project.
    void SetBypassed(const QString& id, bool isBypassed);
    [[nodiscard]] bool IsBypassed(const QString& id) const;

    /// Consume one provider answer.
    void Receive(const QJsonObject& answer);
    /// The provider process ended. Accepted values stay in use, labelled Previous.
    void StopProvider(const QString& reason);
    /// Send every program again to a new provider process.
    void RestartProvider();

    /// Values for the next Update of the preview, in attachment order.
    [[nodiscard]] QVector<RenderScriptValue> GetValues() const;
    [[nodiscard]] QVector<RenderScriptReport> GetReports() const;
    [[nodiscard]] RenderScriptReport GetReport(const QString& id) const;
    [[nodiscard]] QVector<RenderScriptProgram> GetReaders() const;
    /// Answers discarded because their target, version or run was replaced or cancelled.
    [[nodiscard]] foundation::uint32 GetDiscardedAnswers() const noexcept
    {
        return mDiscardedAnswers;
    }

Q_SIGNALS:
    /// The receiver must answer later, never during this signal.
    void SendRequested(const QJsonObject& request);
    /// GetValues changed; the preview needs one more render.
    void ValuesChanged();
    /// A reader needs the last completed output now, or no longer needs its outstanding read.
    void ReadRequested(const QString& id);
    void ReadCancelled(const QString& id);
    void ReportsChanged();

private:
    struct Row final
    {
        RenderScriptProgram Program;
        RenderScriptReport Report;
        /// Program the live version runs; differs from Program while a replacement is pending or failed.
        RenderScriptProgram Accepted;
        /// Last accepted value of each written input. An input the callback skips keeps its value.
        QVector<RenderScriptValue> Writes;
        /// Render the outstanding dispatch asks about, and the newest one that is due after it.
        RenderScriptRender Asked;
        RenderScriptRender Next;
        QVector<foundation::float64> Results;
        QString Problem;
        QString Fault;
        foundation::uint32 Generation = 0;
        foundation::uint32 CandidateGeneration = 0;
        /// Outstanding request serial; zero when idle.
        foundation::uint32 Request = 0;
        /// Newest frame this attachment's host has seen; its events must increase.
        foundation::uint32 LastFrame = 0;
        bool HasNext = false;
        bool IsReading = false;
    };

    [[nodiscard]] Row* find(const QString& id);
    [[nodiscard]] const Row* find(const QString& id) const;
    /// Send request for a row under a new serial.
    void send(Row& inoutRow, QJsonObject request);
    void retire(const Row& row);
    void apply(Row& inoutRow);
    void dispatch(Row& inoutRow, const RenderScriptRender& render);
    void acceptApply(Row& inoutRow, const QString& status, const QJsonArray& commands);
    void acceptRun(Row& inoutRow, const QString& status, const QJsonArray& commands);
    /// Store the commands of an accepted run. True when a written value changed.
    [[nodiscard]] bool store(Row& inoutRow, const QJsonArray& commands);
    void rerun(Row& inoutRow);
    void updateState(Row& inoutRow) const;
    void publish(bool hasChangedValues);

    QVector<Row> mRows;
    QStringList mBypassed;
    QString mTarget;
    QString mStopReason;
    RenderScriptRender mNewest;
    QElapsedTimer mFrameTimer;
    foundation::uint32 mTargetSerial = 0;
    foundation::uint32 mGenerationSerial = 0;
    foundation::uint32 mRequestSerial = 0;
    foundation::uint32 mFrameSerial = 0;
    foundation::uint32 mDiscardedAnswers = 0;
};
} // namespace ludus::editor
