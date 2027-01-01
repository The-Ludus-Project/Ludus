// Author a lamp whose glow follows its light, prepare Play from the saved World and draw it with the native player's
// renderer. Set LUDUS_FIXTURE_GLOW_CAPTURE to a directory to keep the compared frames.
#include "internal/builtin_world.h"
#include "internal/controller.h"
#include "internal/offscreen_frame_reader.h"
#include "internal/playable_world.h"
#include "internal/preview_shading.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_light_flicker.h"
#include "internal/world_renderable.h"
#include "internal/world_workspace.h"
#include "player_device.h"
#include "player_renderer.h"
#include "player_scene.h"
#include "player_switch.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/gameplay/world/light_flicker.h>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/platform/entropy.h>

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace Qt::StringLiterals;
namespace player = ludus::first_person;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace world_play = ludus::gameplay::world;

constexpr float64 SECOND_LAMP_OFFSET_METRES = 2.2;
constexpr uint32 WIDTH = 480;
constexpr uint32 HEIGHT = 270;
constexpr int32 SETTLE_TIMEOUT_MILLISECONDS = 10000;
constexpr uint32 DIP_PERCENT = 20;
constexpr uint32 FULL_PERCENT = 100;

struct PlayDevice final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    PlayDevice()
    {
        rhi::Shutdown();
        rhi::StartupInfo failure;
        const rhi::DeviceStatus started = rhi::CreateDevice({},
                                                            { .Width = WIDTH, .Height = HEIGHT },
                                                            player::MakePlayerDeviceDescription(),
                                                            Device,
                                                            Surface,
                                                            &failure);
        if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
        }
        REQUIRE(started == rhi::DeviceStatus::Ready);
    }
    ~PlayDevice()
    {
        static_cast<void>(rhi::DestroyDevice(Device));
        rhi::Shutdown();
    }
};

/// Two lamp panels of one black, emissive material before a wall, over a floor. Only their glow can change them.
QString ImportLampRoom(const QString& root, const QString& sourceRoot)
{
    const QString source = QDir(sourceRoot).filePath(u"lamps.pbrt"_s);
    QFile file(source);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes("LookAt 0 2 5  0 2 0  0 1 0\n"
                           "Camera \"perspective\" \"float fov\" [45]\nWorldBegin\n"
                           "AttributeBegin\n"
                           "Material \"diffuse\" \"rgb reflectance\" [0 0 0]\n"
                           "AreaLightSource \"diffuse\" \"rgb L\" [.6 .45 .2] \"bool twosided\" true\n"
                           "Shape \"trianglemesh\" \"point3 P\" [-1.5 2 0  -.7 2 0  -.7 2.6 0  -1.5 2.6 0]\n"
                           "\"integer indices\" [0 1 2  0 2 3]\n"
                           "AttributeEnd\n"
                           "Material \"diffuse\" \"rgb reflectance\" [.6 .5 .4]\n"
                           "Shape \"trianglemesh\" \"point3 P\" [-3 0 -3  3 0 -3  3 0 3  -3 0 3]\n"
                           "\"integer indices\" [0 1 2  0 2 3]\n"
                           "Shape \"trianglemesh\" \"point3 P\" [-3 0 -1  3 0 -1  3 4 -1  -3 4 -1]\n"
                           "\"integer indices\" [0 1 2  0 2 3]\n");
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
    QFile license(QDir(sourceRoot).filePath(u"LICENSE.txt"_s));
    REQUIRE(license.open(QIODevice::WriteOnly) == true);
    REQUIRE(license.write("CC0 synthetic fixture\n") > 0);
    license.close();
    const QString path = QDir(root).filePath(u"lamps.world.json"_s);
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tools, nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(path) == true);
    REQUIRE(workspace.ImportScene(source) == true);
    REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.CanSave() == true; }, SETTLE_TIMEOUT_MILLISECONDS) ==
            true);
    REQUIRE(workspace.Save() == true);
    REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.Dirty() == false; }, SETTLE_TIMEOUT_MILLISECONDS) ==
            true);
    workspace.StopPreview();
    return path;
}

