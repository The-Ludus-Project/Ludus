#include "../../../modules/graphics/renderer/shaders/probe_volume_layout.h"

#include "internal/builtin_world.h"
#include "internal/preview_lighting.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/static_lighting_job.h"
#include "internal/world_document.h"
#include "internal/world_probe_volume.h"
#include "internal/world_surface_bake.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/static_lighting.hpp>

#include <QDebug>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QList>
#include <QObject>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
namespace format = ludus::content::scene_format;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

constexpr int32 DEADLINE_MILLISECONDS = 120000;
constexpr int32 VIEW_WIDTH = 320;
constexpr int32 VIEW_HEIGHT = 240;
constexpr uint64 TICKS_PER_MILLISECOND = 1000000;
constexpr int32 WARM_REPLAYS = 5;
constexpr int32 COLD_REPLAYS = 3;
constexpr int32 SUPERSESSION_REPLAYS = 3;
constexpr float32 ORBIT_DELTA = .04F;
constexpr int32 ROOM_COPIES_PER_SIDE = 4;
constexpr float64 ROOM_SPACING_METRES = 4;
constexpr int32 LARGE_GRID_XZ = 12;
constexpr int32 LARGE_GRID_Y = 6;
constexpr float64 LARGE_GRID_SPACING_METRES = 1.2;
constexpr uint32 DRAFT_CHART_SAMPLES = 16;
constexpr uint32 REFERENCE_CHART_SAMPLES = 4096;
constexpr uint32 REFERENCE_SEEDS = 8;
constexpr float32 MAXIMUM_ABSOLUTE_ERROR = .03F;
constexpr float32 MAXIMUM_RELATIVE_ERROR = .15F;
constexpr float64 REALTIME_BUDGET_MILLISECONDS = 150;
constexpr float64 USEFUL_BUDGET_MILLISECONDS = 1500;
constexpr float64 FINAL_BUDGET_MILLISECONDS = 3000;

struct FieldEdit final
{
    const char* Name;
    const char* Entity;
    const char* Component;
    const char* Property;
    QJsonValue Value;
};

const FieldEdit INSERT_BLOCKER{"geometry", "bounce-blocker", "renderable", "visible", true};
const FieldEdit CHANGE_MATERIAL{"material", "bounce-panel", "renderable", "r", .55};
const FieldEdit CHANGE_LIGHT{"light", "always-on", "light", "intensity", 3};
const FieldEdit CHANGE_GRID{"probe-grid", "probe-volume", "giProbeVolume", "spacing", 1.1};
const FieldEdit SUPERSEDE_LIGHT{"superseding-light", "always-on", "light", "intensity", 4};

QJsonObject MakeLargerWorld(QJsonObject world)
{
    QJsonArray entities = world.value(QStringLiteral("entities")).toArray();
    const QJsonArray originals = entities;
    for (int32 z = 0; z < ROOM_COPIES_PER_SIDE; ++z)
    {
        for (int32 x = 0; x < ROOM_COPIES_PER_SIDE; ++x)
        {
            if (x == 0 && z == 0)
            {
                continue;
            }
            for (const QJsonValue entity : originals)
            {
                QJsonObject copy = entity.toObject();
                QJsonObject components = copy.value(QStringLiteral("components")).toObject();
                if (components.contains(QStringLiteral("renderable")) == false ||
                    components.contains(QStringLiteral("giProbeReceiver")) == true ||
                    components.value(QStringLiteral("renderable"))
                            .toObject()
                            .value(QStringLiteral("visible"))
                            .toBool() == false)
                {
                    continue;
                }
                QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
                transform.insert(QStringLiteral("x"),
                                 transform.value(QStringLiteral("x")).toDouble() + x * ROOM_SPACING_METRES);
                transform.insert(QStringLiteral("z"),
                                 transform.value(QStringLiteral("z")).toDouble() + z * ROOM_SPACING_METRES);
                components.insert(QStringLiteral("transform"), transform);
                const QString suffix = QStringLiteral("-%1-%2").arg(x).arg(z);
                copy.insert(QStringLiteral("id"), copy.value(QStringLiteral("id")).toString() + suffix);
                copy.insert(QStringLiteral("name"), copy.value(QStringLiteral("name")).toString() + suffix);
                copy.insert(QStringLiteral("components"), components);
                entities.append(copy);
            }
        }
    }
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities.at(index).toObject();
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        if (components.contains(QStringLiteral("giProbeVolume")) == false)
        {
            continue;
        }
        QJsonObject grid = components.value(QStringLiteral("giProbeVolume")).toObject();
        grid.insert(QStringLiteral("countX"), LARGE_GRID_XZ);
        grid.insert(QStringLiteral("countY"), LARGE_GRID_Y);
        grid.insert(QStringLiteral("countZ"), LARGE_GRID_XZ);
        grid.insert(QStringLiteral("spacing"), LARGE_GRID_SPACING_METRES);
        components.insert(QStringLiteral("giProbeVolume"), grid);
        entity.insert(QStringLiteral("components"), components);
        entities[index] = entity;
        break;
    }
    world.insert(QStringLiteral("entities"), entities);
    return world;
}

