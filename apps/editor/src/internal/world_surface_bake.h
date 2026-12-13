#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/static_lighting.hpp>

#include <QByteArray>
#include <QSharedPointer>
#include <QString>
#include <QVector>
#if !defined(Q_OS_WASM)
#    include <QFuture>
#    include <QPromise>
#endif

namespace ludus::editor
{
struct RenderScene;

struct WorldSurfaceChart final
{
    QByteArray Pixels;
    foundation::math::Vector3 Scale{};
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
    graphics::rhi::RasterFormat Format = graphics::rhi::RasterFormat::Rgba8Unorm;

    [[nodiscard]] LUDUS_INLINE foundation::usize GetRowBytes() const noexcept
    {
        return foundation::usize{Width} * graphics::renderer::GetStaticLightingChartTexelBytes(Format);
    }
};

/// CPU probe payload for the matching extraction, optionally retained beside the World.
struct WorldProbeAtlas final
{
    QByteArray Pixels;
    foundation::float32 IrradianceScale = 0;
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
};

enum class WorldSurfaceBakeMode : foundation::uint8
{
    Centroid,
    Corners,
    BounceOnlyCorners
};

enum class WorldProbeBakeStatus : foundation::uint8
{
    Disabled,
    WaitingForScene,
    WaitingForGeometry,
    WaitingForLight,
    NeedsNativeViewport,
    WaitingForViewport,
    Queued,
    Baking,
    Ready,
    Failed,
};

/// Immutable CPU lighting data. Charts follow the exact order of the retained World extraction.
struct WorldSurfaceBake final
{
    QByteArray LightingKey;
    QVector<WorldSurfaceChart> Charts;
    WorldProbeAtlas ProbeAtlas;
    foundation::int64 BuildNanoseconds = 0; // Worker time for a freshly computed bake. Zero when loaded from disk.
    WorldSurfaceBakeMode Mode = WorldSurfaceBakeMode::Centroid;
};

/// Read only the saved centroid bake beside the World. Validate its lighting key before using it.
[[nodiscard]] QSharedPointer<const WorldSurfaceBake> ReadSavedCentroidBake(const QString& worldPath);

/// Monotonic trace of one scheduled bake. Zero means the stage has not been observed.
struct WorldBakeTiming final
{
    foundation::uint64 WorldRevision = 0;
    foundation::uint64 QueuedTicks = 0;
    foundation::uint64 StartedTicks = 0;
    foundation::uint64 FinishedTicks = 0;
    foundation::uint64 CancelledTicks = 0;
};

/// GUI-thread owner shared by the built-in preview and its project graph consumer.
/// The worker owns immutable extraction inputs. Disk I/O occurs on open and explicit save.
class WorldSurfaceBakeState final
{
public:
    WorldSurfaceBakeState() noexcept;
    ~WorldSurfaceBakeState() noexcept;
    void SetWorldPath(const QString& path);
    /// Select the chart mode for the same World. Keep drawing the previous bake until Ready.
    void SetMode(WorldSurfaceBakeMode mode);
    void SetScene(const RenderScene& scene);
    /// Invalidate the previous grid. The next poll resolves a bake for the current scene and grid.
    void SetProbeGrid(const graphics::renderer::GiProbeGrid& grid) noexcept;
    void Poll(const RenderScene& scene, foundation::uint64 worldRevision = 0);
    [[nodiscard]] WorldBakeTiming GetActiveTiming() const noexcept;
    [[nodiscard]] WorldBakeTiming GetFinishedTiming() const noexcept;
    [[nodiscard]] foundation::uint64 GetCancellationCount() const noexcept;
    [[nodiscard]] bool Save();
    [[nodiscard]] QSharedPointer<const WorldSurfaceBake> GetReady() const;
    [[nodiscard]] QString GetFailure() const;
    /// Status of the probe atlas for the current scene and bake mode, independent of any retained presentation.
    [[nodiscard]] WorldProbeBakeStatus GetProbeStatus(const RenderScene& scene) const;
    /// Explain rejected grid points only for the matching ready bake, including a reopened atlas.
    [[nodiscard]] QString DescribeRejectedProbes(const RenderScene& scene) const;
    /// Unblock the current failed probe bake so the normal poll can reschedule it.
    [[nodiscard]] bool RetryProbeBake(const RenderScene& scene);

private:
    void invalidateBake() noexcept;
    void supersedeBakeJob() noexcept;
    void readSavedBake();
#if !defined(Q_OS_WASM)
    struct BakeResult final
    {
        QByteArray LightingKey;
        QSharedPointer<const WorldSurfaceBake> Bake;
        QString Failure;
    };

    [[nodiscard]] static BakeResult bakeScene(const RenderScene& scene,
                                              QByteArray key,
                                              const QSharedPointer<const WorldSurfaceBake>& saved,
                                              WorldSurfaceBakeMode mode,
                                              const QPromise<BakeResult>& promise);
    enum class BakeJobState : foundation::uint8
    {
        Idle,
        Current,
        Superseded
    };
    struct WorkerTiming;
    QSharedPointer<WorkerTiming> mWorkerTiming;
    WorldBakeTiming mActiveTiming;
    WorldBakeTiming mFinishedTiming;
    foundation::uint64 mCancellationCount = 0;
    QFuture<BakeResult> mBakeJob;
    BakeJobState mBakeJobState = BakeJobState::Idle;
#endif
    QString mWorldPath;
    QString mPath;
    WorldSurfaceBakeMode mMode = WorldSurfaceBakeMode::Centroid;
    QString mFailure;
    QByteArray mLightingKey;
    graphics::renderer::GiProbeGrid mProbeGrid{};
    QSharedPointer<const WorldSurfaceBake> mReady;
    QSharedPointer<const WorldSurfaceBake> mSaved;
};
} // namespace ludus::editor