void EditLight(WorldDocument& inoutWorld, const QString& key, const QJsonObject& values)
{
    const QJsonObject entity = inoutWorld.Entity(key);
    QJsonObject components = entity.value("components"_L1).toObject();
    QJsonObject light = components.value("light"_L1).toObject();
    for (QJsonObject::const_iterator value = values.constBegin(); value != values.constEnd(); ++value)
    {
        light.insert(value.key(), value.value());
    }
    components.insert("light"_L1, light);
    QString error;
    const bool hasEdited = inoutWorld.Edit(key, components, entity.value("name"_L1).toString(), error);
    INFO(error.toStdString());
    REQUIRE(hasEdited == true);
}

void DecodeFile(const QString& path, player::PlayableSnapshot& outSnapshot)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = file.readAll();
    REQUIRE(player::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
                outSnapshot) == true);
}

bool IsObjectOfEntity(const player::PlayableSnapshot& snapshot, usize object, const QString& entity)
{
    std::string_view key;
    REQUIRE(snapshot.Manifest.Root().Get("objects").At(object).Get("entity").String(key) == true);
    return entity == QLatin1StringView(key.data(), static_cast<qsizetype>(key.size()));
}

/// The link needs its own manifest version. Files that carry it otherwise, or name no light, are rejected.
void CheckManifestLink(const QString& constantPath,
                       const QString& linkedPath,
                       const QString& lamp,
                       const QString& light)
{
    namespace format = ludus::content::scene_format;
    const QString member = QString::fromLatin1(format::PLAYABLE_GLOW_LIGHT.data());
    player::PlayableSnapshot snapshot;
    DecodeFile(constantPath, snapshot);
    CHECK(snapshot.FixtureGlows.IsEmpty() == true);
    uint64 version = 0;
    REQUIRE(snapshot.Manifest.Root().Get("version").Integer(version) == true);
    CHECK(version < format::PLAYABLE_WORLD_FIXTURE_GLOW_VERSION);

    DecodeFile(linkedPath, snapshot);
    REQUIRE(snapshot.FixtureGlows.GetSize() == 1);
    CHECK(snapshot.FixtureGlows[0].LightSourceId == ComputeEntitySourceId(light));
    CHECK(IsObjectOfEntity(snapshot, snapshot.FixtureGlows[0].ObjectIndex, lamp) == true);
    REQUIRE(snapshot.Manifest.Root().Get("version").Integer(version) == true);
    CHECK(version == format::PLAYABLE_WORLD_FIXTURE_GLOW_VERSION);

    QFile file(linkedPath);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = file.readAll();
    const qsizetype headerEnd = bytes.indexOf('\n');
    REQUIRE(headerEnd > 0);
    const QJsonObject header = QJsonDocument::fromJson(bytes.first(headerEnd)).object();
    const auto decode = [&](const QJsonObject& edited) {
        const QByteArray candidate = QJsonDocument(edited).toJson(QJsonDocument::Compact) + bytes.sliced(headerEnd);
        player::PlayableSnapshot result;
        return player::DecodePlayableSnapshot(
            {reinterpret_cast<const uint8*>(candidate.constData()), static_cast<usize>(candidate.size())},
            result);
    };
    REQUIRE(decode(header) == true);
    QJsonObject older = header;
    older.insert("version"_L1, static_cast<int32>(format::PLAYABLE_WORLD_SESSION_AMBIENCE_VERSION));
    older.remove("voxelGrids"_L1);
    CHECK(decode(older) == false);
    const auto replaceLinks = [&](const QJsonValue& target, bool isOnEveryObject) {
        QJsonArray objects = header.value("objects"_L1).toArray();
        for (QJsonValueRef object : objects)
        {
            QJsonObject record = object.toObject();
            if (isOnEveryObject == true || record.contains(member) == true)
            {
                record.insert(member, target);
            }
            object = record;
        }
        QJsonObject edited = header;
        edited.insert("objects"_L1, objects);
        return edited;
    };
    // An unknown light, a number instead of an identifier, and a physical material.
    CHECK(decode(replaceLinks(u"1"_s, false)) == false);
    CHECK(decode(replaceLinks(1, false)) == false);
    CHECK(decode(replaceLinks(QString::number(ComputeEntitySourceId(light)), true)) == false);
}

