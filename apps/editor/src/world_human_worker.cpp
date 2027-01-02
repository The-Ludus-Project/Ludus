#include "internal/world_human_worker.h"

#include <QMetaObject>
#include <QTimer>

namespace ludus::editor
{
using namespace foundation;

HumanWorker::HumanWorker(QObject& inoutParent) : QObject(&inoutParent)
{
#if !defined(Q_OS_WASM)
    mPool.setMaxThreadCount(1);
    mPool.setObjectName(QStringLiteral("humanWorker"));
#endif
}

HumanWorker::~HumanWorker()
{
    Cancel();
#if !defined(Q_OS_WASM)
    mPool.clear();
    mPool.waitForDone();
#endif
}

void HumanWorker::Request(const Job& job)
{
    const uint64 request = mRequest.fetchAndAddOrdered(1) + 1;
    mIsBusy = true;
#if defined(Q_OS_WASM)
    // One thread: let the pending state show first.
    QTimer::singleShot(0, this, [this, job, request]() { run(job, request); });
#else
    // A waiting job is superseded; the running one is told that it is not wanted.
    mPool.clear();
    mPool.start([this, job, request]() { run(job, request); });
#endif
}

void HumanWorker::Cancel() noexcept
{
    mRequest.fetchAndAddOrdered(1);
    mIsBusy = false;
}

void HumanWorker::run(const Job& job, uint64 request)
{
    const IsWanted isWanted = [this, request]() { return mRequest.loadAcquire() == request; };
    const Report report = job(isWanted);
    // The destructor waits for this thread, and Qt drops the call once the object is gone.
    QMetaObject::invokeMethod(
        this,
        [this, isWanted, report]() {
            if (isWanted() == true)
            {
                mIsBusy = false;
                report();
            }
        },
        Qt::QueuedConnection);
}
} // namespace ludus::editor