struct WorldFixture final
{
    explicit WorldFixture(bool isLarge)
    {
        REQUIRE(Directory.isValid() == true);
        QFile file(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/lighting-room/authoring/lighting.world.json"));
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        const QByteArray bytes = file.readAll();
        QByteArray schema;
        REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, Error) == true);
        REQUIRE(Document.LoadSchema(schema, Error) == true);
        const bool isLoaded = Document.Load(
            isLarge == true ? QJsonDocument(MakeLargerWorld(QJsonDocument::fromJson(bytes).object())).toJson() : bytes,
            Error);
        INFO(Error.toStdString());
        REQUIRE(isLoaded == true);
    }

    uint64 Commit(const FieldEdit& edit)
    {
        const QString identity = QString::fromLatin1(edit.Entity);
        const QString component = QString::fromLatin1(edit.Component);
        const QJsonObject entity = Document.Entity(identity);
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        QJsonObject properties = components.value(component).toObject();
        properties.insert(QString::fromLatin1(edit.Property), edit.Value);
        components.insert(component, properties);
        REQUIRE(Document.Edit(identity, components, entity.value(QStringLiteral("name")).toString(), Error) == true);
        return time::NowTicks();
    }

    RenderScene Extract()
    {
        RenderScene scene;
        const bool isLoaded = RenderScene::Load(Directory.path(), Document, scene, Error);
        INFO(Error.toStdString());
        REQUIRE(isLoaded == true);
        scene.HasStartView = true;
        scene.StartView.EyeWorld = {3, 3, 6};
        scene.StartView.TargetWorld = {0, .5, 0};
        scene.StartView.UpWorld = {0, 1, 0};
        scene.StartView.VerticalFov = .8F;
        return scene;
    }

    QTemporaryDir Directory;
    WorldDocument Document;
    QString Error;
};

float64 MeasureMilliseconds(uint64 begin, uint64 end)
{
    return end >= begin && begin != 0 ? static_cast<float64>(end - begin) / TICKS_PER_MILLISECOND : -1;
}

struct EditTiming final
{
    const char* Name = "";
    uint64 Revision = 0;
    uint64 Committed = 0;
    uint64 Realtime = 0;
    uint64 Baked = 0;
    uint64 BakedSubmitted = 0;
    uint64 ObsoleteBakeFrames = 0;
    uint64 CancellationsAtCommit = 0;
    uint64 FramesAtCommit = 0;
    QByteArray BakeKey;
    WorldBakeTiming Worker;
};

class Replay final
{
public:
    Replay()
    {
        mPreview.SetShading(PreviewShading::Lit);
        mPreview.SetStatisticsVisible(true);
        mViewport.resize(VIEW_WIDTH, VIEW_HEIGHT);
        mViewport.show();
        QObject::connect(&mPreview, &RenderPreview::Failed, &mViewport, [this](const QString& failure) {
            mFailure = failure;
        });
        QObject::connect(&mViewport, &PreviewViewport::ImagePresented, &mViewport, [this](uint64 ticks) {
            const WorldLightingFrame frame = mViewport.GetPresentedWorldLightingFrame();
            if (frame.CameraRevision == mExpectedCameraRevision && frame.WorldRevision == mTiming.Revision &&
                mFirstCameraFrame == 0)
            {
                mFirstCameraFrame = ticks;
            }
            if (frame.WorldRevision == mTiming.Revision && mTiming.Revision != 0)
            {
                if (frame.BakeKey.isEmpty() == true)
                {
                    if (mTiming.Realtime == 0)
                    {
                        mTiming.Realtime = ticks;
                    }
                }
                else if (frame.BakeKey == mTiming.BakeKey)
                {
                    if (mTiming.Baked == 0)
                    {
                        mTiming.Baked = ticks;
                        mTiming.BakedSubmitted = frame.SubmittedTicks;
                    }
                }
                else
                {
                    ++mTiming.ObsoleteBakeFrames;
                }
            }
            else if (mTiming.Revision != 0 && frame.BakeKey.isEmpty() == false)
            {
                ++mTiming.ObsoleteBakeFrames;
            }
        });
    }

