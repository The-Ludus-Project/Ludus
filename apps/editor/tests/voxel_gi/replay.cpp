// Explicit World viewport and native Play replay. Nothing is run by the normal Editor test shards.
#include "editor_renderer_static.h"
#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/render_graph_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "player_renderer.h"
#include "renderer_composite.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <new>

namespace ludus::editor::tests
{
namespace
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace host = render_graph_packages::editor_renderer_static;
namespace voxel = content::voxel;
using Status = rhi::RasterStatus;

constexpr uint32 WIDTH = 160;
constexpr uint32 HEIGHT = 96;
constexpr uint32 HOLD_FRAMES = 40;
constexpr uint32 MOTION_END = 4;
constexpr uint32 SUN_CHANGE = MOTION_END + 1;
constexpr uint32 GRID_EDIT = SUN_CHANGE + 1;
constexpr uint32 REFERENCE_FRAMES = 128;
constexpr uint32 TIMEOUT_MILLISECONDS = 180000;
constexpr usize MEBIBYTE = 1024 * 1024;
constexpr usize RESERVOIR_BYTES = 128;
constexpr usize OUTPUT_BYTES = WIDTH * HEIGHT * 4 * sizeof(uint32);

struct StudyDevice final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    StudyDevice()
    {
        rhi::Shutdown();
        rhi::DeviceDescription settings;
        settings.Required.PortableRaster = true;
        settings.Required.Compute = true;
        settings.EnableGpuTiming = true;
        settings.Storage.ResourcesPerKind = 4096;
        settings.Storage.BindingDescriptors = 32768;
        settings.Storage.HostBytes = 256 * MEBIBYTE;
        settings.Storage.ResourceBytes = 2048 * MEBIBYTE;
        REQUIRE(rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, settings, Device, Surface) ==
                rhi::DeviceStatus::Ready);
    }
    ~StudyDevice()
    {
        static_cast<void>(rhi::DestroyDevice(Device));
        rhi::Shutdown();
    }
};

void WriteFile(const QString& name, const QByteArray& data)
{
    QFile file(name);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(data) == data.size());
}

void MakeWorld(const QDir& project, bool isEdited, RenderScene& outScene)
{
    voxel::VoxelGrid grid;
    REQUIRE(voxel::TryParseVoxelSource(R"({
        "format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 1, "size": [16,16,16],
        "palette": [{"baseColor":[205,205,205]}, {"baseColor":[255,150,95]},
                    {"baseColor":[0,0,255],"emission":1}],
        "boxes": [
            {"minimum":[0,0,0],"maximum":[16,1,16],"material":1},
            {"minimum":[0,1,0],"maximum":[16,10,1],"material":1},
            {"minimum":[5,1,5],"maximum":[7,7,7],"material":2},
            {"minimum":[11,1,3],"maximum":[13,2,4],"material":3}
        ]
    })",
                                       grid)
                .IsSuccess() == true);
    if (isEdited == true)
    {
        for (uint32 y = 1; y <= 4; ++y)
        {
            for (uint32 x = 8; x <= 13; ++x)
            {
                grid.Cells[voxel::GetVoxelCellIndex(grid, x, y, 8)] = 1;
            }
        }
    }
    Array<uint8> cooked;
    REQUIRE(voxel::TryCookVoxelGrid(grid, cooked).IsSuccess() == true);
    WriteFile(project.filePath(u"room.luvox"_s),
              QByteArray::fromRawData(reinterpret_cast<const char*>(cooked.GetData()),
                                      static_cast<qsizetype>(cooked.GetSize())));
    QString error;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(u"world.schema.json"_s, schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    SequentialEntropy entropy;
    entropy.NextByte = 1;
    const identity::EntropySource source = MakeSequentialEntropySource(entropy);
    QString key;
    REQUIRE(CreateWorldObject(world, source, u"Voxel Grid"_s, key, error) == true);
    const QJsonObject entity = world.Entity(key);
    QJsonObject components = entity.value("components"_L1).toObject();
    QJsonObject values = components.value(GetVoxelComponentId()).toObject();
    values.insert("asset"_L1, u"room.luvox"_s);
    components.insert(GetVoxelComponentId(), values);
    REQUIRE(world.Edit(key, components, entity.value("name"_L1).toString(), error) == true);
    QString sun;
    REQUIRE(CreateWorldObject(world, source, u"Directional Light"_s, sun, error) == true);
    const bool isLoaded = RenderScene::Load(project.path(), world, outScene, error, false);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(outScene.Voxels.size() == 1);
    REQUIRE(outScene.AuthoredLights.Count == 1);
}

