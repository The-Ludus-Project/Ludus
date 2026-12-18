#include "editor_default_graph.h"
#include "internal/builtin_world.h"
#include "internal/offscreen_frame_reader.h"
#include "internal/play_viewport_source.h"
#include "internal/playable_world.h"
#include "internal/preview_lighting.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/static_lighting_job.h"
#include "internal/world_document.h"
#include "internal/world_probe_volume.h"
#include "internal/world_surface_bake.h"
#include "internal/world_workspace.h"
#include "observations.h"
#include "probe_qualification.h"
#include "renderer_composite.h"
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/native_interop.h>
#include <ludus/platform/entropy.h>
#include <ludus/platform/hosted_window.h>

#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace lighting_room;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
constexpr int32 PREPARATION_MS = 30000;
constexpr int32 VIEW_WIDTH = 640;
constexpr int32 VIEW_HEIGHT = 480;
constexpr int32 SETTLE_FRAMES = 1;
constexpr float32 DARK_TOLERANCE = .006F;
constexpr float32 MIN_CONTROL_SIGNAL = .01F;

struct Fixture final
{
    QTemporaryDir Directory;
    QByteArray Schema;
    QJsonObject Original;
    QString Error;
    Fixture()
    {
        REQUIRE(Directory.isValid() == true);
        QFile file(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/lighting-room/authoring/lighting.world.json"));
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        Original = QJsonDocument::fromJson(file.readAll()).object();
        REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), Schema, Error) == true);
    }

    RenderScene LoadScene(const Observation& observation)
    {
        QJsonObject edited = Original;
        QJsonArray entities = edited.value(QStringLiteral("entities")).toArray();
        math::Vector3 targetWorld{0, .5F, 0};
        math::Vector3 eyeWorld = OVERVIEW_EYE;
        for (qsizetype i = 0; i < entities.size(); ++i)
        {
            QJsonObject entity = entities[i].toObject();
            const QString label = entity.value(QStringLiteral("id")).toString();
            QJsonObject components = entity.value(QStringLiteral("components")).toObject();
            QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
            QJsonObject surface = components.value(QStringLiteral("renderable")).toObject();
            QJsonObject light = components.value(QStringLiteral("light")).toObject();
            math::Vector3 positionWorld{static_cast<float32>(transform.value(QStringLiteral("x")).toDouble()),
                                        static_cast<float32>(transform.value(QStringLiteral("y")).toDouble()),
                                        static_cast<float32>(transform.value(QStringLiteral("z")).toDouble())};
            if (label == QStringLiteral("moving-receiver"))
            {
                positionWorld = RECEIVER_PATH[observation.PathIndex];
                transform.insert(QStringLiteral("x"), static_cast<float64>(positionWorld.X));
                transform.insert(QStringLiteral("y"), static_cast<float64>(positionWorld.Y));
                transform.insert(QStringLiteral("z"), static_cast<float64>(positionWorld.Z));
                if (observation.Target == Patch::Moving)
                {
                    targetWorld = positionWorld;
                    eyeWorld = targetWorld + BOUNCE_VIEW_OFFSET;
                }
            }
            if (label == QStringLiteral("rough-dielectric") && observation.Target == Patch::Rough)
            {
                targetWorld = positionWorld + ROUGH_PATCH_OFFSET;
                eyeWorld = targetWorld + (observation.IsOblique == true ? OBLIQUE_VIEW_OFFSET : PEAK_VIEW_OFFSET);
            }
            if (label == QStringLiteral("bounce-receiver") && observation.Target == Patch::Bounce)
            {
                targetWorld = positionWorld -
                              math::Vector3{static_cast<float32>(transform.value(QStringLiteral("sx")).toDouble()),
                                            static_cast<float32>(transform.value(QStringLiteral("sz")).toDouble()),
                                            0} *
                                  TRIANGLE_CENTROID_OFFSET;
                eyeWorld = targetWorld + BOUNCE_VIEW_OFFSET;
            }
            if (label == QStringLiteral("bounce-panel") && observation.HasNeutralPanel == true)
            {
                surface.insert(QStringLiteral("r"), static_cast<float64>(NEUTRAL_COLOR.X));
                surface.insert(QStringLiteral("g"), static_cast<float64>(NEUTRAL_COLOR.Y));
                surface.insert(QStringLiteral("b"), static_cast<float64>(NEUTRAL_COLOR.Z));
            }
            if (label == QStringLiteral("bounce-blocker"))
            {
                surface.insert(QStringLiteral("visible"), observation.HasBlocker);
            }
            if (label == QStringLiteral("switchable"))
            {
                light.insert(QStringLiteral("enabled"), observation.HasLiveLight);
            }
            if (label == QStringLiteral("always-on") && observation.HasSelectedLight == false)
            {
                light.insert(QStringLiteral("enabled"), observation.HasSelectedLight);
                light.insert(QStringLiteral("bakeAlwaysOn"), false);
            }
            components.insert(QStringLiteral("transform"), transform);
            if (surface.isEmpty() == false)
            {
                components.insert(QStringLiteral("renderable"), surface);
            }
            if (light.isEmpty() == false)
            {
                components.insert(QStringLiteral("light"), light);
            }
            entity.insert(QStringLiteral("components"), components);
            entities[i] = entity;
        }
        edited.insert(QStringLiteral("entities"), entities);
        WorldDocument world;
        RenderScene scene;
        const bool isLoaded = world.LoadSchema(Schema, Error) && world.Load(QJsonDocument(edited).toJson(), Error) &&
                              RenderScene::Load(Directory.path(), world, scene, Error);
        INFO(Error.toStdString());
        REQUIRE(isLoaded == true);
        scene.HasStartView = true;
        scene.StartView.EyeWorld = {static_cast<float64>(eyeWorld.X),
                                    static_cast<float64>(eyeWorld.Y),
                                    static_cast<float64>(eyeWorld.Z)};
        scene.StartView.TargetWorld = {static_cast<float64>(targetWorld.X),
                                       static_cast<float64>(targetWorld.Y),
                                       static_cast<float64>(targetWorld.Z)};
        scene.StartView.UpWorld = {0, 1, 0};
        scene.StartView.VerticalFov = .8F;
        return scene;
    }
};

qsizetype FindObject(const RenderScene& scene, const QString& name)
{
    for (qsizetype i = 0; i < scene.Objects.size(); ++i)
    {
        if (scene.Objects[i].Name == name)
        {
            return i;
        }
    }
    FAIL("Missing authored plane " << name.toStdString());
    return -1;
}

// Composing an authored World can put its tint into a 1x1 sRGB texture.
// FlatTint includes that decoded texel for this fixture's uniform surfaces.
math::Vector3 ReadPlaneAlbedo(const RenderScene& scene, qsizetype index)
{
    const PreviewObject& object = scene.Objects[index];
    const math::Vector4 tint = scene.Surfaces[object.Surface].FlatTint;
    return {tint.X * object.Tint.X, tint.Y * object.Tint.Y, tint.Z * object.Tint.Z};
}

// Midpoint area quadrature for the horizontal Lambertian panel and vertical receiver.
// Integrate E_p * rho_p/pi * cos_p * cos_r / distance^2 over the visible panel.
math::Vector3 IntegratePanel(const RenderScene& scene,
                             const math::Vector3& receiverWorld,
                             const math::Vector3& panelAlbedo,
                             bool hasBlocker)
{
    const math::Affine3& panel = scene.Objects[FindObject(scene, QStringLiteral("Bounce Panel"))].Transform;
    const math::Affine3& divider = scene.Objects[FindObject(scene, QStringLiteral("Door Lower"))].Transform;
    const float32 openingBottom = divider.Translation.Y + math::Abs(divider.Columns[0].Y) * .5F;
    const math::Affine3& upper = scene.Objects[FindObject(scene, QStringLiteral("Door Upper"))].Transform;
    const float32 openingTop = upper.Translation.Y - math::Abs(upper.Columns[0].Y) * .5F;
    const float64 lux = scene.MeterDirectionalIlluminance({0, 1, 0});
    constexpr int32 STEPS = 128;
    const float64 cellArea = static_cast<float64>(math::Abs(panel.Columns[0].X * panel.Columns[2].Z)) / (STEPS * STEPS);
    const qsizetype blockerIndex = hasBlocker == true ? FindObject(scene, QStringLiteral("Bounce Blocker")) : 0;
    float64 sum = 0;
    for (int32 j = 0; j < STEPS; ++j)
    {
        for (int32 i = 0; i < STEPS; ++i)
        {
            const math::Vector3 delta = panel.Translation - receiverWorld +
                                        panel.Columns[0] * ((static_cast<float32>(i) + .5F) / STEPS - .5F) +
                                        panel.Columns[2] * ((static_cast<float32>(j) + .5F) / STEPS - .5F);
            if (receiverWorld.X > divider.Translation.X)
            {
                const float32 t = (divider.Translation.X - receiverWorld.X) / delta.X;
                const float32 y = receiverWorld.Y + t * delta.Y;
                if (t > 0 && t < 1 && (y <= openingBottom || y >= openingTop))
                {
                    continue;
                }
            }
            if (hasBlocker == true)
            {
                const math::Affine3& blocker = scene.Objects[blockerIndex].Transform;
                const float32 t = (blocker.Translation.Z - receiverWorld.Z) / delta.Z;
                const math::Vector3 hit = receiverWorld + delta * t - blocker.Translation;
                if (t > 0 && t < 1 && math::Abs(hit.X) <= math::Abs(blocker.Columns[0].X) * .5F &&
                    math::Abs(hit.Y) <= math::Abs(blocker.Columns[2].Y) * .5F)
                {
                    continue;
                }
            }
            const float64 squared = static_cast<float64>(math::Dot(delta, delta));
            sum += static_cast<float64>(math::Max(0.F, -delta.Y) * math::Max(0.F, delta.Z)) / (squared * squared);
        }
    }
    return panelAlbedo * static_cast<float32>(lux * cellArea * sum / math::kPi);
}