    void Accept(const RenderScene& scene, const char* name, uint64 committed)
    {
        EditTiming timing;
        timing.Name = name;
        timing.Committed = committed;
        timing.BakeKey = preview_lighting::MakeKey(scene);
        timing.CancellationsAtCommit = mPreview.GetSurfaceBakeState().GetCancellationCount();
        timing.FramesAtCommit = mViewport.PresentedFrames();
        REQUIRE(mPreview.SetScene(scene) == true);
        timing.Revision = mPreview.GetWorldRevision();
        mTiming = timing;
        if (mPreview.Running() == false)
        {
            REQUIRE(mPreview.Start() == true);
        }
    }

    void AcceptProbeGrid(const QJsonObject& before, const WorldDocument& document, uint64 committed)
    {
        RenderScene scene = mPreview.Scene();
        REQUIRE(TryReadStandaloneProbeEdit(before, document.Draft(), document, scene, scene.ProbeGrid) == true);
        // An isolated probe edit keeps the geometry identity and goes through SetProbeGrid.
        Accept(scene, CHANGE_GRID.Name, committed);
    }

    void WaitForBake()
    {
        const bool isResolved = QTest::qWaitFor(
            [this]() {
                return mTiming.Baked != 0 || mFailure.isEmpty() == false ||
                       mPreview.GetSurfaceBakeFailure().isEmpty() == false;
            },
            DEADLINE_MILLISECONDS);
        INFO(mPreview.Status().toStdString());
        INFO(mFailure.toStdString());
        INFO(mPreview.GetSurfaceBakeFailure().toStdString());
        REQUIRE(isResolved == true);
        REQUIRE(mTiming.Baked != 0);
        mTiming.Worker = mPreview.GetSurfaceBakeState().GetFinishedTiming();
        CHECK(mTiming.Worker.WorldRevision == mTiming.Revision);
        CHECK(mTiming.Worker.CancelledTicks == 0);
        CHECK(mTiming.Committed <= mTiming.Worker.QueuedTicks);
        CHECK(mTiming.Worker.QueuedTicks <= mTiming.Worker.StartedTicks);
        CHECK(mTiming.Worker.StartedTicks <= mTiming.Worker.FinishedTicks);
        CHECK(mTiming.Worker.FinishedTicks <= mTiming.BakedSubmitted);
        CHECK(mTiming.BakedSubmitted <= mTiming.Baked);
        CHECK(mTiming.ObsoleteBakeFrames == 0);
        const QSharedPointer<const WorldSurfaceBake> bake = mPreview.GetSurfaceBake();
        REQUIRE(bake.isNull() == false);
        CHECK(bake->LightingKey == mTiming.BakeKey);
    }

    [[nodiscard]] bool WaitForActiveBake()
    {
        return QTest::qWaitFor(
            [this]() {
                const WorldBakeTiming active = mPreview.GetSurfaceBakeState().GetActiveTiming();
                return active.WorldRevision == mTiming.Revision && active.StartedTicks != 0 &&
                       active.FinishedTicks == 0;
            },
            DEADLINE_MILLISECONDS);
    }

    void CheckDrawableWhilePending()
    {
        const WorldLightingFrame retained = mViewport.GetPresentedWorldLightingFrame();
        CHECK(retained.WorldRevision != 0);
        CHECK(mViewport.PresentedFrames() >= mTiming.FramesAtCommit);
        REQUIRE(mPreview.GetSurfaceBake().isNull() == true);
    }

