#pragma once

// Accepted and candidate generations of the Logic window's callback preview (RV4). A candidate replaces the accepted
// generation only after its worker announced the expected plan and finished its first evaluations.

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/runtime/render_callbacks/session.hpp>

#include "internal/render_callback_generation.h"
#include "internal/render_callback_worker.h"

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

QT_BEGIN_NAMESPACE
class QProcess;
QT_END_NAMESPACE

namespace ludus::editor
{
/// What the preview is doing.
enum class RenderCallbackPreviewState : foundation::uint8
{
    /// No generation was accepted.
    Empty,
    /// The accepted generation is idle.
    Ready,
    /// The accepted generation evaluates.
    Running,
    /// A candidate starts or runs its first evaluations. The accepted generation still shows.
    Checking,
    /// The player path is compared with the worker.
    Comparing,
};

/// One line of the trace view.
struct RenderCallbackTrace final
{
    /// Operation ID, or empty for project output without a run.
    QString Operation;
    foundation::uint64 Run = 0;
    QString Label;
    /// Display text of the reported value, or empty for a printed message.
    QString Value;
    /// Project-relative or absolute source, or empty.
    QString File;
    foundation::int32 Line = 0;
};

/// Owns the live callback session of one project. GUI thread only, never waits for a process.
class RenderCallbackPreview final : public QObject
{
    Q_OBJECT
public:
    explicit RenderCallbackPreview(QObject* parentOrNull = nullptr);
    ~RenderCallbackPreview() override;
    RenderCallbackPreview(const RenderCallbackPreview&) = delete;
    RenderCallbackPreview& operator=(const RenderCallbackPreview&) = delete;

    /// Applies to processes started later.
    void SetDeadlines(const RenderCallbackDeadlines& deadlines) noexcept;
    /// Check the generation in directory and replace the accepted one when it passes. Replaces an earlier candidate.
    /// Applied or CandidateRejected follows.
    void Apply(const QString& directory);
    /// Stop everything and forget both generations, for example when the project or target changes.
    void Clear();

    /// Run one operation and its consumers. False while busy or for an unknown or Luau operation.
    bool Run(const QString& operation);
    /// Run one failed operation again.
    bool Retry(const QString& operation);
    /// Return every value to its declared default and evaluate again.
    bool Reset();
    /// Stop the running evaluation, the candidate or the comparison. Published values stay.
    bool Cancel();
    /// Run the acceptance sequence in a new worker and in the statically registered program, then compare every
    /// value. PlayerPathChecked follows.
    bool CheckPlayerPath();

    [[nodiscard]] RenderCallbackPreviewState GetState() const noexcept;
    /// The accepted generation, or null.
    [[nodiscard]] LUDUS_INLINE const RenderCallbackGeneration* GetGenerationOrNull() const noexcept
    {
        return mAccepted.Generation.Get();
    }
    /// The accepted session, or null.
    [[nodiscard]] LUDUS_INLINE const runtime::render_callbacks::Session* GetSessionOrNull() const noexcept
    {
        return mAccepted.Session.Get();
    }
    /// Display text of a variable's published value, empty without one.
    [[nodiscard]] QString DescribeValue(const QString& variable) const;
    /// Trace of the last explicit command, bounded.
    [[nodiscard]] LUDUS_INLINE const QList<RenderCallbackTrace>& GetTrace() const noexcept
    {
        return mTrace;
    }

Q_SIGNALS:
    /// Values, states or the trace changed.
    void Changed();
    /// The candidate is live. The lists name the produced values it kept and the variables it reset.
    void Applied(const QStringList& kept, const QStringList& reset);
    /// The candidate was dropped and the accepted generation is unchanged. The reason names the next step.
    void CandidateRejected(const QString& reason);
    /// The comparison finished. Message names the first difference or the failure.
    void PlayerPathChecked(bool isEqual, const QString& message);

private:
    /// One generation with its process. Members are destroyed in reverse order: the session stops its run first.
    struct Instance final
    {
        foundation::core::UniquePtr<RenderCallbackGeneration> Generation;
        foundation::core::UniquePtr<RenderCallbackWorker> Worker;
        foundation::core::UniquePtr<runtime::render_callbacks::Session> Session;
    };

    enum class Role : foundation::uint8
    {
        Accepted,
        Candidate,
        Comparison,
    };

    [[nodiscard]] Instance& getInstance(Role role) noexcept;
    [[nodiscard]] bool makeInstance(Instance& outInstance, const QString& directory, Role role, QString& outError);
    void connectWorker(RenderCallbackWorker& inoutWorker, Role role);
    void advance(Role role);
    void finishCandidate();
    void rejectCandidate(const QString& reason);
    void finishComparison();
    void endComparison(bool isEqual, const QString& message);
    [[nodiscard]] bool beginCommand();
    void addTrace(const RenderCallbackTrace& trace);
    static void retire(Instance& inoutInstance);

    RenderCallbackDeadlines mDeadlines;
    Instance mAccepted;
    Instance mCandidate;
    Instance mComparison;
    QList<RenderCallbackTrace> mTrace;
    QStringList mKept;
    QStringList mReset;
    QProcess* mReplayOrNull = nullptr;
    QTimer mReplayDeadline;
    bool mIsComparisonReady = false;
    bool mIsReplayReady = false;
};
} // namespace ludus::editor