void CheckOneBounce(const RenderScene& scene, const Observation& observation)
{
    const qsizetype receiver = FindObject(scene, QStringLiteral("Bounce Receiver"));
    const math::Affine3& transform = scene.Objects[receiver].Transform;
    const math::Vector3 point =
        transform.Translation + (transform.Columns[2] - transform.Columns[0]) * TRIANGLE_CENTROID_OFFSET;
    preview_lighting::Inputs inputs;
    REQUIRE(preview_lighting::BuildInputs(scene,
                                          preview_lighting::MakeKey(scene),
                                          inputs,
                                          preview_lighting::InputsTarget::Surfaces) == rhi::RasterStatus::Ready);
    const qsizetype panel = FindObject(scene, QStringLiteral("Bounce Panel"));
    const math::Vector3 albedo = ReadPlaneAlbedo(scene, panel);
    // Isolate the matte lobe in this bounded-depth control. The viewport below uses the
    // unmodified authored material, including its small achromatic dielectric reflection.
    inputs.Surfaces[static_cast<usize>(panel)].Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    const math::Vector3 expected = IntegratePanel(scene, point, albedo, observation.HasBlocker);
    rr::StaticLightingBakeDescription description;
    description.SamplesPerTriangle = 4096;
    description.MaxDepth = 2;
    description.SceneRevision = inputs.SceneRevision;
    description.DependencyRevision = inputs.DependencyRevision;
    description.AnalyticLightIds = {scene.AlwaysOnLightIds.constData(),
                                    static_cast<usize>(scene.AlwaysOnLightIds.size())};
    description.Surfaces = {inputs.Surfaces.GetData(), inputs.Surfaces.GetSize()};
    threading::JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = STATIC_LIGHTING_WORKER_COUNT }) == threading::JobStatus::Ok);
    StaticLightingJob job(scene, description);
    REQUIRE(job.Start(jobs) == rhi::RasterStatus::Pending);
    REQUIRE(job.Wait() == rhi::RasterStatus::Ready);
    const UniquePtr<rr::StaticLightingBake> bake = job.TakeBake();
    rr::StaticLightingChart chart;
    REQUIRE(bake->GetChart(static_cast<usize>(receiver), chart) == rhi::RasterStatus::Ready);
    const math::Vector3 irradiance{chart.Scale.X * chart.Pixels[0] / 255.F,
                                   chart.Scale.Y * chart.Pixels[1] / 255.F,
                                   chart.Scale.Z * chart.Pixels[2] / 255.F};
    qInfo("Lighting Room %s one-bounce expected=(%.5f,%.5f,%.5f) measured=(%.5f,%.5f,%.5f)",
          observation.Name,
          static_cast<float64>(expected.X),
          static_cast<float64>(expected.Y),
          static_cast<float64>(expected.Z),
          static_cast<float64>(irradiance.X),
          static_cast<float64>(irradiance.Y),
          static_cast<float64>(irradiance.Z));
    CHECK(math::Abs(irradiance.X - expected.X) <= .01F + .08F * expected.X);
    CHECK(math::Abs(irradiance.Y - expected.Y) <= .01F + .08F * expected.Y);
    CHECK(math::Abs(irradiance.Z - expected.Z) <= .01F + .08F * expected.Z);
}

QImage GrabViewport()
{
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport"))
        {
            return static_cast<QQuickWindow*>(window)->grabWindow();
        }
    }
    return {};
}

math::Vector3 MeasureWorldPatch(RenderPreview& inoutPreview, PreviewViewport& inoutViewport)
{
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport") && window->isExposed() == false)
        {
            inoutViewport.raise();
            inoutViewport.activateWindow();
            REQUIRE(QTest::qWaitForWindowExposed(window) == true);
        }
    }
    const uint64 frame = inoutPreview.Frames();
    const uint64 presented = inoutViewport.PresentedFrames();
    const bool hasFrame =
        QTest::qWaitFor([&]() { return inoutPreview.Frames() >= frame + SETTLE_FRAMES; }, PREPARATION_MS);
    INFO(inoutPreview.Status().toStdString());
    CAPTURE(frame,
            inoutPreview.Frames(),
            presented,
            inoutViewport.PresentedFrames(),
            inoutPreview.ShouldRenderPresentation());
    REQUIRE(hasFrame == true);
    QTest::qWait(100);
    const QImage image = GrabViewport();
    REQUIRE(image.isNull() == false);
    rr::ViewDescription view;
    QString error;
    REQUIRE(inoutPreview.DescribeView(static_cast<uint32>(image.width()),
                                      static_cast<uint32>(image.height()),
                                      view,
                                      error) == true);
    const math::Vector3d target = inoutPreview.Scene().StartView.TargetWorld;
    const math::Vector4 clip = view.WorldToClip * math::Vector4{static_cast<float32>(target.X),
                                                                static_cast<float32>(target.Y),
                                                                static_cast<float32>(target.Z),
                                                                1};
    const QPoint pixel(static_cast<int32>((.5F + .5F * clip.X / clip.W) * static_cast<float32>(image.width())),
                       static_cast<int32>((.5F - .5F * clip.Y / clip.W) * static_cast<float32>(image.height())));
    REQUIRE(image.rect().contains(pixel) == true);
    const QColor center = image.pixelColor(pixel);
    return rr::InvertPbrNeutral(
        {math::DecodeSrgb(center.redF()), math::DecodeSrgb(center.greenF()), math::DecodeSrgb(center.blueF())});
}