    void MeasureOrbit(const char* condition)
    {
        REQUIRE(mPreview.GoToStartView() == true);
        const WorldBakeTiming worker = GetBakeState().GetActiveTiming();
        mFirstCameraFrame = 0;
        const uint64 input = time::NowTicks();
        mPreview.Orbit(ORBIT_DELTA, 0);
        mExpectedCameraRevision = mPreview.GetCameraRevision();
        REQUIRE(QTest::qWaitFor([this]() { return mFirstCameraFrame != 0; }, DEADLINE_MILLISECONDS) == true);
        qInfo().noquote() << "world-bake orbit" << condition << "revision" << mTiming.Revision
                          << "worker_revision_at_input" << worker.WorldRevision << "matching_frame_ms"
                          << MeasureMilliseconds(input, mFirstCameraFrame) << "editor_cpu_frame_ms"
                          << mPreview.GetStatistics().CpuMilliseconds.GetLatest();
        mExpectedCameraRevision = 0;
        REQUIRE(mPreview.GoToStartView() == true);
    }

    void Report(const char* scene, const char* condition) const
    {
        const float64 realtime = MeasureMilliseconds(mTiming.Committed, mTiming.Realtime);
        const float64 baked = MeasureMilliseconds(mTiming.Committed, mTiming.Baked);
        qInfo().noquote()
            << QStringLiteral("world-bake %1 %2 %3 revision=%4 queued_ms=%5 started_ms=%6 worker_done_ms=%7 "
                              "realtime_ms=%8 baked_ms=%9 worker_to_baked_submit_ms=%10 submit_to_present_ms=%11 "
                              "cancellations=%12 realtime_budget_miss=%13 final_budget_miss=%14")
                   .arg(QString::fromLatin1(scene), QString::fromLatin1(condition), QString::fromLatin1(mTiming.Name))
                   .arg(mTiming.Revision)
                   .arg(MeasureMilliseconds(mTiming.Committed, mTiming.Worker.QueuedTicks), 0, 'f', 2)
                   .arg(MeasureMilliseconds(mTiming.Committed, mTiming.Worker.StartedTicks), 0, 'f', 2)
                   .arg(MeasureMilliseconds(mTiming.Committed, mTiming.Worker.FinishedTicks), 0, 'f', 2)
                   .arg(realtime, 0, 'f', 2)
                   .arg(baked, 0, 'f', 2)
                   .arg(MeasureMilliseconds(mTiming.Worker.FinishedTicks, mTiming.BakedSubmitted), 0, 'f', 2)
                   .arg(MeasureMilliseconds(mTiming.BakedSubmitted, mTiming.Baked), 0, 'f', 2)
                   .arg(mPreview.GetSurfaceBakeState().GetCancellationCount() - mTiming.CancellationsAtCommit)
                   .arg(realtime < 0 || realtime > REALTIME_BUDGET_MILLISECONDS)
                   .arg(baked < 0 || baked > FINAL_BUDGET_MILLISECONDS);
    }

    [[nodiscard]] const EditTiming& GetTiming() const noexcept
    {
        return mTiming;
    }

    [[nodiscard]] const WorldSurfaceBakeState& GetBakeState() const noexcept
    {
        return mPreview.GetSurfaceBakeState();
    }

    [[nodiscard]] QSharedPointer<const WorldSurfaceBake> GetBake() const
    {
        return mPreview.GetSurfaceBake();
    }

private:
    RenderPreview mPreview;
    PreviewViewport mViewport{&mPreview};
    EditTiming mTiming;
    QString mFailure;
    uint64 mExpectedCameraRevision = 0;
    uint64 mFirstCameraFrame = 0;
};

void ReportSettings(const char* name, const RenderScene& scene)
{
    const renderer::StaticLightingBakeDescription quality;
    qInfo().noquote() << "world-bake settings" << name << QSysInfo::prettyProductName() << "objects"
                      << scene.Objects.size() << "grid" << scene.ProbeGrid.Counts[0] << scene.ProbeGrid.Counts[1]
                      << scene.ProbeGrid.Counts[2] << "chart_samples" << quality.SamplesPerTriangle << "depth"
                      << quality.MaxDepth << "seed" << quality.Seed << "workers" << STATIC_LIGHTING_WORKER_COUNT
                      << "ranges" << STATIC_LIGHTING_RANGE_COUNT;
}

math::Vector3 DecodeIrradiance(BorrowedView<const uint8> pixels, usize byteOffset, const math::Vector3& scale)
{
    REQUIRE(pixels.IsValid() == true);
    REQUIRE(byteOffset + format::TEXEL_BYTES <= pixels.GetSize());
    constexpr float32 BYTE_SCALE = 255;
    return math::Hadamard(
        {pixels[byteOffset] / BYTE_SCALE, pixels[byteOffset + 1] / BYTE_SCALE, pixels[byteOffset + 2] / BYTE_SCALE},
        scale);
}