rr::ViewDescription MakeCamera(uint32 state)
{
    rr::ViewDescription view;
    view.CameraPosition = {7 + 0.5F * static_cast<float32>(qMin(state, MOTION_END)), 7, 20};
    math::Matrix4 worldToView;
    REQUIRE(math::TryLookAt(view.CameraPosition, {8, 3, 5}, {0, 1, 0}, worldToView) == math::MathStatus::Success);
    math::Matrix4 viewToClip;
    constexpr float32 ASPECT = static_cast<float32>(WIDTH) / HEIGHT;
    REQUIRE(math::TryPerspectiveReverseZ(0.82F, ASPECT, 0.1F, 100.F, viewToClip) == math::MathStatus::Success);
    for (math::Vector4& column : viewToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    view.WorldToClip = viewToClip * worldToView;
    return view;
}

void ExtractWorld(const RenderScene& room, uint32 state, RenderGraphExtraction& outExtraction)
{
    RenderScene scene = room;
    rr::DirectLight& sun = scene.AuthoredLights.Lights[0];
    sun.Intensity = 8;
    sun.Color = {1, 0.9F, 0};
    sun.Direction = {state < SUN_CHANGE ? 0.6F : -0.6F, -1, -0.35F};
    QString error;
    const bool isExtracted = MakeRenderGraphExtraction(scene,
                                                       MakeCamera(state),
                                                       state + 1,
                                                       outExtraction,
                                                       error,
                                                       {},
                                                       RenderGraphMaterialSource::World,
                                                       true);
    INFO(error.toStdString());
    REQUIRE(isExtracted == true);
    REQUIRE(outExtraction.Items.isEmpty() == true);
    REQUIRE(outExtraction.ShaderInputs.Voxels.GetSize() == 1);
    outExtraction.ContentRevision = state + 1;
}

math::Vector3d Widen(math::Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

math::Vector3d Normalize(math::Vector3d value)
{
    return value * (1.0 / std::sqrt(math::Dot(value, value)));
}

math::Vector3d DecodeColor(const voxel::VoxelMaterial& material)
{
    constexpr float32 MAXIMUM = content::voxel_format::UNORM_MAXIMUM;
    return Widen({math::DecodeSrgb(material.Red / MAXIMUM),
                  math::DecodeSrgb(material.Green / MAXIMUM),
                  math::DecodeSrgb(material.Blue / MAXIMUM)});
}

// Independent double-precision quadrature on the CPU provider. Uniform area on the tangent disk
// lifts to cosine-weighted directions. Compare a sparse regular grid in every changed view.
math::Vector3d IntegrateBounce(const rr::SceneShaderInputs& inputs, const rr::VoxelInteraction& receiver)
{
    constexpr float64 BIAS_METRES = 1e-4;
    constexpr float64 FAR_METRES = 100;
    constexpr uint32 RINGS = 128;
    constexpr uint32 SECTORS = 128;
    const math::Vector3d normalWorld = receiver.NormalWorld;
    const math::Vector3d tangentWorld = normalWorld.X == 0 ? math::Vector3d{1, 0, 0} : math::Vector3d{0, 1, 0};
    const math::Vector3d bitangentWorld = math::Cross(normalWorld, tangentWorld);
    const math::Vector3d originWorld = receiver.PositionWorld + normalWorld * BIAS_METRES;
    const rr::DirectLight& sun = inputs.Lights[0];
    const math::Vector3d towardSunWorld = Normalize(-Widen(sun.Direction));
    const math::Vector3d intensity = Widen(sun.Color) * static_cast<float64>(sun.Intensity);
    const Array<voxel::VoxelMaterial>& palette = inputs.Voxels[0].AssetOrNull->GetPalette();
    math::Vector3d sum{};
    for (uint32 ring = 0; ring < RINGS; ++ring)
    {
        const float64 radiusSquared = (ring + 0.5) / RINGS;
        for (uint32 sector = 0; sector < SECTORS; ++sector)
        {
            const float64 angle = math::kTau * (sector + 0.5) / SECTORS;
            const math::Vector3d directionWorld =
                normalWorld * std::sqrt(1 - radiusSquared) +
                (tangentWorld * std::cos(angle) + bitangentWorld * std::sin(angle)) * std::sqrt(radiusSquared);
            rr::VoxelInteraction hit;
            if (rr::TryTraceVoxels(inputs.Voxels, {originWorld, directionWorld, 0, FAR_METRES}, hit) == false)
            {
                continue;
            }
            const voxel::VoxelMaterial& material = palette[hit.Hit.Material - 1];
            const math::Vector3d color = DecodeColor(material);
            sum = sum + color * static_cast<float64>(material.EmissionNits);
            const float64 cosine = math::Dot(hit.NormalWorld, towardSunWorld);
            const rr::VoxelQueryRay shadow{hit.PositionWorld + hit.NormalWorld * BIAS_METRES,
                                           towardSunWorld,
                                           0,
                                           FAR_METRES};
            if (cosine > 0 && rr::IsVoxelOccluded(inputs.Voxels, shadow) == false)
            {
                sum = sum + math::Hadamard(color, intensity) * (cosine / math::kPi);
            }
        }
    }
    return math::Hadamard(sum, DecodeColor(palette[receiver.Hit.Material - 1])) * (1.0 / (RINGS * SECTORS));
}

QJsonArray MeasureOracle(const RenderGraphExtraction& extraction)
{
    math::Matrix4 clipToWorld;
    REQUIRE(math::TryInverse(extraction.View.WorldToClip, clipToWorld) == math::MathStatus::Success);
    const math::Vector3d eyeWorld = Widen(extraction.View.CameraPosition);
    QJsonArray probes;
    constexpr uint32 SPACING = 16;
    for (uint32 y = SPACING / 2; y < HEIGHT; y += SPACING)
    {
        for (uint32 x = SPACING / 2; x < WIDTH; x += SPACING)
        {
            const math::Vector4 positionClip{2 * (static_cast<float32>(x) + 0.5F) / WIDTH - 1,
                                             1 - 2 * (static_cast<float32>(y) + 0.5F) / HEIGHT,
                                             0,
                                             1};
            const math::Vector4 point = clipToWorld * positionClip;
            const math::Vector3d directionWorld =
                Normalize(Widen({point.X, point.Y, point.Z}) * (1.0 / static_cast<float64>(point.W)) - eyeWorld);
            rr::VoxelInteraction hit;
            const rr::SceneShaderInputs& inputs = extraction.ShaderInputs;
            if (rr::TryTraceVoxels(inputs.Voxels, {eyeWorld, directionWorld, 0, 100}, hit) == true)
            {
                const math::Vector3d rgb = IntegrateBounce(inputs, hit);
                probes.append(QJsonArray{static_cast<int32>(x), static_cast<int32>(y), rgb.X, rgb.Y, rgb.Z});
            }
        }
    }
    REQUIRE(probes.isEmpty() == false);
    return probes;
}

QJsonObject ReadTimings(rhi::DeviceHandle device)
{
    rhi::GpuTiming frame;
    rhi::GpuPassTimings passes;
    QElapsedTimer timer;
    timer.start();
    do
    {
        static_cast<void>(rhi::PollLifetime(device));
        REQUIRE(rhi::GetGpuTiming(device, frame) == Status::Ready);
        REQUIRE(rhi::GetGpuPassTimings(device, passes) == Status::Ready);
        if (frame.State != rhi::GpuTimingState::Pending && passes.State != rhi::GpuTimingState::Pending)
        {
            break;
        }
        QThread::msleep(1);
    } while (timer.elapsed() < TIMEOUT_MILLISECONDS);
    REQUIRE(frame.State == rhi::GpuTimingState::Available);
    REQUIRE(passes.State == rhi::GpuTimingState::Available);
    REQUIRE(passes.Count > 0);
    REQUIRE(passes.DroppedPasses == 0);
    QJsonArray durations;
    QJsonArray names;
    for (usize i = 0; i < passes.Count; ++i)
    {
        const rhi::GpuPassTiming& pass = passes.Passes[i];
        REQUIRE(pass.Timing.State == rhi::GpuTimingState::Available);
        durations.append(pass.Timing.DurationNanoseconds);
        names.append(QString::fromUtf8(pass.InnerScope.Name.GetData()));
    }
    return {{"frame_ns"_L1, frame.DurationNanoseconds}, {"passes_ns"_L1, durations}, {"names"_L1, names}};
}

usize ReadFrame(rhi::DeviceHandle device, const rr::RenderGraph& graph, uint32 resource, QFile& inoutFrames)
{
    rhi::BufferHandle buffer;
    usize bytes = 0;
    REQUIRE(graph.GetPersistentBuffer(resource, buffer, bytes) == Status::Ready);
    constexpr usize OFFSET = WIDTH * HEIGHT * RESERVOIR_BYTES;
    REQUIRE(bytes >= OFFSET + OUTPUT_BYTES);
    rhi::ReadbackTicket ticket;
    Status status = rhi::RequestBufferReadback(device, buffer, OFFSET, OUTPUT_BYTES, ticket);
    QElapsedTimer timer;
    timer.start();
    while (status == Status::Pending && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QThread::msleep(1);
        status = rhi::GetStatus(device, ticket);
    }
    REQUIRE(status == Status::Ready);
    QByteArray pixels(OUTPUT_BYTES, Qt::Uninitialized);
    REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(pixels.data()), OUTPUT_BYTES) == Status::Ready);
    REQUIRE(rhi::Release(device, ticket) == Status::Ready);
    REQUIRE(inoutFrames.write(pixels) == pixels.size());
    return bytes - OUTPUT_BYTES;
}

