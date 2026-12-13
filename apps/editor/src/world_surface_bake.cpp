#include "internal/world_surface_bake.h"

#include "internal/preview_lighting.h"
#include "internal/render_scene_limits.h"
#include "internal/static_lighting_job.h"

#include <QDataStream>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#if !defined(Q_OS_WASM)
#    include <QAtomicInteger>
#    include <QScopeGuard>
#    include <QThread>
#    include <QtConcurrent/QtConcurrentRun>
#endif

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::editor
{
using namespace foundation;
namespace rhi = graphics::rhi;
namespace renderer = graphics::renderer;
namespace format = content::scene_format;
namespace
{
constexpr QLatin1StringView CENTROID_BAKE_SUFFIX(".ludus-lighting");
constexpr uint32 BAKE_MAGIC = 0x43424c57;
constexpr uint32 CHARTS_ONLY_VERSION = 1;
constexpr uint32 BAKE_WITH_PROBES_VERSION = 2;
constexpr uint32 CORNER_CHARTS_VERSION = 3;
constexpr uint32 CORNER_CHARTS_WITH_PROBES_VERSION = 4;
constexpr uint32 BOUNCE_ONLY_CHARTS_VERSION = 5;
constexpr uint32 BOUNCE_ONLY_CHARTS_WITH_PROBES_VERSION = 6;
constexpr qsizetype LIGHTING_KEY_BYTES = 32;
constexpr qsizetype BYTES_PER_KIBIBYTE = 1024;
constexpr qsizetype MAX_BAKE_FILE_MEBIBYTES = 128;
constexpr qsizetype MAX_BAKE_FILE_BYTES = MAX_BAKE_FILE_MEBIBYTES * BYTES_PER_KIBIBYTE * BYTES_PER_KIBIBYTE;
constexpr float32 MAX_IRRADIANCE_SCALE = 10000;

WorldProbeBakeStatus GetBakeInputStatus(const RenderScene& scene) noexcept
{
    if (scene.Objects.isEmpty() == true)
    {
        return WorldProbeBakeStatus::WaitingForGeometry;
    }
    if (scene.AlwaysOnLightIds.isEmpty() == true)
    {
        return WorldProbeBakeStatus::WaitingForLight;
    }
    if (scene.Lit == false || scene.Definition == nullptr)
    {
        return WorldProbeBakeStatus::WaitingForScene;
    }
    return WorldProbeBakeStatus::Queued;
}

bool HasBakeInputs(const RenderScene& scene) noexcept
{
    return GetBakeInputStatus(scene) == WorldProbeBakeStatus::Queued;
}

void ConfigureStream(QDataStream& inoutStream)
{
    inoutStream.setByteOrder(QDataStream::LittleEndian);
    inoutStream.setFloatingPointPrecision(QDataStream::SinglePrecision);
}

bool IsChartValid(const WorldSurfaceChart& chart) noexcept
{
    return chart.Width > 0 && chart.Width <= format::MAX_BAKE_CHART_DIMENSION && chart.Height > 0 &&
           chart.Height <= format::MAX_BAKE_CHART_DIMENSION && math::IsFinite(chart.Scale) == true &&
           chart.Scale.X >= 0 && chart.Scale.X <= MAX_IRRADIANCE_SCALE && chart.Scale.Y >= 0 &&
           chart.Scale.Y <= MAX_IRRADIANCE_SCALE && chart.Scale.Z >= 0 && chart.Scale.Z <= MAX_IRRADIANCE_SCALE;
}

qsizetype GetChartByteCount(const WorldSurfaceChart& chart) noexcept
{
    return static_cast<qsizetype>(chart.GetRowBytes()) * chart.Height;
}

bool HasValidCornerTexels(const QByteArray& bytes) noexcept
{
    // Codes are binary16 magnitudes in [0, 2]. Negative values extend only to -1.
    // The exponent ordering lets us reject out-of-range, infinite and NaN codes without converting them.
    constexpr uint16 SIGN_BIT = 0x8000;
    constexpr uint16 NEGATIVE_LIMIT = 0xbc00;
    constexpr uint16 POSITIVE_LIMIT = 0x4000;
    constexpr int32 BYTE_BITS = 8;
    constexpr qsizetype COMPONENT_BYTES = sizeof(uint16);
    for (qsizetype i = 0; i < bytes.size(); i += COMPONENT_BYTES)
    {
        const uint16 lower = static_cast<uint8>(bytes[i]);
        const uint16 upper = static_cast<uint8>(bytes[i + 1]);
        const uint16 code = static_cast<uint16>(lower | (upper << BYTE_BITS));
        if (code > ((code & SIGN_BIT) != 0 ? NEGATIVE_LIMIT : POSITIVE_LIMIT))
        {
            return false;
        }
    }
    return true;
}

bool ReadProbeAtlas(QDataStream& inoutStream, WorldProbeAtlas& outAtlas)
{
    inoutStream >> outAtlas.Width >> outAtlas.Height >> outAtlas.IrradianceScale;
    const uint64 texels = uint64{outAtlas.Width} * outAtlas.Height;
    if (inoutStream.status() != QDataStream::Ok || texels == 0 ||
        texels > static_cast<uint64>(MAX_BAKE_FILE_BYTES) / format::TEXEL_BYTES ||
        math::IsFinite(outAtlas.IrradianceScale) == false || outAtlas.IrradianceScale < 0 ||
        outAtlas.IrradianceScale > MAX_IRRADIANCE_SCALE)
    {
        return false;
    }
    const qsizetype bytes = static_cast<qsizetype>(texels) * format::TEXEL_BYTES;
    if (bytes != inoutStream.device()->bytesAvailable())
    {
        return false;
    }
    outAtlas.Pixels.resize(bytes);
    return inoutStream.readRawData(outAtlas.Pixels.data(), bytes) == bytes;
}

bool HasMatchingProbeAtlas(const WorldSurfaceBake& bake, const renderer::GiProbeGrid& grid) noexcept
{
    const WorldProbeAtlas& atlas = bake.ProbeAtlas;
    return atlas.Pixels.isEmpty() == false && renderer::HasGiProbeAtlasExtent(grid, atlas.Width, atlas.Height) == true;
}

QSharedPointer<const WorldSurfaceBake> ReadSurfaceBake(const QString& path)
{
    QFile file(path);
    if (path.isEmpty() == true || QFileInfo(path).isSymLink() == true || file.open(QIODevice::ReadOnly) == false ||
        file.size() > MAX_BAKE_FILE_BYTES)
    {
        return {};
    }
    QDataStream stream(&file);
    ConfigureStream(stream);
    uint32 magic = 0;
    uint32 version = 0;
    uint32 count = 0;
    stream >> magic >> version >> count;
    const bool isBounceOnly =
        version == BOUNCE_ONLY_CHARTS_VERSION || version == BOUNCE_ONLY_CHARTS_WITH_PROBES_VERSION;
    const bool hasCornerCharts =
        isBounceOnly == true || version == CORNER_CHARTS_VERSION || version == CORNER_CHARTS_WITH_PROBES_VERSION;
    const bool hasProbeAtlas = version == BAKE_WITH_PROBES_VERSION || version == CORNER_CHARTS_WITH_PROBES_VERSION ||
                               version == BOUNCE_ONLY_CHARTS_WITH_PROBES_VERSION;
    if (magic != BAKE_MAGIC || (version != CHARTS_ONLY_VERSION && hasCornerCharts == false && hasProbeAtlas == false) ||
        count == 0 || count > MAX_PREVIEW_OBJECTS)
    {
        return {};
    }
    const QSharedPointer<WorldSurfaceBake> bake = QSharedPointer<WorldSurfaceBake>::create();
    bake->Mode = isBounceOnly == true      ? WorldSurfaceBakeMode::BounceOnlyCorners
                 : hasCornerCharts == true ? WorldSurfaceBakeMode::Corners
                                           : WorldSurfaceBakeMode::Centroid;
    bake->LightingKey.resize(LIGHTING_KEY_BYTES);
    if (stream.readRawData(bake->LightingKey.data(), bake->LightingKey.size()) != bake->LightingKey.size())
    {
        return {};
    }
    bake->Charts.reserve(count);
    for (uint32 index = 0; index < count; ++index)
    {
        WorldSurfaceChart chart;
        chart.Format = hasCornerCharts == true ? rhi::RasterFormat::Rgba16Float : rhi::RasterFormat::Rgba8Unorm;
        stream >> chart.Width >> chart.Height >> chart.Scale.X >> chart.Scale.Y >> chart.Scale.Z;
        if (stream.status() != QDataStream::Ok || IsChartValid(chart) == false)
        {
            return {};
        }
        const qsizetype bytes = GetChartByteCount(chart);
        if (bytes > file.size() - file.pos())
        {
            return {};
        }
        chart.Pixels.resize(bytes);
        if (stream.readRawData(chart.Pixels.data(), bytes) != bytes ||
            (hasCornerCharts == true && HasValidCornerTexels(chart.Pixels) == false))
        {
            return {};
        }
        bake->Charts.append(chart);
    }
    if (hasProbeAtlas == true && ReadProbeAtlas(stream, bake->ProbeAtlas) == false)
    {
        return {};
    }
    return file.atEnd() == true ? bake : QSharedPointer<const WorldSurfaceBake>{};
}
} // namespace

QSharedPointer<const WorldSurfaceBake> ReadSavedCentroidBake(const QString& worldPath)
{
    if (worldPath.isEmpty() == true)
    {
        return {};
    }
    const QSharedPointer<const WorldSurfaceBake> bake = ReadSurfaceBake(worldPath + CENTROID_BAKE_SUFFIX);
    return bake.isNull() == false && bake->Mode == WorldSurfaceBakeMode::Centroid
               ? bake
               : QSharedPointer<const WorldSurfaceBake>{};
}

#if !defined(Q_OS_WASM)
struct WorldSurfaceBakeState::WorkerTiming final
{
    QAtomicInteger<uint64> StartedTicks{0};
    QAtomicInteger<uint64> FinishedTicks{0};
};
#endif

WorldSurfaceBakeState::WorldSurfaceBakeState() noexcept
{
#if !defined(Q_OS_WASM)
    if (qEnvironmentVariableIntValue("LUDUS_EXPERIMENTAL_BOUNCE_ONLY_BAKE") == 1)
    {
        mMode = WorldSurfaceBakeMode::BounceOnlyCorners;
    }
    else if (qEnvironmentVariableIntValue("LUDUS_EXPERIMENTAL_CORNER_BAKE") == 1)
    {
        mMode = WorldSurfaceBakeMode::Corners;
    }
#endif
}
WorldSurfaceBakeState::~WorldSurfaceBakeState() noexcept
{
#if !defined(Q_OS_WASM)
    mBakeJob.cancel();
#endif
}

void WorldSurfaceBakeState::SetWorldPath(const QString& path)
{
    if (mWorldPath != path)
    {
        mWorldPath = path;
        readSavedBake();
    }
}

void WorldSurfaceBakeState::SetMode(WorldSurfaceBakeMode mode)
{
    if (mMode != mode)
    {
        mReady = GetReady();
        supersedeBakeJob();
        mFailure.clear();
        mMode = mode;
        readSavedBake();
    }
}

void WorldSurfaceBakeState::readSavedBake()
{
    const QString suffix = mMode == WorldSurfaceBakeMode::BounceOnlyCorners ? QStringLiteral(".ludus-lighting-bounce")
                           : mMode == WorldSurfaceBakeMode::Corners         ? QStringLiteral(".ludus-lighting-corners")
                                                                            : QString(CENTROID_BAKE_SUFFIX);
    mPath = mWorldPath.isEmpty() == true ? QString{} : mWorldPath + suffix;
    mSaved = ReadSurfaceBake(mPath);
    if (mSaved.isNull() == false && mSaved->Mode != mMode)
    {
        mSaved.clear();
    }
}

void WorldSurfaceBakeState::SetScene(const RenderScene& scene)
{
    mProbeGrid = scene.ProbeGrid;
    const QByteArray key = HasBakeInputs(scene) == true ? preview_lighting::MakeKey(scene) : QByteArray{};
    if (key.isEmpty() == true || key != mLightingKey)
    {
        invalidateBake();
        mLightingKey = key;
    }
}

void WorldSurfaceBakeState::SetProbeGrid(const renderer::GiProbeGrid& grid) noexcept
{
    mProbeGrid = grid;
    invalidateBake();
    mLightingKey.clear();
}

QSharedPointer<const WorldSurfaceBake> WorldSurfaceBakeState::GetReady() const
{
    if (mReady.isNull() == false && mReady->Mode == mMode)
    {
        return mReady;
    }
    if (mSaved.isNull() == false && mSaved->LightingKey == mLightingKey &&
        (mSaved->ProbeAtlas.Pixels.isEmpty() == true || HasMatchingProbeAtlas(*mSaved, mProbeGrid) == true))
    {
        return mSaved;
    }
    return mReady;
}

QString WorldSurfaceBakeState::GetFailure() const
{
    return mFailure;
}

WorldProbeBakeStatus WorldSurfaceBakeState::GetProbeStatus(const RenderScene& scene) const
{
    if (scene.ProbeGrid.Counts[0] == 0)
    {
        return WorldProbeBakeStatus::Disabled;
    }
    const WorldProbeBakeStatus inputs = GetBakeInputStatus(scene);
    if (inputs != WorldProbeBakeStatus::Queued)
    {
        return inputs;
    }
    if (mFailure.isEmpty() == false)
    {
        return WorldProbeBakeStatus::Failed;
    }
    const QSharedPointer<const WorldSurfaceBake> ready = GetReady();
    if (ready.isNull() == false && ready->Mode == mMode && ready->LightingKey == mLightingKey &&
        HasMatchingProbeAtlas(*ready, scene.ProbeGrid) == true)
    {
        return WorldProbeBakeStatus::Ready;
    }
#if !defined(Q_OS_WASM)
    if (mBakeJobState == BakeJobState::Current && GetActiveTiming().StartedTicks != 0)
    {
        return WorldProbeBakeStatus::Baking;
    }
#endif
    return WorldProbeBakeStatus::Queued;
}

// Thanks to Francesco Cifariello Ciardi, Lasse Jon Fuglsang Pedersen and John Parsaie,
// “Probe-based Lighting, Strand-based Hair System, and Physical Hair Shading in Unity’s ‘Enemies’”,
// SIGGRAPH 2022, slides 33–53, https://advances.realtimerendering.com/s2022/index.html.
// Surface invalid probes to the author. Moving or filling them automatically can leak light across walls.
QString WorldSurfaceBakeState::DescribeRejectedProbes(const RenderScene& scene) const
{
    if (GetProbeStatus(scene) != WorldProbeBakeStatus::Ready)
    {
        return {};
    }
    const QSharedPointer<const WorldSurfaceBake> ready = GetReady();
    const WorldProbeAtlas& atlas = ready->ProbeAtlas;
    const renderer::StaticGiProbeAtlas view
    {
        .Grid = scene.ProbeGrid,
        .Width = atlas.Width,
        .Height = atlas.Height,
        .IrradianceScale = atlas.IrradianceScale,
        .Pixels = {reinterpret_cast<const uint8*>(atlas.Pixels.constData()), static_cast<usize>(atlas.Pixels.size())},
    };
    renderer::StaticGiProbeCounts counts;
    if (view.TryGetProbeCounts(counts) == false || counts.Rejected == 0)
    {
        return {};
    }
    const QString problem =
        counts.Rejected == counts.Total
            ? QStringLiteral("All %1 probes are too close to geometry. Receivers get no baked bounce.")
                  .arg(counts.Total)
            : QStringLiteral("%1 of %2 probes are too close to geometry.").arg(counts.Rejected).arg(counts.Total);
    return problem + QStringLiteral(" Move the volume or adjust Probe spacing to keep probes clear of surfaces.");
}

bool WorldSurfaceBakeState::RetryProbeBake(const RenderScene& scene)
{
    if (GetProbeStatus(scene) != WorldProbeBakeStatus::Failed)
    {
        return false;
    }
    mFailure.clear();
    return true;
}

WorldBakeTiming WorldSurfaceBakeState::GetActiveTiming() const noexcept
{
#if !defined(Q_OS_WASM)
    if (mWorkerTiming.isNull() == false)
    {
        WorldBakeTiming timing = mActiveTiming;
        timing.FinishedTicks = mWorkerTiming->FinishedTicks.loadAcquire();
        timing.StartedTicks = mWorkerTiming->StartedTicks.loadAcquire();
        return timing;
    }
#endif
    return {};
}

WorldBakeTiming WorldSurfaceBakeState::GetFinishedTiming() const noexcept
{
#if !defined(Q_OS_WASM)
    return mFinishedTiming;
#else
    return {};
#endif
}

uint64 WorldSurfaceBakeState::GetCancellationCount() const noexcept
{
#if !defined(Q_OS_WASM)
    return mCancellationCount;
#else
    return 0;
#endif
}

void WorldSurfaceBakeState::invalidateBake() noexcept
{
    supersedeBakeJob();
    mReady.clear();
    mFailure.clear();
}

void WorldSurfaceBakeState::supersedeBakeJob() noexcept
{
#if !defined(Q_OS_WASM)
    if (mBakeJobState == BakeJobState::Current)
    {
        mBakeJobState = BakeJobState::Superseded;
        mActiveTiming.CancelledTicks = time::NowTicks();
        ++mCancellationCount;
        mBakeJob.cancel();
    }
#endif
}

void WorldSurfaceBakeState::Poll(const RenderScene& scene, uint64 worldRevision)
{
#if !defined(Q_OS_WASM)
    if (mBakeJobState != BakeJobState::Idle)
    {
        if (mBakeJob.isFinished() == false)
        {
            return;
        }
        if (mBakeJobState == BakeJobState::Current)
        {
            const BakeResult completed = mBakeJob.result();
            mLightingKey = completed.LightingKey;
            if (completed.Bake.isNull() == false)
            {
                mReady = completed.Bake;
            }
            mFailure = completed.Failure;
            if (mFailure.isEmpty() == false)
            {
                mFailure += mReady.isNull() == true ? QStringLiteral(" Using realtime lighting.")
                                                    : QStringLiteral(" Keeping the previous bake.");
            }
        }
        mFinishedTiming = GetActiveTiming();
        mWorkerTiming.clear();
        mBakeJob = {};
        mBakeJobState = BakeJobState::Idle;
    }
    const bool hasProbeGrid = scene.ProbeGrid.Counts[0] != 0;
    const QSharedPointer<const WorldSurfaceBake> ready = GetReady();
    if (HasBakeInputs(scene) == false || mFailure.isEmpty() == false ||
        (ready.isNull() == false && ready->Mode == mMode &&
         (hasProbeGrid == false || ready->ProbeAtlas.Pixels.isEmpty() == false)))
    {
        return;
    }
    // The worker owns the frozen extraction through hashing, tracing and encoding. Edits only
    // cancel this request. Poll starts the latest one once the old job has finished releasing its inputs.
    mBakeJobState = BakeJobState::Current;
    mActiveTiming = { .WorldRevision = worldRevision, .QueuedTicks = time::NowTicks() };
    mWorkerTiming = QSharedPointer<WorkerTiming>::create();
    mBakeJob = QtConcurrent::run([scene, key = mLightingKey, saved = mSaved, timing = mWorkerTiming, mode = mMode](
                                     QPromise<BakeResult>& inoutPromise) {
        timing->StartedTicks.storeRelease(time::NowTicks());
        const QScopeGuard recordFinish([&timing]() { timing->FinishedTicks.storeRelease(time::NowTicks()); });
        BakeResult result = bakeScene(scene, key, saved, mode, inoutPromise);
        if (inoutPromise.isCanceled() == false)
        {
            static_cast<void>(inoutPromise.addResult(foundation::Move(result)));
        }
    });
#else
    static_cast<void>(scene);
    static_cast<void>(worldRevision);
#endif
}

#if !defined(Q_OS_WASM)
WorldSurfaceBakeState::BakeResult WorldSurfaceBakeState::bakeScene(const RenderScene& scene,
                                                                   QByteArray key,
                                                                   const QSharedPointer<const WorldSurfaceBake>& saved,
                                                                   WorldSurfaceBakeMode mode,
                                                                   const QPromise<BakeResult>& promise)
{
    if (key.isEmpty() == true)
    {
        key = preview_lighting::MakeKey(scene);
    }
    if (promise.isCanceled() == true)
    {
        return {};
    }
    const bool hasProbeGrid = scene.ProbeGrid.Counts[0] != 0;
    if (saved.isNull() == false && saved->LightingKey == key &&
        (hasProbeGrid == true ? HasMatchingProbeAtlas(*saved, scene.ProbeGrid) : saved->ProbeAtlas.Pixels.isEmpty()))
    {
        return {key, {}, {}};
    }
    const auto makeFailure = [&key, mode](const QString& reason, rhi::RasterStatus status) -> BakeResult {
        const QString action =
            mode == WorldSurfaceBakeMode::BounceOnlyCorners
                ? QStringLiteral("Restart the Editor with LUDUS_EXPERIMENTAL_BOUNCE_ONLY_BAKE unset.")
            : mode == WorldSurfaceBakeMode::Corners
                ? QStringLiteral("Restart the Editor with LUDUS_EXPERIMENTAL_CORNER_BAKE unset to use centroid charts.")
                : QStringLiteral("Simplify the World geometry or clear the bake option in Properties.");
        return {key,
                {},
                QStringLiteral("Always-on bake failed. %1 (status %2). %3")
                    .arg(reason)
                    .arg(static_cast<uint32>(status))
                    .arg(action)};
    };
    QElapsedTimer timer;
    timer.start();
    preview_lighting::Inputs inputs;
    const rhi::RasterStatus prepared =
        preview_lighting::BuildInputs(scene, key, inputs, preview_lighting::InputsTarget::Surfaces);
    if (prepared != rhi::RasterStatus::Ready)
    {
        return makeFailure(QStringLiteral("The bake could not read the current World geometry"), prepared);
    }
    threading::JobSystem jobs;
    if (jobs.Initialize({ .WorkerCount = STATIC_LIGHTING_WORKER_COUNT }) != threading::JobStatus::Ok)
    {
        return makeFailure(QStringLiteral("The bake could not start its background workers"),
                           rhi::RasterStatus::Failed);
    }
    renderer::StaticLightingBakeDescription description;
    description.SceneRevision = inputs.SceneRevision;
    description.DependencyRevision = inputs.DependencyRevision;
    description.ProbeGrid = scene.ProbeGrid;
    description.ShouldSampleChartCorners = mode != WorldSurfaceBakeMode::Centroid;
    description.ShouldKeepAnalyticDirectLive = mode == WorldSurfaceBakeMode::BounceOnlyCorners;
    description.Surfaces = {inputs.Surfaces.GetData(), inputs.Surfaces.GetSize()};
    description.AnalyticLightIds = {scene.AlwaysOnLightIds.constData(),
                                    static_cast<usize>(scene.AlwaysOnLightIds.size())};
    StaticLightingJob job(scene, description);
    rhi::RasterStatus status = job.Start(jobs);
    while (status == rhi::RasterStatus::Pending)
    {
        if (promise.isCanceled() == true)
        {
            job.RequestInterruption();
            return {};
        }
        QThread::msleep(1);
        status = job.Poll();
    }
    if (status != rhi::RasterStatus::Ready)
    {
        return makeFailure(QStringLiteral("The static lighting solver could not bake this World"), status);
    }
    if (promise.isCanceled() == true)
    {
        return {};
    }
    const UniquePtr<renderer::StaticLightingBake> completed = job.TakeBake();
    const QSharedPointer<WorldSurfaceBake> bake = QSharedPointer<WorldSurfaceBake>::create();
    bake->LightingKey = key;
    bake->Mode = mode;
    if (hasProbeGrid == true)
    {
        renderer::StaticGiProbeAtlas source;
        const rhi::RasterStatus atlasStatus = completed->GetProbeAtlas(source);
        if (atlasStatus != rhi::RasterStatus::Ready)
        {
            return makeFailure(QStringLiteral("The bake could not produce a probe atlas"), atlasStatus);
        }
        bake->ProbeAtlas.Pixels = QByteArray(reinterpret_cast<const char*>(source.Pixels.GetDataOrNull()),
                                             static_cast<qsizetype>(source.Pixels.GetSize()));
        bake->ProbeAtlas.IrradianceScale = source.IrradianceScale;
        bake->ProbeAtlas.Width = source.Width;
        bake->ProbeAtlas.Height = source.Height;
    }
    bake->Charts.reserve(scene.Objects.size());
    for (qsizetype index = 0; index < scene.Objects.size(); ++index)
    {
        renderer::StaticLightingChart source;
        if (completed->GetChart(static_cast<usize>(index), source) != rhi::RasterStatus::Ready)
        {
            return makeFailure(QStringLiteral("The bake could not read a surface chart"), rhi::RasterStatus::Failed);
        }
        WorldSurfaceChart chart;
        chart.Width = source.Width;
        chart.Height = source.Height;
        chart.Scale = source.Scale;
        chart.Format = source.Format;
        if (IsChartValid(chart) == false)
        {
            return makeFailure(QStringLiteral("The bake returned an invalid surface chart"),
                               rhi::RasterStatus::InvalidDescription);
        }
        chart.Pixels = QByteArray(reinterpret_cast<const char*>(source.Pixels.GetDataOrNull()),
                                  static_cast<qsizetype>(source.Pixels.GetSize()));
        bake->Charts.append(chart);
    }
    bake->BuildNanoseconds = timer.nsecsElapsed();
    return {key, bake, {}};
}
#endif

bool WorldSurfaceBakeState::Save()
{
    if (mReady.isNull() == true || mReady == mSaved || mPath.isEmpty() == true || mReady->Mode != mMode)
    {
        return true;
    }
    QSaveFile file(mPath);
    if (QFileInfo(mPath).isSymLink() == true || file.open(QIODevice::WriteOnly) == false)
    {
        return false;
    }
    QDataStream stream(&file);
    ConfigureStream(stream);
    // Thanks to Colin Barré-Brisebois, A Certain Slant of Light: Past, Present and Future Challenges
    // of Global Illumination in Games, SIGGRAPH 2017, slide 25, for identifying repeat precompute as an authoring cost.
    // https://colinbarrebrisebois.com/wp-content/uploads/2022/06/siggraph2017-acertainslantoflight.pdf
    // Retain the exact probe payload with its charts so reopening can reuse the whole bake.
    const WorldProbeAtlas& atlas = mReady->ProbeAtlas;
    const bool hasProbeAtlas = atlas.Pixels.isEmpty() == false;
    uint32 version = hasProbeAtlas == true ? BAKE_WITH_PROBES_VERSION : CHARTS_ONLY_VERSION;
    if (mReady->Mode == WorldSurfaceBakeMode::BounceOnlyCorners)
    {
        version = hasProbeAtlas == true ? BOUNCE_ONLY_CHARTS_WITH_PROBES_VERSION : BOUNCE_ONLY_CHARTS_VERSION;
    }
    else if (mReady->Mode == WorldSurfaceBakeMode::Corners)
    {
        version = hasProbeAtlas == true ? CORNER_CHARTS_WITH_PROBES_VERSION : CORNER_CHARTS_VERSION;
    }
    stream << BAKE_MAGIC << version << static_cast<uint32>(mReady->Charts.size());
    if (stream.writeRawData(mReady->LightingKey.constData(), mReady->LightingKey.size()) != mReady->LightingKey.size())
    {
        return false;
    }
    for (const WorldSurfaceChart& chart : mReady->Charts)
    {
        stream << chart.Width << chart.Height << chart.Scale.X << chart.Scale.Y << chart.Scale.Z;
        if (chart.Pixels.size() > MAX_BAKE_FILE_BYTES - file.pos() ||
            stream.writeRawData(chart.Pixels.constData(), chart.Pixels.size()) != chart.Pixels.size())
        {
            return false;
        }
    }
    if (hasProbeAtlas == true)
    {
        stream << atlas.Width << atlas.Height << atlas.IrradianceScale;
        if (atlas.Pixels.size() > MAX_BAKE_FILE_BYTES - file.pos() ||
            stream.writeRawData(atlas.Pixels.constData(), atlas.Pixels.size()) != atlas.Pixels.size())
        {
            return false;
        }
    }
    if (stream.status() != QDataStream::Ok || file.commit() == false)
    {
        return false;
    }
    mSaved = mReady;
    return true;
}
} // namespace ludus::editor