BorrowedView<const uint8> BorrowPixels(const QByteArray& bytes)
{
    return {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())};
}

math::Vector3 ReadProbe(BorrowedView<const uint8> pixels, float32 scale, uint32 index)
{
    // Index the +Z irradiance texel of the renderer-owned ambient cube.
    constexpr uint32 POSITIVE_Z_FACE = 4;
    constexpr uint32 ALPHA_CHANNEL = format::TEXEL_BYTES - 1;
    const usize byteOffset = (index * LUDUS_GI_PROBE_TEXELS + POSITIVE_Z_FACE) * format::TEXEL_BYTES;
    REQUIRE(byteOffset + ALPHA_CHANNEL < pixels.GetSize());
    REQUIRE(pixels[byteOffset + ALPHA_CHANNEL] > 0);
    return DecodeIrradiance(pixels, byteOffset, {scale, scale, scale});
}

constexpr usize SIGNAL_COUNT = 4;
using DiffuseSignals = StaticArray<math::Vector3, SIGNAL_COUNT>;
constexpr StaticArray<uint32, SIGNAL_COUNT - 1> PROBE_INDICES{3, 4, 5};

DiffuseSignals ReadSignals(const WorldSurfaceBake& bake, usize receiver)
{
    const WorldSurfaceChart& chart = bake.Charts.at(static_cast<qsizetype>(receiver));
    DiffuseSignals signals;
    signals[0] = DecodeIrradiance(BorrowPixels(chart.Pixels), 0, chart.Scale);
    for (usize index = 0; index < PROBE_INDICES.GetSize(); ++index)
    {
        signals[index + 1] =
            ReadProbe(BorrowPixels(bake.ProbeAtlas.Pixels), bake.ProbeAtlas.IrradianceScale, PROBE_INDICES[index]);
    }
    return signals;
}

struct BakeMeasurement final
{
    DiffuseSignals Signals;
    float64 WorkerMilliseconds = 0;
    usize EncodedBytes = 0;
};

BakeMeasurement MeasureBake(const RenderScene& scene,
                            const preview_lighting::Inputs& inputs,
                            usize receiver,
                            uint32 samples,
                            uint64 seed)
{
    renderer::StaticLightingBakeDescription quality;
    quality.SamplesPerTriangle = samples;
    quality.Seed = seed;
    quality.SceneRevision = inputs.SceneRevision;
    quality.DependencyRevision = inputs.DependencyRevision;
    quality.ProbeGrid = scene.ProbeGrid;
    quality.Surfaces = {inputs.Surfaces.GetData(), inputs.Surfaces.GetSize()};
    quality.AnalyticLightIds = {scene.AlwaysOnLightIds.constData(), static_cast<usize>(scene.AlwaysOnLightIds.size())};
    const uint64 started = time::NowTicks();
    threading::JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = STATIC_LIGHTING_WORKER_COUNT }) == threading::JobStatus::Ok);
    StaticLightingJob job(scene, quality);
    REQUIRE(job.Start(jobs) == rhi::RasterStatus::Pending);
    REQUIRE(job.Wait() == rhi::RasterStatus::Ready);
    const UniquePtr<renderer::StaticLightingBake> bake = job.TakeBake();
    BakeMeasurement measurement;
    measurement.WorkerMilliseconds = MeasureMilliseconds(started, time::NowTicks());
    renderer::StaticGiProbeAtlas atlas;
    REQUIRE(bake->GetProbeAtlas(atlas) == rhi::RasterStatus::Ready);
    measurement.EncodedBytes = atlas.Pixels.GetSize();
    for (usize index = 0; index < scene.Definition->Objects.GetSize(); ++index)
    {
        renderer::StaticLightingChart chart;
        REQUIRE(bake->GetChart(index, chart) == rhi::RasterStatus::Ready);
        measurement.EncodedBytes += chart.Pixels.GetSize();
        if (index == receiver)
        {
            measurement.Signals[0] = DecodeIrradiance(chart.Pixels, 0, chart.Scale);
        }
    }
    for (usize index = 0; index < PROBE_INDICES.GetSize(); ++index)
    {
        measurement.Signals[index + 1] = ReadProbe(atlas.Pixels, atlas.IrradianceScale, PROBE_INDICES[index]);
    }
    return measurement;
}