const rr::RenderGraph* PresentWorld(RenderGraphPreview& inoutPreview, uint64 revision)
{
    const uint64 previous = inoutPreview.GetPresentedRender().Serial;
    if (previous != 0)
    {
        REQUIRE(inoutPreview.Step() == true);
    }
    QElapsedTimer timer;
    timer.start();
    do
    {
        inoutPreview.Tick();
        if (inoutPreview.GetPresentedRevision() == revision && inoutPreview.GetPresentedRender().Serial > previous)
        {
            if (previous == 0)
            {
                inoutPreview.SetPaused(true);
            }
            return inoutPreview.GetPresentedGraphOrNull();
        }
        QThread::msleep(1);
    } while (timer.elapsed() < TIMEOUT_MILLISECONDS && inoutPreview.WasExtractionRejected(revision) == false);
    return nullptr;
}

void Replay(const StudyDevice& device,
            const QDir& directory,
            const QString& variant,
            bool isPlay,
            const RenderScene& room,
            const RenderScene& edited)
{
    const bool isReference = variant == "reference"_L1;
    const QString prefix = directory.filePath(variant + (isPlay == true ? u"/play"_s : u"/world"_s));
    const QString runtime = directory.filePath(variant + u"/voxel_gi.lurgrt"_s);
    QFile file(runtime);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = file.readAll();
    core::UniquePtr<rr::RenderGraphPackage> packageOrNull;
    packageOrNull.Reset(new (std::nothrow) rr::RenderGraphPackage);
    REQUIRE(packageOrNull.Get() != nullptr);
    REQUIRE(packageOrNull->Decode({reinterpret_cast<const uint8*>(bytes.constData()),
                                   static_cast<usize>(bytes.size())}) == rr::RenderGraphPackageStatus::Ready);
    const rr::RenderGraphPlan plan = packageOrNull->GetPlan();
    uint32 resource = 0;
    uint32 buffers = 0;
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        if (plan.Resources[i].Kind == content::render_graph_format::Aspect::Buffer)
        {
            resource = static_cast<uint32>(i);
            ++buffers;
        }
    }
    REQUIRE(buffers == 1);
    QFile frames(prefix + u".bin"_s);
    REQUIRE(frames.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    RenderGraphExtraction extraction;
    first_person::PlayerScene playerScene;
    first_person::PlayerRenderer player;
    RenderGraphPreview preview({host::INTERFACE_IDENTITY.GetData(), host::INTERFACE_IDENTITY.GetSize()},
                               shaders::renderer_composite::Vertex(),
                               shaders::renderer_composite::Fragment());
    if (isPlay == true)
    {
        REQUIRE(player.Open(device.Device) == true);
        REQUIRE(player.UseCookedGraph(Move(packageOrNull)) == true);
        REQUIRE(player.Resize(WIDTH, HEIGHT) == true);
    }
    else
    {
        REQUIRE(preview.Attach(device.Device, device.Surface) == true);
        preview.SetReferenceSize({WIDTH, HEIGHT});
    }
    QJsonArray records;
    QJsonArray oracle;
    usize historyBytes = 0;
    for (uint32 state = 0; state <= GRID_EDIT; ++state)
    {
        CAPTURE(state);
        const bool isCameraOnly = state > 0 && state <= MOTION_END;
        if (isCameraOnly == true)
        {
            extraction.View = MakeCamera(state);
            extraction.Revision = state + 1;
        }
        else
        {
            ExtractWorld(state == GRID_EDIT ? edited : room, state, extraction);
        }
        if (isReference == true)
        {
            oracle.append(MeasureOracle(extraction));
        }
        if (isPlay == true)
        {
            // Supply the same cooked grid at the player scene boundary. The normal .luplay
            // triangle conversion would otherwise measure a different provider.
            playerScene.Inputs = extraction.ShaderInputs;
            REQUIRE(player.Update(playerScene, extraction.View, state == GRID_EDIT ? 2 : 1, state == SUN_CHANGE) ==
                    Status::Ready);
        }
        else if (isCameraOnly == true)
        {
            preview.SetCamera(extraction.View, extraction.Revision);
        }
        else
        {
            preview.SetExtraction(extraction);
            if (state == 0)
            {
                REQUIRE(preview.Load(runtime) == RenderGraphPreviewLoad::Staged);
            }
        }
        const uint32 count =
            isReference == true ? REFERENCE_FRAMES : (state > 0 && state < MOTION_END ? 1 : HOLD_FRAMES);
        for (uint32 frame = 0; frame < count; ++frame)
        {
            CAPTURE(frame);
            if (isReference == false)
            {
                REQUIRE(rhi::ArmGpuTiming(device.Device) == Status::Ready);
                REQUIRE(rhi::ArmGpuPassTimings(device.Device) == Status::Ready);
            }
            const rr::RenderGraph* graphOrNull = nullptr;
            if (isPlay == true)
            {
                QElapsedTimer timer;
                timer.start();
                Status presented = player.Present(device.Surface);
                while (presented == Status::NotReady && timer.elapsed() < TIMEOUT_MILLISECONDS)
                {
                    QThread::msleep(1);
                    presented = player.Present(device.Surface);
                }
                REQUIRE(presented == Status::Ready);
                graphOrNull = &player.GetGraph();
            }
            else
            {
                graphOrNull = PresentWorld(preview, extraction.Revision);
            }
            INFO(preview.GetStatus().toStdString());
            REQUIRE(graphOrNull != nullptr);
            REQUIRE(graphOrNull->GetSubmittedRaySamples() == frame + 1);
            QJsonObject record = isReference == true ? QJsonObject{} : ReadTimings(device.Device);
            record.insert("state"_L1, static_cast<int32>(state));
            records.append(record);
            const usize allocated = ReadFrame(device.Device, *graphOrNull, resource, frames);
            REQUIRE((historyBytes == 0 || historyBytes == allocated));
            historyBytes = allocated;
        }
        if (isPlay == false && isReference == false)
        {
            REQUIRE(preview.GetImage().save(prefix + QString::number(state) + u".png"_s) == true);
        }
    }
    if (isPlay == false)
    {
        preview.Detach();
    }
    REQUIRE(frames.flush() == true);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(device.Device, adapter) == Status::Ready);
    const QJsonObject report{{"adapter"_L1, QString::fromUtf8(adapter.Name)},
                             {"width"_L1, static_cast<int32>(WIDTH)},
                             {"height"_L1, static_cast<int32>(HEIGHT)},
                             {"frames"_L1, records},
                             {"oracle"_L1, oracle},
                             {"history_bytes"_L1, static_cast<qint64>(historyBytes)}};
    WriteFile(prefix + u".json"_s, QJsonDocument(report).toJson());
}
} // namespace

TEST_CASE("Voxel World measures Production ReSTIR GI in the viewport and Play", "[.voxel-gi]")
{
    const QString output = qEnvironmentVariable("LUDUS_VOXEL_GI");
    REQUIRE(output.isEmpty() == false);
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RenderScene room;
    RenderScene edited;
    MakeWorld(QDir(project.path()), false, room);
    MakeWorld(QDir(project.path()), true, edited);
    const QString selection = qEnvironmentVariable("LUDUS_VOXEL_GI_VARIANT");
    const QStringList variants{u"baseline"_s, u"reference"_s, u"history"_s, u"guided"_s};
    REQUIRE((selection.isEmpty() == true || variants.contains(selection) == true));
    StudyDevice device;
    for (const QString& variant : variants)
    {
        if (selection.isEmpty() == false && selection != variant)
        {
            continue;
        }
        INFO(variant.toStdString());
        Replay(device, QDir(output), variant, false, room, edited);
        if (variant != "reference"_L1)
        {
            Replay(device, QDir(output), variant, true, room, edited);
        }
    }
}
} // namespace ludus::editor::tests