TEST_CASE("Lighting Room cooks an exact saved bake and reloads it from a relocated playable World",
          "[lighting-room][playable-world]")
{
    Fixture fixture;
    const QString relativeWorld = QStringLiteral("lighting.world.json");
    const QString worldPath = fixture.Directory.filePath(relativeWorld);
    const QString preparedPath = fixture.Directory.filePath(QStringLiteral("lighting.luplay"));
    QTemporaryDir relocated;
    REQUIRE(relocated.isValid() == true);
    const QString relocatedPath = relocated.filePath(QStringLiteral("lighting.luplay"));
    const QString optIn = QStringLiteral("shipBakedLighting");
    fixture.Original.insert(optIn, true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(fixture.Schema, fixture.Error) == true);
    REQUIRE(world.Load(QJsonDocument(fixture.Original).toJson(), fixture.Error) == true);
    QString spawn;
    REQUIRE(CreateWorldObject(world,
                              ludus::platform::GetSystemEntropySource(),
                              QStringLiteral("First Person Player"),
                              spawn,
                              fixture.Error) == true);

    const auto saveWorld = [&](const QByteArray& bytes) {
        QFile file(worldPath);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
    };
    const auto prepareWorld = [&]() {
        QStringList warnings;
        const bool isPrepared = PrepareSavedPlayableWorld(fixture.Directory.path(),
                                                          relativeWorld,
                                                          QStringLiteral("raster"),
                                                          preparedPath,
                                                          fixture.Error,
                                                          &warnings);
        INFO(fixture.Error.toStdString());
        REQUIRE(isPrepared == true);
        return warnings;
    };
    const auto decode = [](const QByteArray& bytes, ludus::first_person::PlayableSnapshot& outSnapshot) {
        return ludus::first_person::DecodePlayableSnapshot(
            {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
            outSnapshot);
    };
    const auto readPrepared = [](const QString& path) {
        QFile file(path);
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        return file.readAll();
    };

    const QByteArray saved = world.Encode();
    saveWorld(saved);
    ludus::first_person::PlayableSnapshot snapshot;
    CHECK(prepareWorld().join(QLatin1Char(' ')).contains(QStringLiteral("Using realtime lighting")) == true);
    REQUIRE(decode(readPrepared(preparedPath), snapshot) == true);
    CHECK(snapshot.Lighting.Charts.IsEmpty() == true);

    RenderScene scene;
    const bool isLoaded = RenderScene::Load(fixture.Directory.path(), world, scene, fixture.Error);
    INFO(fixture.Error.toStdString());
    REQUIRE(isLoaded == true);
    WorldSurfaceBakeState baker;
    baker.SetWorldPath(worldPath);
    baker.SetScene(scene);
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    baker.Poll(scene);
                    return baker.GetReady().isNull() == false || baker.GetFailure().isEmpty() == false;
                },
                PREPARATION_MS) == true);
    INFO(baker.GetFailure().toStdString());
    const QSharedPointer<const WorldSurfaceBake> ready = baker.GetReady();
    REQUIRE(ready.isNull() == false);
    REQUIRE(baker.Save() == true);
    CHECK(prepareWorld().join(QLatin1Char(' ')).contains(QStringLiteral("Using realtime lighting")) == false);
    REQUIRE(QFile::copy(preparedPath, relocatedPath) == true);
    const QByteArray cooked = readPrepared(relocatedPath);
    QElapsedTimer decodeTimer;
    decodeTimer.start();
    REQUIRE(decode(cooked, snapshot) == true);
    const qint64 decodeNanoseconds = decodeTimer.nsecsElapsed();
    REQUIRE(snapshot.Lighting.Charts.GetSize() == snapshot.Scene.Objects.GetSize());
    REQUIRE(snapshot.Lighting.SelectedLightIds.GetSize() == 1);
    CHECK(snapshot.Lighting.SelectedLightIds[0] == scene.AlwaysOnLightIds[0]);
    REQUIRE(snapshot.Lighting.ProbeReceiverIds.GetSize() == 1);
    CHECK(snapshot.Lighting.ProbeReceiverIds[0] == scene.GiProbeReceiverIds[0]);
    const rr::SceneGiProbeVolume& volume = snapshot.Lighting.ProbeVolume;
    CHECK(preview_lighting::AreProbeGridsEqual(volume.Grid, scene.ProbeGrid) == true);
    CHECK(volume.IrradianceScale == ready->ProbeAtlas.IrradianceScale);
    CHECK(QByteArrayView(reinterpret_cast<const char*>(volume.Atlas.Bytes),
                         static_cast<qsizetype>(volume.Atlas.Size)) == QByteArrayView(ready->ProbeAtlas.Pixels));

    for (usize index = 0; index < snapshot.Lighting.Charts.GetSize(); ++index)
    {
        const rr::SceneSurfaceChart& chart = snapshot.Lighting.Charts[index];
        const ludus::resources::SceneObject& object = snapshot.Scene.Objects[index];
        if (object.SourceId == snapshot.Lighting.ProbeReceiverIds[0])
        {
            CHECK(chart.SourceId == 0);
            continue;
        }
        const WorldSurfaceChart& editorChart = ready->Charts[static_cast<qsizetype>(index)];
        CHECK(chart.SourceId == object.SourceId);
        CHECK(chart.MeshToWorld.Translation == object.Transform.Translation);
        CHECK(chart.Scale == editorChart.Scale);
        CHECK(QByteArrayView(reinterpret_cast<const char*>(chart.Irradiance.Bytes),
                             static_cast<qsizetype>(chart.Irradiance.Size)) == QByteArrayView(editorChart.Pixels));
    }

    // A new cook after reopening sees the same saved revision and produces exactly the same package.
    static_cast<void>(prepareWorld());
    CHECK(readPrepared(preparedPath) == cooked);

    const qsizetype manifestEnd = cooked.indexOf('\n');
    REQUIRE(manifestEnd > 0);
    QJsonObject manifest = QJsonDocument::fromJson(cooked.first(manifestEnd)).object();
    const qsizetype sceneBytes = static_cast<qsizetype>(manifest.value(QStringLiteral("sceneBytes")).toInteger());
    REQUIRE(sceneBytes > 0);
    const qsizetype lightingStart = manifestEnd + 1 + sceneBytes;
    REQUIRE(lightingStart < cooked.size());
    qInfo("Lighting Room prepared bytes=%lld lighting section bytes=%lld decode nanoseconds=%lld",
          static_cast<qint64>(cooked.size()),
          static_cast<qint64>(cooked.size() - lightingStart),
          decodeNanoseconds);

    for (const qsizetype end : {lightingStart, cooked.size() - 1})
    {
        REQUIRE(decode(cooked.first(end), snapshot) == true);
        CHECK(snapshot.Lighting.Charts.IsEmpty() == true);
        CHECK(snapshot.Lighting.SelectedLightIds.IsEmpty() == true);
        CHECK(snapshot.Lighting.ProbeReceiverIds.IsEmpty() == true);
    }
    const QString worldDigest = manifest.value(QStringLiteral("worldSha256")).toString();
    REQUIRE(worldDigest.isEmpty() == false);
    manifest.insert(QStringLiteral("worldSha256"), QString(worldDigest.size(), QLatin1Char('0')));
    const QByteArray mismatched = QJsonDocument(manifest).toJson(QJsonDocument::Compact) + cooked.sliced(manifestEnd);
    REQUIRE(decode(mismatched, snapshot) == true);
    CHECK(snapshot.Lighting.Charts.IsEmpty() == true);

    // A lighting edit invalidates the authoring cache even though the player can still load the scene.
    QJsonObject changed = QJsonDocument::fromJson(saved).object();
    QJsonArray entities = changed.value(QStringLiteral("entities")).toArray();
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities[index].toObject();
        if (entity.value(QStringLiteral("id")).toString() == QStringLiteral("always-on"))
        {
            QJsonObject components = entity.value(QStringLiteral("components")).toObject();
            QJsonObject light = components.value(QStringLiteral("light")).toObject();
            light.insert(QStringLiteral("intensity"), 1);
            components.insert(QStringLiteral("light"), light);
            entity.insert(QStringLiteral("components"), components);
            entities[index] = entity;
        }
    }
    changed.insert(QStringLiteral("entities"), entities);
    saveWorld(QJsonDocument(changed).toJson());
    CHECK(prepareWorld().join(QLatin1Char(' ')).contains(QStringLiteral("Using realtime lighting")) == true);
    REQUIRE(decode(readPrepared(preparedPath), snapshot) == true);
    CHECK(snapshot.Lighting.Charts.IsEmpty() == true);
}