bool ReportError(const char* stage, const DiffuseSignals& actual, const DiffuseSignals& reference)
{
    constexpr StaticArray<const char*, SIGNAL_COUNT> SIGNAL_NAMES{"bounce-chart", "near-light", "doorway", "outside"};
    bool isUseful = true;
    for (usize i = 0; i < actual.GetSize(); ++i)
    {
        const math::Vector3 difference = actual[i] - reference[i];
        const math::Vector3 limit =
            reference[i] * MAXIMUM_RELATIVE_ERROR +
            math::Vector3{MAXIMUM_ABSOLUTE_ERROR, MAXIMUM_ABSOLUTE_ERROR, MAXIMUM_ABSOLUTE_ERROR};
        isUseful = isUseful == true && math::Abs(difference.X) <= limit.X && math::Abs(difference.Y) <= limit.Y &&
                   math::Abs(difference.Z) <= limit.Z;
        qInfo().noquote() << "world-bake scene-linear irradiance" << stage << SIGNAL_NAMES[i] << "reference"
                          << reference[i].X << reference[i].Y << reference[i].Z << "signed_error" << difference.X
                          << difference.Y << difference.Z;
    }
    return isUseful;
}

struct DiffuseThreshold final
{
    bool IsRealtimeUseful = false;
    bool IsBakeUseful = false;
};

usize FindBounceReceiver(const RenderScene& scene)
{
    for (qsizetype index = 0; index < scene.Objects.size(); ++index)
    {
        if (scene.Objects[index].Name == QStringLiteral("Bounce Receiver"))
        {
            return static_cast<usize>(index);
        }
    }
    FAIL("The authored Lighting Room needs its bounce receiver.");
    return 0;
}

// Thanks to Cohen, Chen, Wallace and Greenberg, “A Progressive Refinement Approach to Fast Radiosity
// Image Generation”, SIGGRAPH '88, §§3 and 5. Use error against a converged result to assess the value
// of the current pending view, with Ludus's own estimator and decoded, scene-linear bake outputs.
// https://www.cs.cmu.edu/afs/cs/academic/class/15462-s13/www/lec_slides/p75-cohen.pdf
DiffuseThreshold CompareDiffuse(const RenderScene& scene, const Replay& replay)
{
    const usize receiver = FindBounceReceiver(scene);
    preview_lighting::Inputs inputs;
    const QByteArray key = preview_lighting::MakeKey(scene);
    REQUIRE(preview_lighting::BuildInputs(scene, key, inputs, preview_lighting::InputsTarget::Surfaces) ==
            rhi::RasterStatus::Ready);
    DiffuseSignals reference{};
    DiffuseSignals firstHalf{};
    DiffuseSignals secondHalf{};
    for (uint32 seed = 1; seed <= REFERENCE_SEEDS; ++seed)
    {
        const DiffuseSignals samples = MeasureBake(scene, inputs, receiver, REFERENCE_CHART_SAMPLES, seed).Signals;
        for (usize i = 0; i < samples.GetSize(); ++i)
        {
            reference[i] = reference[i] + samples[i] / static_cast<float32>(REFERENCE_SEEDS);
            DiffuseSignals& half = seed <= REFERENCE_SEEDS / 2 ? firstHalf : secondHalf;
            half[i] = half[i] + samples[i] / static_cast<float32>(REFERENCE_SEEDS / 2);
        }
    }
    REQUIRE(ReportError("convergence", firstHalf, secondHalf) == true);
    // The directional source is tangent to the chart. Probe integration contains only bounced radiance.
    // The direct-only route contributes zero to these indirect-only signals.
    const DiffuseThreshold threshold =
    {
        .IsRealtimeUseful = ReportError("realtime", {}, reference),
        .IsBakeUseful = ReportError("production", ReadSignals(*replay.GetBake(), receiver), reference),
    };
    const float64 baked = MeasureMilliseconds(replay.GetTiming().Committed, replay.GetTiming().Baked);
    if (threshold.IsBakeUseful == false || baked > USEFUL_BUDGET_MILLISECONDS)
    {
        const renderer::StaticLightingBakeDescription production;
        for (int32 iteration = 0; iteration < WARM_REPLAYS; ++iteration)
        {
            const BakeMeasurement full =
                MeasureBake(scene, inputs, receiver, production.SamplesPerTriangle, production.Seed);
            const BakeMeasurement draft = MeasureBake(scene, inputs, receiver, DRAFT_CHART_SAMPLES, production.Seed);
            const bool isDraftUseful = ReportError("draft", draft.Signals, reference);
            qInfo().noquote() << "world-bake draft" << iteration << "full_worker_ms" << full.WorkerMilliseconds
                              << "draft_worker_ms" << draft.WorkerMilliseconds << "encoded_bytes" << full.EncodedBytes
                              << draft.EncodedBytes << "meets_error_threshold" << isDraftUseful;
        }
    }
    return threshold;
}

