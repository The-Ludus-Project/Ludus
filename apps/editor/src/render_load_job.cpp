#include "internal/render_load_job.h"

#if defined(Q_OS_WASM)
#    include <QTimer>
#endif

namespace ludus::editor
{
RenderLoadJob::RenderLoadJob(const QString& root,
                             const WorldDocument& world,
                             foundation::uint64 generation,
                             bool launch,
                             QObject* parent,
                             const TerrainMaterialCache& previousMaterials,
                             const WorldFoliageCache& previousFoliage,
                             const WorldHumanCache& previousHumans)
    : QObject(parent), Root_(root), World_(world), Generation_(generation), Launch_(launch)
{
    const auto load = [this, previousMaterials, previousFoliage, previousHumans]() {
        Success_ =
            RenderScene::Load(Root_, World_, Scene_, Error_, true, previousMaterials, previousFoliage, previousHumans);
        if (Success_ == true)
        {
            Scene_.SourceWorld = QSharedPointer<const WorldDocument>::create(World_);
        }
    };
#if defined(Q_OS_WASM)
    QTimer::singleShot(0, this, [this, load]() {
        load();
        Q_EMIT Finished();
    });
#else
    auto* worker = new QObject;
    worker->moveToThread(&Thread_);
    connect(&Thread_, &QThread::started, worker, [this, load]() {
        load();
        Thread_.quit();
    });
    connect(&Thread_, &QThread::finished, worker, &QObject::deleteLater);
    connect(&Thread_, &QThread::finished, this, &RenderLoadJob::Finished);
    Thread_.start();
#endif
}
RenderLoadJob::~RenderLoadJob()
{
#if !defined(Q_OS_WASM)
    Thread_.quit();
    // CPU input sizes/counts are bounded. Joining precedes destruction of the
    // snapshot/result members captured by the worker, including project close.
    (void)Thread_.wait();
#endif
}
} // namespace ludus::editor