TEST_CASE("Lighting Room World retains the baked diffuse and live specular components in native Lit",
          "[.render-native][lighting-room]")
{
    Fixture fixture;
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(VIEW_WIDTH, VIEW_HEIGHT);
    viewport.show();
    viewport.raise();
    viewport.activateWindow();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    const QString worldPath = fixture.Directory.filePath(QStringLiteral("lighting.world.json"));
    preview.SetSurfaceBakeWorldPath(worldPath);
    WorldSurfaceBakeState reopened;
    preview.SetShading(PreviewShading::Lit);
    QHash<QString, math::Vector3> samples;
    QHash<QString, float32> specular;
    QElapsedTimer startup;
    startup.start();
    float64 gpuMilliseconds = 0;
    QObject::connect(&preview,
                     &RenderPreview::GpuProfileSample,
                     &viewport,
                     [&](uint64, uint64, uint64, uint64 nanoseconds, bool isValid) {
                         if (isValid == true)
                         {
                             gpuMilliseconds = static_cast<float64>(nanoseconds) / 1000000;
                         }
                     });
    for (const Observation& observation : OBSERVATIONS)
    {
        INFO(observation.Name);
        const RenderScene scene = fixture.LoadScene(observation);
        if (observation.Target == Patch::Bounce && observation.HasLiveLight == false)
        {
            CheckOneBounce(scene, observation);
        }
        REQUIRE(preview.SetScene(scene) == true);
        if (samples.isEmpty() == false && observation.Target == Patch::Bounce && observation.HasNeutralPanel == true)
        {
            reopened.SetScene(scene);
            CHECK(reopened.GetReady().isNull() == true);
        }
        if (preview.Running() == false)
        {
            REQUIRE(preview.Start() == true);
            const bool hasFrame = QTest::qWaitFor([&]() { return viewport.PresentedFrames() != 0; }, PREPARATION_MS);
            INFO(preview.Status().toStdString());
            REQUIRE(hasFrame == true);
            static_cast<void>(preview.SetGpuProfilingEnabled(true));
        }
        REQUIRE(preview.GoToStartView() == true);
        if (observation.HasSelectedLight == true)
        {
            const QByteArray key = preview_lighting::MakeKey(scene);
            REQUIRE(QTest::qWaitFor(
                        [&]() {
                            const QSharedPointer<const WorldSurfaceBake> bake = preview.GetSurfaceBake();
                            return bake.isNull() == false && bake->LightingKey == key &&
                                   bake->ProbeAtlas.Pixels.isEmpty() == false &&
                                   preview.Status().contains(QStringLiteral("probe GI baked")) == true;
                        },
                        PREPARATION_MS) == true);
            if (samples.isEmpty() == true)
            {
                REQUIRE(preview.SaveSurfaceBake() == true);
                const QSharedPointer<const WorldSurfaceBake> bake = preview.GetSurfaceBake();
                reopened.SetWorldPath(worldPath);
                reopened.SetScene(scene);
                REQUIRE(reopened.GetReady().isNull() == false);
                qsizetype chartBytes = 0;
                for (const WorldSurfaceChart& chart : bake->Charts)
                {
                    chartBytes += chart.Pixels.size();
                }
                qInfo("Lighting Room chart bytes %lld, probe atlas bytes %lld",
                      static_cast<long long>(chartBytes),
                      static_cast<long long>(bake->ProbeAtlas.Pixels.size()));
            }
        }
        else
        {
            const QString expectedStatus = QStringLiteral("Lit: %1 lights").arg(scene.AuthoredLights.Count);
            const bool isCurrent =
                QTest::qWaitFor([&]() { return preview.Status().contains(expectedStatus); }, PREPARATION_MS);
            INFO(preview.Status().toStdString());
            REQUIRE(isCurrent == true);
        }
        const math::Vector3 linear = MeasureWorldPatch(preview, viewport);
        if (observation.Target == Patch::Bounce && observation.HasLiveLight == false)
        {
            const qsizetype receiver = FindObject(scene, QStringLiteral("Bounce Receiver"));
            const WorldSurfaceChart& chart = preview.GetSurfaceBake()->Charts[receiver];
            const math::Vector3 albedo = ReadPlaneAlbedo(scene, receiver);
            const math::Vector3 irradiance{chart.Scale.X * static_cast<uint8>(chart.Pixels[0]) / 255.F,
                                           chart.Scale.Y * static_cast<uint8>(chart.Pixels[1]) / 255.F,
                                           chart.Scale.Z * static_cast<uint8>(chart.Pixels[2]) / 255.F};
            const math::Vector3 expected = math::Hadamard(albedo, irradiance) * (.96F / math::kPiF);
            CHECK(math::Length(linear - expected) <= .012F);
        }
        if (samples.isEmpty() == true)
        {
            qInfo("Lighting Room native start-to-baked-overview ms=%lld GPU frame ms=%.4f",
                  static_cast<long long>(startup.elapsed()),
                  gpuMilliseconds);
        }
        qInfo("Lighting Room %s linear=(%f,%f,%f)",
              observation.Name,
              static_cast<float64>(linear.X),
              static_cast<float64>(linear.Y),
              static_cast<float64>(linear.Z));
        samples.insert(QString::fromLatin1(observation.Name), linear);
        if (observation.Target == Patch::Moving && observation.HasLiveLight == false)
        {
            const math::Vector3 position = RECEIVER_PATH[observation.PathIndex];
            const qsizetype panel = FindObject(scene, QStringLiteral("Bounce Panel"));
            const math::Vector3 tint = ReadPlaneAlbedo(scene, panel);
            const math::Vector3 expected = IntegratePanel(scene, position, {tint.X, tint.Y, tint.Z}, false);
            const float32 receiverAlbedo =
                ReadPlaneAlbedo(scene, FindObject(scene, QStringLiteral("Moving Receiver"))).X;
            const float32 measured = linear.X * math::kPiF / (receiverAlbedo * .96F);
            qInfo("Lighting Room %s red irradiance=%.5f one-bounce reference=%.5f",
                  observation.Name,
                  static_cast<float64>(measured),
                  static_cast<float64>(expected.X));
            if (QString::fromLatin1(observation.Name) == QStringLiteral("opening-right"))
            {
                CHECK(measured >= .5F * expected.X);
            }
            const float32 lookup =
                testing::EvaluatePositiveZProbeSample(preview.GetSurfaceBake()->ProbeAtlas, scene.ProbeGrid, position)
                    .Irradiance;
            CHECK(math::Abs(measured - lookup) <= .02F + .03F * lookup);
            if (QString::fromLatin1(observation.Name) == QStringLiteral("divider") && measured > expected.X + .01F)
            {
                WARN("Closed-side probe leak exceeds the 0.01 irradiance criterion: " << measured);
            }
        }
        if (observation.Target == Patch::Rough && observation.HasSelectedLight == true &&
            observation.HasLiveLight == false)
        {
            const qsizetype index = FindObject(scene, QStringLiteral("Rough Dielectric"));
            const WorldSurfaceChart& chart = preview.GetSurfaceBake()->Charts[index];
            const float32 irradiance = chart.Scale.X * static_cast<uint8>(chart.Pixels[0]) / 255.F;
            CHECK(math::Abs(irradiance - 2.F) < .03F);
            const math::Vector3 offset = observation.IsOblique == true ? OBLIQUE_VIEW_OFFSET : PEAK_VIEW_OFFSET;
            const float32 grazing = 1 - offset.Y / math::Length(offset);
            const float32 transmission = .96F * (1 - grazing * grazing * grazing * grazing * grazing);
            const float32 diffuse = ReadPlaneAlbedo(scene, index).X * irradiance * transmission / math::kPiF;
            specular.insert(QString::fromLatin1(observation.Name), linear.X - diffuse);
            qInfo("Lighting Room %s chart E=%.5f diffuse=%.5f residual specular=%.5f",
                  observation.Name,
                  static_cast<float64>(irradiance),
                  static_cast<float64>(diffuse),
                  static_cast<float64>(linear.X - diffuse));
            // Retain the real selected light and add a missing source to the selection.
            // The old key is stale and the replacement cannot bake, so the same lit geometry draws with realtime
            // diffuse.
            RenderScene stale = scene;
            stale.AlwaysOnLightIds.append(0);
            stale.Identity.append("missing-source");
            REQUIRE(preview.SetScene(stale) == true);
            REQUIRE(preview.GoToStartView() == true);
            REQUIRE(
                QTest::qWaitFor([&]() { return preview.Status().contains(QStringLiteral("Using realtime lighting")); },
                                PREPARATION_MS) == true);
            REQUIRE(preview.GetSurfaceBake().isNull() == true);
            const math::Vector3 live = MeasureWorldPatch(preview, viewport);
            qInfo("Lighting Room %s fallback=(%f,%f,%f)",
                  observation.Name,
                  static_cast<float64>(live.X),
                  static_cast<float64>(live.Y),
                  static_cast<float64>(live.Z));
            CHECK(math::Abs(live.X - linear.X) < .025F);
            CHECK(math::Abs(live.Y - linear.Y) < .025F);
            CHECK(math::Abs(live.Z - linear.Z) < .025F);
        }
    }
    CHECK(samples[QStringLiteral("saturated")].X > samples[QStringLiteral("saturated")].Z + MIN_CONTROL_SIGNAL);
    const math::Vector3 saturated = samples[QStringLiteral("saturated")];
    const float32 chroma = saturated.X - saturated.Z;
    REQUIRE(chroma > MIN_CONTROL_SIGNAL);
    // Subtract the blue channel to cancel the dielectric's achromatic highlight.
    CHECK(math::Abs((saturated.Y - saturated.Z) / chroma - (.08F - .04F) / (.8F - .04F)) < .06F);
    CHECK(samples[QStringLiteral("neutral")].Z > samples[QStringLiteral("saturated")].Z + MIN_CONTROL_SIGNAL);
    CHECK(samples[QStringLiteral("blocked")].X < samples[QStringLiteral("saturated")].X * .5F);
    CHECK(samples[QStringLiteral("peak")].X > samples[QStringLiteral("oblique")].X + MIN_CONTROL_SIGNAL);
    CHECK(samples[QStringLiteral("rough-live")].Z > samples[QStringLiteral("peak")].Z + MIN_CONTROL_SIGNAL);
    CHECK(specular[QStringLiteral("peak")] > specular[QStringLiteral("oblique")] + MIN_CONTROL_SIGNAL);
    const math::Vector3 sum = samples[QStringLiteral("peak")] + samples[QStringLiteral("live-only")];
    CHECK(math::Length(sum - samples[QStringLiteral("rough-live")]) < .035F);
    CHECK(math::Length(samples[QStringLiteral("dark")]) < DARK_TOLERANCE);
    CHECK(samples[QStringLiteral("outside")].X < DARK_TOLERANCE);
    // The point-to-receiver ray crosses the upper divider. The native shadow map masks the blue light.
    CHECK(samples[QStringLiteral("outside-live")].Z < DARK_TOLERANCE);
    preview.Stop();
}

TEST_CASE("Lighting Room game measures its Forward Lit output while presented by the Play viewport",
          "[.lighting-room-hosted]")
{
    const QString gamePath = qEnvironmentVariable("LUDUS_LIGHTING_ROOM_PLAYER");
    REQUIRE(QFileInfo(gamePath).isExecutable() == true);
    Fixture fixture;
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(VIEW_WIDTH, VIEW_HEIGHT);
    viewport.show();
    viewport.raise();
    viewport.activateWindow();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    REQUIRE(preview.SetScene(fixture.LoadScene(OBSERVATIONS[0])) == true);
    REQUIRE(preview.Start() == true);
    const bool hasFrame = QTest::qWaitFor([&]() { return viewport.PresentedFrames() > 0; }, PREPARATION_MS);
    INFO(preview.Status().toStdString());
    REQUIRE(hasFrame == true);
    rhi::NativeDeviceLease lease;
    rhi::NativeDeviceInfo device;
    REQUIRE(preview.PinDevice(lease) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetNativeDeviceInfo(lease, device) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ReleaseNativeDevice(lease) == rhi::RasterStatus::Ready);
    PlayViewportSource play;
    REQUIRE(play.Start(QStringLiteral("/tmp"), device.Identity, VIEW_WIDTH, VIEW_HEIGHT, 1) == true);
    QProcess child;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE),
                       play.GetChannelAddress());
    child.setProcessEnvironment(environment);
    child.setProcessChannelMode(QProcess::MergedChannels);
    viewport.SetFrameSource(&play);
    const QString verifier = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/lighting-room/qualify.py");
    child.start(QStringLiteral(LUDUS_TEST_PYTHON), {verifier, gamePath});
    REQUIRE(child.waitForStarted() == true);
    const bool isFinished = QTest::qWaitFor(
        [&]() {
            play.Pump();
            return child.state() == QProcess::NotRunning;
        },
        PREPARATION_MS);
    const QByteArray output = child.readAll();
    qInfo().noquote() << output;
    REQUIRE(isFinished == true);
    CHECK(child.exitCode() == 0);
    CHECK(output.contains("hosted=1") == true);
    CHECK(output.contains("outside-live rgb8=") == true);
    CHECK(play.GetTakenFrames() > 0);
    viewport.SetFrameSource(nullptr);
    play.Stop();
    preview.Stop();
}
} // namespace