void ReportUsefulTime(const EditTiming& edit, const DiffuseThreshold& threshold, const char* condition)
{
    const uint64 usefulTicks = threshold.IsRealtimeUseful == true && edit.Realtime != 0 ? edit.Realtime
                               : threshold.IsBakeUseful == true                         ? edit.Baked
                                                                                        : 0;
    const float64 useful = MeasureMilliseconds(edit.Committed, usefulTicks);
    qInfo().noquote() << "world-bake useful" << condition << "revision" << edit.Revision << "ms" << useful
                      << "budget_miss" << (useful < 0 || useful > USEFUL_BUDGET_MILLISECONDS);
}

void RunWarmEdit(WorldFixture& inoutFixture, Replay& inoutReplay, const FieldEdit& edit, const char* scene)
{
    const uint64 committed = inoutFixture.Commit(edit);
    inoutReplay.Accept(inoutFixture.Extract(), edit.Name, committed);
    inoutReplay.WaitForBake();
    inoutReplay.Report(scene, "warm");
}

TEST_CASE("Lighting Room measures offline full and draft bake heap footprint", "[.world-bake-footprint]")
{
    WorldFixture fixture(false);
    static_cast<void>(fixture.Commit(CHANGE_LIGHT));
    const RenderScene scene = fixture.Extract();
    preview_lighting::Inputs inputs;
    const QByteArray key = preview_lighting::MakeKey(scene);
    REQUIRE(preview_lighting::BuildInputs(scene, key, inputs, preview_lighting::InputsTarget::Surfaces) ==
            rhi::RasterStatus::Ready);
    const renderer::StaticLightingBakeDescription production;
    uint32 samples = production.SamplesPerTriangle;
    SECTION("full")
    {
        samples = production.SamplesPerTriangle;
    }
    SECTION("draft")
    {
        samples = DRAFT_CHART_SAMPLES;
    }
    const BakeMeasurement measurement = MeasureBake(scene, inputs, FindBounceReceiver(scene), samples, production.Seed);
    qInfo().noquote() << "world-bake footprint chart_samples" << samples << "encoded_bytes" << measurement.EncodedBytes;
}