math::Vector3 GetItemCenterWorld(const player::PlayerScene& scene, usize item)
{
    const renderer::RenderGraphItem& record = scene.Items[item];
    const renderer::MeshDescription& mesh = scene.Meshes[record.MeshIndex].Geometry;
    math::Vector3 sum{};
    for (usize index = 0; index < mesh.VertexCount; ++index)
    {
        sum = sum + math::TransformPoint(record.MeshToWorld, mesh.Positions[index]);
    }
    return sum * (1.0F / static_cast<float32>(mesh.VertexCount));
}

int32 SumChannels(QRgb pixel)
{
    return qRed(pixel) + qGreen(pixel) + qBlue(pixel);
}
/// Import and author the room: a Display-only lamp on the left with a flickering Spot Light linked to it, and an
/// unlinked copy of the lamp on the right. The light does not drive the glow yet.
void AuthorLampRoom(const QTemporaryDir& directory,
                    const QString& root,
                    QString& outRelative,
                    WorldDocument& outWorld,
                    QStringList& outLamps,
                    QString& outLight)
{
    const QString path = ImportLampRoom(root, directory.filePath(u"source"_s));
    outRelative = QFileInfo(path).fileName();
    QString error;
    REQUIRE(LoadSavedProjectWorld(root, outRelative, outWorld, error) == true);

    // The lamp becomes Display-only. Its copy, moved to the right, keeps the same material and no light.
    RenderScene imported;
    const bool hasImported = ExportCookedWorldScene(root,
                                                    outWorld,
                                                    directory.filePath(u"lamps.luscn"_s),
                                                    directory.filePath(u"lamps.json"_s),
                                                    error,
                                                    &imported);
    INFO(error.toStdString());
    REQUIRE(hasImported == true);
    for (const PreviewObject& object : imported.Objects)
    {
        if (imported.Surfaces[object.Surface].Emission != math::Vector3{})
        {
            outLamps.append(object.Id);
        }
    }
    REQUIRE(outLamps.size() == 1);
    const identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    {
        const QJsonObject entity = outWorld.Entity(outLamps[0]);
        QJsonObject placement = ReadWorldSceneSlot(entity);
        placement.insert("emission_mode"_L1, "display_only"_L1);
        REQUIRE(outWorld.Edit(outLamps[0],
                              entity.value("components"_L1).toObject(),
                              entity.value("name"_L1).toString(),
                              error,
                              &placement) == true);
        QString copy;
        REQUIRE(outWorld.DuplicateEntity(entropy, error, outLamps[0], copy) == true);
        placement.insert("position"_L1, QJsonArray{SECOND_LAMP_OFFSET_METRES, 0, 0});
        const bool hasMoved = outWorld.Edit(copy,
                                            outWorld.Entity(copy).value("components"_L1).toObject(),
                                            u"Unlinked Lamp"_s,
                                            error,
                                            &placement);
        INFO(error.toStdString());
        REQUIRE(hasMoved == true);
        outLamps.append(copy);
    }
    QString spawn;
    REQUIRE(CreateWorldObject(outWorld, entropy, u"First Person Player"_s, spawn, error) == true);
    REQUIRE(CreateWorldObject(outWorld, entropy, u"Spot Light"_s, outLight, error) == true);
    // Aim the spotlight down from the lamp, so it lights the floor and never the lamps.
    {
        const QJsonObject entity = outWorld.Entity(outLight);
        QJsonObject components = entity.value("components"_L1).toObject();
        QJsonObject transform = components.value("transform"_L1).toObject();
        transform.insert("x"_L1, -1);
        transform.insert("y"_L1, 2);
        transform.insert("z"_L1, 0);
        transform.insert("rx"_L1, -90);
        transform.insert("ry"_L1, 0);
        transform.insert("rz"_L1, 0);
        components.insert("transform"_L1, transform);
        REQUIRE(outWorld.Edit(outLight, components, u"Lamp Light"_s, error) == true);
    }
    const QJsonObject flicker{{"enabled"_L1, true},
                              {"minimumPercent"_L1, static_cast<int32>(DIP_PERCENT)},
                              {"dipsPerMinute"_L1, 30},
                              {"fadeDownMilliseconds"_L1, 80},
                              {"holdMilliseconds"_L1, 300},
                              {"recoveryMilliseconds"_L1, 180},
                              {"irregularityPercent"_L1, 0},
                              {"seed"_L1, 4}};
    EditLight(outWorld,
              outLight,
              {{"intensity"_L1, 12},
               {"range"_L1, 8},
               {"innerAngle"_L1, 25},
               {"outerAngle"_L1, 45},
               {WORLD_LIGHT_FIXTURE_MESH, outLamps[0]},
               {WORLD_LIGHT_FLICKER, flicker}});
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
/// Wait for frames of the current scene, then copy the newest one to the CPU.
QImage CaptureViewport(RenderPreview& inoutPreview)
{
    constexpr uint64 SETTLE_FRAMES = 2;
    const bool hasFrame = QTest::qWaitFor(
        [&inoutPreview]() { return inoutPreview.Frames() >= SETTLE_FRAMES && inoutPreview.HasPendingFrame() == true; },
        SETTLE_TIMEOUT_MILLISECONDS);
    renderer::ViewportFrame frame;
    renderer::ViewportImage image;
    if (hasFrame == false || inoutPreview.TakeFrame(frame, image) == false)
    {
        return {};
    }
    OffscreenFrameReader reader;
    QImage result;
    if (reader.Begin(inoutPreview.GetDevice(), image.Texture, image.Width, image.Height) == true)
    {
        OffscreenReadStatus status = OffscreenReadStatus::Pending;
        static_cast<void>(QTest::qWaitFor(
            [&]() {
                static_cast<void>(rhi::PollLifetime(inoutPreview.GetDevice()));
                status = reader.Poll();
                return status != OffscreenReadStatus::Pending;
            },
            SETTLE_TIMEOUT_MILLISECONDS));
        if (status == OffscreenReadStatus::Complete)
        {
            result = reader.TakeImage();
        }
        reader.Cancel();
    }
    inoutPreview.ReleaseFrame(frame);
    return result;
}
#endif
} // namespace

