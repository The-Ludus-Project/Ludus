#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_scene.h"
#include "internal/world_document.h"

#include <QObject>
#if !defined(Q_OS_WASM)
#    include <QThread>
#endif

namespace ludus::editor
{
// One bounded CPU extraction from a captured World. Native uses an owned worker;
// single-threaded Qt/Wasm queues the extraction on its event loop.
class RenderLoadJob final : public QObject
{
    Q_OBJECT
public:
    RenderLoadJob(const QString& root,
                  const WorldDocument& world,
                  foundation::uint64 generation,
                  bool launch,
                  QObject* parent,
                  const TerrainMaterialCache& previousMaterials,
                  const WorldFoliageCache& previousFoliage,
                  const WorldHumanCache& previousHumans);
    ~RenderLoadJob() override;
    [[nodiscard]] foundation::uint64 Generation() const noexcept
    {
        return Generation_;
    }
    [[nodiscard]] bool Launch() const noexcept
    {
        return Launch_;
    }
    [[nodiscard]] bool Success() const noexcept
    {
        return Success_;
    }
    [[nodiscard]] const RenderScene& Scene() const noexcept
    {
        return Scene_;
    }
    [[nodiscard]] QString Error() const
    {
        return Error_;
    }
Q_SIGNALS:
    void Finished();

private:
#if !defined(Q_OS_WASM)
    QThread Thread_;
#endif
    QString Root_;
    WorldDocument World_;
    RenderScene Scene_;
    QString Error_;
    foundation::uint64 Generation_;
    bool Launch_;
    bool Success_ = false;
};
} // namespace ludus::editor