namespace
{
constexpr usize FIRST_RECEIVER_PAST_OPENING = 2;
constexpr usize RECEIVER_BEHIND_DIVIDER = 4;
constexpr usize OUTSIDE_CONTROL = PATH_COUNT - 1;
constexpr float32 MAX_DIVIDER_LEAK = .01F;
constexpr float32 MIN_RETAINED_BOUNCE = .5F;
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000;

struct AuthoredGrid final
{
    math::Vector3d OriginWorld;
    math::Vector3d SizeWorld;
    float64 SpacingMetres;
};

QString WriteProbeAuthoringWorld(const Fixture& fixture, bool hasDivider, bool hasReceiver = true)
{
    QJsonObject world = fixture.Original;
    QJsonArray entities = world.value(QStringLiteral("entities")).toArray();
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities[index].toObject();
        const QString id = entity.value(QStringLiteral("id")).toString();
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        if (id == QStringLiteral("probe-volume"))
        {
            WriteWorldGiProbeOrigin(components, QJsonArray{0, 0, 0});
            for (usize axis = 0; axis < rr::GI_PROBE_DIMENSIONS; ++axis)
            {
                WriteWorldGiProbeSize(components, axis, DEFAULT_GI_PROBE_VOLUME_SIZE_METRES);
            }
            QJsonObject volume = components.value(GetGiProbeVolumeComponentId()).toObject();
            volume.insert(GetGiProbeLayoutKey(), GetGiProbeLayoutWord(GiProbeLayout::Volume));
            volume.insert(QStringLiteral("enabled"), false);
            components.insert(GetGiProbeVolumeComponentId(), volume);
        }
        else if (id == QStringLiteral("moving-receiver") && hasReceiver == false)
        {
            components.remove(GetGiProbeReceiverComponentId());
        }
        else if (id == QStringLiteral("switchable"))
        {
            QJsonObject light = components.value(QStringLiteral("light")).toObject();
            light.insert(QStringLiteral("enabled"), false);
            components.insert(QStringLiteral("light"), light);
        }
        else if (hasDivider == false && (id == QStringLiteral("door-lower") || id == QStringLiteral("door-upper")))
        {
            // Move the divider beyond the receiver path for the open control.
            QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
            transform.insert(QStringLiteral("x"), 2);
            components.insert(QStringLiteral("transform"), transform);
        }
        entity.insert(QStringLiteral("components"), components);
        entities[index] = entity;
    }
    world.insert(QStringLiteral("entities"), entities);
    QFile file(fixture.Directory.filePath(QStringLiteral("probe-authoring.world.json")));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = QJsonDocument(world).toJson();
    REQUIRE(file.write(bytes) == bytes.size());
    return QFileInfo(file).canonicalFilePath();
}

void EnterGrid(WorldWorkspace& inoutWorkspace, const AuthoredGrid& grid)
{
    struct Field final
    {
        const char* Name;
        float64 Value;
    };
    constexpr usize FIELD_COUNT = 2 * rr::GI_PROBE_DIMENSIONS + 1;
    const StaticArray<Field, FIELD_COUNT> fields{Field{"transform/x", grid.OriginWorld.X},
                                                 {"transform/y", grid.OriginWorld.Y},
                                                 {"transform/z", grid.OriginWorld.Z},
                                                 {"transform/sx", grid.SizeWorld.X},
                                                 {"transform/sy", grid.SizeWorld.Y},
                                                 {"transform/sz", grid.SizeWorld.Z},
                                                 {"giProbeVolume/spacing", grid.SpacingMetres}};
    for (const Field& field : fields)
    {
        QLineEdit* inputOrNull =
            inoutWorkspace.findChild<QLineEdit*>(QStringLiteral("worldField:") + QString::fromLatin1(field.Name));
        REQUIRE(inputOrNull != nullptr);
        const QString text = QString::number(field.Value);
        if (inputOrNull->text() != text)
        {
            inputOrNull->setFocus();
            inputOrNull->selectAll();
            QTest::keyClicks(inputOrNull, text);
        }
    }
    REQUIRE(inoutWorkspace.Apply() == true);
}

struct GridQuality final
{
    usize Uncovered = 0;
    float32 PeakError = 0;
    float32 DividerLeak = 0;
    float32 RetainedBounce = 0;
};

GridQuality MeasureGridQuality(const RenderScene& scene, const WorldProbeAtlas& atlas, const char* trial)
{
    const math::Vector3 panelAlbedo = ReadPlaneAlbedo(scene, FindObject(scene, QStringLiteral("Bounce Panel")));
    GridQuality quality;
    for (usize index = 0; index < PATH_COUNT; ++index)
    {
        const math::Vector3 positionWorld = RECEIVER_PATH[index];
        const testing::PositiveZProbeSample sample =
            testing::EvaluatePositiveZProbeSample(atlas, scene.ProbeGrid, positionWorld);
        if (index == OUTSIDE_CONTROL)
        {
            CHECK(sample.HasCoverage == false);
            continue;
        }
        const float32 reference = IntegratePanel(scene, positionWorld, panelAlbedo, false).X;
        if (sample.HasCoverage == false)
        {
            ++quality.Uncovered;
        }
        quality.PeakError = math::Max(quality.PeakError, math::Abs(sample.Irradiance - reference));
        if (index == FIRST_RECEIVER_PAST_OPENING)
        {
            REQUIRE(reference > MIN_CONTROL_SIGNAL);
            quality.RetainedBounce = sample.Irradiance / reference;
        }
        if (index == RECEIVER_BEHIND_DIVIDER)
        {
            quality.DividerLeak = math::Max(0.F, sample.Irradiance - reference);
        }
        qInfo("Probe authoring %s, receiver %zu: covered=%d irradiance=%.5f reference=%.5f",
              trial,
              index,
              static_cast<int32>(sample.HasCoverage),
              static_cast<float64>(sample.Irradiance),
              static_cast<float64>(reference));
    }
    return quality;
}

TEST_CASE("World probe warning follows rejected layers through reopen and repair", "[editor][probe-gi]")
{
    Fixture fixture;
    // Put two parallel dividers one metre apart, then place both probe planes 3 mm short of them.
    QJsonArray entities = fixture.Original.value(QStringLiteral("entities")).toArray();
    for (qsizetype i = 0; i < entities.size(); ++i)
    {
        QJsonObject entity = entities[i].toObject();
        if (entity.value(QStringLiteral("id")) == QStringLiteral("door-lower"))
        {
            QJsonObject components = entity.value(QStringLiteral("components")).toObject();
            QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
            transform.insert(QStringLiteral("x"), 1.5);
            transform.insert(QStringLiteral("y"), 1.75);
            transform.insert(QStringLiteral("sx"), 2);
            components.insert(QStringLiteral("transform"), transform);
            entity.insert(QStringLiteral("components"), components);
            entities[i] = entity;
        }
    }
    fixture.Original.insert(QStringLiteral("entities"), entities);
    RenderScene scene = fixture.LoadScene(OBSERVATIONS[0]);
    scene.ProbeGrid.Counts = {2, 2, 2};
    scene.ProbeGrid.Spacing = 1;
    scene.ProbeGrid.OriginWorld = {.497F, 1.25F, -.5F};
    const QString path = fixture.Directory.filePath(QStringLiteral("probe-clearance.world.json"));
    const auto bake = [&scene](WorldSurfaceBakeState& inoutState) {
        inoutState.SetScene(scene);
        CHECK(inoutState.DescribeRejectedProbes(scene).isEmpty() == true);
        REQUIRE(QTest::qWaitFor(
                    [&]() {
                        inoutState.Poll(scene);
                        return inoutState.GetProbeStatus(scene) == WorldProbeBakeStatus::Ready;
                    },
                    PREPARATION_MS) == true);
    };
    WorldSurfaceBakeState writer;
    writer.SetWorldPath(path);
    bake(writer);
    const QString warning = writer.DescribeRejectedProbes(scene);
    CHECK(warning.contains(QStringLiteral("All 8 probes")) == true);
    CHECK(warning.contains(QStringLiteral("no baked bounce")) == true);
    CHECK(warning.contains(QStringLiteral("Move the volume")) == true);
    REQUIRE(writer.Save() == true);

    WorldSurfaceBakeState reopened;
    reopened.SetWorldPath(path);
    reopened.SetScene(scene);
    REQUIRE(reopened.DescribeRejectedProbes(scene) == warning);
    scene.ProbeGrid.OriginWorld.X -= 1;
    bake(reopened);
    CHECK(reopened.DescribeRejectedProbes(scene).contains(QStringLiteral("4 of 8 probes")) == true);
    scene.ProbeGrid.OriginWorld.X = 0;
    bake(reopened);
    CHECK(reopened.DescribeRejectedProbes(scene).isEmpty() == true);
}