TEST_CASE("Native Lit measures revision-matched whole-World lighting replacements", "[.world-bake-latency]")
{
    REQUIRE(PreviewViewport::CanPresent() == true);
    const bool isLarge = GENERATE(false, true);
    const char* name = isLarge == true ? "larger-world" : "lighting-room";
    CAPTURE(name);
    WorldFixture fixture(isLarge);
    RenderScene scene = fixture.Extract();
    ReportSettings(name, scene);
    QList<EditTiming> coldTimings;
    for (int32 iteration = 0; iteration < COLD_REPLAYS; ++iteration)
    {
        WorldFixture cold(isLarge);
        Replay replay;
        const uint64 committed = cold.Commit(CHANGE_LIGHT);
        replay.Accept(cold.Extract(), CHANGE_LIGHT.Name, committed);
        replay.WaitForBake();
        replay.Report(name, "cold");
        coldTimings.append(replay.GetTiming());
    }
    DiffuseThreshold diffuseThreshold;
    Replay replay;
    replay.Accept(scene, "initial", time::NowTicks());
    replay.WaitForBake();
    for (int32 iteration = 0; iteration < WARM_REPLAYS; ++iteration)
    {
        const uint64 committed = fixture.Commit(CHANGE_LIGHT);
        replay.Accept(fixture.Extract(), CHANGE_LIGHT.Name, committed);
        replay.WaitForBake();
        replay.Report(name, "warm");
        if (isLarge == false)
        {
            if (iteration == 0)
            {
                diffuseThreshold = CompareDiffuse(fixture.Extract(), replay);
                for (const EditTiming& cold : coldTimings)
                {
                    REQUIRE(cold.BakeKey == replay.GetTiming().BakeKey);
                    ReportUsefulTime(cold, diffuseThreshold, "cold");
                }
            }
            ReportUsefulTime(replay.GetTiming(), diffuseThreshold, "warm");
        }
        REQUIRE(fixture.Document.Undo() == true);
        const uint64 undone = time::NowTicks();
        replay.Accept(fixture.Extract(), "undo-light", undone);
        replay.WaitForBake();
    }
    RunWarmEdit(fixture, replay, INSERT_BLOCKER, name);
    RunWarmEdit(fixture, replay, CHANGE_MATERIAL, name);
    const QJsonObject beforeGrid = fixture.Document.Draft();
    const uint64 gridCommitted = fixture.Commit(CHANGE_GRID);
    replay.AcceptProbeGrid(beforeGrid, fixture.Document, gridCommitted);
    if (isLarge == true)
    {
        for (int32 iteration = 0; iteration < WARM_REPLAYS; ++iteration)
        {
            REQUIRE(replay.WaitForActiveBake() == true);
            replay.CheckDrawableWhilePending();
            replay.MeasureOrbit("worker-active");
            replay.WaitForBake();
            CHECK(replay.GetTiming().Realtime > 0);
            CHECK(replay.GetTiming().Realtime < replay.GetTiming().Worker.FinishedTicks);
            replay.Report(name, "warm");
            replay.MeasureOrbit("no-worker");
            if (iteration + 1 < WARM_REPLAYS)
            {
                const QJsonObject editedGrid = fixture.Document.Draft();
                REQUIRE(fixture.Document.Undo() == true);
                replay.AcceptProbeGrid(editedGrid, fixture.Document, time::NowTicks());
                replay.WaitForBake();
                const uint64 repeatedGrid = fixture.Commit(CHANGE_GRID);
                replay.AcceptProbeGrid(beforeGrid, fixture.Document, repeatedGrid);
            }
        }
    }
    else
    {
        replay.WaitForBake();
        replay.Report(name, "warm");
    }
    for (int32 iteration = 0; isLarge == true && iteration < SUPERSESSION_REPLAYS; ++iteration)
    {
        const uint64 committed = fixture.Commit(CHANGE_LIGHT);
        replay.Accept(fixture.Extract(), CHANGE_LIGHT.Name, committed);
        REQUIRE(replay.WaitForActiveBake() == true);
        replay.CheckDrawableWhilePending();
        CHECK(replay.GetTiming().ObsoleteBakeFrames == 0);
        const EditTiming superseded = replay.GetTiming();
        const uint64 replacement = fixture.Commit(SUPERSEDE_LIGHT);
        replay.Accept(fixture.Extract(), SUPERSEDE_LIGHT.Name, replacement);
        REQUIRE(replay.GetBakeState().GetCancellationCount() == superseded.CancellationsAtCommit + 1);
        REQUIRE(QTest::qWaitFor(
                    [&replay, &superseded]() {
                        return replay.GetBakeState().GetFinishedTiming().WorldRevision == superseded.Revision;
                    },
                    DEADLINE_MILLISECONDS) == true);
        const WorldBakeTiming cancelled = replay.GetBakeState().GetFinishedTiming();
        CHECK(cancelled.StartedTicks <= cancelled.CancelledTicks);
        qInfo().noquote() << "world-bake superseded revision" << superseded.Revision << "queued_ms"
                          << MeasureMilliseconds(superseded.Committed, cancelled.QueuedTicks) << "started_ms"
                          << MeasureMilliseconds(superseded.Committed, cancelled.StartedTicks) << "cancel_to_exit_ms"
                          << MeasureMilliseconds(cancelled.CancelledTicks, cancelled.FinishedTicks);
        replay.WaitForBake();
        replay.Report(name, "superseding");
        if (iteration + 1 < SUPERSESSION_REPLAYS)
        {
            REQUIRE(fixture.Document.Undo() == true);
            REQUIRE(fixture.Document.Undo() == true);
            const uint64 restored = time::NowTicks();
            replay.Accept(fixture.Extract(), "undo-superseding-light", restored);
            replay.WaitForBake();
        }
    }
}
} // namespace
