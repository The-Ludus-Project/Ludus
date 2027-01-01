#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QAtomicInteger>
#include <QObject>

#if !defined(Q_OS_WASM)
#    include <QThreadPool>
#endif

#include <functional>

namespace ludus::editor
{
/// Runs the last requested job away from the GUI thread where the platform has threads, and reports it unless it was
/// cancelled or replaced. GUI-thread object.
class HumanWorker final : public QObject
{
public:
    /// What a finished job does on the GUI thread.
    using Report = std::function<void()>;
    /// Asks whether the result is still wanted; safe to call from the job.
    using IsWanted = std::function<bool()>;
    /// Work on a worker thread. It touches nothing of the GUI thread and returns early once it is not wanted.
    using Job = std::function<Report(const IsWanted&)>;

    explicit HumanWorker(QObject& inoutParent);
    /// Cancels the running job and waits for it.
    ~HumanWorker() override;
    HumanWorker(const HumanWorker&) = delete;
    HumanWorker& operator=(const HumanWorker&) = delete;
    /// Run a job in place of the one that is waiting or running.
    void Request(const Job& job);
    /// Drop the requested job and its report.
    void Cancel() noexcept;
    /// Whether a report is still to come.
    [[nodiscard]] LUDUS_INLINE bool IsBusy() const noexcept
    {
        return mIsBusy;
    }

private:
    void run(const Job& job, foundation::uint64 request);

    /// Identifies the last request; an older one is not wanted.
    QAtomicInteger<foundation::uint64> mRequest{0};
    bool mIsBusy = false;
#if !defined(Q_OS_WASM)
    QThreadPool mPool;
#endif
};
} // namespace ludus::editor