TEST_CASE("A lamp linked to a flickering light dims in Play while an unlinked lamp stays constant",
          "[editor][world][play][gpu][fixture-glow]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    REQUIRE(QDir(directory.path()).mkpath(u"project"_s) == true);
    REQUIRE(QDir(directory.path()).mkpath(u"source"_s) == true);
    const QString root = QFileInfo(directory.filePath(u"project"_s)).canonicalFilePath();
    QString relative;
    WorldDocument world;
    QStringList lamps;
    QString light;
    AuthorLampRoom(directory, root, relative, world, lamps, light);
    const identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    QString button;
    QString error;
    REQUIRE(CreateWorldObject(world, entropy, u"Cube"_s, button, error) == true);
    const auto prepareWorld = [&](const WorldDocument& document, const QString& name) {
        const QString output = directory.filePath(name);
        const bool isPrepared = PreparePlayableWorld(root, relative, document, u"raster"_s, output, nullptr, error);
        INFO(error.toStdString());
        REQUIRE(isPrepared == true);
        return output;
    };
    {
        // The scene omits a disabled light. Its lamp is dark rather than left at the authored glow.
        WorldDocument disabled = world;
        EditLight(disabled, light, {{"enabled"_L1, false}, {WORLD_LIGHT_FIXTURE_GLOW, true}});
        player::PlayableSnapshot snapshot;
        DecodeFile(prepareWorld(disabled, u"disabled.luplay"_s), snapshot);
        REQUIRE(snapshot.FixtureGlows.GetSize() == 1);
        player::PlayerScene scene;
        REQUIRE(scene.Build(snapshot) == true);
        CHECK(scene.Items[snapshot.FixtureGlows[0].ObjectIndex].DisplayEmissionScale == 0);
        CHECK(scene.SampleFixtureGlow() == false);
    }
    REQUIRE(world.Attach(button, error, u"onInteract"_s) == true);
    {
        const QJsonObject entity = world.Entity(button);
        QJsonObject components = entity.value("components"_L1).toObject();
        QJsonObject rule = components.value("onInteract"_L1).toObject();
        rule.insert("light"_L1, light);
        components.insert("onInteract"_L1, rule);
        // Keep the switch out of the view.
        QJsonObject transform = components.value("transform"_L1).toObject();
        transform.insert("y"_L1, -5);
        components.insert("transform"_L1, transform);
        REQUIRE(world.Edit(button, components, u"Lamp Switch"_s, error) == true);
    }
    const QString constantOutput = prepareWorld(world, u"constant.luplay"_s);
    EditLight(world, light, {{WORLD_LIGHT_FIXTURE_GLOW, true}});
    const QString linkedOutput = prepareWorld(world, u"linked.luplay"_s);
    CheckManifestLink(constantOutput, linkedOutput, lamps[0], light);

    PlayDevice session;
    // Measured frames of one prepared World, in the order they were drawn.
    struct Playback final
    {
        QImage Full;
        QImage Dip;
        QImage SoughtFull;
        QImage Off;
        QImage Restored;
        QPoint LinkedLamp;
        QPoint ConstantLamp;
        uint64 ShadowRevision = 0;
    };
    const auto play = [&](const QString& output, Playback& outPlayback) {
        player::PlayableSnapshot snapshot;
        DecodeFile(output, snapshot);
        player::PlayerScene scene;
        REQUIRE(scene.Build(snapshot) == true);
        player::PlayerSwitches switches;
        REQUIRE(switches.Open(snapshot, scene) == true);
        usize linkedItem = scene.Items.GetSize();
        usize constantItem = scene.Items.GetSize();
        for (usize item = 0; item < scene.Items.GetSize(); ++item)
        {
            linkedItem = IsObjectOfEntity(snapshot, item, lamps[0]) == true ? item : linkedItem;
            constantItem = IsObjectOfEntity(snapshot, item, lamps[1]) == true ? item : constantItem;
        }
        REQUIRE(linkedItem < scene.Items.GetSize());
        REQUIRE(constantItem < scene.Items.GetSize());
        // A fixed camera before both lamps, on the side away from the wall, with the floor in view.
        const math::Vector3 linkedWorld = GetItemCenterWorld(scene, linkedItem);
        const math::Vector3 constantWorld = GetItemCenterWorld(scene, constantItem);
        const math::Vector3 middleWorld = (linkedWorld + constantWorld) * 0.5F;
        float32 wallZ = middleWorld.Z;
        for (usize item = 0; item < scene.Items.GetSize(); ++item)
        {
            const float32 z = GetItemCenterWorld(scene, item).Z;
            wallZ = math::Abs(z - middleWorld.Z) > math::Abs(wallZ - middleWorld.Z) ? z : wallZ;
        }
        constexpr float32 EYE_DISTANCE_METRES = 4;
        constexpr float32 AIM_BELOW_LAMPS_METRES = 0.8F;
        constexpr float32 NEAR_METRES = 0.1F;
        constexpr float32 FAR_METRES = 100;
        constexpr float32 FIELD_OF_VIEW_RADIANS = 1;
        renderer::ViewDescription view;
        view.CameraPosition =
            middleWorld + math::Vector3{0, 0, wallZ < middleWorld.Z ? EYE_DISTANCE_METRES : -EYE_DISTANCE_METRES};
        const math::Vector3 targetWorld = middleWorld - math::Vector3{0, AIM_BELOW_LAMPS_METRES, 0};
        REQUIRE(math::TryNormalize(targetWorld - view.CameraPosition, view.CameraForward) == math::MathStatus::Success);
        view.OrthographicCamera = false;
        view.Depth = renderer::DepthConvention::ReverseZ;
        view.InfiniteFar = false;
        math::Matrix4 worldToView;
        math::Matrix4 viewToClip;
        REQUIRE(math::TryLookAt(view.CameraPosition, targetWorld, {0, 1, 0}, worldToView) == math::MathStatus::Success);
        REQUIRE(math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS,
                                             static_cast<float32>(WIDTH) / static_cast<float32>(HEIGHT),
                                             NEAR_METRES,
                                             FAR_METRES,
                                             viewToClip) == math::MathStatus::Success);
        view.WorldToClip = viewToClip * worldToView;
        const auto project = [&view](math::Vector3 positionWorld) {
            const math::Vector4 clip =
                view.WorldToClip * math::Vector4{positionWorld.X, positionWorld.Y, positionWorld.Z, 1};
            return QPoint(static_cast<int32>((clip.X / clip.W + 1) * 0.5F * static_cast<float32>(WIDTH)),
                          static_cast<int32>((1 - clip.Y / clip.W) * 0.5F * static_cast<float32>(HEIGHT)));
        };
        outPlayback.LinkedLamp = project(linkedWorld);
        outPlayback.ConstantLamp = project(constantWorld);

        player::PlayerRenderer display;
        REQUIRE(display.Open(session.Device) == true);
        REQUIRE(display.Resize(WIDTH, HEIGHT) == true);
        const auto read = [&]() {
            rhi::TextureHandle texture;
            rhi::TextureAspect aspect;
            constexpr uint32 MAX_RESOURCES = 64;
            uint32 resource = 0;
            while (resource < MAX_RESOURCES &&
                   display.GetGraph().GetExport(resource, texture, aspect) != rhi::RasterStatus::Ready)
            {
                ++resource;
            }
            REQUIRE(resource < MAX_RESOURCES);
            QImage image(static_cast<int32>(WIDTH), static_cast<int32>(HEIGHT), QImage::Format_RGBA8888);
            // The player's device admits small transfers, so copy a band of rows at a time.
            constexpr uint32 BAND_ROWS = 30;
            static_assert(HEIGHT % BAND_ROWS == 0);
            const usize rowBytes = static_cast<usize>(image.bytesPerLine());
            for (uint32 row = 0; row < HEIGHT; row += BAND_ROWS)
            {
                rhi::ReadbackTicket ticket;
                rhi::RasterStatus status =
                    rhi::RequestTextureReadback(session.Device,
                                                texture,
                                                { .X = 0, .Y = row, .Width = WIDTH, .Height = BAND_ROWS },
                                                rowBytes,
                                                ticket);
                REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending));
                REQUIRE(QTest::qWaitFor(
                            [&]() {
                                static_cast<void>(rhi::PollLifetime(session.Device));
                                status = rhi::GetStatus(session.Device, ticket);
                                return status != rhi::RasterStatus::Pending;
                            },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
                REQUIRE(rhi::CopyReadback(session.Device,
                                          ticket,
                                          image.scanLine(static_cast<int32>(row)),
                                          rowBytes * BAND_ROWS) == rhi::RasterStatus::Ready);
                static_cast<void>(rhi::Release(session.Device, ticket));
            }
            return image.convertToFormat(QImage::Format_RGB32);
        };
        const auto draw = [&](float64 seconds, bool hasSwitched = false) {
            // The player's frame order: lights first, then the lamps that follow them.
            bool hasLightChange = scene.SampleLightFlicker(seconds) == true || hasSwitched == true;
            hasLightChange = scene.SampleFixtureGlow() == true || hasLightChange == true;
            REQUIRE(display.Update(scene, view, 1, hasLightChange) == rhi::RasterStatus::Ready);
            REQUIRE(display.Present(session.Surface) == rhi::RasterStatus::Ready);
            return read();
        };

        // Full brightness at the start, and the first instant at the bottom of a dip, on both frame cadences.
        REQUIRE(scene.LightFlickers.GetSize() == 1);
        const usize lightIndex = scene.LightFlickers[0].LightIndex;
        const float32 authoredIntensity = scene.Lights[lightIndex].Intensity;
        constexpr float32 DIP_SCALE = static_cast<float32>(DIP_PERCENT) / static_cast<float32>(FULL_PERCENT);
        constexpr uint32 SLOW_FRAMES_PER_SECOND = 30;
        constexpr uint32 FAST_FRAMES_PER_SECOND = 120;
        constexpr uint32 SEARCH_SECONDS = 10;
        StaticArray<float64, 2> dipSeconds{};
        const StaticArray<uint32, 2> cadences{{SLOW_FRAMES_PER_SECOND, FAST_FRAMES_PER_SECOND}};
        for (usize cadence = 0; cadence < cadences.GetSize(); ++cadence)
        {
            for (uint32 frame = 0; frame < SEARCH_SECONDS * cadences[cadence]; ++frame)
            {
                const float64 seconds = static_cast<float64>(frame) / static_cast<float64>(cadences[cadence]);
                static_cast<void>(scene.SampleLightFlicker(seconds));
                static_cast<void>(scene.SampleFixtureGlow());
                if (scene.Lights[lightIndex].RasterIntensityMultiplier == DIP_SCALE)
                {
                    dipSeconds[cadence] = seconds;
                    break;
                }
            }
            REQUIRE(dipSeconds[cadence] > 0);
        }

        outPlayback.Full = draw(0);
        const renderer::RenderGraphReport before = display.GetReport();
        const renderer::SkyVisibilityReport shadowsBefore = display.GetSkyVisibility();
        outPlayback.Dip = draw(dipSeconds[0]);
        // The faster cadence lands on the same plateau, where the picture does not depend on the frame rate.
        CHECK(draw(dipSeconds[1]) == outPlayback.Dip);
        // Seek backward, then forward again.
        outPlayback.SoughtFull = draw(0);
        CHECK(draw(dipSeconds[0]) == outPlayback.Dip);
        // Dips and seeks keep the completed shadow maps.
        CHECK(display.GetSkyVisibility().Revision == shadowsBefore.Revision);

        // The Switch turns the light off and on through its own command.
        static_cast<void>(draw(0));
        const player::SwitchProbe probe{ .Decision = player::SwitchDecision::Ready };
        REQUIRE(switches.Stage(probe, 1, scene) == true);
        outPlayback.Off = draw(0, true);
        switches.Finish(true, scene);
        CHECK(scene.Lights[lightIndex].Intensity == 0);
        REQUIRE(switches.Stage(probe, 2, scene) == true);
        outPlayback.Restored = draw(0, true);
        switches.Finish(true, scene);
        CHECK(scene.Lights[lightIndex].Intensity == authoredIntensity);

        // Only per-object data changed: no geometry or light list was made again.
        const renderer::RenderGraphReport after = display.GetReport();
        CHECK(after.Resources.CreatedMeshes == before.Resources.CreatedMeshes);
        CHECK(after.Resources.UpdatedMeshes == before.Resources.UpdatedMeshes);
        CHECK(after.Resources.MeshLightPolygons == 0);
        CHECK(after.Resources.MeshLightShadowCasters == 0);
        CHECK(after.Resources.MeshLightBytes == before.Resources.MeshLightBytes);
        outPlayback.ShadowRevision = display.GetSkyVisibility().Revision;

        const QString capture = qEnvironmentVariable("LUDUS_FIXTURE_GLOW_CAPTURE");
        if (capture.isEmpty() == false)
        {
            REQUIRE(QDir().mkpath(capture) == true);
            const QString stem = QDir(capture).filePath(QFileInfo(output).completeBaseName());
            CHECK(outPlayback.Full.save(stem + u"-full.png"_s) == true);
            CHECK(outPlayback.Dip.save(stem + u"-dip.png"_s) == true);
            CHECK(outPlayback.Off.save(stem + u"-off.png"_s) == true);
            CHECK(outPlayback.Restored.save(stem + u"-restored.png"_s) == true);
        }
    };
    Playback constant;
    play(constantOutput, constant);
    Playback linked;
    play(linkedOutput, linked);

    const auto sum = [](const QImage& image, QPoint pixel) {
        REQUIRE(image.valid(pixel) == true);
        return SumChannels(image.pixel(pixel));
    };
    const int32 authoredGlow = sum(constant.Full, constant.LinkedLamp);
    REQUIRE(authoredGlow > 0);
    // Without the option both lamps keep their glow while the light dips or is off.
    CHECK(sum(constant.Dip, constant.LinkedLamp) == authoredGlow);
    CHECK(sum(constant.Off, constant.LinkedLamp) == authoredGlow);
    CHECK(sum(constant.Full, constant.ConstantLamp) == authoredGlow);
    CHECK(constant.Dip != constant.Full);
    CHECK(constant.Off != constant.Full);
    // A Switch prepares shadows for its changed light. The lamp that follows it adds no further shadow work.
    CHECK(linked.ShadowRevision == constant.ShadowRevision);
    // With it, the linked lamp starts at the authored glow, dims with the light and goes dark with the switch.
    CHECK(linked.Full == constant.Full);
    CHECK(sum(linked.Dip, linked.LinkedLamp) < authoredGlow);
    CHECK(sum(linked.Dip, linked.LinkedLamp) > 0);
    CHECK(sum(linked.Off, linked.LinkedLamp) == 0);
    for (const QImage* image : {&linked.Full, &linked.Dip, &linked.Off, &linked.Restored})
    {
        CHECK(sum(*image, linked.ConstantLamp) == authoredGlow);
    }
    CHECK(linked.SoughtFull == linked.Full);
    CHECK(linked.Restored == linked.Full);
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
TEST_CASE("The Lit viewport shows a lamp dark while the light that drives its glow is off",
          "[editor][world][viewport][offscreen][gpu][fixture-glow]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    REQUIRE(QDir(directory.path()).mkpath(u"project"_s) == true);
    REQUIRE(QDir(directory.path()).mkpath(u"source"_s) == true);
    const QString root = QFileInfo(directory.filePath(u"project"_s)).canonicalFilePath();
    QString relative;
    WorldDocument world;
    QStringList lamps;
    QString light;
    AuthorLampRoom(directory, root, relative, world, lamps, light);
    EditLight(world, light, {{WORLD_LIGHT_FIXTURE_GLOW, true}});

    RenderPreview preview;
    RenderScene scene;
    const auto show = [&]() {
        QString error;
        const bool hasExported = ExportCookedWorldScene(root,
                                                        world,
                                                        directory.filePath(u"viewport.luscn"_s),
                                                        directory.filePath(u"viewport.json"_s),
                                                        error,
                                                        &scene);
        INFO(error.toStdString());
        REQUIRE(hasExported == true);
        REQUIRE(preview.SetScene(scene) == true);
    };
    const auto sumLamp = [&](const QImage& image, const QString& lamp) {
        math::Aabb3 boundsWorld;
        REQUIRE(scene.TryGetBounds(lamp, boundsWorld) == true);
        const math::Vector3 centerWorld = (boundsWorld.Min + boundsWorld.Max) * 0.5F;
        renderer::ViewDescription view;
        QString error;
        REQUIRE(preview.DescribeView(static_cast<uint32>(image.width()),
                                     static_cast<uint32>(image.height()),
                                     view,
                                     error) == true);
        const math::Vector4 clip = view.WorldToClip * math::Vector4{centerWorld.X, centerWorld.Y, centerWorld.Z, 1};
        const QPoint pixel(static_cast<int32>((clip.X / clip.W + 1) * 0.5F * static_cast<float32>(image.width())),
                           static_cast<int32>((1 - clip.Y / clip.W) * 0.5F * static_cast<float32>(image.height())));
        REQUIRE(image.valid(pixel) == true);
        return SumChannels(image.pixel(pixel));
    };
    show();
    preview.Resize(static_cast<int32>(WIDTH), static_cast<int32>(HEIGHT));
    REQUIRE(preview.Start() == true);
    if (preview.AdmitOffscreenDevice() == false)
    {
        SKIP("[capability-unavailable:portable-raster] No Vulkan device on this host");
    }
    preview.SetShading(PreviewShading::Lit);
    const QImage lit = CaptureViewport(preview);
    REQUIRE(lit.isNull() == false);
    const int32 authoredGlow = sumLamp(lit, lamps[0]);
    REQUIRE(authoredGlow > 0);
    CHECK(sumLamp(lit, lamps[1]) == authoredGlow);

    EditLight(world, light, {{"enabled"_L1, false}});
    show();
    const QImage dark = CaptureViewport(preview);
    REQUIRE(dark.isNull() == false);
    CHECK(sumLamp(dark, lamps[0]) == 0);
    CHECK(sumLamp(dark, lamps[1]) == authoredGlow);

    // Without the option, the same disabled light leaves the lamp bright.
    EditLight(world, light, {{WORLD_LIGHT_FIXTURE_GLOW, false}});
    show();
    const QImage constant = CaptureViewport(preview);
    REQUIRE(constant.isNull() == false);
    CHECK(sumLamp(constant, lamps[0]) == authoredGlow);
    preview.Stop();
}
#endif