TEST_CASE("World probe inspector follows the current bake in Default Final output", "[editor][probe-gi][native]")
{
    if (PreviewViewport::GetPresentation() != ViewportPresentation::SharedDevice)
    {
        SKIP("The World viewport test requires native shared-device presentation.");
    }
    const bool hasReceiver = GENERATE(false, true);
    rhi::Shutdown();
    constexpr int32 WORKSPACE_WIDTH = 1000;
    constexpr int32 WORKSPACE_HEIGHT = 700;
    CAPTURE(hasReceiver);
    Fixture fixture;
    const QString root = QFileInfo(fixture.Directory.path()).canonicalFilePath();
    const QString path = WriteProbeAuthoringWorld(fixture, true, hasReceiver);
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RendererWorkspace renderer(tooling);
    WorldWorkspace world(tooling, nullptr);
    world.UseProjectGraph(renderer);
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &renderer, [&]() {
        renderer.SetPreviewSource(&world.GetRenderPreview());
    });
    renderer.SetPreviewSource(&world.GetRenderPreview());
    renderer.SetProject(root, 1);
    renderer.EnableWorldRendering();
    world.SetProject(root, 1);
    world.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    world.show();
    REQUIRE(QTest::qWaitForWindowExposed(&world) == true);
    REQUIRE(world.Open(path) == true);
    world.ResumePreview();
    REQUIRE(world.SelectEntity(QStringLiteral("probe-volume")) == true);
    const auto readLabel = [&world](const QString& name) {
        const QLabel* labelOrNull = world.findChild<QLabel*>(name);
        REQUIRE(labelOrNull != nullptr);
        return labelOrNull->text();
    };
    const auto readBakeStatus = [&readLabel]() { return readLabel(QStringLiteral("worldProbeBakeStatus")); };
    const auto readUsage = [&readLabel]() { return readLabel(QStringLiteral("worldProbeViewportUsage")); };
    const PreviewViewport* viewportOrNull = world.findChild<PreviewViewport*>(QStringLiteral("worldViewport"));
    REQUIRE(viewportOrNull != nullptr);
    world.GetRenderPreview().SetStatisticsVisible(false);
    QQuickWindow* windowOrNull = nullptr;
    const auto waitFor = [&renderer, &windowOrNull](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < PREPARATION_MS)
        {
            QTest::qWait(1);
            renderer.ServicePreview();
            if (windowOrNull != nullptr)
            {
                static_cast<void>(windowOrNull->grabWindow());
            }
        }
        return isReady();
    };
    const bool hasViewportWindow = waitFor([&windowOrNull]() {
        for (QWindow* window : QGuiApplication::allWindows())
        {
            if (window->objectName() == QStringLiteral("LudusGpuViewport") && window->isExposed() == true)
            {
                windowOrNull = static_cast<QQuickWindow*>(window);
                return true;
            }
        }
        return false;
    });
    INFO(world.GetRenderPreview().Status().toStdString());
    INFO(viewportOrNull->isVisible());
    REQUIRE(hasViewportWindow == true);
    const bool hasInitialFrame =
        waitFor([viewportOrNull]() { return viewportOrNull->GetPresentedGraphFrameSerial() != 0; });
    INFO(world.GetRenderPreview().Status().toStdString());
    INFO(renderer.GetStatusText().toStdString());
    INFO(renderer.GetRenderProblem().toStdString());
    REQUIRE(hasInitialFrame == true);
    REQUIRE(renderer.IsUsingDefaultRenderer() == true);
    const QComboBox* outputOrNull = viewportOrNull->findChild<QComboBox*>(QStringLiteral("worldGraphTargets"));
    REQUIRE(outputOrNull != nullptr);
    CHECK(outputOrNull->currentText() == QStringLiteral("Final output"));
    CHECK(viewportOrNull->GetStatisticsText().isEmpty() == true);
    CHECK(readBakeStatus() == QStringLiteral("Disabled."));

    QCheckBox* enabledOrNull = world.findChild<QCheckBox*>(QStringLiteral("worldField:giProbeVolume/enabled"));
    REQUIRE(enabledOrNull != nullptr);
    enabledOrNull->setChecked(true);
    REQUIRE(world.Apply() == true);
    CHECK(readBakeStatus().startsWith(QStringLiteral("Queued")) == true);
    const QString expectedUsage = hasReceiver == true ? QStringLiteral("Probe atlas bound to 1 receiver draw.")
                                                      : QStringLiteral("0 receiver draws. Add GI Probe Receiver");
    const auto hasCurrentBake = [&]() {
        const WorldLightingFrame shown = viewportOrNull->GetPresentedWorldLightingFrame();
        const QSharedPointer<const WorldSurfaceBake> bake = world.GetRenderPreview().GetSurfaceBake();
        return readBakeStatus().startsWith(QStringLiteral("Ready for the current World.")) == true &&
               readUsage().startsWith(expectedUsage) == true && bake.isNull() == false &&
               shown.BakeKey == bake->LightingKey;
    };
    REQUIRE(waitFor(hasCurrentBake) == true);
    const WorldLightingFrame original = viewportOrNull->GetPresentedWorldLightingFrame();
    CHECK(original.ProbeReceiverDraws == (hasReceiver == true ? 1 : 0));
    const WorldBakeTiming timing = world.GetRenderPreview().GetSurfaceBakeState().GetFinishedTiming();
    CHECK(timing.StartedTicks != 0);
    CHECK(timing.FinishedTicks >= timing.StartedTicks);
    REQUIRE(world.Save() == true);
    QFile saved(path);
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    WorldDocument persisted;
    REQUIRE(persisted.LoadSchema(fixture.Schema, fixture.Error) == true);
    REQUIRE(persisted.Load(saved.readAll(), fixture.Error) == true);
    const QJsonObject volume =
        persisted.Entity(QStringLiteral("probe-volume")).value(QStringLiteral("components")).toObject();
    WorldGiProbeVolume persistedVolume;
    REQUIRE(ReadWorldGiProbeVolume(volume, persistedVolume, fixture.Error) == true);
    CHECK(persistedVolume.IsEnabled == true);
    const uint64 shownSerial = viewportOrNull->GetPresentedGraphFrameSerial();

    const AuthoredGrid resized{{-1, .5, -.5}, {2, 1, 1}, 1};
    EnterGrid(world, resized);
    CHECK(readBakeStatus().startsWith(QStringLiteral("Queued")) == true);
    CHECK(readUsage().isEmpty() == true);
    CHECK(viewportOrNull->GetPresentedGraphFrameSerial() == shownSerial);
    CHECK(viewportOrNull->GetPresentedWorldLightingFrame().BakeKey == original.BakeKey);
    REQUIRE(waitFor(hasCurrentBake) == true);
    CHECK(viewportOrNull->GetPresentedWorldLightingFrame().BakeKey != original.BakeKey);
    CHECK(readBakeStatus() == QStringLiteral("Ready for the current World."));

    const AuthoredGrid nearWall{{-.503, .5, -.5}, {2, 1, 1}, 1};
    EnterGrid(world, nearWall);
    REQUIRE(waitFor(hasCurrentBake) == true);
    CHECK(readBakeStatus().contains(QStringLiteral("4 of 12 probes")) == true);
    CHECK(readBakeStatus().contains(QStringLiteral("Move the volume")) == true);
    world.Undo();
    CHECK(readBakeStatus().contains(QStringLiteral("4 of 12 probes")) == false);
    REQUIRE(waitFor(hasCurrentBake) == true);
    CHECK(readBakeStatus() == QStringLiteral("Ready for the current World."));

    world.Undo();
    REQUIRE(waitFor(hasCurrentBake) == true);
    CHECK(viewportOrNull->GetPresentedWorldLightingFrame().BakeKey == original.BakeKey);
    world.Undo();
    CHECK(readBakeStatus() == QStringLiteral("Disabled."));
    CHECK(readUsage().isEmpty() == true);
    world.StopPreview();
}

TEST_CASE("World probe authoring baseline covers an open bay and a narrow doorway", "[.probe-authoring]")
{
    const bool hasDivider = GENERATE(false, true);
    const int32 replay = GENERATE(1, 2, 3);
    CAPTURE(replay);
    Fixture fixture;
    WorldWorkspace workspace;
    workspace.SetProject(QFileInfo(fixture.Directory.path()).canonicalFilePath(), 1);
    REQUIRE(workspace.Open(WriteProbeAuthoringWorld(fixture, hasDivider)) == true);
    REQUIRE(workspace.SelectEntity(QStringLiteral("probe-volume")) == true);
    const usize initialCursor = workspace.Document().GetHistory().GetCursor();
    const AuthoredGrid authored{{-1, .5, -.5}, {2, 1, 1}, 1};
    QElapsedTimer timer;
    timer.start();
    EnterGrid(workspace, authored);
    REQUIRE(workspace.Document().GetHistory().GetCursor() == initialCursor + 1);
    QCheckBox* enableOrNull = workspace.findChild<QCheckBox*>(QStringLiteral("worldField:giProbeVolume/enabled"));
    REQUIRE(enableOrNull != nullptr);
    REQUIRE(enableOrNull->isEnabled() == true);
    enableOrNull->setChecked(true);
    REQUIRE(workspace.Apply() == true);
    const usize edits = workspace.Document().GetHistory().GetCursor() - initialCursor;
    REQUIRE(edits == 2);
    const float64 setupMilliseconds = static_cast<float64>(timer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;

    RenderScene scene;
    QString error;
    const bool isLoaded = RenderScene::Load(fixture.Directory.path(), workspace.Document(), scene, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(scene.GiProbeReceiverIds.size() == 1);
    const rr::GiProbeGrid& grid = scene.ProbeGrid;
    constexpr GiProbeCounts EXPECTED_COUNTS{3, 2, 2};
    const math::Vector3 expectedOriginWorld{-1, .5F, -.5F};
    REQUIRE(grid.OriginWorld == expectedOriginWorld);
    REQUIRE(grid.Counts == EXPECTED_COUNTS);
    REQUIRE(grid.Spacing == static_cast<float32>(authored.SpacingMetres));

    timer.restart();
    WorldSurfaceBakeState baker;
    baker.SetScene(scene);
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    baker.Poll(scene);
                    return baker.GetReady().isNull() == false || baker.GetFailure().isEmpty() == false;
                },
                PREPARATION_MS) == true);
    const float64 waitMilliseconds = static_cast<float64>(timer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
    INFO(baker.GetFailure().toStdString());
    const QSharedPointer<const WorldSurfaceBake> bake = baker.GetReady();
    REQUIRE(bake.isNull() == false);
    REQUIRE(bake->LightingKey == preview_lighting::MakeKey(scene));
    REQUIRE(rr::HasGiProbeAtlasExtent(grid, bake->ProbeAtlas.Width, bake->ProbeAtlas.Height) == true);

    const char* room = hasDivider == true ? "doorway" : "open bay";
    const GridQuality quality = MeasureGridQuality(scene, bake->ProbeAtlas, room);
    qInfo("Probe authoring %s, replay %d: edits=%zu setup=%.2f ms wait=%.2f ms "
          "grid=%ux%ux%u bytes=%lld uncovered=%zu error=%.5f leak=%.5f retained=%.3f",
          room,
          replay,
          edits,
          setupMilliseconds,
          waitMilliseconds,
          grid.Counts[0],
          grid.Counts[1],
          grid.Counts[2],
          static_cast<long long>(bake->ProbeAtlas.Pixels.size()),
          quality.Uncovered,
          static_cast<float64>(quality.PeakError),
          static_cast<float64>(quality.DividerLeak),
          static_cast<float64>(quality.RetainedBounce));
    CHECK(quality.Uncovered == 0);
    CHECK(quality.RetainedBounce >= MIN_RETAINED_BOUNCE);
    if (hasDivider == true)
    {
        CHECK(quality.DividerLeak <= MAX_DIVIDER_LEAK);
    }
    workspace.StopPreview();
}
} // namespace

TEST_CASE("Lighting Room compares ordinary deferred, full and half-resolution screen-space diffuse",
          "[.screen-space-gi]")
{
    namespace defaultGraph = ludus::render_graph_packages::editor_default_graph;
    namespace composite = ludus::shaders::renderer_composite;
    using Status = rhi::RasterStatus;
    constexpr usize BEAUTY_MODE_COUNT = 3;
    constexpr usize ISOLATED_OFF = BEAUTY_MODE_COUNT;
    constexpr usize ISOLATED_HALF = ISOLATED_OFF + 1;
    constexpr usize MODE_COUNT = ISOLATED_HALF + 1;
    constexpr usize WARMUP_FRAMES = 6;
    constexpr usize TIMED_FRAMES = 60;
    constexpr usize P95_INDEX = 56;
    constexpr uint32 SECOND_WIDTH = 1280;
    constexpr uint32 SECOND_HEIGHT = 960;
    constexpr float64 MINIMUM_OVERVIEW_SIGNAL = .0001;
    constexpr uint64 GI_BYTES_PER_TEXEL = 12;
    Fixture fixture;

    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = true;
    REQUIRE(rhi::CreateDevice({}, { .Width = VIEW_WIDTH, .Height = VIEW_HEIGHT }, description, device, surface) ==
            rhi::DeviceStatus::Ready);
    const QScopeGuard cleanup([&]() { static_cast<void>(rhi::DestroyDevice(device)); });
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(device, adapter) == Status::Ready);
    qInfo("Lighting Room screen-space GI adapter=%s", adapter.Name);

    const auto wait = [&](Status status, const auto& poll) {
        QElapsedTimer timer;
        timer.start();
        while (status == Status::Pending && timer.elapsed() < PREPARATION_MS)
        {
            static_cast<void>(rhi::PollLifetime(device));
            QTest::qSleep(1);
            status = poll();
        }
        return status;
    };

    const StaticArray<rr::ScreenSpaceDiffuse, MODE_COUNT> modes{{rr::ScreenSpaceDiffuse::Off,
                                                                 rr::ScreenSpaceDiffuse::Full,
                                                                 rr::ScreenSpaceDiffuse::Half,
                                                                 rr::ScreenSpaceDiffuse::Off,
                                                                 rr::ScreenSpaceDiffuse::Half}};
    const StaticArray<const char*, MODE_COUNT> names{{"off", "full", "half", "isolated-off", "isolated-half"}};
    constexpr usize POSE_COUNT = 3;
    constexpr usize OFFSCREEN_POSE = POSE_COUNT - 1;
    const StaticArray<Observation, POSE_COUNT> poses{{
        { .Name = "overview", .Target = Patch::Overview },
        { .Name = "blocked", .Target = Patch::Overview, .HasBlocker = true },
        { .Name = "offscreen-panel", .Target = Patch::Bounce },
    }};
    const RenderScene offscreenScene = fixture.LoadScene(poses[OFFSCREEN_POSE]);
    const math::Vector3d targetWorld = offscreenScene.StartView.TargetWorld;
    const math::Vector3 pointWorld{static_cast<float32>(targetWorld.X),
                                   static_cast<float32>(targetWorld.Y),
                                   static_cast<float32>(targetWorld.Z)};
    const math::Vector3 reference =
        IntegratePanel(offscreenScene,
                       pointWorld,
                       ReadPlaneAlbedo(offscreenScene, FindObject(offscreenScene, QStringLiteral("Bounce Panel"))),
                       false);
    constexpr float32 DIFFUSE_FRESNEL = .96F;
    const math::Vector3 expectedBounce =
        math::Hadamard(reference,
                       ReadPlaneAlbedo(offscreenScene, FindObject(offscreenScene, QStringLiteral("Bounce Receiver")))) *
        (DIFFUSE_FRESNEL / math::kPiF);
    const auto linear = [](const QColor& color) {
        return rr::InvertPbrNeutral(
            {math::DecodeSrgb(color.redF()), math::DecodeSrgb(color.greenF()), math::DecodeSrgb(color.blueF())});
    };
    const auto compare = [&linear](const QImage& first, const QImage& second) {
        float64 squared = 0;
        for (int32 y = 0; y < first.height(); ++y)
        {
            for (int32 x = 0; x < first.width(); ++x)
            {
                const math::Vector3 difference = linear(first.pixelColor(x, y)) - linear(second.pixelColor(x, y));
                squared += static_cast<float64>(math::Dot(difference, difference));
            }
        }
        constexpr float64 COLOR_CHANNELS = 3;
        return math::Sqrt(squared / (COLOR_CHANNELS * first.width() * first.height()));
    };

    for (const QSize extent : {QSize{VIEW_WIDTH, VIEW_HEIGHT}, QSize{SECOND_WIDTH, SECOND_HEIGHT}})
    {
        const uint32 width = static_cast<uint32>(extent.width());
        const uint32 height = static_cast<uint32>(extent.height());
        StaticArray<StaticArray<QImage, POSE_COUNT>, MODE_COUNT> frames{};
        for (usize mode = 0; mode < modes.GetSize(); ++mode)
        {
            rr::RenderGraph graph;
            REQUIRE(wait(graph.Initialize(device,
                                          defaultGraph::MakePlan(),
                                          defaultGraph::MakePrograms(composite::Vertex(), composite::Fragment()),
                                          nullptr,
                                          width,
                                          height),
                         [&]() { return graph.Poll(); }) == Status::Ready);
            for (usize pose = 0; pose < poses.GetSize(); ++pose)
            {
                CAPTURE(names[mode], poses[pose].Name, width, height);
                const RenderScene scene = fixture.LoadScene(poses[pose]);
                RenderPreview preview;
                REQUIRE(preview.SetScene(scene) == true);
                REQUIRE(preview.GoToStartView() == true);
                rr::ViewDescription view;
                QString error;
                REQUIRE(preview.DescribeGraphView(width, height, view, error) == true);
                view.DiffuseBounce = modes[mode];
                if (mode >= BEAUTY_MODE_COUNT)
                {
                    view.LightingView = rr::DeferredLightingView::IndirectDiffuse;
                }
                RenderGraphExtraction extraction;
                const uint64 revision = uint64{pose} + 1;
                REQUIRE(MakeRenderGraphExtraction(scene, view, revision, extraction, error) == true);
                rr::RenderGraphReport report;
                REQUIRE(wait(graph.Update({extraction.Meshes.constData(), static_cast<usize>(extraction.Meshes.size())},
                                          {extraction.Items.constData(), static_cast<usize>(extraction.Items.size())},
                                          {&view, 1},
                                          revision,
                                          rr::RenderGraphCoveragePolicy::RejectIncomplete,
                                          report,
                                          &extraction.ShaderInputs,
                                          revision),
                             [&]() { return graph.Poll(); }) == Status::Ready);
                REQUIRE(graph.GetDrawableSceneRevision() == revision);
                const uint64 fullPixels = uint64{width} * height;
                const uint64 tracePixels = modes[mode] == rr::ScreenSpaceDiffuse::Half
                                               ? uint64{(width + 1) / 2} * ((height + 1) / 2)
                                               : fullPixels;
                const uint64 attachmentBytes = graph.GetAllocationReport().ScreenSpaceGiAttachmentBytes;
                const bool hasBounce = modes[mode] != rr::ScreenSpaceDiffuse::Off;
                CHECK(graph.HasDrawableScreenSpaceDiffuse() == hasBounce);
                CHECK(attachmentBytes == (hasBounce == true ? GI_BYTES_PER_TEXEL * (2 * fullPixels + tracePixels) : 0));
                const usize timedFrames = pose == 0 && mode < BEAUTY_MODE_COUNT ? TIMED_FRAMES : 0;
                StaticArray<float64, TIMED_FRAMES> timings{};
                for (usize frame = 0; frame < WARMUP_FRAMES + timedFrames; ++frame)
                {
                    if (frame >= WARMUP_FRAMES)
                    {
                        REQUIRE(rhi::ArmGpuTiming(device) == Status::Ready);
                    }
                    rhi::SubmissionToken completion;
                    REQUIRE(graph.Render(surface, VIEW_WIDTH, VIEW_HEIGHT, completion) == Status::Ready);
                    REQUIRE(wait(rhi::GetStatus(device, completion),
                                 [&]() { return rhi::GetStatus(device, completion); }) == Status::Ready);
                    if (frame >= WARMUP_FRAMES)
                    {
                        rhi::GpuTiming timing;
                        REQUIRE(rhi::GetGpuTiming(device, timing) == Status::Ready);
                        REQUIRE(timing.State == rhi::GpuTimingState::Available);
                        timings[frame - WARMUP_FRAMES] = timing.DurationNanoseconds / NANOSECONDS_PER_MILLISECOND;
                    }
                }
                if (timedFrames != 0)
                {
                    Sort(timings.GetData(), timings.GetSize(), [](float64 left, float64 right) {
                        return left < right;
                    });
                    const usize middle = timedFrames / 2;
                    const float64 median = .5 * (timings[middle - 1] + timings[middle]);
                    qInfo("Lighting Room %ux%u %s median=%.4f ms p95=%.4f ms GI attachment bytes=%llu",
                          width,
                          height,
                          names[mode],
                          median,
                          timings[P95_INDEX],
                          static_cast<unsigned long long>(attachmentBytes));
                }
                rhi::TextureHandle output;
                rhi::TextureAspect aspect;
                REQUIRE(graph.GetExport(0, output, aspect) == Status::Ready);
                OffscreenFrameReader reader;
                REQUIRE(reader.Begin(device, output, width, height) == true);
                OffscreenReadStatus read = reader.Poll();
                QElapsedTimer deadline;
                deadline.start();
                while (read == OffscreenReadStatus::Pending && deadline.elapsed() < PREPARATION_MS)
                {
                    static_cast<void>(rhi::PollLifetime(device));
                    QTest::qSleep(1);
                    read = reader.Poll();
                }
                REQUIRE(read == OffscreenReadStatus::Complete);
                frames[mode][pose] = reader.TakeImage();
                REQUIRE(frames[mode][pose].size() == extent);
            }
        }
        QImage black(extent, QImage::Format_RGB32);
        black.fill(Qt::black);
        for (usize pose = 0; pose < poses.GetSize(); ++pose)
        {
            CHECK(compare(frames[ISOLATED_OFF][pose], black) == 0);
            const float64 full = compare(frames[0][pose], frames[1][pose]);
            const float64 half = compare(frames[0][pose], frames[2][pose]);
            const float64 reconstruction = compare(frames[1][pose], frames[2][pose]);
            qInfo("Lighting Room %ux%u %s linear RGB RMS off/full=%.6f off/half=%.6f full/half=%.6f",
                  width,
                  height,
                  poses[pose].Name,
                  full,
                  half,
                  reconstruction);
            if (pose == 0)
            {
                CHECK(full > MINIMUM_OVERVIEW_SIGNAL);
                CHECK(half > MINIMUM_OVERVIEW_SIGNAL);
                CHECK(compare(frames[ISOLATED_HALF][pose], black) > MINIMUM_OVERVIEW_SIGNAL);
                CHECK(compare(frames[ISOLATED_HALF][pose], frames[2][pose]) > MINIMUM_OVERVIEW_SIGNAL);
            }
        }
        const auto centerRed = [&](usize mode) {
            return static_cast<float64>(
                linear(frames[mode][OFFSCREEN_POSE].pixelColor(extent.width() / 2, extent.height() / 2)).X);
        };
        qInfo("Lighting Room %ux%u offscreen reflector center red bounce quadrature=%.6f full=%.6f half=%.6f",
              width,
              height,
              static_cast<float64>(expectedBounce.X),
              centerRed(1) - centerRed(0),
              centerRed(2) - centerRed(0));
    }
}

TEST_CASE("The screen-space diffuse reconstruction controls distinguish leakage and missing taps",
          "[screen-space-gi][lighting-room]")
{
    constexpr usize WIDTH = 32;
    constexpr usize EVEN_EDGE = WIDTH / 2;
    constexpr usize ODD_STRIP = EVEN_EDGE - 1;
    struct Sample final
    {
        float32 Irradiance = 0;
        float32 Depth = 0;
    };
    struct Result final
    {
        float32 PeakError = 0;
        usize Missing = 0;
    };
    const auto compare = [](const StaticArray<Sample, WIDTH>& scanline, bool shouldGuide) {
        Result result;
        for (usize pixel = 0; pixel < WIDTH; ++pixel)
        {
            const usize first = (pixel / 2) * 2;
            const usize second = math::Min(first + 2, WIDTH - 2);
            const bool isMidpoint = pixel % 2 != 0;
            const float32 weight = isMidpoint == true ? .5F : 0.F;
            const float32 depth = scanline[pixel].Depth;
            const float32 left = shouldGuide == false || scanline[first].Depth == depth ? 1.F - weight : 0.F;
            const float32 right = shouldGuide == false || scanline[second].Depth == depth ? weight : 0.F;
            const float32 total = left + right;
            if (total == 0)
            {
                ++result.Missing;
            }
            const float32 irradiance =
                total > 0 ? (left * scanline[first].Irradiance + right * scanline[second].Irradiance) / total : 0.F;
            result.PeakError = math::Max(result.PeakError, math::Abs(irradiance - scanline[pixel].Irradiance));
        }
        return result;
    };
    StaticArray<Sample, WIDTH> scanline{};
    for (usize pixel = EVEN_EDGE; pixel < WIDTH; ++pixel)
    {
        scanline[pixel] = {1, 1};
    }
    CHECK(compare(scanline, false).PeakError == .5F);
    CHECK(compare(scanline, true).PeakError == 0);
    CHECK(compare(scanline, true).Missing == 0);
    for (Sample& sample : scanline)
    {
        sample.Depth = 0;
    }
    CHECK(compare(scanline, true).PeakError == .5F);
    scanline = {};
    scanline[EVEN_EDGE] = {1, 1};
    CHECK(compare(scanline, false).PeakError == .5F);
    CHECK(compare(scanline, true).PeakError == 0);
    CHECK(compare(scanline, true).Missing == 0);
    scanline = {};
    scanline[ODD_STRIP] = {1, 1};
    CHECK(compare(scanline, false).PeakError == 1);
    CHECK(compare(scanline, true).PeakError == 1);
    CHECK(compare(scanline, true).Missing == 1);
}
