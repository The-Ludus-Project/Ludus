// RG3b trusted render-graph preview on a real headless RHI device. The frozen fixture is the
// checked-in RendererStatic offscreen graph, cooked by the editor build both as the host's
// compiled header (the live runtime path) and as a .lurgrt runtime generation (the preview
// path). Tests prove pending, failed and successful publication keep or replace the last
// drawable view as documented, and that preview pixels equal the live path's pixels. Hosts
// without a GPU adapter skip; this is not native Qt presentation evidence.
#include "../../../tests/scenes/materials/normal_minification/sweep.h"
#include "../../../tests/sdk_consumer/fog_partition.h"
#include "../../../tests/sdk_consumer/foliage_scene.h"
#include "../../../tests/sdk_consumer/l0_scene.h"
#include "../../../tests/sdk_consumer/scene_lifecycle.h"
#include "editor_default_graph.h"
#include "editor_renderer_static.h"
#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/captured_image_view.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_literal_adjustment.h"
#include "internal/controller.h"
#include "internal/error_list.h"
#include "internal/graph_comparison_panel.h"
#include "internal/graph_comparison_run.h"
#include "internal/graph_display_frames.h"
#include "internal/graph_pixel_reader.h"
#include "internal/graph_preview_size.h"
#include "internal/level_workspace.h"
#include "internal/live_camera.h"
#include "internal/main_window.h"
#include "internal/material_inspection.h"
#include "internal/offscreen_frame_reader.h"
#include "internal/playable_world.h"
#include "internal/preview_shading.h"
#include "internal/preview_viewport.h"
#include "internal/reference_capture_window.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_diagnostics.h"
#include "internal/render_graph_history.h"
#include "internal/render_graph_library_capture.h"
#include "internal/render_graph_live_build.h"
#include "internal/render_graph_navigation.h"
#include "internal/render_graph_preview.h"
#include "internal/render_graph_provider_binding.h"
#include "internal/render_graph_provider_library_window.h"
#include "internal/render_graph_resource_inspection.h"
#include "internal/render_graph_scene_domains.h"
#include "internal/render_graph_scene_participation.h"
#include "internal/render_graph_targets.h"
#include "internal/render_graph_world_members.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/render_target_reader.h"
#include "internal/renderer_workspace.h"
#include "internal/saved_graph_comparison_view.h"
#include "internal/texture_comparison.h"
#include "internal/texture_inspection.h"
#include "internal/texture_viewer.h"
#include "internal/viewport_device_description.h"
#include "internal/viewport_graph_binding.h"
#include "internal/viewport_graph_capture.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_object_overlay.h"
#include "internal/viewport_raster_capture.h"
#include "internal/viewport_render_recovery.h"
#include "internal/viewport_trace.h"
#include "internal/virtual_camera.h"
#include "internal/world_document.h"
#include "internal/world_environment_panel.h"
#include "internal/world_graph_view.h"
#include "internal/world_lighting_coverage.h"
#include "internal/world_lights_panel.h"
#include "internal/world_surface_bake.h"
#include "internal/world_terrain.h"
#include "internal/world_weather_start.h"
#include "internal/world_workspace.h"
#include "orbital_atmosphere_probes.hpp"
#include "render_graph_proposal_fixture.h"
#include "renderer_composite.h"
#include "scene_fixture.h"
#include "viewport_fixture.h"
#include "world_climate_fixture.h"

#if defined(LUDUS_EDITOR_WORLD_DEMO)
#    include "internal/level.h"
#    include "internal/world_demo_support.h"
#endif

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/profiling/profiling_config.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/gameplay/playable_world/playable_clouds.h>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/profile.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/ray.h>
#include <ludus/platform/entropy.h>
#include <ludus/runtime/resources/scene.h>

#if defined(Q_OS_MACOS)
#    include "internal/lifecycle.h"
#    include "internal/readback.h"
#endif

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <new>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QObject>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QQuickWindow>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSharedPointer>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStringList>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QWidget>
#include <QWindow>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace host = ludus::render_graph_packages::editor_renderer_static;
namespace default_graph = ludus::render_graph_packages::editor_default_graph;
namespace shaders = ludus::shaders;
namespace
{
/// Fixture target extent (tests/sdk_consumer/rg2/offscreen/main.lurender.json).
constexpr int32 WIDTH = 96;
constexpr int32 HEIGHT = 64;
/// Wall time a preview wait allows. A graph's first frame includes its cold pipeline preparation,
/// which outlasted a 5000-tick bound on a slow software-driver runner (batch 44216838899).
constexpr int64 PREVIEW_WAIT_MILLISECONDS = 60000;
/// The wall-time budget of one polling loop: PREVIEW_WAIT_MILLISECONDS from construction. Loops count time,
/// not polls, because a poll's cost follows the runner's load (batch 46193749500's infinite-far capture
/// was still rendering after 5000 polls).
class WaitBudget final
{
public:
    WaitBudget() noexcept
    {
        mElapsed.start();
    }
    [[nodiscard]] bool HasTime() const noexcept
    {
        return mElapsed.elapsed() < PREVIEW_WAIT_MILLISECONDS;
    }

private:
    QElapsedTimer mElapsed;
};
/// The format owner defines the serialized header words preceding the interface identity.
constexpr qsizetype INTERFACE_OFFSET = format::HEADER_FIELD_COUNT * sizeof(uint32);
constexpr qsizetype TRUNCATED_BYTES = 40;
constexpr int32 COLOR_TOLERANCE = 1;
constexpr usize DISPLAY_READ_COUNT = 3;
constexpr usize MATRIX_COLUMNS = 4;
/// Bytes per RGBA8 test texel.
constexpr usize TEXEL_BYTES = 4;
/// One padded RGBA8 row at the WIDTH fixture extent.
constexpr usize SINGLE_ROW_TRANSFER_BYTES = 512;
/// Largest 8-bit channel code, which encodes 1.
constexpr float32 MAX_CHANNEL_CODE = 255.0F;
/// Absolute linear tolerance of a flat tint against its independently decoded expectation.
constexpr float32 LINEAR_TOLERANCE = 1e-6F;

QByteArray ReadFixture()
{
    QFile file(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

uint32 ReadFixtureWord(const QByteArray& bytes, usize offset)
{
    const usize size = static_cast<usize>(bytes.size());
    REQUIRE(offset <= size);
    REQUIRE(size - offset >= sizeof(uint32));
    uint32 word = 0;
    const uint8* data = reinterpret_cast<const uint8*>(bytes.constData());
    REQUIRE(TryReadLittleEndian({data + offset, sizeof(uint32)}, word) == true);
    return word;
}

QString WriteBytes(const QTemporaryDir& directory, const QString& name, const QByteArray& bytes)
{
    const QString path = QDir(directory.path()).filePath(name);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    return path;
}

/// Bits flipped in an identity byte so a package's interface matches no host.
constexpr char FOREIGN_IDENTITY_MASK = 0x5A;

/// Changes a runtime package's interface identity and, from version 49, its vertex interface identity, so neither
/// the compiled host interface nor by-name uniform admission accepts it.
void MakeVertexInterfaceForeign(QByteArray& inoutBytes)
{
    REQUIRE(inoutBytes.size() >= static_cast<qsizetype>(format::HEADER_BYTES + format::IDENTITY_BYTES));
    uint32 version = 0;
    // The version word follows the magic word.
    std::memcpy(&version, inoutBytes.constData() + sizeof(uint32), sizeof(version));
    inoutBytes[INTERFACE_OFFSET] = static_cast<char>(inoutBytes.at(INTERFACE_OFFSET) ^ FOREIGN_IDENTITY_MASK);
    if (version >= format::NAMED_UNIFORM_PACKAGE_VERSION)
    {
        const qsizetype vertexOffset = static_cast<qsizetype>(format::HEADER_BYTES);
        inoutBytes[vertexOffset] = static_cast<char>(inoutBytes.at(vertexOffset) ^ FOREIGN_IDENTITY_MASK);
    }
}

/// One headless device per test; RHI is a process-wide session.
struct DeviceFixture final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    bool IsAvailable = false;
    explicit DeviceFixture(const rhi::StorageLimits& storage = {},
                           bool shouldRequestRay = false,
                           bool shouldEnableGpuTiming = false)
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.Preferred.RayQueries = shouldRequestRay;
        description.Storage = storage;
        description.EnableGpuTiming = shouldEnableGpuTiming;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, Device, Surface, &failure);
        IsAvailable = started == rhi::DeviceStatus::Ready;
        if (started != rhi::DeviceStatus::Ready)
        {
            REQUIRE(failure.Error == rhi::StartupError::AdapterUnavailable);
        }
    }
    ~DeviceFixture()
    {
        if (IsAvailable == true)
        {
            static_cast<void>(rhi::DestroyDevice(Device));
        }
        rhi::Shutdown();
    }
    DeviceFixture(const DeviceFixture&) = delete;
    DeviceFixture& operator=(const DeviceFixture&) = delete;
};

/// One opaque triangle in front of an identity camera, as the World extraction delivers it.
RenderScene MakeScene(math::Vector4 tint)
{
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("rg3b-frozen-fixture");
    PreviewMesh mesh;
    mesh.Id = QStringLiteral("triangle");
    mesh.Positions = {{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}};
    mesh.Indices = {0, 1, 2};
    // The default's forward and deferred scene path needs a shading normal per vertex.
    mesh.Normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    scene.Meshes.append(mesh);
    PreviewObject object;
    object.Id = QStringLiteral("object");
    object.Mesh = 0;
    object.Tint = tint;
    scene.Objects.append(object);
    return scene;
}

/// An RGBA8 sRGB test texture of one row, filled from straight RGBA texel bytes.
QImage MakeTexture(std::initializer_list<StaticArray<uint8, TEXEL_BYTES>> texels)
{
    QImage image(static_cast<int32>(texels.size()), 1, QImage::Format_RGBA8888);
    REQUIRE(image.isNull() == false);
    uint8* bytes = image.scanLine(0);
    usize offset = 0;
    for (const StaticArray<uint8, TEXEL_BYTES>& texel : texels)
    {
        for (usize channel = 0; channel < TEXEL_BYTES; ++channel)
        {
            bytes[offset++] = texel[channel];
        }
    }
    return image;
}

/// Linear value of one sRGB channel byte, decoded independently of the editor's flat tint.
float32 DecodeChannel(uint8 code)
{
    return math::DecodeSrgb(static_cast<float32>(code) / MAX_CHANNEL_CODE);
}

/// The same triangle composed the way an imported or merged World delivers it: cooked into a
/// decoded definition that owns the geometry, with empty PreviewMesh arrays. A non-null texture
/// becomes the object's base-color texture.
RenderScene MakeCookedScene(const QImage& texture = QImage())
{
    const QJsonObject level{
        {QStringLiteral("id"), QStringLiteral("0f4c2a8e-3b1d-4e6a-9c7f-2d5b8a1e4c90")},
        {QStringLiteral("objects"), QJsonArray{}},
        {QStringLiteral("camera"),
         QJsonObject{{QStringLiteral("eye"), QJsonArray{0, 0, 3}},
                     {QStringLiteral("target"), QJsonArray{0, 0, 0}},
                     {QStringLiteral("up"), QJsonArray{0, 1, 0}},
                     {QStringLiteral("fov"), 1.0}}},
    };
    RenderScene authored = MakeScene({1, 1, 1, 1});
    // Cooking requires a complete static vertex: normals and texture coordinates per position.
    authored.Meshes[0].Normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    authored.Meshes[0].Uvs = {{0, 0}, {1, 0}, {.5F, 1}};
    if (texture.isNull() == false)
    {
        authored.Textures.append({QStringLiteral("albedo"), texture});
        authored.Objects[0].Texture = 0;
    }
    RenderScene cooked;
    QString error;
    const bool isMerged = RenderScene::Merge(authored, {}, level, cooked, error, {});
    INFO(error.toStdString());
    REQUIRE(isMerged == true);
    REQUIRE(cooked.Definition != nullptr);
    REQUIRE(cooked.Meshes.size() == 1);
    REQUIRE(cooked.Meshes.at(0).Positions.isEmpty() == true);
    REQUIRE(cooked.Definition->Meshes[0].Positions.GetSize() == 3);
    return cooked;
}

/// Normalized depth of a world point under a view.
float32 GetDepth(const renderer::ViewDescription& view, math::Vector3 positionWorld)
{
    const math::Vector4 clip = view.WorldToClip * math::Vector4{positionWorld.X, positionWorld.Y, positionWorld.Z, 1};
    REQUIRE(clip.W > 0);
    return clip.Z / clip.W;
}

RenderGraphExtraction MakeExtraction(math::Vector4 tint, uint64 revision)
{
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(MakeScene(tint), {}, revision, extraction, error) == true);
    return extraction;
}

RenderGraphPreview MakePreview()
{
    return RenderGraphPreview({host::INTERFACE_IDENTITY.GetData(), host::INTERFACE_IDENTITY.GetSize()},
                              shaders::renderer_composite::Vertex(),
                              shaders::renderer_composite::Fragment());
}

/// Tick until the predicate holds or the wait deadline passes; the GPU completes asynchronously, so
/// yield between ticks.
template <typename Predicate>
bool TickUntil(RenderGraphPreview& inoutPreview, Predicate predicate)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < PREVIEW_WAIT_MILLISECONDS)
    {
        if (predicate() == true)
        {
            return true;
        }
        inoutPreview.Tick();
        QThread::usleep(200);
    }
    return predicate();
}

/// Queued conversion completions are delivered by the GUI event loop, independently of preview ticks.
template <typename Predicate>
bool TickUntilDisplay(RenderGraphPreview& inoutPreview, Predicate predicate)
{
    return TickUntil(inoutPreview, [&]() {
        QApplication::processEvents();
        return predicate();
    });
}

// Channels are named in RGB order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void CheckCenter(const QImage& image, int32 red, int32 green, int32 blue)
{
    REQUIRE(image.size() == QSize(WIDTH, HEIGHT));
    const QColor center = image.pixelColor(WIDTH / 2, HEIGHT / 2);
    CHECK(qAbs(center.red() - red) <= COLOR_TOLERANCE);
    CHECK(qAbs(center.green() - green) <= COLOR_TOLERANCE);
    CHECK(qAbs(center.blue() - blue) <= COLOR_TOLERANCE);
}

/// RGBA8 display codes of a scene-linear colour after the engine default graph's ToneMap node:
/// PBR Neutral at exposure 1, then sRGB encoding (render_graphs/default/main.lurender.json).
QColor MapDefaultGraphColor(math::Vector3 sceneColor)
{
    const math::Vector3 display = renderer::ApplyPbrNeutral(sceneColor);
    return QColor(qRound(math::EncodeSrgb(display.X) * MAX_CHANNEL_CODE),
                  qRound(math::EncodeSrgb(display.Y) * MAX_CHANNEL_CODE),
                  qRound(math::EncodeSrgb(display.Z) * MAX_CHANNEL_CODE));
}

void CheckColor(const QColor& actual, const QColor& expected)
{
    CHECK(qAbs(actual.red() - expected.red()) <= COLOR_TOLERANCE);
    CHECK(qAbs(actual.green() - expected.green()) <= COLOR_TOLERANCE);
    CHECK(qAbs(actual.blue() - expected.blue()) <= COLOR_TOLERANCE);
}

/// The live runtime path: the host's compiled header, a directly owned RenderGraph and
/// independently written inputs, rendered and copied exactly once.
QImage RenderLive(const DeviceFixture& device, math::Vector4 tint)
{
    renderer::RenderGraph graph;
    rhi::RasterStatus status = graph.Initialize(
        device.Device,
        host::MakePlan(),
        host::MakePrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()));
    for (const WaitBudget budget; status == rhi::RasterStatus::Pending && budget.HasTime() == true;)
    {
        QThread::usleep(200);
        status = graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    StaticArray<math::Vector3, 3> positions{{{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}}};
    StaticArray<uint32, 3> indices{{0, 1, 2}};
    StaticArray<renderer::RenderGraphMesh, 1> meshes{};
    meshes[0].Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    StaticArray<renderer::RenderGraphItem, 1> items{};
    items[0].SourceId = 1;
    items[0].Material.Color = tint;
    StaticArray<renderer::ViewDescription, 1> cameras{};
    renderer::RenderGraphReport report;
    status = graph.Update({meshes.GetData(), meshes.GetSize()},
                          {items.GetData(), items.GetSize()},
                          {cameras.GetData(), cameras.GetSize()},
                          1,
                          renderer::RenderGraphCoveragePolicy::DiagnosticColor,
                          report);
    for (const WaitBudget budget; graph.GetDrawableSceneRevision() == 0 && budget.HasTime() == true;)
    {
        QThread::usleep(200);
        status = graph.Poll();
    }
    REQUIRE(graph.GetDrawableSceneRevision() == 1);
    rhi::SubmissionToken completion;
    REQUIRE(graph.Render(device.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
    status = graph.GetExport(0, texture, aspect);
    for (const WaitBudget budget; status == rhi::RasterStatus::NotReady && budget.HasTime() == true;)
    {
        QThread::usleep(200);
        status = graph.GetExport(0, texture, aspect);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    OffscreenFrameReader reader;
    REQUIRE(reader.Begin(device.Device, texture, WIDTH, HEIGHT) == true);
    OffscreenReadStatus read = reader.Poll();
    for (const WaitBudget budget; read == OffscreenReadStatus::Pending && budget.HasTime() == true;)
    {
        QThread::usleep(200);
        read = reader.Poll();
    }
    REQUIRE(read == OffscreenReadStatus::Complete);
    const QImage image = reader.TakeImage();
    graph.Reset();
    return image;
}
} // namespace

TEST_CASE("RG3b World extraction maps objects to static opaque graph items", "[editor][render-graph][preview]")
{
    RenderScene scene = MakeScene({1, .5F, .25F, 1});
    scene.Lit = true;
    PreviewSurface surface;
    // The lit tint is not the static profile's color; the flat approximation is.
    surface.Tint = {.25F, 1, 1, 1};
    surface.FlatTint = {.5F, 1, 1, 1};
    surface.Emission = {2, 1, 0};
    surface.Roughness = .3F;
    surface.IsAlphaMasked = true;
    surface.AlphaCutoff = .25F;
    scene.AuthoredLights.Count = 1;
    scene.AuthoredLights.Lights[0].Kind = renderer::LightKind::Point;
    scene.AuthoredLights.Lights[0].SourceId = 17;
    scene.Surfaces.append(surface);
    scene.Objects[0].Surface = 0;
    PreviewObject translucent = scene.Objects[0];
    translucent.Tint = {1, 1, 1, .5F};
    translucent.Surface = -1;
    scene.Objects.append(translucent);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 9, extraction, error) == true);
    REQUIRE(extraction.Meshes.size() == 1);
    CHECK(extraction.Meshes[0].Geometry.VertexCount == 3);
    CHECK(extraction.Meshes[0].Geometry.Positions == extraction.Scene.Meshes[0].Positions.constData());
    REQUIRE(extraction.Items.size() == 2);
    CHECK(extraction.Items[0].SourceId == 1);
    CHECK(extraction.Items[0].Material.Color.X == .5F);
    CHECK(extraction.Items[0].Coverage == renderer::RenderGraphMaterial::Opaque);
    // Translucency is declared, never silently drawn as opaque.
    CHECK(extraction.Items[1].Coverage == renderer::RenderGraphMaterial::Transparent);
    CHECK(extraction.Revision == 9);
    REQUIRE(extraction.ShaderInputs.Materials.GetSize() == 1);
    CHECK(extraction.ShaderInputs.Materials[0].BaseColor.X == .25F);
    CHECK(extraction.ShaderInputs.Materials[0].Emission.X == 2);
    CHECK(extraction.ShaderInputs.Materials[0].Roughness == .3F);
    CHECK(extraction.ShaderInputs.Materials[0].IsAlphaMasked == true);
    CHECK(extraction.ShaderInputs.Materials[0].AlphaCutoff == .25F);
    CHECK(extraction.ShaderInputs.Materials[0].Sampler.Filter == rhi::RasterFilter::Linear);
    CHECK(extraction.ShaderInputs.Materials[0].HasError == false);
    REQUIRE(extraction.Items[0].MaterialOverrides.GetSize() == 1);
    CHECK(extraction.Items[0].MaterialOverrides[0] == 0);
    CHECK(extraction.Items[1].MaterialOverrides[0] == renderer::DEFAULT_SCENE_MATERIAL);
    CHECK(extraction.Items[0].SurfaceTint.X == 1);
    REQUIRE(extraction.ShaderInputs.Lights.GetSize() == 1);
    CHECK(extraction.ShaderInputs.Lights[0].SourceId == 17);
    CHECK(extraction.ShaderInputs.Lights[0].Kind == renderer::LightKind::Point);

    RenderGraphExtraction unchanged = extraction;
    CHECK(MakeRenderGraphExtraction(RenderScene{}, {}, 10, unchanged, error) == false);
    CHECK(unchanged.Revision == 9);
    CHECK(MakeRenderGraphExtraction(scene, {}, 0, unchanged, error) == false);
}

TEST_CASE("Unlit World objects reach the lit default as emission over a black base", "[editor][render-graph][preview]")
{
    RenderScene scene = MakeScene({.25F, .5F, .75F, 1});
    REQUIRE(scene.Lit == false);
    QImage texture(1, 1, QImage::Format_RGBA8888);
    texture.fill(Qt::white);
    scene.Textures.append({QStringLiteral("sprite"), texture});
    PreviewSurface surface;
    surface.Texture = 0;
    surface.Tint = {1, .5F, 1, 1};
    surface.IsAlphaMasked = true;
    surface.AlphaCutoff = .5F;
    scene.Surfaces.append(surface);
    PreviewObject textured = scene.Objects[0];
    textured.Texture = 0;
    textured.Surface = 0;
    scene.Objects.append(textured);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 3, extraction, error) == true);
    // One material per unlit object follows the surface table; no light is added.
    REQUIRE(extraction.ShaderInputs.Materials.GetSize() == 3);
    CHECK(extraction.ShaderInputs.Lights.GetSize() == 0);
    REQUIRE(extraction.Items.size() == 2);
    const renderer::SceneShaderMaterial& plain = extraction.ShaderInputs.Materials[1];
    CHECK(extraction.Items[0].MaterialOverrides[0] == 1);
    CHECK(plain.BaseColor == math::Vector3{0, 0, 0});
    CHECK(plain.Emission == math::Vector3{.25F, .5F, .75F});
    CHECK(plain.EmissionTexture.Bytes == nullptr);
    // A textured object's surface tint and colour texture modulate its emission.
    const renderer::SceneShaderMaterial& sprite = extraction.ShaderInputs.Materials[2];
    CHECK(extraction.Items[1].MaterialOverrides[0] == 2);
    CHECK(sprite.BaseColor == math::Vector3{0, 0, 0});
    CHECK(sprite.Emission == math::Vector3{.25F, .25F, .75F});
    CHECK(sprite.EmissionTexture.Bytes == extraction.ShaderInputs.Materials[0].ColorTexture.Bytes);
    CHECK(sprite.EmissionTexture.Bytes != nullptr);
    CHECK(sprite.IsAlphaMasked == true);
    CHECK(sprite.AlphaCutoff == .5F);
    CHECK(sprite.ColorTexture.Bytes == sprite.EmissionTexture.Bytes);
}

#if defined(LUDUS_EDITOR_WORLD_DEMO)
TEST_CASE("RG3b World-demo Worlds feed the render-graph preview like any other World",
          "[editor][render-graph][preview]")
{
    QFile schemaFile(QStringLiteral(":/world-demo/world.schema.json"));
    REQUIRE(schemaFile.open(QIODevice::ReadOnly));
    WorldDocument world;
    QString error;
    REQUIRE(world.LoadSchema(schemaFile.readAll(), error));
    const std::string_view level = ludus::world_demo::ExampleLevel();
    REQUIRE(world.Load(QByteArray(level.data(), static_cast<qsizetype>(level.size())), error));
    REQUIRE(HasWorldDemoSchema(world));
    RenderScene scene;
    REQUIRE(RenderScene::Load({}, world, scene, error));
    // The viewport's own camera, converted for the conventional-depth runtime profile.
    PreviewViewOptions options;
    options.Camera = scene.DefaultCamera;
    options.Width = 96;
    options.Height = 64;
    options.ShouldUseConventionalDepth = true;
    renderer::ViewDescription view;
    REQUIRE(scene.View(options, view, error));
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);
    REQUIRE(extraction.Meshes.size() == 1);
    REQUIRE(extraction.Items.size() == scene.Objects.size());
    for (qsizetype i = 0; i < extraction.Items.size(); ++i)
    {
        // Flat, opaque game colours with the game's transforms; no surface substitutes a tint.
        CHECK(extraction.Items[i].Coverage == renderer::RenderGraphMaterial::Opaque);
        CHECK(extraction.Items[i].Material.Color.X == scene.Objects[i].Tint.X);
        CHECK(extraction.Items[i].MeshToWorld == scene.Objects[i].Transform);
    }
}
#endif

TEST_CASE("RG3b cooked World extraction borrows the decoded definition's geometry", "[editor][render-graph][preview]")
{
    const RenderScene cooked = MakeCookedScene();
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(cooked, {}, 3, extraction, error) == true);
    REQUIRE(extraction.Meshes.size() == 1);
    const ludus::resources::SceneMesh& source = cooked.Definition->Meshes[0];
    // Borrowed from the shared definition the extraction retains, not copied.
    CHECK(extraction.Scene.Definition.Get() == cooked.Definition.Get());
    CHECK(extraction.Meshes[0].Geometry.Positions == source.Positions.GetData());
    CHECK(extraction.Meshes[0].Geometry.VertexCount == 3);
    CHECK(extraction.Meshes[0].Geometry.Indices == source.Indices.GetData());
    CHECK(extraction.Meshes[0].Geometry.IndexCount == 3);
    REQUIRE(extraction.Items.size() == 1);
    CHECK(extraction.Items[0].MeshIndex == 0);
}

TEST_CASE("RG3b cooked textured materials preview as their linear mean base color", "[editor][render-graph][preview]")
{
    // Straight alpha 128: the cooked viewport transport draws LUSCN materials Opaque, so the
    // flat tint stays opaque instead of turning the item into a magenta Transparent diagnostic.
    const RenderScene cooked = MakeCookedScene(MakeTexture({{188, 96, 40, 128}}));
    REQUIRE(cooked.Definition->Textures.GetSize() == 1);
    const ludus::resources::SceneTexture& texture = cooked.Definition->Textures[0];
    REQUIRE(texture.Pixels.GetSize() == TEXEL_BYTES);
    REQUIRE(cooked.Surfaces.size() == 1);
    // The lit and textured paths keep the white multiplier the texture is sampled under.
    CHECK(cooked.Surfaces[0].Tint == math::Vector4{1, 1, 1, 1});
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(cooked, {}, 4, extraction, error) == true);
    REQUIRE(extraction.Items.size() == 1);
    const math::Vector4 color = extraction.Items[0].Material.Color;
    CHECK(color.X == Catch::Approx(DecodeChannel(texture.Pixels[0])).margin(LINEAR_TOLERANCE));
    CHECK(color.Y == Catch::Approx(DecodeChannel(texture.Pixels[1])).margin(LINEAR_TOLERANCE));
    CHECK(color.Z == Catch::Approx(DecodeChannel(texture.Pixels[2])).margin(LINEAR_TOLERANCE));
    CHECK(color.X < 1);
    CHECK(color.Z < color.Y);
    CHECK(color.Y < color.X);
    CHECK(color.W == 1);
    CHECK(extraction.Items[0].Coverage == renderer::RenderGraphMaterial::Opaque);

    // Texels average in linear space: white and black make linear one half, not the much
    // darker decode of the averaged sRGB code.
    const RenderScene halves = MakeCookedScene(MakeTexture({{255, 255, 255, 255}, {0, 0, 0, 255}}));
    REQUIRE(MakeRenderGraphExtraction(halves, {}, 5, extraction, error) == true);
    REQUIRE(extraction.Items.size() == 1);
    const math::Vector4 half = extraction.Items[0].Material.Color;
    CHECK(half.X == Catch::Approx(.5F).margin(LINEAR_TOLERANCE));
    CHECK(half.Y == Catch::Approx(.5F).margin(LINEAR_TOLERANCE));
    CHECK(half.Z == Catch::Approx(.5F).margin(LINEAR_TOLERANCE));
    CHECK(half.X > math::DecodeSrgb(.5F));
}

TEST_CASE("RG3b editor reverse-Z camera yields a finite conventional view of the same camera",
          "[editor][render-graph][preview]")
{
    RenderPreview viewport;
    viewport.Resize(WIDTH, HEIGHT);
    REQUIRE(viewport.SetScene(MakeCookedScene()) == true);
    QString error;
    renderer::ViewDescription reverse;
    REQUIRE(viewport.DescribeView(WIDTH, HEIGHT, reverse, error) == true);
    // The editor camera is an infinite reverse-Z perspective, which the runtime rejects.
    CHECK(reverse.Depth == renderer::DepthConvention::ReverseZ);
    CHECK(reverse.InfiniteFar == true);
    renderer::ViewDescription conventional;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, conventional, error) == true);
    CHECK(conventional.Depth == renderer::DepthConvention::Conventional);
    CHECK(conventional.InfiniteFar == false);
    CHECK(conventional.CameraPosition == reverse.CameraPosition);
    CHECK(conventional.CameraForward == reverse.CameraForward);

    // The same camera: the far plane changes only clip z, so x, y and w agree.
    for (usize column = 0; column < MATRIX_COLUMNS; ++column)
    {
        CHECK(conventional.WorldToClip.At(0, column) == reverse.WorldToClip.At(0, column));
        CHECK(conventional.WorldToClip.At(1, column) == reverse.WorldToClip.At(1, column));
        CHECK(conventional.WorldToClip.At(3, column) == reverse.WorldToClip.At(3, column));
    }
    // Every scene point lies inside the finite conventional depth range, nearer points smaller.
    const math::Vector3 nearWorld{0, .5F, .5F};
    const math::Vector3 farWorld = nearWorld + reverse.CameraForward;
    const float32 nearDepth = GetDepth(conventional, nearWorld);
    for (const math::Vector3 vertexWorld : {math::Vector3{-.5F, -.5F, .5F}, math::Vector3{.5F, -.5F, .5F}, nearWorld})
    {
        const float32 depth = GetDepth(conventional, vertexWorld);
        CHECK(depth > 0);
        CHECK(depth < 1);
    }
    CHECK(GetDepth(conventional, farWorld) > nearDepth);
    CHECK(GetDepth(reverse, farWorld) < GetDepth(reverse, nearWorld));

    // The World viewport's graph view keeps reverse-Z with the same finite far plane: the conventional view is
    // exactly its w - z rewrite.
    renderer::ViewDescription graph;
    REQUIRE(viewport.DescribeGraphView(WIDTH, HEIGHT, graph, error) == true);
    CHECK(graph.Depth == renderer::DepthConvention::ReverseZ);
    CHECK(graph.InfiniteFar == false);
    CHECK(graph.CameraPosition == reverse.CameraPosition);
    for (usize column = 0; column < MATRIX_COLUMNS; ++column)
    {
        CHECK(graph.WorldToClip.At(0, column) == reverse.WorldToClip.At(0, column));
        CHECK(graph.WorldToClip.At(1, column) == reverse.WorldToClip.At(1, column));
        CHECK(graph.WorldToClip.At(3, column) == reverse.WorldToClip.At(3, column));
        CHECK(conventional.WorldToClip.At(2, column) ==
              graph.WorldToClip.At(3, column) - graph.WorldToClip.At(2, column));
    }
    CHECK(GetDepth(graph, farWorld) < GetDepth(graph, nearWorld));

    // A scene without geometry has no finite far plane; the output is preserved.
    RenderPreview empty;
    renderer::ViewDescription unchanged = conventional;
    CHECK(empty.DescribeConventionalView(WIDTH, HEIGHT, unchanged, error) == false);
    CHECK(unchanged.WorldToClip == conventional.WorldToClip);
    CHECK(empty.DescribeGraphView(WIDTH, HEIGHT, unchanged, error) == false);
    CHECK(unchanged.WorldToClip == conventional.WorldToClip);
}

TEST_CASE("RG3b conventional views reuse the bounds published with each scene", "[editor][render-graph][preview]")
{
    // Every graph camera update describes a conventional view; its far plane must come from the
    // bounds stored when the scene was published rather than from another pass over all vertices.
    RenderScene scene = MakeCookedScene();
    math::Aabb3 expectedWorld;
    REQUIRE(scene.TryGetBounds({}, expectedWorld) == true);
    PreviewViewOptions options;
    options.Width = WIDTH;
    options.Height = HEIGHT;
    options.ShouldUseConventionalDepth = true;
    QString error;
    renderer::ViewDescription computed;
    REQUIRE(scene.View(options, computed, error) == true);
    options.BoundsWorldOrNull = &expectedWorld;
    renderer::ViewDescription supplied;
    REQUIRE(scene.View(options, supplied, error) == true);
    CHECK(supplied.WorldToClip == computed.WorldToClip);

    RenderPreview viewport;
    viewport.Resize(WIDTH, HEIGHT);
    REQUIRE(viewport.SetScene(scene) == true);
    math::Aabb3 publishedWorld;
    REQUIRE(viewport.TryGetSceneBounds(publishedWorld) == true);
    CHECK(publishedWorld.Min == expectedWorld.Min);
    CHECK(publishedWorld.Max == expectedWorld.Max);
    renderer::ViewDescription before;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, before, error) == true);

    // A moved object publishes new bounds with its scene, which bound the next far plane.
    scene.Objects[0].Transform.Translation = {0, 0, -50};
    scene.Identity.append('2');
    REQUIRE(scene.TryGetBounds({}, expectedWorld) == true);
    REQUIRE(viewport.SetScene(scene) == true);
    REQUIRE(viewport.TryGetSceneBounds(publishedWorld) == true);
    CHECK(publishedWorld.Min == expectedWorld.Min);
    CHECK(publishedWorld.Max == expectedWorld.Max);
    renderer::ViewDescription after;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, after, error) == true);
    CHECK((after.WorldToClip == before.WorldToClip) == false);
    CHECK(GetDepth(after, {0, 0, -50}) < 1);

    // Clearing the scene clears its bounds; the last result stays with the caller.
    REQUIRE(viewport.SetScene({}) == true);
    math::Aabb3 unchanged = publishedWorld;
    CHECK(viewport.TryGetSceneBounds(unchanged) == false);
    CHECK(unchanged.Min == publishedWorld.Min);
}

// Opt-in capture for the matched World and installed-SDK minification experiment.
TEST_CASE("Capture normal minification through the World viewport", "[.normal-minification]")
{
    namespace study = ludus::qa::normal_minification;
    QFile sceneFile(qEnvironmentVariable("LUDUS_MINIFICATION_SCENE"));
    if (sceneFile.fileName().isEmpty() == true)
    {
        SKIP("Run the normal minification study with its cooked scenes and frame requests");
    }
    REQUIRE(sceneFile.open(QIODevice::ReadOnly) == true);
    QFile requests(qEnvironmentVariable("LUDUS_MINIFICATION_REQUESTS"));
    QFile frames(qEnvironmentVariable("LUDUS_MINIFICATION_FRAMES"));
    REQUIRE(requests.open(QIODevice::ReadOnly) == true);
    REQUIRE(frames.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    constexpr char LEVEL[] =
        R"({"id":"minification","objects":[{"id":"strength-0"},{"id":"strength-1"},{"id":"strength-2"}]})";
    RenderScene scene;
    QString error;
    REQUIRE(RenderScene::LoadCooked(sceneFile.readAll(), QJsonDocument::fromJson(LEVEL).object(), scene, error, {}) ==
            true);
    REQUIRE(scene.AuthoredLights.Count == 1);
    scene.RasterUnshadowedLightIds.append(scene.AuthoredLights.Lights[0].SourceId);
    rhi::StorageLimits storage;
    storage.ResourcesPerKind = study::DEVICE_RESOURCES;
    DeviceFixture device(storage, false, true);
    REQUIRE(device.IsAvailable == true);
    RenderPreview viewport;
    viewport.Resize(study::EXTENT, study::EXTENT);
    REQUIRE(viewport.SetScene(scene) == true);
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetReferenceSize({study::EXTENT, study::EXTENT});
    uint64 revision = 0;
    math::Vector3 previousLightWorld{};
    while (requests.atEnd() == false)
    {
        study::Frame frame;
        REQUIRE(requests.read(reinterpret_cast<char*>(&frame), sizeof(frame)) == sizeof(frame));
        renderer::ViewDescription camera;
        REQUIRE(study::MakeView(frame, scene.Definition->VerticalFov, camera) == true);
        ++revision;
        if (revision == 1 || (frame.TowardsLightWorld == previousLightWorld) == false)
        {
            RenderScene illuminated = viewport.Scene();
            illuminated.AuthoredLights.Lights[0].Direction = frame.TowardsLightWorld * -1.F;
            RenderGraphExtraction extraction;
            REQUIRE(MakeRenderGraphExtraction(illuminated, camera, revision, extraction, error) == true);
            extraction.ContentRevision = revision;
            preview.SetExtraction(extraction);
            previousLightWorld = frame.TowardsLightWorld;
        }
        else
        {
            preview.SetCamera(camera, revision);
        }
        if (revision == 1)
        {
            const RenderGraphPreviewLoad loaded = preview.Load(qEnvironmentVariable("LUDUS_MINIFICATION_GRAPH"));
            INFO(preview.GetStatus().toStdString());
            REQUIRE(loaded == RenderGraphPreviewLoad::Staged);
        }
        const bool hasTimer = rhi::ArmGpuTiming(device.Device) == rhi::RasterStatus::Ready;
        const bool hasPresented = TickUntil(preview, [&]() {
            return preview.GetPresentedRevision() == revision || preview.WasExtractionRejected(revision) == true;
        });
        INFO(preview.GetDisplayStatus().toStdString());
        REQUIRE(hasPresented == true);
        REQUIRE(preview.GetPresentedRevision() == revision);
        const InspectedTexture& output = preview.GetOutputTexture();
        REQUIRE(output.IsValid() == true);
        REQUIRE(output.Encoding == TexelEncoding::Rgba8Unorm);
        REQUIRE(output.Width == study::EXTENT);
        REQUIRE(output.Height == study::EXTENT);
        const float64 nanoseconds = study::GetFrameNanoseconds(device.Device, hasTimer);
        REQUIRE(frames.write(reinterpret_cast<const char*>(&nanoseconds), sizeof(nanoseconds)) == sizeof(nanoseconds));
        REQUIRE(frames.write(output.Bytes) == output.Bytes.size());
    }
    REQUIRE(revision > 0);
    REQUIRE(frames.flush() == true);
    preview.Detach();
}

TEST_CASE("RG3b preview renders a cooked World through the editor camera", "[editor][render-graph][preview]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    // The World viewport's cooked scene and its reverse-Z editor camera, as ServicePreview
    // delivers them: before the fix the empty PreviewMesh geometry and the reverse-Z view were
    // each rejected by RenderGraph::Update and no generation ever presented.
    RenderPreview viewport;
    viewport.Resize(WIDTH, HEIGHT);
    REQUIRE(viewport.SetScene(MakeCookedScene(MakeTexture({{255, 0, 0, 255}}))) == true);
    renderer::ViewDescription view;
    QString error;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, view, error) == true);
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(viewport.Scene(), view, 1, extraction, error) == true);
    // The base color lives in the cooked texture; the flat profile draws its linear mean.
    REQUIRE(extraction.Items.size() == 1);
    CHECK(extraction.Items[0].Material.Color == math::Vector4{1, 0, 0, 1});

    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extraction);
    renderer::ViewDescription presented;
    CHECK(preview.TryGetPresentedView(presented) == false);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; }) == true);
    CHECK(preview.GetPresentedRevision() == 1);
    // The framed triangle covers the center; the corner stays the graph's clear color.
    CheckCenter(preview.GetImage(), 255, 0, 0);
    CHECK(preview.GetImage().pixelColor(0, 0) != preview.GetImage().pixelColor(WIDTH / 2, HEIGHT / 2));
    REQUIRE(preview.TryGetPresentedView(presented) == true);
    CHECK(presented.WorldToClip == view.WorldToClip);

    // Selection overlays project through the shown frame's camera: a newer camera is reported
    // only once a frame rendered with it replaces the image.
    viewport.Orbit(30, 0);
    renderer::ViewDescription moved;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, moved, error) == true);
    REQUIRE((moved.WorldToClip == view.WorldToClip) == false);
    preview.SetCamera(moved, 2);
    REQUIRE(preview.TryGetPresentedView(presented) == true);
    CHECK(presented.WorldToClip == view.WorldToClip);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 2; }) == true);
    REQUIRE(preview.TryGetPresentedView(presented) == true);
    CHECK(presented.WorldToClip == moved.WorldToClip);
    preview.Detach();
}

TEST_CASE("World extraction keeps the stand across camera changes and a rejected draft",
          "[editor][render-graph][preview][foliage]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    RenderScene scene = MakeScene({0, 1, 0, 1});
    PreviewMesh coarse = scene.Meshes[0];
    coarse.Id = QStringLiteral("coarse");
    coarse.Positions = {ludus::qa::L0_TRIANGLE, ludus::qa::L0_TRIANGLE + 3};
    scene.Meshes[0].Positions = {ludus::qa::L0_QUAD, ludus::qa::L0_QUAD + 4};
    scene.Meshes[0].Normals.append({0, 0, 1});
    scene.Meshes[0].Indices = {0, 1, 2, 0, 2, 3};
    scene.Meshes.append(coarse);
    REQUIRE(ludus::qa::ExtractFoliageFixture(scene.Objects[0].FoliageOrNull) == rhi::RasterStatus::Ready);
    scene.Objects[0].FoliageLodMesh = 1;
    scene.Objects[0].FoliageLodPixels = ludus::qa::FOLIAGE_LOD_PIXELS;
    renderer::ViewDescription camera;
    camera.EnableLod = true;
    camera.LodWidth = WIDTH;
    camera.LodHeight = HEIGHT;
    RenderGraphExtraction extracted;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, camera, 1, extracted, error) == true);
    // Match RendererWorkspace. A zero content revision requests a new snapshot on every update.
    extracted.ContentRevision = extracted.Revision;
    REQUIRE(extracted.Items.size() == 1);
    REQUIRE(extracted.Items.at(0).FoliageOrNull != nullptr);
    scene.Objects[0].FoliageLodMesh = 2;
    CHECK(MakeRenderGraphExtraction(scene, camera, 2, extracted, error) == false);
    CHECK(error.contains(QStringLiteral("coarse mesh")) == true);
    scene.Objects.clear();
    CHECK(extracted.Items.at(0).FoliageOrNull->Get() != nullptr);
    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment());
    preview.SetReferenceSize({WIDTH, HEIGHT});
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extracted);
    REQUIRE(preview.Load(GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    const QImage visible = preview.GetImage();
    REQUIRE(visible.isNull() == false);
    CHECK(visible.pixelColor(WIDTH / 2, HEIGHT / 2).green() > visible.pixelColor(0, 0).green());
    camera.FoliageDensity = 0;
    preview.SetCamera(camera, 3);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 3; }) == true);
    CHECK(preview.GetImage().pixelColor(WIDTH / 2, HEIGHT / 2).green() <
          visible.pixelColor(WIDTH / 2, HEIGHT / 2).green());
    camera.FoliageDensity = 1;
    preview.SetCamera(camera, 4);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 4; }) == true);
    CHECK(preview.GetImage() == visible);
    camera.LodWidth = ludus::qa::FOLIAGE_COARSE_WIDTH;
    preview.SetCamera(camera, 5);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 5; }) == true);
    const QImage reduced = preview.GetImage();
    CHECK(reduced.pixelColor(41, 28).green() < visible.pixelColor(41, 28).green());
    camera.LodWidth = WIDTH;
    preview.SetCamera(camera, 6);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 6; }) == true);
    CHECK(preview.GetImage() == reduced);
    camera.LodWidth = ludus::qa::FOLIAGE_FINE_WIDTH;
    preview.SetCamera(camera, 7);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 7; }) == true);
    CHECK(preview.GetImage() == visible);
    preview.Detach();
}

TEST_CASE("Procedural Water changes the rendered World in Edit", "[editor][render-graph][preview][procedural-water]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    rhi::DeviceInfo deviceInfo;
    REQUIRE(rhi::GetDeviceInfo(device.Device, deviceInfo) == rhi::DeviceStatus::Ready);
    rhi::RasterCapabilities capabilities;
    REQUIRE(rhi::GetRasterCapabilities(device.Device, capabilities) == rhi::RasterStatus::Ready);
    if ((deviceInfo.Startup.SelectedBackend != rhi::Backend::Metal &&
         deviceInfo.Startup.SelectedBackend != rhi::Backend::Vulkan) ||
        capabilities.HdrColor == false)
    {
        SKIP("[capability-unavailable:portable-raster] Water transmission requires Metal or Vulkan with HDR color");
    }

    RenderScene scene = MakeCookedScene(MakeTexture({{255, 0, 0, 255}}));
    RenderPreview viewport;
    viewport.Resize(WIDTH, HEIGHT);
    REQUIRE(viewport.SetScene(scene) == true);
    renderer::ViewDescription view;
    QString error;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, view, error) == true);
    RenderGraphExtraction opaque;
    REQUIRE(MakeRenderGraphExtraction(viewport.Scene(), view, 1, opaque, error) == true);
    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment());
    preview.SetReferenceSize({WIDTH, HEIGHT});
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(opaque);
    REQUIRE(preview.Load(GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    const QImage opaqueImage = preview.GetImage();
    REQUIRE(opaqueImage.isNull() == false);

    REQUIRE(scene.Objects.size() == 1);
    scene.ProceduralWaterEntityIds.insert(scene.Objects[0].Id);
    RenderGraphExtraction water;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 2, water, error) == true);
    preview.SetExtraction(water);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 2; }) == true);
    renderer::ViewDescription presented;
    REQUIRE(preview.TryGetPresentedView(presented) == true);
    CHECK(presented.ShouldRenderRasterWater == true);
    REQUIRE(preview.GetImage().size() == opaqueImage.size());
    CHECK(preview.GetImage().pixelColor(WIDTH / 2, HEIGHT / 2) != opaqueImage.pixelColor(WIDTH / 2, HEIGHT / 2));

    view.LightingView = renderer::DeferredLightingView::DirectLights;
    preview.SetCamera(view, 3);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 3; }) == true);
    CHECK(preview.GetDisplayStatus().contains(QStringLiteral("choose the Default raster graph with Final output")) ==
          true);
    preview.Detach();
}

#if defined(LUDUS_EDITOR_LABEL_GRAPH_FIXTURE)
TEST_CASE("Label export rejects an oversized World in the preview and keeps the last drawable view",
          "[editor][render-graph][preview][visibility-capacity]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] Label export requires a raster adapter");
    }
    RenderPreview viewport;
    viewport.Resize(WIDTH, HEIGHT);
    REQUIRE(viewport.SetScene(MakeCookedScene()) == true);
    renderer::ViewDescription view;
    QString error;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, view, error) == true);
    RenderScene scene = viewport.Scene();
    REQUIRE(scene.Objects.size() == 1);
    const PreviewObject prototype = scene.Objects.first();
    for (uint32 i = 1; i <= renderer::VISIBILITY_MAX_INSTANCE_COUNT; ++i)
    {
        PreviewObject object = prototype;
        object.Id = QStringLiteral("label-%1").arg(i);
        scene.Objects.append(object);
    }
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extraction);
    // The same 255 objects are valid in a flat raster graph.
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    const uint64 firstGeneration = preview.GetPresentedGeneration();

    const QString labels = QStringLiteral(LUDUS_EDITOR_LABEL_GRAPH_FIXTURE);
    REQUIRE(preview.Load(labels) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed;
            }) == true);
    CHECK(preview.GetReport().CandidateRejection == renderer::RenderGraphSceneRejection::VisibilityCapacity);
    const QString status = preview.GetDisplayStatus();
    INFO(status.toStdString());
    CHECK(status.contains(QStringLiteral("255 renderables")) == true);
    CHECK(status.contains(QStringLiteral("at most 254")) == true);
    CHECK(status.contains(QStringLiteral("Reduce the renderables")) == true);
    CHECK(status.contains(QStringLiteral("non-visibility configuration")) == true);
    CHECK(preview.GetReport().ActiveGeneration == firstGeneration);
    CHECK(preview.GetPresentedGeneration() == firstGeneration);
    CHECK(preview.GetPresentedRevision() == 1);

    scene.Objects.removeLast();
    REQUIRE(MakeRenderGraphExtraction(scene, view, 2, extraction, error) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(labels) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetPresentedGeneration() != firstGeneration && preview.GetPresentedRevision() == 2;
            }) == true);
    CHECK(preview.GetDisplayStatus().contains(QStringLiteral("255 renderables")) == false);
    preview.Detach();
}
#endif

#if defined(LUDUS_EDITOR_MASKED_GRAPH_FIXTURE)
TEST_CASE("A masked graph that reads per-draw values offers the Add values repair and takes over once they exist",
          "[editor][render-graph][preview][coverage]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderPreview viewport;
    viewport.Resize(WIDTH, HEIGHT);
    REQUIRE(viewport.SetScene(MakeCookedScene(MakeTexture({{255, 0, 0, 255}}))) == true);
    renderer::ViewDescription view;
    QString error;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, view, error) == true);
    RenderScene scene = viewport.Scene();
    REQUIRE(scene.Objects.size() == 1);
    scene.Objects[0].Coverage.Mode = WorldCoverageMode::Masked;
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);

    // The uniform-free renderer draws first; the masked graph reads Mask.Threshold, which the World lacks.
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.AdmitNamedUniforms(
                {host::VERTEX_INTERFACE_IDENTITY.GetData(), host::VERTEX_INTERFACE_IDENTITY.GetSize()}) == true);
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    const uint64 firstGeneration = preview.GetReport().ActiveGeneration;
    CHECK(preview.GetUniformRepair().IsAvailable() == false);

    const QString masked = QStringLiteral(LUDUS_EDITOR_MASKED_GRAPH_FIXTURE);
    INFO(preview.GetStatus().toStdString());
    REQUIRE(preview.Load(masked) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed;
            }) == true);
    const RenderGraphUniformRepair repair = preview.GetUniformRepair();
    REQUIRE(repair.IsAvailable() == true);
    CHECK(repair.ShouldRestage == true);
    CHECK(repair.EntityIds == QStringList{scene.Objects[0].Id});
    CHECK(repair.FieldNames == QStringList{QStringLiteral("Mask.Threshold")});
    CHECK(preview.GetStatus().contains(QStringLiteral("Mask.Threshold")) == true);
    // The drawing generation and its frame are kept.
    CHECK(preview.GetReport().ActiveGeneration == firstGeneration);
    CHECK(preview.GetPresentedRevision() == 1);

    // The repair's completion, staged again, lets the masked graph take over.
    const RenderGraphUniformCompletion completion =
        CompleteRenderGraphUniforms(repair.Fields, scene.Objects[0].Coverage);
    CHECK(completion.Added == 1);
    REQUIRE(MakeRenderGraphExtraction(scene, view, 2, extraction, error) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(masked) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetReport().ActiveGeneration != firstGeneration && preview.GetPresentedRevision() == 2;
            }) == true);
    CHECK(preview.GetUniformRepair().IsAvailable() == false);
    preview.Detach();
}

TEST_CASE("A World with more distinct per-draw values than a technique admits names the limit and the first object",
          "[editor][render-graph][preview][coverage]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderPreview viewport;
    viewport.Resize(WIDTH, HEIGHT);
    REQUIRE(viewport.SetScene(MakeCookedScene(MakeTexture({{255, 0, 0, 255}}))) == true);
    renderer::ViewDescription view;
    QString error;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, view, error) == true);
    RenderScene scene = viewport.Scene();
    REQUIRE(scene.Objects.size() == 1);
    // One masked object per distinct Mask.Threshold, one more than a technique prepares.
    constexpr qsizetype OBJECT_COUNT = static_cast<qsizetype>(format::MAX_UNIFORM_SETS) + 1;
    const PreviewObject prototype = scene.Objects[0];
    scene.Objects.clear();
    for (qsizetype i = 0; i < OBJECT_COUNT; ++i)
    {
        PreviewObject object = prototype;
        object.Id = QStringLiteral("crate-%1").arg(i);
        object.Name = QStringLiteral("Crate %1").arg(i);
        object.Coverage.Mode = WorldCoverageMode::Masked;
        object.Coverage.Values = {{QStringLiteral("Mask.Threshold"), {-static_cast<float32>(i + 1)}}};
        scene.Objects.append(object);
    }
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);

    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.AdmitNamedUniforms(
                {host::VERTEX_INTERFACE_IDENTITY.GetData(), host::VERTEX_INTERFACE_IDENTITY.GetSize()}) == true);
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    const uint64 firstGeneration = preview.GetReport().ActiveGeneration;

    const QString masked = QStringLiteral(LUDUS_EDITOR_MASKED_GRAPH_FIXTURE);
    REQUIRE(preview.Load(masked) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed;
            }) == true);
    CHECK(preview.GetReport().CandidateRejection == renderer::RenderGraphSceneRejection::UniformSets);
    const QString status = preview.GetStatus();
    INFO(status.toStdString());
    CHECK(status.contains(QStringLiteral("The masked")) == true);
    CHECK(status.contains(QStringLiteral("at most 16 distinct sets of per-draw values")) == true);
    CHECK(status.contains(QStringLiteral("Object Crate 16 uses another set.")) == true);
    CHECK(preview.GetUniformRepair().IsAvailable() == false);
    CHECK(preview.GetReport().ActiveGeneration == firstGeneration);
    CHECK(preview.GetPresentedRevision() == 1);

    // Matching one object's value to another's leaves 16 sets, and the masked graph takes over.
    scene.Objects.last().Coverage.Values = scene.Objects.first().Coverage.Values;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 2, extraction, error) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(masked) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetReport().ActiveGeneration != firstGeneration && preview.GetPresentedRevision() == 2;
            }) == true);
    CHECK(preview.GetReport().CandidateRejection == renderer::RenderGraphSceneRejection::None);
    CHECK(preview.GetStatus().contains(QStringLiteral("distinct sets")) == false);
    preview.Detach();
}
#endif

TEST_CASE("A World object names every extracted item made from it", "[editor][render-graph][preview][scene-domains]")
{
    RenderGraphWorldMembers members;
    members.Objects.resize(4);
    members.Objects[0].Id = QStringLiteral("house");
    members.Objects[1].Id = QStringLiteral("tree");
    members.Objects[2].Id = QStringLiteral("house");
    CHECK(members.FindSourceIds(QStringLiteral("house")) == QVector<uint64>{1, 3});
    CHECK(members.FindSourceIds(QStringLiteral("missing")).isEmpty() == true);
    members.Objects[3].Id = GetTerrainWaterObjectId(QStringLiteral("tree"));
    CHECK(members.FindSourceIds(QStringLiteral("tree")) == QVector<uint64>{2, 4});
    constexpr uint64 GRID_SOURCE_ID = 39;
    PreviewVoxel grid;
    grid.Id = QStringLiteral("grid");
    grid.Instance.SourceId = GRID_SOURCE_ID;
    members.Voxels.append(grid);
    CHECK(members.FindSourceIds(QStringLiteral("grid")) == QVector<uint64>{GRID_SOURCE_ID});
}

#if defined(LUDUS_EDITOR_SCENE_DOMAINS_GRAPH_FIXTURE)
TEST_CASE("World edits reproduce the installed consumer's plan, counts and pixels without another generation",
          "[editor][render-graph][preview][scene-domains]")
{
    namespace lifecycle = ludus::sdk_consumer::scene_lifecycle;
    const bool shouldInspect = GENERATE(true, false);
    CAPTURE(shouldInspect);
    DeviceFixture device({}, false, true);
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    RenderScene scene = MakeScene({0, 0, 1, 1});
    PreviewObject plate = scene.Objects[0];
    plate.Id = QStringLiteral("plate");
    plate.Transform.Translation.Z = lifecycle::PLATE_DEPTH_OFFSET;
    PreviewObject pane = plate;
    pane.Id = QStringLiteral("pane");
    pane.Tint = {1, 0, 0, .5F};
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    uint64 revision = 0;
    for (const lifecycle::Step& step : lifecycle::STEPS)
    {
        INFO(step.Name);
        scene.Objects.clear();
        if (step.Members > 0)
        {
            scene.Objects.append(plate);
        }
        if (step.Members > 1)
        {
            pane.Transform = lifecycle::MakePaneTransform(step);
            scene.Objects.append(pane);
        }
        RenderGraphExtraction extraction;
        QString error;
        renderer::ViewDescription camera = lifecycle::MakeCamera(step);
        const bool shouldMissPane =
            shouldInspect == true && step.IsMirrored == true && step.Traversal == format::CameraTraversal::Compact;
        if (shouldMissPane == true)
        {
            camera.SelectCameraGeometryOrNull = [](BorrowedView<const renderer::CameraGeometry> receivers,
                                                   const math::Frustum&,
                                                   float32,
                                                   BorrowedView<bool> outRetained) noexcept {
                for (usize index = 0; index < receivers.GetSize(); ++index)
                {
                    outRetained[index] = receivers[index].SourceId != lifecycle::PANE_ID;
                }
            };
        }
        REQUIRE(MakeRenderGraphExtraction(scene, camera, ++revision, extraction, error) == true);
        preview.SetExtraction(extraction);
        if (revision == 1)
        {
            REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_SCENE_DOMAINS_GRAPH_FIXTURE)) ==
                    RenderGraphPreviewLoad::Staged);
        }
        const bool isArmed = rhi::ArmGpuTiming(device.Device) == rhi::RasterStatus::Ready;
        const bool isPresented = TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision; });
        INFO(preview.GetStatus().toStdString());
        REQUIRE(isPresented == true);
        const renderer::SceneParticipationReport drawing =
            preview.GetSceneParticipationReport(renderer::SceneExtraction::Drawing);
        INFO("Members " << drawing.Members << ", outside " << drawing.MembersOutsideView << ", passes "
                        << drawing.PassCount << ", pane activity "
                        << static_cast<uint32>(drawing.Passes[lifecycle::PANE_PASS].Activity));
        CHECK(lifecycle::MatchesReport(step, drawing) == true);
        if (shouldInspect == true)
        {
            const renderer::CameraPreparationReport& selection = drawing.Passes[lifecycle::PANE_PASS].Preparation;
            CHECK(selection.FirstFalseNegative.SourceId == (shouldMissPane == true ? lifecycle::PANE_ID : 0));
            const bool shouldFindPane = step.IsPaneOutside == true || shouldMissPane == true;
            const QString expected = step.Members == 0 ? QString() : (shouldFindPane == true ? pane.Id : plate.Id);
            CHECK(preview.FindCameraExample() == expected);
            QVector<RenderGraphParticipationRow> rows;
            REQUIRE(preview.GetObjectParticipation(renderer::SceneExtraction::Drawing, plate.Id, rows) == true);
            CHECK(rows.isEmpty() == (step.Members == 0));
            for (const RenderGraphParticipationRow& row : rows)
            {
                CHECK(lifecycle::MatchesPlate(step, row.Record) == true);
            }
        }
        else
        {
            lifecycle::ReportFrame(device.Device, step, drawing, isArmed);
        }
        const QImage image = preview.GetImage().convertToFormat(QImage::Format_RGBA8888);
        REQUIRE(image.size() == QSize(WIDTH, HEIGHT));
        REQUIRE(image.bytesPerLine() == static_cast<qsizetype>(WIDTH * lifecycle::CHANNEL_COUNT));
        CHECK(lifecycle::MatchesPixels(step, image.constBits(), WIDTH, HEIGHT) == true);
        CHECK(preview.GetReport().ActiveGeneration == 1);
        CHECK(preview.GetReport().CandidateGeneration == 1);
    }
    preview.Detach();
}
#endif

TEST_CASE("Scene participation follows a saved World through empty, added, off-camera, removed and reinserted objects",
          "[editor][render-graph][preview][scene-domains]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    QTemporaryDir project;
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    // Every step loads the World from saved bytes, as opening the project does.
    const auto load =
        [&schema, &error, &project](const QByteArray& bytes, WorldDocument& outWorld, RenderScene& outScene) {
            REQUIRE(outWorld.LoadSchema(schema, error) == true);
            REQUIRE(outWorld.Load(bytes, error) == true);
            REQUIRE(RenderScene::Load(project.path(), outWorld, outScene, error, false) == true);
        };
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const QByteArray emptied = QJsonDocument(world.Draft()).toJson();
    QString objectId;
    REQUIRE(CreateWorldObject(world, tests::MakeFixedEntropySource(), QStringLiteral("Cube"), objectId, error) == true);
    const QByteArray populated = QJsonDocument(world.Draft()).toJson();
    REQUIRE(world.RemoveEntities({objectId}, error) == true);
    const QByteArray removed = QJsonDocument(world.Draft()).toJson();
    // An orthographic view four units wide holds the unit cube at mid depth.
    constexpr float32 LATERAL_SCALE = .5F;
    constexpr float32 DEPTH_SCALE = .25F;
    constexpr float32 MIDDLE_DEPTH = .5F;
    renderer::ViewDescription view;
    view.Preparation.Traversal = format::CameraTraversal::Compact;
    view.WorldToClip.Columns[0].X = LATERAL_SCALE;
    view.WorldToClip.Columns[1].Y = LATERAL_SCALE;
    view.WorldToClip.Columns[2].Z = DEPTH_SCALE;
    view.WorldToClip.Columns[3].Z = MIDDLE_DEPTH;
    renderer::ViewDescription away = view;
    constexpr float32 AWAY_CLIP_OFFSET = 4;
    away.WorldToClip.Columns[3].X = AWAY_CLIP_OFFSET;

    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    uint64 revision = 0;
    const auto show = [&](const QByteArray& bytes, const renderer::ViewDescription& camera) {
        WorldDocument saved;
        RenderScene drawn;
        load(bytes, saved, drawn);
        RenderGraphExtraction extraction;
        REQUIRE(MakeRenderGraphExtraction(drawn, camera, ++revision, extraction, error) == true);
        preview.SetExtraction(extraction);
    };
    const auto draw = [&]() {
        const bool isPresented = TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision; });
        INFO(preview.GetStatus().toStdString());
        REQUIRE(isPresented == true);
        return preview.GetImage();
    };
    const auto getReceivers = [&]() {
        QVector<RenderGraphParticipationRow> rows;
        REQUIRE(preview.GetObjectParticipation(renderer::SceneExtraction::Drawing, objectId, rows) == true);
        QVector<RenderGraphParticipationRow> receivers;
        for (const RenderGraphParticipationRow& row : rows)
        {
            if (row.Record.Role == format::SceneRole::Receiver)
            {
                receivers.append(row);
            }
        }
        return receivers;
    };
    show(emptied, view);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    const QImage emptyImage = draw();
    const uint64 generation = preview.GetReport().ActiveGeneration;
    renderer::SceneParticipationReport report = preview.GetSceneParticipationReport(renderer::SceneExtraction::Drawing);
    CHECK(report.SceneRevision == revision);
    CHECK(report.Members == 0);
    CHECK(report.PendingMembers == 0);
    CHECK(getReceivers().isEmpty() == true);

    show(populated, view);
    const QImage populatedImage = draw();
    CHECK(populatedImage != emptyImage);
    report = preview.GetSceneParticipationReport(renderer::SceneExtraction::Drawing);
    CHECK(report.Members == 1);
    REQUIRE(getReceivers().size() == 1);
    CHECK(getReceivers().first().Record.Status == renderer::SceneParticipation::Covered);
    CHECK(getReceivers().first().Pass.isEmpty() == false);

    // Off camera, the object stays a member and only its primary draw is culled.
    show(populated, away);
    CHECK(draw() == emptyImage);
    CHECK(preview.GetSceneParticipationReport(renderer::SceneExtraction::Drawing).Members == 1);
    REQUIRE(getReceivers().size() == 1);
    CHECK(getReceivers().first().Record.Status == renderer::SceneParticipation::Covered);
    CHECK(getReceivers().first().Record.IsOutsideView == true);
    CHECK(preview.FindCameraExample() == objectId);
    CHECK(getReceivers().first().Record.Preparation.Retained == 0);
    CHECK(getReceivers().first().Record.HasBounds == true);

    show(removed, view);
    CHECK(draw() == emptyImage);
    CHECK(getReceivers().isEmpty() == true);
    show(populated, view);
    CHECK(draw() == populatedImage);
    CHECK(getReceivers().size() == 1);
    CHECK(preview.FindCameraExample() == objectId);
    CHECK(getReceivers().first().Record.Preparation.Retained == 1);
    // Insertion and removal reuse the prepared generation; nothing was compiled again.
    CHECK(preview.GetReport().ActiveGeneration == generation);
    CHECK(preview.GetReport().CandidateGeneration == generation);
    preview.Detach();
    CHECK(preview.GetSceneParticipationReport(renderer::SceneExtraction::Drawing).SceneRevision == 0);
}
#if defined(LUDUS_EDITOR_MODEL_PACKAGE)
TEST_CASE("Native preview retains the presented frame across sparse encoder budget rejection and recovery",
          "[editor][render-graph][preview][encoder-budget]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    QDir root(directory.path());
    REQUIRE(root.mkdir(QStringLiteral("light_transformer")) == true);
    REQUIRE(root.cd(QStringLiteral("light_transformer")) == true);
    const auto stageAsset = [&](const QString& source, const QString& name) {
        const QString destination = root.filePath(name);
        REQUIRE(QFile::copy(source, destination) == true);
        QFile file(destination);
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        REQUIRE(hash.addData(&file) == true);
        return QString::fromLatin1(hash.result().toHex());
    };
    constexpr qint64 MODEL_BUDGET = qint64{512} * 1024 * 1024;
    QJsonObject configuration{{QStringLiteral("version"), 1},
                              {QStringLiteral("world_units_per_model_unit"), 256},
                              {QStringLiteral("scene_points"), 128},
                              {QStringLiteral("seed"), 1},
                              {QStringLiteral("maximum_surface_preparation_bytes"), MODEL_BUDGET},
                              {QStringLiteral("encoder_sha256"),
                               stageAsset(QStringLiteral(LUDUS_EDITOR_MODEL_ENCODER), QStringLiteral("encoder.llte"))},
                              {QStringLiteral("decoder_sha256"),
                               stageAsset(QStringLiteral(LUDUS_EDITOR_MODEL_DECODER), QStringLiteral("decoder.lltd"))}};
    const auto writeBudget = [&](qint64 budget) {
        configuration.insert(QStringLiteral("maximum_buffer_bytes"), budget);
        QFile file(root.filePath(QStringLiteral("model.json")));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = QJsonDocument(configuration).toJson();
        REQUIRE(file.write(bytes) == bytes.size());
    };
    RenderScene scene = MakeScene({1, 1, 1, 1});
    scene.Lit = true;
    PreviewSurface material;
    material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    scene.Surfaces.append(material);
    scene.Objects[0].Surface = 0;
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    extraction.View.OrthographicCamera = true;
    extraction.View.CameraPosition = {0, 0, -1};
    extraction.View.CameraForward = {0, 0, 1};
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; }) == true);
    const QImage previous = preview.GetImage();
    REQUIRE(previous.isNull() == false);
    const int64 budget = QFileInfo(QStringLiteral(LUDUS_EDITOR_MODEL_ENCODER)).size();
    writeBudget(budget);
    RenderGraphPreviewSource source;
    source.ModelDirectory = directory.path();
    const QString package = QStringLiteral(LUDUS_EDITOR_MODEL_PACKAGE);
    REQUIRE(preview.Load(package, {}, source) == RenderGraphPreviewLoad::Staged);
    const bool hasFailure =
        TickUntil(preview, [&]() { return preview.GetStatus().contains(QStringLiteral("Reduce scene_points")); });
    INFO(preview.GetStatus().toStdString());
    REQUIRE(hasFailure == true);
    const uint64 estimate = preview.GetReport().CandidateReport.Model.EstimatedWorkloadBytes;
    REQUIRE(estimate > static_cast<uint64>(budget));
    CHECK(preview.GetStatus().contains(QString::number(estimate)) == true);
    CHECK(preview.GetStatus().contains(QString::number(budget)) == true);
    CHECK(preview.GetPresentedGeneration() == 1);
    CHECK(preview.GetImage() == previous);
    writeBudget(static_cast<qint64>(estimate));
    REQUIRE(preview.Load(package, {}, source) == RenderGraphPreviewLoad::Staged);
    const bool hasSettled = TickUntil(preview, [&]() {
        return preview.GetPresentedGeneration() > 1 ||
               preview.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed;
    });
    INFO(preview.GetStatus().toStdString());
    INFO(static_cast<unsigned>(preview.GetReport().CandidateFailureStage));
    REQUIRE(hasSettled == true);
    REQUIRE(preview.GetPresentedGeneration() > 1);
    CHECK(preview.GetStatus().contains(QStringLiteral("Reduce scene_points")) == false);
    preview.Detach();
}
#endif

TEST_CASE("World preview composites transparent items and retains the view if their route disappears",
          "[editor][render-graph][preview][draw-selection]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    RenderScene scene = MakeScene({0, 0, 1, 1});
    scene.Objects[0].Transform.Translation.Z = .25F;
    PreviewObject pane = scene.Objects[0];
    pane.Id = QStringLiteral("nearPane");
    pane.Name = QStringLiteral("Near pane");
    pane.Tint = {1, 0, 0, .5F};
    pane.Transform.Translation.Z = -.125F;
    scene.Objects.append(pane);
    pane.Id = QStringLiteral("farPane");
    pane.Name = QStringLiteral("Far pane");
    pane.Tint = {0, 1, 0, .5F};
    pane.Transform.Translation.Z = .125F;
    scene.Objects.append(pane);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extraction);
    const QString graph = QStringLiteral(LUDUS_EDITOR_TRANSPARENT_GRAPH_FIXTURE);
    REQUIRE(preview.Load(graph) == RenderGraphPreviewLoad::Staged);
    const bool isReady = TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; });
    INFO(preview.GetStatus().toStdString());
    REQUIRE(isReady == true);
    CheckCenter(preview.GetImage(), 128, 64, 64);
    const QImage presented = preview.GetImage();
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    CHECK(preview.GetImage() == presented);
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed;
            }) == true);
    CHECK(preview.GetReport().CandidateReport.UnsupportedTransparent == 2);
    const QString rejection = preview.GetDisplayStatus();
    CHECK(rejection.contains(QStringLiteral("Unsupported Transparent")) == true);
    CHECK(rejection.contains(QStringLiteral("2 item views")) == true);
    CHECK(rejection.contains(QStringLiteral("Near pane")) == true);
    CHECK(rejection.contains(QStringLiteral("camera 0")) == true);
    CHECK(rejection.contains(QStringLiteral("tint alpha to 1")) == true);
    CHECK(rejection.contains(QStringLiteral("flat RendererStatic")) == true);
    CHECK(rejection.contains(QStringLiteral("Transparent / Back to front")) == true);
    CHECK(rejection.contains(QStringLiteral("color and depth")) == true);
    CHECK(preview.GetPresentedGeneration() == 1);
    CHECK(preview.GetImage() == presented);
    REQUIRE(preview.Load(graph) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() > 1; }) == true);
    CHECK(preview.GetImage() == presented);
    preview.Detach();
}

TEST_CASE("World preview records the RG4b pair serially and merged with the direct image",
          "[editor][render-graph][preview][ordered-graph]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    // The opaque item and two transparent panes, one in front of it and one behind it, as in the RG4b suite.
    RenderScene scene = MakeScene({0, 0, 1, 1});
    scene.Objects[0].Transform.Translation.Z = .25F;
    PreviewObject pane = scene.Objects[0];
    pane.Id = QStringLiteral("nearPane");
    pane.Name = QStringLiteral("Near pane");
    pane.Tint = {1, 0, 0, .5F};
    pane.Transform.Translation.Z = -.125F;
    scene.Objects.append(pane);
    pane.Id = QStringLiteral("farPane");
    pane.Name = QStringLiteral("Far pane");
    pane.Tint = {0, 1, 0, .5F};
    pane.Transform.Translation.Z = .125F;
    scene.Objects.append(pane);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    RenderGraphPreview preview = MakePreview();
    usize presented = 0;
    QObject::connect(&preview, &RenderGraphPreview::FramePresented, [&presented]() { ++presented; });
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_MERGE_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; }) == true);
    INFO(preview.GetStatus().toStdString());
    const QImage direct = preview.GetImage();
    CHECK(preview.GetStatistics().GetExecution().isEmpty() == true);
    // Each change redraws the unchanged World once in the new mode.
    const auto present = [&](renderer::RenderGraphExecution execution) {
        const usize before = presented;
        preview.SetExecution(execution);
        REQUIRE(TickUntilDisplay(preview, [&]() { return presented > before; }) == true);
        const renderer::RenderGraphExecutionReport report = preview.GetExecutionReport();
        CHECK(report.Execution == execution);
        CHECK(report.Result == rhi::RasterStatus::Ready);
        return report;
    };
    const renderer::RenderGraphExecutionReport serial = present(renderer::RenderGraphExecution::OrderedGraph);
    CHECK(serial.RasterPasses == 2);
    CHECK(preview.GetImage() == direct);
    CHECK(preview.GetStatistics().GetExecution().contains(
              QStringLiteral("Serial ordered graph: 2 passes, 2 physical")) == true);
    const renderer::RenderGraphExecutionReport merged = present(renderer::RenderGraphExecution::MergedOrderedGraph);
    CHECK(merged.RasterPasses == 1);
    CHECK(merged.MergedPasses == 1);
    CHECK(GetMergedGpuScopes(serial).isEmpty() == true);
    const QJsonArray groups = GetMergedGpuScopes(merged);
    REQUIRE(groups.size() == 1);
    CHECK(groups.first().toArray() == QJsonArray{1, 2});
    CHECK(preview.GetImage() == direct);
    const QString summary = preview.GetStatistics().GetExecution();
    CHECK(summary.contains(QStringLiteral("Merged ordered graph: 2 passes, 1 physical")) == true);
    CHECK(summary.contains(QStringLiteral("merged into")) == true);
    // A reload activates a new generation, which adopts the merged mode without another request.
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_MERGE_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntilDisplay(preview, [&]() { return preview.GetPresentedGeneration() == 2; }) == true);
    CHECK(preview.GetExecutionReport().Execution == renderer::RenderGraphExecution::MergedOrderedGraph);
    CHECK(preview.GetExecutionReport().RasterPasses == 1);
    CHECK(preview.GetImage() == direct);
    // The World viewport always describes its editor grid, an overlay outside the ordered profile. Ordered
    // recording leaves it out, so the merged lowering still admits the World and draws the image without it.
    RenderGraphExtraction gridded = extraction;
    gridded.View.WorldGrid = { .IsVisible = true, .FocusDistance = 5, .Width = WIDTH, .Height = HEIGHT };
    gridded.Revision = 2;
    const usize beforeGrid = presented;
    preview.SetExtraction(gridded);
    REQUIRE(TickUntilDisplay(preview, [&]() { return presented > beforeGrid; }) == true);
    INFO(preview.GetDisplayStatus().toStdString());
    CHECK(preview.GetExecutionReport().Result == rhi::RasterStatus::Ready);
    CHECK(preview.GetExecutionReport().RasterPasses == 1);
    CHECK(preview.GetImage() == direct);
    CHECK(preview.GetStatistics().GetExecution().contains(QStringLiteral("editor grid hidden")) == true);
    // Back to Direct, the same World revision is drawn at once with its grid, not refused as an ordered view.
    const usize beforeDirect = presented;
    preview.SetExecution(renderer::RenderGraphExecution::Direct);
    REQUIRE(TickUntilDisplay(preview, [&]() { return presented > beforeDirect; }) == true);
    CHECK(preview.GetDisplayStatus().contains(QStringLiteral("frame is kept")) == false);
    CHECK(preview.GetStatus().contains(QStringLiteral("World revision 2")) == true);
    preview.SetExecution(renderer::RenderGraphExecution::MergedOrderedGraph);
    const usize beforeMerged = presented;
    REQUIRE(TickUntilDisplay(preview, [&]() { return presented > beforeMerged; }) == true);
    CHECK(preview.GetImage() == direct);
    // The sampled-read control keeps its boundary and the summary names the read. Transparent draws are admitted
    // only in all-raster graphs, so the control's two opaque passes draw the opaque item alone.
    RenderScene opaque = MakeScene({0, 0, 1, 1});
    RenderGraphExtraction opaqueExtraction;
    REQUIRE(MakeRenderGraphExtraction(opaque, {}, 3, opaqueExtraction, error) == true);
    preview.SetExtraction(opaqueExtraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_MERGE_SPLIT_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntilDisplay(preview, [&]() { return preview.GetPresentedGeneration() == 3; }) == true);
    CHECK(preview.GetExecutionReport().RasterPasses == 3);
    CHECK(preview.GetStatistics().GetExecution().contains(QStringLiteral("stays split")) == true);
    CHECK(preview.GetStatistics().GetExecution().contains(QStringLiteral("samples resource")) == true);
    // Back to Direct: the row disappears.
    const usize before = presented;
    preview.SetExecution(renderer::RenderGraphExecution::Direct);
    REQUIRE(TickUntilDisplay(preview, [&]() { return presented > before; }) == true);
    CHECK(preview.GetStatistics().GetExecution().isEmpty() == true);
    preview.Detach();
}

TEST_CASE("RG3b preview publishes only complete frames and matches the live path", "[editor][render-graph][preview]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    const math::Vector4 tint{.25F, .5F, .75F, 1};
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction(tint, 1));

    // Pending: the candidate prepares and nothing is presented yet.
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    CHECK(preview.GetImage().isNull() == true);
    CHECK(preview.GetStatistics().GetCpuMilliseconds().GetCount() == 0);
    CHECK(preview.GetStatistics().GetReadbackMilliseconds().GetCount() == 0);
    CHECK(preview.GetPresentedGeneration() == 0);
    CHECK(preview.GetTargetSize() == QSize(WIDTH, HEIGHT));

    // Successful: the first frame of generation 1 at extraction revision 1.
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; }) == true);
    CHECK(preview.GetPresentedRevision() == 1);
    CHECK(preview.GetReport().ActiveGeneration == 1);
    CheckCenter(preview.GetImage(), 64, 128, 191);
    const QImage presented = preview.GetImage();

    // Preview/live parity on the frozen fixture: identical bytes from the compiled host path.
    const QImage live = RenderLive(device, tint);
    CHECK(live == presented);
    preview.Detach();
}

TEST_CASE("A graph that reads unpublished World Data draws empty sets and names them",
          "[editor][render-graph][preview][external-inputs]")
{
    DeviceFixture device({}, false);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    // The pass traces scene queries, so it needs a World that packs for them.
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(MakeScene({1, 0, 0, 1}), {}, 1, extraction, error) == true);
    extraction.View.OrthographicCamera = true;
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_EXTERNAL_INPUT_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    const bool hasFrame = TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; });
    INFO(preview.GetStatus().toStdString());
    REQUIRE(hasFrame == true);
    // No record is active, so no edge paints its color.
    const QImage image = preview.GetImage();
    REQUIRE(image.isNull() == false);
    for (int32 y = 0; y < image.height(); ++y)
    {
        for (int32 x = 0; x < image.width(); ++x)
        {
            CHECK(image.pixelColor(x, y).rgb() == QColor(Qt::black).rgb());
        }
    }
    const QString status = preview.GetDisplayStatus();
    CHECK(status.contains(QStringLiteral("No World Data is published here for Main/edges")) == true);
    CHECK(status.contains(QStringLiteral("0 active records")) == true);
    CHECK(status.contains(QStringLiteral("RenderGraphActivation::SetExternalInput")) == true);

    // The notice belongs to the drawn graph and leaves with it.
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 2; }) == true);
    CHECK(preview.GetDisplayStatus().contains(QStringLiteral("World Data")) == false);
    preview.Detach();
}

TEST_CASE("Pixel inspection explains unavailable attachments without reading stale allocations",
          "[editor][render-graph][viewport-step]")
{
    GraphPixelReader reader;
    RenderGraphTargetCatalogue catalogue;
    RenderGraphTarget target;
    target.Width = WIDTH;
    target.Height = HEIGHT;
    target.Name = QStringLiteral("Main/discarded");
    target.UnavailableReason = QStringLiteral("Discarded by the final pass. Set Store to Store and rebuild.");
    catalogue.Targets.append(target);
    target.Name = QStringLiteral("Main/radiance");
    target.UnavailableReason.clear();
    target.Encoding = format::ColorEncoding::Rgba16Float;
    catalogue.Targets.append(target);
    renderer::RenderGraph graph;
    reader.Begin({1, 0});
    CHECK(reader.IsBusy() == false);
    CHECK(reader.GetReport().contains(QStringLiteral("inside")) == true);
    reader.Begin({0, 0});
    reader.Poll({}, {}, graph, catalogue);
    CHECK(reader.IsBusy() == false);
    const QString report = reader.GetReport();
    CHECK(report.contains(QStringLiteral("Main/discarded")) == true);
    CHECK(report.contains(QStringLiteral("Set Store")) == true);
    CHECK(report.contains(QStringLiteral("Main/radiance")) == true);
    CHECK(report.contains(QStringLiteral("RGBA16Float")) == true);
    CHECK(report.contains(QStringLiteral("Unsupported readback format")) == true);
    reader.Reset();
    CHECK(reader.GetReport().isEmpty() == true);
}

TEST_CASE("World viewport and Renderer canvas share graph controls with Properties hidden",
          "[editor][render-graph][viewport-step]")
{
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.UseProjectGraph(workspace);
    workspace.show();
    QCoreApplication::processEvents();
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    QMenu* debugOrNull = viewport.findChild<QMenu*>(QStringLiteral("viewportDebugMenu"));
    REQUIRE(debugOrNull != nullptr);
    QAction* pauseOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportPauseGraph"));
    QAction* stepOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportStepGraph"));
    QAction* resumeOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportResumeGraph"));
    QAction* inspectOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportInspectPixel"));
    REQUIRE(pauseOrNull != nullptr);
    REQUIRE(stepOrNull != nullptr);
    REQUIRE(resumeOrNull != nullptr);
    REQUIRE(inspectOrNull != nullptr);
    QAction* cpuOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportStepCpu"));
    QAction* cancelOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportCancelCpu"));
    QAction* executionOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportExecution"));
    REQUIRE(cpuOrNull != nullptr);
    REQUIRE(cancelOrNull != nullptr);
    REQUIRE(executionOrNull != nullptr);
    const QList<QAction*>
        actions{pauseOrNull, stepOrNull, cpuOrNull, executionOrNull, cancelOrNull, resumeOrNull, inspectOrNull};
    REQUIRE(debugOrNull->actions() == actions);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    bool hasSameActions = false;
    QTimer::singleShot(0, &canvas, [&]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (menuOrNull != nullptr)
        {
            QMenu* graphOrNull = menuOrNull->findChild<QMenu*>(QStringLiteral("viewportDebugMenu"));
            hasSameActions = graphOrNull != nullptr && graphOrNull->actions() == actions;
            menuOrNull->close();
            pauseOrNull->trigger();
        }
    });
    Q_EMIT canvas.ContextMenuRequested({}, canvas.mapToGlobal(canvas.rect().center()));
    REQUIRE(hasSameActions == true);
    REQUIRE(workspace.GetPreviewOrNull()->IsPaused() == true);
    REQUIRE(stepOrNull->isEnabled() == true);
    stepOrNull->trigger();
    QPlainTextEdit* valuesOrNull = workspace.findChild<QPlainTextEdit*>(QStringLiteral("viewportPixelValues"));
    REQUIRE(valuesOrNull != nullptr);
    CHECK(valuesOrNull->isReadOnly() == true);
    CHECK(valuesOrNull->toPlainText().contains(QStringLiteral("Open a drawable World")) == true);
    CHECK(propertiesOrNull->isHidden() == true);
    resumeOrNull->trigger();
    CHECK(workspace.GetPreviewOrNull()->IsPaused() == false);
    CHECK(stepOrNull->isEnabled() == false);
}

namespace
{
void ConfirmCpuSource(QWidget& inoutOwner, bool shouldRun)
{
    QTimer::singleShot(0, &inoutOwner, [shouldRun]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull != nullptr)
        {
            CHECK(boxOrNull->defaultButton() == boxOrNull->button(QMessageBox::Cancel));
            for (QAbstractButton* button : boxOrNull->buttons())
            {
                if ((boxOrNull->buttonRole(button) == QMessageBox::AcceptRole) == shouldRun)
                {
                    button->click();
                    return;
                }
            }
            boxOrNull->reject();
        }
    });
}

void WriteCpuEvidence(QWidget& inoutWidget, const QString& name)
{
    const QString path = qEnvironmentVariable("LUDUS_CPU_EDITOR_EVIDENCE");
    if (path.isEmpty() == false)
    {
        QCoreApplication::processEvents();
        REQUIRE(inoutWidget.grab().save(QDir(path).filePath(name)) == true);
    }
}
} // namespace

TEST_CASE("CPU graph capture and stepping share the World without a GPU generation", "[editor][cpu-graph-editor]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 180000;
    constexpr int32 VIEW_WIDTH = 192;
    constexpr int32 VIEW_HEIGHT = 128;
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    const QString tools = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    const QString sdk = qEnvironmentVariable("LUDUS_CPU_SDK");
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString project = temporary.filePath(QStringLiteral("portable"));
    const auto invoke = [&](const QStringList& arguments) {
        QProcess process;
        process.setWorkingDirectory(QDir(tools).filePath(QStringLiteral("scripts/python")));
        process.start(python, QStringList{QStringLiteral("-m"), QStringLiteral("ludus_tools")} + arguments);
        REQUIRE(process.waitForFinished(TIMEOUT_MILLISECONDS) == true);
        INFO(process.readAllStandardError().toStdString());
        REQUIRE(process.exitCode() == 0);
    };
    if (sdk.isEmpty() == false)
    {
        invoke({QStringLiteral("project"),
                QStringLiteral("create"),
                project,
                QStringLiteral("--name"),
                QStringLiteral("CpuEditor"),
                QStringLiteral("--sdk"),
                sdk});
    }
    const QString folder = QDir(project).filePath(QStringLiteral("graphs"));
    REQUIRE(QDir().mkpath(folder) == true);
    const auto makeGraph = [&](const QString& name) {
        const QString package = QDir(folder).filePath(name);
        invoke({QStringLiteral("render-graph"),
                QStringLiteral("new"),
                package,
                QStringLiteral("--template"),
                name,
                QStringLiteral("--renderer-static"),
                QStringLiteral("--output"),
                QStringLiteral("offscreen"),
                QStringLiteral("--profiles"),
                QStringLiteral("spirv")});
        return QDir(package).filePath(QStringLiteral("main.lurender.json"));
    };
    const QString starter = makeGraph(QStringLiteral("secondary-ray-starter"));
    const QString hardware = makeGraph(QStringLiteral("visibility-secondary-rays"));
    const auto readSources = [&]() {
        QMap<QString, QByteArray> sources;
        QDirIterator files(folder, QDir::Files, QDirIterator::Subdirectories);
        while (files.hasNext() == true)
        {
            QFile file(files.next());
            REQUIRE(file.open(QIODevice::ReadOnly) == true);
            sources.insert(file.fileName(), file.readAll());
        }
        return sources;
    };
    const QMap<QString, QByteArray> original = readSources();
    RenderPreview source;
    source.Resize(VIEW_WIDTH, VIEW_HEIGHT);
    REQUIRE(source.SetScene(MakeScene({1, 1, 1, 1})) == true);
    source.Orbit(30, 0);
    renderer::ViewDescription chosen;
    QString error;
    REQUIRE(source.DescribeConventionalView(VIEW_WIDTH, VIEW_HEIGHT, chosen, error) == true);
    const uint64 camera = source.GetCameraRevision();
    RendererWorkspace workspace({python, {}, tools});
    workspace.SetProject(project, 1);
    workspace.SetLivePreview(false);
    if (sdk.isEmpty() == true)
    {
        RenderGraphBuildSettings settings;
        settings.ShouldOverrideTools = true;
        settings.Tools.Helper = QStringLiteral(LUDUS_EDITOR_TEST_RENDER_GRAPH_HELPER);
        settings.Tools.Compiler = QStringLiteral(LUDUS_EDITOR_TEST_SLANG);
        workspace.SetBuildSettings(settings);
    }
    workspace.SetPreviewSource(&source);
    REQUIRE(workspace.OpenGraph(starter) == true);
    RenderGraphPreview& preview = *workspace.GetPreviewOrNull();
    REQUIRE(preview.IsAttached() == false);
    QAction* stepOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportStepCpu"));
    QAction* cancelOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportCancelCpu"));
    QPlainTextEdit* valuesOrNull = workspace.findChild<QPlainTextEdit*>(QStringLiteral("viewportPixelValues"));
    REQUIRE(stepOrNull != nullptr);
    REQUIRE(cancelOrNull != nullptr);
    REQUIRE(valuesOrNull != nullptr);
    preview.SetPaused(true);
    const auto waitForStep = [&]() {
        REQUIRE(QTest::qWaitFor([&]() { return stepOrNull->isEnabled(); }, TIMEOUT_MILLISECONDS) == true);
    };
    ConfirmCpuSource(workspace, false);
    stepOrNull->trigger();
    CHECK(preview.GetImage().isNull() == true);
    CHECK(cancelOrNull->isVisible() == false);
    ConfirmCpuSource(workspace, true);
    stepOrNull->trigger();
    INFO(valuesOrNull->toPlainText().toStdString());
    REQUIRE(cancelOrNull->isVisible() == true);
    CHECK(valuesOrNull->toPlainText().contains(QStringLiteral("Compiling")) == true);
    waitForStep();
    INFO(valuesOrNull->toPlainText().toStdString());
    REQUIRE(preview.HasCpuStep() == true);
    REQUIRE(preview.GetImage().size() == QSize(VIEW_WIDTH, VIEW_HEIGHT));
    renderer::ViewDescription presented;
    REQUIRE(preview.TryGetPresentedView(presented) == true);
    CHECK(presented.WorldToClip == chosen.WorldToClip);
    CHECK(preview.GetImage().pixelColor(0, 0) != preview.GetImage().pixelColor(VIEW_WIDTH / 2, VIEW_HEIGHT / 2));
    CHECK(preview.GetPresentedRender().Serial == 1);
    CHECK(preview.GetPresentedRender().Revision == source.GetWorldRevision());
    preview.InspectPixel({0.5, 0.5});
    const QString report = preview.GetPixelReport();
    INFO(report.toStdString());
    CHECK(report.contains(QStringLiteral("Main/color")) == true);
    CHECK(report.contains(QStringLiteral("RGBA8Unorm")) == true);
    CHECK(report.contains(QStringLiteral("Depth32Float")) == true);
    CHECK(report.contains(QStringLiteral("Main/transport/visibility")) == true);
    CHECK(report.contains(QStringLiteral("B 255")) == true);
    valuesOrNull->window()->resize(780, 340);
    WriteCpuEvidence(*valuesOrNull->window(), QStringLiteral("step.png"));
    stepOrNull->trigger();
    waitForStep();
    REQUIRE(preview.GetPresentedRender().Serial == 2);
    const QImage previous = preview.GetImage();
    QAction* executionOrNull = workspace.findChild<QAction*>(QStringLiteral("viewportExecution"));
    QComboBox* placementOrNull = workspace.findChild<QComboBox*>(QStringLiteral("graphPlacement"));
    QComboBox* scheduleOrNull = workspace.findChild<QComboBox*>(QStringLiteral("graphSchedule"));
    QLineEdit* pinsOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("graphPins"));
    QPushButton* validateOrNull = workspace.findChild<QPushButton*>(QStringLiteral("graphValidate"));
    QPushButton* copyOrNull = workspace.findChild<QPushButton*>(QStringLiteral("graphCopyPlan"));
    QPushButton* replayOrNull = workspace.findChild<QPushButton*>(QStringLiteral("graphReplay"));
    QTreeWidget* planOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("graphAssignment"));
    REQUIRE(executionOrNull != nullptr);
    REQUIRE(placementOrNull != nullptr);
    REQUIRE(scheduleOrNull != nullptr);
    REQUIRE(pinsOrNull != nullptr);
    REQUIRE(validateOrNull != nullptr);
    REQUIRE(copyOrNull != nullptr);
    REQUIRE(replayOrNull != nullptr);
    REQUIRE(planOrNull != nullptr);
    executionOrNull->trigger();
    placementOrNull->setCurrentIndex(placementOrNull->findData(QStringLiteral("automatic")));
    scheduleOrNull->setCurrentIndex(scheduleOrNull->findData(QStringLiteral("concurrent")));
    pinsOrNull->setText(QStringLiteral("Main/output=cpu"));
    ConfirmCpuSource(workspace, true);
    validateOrNull->click();
    waitForStep();
    INFO(valuesOrNull->toPlainText().toStdString());
    REQUIRE(planOrNull->topLevelItemCount() > 0);
    REQUIRE(copyOrNull->isEnabled() == true);
    CHECK(preview.GetPresentedRender().Serial == 2);
    CHECK(preview.GetImage() == previous);
    valuesOrNull->window()->resize(900, 690);
    WriteCpuEvidence(*valuesOrNull->window(), QStringLiteral("execution.png"));
    copyOrNull->click();
    const QString frozen = QApplication::clipboard()->text();
    CHECK(frozen.contains(QStringLiteral("concurrent")) == true);
    CHECK(frozen.contains(QStringLiteral("digest")) == true);
    pinsOrNull->setText(QStringLiteral("Main/output=gpu:999"));
    ConfirmCpuSource(workspace, true);
    validateOrNull->click();
    waitForStep();
    CHECK(valuesOrNull->toPlainText().contains(QStringLiteral("gpu:999")) == true);
    CHECK(preview.GetImage() == previous);
    copyOrNull->click();
    CHECK(QApplication::clipboard()->text() == frozen);
    replayOrNull->click();
    REQUIRE(workspace.GetCaptureExecution().contains(QStringLiteral("digest")) == true);
    ConfirmCpuSource(workspace, true);
    stepOrNull->trigger();
    waitForStep();
    INFO(valuesOrNull->toPlainText().toStdString());
    REQUIRE(preview.GetImage() == previous);
    CHECK(preview.GetPresentedRender().Serial == 1);

    ReferenceCaptureWindow capture(&source);
    capture.SetProjectGraph(&workspace);
    QComboBox* choiceOrNull = capture.findChild<QComboBox*>(QStringLiteral("referenceSource"));
    QSpinBox* sizeOrNull = capture.findChild<QSpinBox*>(QStringLiteral("referenceLongSide"));
    REQUIRE(choiceOrNull != nullptr);
    REQUIRE(sizeOrNull != nullptr);
    choiceOrNull->setCurrentIndex(CAPTURE_SOURCE_CPU_INDEX);
    sizeOrNull->setValue(VIEW_WIDTH);
    capture.show();
    QSignalSpy completed(&capture, &ReferenceCaptureWindow::CaptureFinished);
    ConfirmCpuSource(capture, true);
    REQUIRE(capture.StartCapture() == true);
    REQUIRE(completed.wait(TIMEOUT_MILLISECONDS) == true);
    INFO(capture.GetStatusText().toStdString());
    REQUIRE(capture.GetImage() == previous);
    const QString file = temporary.filePath(QStringLiteral("frame.png"));
    REQUIRE(capture.SaveCapture(file, error) == true);
    CHECK(QImage(file).convertToFormat(previous.format()) == previous);
    WriteCpuEvidence(capture, QStringLiteral("capture.png"));
    ConfirmCpuSource(capture, true);
    REQUIRE(capture.StartCapture() == true);
    capture.StopCapture();
    REQUIRE(completed.wait(TIMEOUT_MILLISECONDS) == true);
    CHECK(capture.GetStatusText().contains(QStringLiteral("cancelled")) == true);
    CHECK(capture.GetImage() == previous);
    CHECK(source.GetCameraRevision() == camera);

    // A camera edit invalidates the history. Cancelling this new build keeps the displayed camera and texels.
    source.Orbit(30, 0);
    REQUIRE(source.GetCameraRevision() != camera);
    ConfirmCpuSource(workspace, true);
    stepOrNull->trigger();
    REQUIRE(cancelOrNull->isVisible() == true);
    cancelOrNull->trigger();
    waitForStep();
    CHECK(valuesOrNull->toPlainText().contains(QStringLiteral("cancelled")) == true);
    REQUIRE(preview.TryGetPresentedView(presented) == true);
    CHECK(presented.WorldToClip == chosen.WorldToClip);
    CHECK(preview.GetImage() == previous);

    REQUIRE(workspace.OpenGraph(hardware) == true);
    ConfirmCpuSource(workspace, true);
    stepOrNull->trigger();
    CHECK(preview.GetImage() == previous);
    waitForStep();
    INFO(valuesOrNull->toPlainText().toStdString());
    CHECK(valuesOrNull->toPlainText().contains(QStringLiteral("hardware_ray_queries")) == true);
    CHECK(valuesOrNull->toPlainText().contains(QStringLiteral("ComputeBvh")) == true);
    CHECK(preview.GetImage() == previous);
    WriteCpuEvidence(*valuesOrNull->window(), QStringLiteral("rejection.png"));
    preview.InspectPixel({0.5, 0.5});
    CHECK(preview.GetPixelReport() == report);
    CHECK(readSources() == original);
    CHECK(preview.IsAttached() == false);
    workspace.SetPreviewSource(nullptr);
}

TEST_CASE("Paused World graph steps exactly once and probes the published attachments",
          "[editor][render-graph][viewport-step]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({.25F, .5F, .75F, 1}, 1));
    const QString package = QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE);
    REQUIRE(preview.Load(package) == RenderGraphPreviewLoad::Staged);
    QSignalSpy submitted(&preview, &RenderGraphPreview::SubmissionRecorded);
    QSignalSpy presented(&preview, &RenderGraphPreview::FramePresented);
    REQUIRE(TickUntil(preview, [&]() { return presented.count() == 1; }) == true);
    preview.SetPaused(true);
    const QImage first = preview.GetImage();
    preview.InspectPixel({0.5, 0.5});
    REQUIRE(TickUntil(preview, [&]() { return preview.IsReadingPixel() == false; }) == true);
    const QString values = preview.GetPixelReport();
    INFO(values.toStdString());
    CHECK(values.contains(QStringLiteral("Main/color")) == true);
    CHECK(values.contains(QStringLiteral("RGBA8Unorm")) == true);
    CHECK(values.contains(QStringLiteral("R 64")) == true);
    CHECK(values.contains(QStringLiteral("G 128")) == true);
    CHECK(values.contains(QStringLiteral("B 191")) == true);
    CHECK(values.contains(QStringLiteral("Main/depth")) == true);
    CHECK(values.contains(QStringLiteral("Depth32Float")) == true);
    CHECK(values.contains(QStringLiteral("depth 0.5 (0x3f000000)")) == true);
    CHECK(submitted.count() == 1);
    REQUIRE(preview.Step() == true);
    CHECK(preview.Step() == false);
    // This later edit belongs to the next step, even if it arrives before submission.
    preview.SetExtraction(MakeExtraction({1, 0, 0, 1}, 2));
    REQUIRE(TickUntil(preview, [&]() { return presented.count() == 2; }) == true);
    CHECK(preview.GetPresentedRevision() == 1);
    CHECK(preview.GetPresentedRender().Serial == 2);
    CHECK(preview.GetImage() == first);
    preview.SetReferenceSize({WIDTH * 2, HEIGHT * 2});
    REQUIRE(preview.Load(package) == RenderGraphPreviewLoad::Staged);
    constexpr usize IDLE_TICKS = 16;
    for (usize tick = 0; tick < IDLE_TICKS; ++tick)
    {
        preview.Tick();
    }
    CHECK(submitted.count() == 2);
    CHECK(preview.GetImage() == first);
    REQUIRE(preview.Step() == true);
    REQUIRE(TickUntil(preview, [&]() {
                if (presented.count() == 2)
                {
                    CHECK(preview.GetImage() == first);
                }
                return presented.count() == 3;
            }) == true);
    CHECK(preview.GetPresentedGeneration() == 2);
    CHECK(preview.GetPresentedRevision() == 2);
    CHECK(submitted.count() == 3);
    CheckCenter(preview.GetImage(), 255, 0, 0);
    const QImage replacement = preview.GetImage();
    CHECK(preview.Load(QStringLiteral("missing.lurgrt")) == RenderGraphPreviewLoad::Unreadable);
    CHECK(preview.Step() == false);
    CHECK(preview.GetImage() == replacement);
    CHECK(preview.GetDisplayStatus().isEmpty() == false);
    preview.InspectPixel({0, 0});
    preview.Tick();
    preview.Detach();
    CHECK(preview.IsReadingPixel() == false);
    CHECK(preview.HasPendingWork() == false);
}

TEST_CASE("A requested package counts as pending work until a Tick stages it", "[editor][render-graph][preview]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    RenderGraphPreview preview = MakePreview();
    const QString package = QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE);
    // Without a device or a size no Tick can start the request, so polling for it would never end.
    REQUIRE(preview.Load(package) == RenderGraphPreviewLoad::Waiting);
    CHECK(preview.HasPendingWork() == false);
    preview.SetReferenceSize({});
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    CHECK(preview.HasPendingWork() == false);
    CHECK(preview.GetReport().CandidateGeneration == 0);
    preview.SetReferenceSize({WIDTH, HEIGHT});
    CHECK(preview.HasPendingWork() == true);
    preview.SetExtraction(MakeExtraction({.25F, .5F, .75F, 1}, 1));
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetPresentedRevision() == 1 && preview.HasPendingWork() == false;
            }) == true);
    CHECK(preview.GetReport().CandidateGeneration == 1);

    // A renderer switch loads the package again on the next Tick.
    preview.SetForceRaster(true);
    CHECK(preview.GetReport().CandidateGeneration == 1);
    CHECK(preview.HasPendingWork() == true);
    REQUIRE(TickUntil(preview, [&]() { return preview.HasPendingWork() == false; }) == true);
    CHECK(preview.GetReport().CandidateGeneration == 2);
    // A paused preview starts nothing until it steps or resumes.
    preview.SetPaused(true);
    preview.SetForceRaster(false);
    CHECK(preview.HasPendingWork() == false);
    preview.SetPaused(false);
    CHECK(preview.HasPendingWork() == true);
    preview.Detach();
}

TEST_CASE("A preview keeps loading or drawing only the package bytes it read", "[editor][render-graph][preview]")
{
    const QString original = QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE);
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString package = directory.filePath(QStringLiteral("graph.lurgrt"));
    REQUIRE(QFile::copy(original, package) == true);
    RenderGraphPreview preview = MakePreview();
    CHECK(preview.IsLoadingOrDrawing(package, package) == false);
    REQUIRE(preview.Load(package, package) == RenderGraphPreviewLoad::Waiting);
    CHECK(preview.IsLoadingOrDrawing(package, package) == true);
    CHECK(preview.IsLoadingOrDrawing(original, package) == false);
    CHECK(preview.IsLoadingOrDrawing(package, original) == false);
    // Cooked again in place: the same path now names another input.
    QFile file(package);
    REQUIRE(file.open(QIODevice::Append) == true);
    REQUIRE(file.write("changed") > 0);
    file.close();
    CHECK(preview.IsLoadingOrDrawing(package, package) == false);
    REQUIRE(QFile::remove(package) == true);
    CHECK(preview.IsLoadingOrDrawing(package, package) == false);
    CHECK(preview.Load(package, package) == RenderGraphPreviewLoad::Unreadable);
    CHECK(preview.IsLoadingOrDrawing(package, package) == false);
}

TEST_CASE("Ray preview advances stochastic samples without a scene edit and raster preview becomes idle",
          "[editor][render-graph][preview][progressive]")
{
    DeviceFixture device({}, true);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    renderer::RenderGraphRenderer automatic;
    REQUIRE(renderer::SelectRenderGraphRenderer(device.Device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    if (automatic != renderer::RenderGraphRenderer::HardwareRayTracing)
    {
        SKIP("[capability-unavailable:inline-ray-queries] Native ray queries are unavailable on this host");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    // A lit World: its default material scatters stochastic samples, which pure emission would not.
    RenderScene scene = MakeScene({1, 0, 0, 1});
    scene.Lit = true;
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    extraction.View.OrthographicCamera = true;
    preview.SetExtraction(extraction);
    QSignalSpy presented(&preview, &RenderGraphPreview::FramePresented);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_PROGRESSIVE_RAY_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    // A cold native ray pipeline can outlast the short polling window used by raster fixtures.
    constexpr int64 PIPELINE_PREPARATION_TIMEOUT_MILLISECONDS = 10000;
    constexpr uint32 PREPARATION_POLL_MICROSECONDS = 200;
    QElapsedTimer preparation;
    preparation.start();
    while (presented.count() == 0 && preparation.elapsed() < PIPELINE_PREPARATION_TIMEOUT_MILLISECONDS)
    {
        preview.Tick();
        QThread::usleep(PREPARATION_POLL_MICROSECONDS);
    }
    INFO(preview.GetStatus().toStdString());
    REQUIRE(presented.count() >= 1);
    const QImage first = preview.GetImage();
    const uint64 rayGeneration = preview.GetPresentedGeneration();
    preview.SetPaused(true);
    const uint32 firstSamples = preview.GetPresentedRender().Samples;
    REQUIRE(preview.Step() == true);
    REQUIRE(TickUntil(preview, [&]() { return presented.count() >= 2; }) == true);
    CHECK(preview.GetPresentedRender().Samples == firstSamples + 1);
    preview.Tick();
    CHECK(preview.IsStepping() == false);
    const QImage second = preview.GetImage();
    CHECK(second != first);
    CHECK(preview.GetPresentedGeneration() == rayGeneration);
    CHECK(preview.GetPresentedRevision() == 1);
    // Repeating the same extraction revision must not restart history at sample zero.
    preview.SetExtraction(extraction);
    REQUIRE(preview.Step() == true);
    REQUIRE(TickUntil(preview, [&]() { return presented.count() >= 3; }) == true);
    CHECK(preview.GetImage() != second);
    CHECK(preview.GetPresentedRevision() == 1);
    // Identical inputs isolate a history restart from geometric changes caused by camera movement.
    extraction.Revision = 2;
    preview.SetExtraction(extraction);
    REQUIRE(preview.Step() == true);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 2; }) == true);
    CHECK(preview.GetPresentedRender().Samples == firstSamples);
    CHECK(preview.GetImage() != first);
    preview.SetPaused(false);
    REQUIRE(TickUntil(preview, [&]() { return presented.count() > 4; }) == true);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() != rayGeneration; }) == true);
    const qsizetype rasterFrames = presented.count();
    const QImage raster = preview.GetImage();
    constexpr usize IDLE_TICKS = 16;
    for (usize tick = 0; tick < IDLE_TICKS; ++tick)
    {
        preview.Tick();
    }
    CHECK(presented.count() == rasterFrames);
    CHECK(preview.GetImage() == raster);
    preview.Detach();
}

namespace
{
/// Identity of a cooked fixture as the build of a project graph would report it.
RenderGraphPreviewSource MakeProjectSource(const QString& package, const QString& rootFile)
{
    QFile runtime(package);
    REQUIRE(runtime.open(QIODevice::ReadOnly) == true);
    QFile names(GetTargetNamesPath(package));
    REQUIRE(names.open(QIODevice::ReadOnly) == true);
    RenderGraphPreviewSource source;
    source.InputIdentity = QByteArrayLiteral("project-source");
    source.Configuration = QStringLiteral("Default");
    source.Generation =
        QJsonDocument::fromJson(names.readAll()).object().value(QStringLiteral("generation")).toString().toLatin1();
    source.RuntimeIdentity = QCryptographicHash::hash(runtime.readAll(), QCryptographicHash::Sha256).toHex();
    source.RootFile = rootFile;
    source.SourceRevision = 1;
    return source;
}

/// Copy an SDK consumer graph into the project and open it with Properties hidden, as from the canvas alone.
void OpenConsumerGraph(RendererWorkspace& inoutWorkspace,
                       const QTemporaryDir& project,
                       const QString& fixture,
                       const QStringList& files)
{
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/") + fixture);
    for (const QString& file : files)
    {
        REQUIRE(QFile::copy(source.filePath(file), QDir(project.path()).filePath(file)) == true);
    }
    inoutWorkspace.SetProject(project.path(), 1);
    inoutWorkspace.SetLivePreview(false);
    REQUIRE(inoutWorkspace.OpenGraph(QDir(project.path()).filePath(files.first())) == true);
    inoutWorkspace.show();
    QWidget* properties = inoutWorkspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();
}

/// Select the first participation row of a role.
void SelectParticipationRole(const RenderGraphSceneParticipationView& panel, format::SceneRole role)
{
    QTableWidget* rows = panel.findChild<QTableWidget*>(QStringLiteral("renderGraphParticipationRows"));
    REQUIRE(rows != nullptr);
    const QVector<RenderGraphParticipationRow>& drawing = panel.GetSnapshot().Drawing;
    for (qsizetype row = 0; row < drawing.size(); ++row)
    {
        if (drawing[row].Record.Role == role)
        {
            rows->setCurrentCell(static_cast<int32>(row), 0);
            return;
        }
    }
    FAIL("The object has no row for this role");
}
} // namespace

TEST_CASE("Rejected and superseded replacements keep the drawing plan and an object's way to its nested pass",
          "[editor][render-graph][preview][scene-domains]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QString root = QStringLiteral("main.lurender.json");
    const QString library = QStringLiteral("rasterize.lurender.json");
    OpenConsumerGraph(workspace, project, QStringLiteral("offscreen"), {root, library});
    const QString package = QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE);
    const RenderGraphPreviewSource source = MakeProjectSource(package, root);
    RenderGraphPreview& preview = *workspace.GetPreviewOrNull();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(package, {}, source) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    const QImage green = preview.GetImage();
    const uint64 generation = preview.GetReport().ActiveGeneration;

    // World object -> its drawing pass, which a nested graph authors -> back to the object.
    const QString object = MakeScene({0, 1, 0, 1}).Objects.first().Id;
    RenderGraphSceneParticipationView* panelOrNull = workspace.findChild<RenderGraphSceneParticipationView*>();
    REQUIRE(panelOrNull != nullptr);
    workspace.ShowObjectParticipation(object, QStringLiteral("World.Triangle"));
    CHECK(panelOrNull->GetSnapshot().HasGraph == true);
    CHECK(panelOrNull->GetSnapshot().Replacement.isEmpty() == true);
    CHECK(panelOrNull->GetSnapshot().ObjectName == QStringLiteral("World.Triangle"));
    const QString plan = panelOrNull->GetSnapshot().Plan;
    CHECK(plan.contains(root) == true);
    CHECK(plan.contains(QString::fromLatin1(source.Generation.first(12))) == true);
    SelectParticipationRole(*panelOrNull, format::SceneRole::Receiver);
    QPushButton* openOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphParticipationOpenPass"));
    REQUIRE(openOrNull != nullptr);
    openOrNull->click();
    CHECK(workspace.GetCanvas().GetFile() == library);
    CHECK(workspace.GetCanvas().GetSelectedNodes() == QStringList{QStringLiteral("draw")});
    QSignalSpy shown(&workspace, &RendererWorkspace::WorldObjectRequested);
    QPushButton* showOrNull =
        panelOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphParticipationShowObject"));
    REQUIRE(showOrNull != nullptr);
    showOrNull->click();
    REQUIRE(shown.count() == 1);
    CHECK(shown.first().first().toString() == object);

    // A rejected package draws nothing: the plan, the object's rows and the image stay, and the cause is beside them.
    QFile runtime(package);
    REQUIRE(runtime.open(QIODevice::ReadOnly) == true);
    CHECK(preview.Load(
              WriteBytes(project, QStringLiteral("truncated.lurgrt"), runtime.readAll().left(TRUNCATED_BYTES))) ==
          RenderGraphPreviewLoad::Malformed);
    workspace.ShowObjectParticipation(object, QStringLiteral("World.Triangle"));
    CHECK(panelOrNull->GetSnapshot().Plan == plan);
    CHECK(panelOrNull->GetSnapshot().Replacement.contains(QStringLiteral("rejected")) == true);
    SelectParticipationRole(*panelOrNull, format::SceneRole::Receiver);
    CHECK(openOrNull->isEnabled() == true);
    CHECK(preview.GetImage() == green);

    // Two builds and two Worlds arrive before a frame. Only the last pair replaces the drawing one, never a mixture.
    REQUIRE(preview.Load(package, {}, source) == RenderGraphPreviewLoad::Staged);
    const uint64 superseded = preview.GetReport().CandidateGeneration;
    preview.SetExtraction(MakeExtraction({0, 0, 1, 1}, 2));
    REQUIRE(preview.Load(package, {}, source) == RenderGraphPreviewLoad::Staged);
    const uint64 replacement = preview.GetReport().CandidateGeneration;
    CHECK(replacement > superseded);
    preview.SetExtraction(MakeExtraction({1, 0, 0, 1}, 3));
    bool hasMixed = false;
    REQUIRE(TickUntil(preview, [&]() {
                const renderer::SceneParticipationReport drawing =
                    preview.GetSceneParticipationReport(renderer::SceneExtraction::Drawing);
                QVector<RenderGraphParticipationRow> rows;
                hasMixed = hasMixed == true || drawing.Members != 1 || drawing.SceneRevision == 2 ||
                           preview.GetReport().ActiveGeneration == superseded || preview.GetImage().isNull() == true ||
                           preview.GetObjectParticipation(renderer::SceneExtraction::Drawing, object, rows) == false ||
                           rows.isEmpty() == true;
                return preview.GetPresentedRevision() == 3 && preview.GetPresentedGeneration() == replacement;
            }) == true);
    CHECK(hasMixed == false);
    CHECK(generation != replacement);
    CheckCenter(preview.GetImage(), 255, 0, 0);
    workspace.ShowObjectParticipation(object, QStringLiteral("World.Triangle"));
    CHECK(panelOrNull->GetSnapshot().Replacement.isEmpty() == true);
    preview.Detach();
}

TEST_CASE("Primary, shadow and reflection roles open their own use of a nested graph and return",
          "[editor][render-graph][preview][scene-domains]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    // The three passes share one library graph, so only the Subgraph instance tells them apart.
    QTemporaryDir project;
    const QString root = QStringLiteral("main.lurender.json");
    const QString library = QStringLiteral("library.lurender.json");
    const auto writeGraph = [&project](const QString& name, const QByteArray& source) {
        const QByteArray canonical = EncodeCanonicalJson(QJsonDocument::fromJson(source).object());
        QFile file(QDir(project.path()).filePath(name));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(canonical) == canonical.size());
    };
    writeGraph(root, R"({"version":1,"id":"Main","default":"Default","configurations":[
        {"id":"Default","inputs":[],"outputs":[],"nodes":[{"id":"scene","kind":"Scene"},
            {"id":"primary","kind":"Subgraph","asset":"library.lurender.json","configuration":"Default"},
            {"id":"shadow","kind":"Subgraph","asset":"library.lurender.json","configuration":"Default"},
            {"id":"reflection","kind":"Subgraph","asset":"library.lurender.json","configuration":"Default"}],
         "edges":[]}]})");
    writeGraph(library, R"({"version":1,"id":"Library","default":"Default","configurations":[
        {"id":"Default","inputs":[],"outputs":[],"nodes":[{"id":"draw","kind":"Scene"}],"edges":[]}]})");
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.OpenGraph(QDir(project.path()).filePath(root)) == true);
    workspace.show();
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();

    const QString package = QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE);
    RenderGraphPreview& preview = *workspace.GetPreviewOrNull();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(package, {}, MakeProjectSource(package, root)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    const QString object = MakeScene({0, 1, 0, 1}).Objects.first().Id;
    workspace.ShowObjectParticipation(object, QStringLiteral("World.Triangle"));

    struct RolePass final
    {
        format::SceneRole Role;
        QString Instance;
    };
    const QVector<RolePass> roles{{format::SceneRole::Receiver, QStringLiteral("primary")},
                                  {format::SceneRole::Blocker, QStringLiteral("shadow")},
                                  {format::SceneRole::Surface, QStringLiteral("reflection")}};
    // The drawn fixture has one raster pass, so the rows of a graph with all three are supplied here.
    QVector<renderer::SceneParticipationRecord> records;
    QVector<QString> passes;
    for (const RolePass& role : roles)
    {
        renderer::SceneParticipationRecord record;
        record.SourceId = 1;
        record.Role = role.Role;
        record.Status = renderer::SceneParticipation::Covered;
        record.Pass = static_cast<uint32>(passes.size());
        records.append(record);
        passes.append(QStringLiteral("Main/%1/draw").arg(role.Instance));
    }
    RenderGraphSceneParticipationView* panelOrNull = workspace.findChild<RenderGraphSceneParticipationView*>();
    REQUIRE(panelOrNull != nullptr);
    RenderGraphParticipationSnapshot snapshot = panelOrNull->GetSnapshot();
    snapshot.Drawing = MakeRenderGraphParticipationRows(records, passes);
    QPushButton* openOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphParticipationOpenPass"));
    REQUIRE(openOrNull != nullptr);
    QSignalSpy shown(&workspace, &RendererWorkspace::WorldObjectRequested);
    for (const RolePass& role : roles)
    {
        INFO(role.Instance.toStdString());
        panelOrNull->SetSnapshot(snapshot);
        SelectParticipationRole(*panelOrNull, role.Role);
        openOrNull->click();
        const QVector<RenderGraphHistoryLocation> path = workspace.GetCanvas().GetHistory().GetPath();
        REQUIRE(path.size() == 2);
        CHECK(path.last().File == library);
        CHECK(path.last().Instance == role.Instance);
        CHECK(workspace.GetCanvas().GetSelectedNodes() == QStringList{QStringLiteral("draw")});
        CHECK(properties->isVisible() == false);
        REQUIRE(workspace.GetCanvas().GetHistory().Back() == true);
        CHECK(workspace.GetCanvas().GetHistory().GetPath().last().Instance != role.Instance);
    }
    CHECK(workspace.GetCanvas().GetFile() == root);
    QPushButton* showOrNull =
        panelOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphParticipationShowObject"));
    REQUIRE(showOrNull != nullptr);
    showOrNull->click();
    REQUIRE(shown.count() == 1);
    CHECK(shown.first().first().toString() == object);
    preview.Detach();
}

#if defined(LUDUS_EDITOR_SCENE_DOMAINS_GRAPH_FIXTURE)
TEST_CASE("A broken role is repaired from its object without editing a shader, then undone and reopened",
          "[editor][render-graph][preview][scene-domains]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QString root = QStringLiteral("main.lurender.json");
    OpenConsumerGraph(workspace, project, QStringLiteral("scene_domains"), {root});
    const QString package = QStringLiteral(LUDUS_EDITOR_SCENE_DOMAINS_GRAPH_FIXTURE);
    RenderGraphPreview& preview = *workspace.GetPreviewOrNull();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(package, {}, MakeProjectSource(package, root)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray original = document.GetDraft(root);
    const auto readIntent = [&root](const RenderGraphDocument& saved) {
        const QJsonArray nodes = QJsonDocument::fromJson(saved.GetDraft(root))
                                     .object()
                                     .value(QStringLiteral("configurations"))
                                     .toArray()
                                     .first()
                                     .toObject()
                                     .value(QStringLiteral("nodes"))
                                     .toArray();
        uint32 intent = 0;
        QString problem;
        for (const QJsonValueConstRef node : nodes)
        {
            if (node.toObject().value(QStringLiteral("kind")).toString() == QStringLiteral("Scene"))
            {
                REQUIRE(ReadRenderGraphSceneIntent(node.toObject(), intent, problem) == true);
            }
        }
        return intent;
    };
    const uint32 authored = readIntent(document);
    const uint32 repaired = IncludeSceneClass(authored, format::SceneRole::Blocker, format::SceneClass::Opaque, true);
    REQUIRE(repaired != authored);

    RenderGraphSceneParticipationView* panelOrNull = workspace.findChild<RenderGraphSceneParticipationView*>();
    REQUIRE(panelOrNull != nullptr);
    workspace.ShowObjectParticipation(MakeScene({0, 1, 0, 1}).Objects.first().Id, QStringLiteral("World.Triangle"));
    SelectParticipationRole(*panelOrNull, format::SceneRole::Blocker);
    QPushButton* repairOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphParticipationRepair"));
    REQUIRE(repairOrNull != nullptr);
    CHECK(repairOrNull->isHidden() == false);
    CHECK(repairOrNull->text() == QStringLiteral("Include Opaque"));
    repairOrNull->click();
    CHECK(readIntent(document) == repaired);
    CHECK(document.GetFiles() == QStringList{root});
    workspace.Undo();
    CHECK(document.GetDraft(root) == original);
    workspace.Redo();
    CHECK(readIntent(document) == repaired);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(document.GetPackageRoot(), root) == RenderGraphDocumentStatus::Ok);
    CHECK(readIntent(reopened) == repaired);

    // Excluding a class removes an authored choice: it asks first, and Cancel is the default.
    const auto answer = [&workspace, panelOrNull](bool isAccepted) {
        bool hasAsked = false;
        QTimer::singleShot(0, &workspace, [&hasAsked, isAccepted]() {
            QMessageBox* questionOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            REQUIRE(questionOrNull != nullptr);
            hasAsked = questionOrNull->text().contains(QStringLiteral("Transparent")) == true &&
                       questionOrNull->defaultButton() == questionOrNull->button(QMessageBox::Cancel);
            for (QAbstractButton* button : questionOrNull->buttons())
            {
                if ((questionOrNull->buttonRole(button) == QMessageBox::AcceptRole) == isAccepted)
                {
                    button->click();
                    return;
                }
            }
        });
        Q_EMIT panelOrNull->RepairRequested(format::SceneRole::Receiver, format::SceneClass::Transparent, false);
        CHECK(hasAsked == true);
    };
    answer(false);
    CHECK(readIntent(document) == repaired);
    answer(true);
    CHECK(readIntent(document) ==
          IncludeSceneClass(repaired, format::SceneRole::Receiver, format::SceneClass::Transparent, false));
    workspace.Undo();
    CHECK(readIntent(document) == repaired);
    preview.Detach();
}
#endif

TEST_CASE("RG3b failed and pending candidates keep the last drawable view",
          "[editor][render-graph][preview][resource-inspection-preview]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    QTemporaryDir directory;
    const QByteArray bytes = ReadFixture();
    QFile names(GetTargetNamesPath(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)));
    REQUIRE(names.open(QIODevice::ReadOnly) == true);
    constexpr ludus::foundation::uint64 SOURCE_REVISION = 42;
    const RenderGraphPreviewSource provenance =
    {
        .InputIdentity = QByteArrayLiteral("verified-source"),
        .Configuration = QStringLiteral("Default"),
        .Generation =
            QJsonDocument::fromJson(names.readAll()).object().value(QStringLiteral("generation")).toString().toLatin1(),
        .RuntimeIdentity = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(),
        .SourceRevision = SOURCE_REVISION,
    };
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE), {}, provenance) ==
            RenderGraphPreviewLoad::Staged);
    CHECK(preview.GetActiveSource().InputIdentity.isEmpty() == true);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; }) == true);
    CHECK(preview.GetActiveSource().InputIdentity == provenance.InputIdentity);
    const QImage green = preview.GetImage();
    const usize sampleCount = preview.GetStatistics().GetCpuMilliseconds().GetCount();
    REQUIRE(sampleCount != 0);
    CheckCenter(green, 0, 255, 0);
    const auto expectKept = [&]() {
        for (int32 tick = 0; tick < 50; ++tick)
        {
            preview.Tick();
        }
        CHECK(preview.GetImage() == green);
        CHECK(preview.GetStatistics().GetCpuMilliseconds().GetCount() == sampleCount);
        CHECK(preview.GetStatistics().GetReadbackMilliseconds().GetCount() == sampleCount);
        CHECK(preview.GetPresentedGeneration() == 1);
        CHECK(preview.GetReport().ActiveGeneration == 1);
        CHECK(preview.GetActiveSource().InputIdentity == provenance.InputIdentity);
        CHECK(preview.GetActiveSource().SourceRevision == 42);
    };

    // A truncated generation is rejected at decode; nothing is staged.
    CHECK(preview.Load(WriteBytes(directory, QStringLiteral("truncated.lurgrt"), bytes.left(TRUNCATED_BYTES))) ==
          RenderGraphPreviewLoad::Malformed);
    CHECK(preview.GetStatus().contains(QStringLiteral("rejected")) == true);
    expectKept();

    // A foreign CPU interface is refused and never replaces the drawing generation.
    QByteArray foreign = bytes;
    MakeVertexInterfaceForeign(foreign);
    CHECK(preview.Load(WriteBytes(directory, QStringLiteral("foreign.lurgrt"), foreign)) ==
          RenderGraphPreviewLoad::RestartRequired);
    CHECK(preview.GetReport().Candidate == renderer::RenderGraphCandidateState::RestartRequired);
    // The status names the cause and the repair; restarting never changes the editor's compiled interface.
    CHECK(preview.GetStatus().contains(QStringLiteral("vertex interface differs")) == true);
    CHECK(preview.GetStatus().contains(QStringLiteral("Restarting the editor does not change this")) == true);
    expectKept();

    // A missing file is reported without touching the active generation.
    CHECK(preview.Load(QDir(directory.path()).filePath(QStringLiteral("missing.lurgrt"))) ==
          RenderGraphPreviewLoad::Unreadable);
    expectKept();

    // Pending replacement: until the new candidate activates and renders, generation 1 stays
    // shown. Every Stage takes a serial, including the restart-requiring attempt above.
    // Configurations may share a build generation; the exact runtime digest must match too.
    const RenderGraphPreviewSource wrongProvenance{QByteArrayLiteral("another-source"),
                                                   QStringLiteral("Default"),
                                                   provenance.Generation,
                                                   QByteArrayLiteral("wrong-runtime-package")};
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE), {}, wrongProvenance) ==
            RenderGraphPreviewLoad::Staged);
    CHECK(preview.GetActiveSource().InputIdentity == provenance.InputIdentity);
    const uint64 replacement = preview.GetReport().CandidateGeneration;
    CHECK(replacement > 1);
    CHECK(preview.GetImage() == green);
    CHECK(preview.GetPresentedGeneration() == 1);
    preview.SetExtraction(MakeExtraction({1, 0, 0, 1}, 2));
    bool hasRegressed = false;
    REQUIRE(TickUntil(preview, [&]() {
                hasRegressed =
                    hasRegressed || preview.GetImage().isNull() == true ||
                    (preview.GetPresentedGeneration() != 1 && preview.GetPresentedGeneration() != replacement);
                return preview.GetPresentedGeneration() == replacement && preview.GetPresentedRevision() == 2;
            }) == true);
    CHECK(hasRegressed == false);
    CheckCenter(preview.GetImage(), 255, 0, 0);
    const QImage red = preview.GetImage();
    CHECK(preview.GetActiveSource().InputIdentity.isEmpty() == true);

    // Stopping the viewport device keeps the last presented frame and reports it as such.
    preview.Detach();
    CHECK(preview.IsAttached() == false);
    CHECK(preview.GetStatistics().GetCpuMilliseconds().GetCount() == 0);
    CHECK(preview.GetStatistics().GetReadbackMilliseconds().GetCount() == 0);
    CHECK(preview.GetImage() == red);
    CHECK(preview.GetStatus().contains(QStringLiteral("last presented frame")) == true);
}

#if defined(Q_OS_MACOS) && LUDUS_PROFILING_ENABLED
TEST_CASE("Qt paints only the surviving candidate after delayed native pipeline preparation",
          "[editor][render-graph][shader-edit-trace]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    RenderGraphPreview& preview = *workspace.GetPreviewOrNull();
    WorldGraphView world(workspace, nullptr);
    world.resize(320, 240);
    world.show();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    const QString runtimePath = GetDefaultRenderGraphRuntime();
    REQUIRE(preview.Load(runtimePath) == RenderGraphPreviewLoad::Staged);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    const bool hasInitialImage = TickUntilDisplay(preview, [&]() { return world.GetImage().isNull() == false; });
    INFO(preview.GetDisplayStatus().toStdString());
    REQUIRE(hasInitialImage == true);
    QFile runtime(runtimePath);
    REQUIRE(runtime.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = runtime.readAll();
    QFile names(GetTargetNamesPath(runtimePath));
    REQUIRE(names.open(QIODevice::ReadOnly) == true);
    RenderGraphPreviewSource source;
    source.Generation =
        QJsonDocument::fromJson(names.readAll()).object().value(QStringLiteral("generation")).toString().toLatin1();
    source.RuntimeIdentity = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();

    struct CaptureCleanup final
    {
        ~CaptureCleanup()
        {
            static_cast<void>(StopViewportTrace());
        }
    };
    struct PreparationPause final
    {
        PreparationPause()
        {
            rhi::backend::SetNativePipelinePreparationPaused(true);
        }
        ~PreparationPause()
        {
            rhi::backend::SetNativePipelinePreparationPaused(false);
        }
    };
    const CaptureCleanup cleanup;
    REQUIRE(StartViewportTrace() == true);
    source.EditTrace = BeginGraphEditTrace();
    const GraphEditTrace warm = source.EditTrace;
    REQUIRE(preview.Load(runtimePath, {}, source) == RenderGraphPreviewLoad::Staged);
    const uint64 warmGeneration = preview.GetReport().CandidateGeneration;
    REQUIRE(TickUntilDisplay(preview, [&]() { return preview.GetPresentedGeneration() == warmGeneration; }) == true);
    CHECK(world.grab().isNull() == false);
    const QImage original = world.GetImage();

    source.EditTrace = BeginGraphEditTrace();
    const GraphEditTrace first = source.EditTrace;
    uint64 replacement = 0;
    {
        const PreparationPause pause;
        const uint32 alreadyStarted = rhi::backend::GetNativePreparationStarted();
        REQUIRE(preview.Load(runtimePath, {}, source) == RenderGraphPreviewLoad::Staged);
        REQUIRE(TickUntilDisplay(preview, [&]() {
                    return rhi::backend::GetNativePreparationStarted() != alreadyStarted;
                }) == true);
        source.EditTrace = BeginGraphEditTrace();
        REQUIRE(preview.Load(runtimePath, {}, source) == RenderGraphPreviewLoad::Staged);
        replacement = preview.GetReport().CandidateGeneration;
        CHECK(preview.GetPresentedGeneration() == warmGeneration);
        CHECK(world.GetImage() == original);
    }
    REQUIRE(TickUntilDisplay(preview, [&]() { return preview.GetPresentedGeneration() == replacement; }) == true);
    // QWidget::render drives its real paint handler, including when running without an exposed window.
    CHECK(world.grab().isNull() == false);
    CHECK(QTest::qWaitFor([&]() { return world.GetPresentedFrames() > 1; }) == true);
    const ViewportTraceSnapshot snapshot = StopViewportTrace();
    CHECK(snapshot.DroppedSpans == 0);
    const ViewportTraceSpan& warmPaint = snapshot.Spans[warm.Lifetime.Index];
    CHECK(QString::fromUtf8(warmPaint.Outcome) == QStringLiteral("first matching image painted"));
    CHECK(warmPaint.Identity.GraphGeneration == warmGeneration);
    const ViewportTraceSpan& superseded = snapshot.Spans[first.Lifetime.Index];
    CHECK(QString::fromUtf8(superseded.Outcome) == QStringLiteral("superseded before activation"));
    const ViewportTraceSpan& painted = snapshot.Spans[source.EditTrace.Lifetime.Index];
    CHECK(QString::fromUtf8(painted.Outcome) == QStringLiteral("first matching image painted"));
    CHECK(painted.Identity.GraphGeneration == replacement);
    // This fixture attaches a headless RHI device directly. The live RenderPreview
    // supplies frame IDs, so correlate the QPaintEvent by viewport and graph generation here.
    CHECK(painted.Identity.ViewportId != 0);
    const QString tracePath = qEnvironmentVariable("LUDUS_EDITOR_SHADER_EDIT_TRACE_OUTPUT");
    if (tracePath.isEmpty() == false)
    {
        QJsonObject trace;
        AppendViewportTrace(trace, snapshot);
        const QByteArray json = QJsonDocument(trace).toJson();
        QFile output(tracePath);
        REQUIRE(output.open(QIODevice::WriteOnly | QIODevice::NewOnly) == true);
        REQUIRE(output.write(json) == json.size());
    }
    preview.Detach();
}
#endif

#if defined(Q_OS_MACOS)
TEST_CASE("asynchronous activation failure reaches the shell Error List and recovers independently of compilation",
          "[editor][render-graph][preview][diagnostics]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    QTemporaryDir project;
    QTemporaryDir settings;
    REQUIRE(project.isValid() == true);
    REQUIRE(settings.isValid() == true);
    EditorController controller({}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    RendererWorkspace* workspaceOrNull = window.findChild<RendererWorkspace*>();
    ErrorList* errorsOrNull = window.findChild<ErrorList*>();
    REQUIRE(workspaceOrNull != nullptr);
    REQUIRE(errorsOrNull != nullptr);
    workspaceOrNull->SetProject(project.path(), 1);
    workspaceOrNull->SetLivePreview(false);
    RenderGraphPreview& preview = *workspaceOrNull->GetPreviewOrNull();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() != 0; }) == true);
    const QImage retained = preview.GetImage();
    const uint64 retainedGeneration = preview.GetPresentedGeneration();

    RenderGraphJobResult compiled;
    compiled.Request.ProjectEpoch = 1;
    compiled.Request.Action = QStringLiteral("build");
    compiled.Request.Revision = workspaceOrNull->GetDocument().GetRevision();
    compiled.IsSuccessful = true;
    workspaceOrNull->AcceptResult(compiled);
    CHECK(errorsOrNull->GetCount(ErrorListSeverity::Error) == 0);
    CHECK(errorsOrNull->GetCount(ErrorListSeverity::Message) == 1);
    QSignalSpy reported(errorsOrNull, &ErrorList::ProblemsReported);

    // Keep the runtime package valid but make native shader preparation fail on its worker lane.
    QFile runtime(GetDefaultRenderGraphRuntime());
    REQUIRE(runtime.open(QIODevice::ReadOnly) == true);
    QByteArray broken = runtime.readAll();
    const QByteArray validInclude = QByteArrayLiteral("#include <metal_stdlib>");
    const QByteArray brokenInclude = QByteArrayLiteral("#include <xxxxx_stdlib>");
    REQUIRE(broken.contains(validInclude) == true);
    REQUIRE(validInclude.size() == brokenInclude.size());
    broken.replace(validInclude, brokenInclude);
    REQUIRE(preview.Load(WriteBytes(project, QStringLiteral("broken.lurgrt"), broken)) ==
            RenderGraphPreviewLoad::Staged);
    CHECK(preview.GetImage() == retained);
    CHECK(errorsOrNull->GetCount(ErrorListSeverity::Error) == 0);
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed;
            }) == true);
    CHECK(preview.GetReport().LastFailure == rhi::RasterStatus::Failed);
    CHECK(preview.GetPresentedGeneration() == retainedGeneration);
    CHECK(preview.GetImage() == retained);
    CHECK(workspaceOrNull->GetLastResult().IsSuccessful == true);
    CHECK(workspaceOrNull->GetActivationProblem().contains(QStringLiteral("Failed")) == true);
    CHECK(workspaceOrNull->GetActivationProblem().contains(QString::number(preview.GetReport().CandidateGeneration)) ==
          true);
    CHECK(workspaceOrNull->GetStatusText() == workspaceOrNull->GetActivationProblem());
    const ViewportRenderRecovery recovery = workspaceOrNull->GetViewportRenderRecovery();
    CHECK(recovery.Action == ViewportRenderAction::RebuildGraph);
    CHECK(recovery.Message.contains(QStringLiteral("last rendered image")) == true);
    CHECK(recovery.Diagnostics.contains(QStringLiteral("broken.lurgrt")) == true);
    CHECK(recovery.Diagnostics.contains(QStringLiteral("Displayed generation: %1").arg(retainedGeneration)) == true);
    REQUIRE(errorsOrNull->GetCount(ErrorListSeverity::Error) == 1);
    CHECK(errorsOrNull->GetCount(ErrorListSeverity::Message) == 0);
    CHECK(errorsOrNull->GetEntries().first().Description == preview.GetDisplayStatus());
    CHECK(reported.count() == 1);
    REQUIRE(errorsOrNull->ActivateVisibleRow(0) == true);
    for (usize tick = 0; tick < 2; ++tick)
    {
        preview.Tick();
    }
    CHECK(reported.count() == 1);
    // Even a later successful compiler result cannot erase the current activation error.
    workspaceOrNull->AcceptResult(compiled);
    CHECK(errorsOrNull->GetCount(ErrorListSeverity::Error) == 1);
    CHECK(errorsOrNull->GetCount(ErrorListSeverity::Message) == 0);
    CHECK(workspaceOrNull->GetStatusText() == workspaceOrNull->GetActivationProblem());

    REQUIRE(preview.Load(GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Staged);
    CHECK(preview.GetImage() == retained);
    CHECK(errorsOrNull->GetCount(ErrorListSeverity::Error) == 0);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() > retainedGeneration; }) == true);
    CHECK(workspaceOrNull->GetActivationProblem().isEmpty() == true);
    CHECK(workspaceOrNull->GetRenderProblem().isEmpty() == true);
    CHECK(workspaceOrNull->GetViewportRenderRecovery().Message.isEmpty() == true);
    CHECK(preview.GetDisplayStatus().isEmpty() == true);
    CHECK(errorsOrNull->GetCount(ErrorListSeverity::Message) == 1);

    // A generation whose vertex interface differs from the editor's offers Build & Preview, not a restart.
    const uint64 recoveredGeneration = preview.GetPresentedGeneration();
    QFile defaultRuntime(GetDefaultRenderGraphRuntime());
    REQUIRE(defaultRuntime.open(QIODevice::ReadOnly) == true);
    QByteArray foreign = defaultRuntime.readAll();
    MakeVertexInterfaceForeign(foreign);
    CHECK(preview.Load(WriteBytes(project, QStringLiteral("foreign.lurgrt"), foreign)) ==
          RenderGraphPreviewLoad::RestartRequired);
    CHECK(preview.GetReport().Candidate == renderer::RenderGraphCandidateState::RestartRequired);
    CHECK(preview.GetPresentedGeneration() == recoveredGeneration);
    CHECK(workspaceOrNull->GetActivationProblem().contains(QStringLiteral("vertex interface differs")) == true);
    const ViewportRenderRecovery foreignRecovery = workspaceOrNull->GetViewportRenderRecovery();
    CHECK(foreignRecovery.Message.contains(QStringLiteral("vertex interface differs")) == true);
    CHECK(foreignRecovery.Guidance.contains(QStringLiteral("Restarting Ludus does not change this.")) == true);
    CHECK(foreignRecovery.Guidance.contains(QStringLiteral("Close and reopen")) == false);
    workspaceOrNull->SetProject({}, 2);
    CHECK(errorsOrNull->GetEntries().isEmpty() == true);
    preview.Detach();
}
#endif

TEST_CASE("Editors without OIDN preview a denoising graph unfiltered and say so",
          "[editor][render-graph][preview][denoising]")
{
    if (renderer::IsDenoisingAvailable() == true)
    {
        SKIP("This editor build has the OIDN denoiser");
    }
    QFile file(QStringLiteral(LUDUS_EDITOR_PROGRESSIVE_RAY_FIXTURE));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    QByteArray bytes = file.readAll();
    constexpr usize RESOURCE_COUNT_FIELD = 2;
    constexpr usize PASS_COUNT_FIELD = 3;
    constexpr usize CAMERA_COUNT_FIELD = 4;
    const uint32 version = ReadFixtureWord(bytes, sizeof(uint32));
    const usize passesAt =
        format::GetPackageHeaderBytes(version) +
        ReadFixtureWord(bytes, RESOURCE_COUNT_FIELD * sizeof(uint32)) * format::RESOURCE_RECORD_BYTES +
        ReadFixtureWord(bytes, CAMERA_COUNT_FIELD * sizeof(uint32)) * format::CAMERA_RECORD_BYTES;
    REQUIRE(ReadFixtureWord(bytes, PASS_COUNT_FIELD * sizeof(uint32)) != 0);
    REQUIRE(ReadFixtureWord(bytes, passesAt) == static_cast<uint32>(format::Technique::RayTracing));
    // DenoisingQuality is what a Denoise node after this ray pass cooks to; later fields follow it.
    static_assert(offsetof(format::Pass, DenoisingQuality) == format::PASS_DENOISING_QUALITY_FIELD * sizeof(uint32));
    const usize qualityAt = passesAt + format::PASS_DENOISING_QUALITY_FIELD * sizeof(uint32);
    const uint32 quality = static_cast<uint32>(format::ProcessingQuality::Balanced);
    std::memcpy(bytes.data() + qualityAt, &quality, sizeof(quality));
    QTemporaryDir directory;
    const QString denoised = WriteBytes(directory, QStringLiteral("denoised.lurgrt"), bytes);
    DeviceFixture device({}, true);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    renderer::RenderGraphRenderer automatic;
    REQUIRE(renderer::SelectRenderGraphRenderer(device.Device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    if (automatic != renderer::RenderGraphRenderer::HardwareRayTracing)
    {
        SKIP("[capability-unavailable:inline-ray-queries] Native ray queries are unavailable on this host");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    RenderGraphExtraction extraction = MakeExtraction({1, 0, 0, 1}, 1);
    extraction.View.OrthographicCamera = true;
    preview.SetExtraction(extraction);
    QSignalSpy presented(&preview, &RenderGraphPreview::FramePresented);
    // The graph previews as if its Denoise node were disabled, instead of failing at World extraction.
    REQUIRE(preview.Load(denoised) == RenderGraphPreviewLoad::Staged);
    constexpr int64 PIPELINE_PREPARATION_TIMEOUT_MILLISECONDS = 10000;
    constexpr uint32 PREPARATION_POLL_MICROSECONDS = 200;
    QElapsedTimer preparation;
    preparation.start();
    while (presented.count() == 0 && preparation.elapsed() < PIPELINE_PREPARATION_TIMEOUT_MILLISECONDS)
    {
        preview.Tick();
        QThread::usleep(PREPARATION_POLL_MICROSECONDS);
    }
    INFO(preview.GetStatus().toStdString());
    REQUIRE(presented.count() >= 1);
    CHECK(preview.GetImage().isNull() == false);
    CHECK(preview.GetStatus().contains(QStringLiteral("Denoise skipped")) == true);
    CHECK(preview.GetStatus().contains(QStringLiteral("rejected")) == false);
    preview.Detach();
}

TEST_CASE("Rejected ray extractions name their measured memory ceiling", "[editor][render-graph][preview]")
{
    renderer::SceneShaderDiagnostics diagnostics;
    diagnostics.RequiredBytes = 4096;
    diagnostics.AvailableBytes = 2048;
    for (const renderer::SceneMemoryBudget budget : {renderer::SceneMemoryBudget::CpuScene,
                                                     renderer::SceneMemoryBudget::CpuScratch,
                                                     renderer::SceneMemoryBudget::GpuPreview,
                                                     renderer::SceneMemoryBudget::RhiResources,
                                                     renderer::SceneMemoryBudget::DeviceStorageRange})
    {
        diagnostics.ExceededBudget = budget;
        const QString message = DescribeRenderGraphExtractionFailure(rhi::RasterStatus::CapacityExceeded, diagnostics);
        CHECK(message.contains(QStringLiteral("requires 4096 bytes; 2048 bytes available")) == true);
        CHECK(message.contains(QStringLiteral("shown frame is kept")) == true);
        switch (budget)
        {
            case renderer::SceneMemoryBudget::CpuScene:
                CHECK(message.contains(QStringLiteral("CPU scene preparation")) == true);
                break;
            case renderer::SceneMemoryBudget::CpuScratch:
                CHECK(message.contains(QStringLiteral("CPU scratch/upload")) == true);
                break;
            case renderer::SceneMemoryBudget::GpuPreview:
                CHECK(message.contains(QStringLiteral("GPU preview (including retained frames)")) == true);
                break;
            case renderer::SceneMemoryBudget::DeviceStorageRange:
                CHECK(message.contains(QStringLiteral("device storage-buffer binding")) == true);
                break;
            case renderer::SceneMemoryBudget::RhiResources:
                CHECK(message.contains(QStringLiteral("device-wide RHI resource")) == true);
                break;
            case renderer::SceneMemoryBudget::None:
                FAIL("Expected a measured memory ceiling");
        }
    }
    renderer::SceneShaderMaterial cliff;
    cliff.CliffRepeatMetres = 8;
    renderer::SceneShaderDiagnostics unsupported;
    unsupported.ErrorMaterial = 0;
    CHECK(DescribeRenderGraphExtractionFailure(rhi::RasterStatus::Unsupported, unsupported, {&cliff, 1})
              .contains(QStringLiteral("set Cliff repeat to zero")) == true);
    CHECK(DescribeRenderGraphExtractionFailure(rhi::RasterStatus::InvalidDescription, {})
              .contains(QStringLiteral("memory budget")) == false);
}

TEST_CASE("a graph that omits World features names them, the functions that draw them and the repairs",
          "[editor][render-graph][preview][world-features]")
{
    const renderer::WorldFeatureMask both = renderer::GetWorldFeatureBit(renderer::WorldFeature::AtmosphereSky) |
                                            renderer::GetWorldFeatureBit(renderer::WorldFeature::AerialPerspective);
    const QString named = DescribeUnrenderedWorldFeatures(QStringLiteral("main"), both);
    CHECK(named.startsWith(
              QStringLiteral("World features not rendered: Atmosphere sky, Aerial perspective. Graph configuration "
                             "“main”")) == true);
    // The renderer owns the feature text: the function to call and what is shown instead.
    for (const renderer::WorldFeature feature :
         {renderer::WorldFeature::AtmosphereSky, renderer::WorldFeature::AerialPerspective})
    {
        const renderer::WorldFeatureDescription description = renderer::DescribeWorldFeature(feature);
        CHECK(named.contains(QString::fromUtf8(description.Function)) == true);
        CHECK(named.contains(QString::fromUtf8(description.Omission)) == true);
    }
    CHECK(named.contains(QStringLiteral("World features table in Render Preview")) == true);
    CHECK(named.contains(QStringLiteral("Force raster")) == true);
    CHECK(named.contains(QStringLiteral("disable the Atmosphere entity")) == true);
    // It is advice about a drawn frame, not a rejection.
    CHECK(named.contains(QStringLiteral("cannot draw")) == false);
    const QString sky =
        DescribeUnrenderedWorldFeatures({}, renderer::GetWorldFeatureBit(renderer::WorldFeature::AtmosphereSky));
    CHECK(sky.startsWith(QStringLiteral("World features not rendered: Atmosphere sky. The drawing graph")) == true);
    CHECK(sky.contains(QStringLiteral("ApplyAerialPerspective")) == false);
    CHECK(DescribeUnrenderedWorldFeatures(QStringLiteral("main"), 0).isEmpty() == true);
    // Over the viewport it is one short line that links to the Error List row holding the text above.
    const QString line = WorldGraphView::FormatFeatureStatusLine(
        SummarizeUnrenderedWorldFeatures(renderer::GetWorldFeatureBit(renderer::WorldFeature::AerialPerspective)));
    CHECK(line == QStringLiteral("Aerial perspective not rendered by this graph · Details"));
    CHECK(SummarizeUnrenderedWorldFeatures(both) ==
          QStringLiteral("Atmosphere sky and aerial perspective not rendered by this graph"));
    CHECK(SummarizeUnrenderedWorldFeatures(0).isEmpty() == true);
    const renderer::WorldFeatureMask aurora = renderer::GetWorldFeatureBit(renderer::WorldFeature::Aurora);
    const QString omittedAurora = DescribeUnrenderedWorldFeatures(QStringLiteral("main"), aurora);
    CHECK(omittedAurora.contains(QStringLiteral("Force raster")) == true);
    CHECK(omittedAurora.contains(QStringLiteral("turn off Northern lights")) == true);
    CHECK(omittedAurora.contains(QStringLiteral("ray callback")) == false);
    const renderer::WorldFeatureMask clouds = renderer::GetWorldFeatureBit(renderer::WorldFeature::CloudLayer);
    const QString omittedClouds = DescribeUnrenderedWorldFeatures(QStringLiteral("Forward"), clouds);
    CHECK(omittedClouds.contains(QStringLiteral("Cloud layer")) == true);
    CHECK(omittedClouds.contains(QStringLiteral("The cloud layer and its shadows are absent.")) == true);
    CHECK(omittedClouds.contains(QStringLiteral("Force raster")) == true);
    CHECK(omittedClouds.contains(QStringLiteral("ray callback")) == false);
    CHECK(DescribeUnrenderedWorldFeatures(QStringLiteral("Forward"), aurora | clouds)
              .contains(QStringLiteral("turn off Northern lights")) == false);
    CHECK(line.contains(QLatin1Char('\n')) == false);
}

TEST_CASE("a failed candidate names the World input it cannot draw and the repair", "[editor][render-graph][preview]")
{
    renderer::RenderGraphActivationReport report;
    CHECK(DescribeRenderGraphActivationFailure(report).isEmpty() == true);
    report.Candidate = renderer::RenderGraphCandidateState::Failed;
    report.CandidateGeneration = 3;
    report.LastFailure = rhi::RasterStatus::Unsupported;
    // Without an attributed cause the status keeps the raw outcome.
    CHECK(DescribeRenderGraphActivationFailure(report) ==
          QStringLiteral("Renderer activation failed (Unsupported) for generation 3; the last good scene is kept."));
    // A failing stage without a scene-level cause names the step, keeps the raw status and offers its repair.
    report.LastFailure = rhi::RasterStatus::InvalidDescription;
    report.CandidateFailureStage = renderer::RenderGraphFailureStage::WorldTables;
    const QString world = DescribeRenderGraphActivationFailure(report);
    CHECK(world.startsWith(QStringLiteral("Renderer generation 3 was rejected (InvalidDescription) while resolving the "
                                          "Atmosphere's sky and haze for its ray passes.")) == true);
    CHECK(world.contains(QStringLiteral("disable the Atmosphere entity")) == true);
    CHECK(world.endsWith(QStringLiteral("The last good scene is kept.")) == true);
    report.CandidateFailureStage = renderer::RenderGraphFailureStage::Resize;
    CHECK(DescribeRenderGraphActivationFailure(report).contains(QStringLiteral("Reduce the connected RenderSize")) ==
          true);
    // Every stage other than None has its own clause and next step.
    QStringList clauses;
    for (uint8 value = static_cast<uint8>(renderer::RenderGraphFailureStage::Setup);
         value <= static_cast<uint8>(renderer::RenderGraphFailureStage::ExternalInputs);
         ++value)
    {
        const QString clause = DescribeRenderGraphFailureStage(static_cast<renderer::RenderGraphFailureStage>(value));
        CHECK(clause.startsWith(QStringLiteral("while ")) == true);
        CHECK(clause.endsWith(QLatin1Char('.')) == true);
        CHECK(clauses.contains(clause) == false);
        clauses.append(clause);
    }
    CHECK(DescribeRenderGraphFailureStage(renderer::RenderGraphFailureStage::None).isEmpty() == true);
    // A scene-level cause, when attributed, takes precedence over the stage.
    report.CandidateRejection = renderer::RenderGraphSceneRejection::CameraDepth;
    const QString depth = DescribeRenderGraphActivationFailure(report);
    CHECK(depth.startsWith(QStringLiteral("Renderer generation 3 cannot draw this World.")) == true);
    CHECK(depth.contains(QStringLiteral("finite far plane")) == true);
    CHECK(depth.endsWith(QStringLiteral("The last good scene is kept.")) == true);
    report.CandidateRejection = renderer::RenderGraphSceneRejection::Coverage;
    report.CandidateReport.Conflicting = 2;
    report.CandidateReport.Unsupported = 5;
    const QString coverage = DescribeRenderGraphActivationFailure(report);
    CHECK(coverage.contains(QStringLiteral("2 item views conflict")) == true);
    CHECK(coverage.contains(QStringLiteral("5 item views have no compatible pass")) == true);
    CHECK(DescribeRenderGraphSceneRejection(renderer::RenderGraphSceneRejection::MaskedDepthPrepass, {}).isEmpty() ==
          false);
    CHECK(DescribeRenderGraphSceneRejection(renderer::RenderGraphSceneRejection::None, {}).isEmpty() == true);
    // Too many distinct per-draw value sets name the technique, the limit, the count and the first object.
    renderer::RenderGraphReport sets;
    sets.UniformSetTechnique = format::Technique::MaskedColorAndDepth;
    sets.UniformSetSourceId = 17;
    sets.UniformSetExcessItems = 3;
    const QString named = DescribeRenderGraphSceneRejection(renderer::RenderGraphSceneRejection::UniformSets,
                                                            sets,
                                                            QStringLiteral("Crate 17"));
    CHECK(named.startsWith(QStringLiteral("The masked color technique can draw at most 16 distinct sets")) == true);
    CHECK(named.contains(QStringLiteral("3 objects use other sets, starting with Crate 17.")) == true);
    CHECK(named.contains(QStringLiteral("at most 16 sets remain")) == true);
    sets.UniformSetExcessItems = 1;
    CHECK(DescribeRenderGraphSceneRejection(renderer::RenderGraphSceneRejection::UniformSets, sets)
              .contains(QStringLiteral("Object source 17 uses another set.")) == true);
    // A foreign vertex interface reports Unsupported with its cause and repair, not an editor restart that cannot
    // change the editor's compiled interface.
    report.Candidate = renderer::RenderGraphCandidateState::RestartRequired;
    report.LastFailure = rhi::RasterStatus::Unsupported;
    const QString foreign = DescribeRenderGraphActivationFailure(report);
    CHECK(foreign.startsWith(QStringLiteral("Renderer generation 3 cannot draw in this editor (Unsupported): its "
                                            "vertex interface differs from the one this editor supplies.")) == true);
    CHECK(foreign.contains(QStringLiteral("RendererStatic vertex schema or vertex shader inputs")) == true);
    CHECK(foreign.contains(QStringLiteral("Restarting the editor does not change this.")) == true);
    CHECK(foreign.contains(QStringLiteral("Build & Preview again")) == true);
    CHECK(foreign.contains(QStringLiteral("requires an editor restart")) == false);
    CHECK(foreign.endsWith(QStringLiteral("The last good scene is kept.")) == true);
}

TEST_CASE("RG3b Renderer workspace previews only explicitly requested generations", "[editor][render-graph][preview]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    REQUIRE(workspace.GetPreviewOrNull() != nullptr);
    // Nothing is open: nothing to preview.
    CHECK(workspace.PreviewRuntime() == false);
    // Binding a project shows the engine default but never starts a preview by itself.
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.IsBuiltIn() == true);
    CHECK(workspace.GetPreviewOrNull()->GetPresentedGeneration() == 0);
    CHECK(workspace.GetPreviewOrNull()->GetTargetSize().isEmpty() == true);
    // The explicit request decodes the prebuilt default; it stages once a viewport device exists.
    CHECK(workspace.PreviewRuntime() == true);
    CHECK(workspace.GetPreviewOrNull()->GetTargetSize() ==
          QSize(static_cast<int32>(default_graph::RESOURCES[0].Width),
                static_cast<int32>(default_graph::RESOURCES[0].Height)));
    CHECK(workspace.GetPreviewOrNull()->GetPresentedGeneration() == 0);
    // The default's targets follow the drawable at 1/1, so the World image fills the viewport.
    CHECK(default_graph::RESOURCES[0].ViewNumerator == 1);
    CHECK(default_graph::RESOURCES[0].ViewDenominator == 1);
    const QSize drawable(1000, 562);
    workspace.GetPreviewOrNull()->SetReferenceSize(drawable);
    CHECK(workspace.GetPreviewOrNull()->GetTargetSize() == drawable);
}

TEST_CASE("The editor's prebuilt engine default previews with no project files", "[editor][render-graph][preview]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    const QString runtime = GetDefaultRenderGraphRuntime();
    REQUIRE(runtime.isEmpty() == false);
    const QSize extent(static_cast<int32>(default_graph::RESOURCES[0].Width),
                       static_cast<int32>(default_graph::RESOURCES[0].Height));
    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment());
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({.25F, .5F, .75F, 1}, 1));
    REQUIRE(preview.Load(runtime) == RenderGraphPreviewLoad::Staged);
    CHECK(preview.GetTargetSize() == extent);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; }) == true);
    const QImage image = preview.GetImage();
    REQUIRE(image.size() == extent);
    const QColor center = image.pixelColor(extent.width() / 2, extent.height() / 2);
    // The default graph displays the unlit tint without creating an area light.
    CheckColor(center, MapDefaultGraphColor({.25F, .5F, .75F}));
    CHECK(preview.GetReport().CandidateReport.Resources.MeshLightPolygons == 0);
    REQUIRE(preview.CanAdjustRasterExposure() == true);
    renderer::ViewDescription view;
    REQUIRE(preview.TryGetPresentedView(view) == true);
    const uint64 revision = preview.GetPresentedRevision();
    view.RasterExposureStops = -2;
    preview.SetCamera(view, revision + 1);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision + 1; }) == true);
    constexpr float32 TWO_STOPS_DARKER = 0.25F;
    CheckColor(preview.GetImage().pixelColor(extent.width() / 2, extent.height() / 2),
               MapDefaultGraphColor(math::Vector3{.25F, .5F, .75F} * TWO_STOPS_DARKER));
    CHECK(preview.GetPresentedGeneration() == 1);
    view.RasterExposureStops = 0;
    preview.SetCamera(view, revision + 2);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision + 2; }) == true);
    CHECK(preview.GetImage() == image);

    // The mode changes as a camera update and keeps the previous drawable until the new view is published.
    view.DiffuseBounce = renderer::ScreenSpaceDiffuse::Half;
    preview.SetCamera(view, revision + 3);
    CHECK(preview.GetImage() == image);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision + 3; }) == true);
    CheckColor(preview.GetImage().pixelColor(extent.width() / 2, extent.height() / 2),
               MapDefaultGraphColor({.25F, .5F, .75F}));
    view.DiffuseBounce = renderer::ScreenSpaceDiffuse::Off;
    preview.SetCamera(view, revision + 4);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision + 4; }) == true);
    CHECK(preview.GetPresentedGeneration() == 1);
    CHECK(preview.GetImage() == image);

    // The default's Antialias smooths the triangle's edges only. A raw capture skips it on the same generation.
    view.ShouldSkipAntialiasing = true;
    preview.SetCamera(view, revision + 5);
    CHECK(preview.GetImage() == image);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision + 5; }) == true);
    const QImage unfiltered = preview.GetImage();
    CHECK(unfiltered != image);
    CHECK(unfiltered.pixelColor(extent.width() / 2, extent.height() / 2) == center);
    CHECK(unfiltered.pixelColor(0, 0) == image.pixelColor(0, 0));
    view.ShouldSkipAntialiasing = false;
    preview.SetCamera(view, revision + 6);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision + 6; }) == true);
    CHECK(preview.GetImage() == image);
    CHECK(preview.GetPresentedGeneration() == 1);

    // The fixture shares the host interface and has no ToneMap on its final output.
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() > 1; }) == true);
    CHECK(preview.CanAdjustRasterExposure() == false);
    preview.Detach();
}

namespace
{
/// The fixture's names sidecar, cooked beside its runtime package.
QByteArray ReadFixtureNames()
{
    QFile file(GetTargetNamesPath(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

/// Inspected depth at a texel, decoded independently of the viewer's helpers.
float32 GetInspectedDepth(const InspectedTexture& texture, uint32 x, uint32 y)
{
    REQUIRE(texture.Encoding == TexelEncoding::Depth32Float);
    REQUIRE(texture.IsValid() == true);
    float32 value = 0;
    std::memcpy(&value,
                texture.Bytes.constData() + (static_cast<usize>(y) * texture.Width + x) * sizeof(float32),
                sizeof(float32));
    return value;
}
} // namespace

TEST_CASE("World coverage fills per-draw values by uniform field name from the names sidecar",
          "[editor][render-graph][coverage]")
{
    const QByteArray bytes = ReadFixture();
    renderer::RenderGraphPackage package;
    REQUIRE(package.Decode({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}) ==
            renderer::RenderGraphPackageStatus::Ready);
    // A plan that reads a Material tint and a Mask threshold, as a sidecar of that cook lists them.
    renderer::RenderGraphPlan plan = package.GetPlan();
    plan.Description.UniformValueCount = 4;
    QJsonObject names = QJsonDocument::fromJson(ReadFixtureNames()).object();
    const QJsonArray uniforms = QJsonDocument::fromJson(R"([
        {"schema": "Material", "value_offset": 0,
         "fields": [{"id": "tint", "type": "Float3", "value_offset": 0, "components": 3}]},
        {"schema": "Mask", "value_offset": 3,
         "fields": [{"id": "Threshold", "type": "Float32", "value_offset": 3, "components": 1}]}])")
                                    .array();
    names.insert(QStringLiteral("uniforms"), uniforms);
    const RenderGraphTargetCatalogue catalogue =
        MakeTargetCatalogue(plan, package.GetGenerationIdentity(), QJsonDocument(names).toJson());
    REQUIRE(catalogue.HasNames == true);
    REQUIRE(catalogue.HasUniformNames == true);
    CHECK(catalogue.UniformValueCount == 4);
    REQUIRE(catalogue.UniformFields.size() == 2);
    CHECK(catalogue.UniformFields[1].Schema == QStringLiteral("Mask"));
    CHECK(catalogue.UniformFields[1].ValueOffset == 3);

    WorldCoverage coverage;
    coverage.Mode = WorldCoverageMode::Masked;
    coverage.Values = {{ .Name = QStringLiteral("Threshold"), .Components = {.5F} },
                       { .Name = QStringLiteral("Material.tint"), .Components = {1, 2, 3} },
                       { .Name = QStringLiteral("Unread"), .Components = {9} }};
    QVector<float32> values;
    QStringList missing;
    // A bare field ID and a qualified one both match; values the graph does not read are ignored.
    REQUIRE(PackRenderGraphUniforms(catalogue, coverage, values, missing) == true);
    CHECK(values == QVector<float32>{1, 2, 3, .5F});
    CHECK(missing.isEmpty() == true);

    // A missing value or a wrong component count names the field and preserves the output.
    WorldCoverage incomplete = coverage;
    incomplete.Values[1].Components = {1, 2};
    incomplete.Values.removeFirst();
    CHECK(PackRenderGraphUniforms(catalogue, incomplete, values, missing) == false);
    CHECK(missing == QStringList{QStringLiteral("Material.tint"), QStringLiteral("Mask.Threshold")});
    CHECK(values == QVector<float32>{1, 2, 3, .5F});

    // A field ID two schemas share matches only qualified.
    RenderGraphTargetCatalogue shared = catalogue;
    shared.UniformFields[0].Id = QStringLiteral("Threshold");
    shared.UniformFields[0].Components = 1;
    shared.UniformFields[1].ValueOffset = 1;
    shared.UniformValueCount = 2;
    WorldCoverage bare;
    bare.Values = {{ .Name = QStringLiteral("Threshold"), .Components = {.5F} }};
    CHECK(PackRenderGraphUniforms(shared, bare, values, missing) == false);
    CHECK(missing == QStringList{QStringLiteral("Material.Threshold"), QStringLiteral("Mask.Threshold")});
    bare.Values.append({ .Name = QStringLiteral("Material.Threshold"), .Components = {.25F} });
    bare.Values[0].Name = QStringLiteral("Mask.Threshold");
    REQUIRE(PackRenderGraphUniforms(shared, bare, values, missing) == true);
    CHECK(values == QVector<float32>{.25F, .5F});

    // A generation without per-draw values takes none; one whose sidecar does not name them cannot be filled.
    const RenderGraphTargetCatalogue unbound =
        MakeTargetCatalogue(package.GetPlan(), package.GetGenerationIdentity(), ReadFixtureNames());
    CHECK(unbound.HasUniformNames == true);
    REQUIRE(PackRenderGraphUniforms(unbound, coverage, values, missing) == true);
    CHECK(values.isEmpty() == true);
    names.remove(QStringLiteral("uniforms"));
    const RenderGraphTargetCatalogue legacy =
        MakeTargetCatalogue(plan, package.GetGenerationIdentity(), QJsonDocument(names).toJson());
    CHECK(legacy.HasNames == true);
    CHECK(legacy.HasUniformNames == false);
    CHECK(PackRenderGraphUniforms(legacy, coverage, values, missing) == false);
    CHECK(missing.isEmpty() == true);
    // Fields that do not tile the plan's values are not admitted; the texture names still are.
    QJsonArray gapped = uniforms;
    QJsonObject mask = gapped[1].toObject();
    QJsonArray maskFields = mask.value(QStringLiteral("fields")).toArray();
    QJsonObject threshold = maskFields[0].toObject();
    threshold.insert(QStringLiteral("value_offset"), 4);
    maskFields[0] = threshold;
    mask.insert(QStringLiteral("fields"), maskFields);
    gapped[1] = mask;
    names.insert(QStringLiteral("uniforms"), gapped);
    const RenderGraphTargetCatalogue mismatched =
        MakeTargetCatalogue(plan, package.GetGenerationIdentity(), QJsonDocument(names).toJson());
    CHECK(mismatched.HasNames == true);
    CHECK(mismatched.HasUniformNames == false);
}

TEST_CASE("RG3b masked World renderables extract as masked graph items", "[editor][render-graph][coverage]")
{
    RenderScene scene = MakeScene({1, 1, 1, 1});
    PreviewObject masked = scene.Objects[0];
    masked.Id = QStringLiteral("masked");
    masked.Coverage.Mode = WorldCoverageMode::Masked;
    masked.Coverage.Values = {{ .Name = QStringLiteral("Threshold"), .Components = {.5F} }};
    scene.Objects.append(masked);
    // Authored coverage is the contract even for a translucent tint.
    masked.Tint = {1, 1, 1, .5F};
    scene.Objects.append(masked);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 3, extraction, error) == true);
    REQUIRE(extraction.Items.size() == 3);
    CHECK(extraction.Items[0].Coverage == renderer::RenderGraphMaterial::Opaque);
    CHECK(extraction.Items[1].Coverage == renderer::RenderGraphMaterial::Masked);
    CHECK(extraction.Items[2].Coverage == renderer::RenderGraphMaterial::Masked);
    // Values are packed per generation at submission, never into the shared extraction.
    CHECK(extraction.Items[1].Uniforms.IsEmpty() == true);
}

TEST_CASE("Texture catalogue distinguishes discarded and overwritten contents from private depth",
          "[editor][texture-viewer][comparison]")
{
    constexpr usize RESOURCE_COUNT = 3;
    constexpr usize PASS_COUNT = 2;
    constexpr uint32 DEPTH = 2;
    StaticArray<format::Resource, RESOURCE_COUNT> resources{};
    resources[DEPTH].Kind = format::Aspect::Depth;
    StaticArray<format::Pass, PASS_COUNT> passes{};
    passes[0].Color = 0;
    passes[0].Depth = DEPTH;
    passes[0].ColorStore = format::Store::Store;
    passes[0].DepthStore = format::Store::Discard;
    passes[1].Color = 1;
    passes[1].Depth = format::ABSENT;
    passes[1].ColorStore = format::Store::Store;
    passes[1].ToneMappingExposure = 1;
    renderer::RenderGraphPlan plan{};
    plan.Resources = {resources.GetData(), RESOURCE_COUNT};
    plan.Passes = {passes.GetData(), PASS_COUNT};
    const RenderGraphTargetCatalogue catalogue = MakeTargetCatalogue(plan, {}, {});
    CHECK(catalogue.Targets.at(0).UnavailableReason.contains(QStringLiteral("aliased")) == true);
    CHECK(catalogue.Targets.at(1).UnavailableReason.isEmpty() == true);
    CHECK(catalogue.Targets.at(1).Transfer == TextureTransfer::Display);
    CHECK(catalogue.Targets.at(DEPTH).UnavailableReason.contains(QStringLiteral("Discarded")) == true);
    CHECK(catalogue.Targets.at(DEPTH).Transfer == TextureTransfer::Depth);
}

TEST_CASE("Texture viewer names every generation texture and resolves canvas nodes", "[editor][texture-viewer]")
{
    const QByteArray bytes = ReadFixture();
    renderer::RenderGraphPackage package;
    REQUIRE(package.Decode({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}) ==
            renderer::RenderGraphPackageStatus::Ready);
    const QByteArray names = ReadFixtureNames();
    const RenderGraphTargetCatalogue catalogue =
        MakeTargetCatalogue(package.GetPlan(), package.GetGenerationIdentity(), names);
    INFO(catalogue.NamesProblem.toStdString());
    REQUIRE(catalogue.HasNames == true);
    const QByteArray runtimeIdentity = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
    const RenderGraphTargetCatalogue exact =
        MakeTargetCatalogue(package.GetPlan(), package.GetGenerationIdentity(), names, runtimeIdentity);
    CHECK(exact.HasExactRuntimeNames == true);
    CHECK(catalogue.TimingPlan.isEmpty() == true);
    REQUIRE(exact.TimingPlan.value(QStringLiteral("gpu_scopes")).toArray().isEmpty() == false);
    QJsonObject wrongPass = QJsonDocument::fromJson(names).object();
    const QJsonObject incorrect{{QStringLiteral("scope_identity"), 1},
                                {QStringLiteral("operations"), QJsonArray{QStringLiteral("Main/other/draw")}}};
    wrongPass.insert(QStringLiteral("gpu_scopes"), QJsonArray{incorrect});
    const RenderGraphTargetCatalogue stalePass = MakeTargetCatalogue(package.GetPlan(),
                                                                     package.GetGenerationIdentity(),
                                                                     QJsonDocument(wrongPass).toJson(),
                                                                     runtimeIdentity);
    CHECK(stalePass.TimingPlan.isEmpty() == true);
    CHECK(stalePass.HasNames == true);
    QJsonObject otherConfiguration = QJsonDocument::fromJson(names).object();
    otherConfiguration.insert(QStringLiteral("runtime_sha256"), QStringLiteral("another-runtime"));
    const RenderGraphTargetCatalogue mismatched = MakeTargetCatalogue(package.GetPlan(),
                                                                      package.GetGenerationIdentity(),
                                                                      QJsonDocument(otherConfiguration).toJson(),
                                                                      runtimeIdentity);
    CHECK(mismatched.HasNames == false);
    CHECK(mismatched.NamesProblem.contains(QStringLiteral("configuration")) == true);
    otherConfiguration.remove(QStringLiteral("runtime_sha256"));
    const RenderGraphTargetCatalogue legacy = MakeTargetCatalogue(package.GetPlan(),
                                                                  package.GetGenerationIdentity(),
                                                                  QJsonDocument(otherConfiguration).toJson(),
                                                                  runtimeIdentity);
    CHECK(legacy.HasNames == true);
    CHECK(legacy.HasExactRuntimeNames == false);
    CHECK(legacy.TimingPlan.isEmpty() == true);

    // Every texture, not only the export: the transient depth target is listed too.
    REQUIRE(catalogue.Targets.size() == 2);
    const qsizetype color = catalogue.Find(QStringLiteral("Main/color"));
    const qsizetype depth = catalogue.Find(QStringLiteral("Main/depth"));
    REQUIRE(color >= 0);
    REQUIRE(depth >= 0);
    CHECK(catalogue.Targets[color].IsExported == true);
    CHECK(catalogue.Targets[depth].IsDepth == true);
    CHECK(catalogue.Targets[depth].IsExported == false);
    CHECK(DescribeTarget(catalogue.Targets[color]) ==
          QStringLiteral("96 × 64 · RGBA8Unorm · 1 mip, 1 layer · colour attachment of Main/raster/draw (Clear → "
                         "Store) · exported by Main/output"));
    CHECK(DescribeTarget(catalogue.Targets[depth])
              .contains(QStringLiteral(
                  "Depth32Float · 1 mip, 1 layer · depth attachment of Main/raster/draw (Clear → Store)")) == true);
    CHECK(DescribeTarget(catalogue.Targets[depth]).contains(QStringLiteral("transient")) == true);

    // Canvas nodes of the root document: Target, Subgraph (its Raster's attachments), Export, Camera.
    const QStringList both{QStringLiteral("Main/color"), QStringLiteral("Main/depth")};
    CHECK(ResolveCanvasTargets(catalogue, QStringLiteral("Main"), QStringLiteral("depth")) ==
          QStringList{QStringLiteral("Main/depth")});
    CHECK(ResolveCanvasTargets(catalogue, QStringLiteral("Main"), QStringLiteral("raster")) == both);
    CHECK(ResolveCanvasTargets(catalogue, QStringLiteral("Main"), QStringLiteral("output")) ==
          QStringList{QStringLiteral("Main/color")});
    CHECK(ResolveCanvasTargets(catalogue, QStringLiteral("Main"), QStringLiteral("camera")) ==
          QStringList{QStringLiteral("Main/color")});
    CHECK(ResolveCanvasTargets(catalogue, QStringLiteral("Main"), QStringLiteral("scene")).isEmpty() == true);
    // The Raster node inside the subgraph document, opened on its own, matches every instance.
    CHECK(ResolveCanvasTargets(catalogue, QStringLiteral("RasterizeGraph"), QStringLiteral("draw")) == both);
    CHECK(ResolveCanvasTargets(catalogue, QStringLiteral("Main/raster"), QStringLiteral("draw")) == both);
    CHECK(ResolveCanvasTargets(catalogue, QStringLiteral("Main/other"), QStringLiteral("draw")).isEmpty() == true);

    // A sidecar from another generation is refused; textures keep numeric names and uses.
    QByteArray stale = names;
    const qsizetype at = stale.indexOf("\"generation\": \"") + qsizetype{sizeof("\"generation\": \"")} - 1;
    stale[at] = stale.at(at) == '0' ? '1' : '0';
    const RenderGraphTargetCatalogue numeric =
        MakeTargetCatalogue(package.GetPlan(), package.GetGenerationIdentity(), stale);
    CHECK(numeric.HasNames == false);
    CHECK(numeric.NamesProblem.contains(QStringLiteral("another generation")) == true);
    REQUIRE(numeric.Targets.size() == 2);
    CHECK(numeric.Targets[0].Name == QStringLiteral("Resource 0"));
    CHECK(DescribeTarget(numeric.Targets[depth]).contains(QStringLiteral("depth attachment of pass 0")) == true);
    CHECK(ResolveCanvasTargets(numeric, QStringLiteral("Main"), QStringLiteral("depth")).isEmpty() == true);
    CHECK(MakeTargetCatalogue(package.GetPlan(), package.GetGenerationIdentity(), QByteArrayLiteral("[]"))
              .NamesProblem.isEmpty() == false);
}

TEST_CASE("Texture viewer reads colour and depth targets back without stalling", "[editor][texture-viewer]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({.25F, .5F, .75F, 1}, 1));
    // Selected before any generation exists: resolved by name once one is active.
    preview.SetInspectedTarget(QStringLiteral("Main/depth"));
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetInspectedTexture().IsValid() == true; }) == true);
    INFO(preview.GetInspectionStatus().toStdString());
    CHECK(preview.GetTargetCatalogue().HasNames == true);
    const InspectedTexture depth = preview.GetInspectedTexture();
    REQUIRE(depth.Encoding == TexelEncoding::Depth32Float);
    REQUIRE(depth.Width == static_cast<uint32>(WIDTH));
    REQUIRE(depth.Height == static_cast<uint32>(HEIGHT));
    CHECK(preview.GetInspectedGeneration() == 1);
    CHECK(preview.GetInspectedRevision() == 1);
    // The triangle's plane depth is exact (no colour quantization); the cleared background is 1.
    const float32 expected = GetDepth(renderer::ViewDescription{}, {0, 0, .5F});
    CHECK(GetInspectedDepth(depth, WIDTH / 2, HEIGHT / 2) == expected);
    CHECK(GetInspectedDepth(depth, 0, 0) == 1.0F);
    CHECK(DescribeTexel(depth, WIDTH / 2, HEIGHT / 2).contains(QStringLiteral("depth 0.5 (0x3f000000)")) == true);

    // The colour target (here also the export) equals the presented frame byte for byte.
    preview.SetInspectedTarget(QStringLiteral("Main/color"));
    REQUIRE(TickUntil(preview, [&]() {
                return preview.GetInspectedTexture().Encoding == TexelEncoding::Rgba8Unorm &&
                       preview.GetInspectedTexture().IsValid() == true;
            }) == true);
    const QImage& image = preview.GetImage();
    const InspectedTexture color = preview.GetInspectedTexture();
    REQUIRE(color.Bytes.size() == image.sizeInBytes());
    CHECK(std::memcmp(color.Bytes.constData(), image.constBits(), static_cast<usize>(color.Bytes.size())) == 0);

    // An unknown name reports itself instead of showing a stale texture.
    preview.SetInspectedTarget(QStringLiteral("Main/missing"));
    REQUIRE(TickUntil(preview, [&]() { return preview.GetInspectionStatus().isEmpty() == false; }) == true);
    CHECK(preview.GetInspectionStatus().contains(QStringLiteral("not a texture")) == true);
    CHECK(preview.GetInspectedTexture().IsValid() == false);
    preview.Detach();
}

TEST_CASE("Texture viewer readback is polled across ticks and reports undefined contents", "[editor][texture-viewer]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; }) == true);
    // The reader is driven directly here: Begin only records requests and returns.
    RenderTargetReader reader;
    rhi::TextureDescription description;
    description.Width = WIDTH;
    description.Height = HEIGHT;
    description.Attachment = true;
    rhi::TextureHandle never;
    REQUIRE(rhi::CreateTexture(device.Device, description, {}, never) == rhi::RasterStatus::Ready);
    // A never-written attachment has no stored colour or depth to show.
    CHECK(reader.Begin(device.Device, device.Surface, never, rhi::TextureAspect::Color, WIDTH, HEIGHT) ==
          RenderTargetReadStatus::Undefined);
    CHECK(reader.Begin(device.Device, device.Surface, never, rhi::TextureAspect::Depth, WIDTH, HEIGHT) ==
          RenderTargetReadStatus::Undefined);
    CHECK(reader.IsBusy() == false);

    // A written attachment: the depth pack draw and band copies complete over later polls.
    rhi::TextureHandle written;
    REQUIRE(rhi::CreateTexture(device.Device, description, {}, written) == rhi::RasterStatus::Ready);
    rhi::RasterPassDescription pass;
    pass.Color = written;
    pass.DepthStore = rhi::RasterStore::Store;
    pass.ClearDepth = .25F;
    REQUIRE(rhi::BeginFrame(device.Device, device.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginRasterPass(device.Device, pass) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(device.Device, completion) == rhi::RasterStatus::Ready);
    REQUIRE(reader.Begin(device.Device, device.Surface, written, rhi::TextureAspect::Depth, WIDTH, HEIGHT) ==
            RenderTargetReadStatus::Pending);
    CHECK(reader.IsBusy() == true);
    RenderTargetReadStatus status = reader.Poll();
    for (const WaitBudget budget; status == RenderTargetReadStatus::Pending && budget.HasTime() == true;)
    {
        QThread::usleep(200);
        status = reader.Poll();
    }
    REQUIRE(status == RenderTargetReadStatus::Complete);
    // At least the first poll only issued band requests: the read never waited inside a call.
    CHECK(reader.GetPendingPolls() >= 1);
    const InspectedTexture depth = reader.TakeTexture();
    CHECK(reader.IsBusy() == false);
    CHECK(GetInspectedDepth(depth, 0, 0) == .25F);
    CHECK(GetInspectedDepth(depth, WIDTH - 1, HEIGHT - 1) == .25F);
    reader.Release();
    static_cast<void>(rhi::Destroy(device.Device, written));
    static_cast<void>(rhi::Destroy(device.Device, never));
    preview.Detach();
}

TEST_CASE("Diagnostic readback yields shared staging capacity to viewport output",
          "[editor][texture-viewer][inspection-scheduling]")
{
    constexpr uint32 POLL_MICROSECONDS = 200;
    rhi::StorageLimits storage;
    storage.TransferBytes = SINGLE_ROW_TRANSFER_BYTES;
    storage.TransferSlices = 1;
    DeviceFixture device(storage);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    rhi::TextureDescription description;
    description.Width = WIDTH;
    description.Height = HEIGHT;
    description.Attachment = true;
    rhi::TextureHandle source;
    REQUIRE(rhi::CreateTexture(device.Device, description, {}, source) == rhi::RasterStatus::Ready);
    rhi::RasterPassDescription pass;
    pass.Color = source;
    pass.ColorStore = rhi::RasterStore::Store;
    REQUIRE(rhi::BeginFrame(device.Device, device.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginRasterPass(device.Device, pass) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken producer;
    REQUIRE(rhi::EndFrame(device.Device, producer) == rhi::RasterStatus::Ready);
    rhi::RasterStatus producerStatus = rhi::GetStatus(device.Device, producer);
    for (const WaitBudget budget; producerStatus == rhi::RasterStatus::Pending && budget.HasTime() == true;)
    {
        QThread::usleep(POLL_MICROSECONDS);
        producerStatus = rhi::GetStatus(device.Device, producer);
    }
    REQUIRE(producerStatus == rhi::RasterStatus::Ready);

    RenderTargetReader inspectionReader;
    RenderTargetReader outputReader;
    REQUIRE(
        inspectionReader.Begin(device.Device, device.Surface, source, rhi::TextureAspect::Color, WIDTH, HEIGHT, true) ==
        RenderTargetReadStatus::Pending);
    for (const WaitBudget budget; inspectionReader.IsSourcePending() == true && budget.HasTime() == true;)
    {
        REQUIRE(inspectionReader.Poll() == RenderTargetReadStatus::Pending);
        QThread::usleep(POLL_MICROSECONDS);
    }
    REQUIRE(inspectionReader.IsSourcePending() == false);
    REQUIRE(outputReader.Begin(device.Device, device.Surface, source, rhi::TextureAspect::Color, WIDTH, HEIGHT) ==
            RenderTargetReadStatus::Pending);
    RenderTargetReadStatus outputStatus = RenderTargetReadStatus::Pending;
    for (const WaitBudget budget; outputStatus == RenderTargetReadStatus::Pending && budget.HasTime() == true;)
    {
        REQUIRE(inspectionReader.Poll(false) == RenderTargetReadStatus::Pending);
        outputStatus = outputReader.Poll();
        QThread::usleep(POLL_MICROSECONDS);
    }
    REQUIRE(outputStatus == RenderTargetReadStatus::Complete);
    CHECK(outputReader.TakeTexture().IsValid() == true);
    CHECK(inspectionReader.IsBusy() == true);
    CHECK(inspectionReader.Poll(false) == RenderTargetReadStatus::Pending);
    inspectionReader.Release();
    outputReader.Release();
    static_cast<void>(rhi::Destroy(device.Device, source));
}

TEST_CASE("Hidden texture viewers stop inspection and resume the preserved selection",
          "[editor][texture-viewer][inspection-scheduling]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderGraphPreview preview = MakePreview();
    QWidget container;
    TextureViewer viewer(&container);
    viewer.show();
    viewer.SetPreview(&preview);
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    viewer.SelectTarget(QStringLiteral("Main/color"));
    QSignalSpy inspected(&preview, &RenderGraphPreview::TargetInspected);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    CHECK(inspected.count() == 0);
    CHECK(viewer.GetDisplayImage().isNull() == true);
    CHECK(preview.GetStatistics().GetInspectionReadbackMilliseconds().GetCount() == 0);

    // A completion handler can hide an ancestor synchronously. Its completed timing must
    // remain valid even though hiding invalidates the next refresh and cancels reader ownership.
    QObject::connect(&viewer, &TextureViewer::DisplayUpdated, &container, &QWidget::hide, Qt::SingleShotConnection);
    QElapsedTimer observationTimer;
    observationTimer.start();
    container.show();
    REQUIRE(TickUntilDisplay(preview, [&]() { return viewer.GetDisplayImage().isNull() == false; }) == true);
    const isize completed = inspected.count();
    REQUIRE(completed == 1);
    CHECK(container.isVisible() == false);
    CHECK(preview.GetStatistics().IsInspectionEnabled() == false);
    CHECK(preview.GetStatistics().GetInspectionCpuMilliseconds().GetCount() == 1);
    CHECK(preview.GetStatistics().GetInspectionCpuMilliseconds().GetAverage() > 0);
    CHECK(preview.GetStatistics().GetInspectionReadbackMilliseconds().GetAverage() > 0);
    CHECK(preview.GetStatistics().GetConversionWorkMilliseconds().GetCount() == 1);
    CHECK(preview.GetStatistics().GetConversionElapsedMilliseconds().GetAverage() >=
          preview.GetStatistics().GetConversionWorkMilliseconds().GetAverage());
    CHECK(preview.GetStatistics().GetInspectionReadbackMilliseconds().GetAverage() <=
          static_cast<float64>(observationTimer.nsecsElapsed()) / 1'000'000.0);
    const QImage accepted = viewer.GetDisplayImage();

    // Cancel a newly requested read, then keep rendering with the viewer hidden.
    container.show();
    viewer.SelectTarget(QStringLiteral("Main/depth"));
    preview.Tick();
    container.hide();
    preview.SetExtraction(MakeExtraction({1, 0, 0, 1}, 2));
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 2; }) == true);
    CHECK(inspected.count() == completed);
    CHECK(viewer.GetSelectedTarget() == QStringLiteral("Main/depth"));
    CHECK(viewer.GetDisplayImage() == accepted);
    container.show();
    REQUIRE(TickUntilDisplay(preview, [&]() { return viewer.GetDisplayedRevision() == 2; }) == true);
    CHECK(preview.GetInspectedTexture().Encoding == TexelEncoding::Depth32Float);
    CHECK(preview.GetStatistics().IsInspectionEnabled() == true);
    preview.Detach();
}

TEST_CASE("Texture inspection snapshots preserve source pixels while later frames render",
          "[editor][texture-viewer][inspection-scheduling]")
{
    rhi::StorageLimits storage;
    storage.TransferBytes = SINGLE_ROW_TRANSFER_BYTES;
    storage.TransferSlices = 1;
    DeviceFixture device(storage);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderGraphPreview preview = MakePreview();
    preview.SetDirectPresentation(true);
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    QString target = QStringLiteral("Main/color");
    bool isDepth = false;
    SECTION("colour snapshot") {}
    SECTION("depth snapshot")
    {
        target = QStringLiteral("Main/depth");
        isDepth = true;
    }
    QSignalSpy submitted(&preview, &RenderGraphPreview::SubmissionRecorded);
    preview.SetInspectedTarget(target);
    preview.Tick(); // Start the independent snapshot of revision 1.
    RenderScene nextScene = MakeScene({1, 0, 0, 1});
    for (math::Vector3& positionMesh : nextScene.Meshes[0].Positions)
    {
        positionMesh.Z = .25F;
    }
    RenderGraphExtraction nextExtraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(nextScene, {}, 2, nextExtraction, error) == true);
    preview.SetExtraction(nextExtraction);
    REQUIRE(TickUntil(preview, [&]() { return submitted.count() > 0; }) == true);
    // Submission proceeds before the one-row band readback finishes, regardless of GPU speed.
    CHECK(preview.GetInspectedTexture().IsValid() == false);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetInspectedTexture().IsValid() == true; }) == true);
    CHECK(preview.GetInspectedRevision() == 1);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 2; }) == true);
    if (isDepth == true)
    {
        CHECK(GetInspectedDepth(preview.GetInspectedTexture(), WIDTH / 2, HEIGHT / 2) == .5F);
        CHECK(GetInspectedDepth(preview.GetInspectedTexture(), 0, 0) == 1.0F);
    }
    else
    {
        TextureValueRange range;
        const QImage captured = MakeDisplayImage(preview.GetInspectedTexture(), {}, range);
        CHECK(captured.pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(0, 255, 0));
    }
    preview.Detach();
}

TEST_CASE("Texture viewer follows Live Preview frames and rebuilt generations by name", "[editor][texture-viewer]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    RenderGraphPreview preview = MakePreview();
    TextureViewer viewer;
    viewer.SetPreview(&preview);
    viewer.show();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntilDisplay(preview, [&]() { return preview.GetPresentedGeneration() == 1; }) == true);
    // Canvas selection: the Raster subgraph node selects its colour attachment, then its depth.
    REQUIRE(viewer.SelectCanvasNode(QStringLiteral("Main"), QStringLiteral("raster")) == true);
    CHECK(viewer.GetSelectedTarget() == QStringLiteral("Main/color"));
    REQUIRE(viewer.SelectCanvasNode(QStringLiteral("Main"), QStringLiteral("raster")) == true);
    CHECK(viewer.GetSelectedTarget() == QStringLiteral("Main/depth"));
    CHECK(viewer.SelectCanvasNode(QStringLiteral("Main"), QStringLiteral("scene")) == false);
    viewer.SelectCanvasNode(QStringLiteral("Main"), QStringLiteral("color"));
    REQUIRE(viewer.GetSelectedTarget() == QStringLiteral("Main/color"));
    REQUIRE(TickUntilDisplay(preview, [&]() { return viewer.GetDisplayImage().isNull() == false; }) == true);
    CHECK(viewer.GetDisplayImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(0, 255, 0));
    CHECK(viewer.GetInfoText().startsWith(QStringLiteral("Main/color · 96 × 64 · RGBA8Unorm")) == true);
    viewer.ProbeTexel(WIDTH / 2, HEIGHT / 2);
    CHECK(viewer.GetProbeText() ==
          QStringLiteral("Pinned (48, 32)  R 0 (0.0000)  G 255 (1.0000)  B 0 (0.0000)  A 255 (1.0000)"));

    QPushButton* freezeOrNull = viewer.findChild<QPushButton*>(QStringLiteral("textureViewerFreeze"));
    QPushButton* clearOrNull = viewer.findChild<QPushButton*>(QStringLiteral("textureViewerClear"));
    QLabel* differenceOrNull = viewer.findChild<QLabel*>(QStringLiteral("textureViewerDifference"));
    TextureCanvas* liveOrNull = viewer.findChild<TextureCanvas*>(QStringLiteral("textureViewerCanvas"));
    TextureCanvas* frozenOrNull = viewer.findChild<TextureCanvas*>(QStringLiteral("textureViewerReferenceCanvas"));
    REQUIRE(freezeOrNull != nullptr);
    REQUIRE(clearOrNull != nullptr);
    REQUIRE(differenceOrNull != nullptr);
    REQUIRE(liveOrNull != nullptr);
    REQUIRE(frozenOrNull != nullptr);
    freezeOrNull->click();
    REQUIRE(frozenOrNull->isVisible() == true);
    liveOrNull->SetTransform({2, 1, 0});
    CHECK(frozenOrNull->GetTransform().Zoom == 2);
    frozenOrNull->SetTransform({1, 0, 2});
    CHECK(liveOrNull->GetTransform().OffsetY == 2);

    // A new World revision re-reads the selected target after its frame is presented.
    preview.SetExtraction(MakeExtraction({1, 0, 0, 1}, 2));
    REQUIRE(TickUntilDisplay(preview, [&]() { return viewer.GetDisplayedRevision() == 2; }) == true);
    CHECK(viewer.GetDisplayImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(255, 0, 0));
    CHECK(viewer.GetProbeText().contains(QStringLiteral("R 255")) == true);
    CHECK(viewer.GetProbeText().contains(QStringLiteral("G 255")) == true);
    Q_EMIT frozenOrNull->TexelClicked(WIDTH / 2, HEIGHT / 2);
    CHECK(differenceOrNull->text().contains(QStringLiteral("1  -1  0  0")) == true);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        constexpr int32 CAPTURE_WIDTH = 1200;
        constexpr int32 CAPTURE_HEIGHT = 600;
        viewer.resize(CAPTURE_WIDTH, CAPTURE_HEIGHT);
        REQUIRE(viewer.grab().save(capture + QStringLiteral("-rw6-comparison.png")) == true);
    }

    // A rebuilt generation (Live Preview republishes the runtime) keeps the selection by name.
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    const uint64 rebuilt = preview.GetReport().CandidateGeneration;
    REQUIRE(TickUntilDisplay(preview, [&]() { return viewer.GetDisplayedGeneration() == rebuilt; }) == true);
    CHECK(viewer.GetSelectedTarget() == QStringLiteral("Main/color"));
    CHECK(viewer.GetDisplayImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(255, 0, 0));

    CHECK(viewer.GetProbeText().contains(QStringLiteral("G 255")) == true);
    // Depth remapped to its automatic range: the flat triangle is the range floor (black) and the
    // background, left out of the range, clamps to white.
    viewer.SelectTarget(QStringLiteral("Main/depth"));
    REQUIRE(TickUntilDisplay(preview, [&]() {
                return preview.GetInspectedTexture().Encoding == TexelEncoding::Depth32Float &&
                       preview.GetInspectedTexture().IsValid() == true &&
                       viewer.GetDisplayImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(0, 0, 0);
            }) == true);
    CHECK(viewer.GetDisplaySettings().Range == TextureRangeMode::Automatic);
    CHECK(viewer.GetDisplayImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(0, 0, 0));
    CHECK(viewer.GetDisplayImage().pixelColor(0, 0) == QColor(255, 255, 255));
    // Back on colour: the measured depth range does not leak into the normalized colour range.
    viewer.SelectTarget(QStringLiteral("Main/color"));
    REQUIRE(TickUntilDisplay(preview, [&]() {
                return preview.GetInspectedTexture().Encoding == TexelEncoding::Rgba8Unorm &&
                       preview.GetInspectedTexture().IsValid() == true &&
                       viewer.GetDisplayImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(255, 0, 0);
            }) == true);
    CHECK(viewer.GetDisplaySettings().Range == TextureRangeMode::Manual);
    CHECK(viewer.GetDisplaySettings().Minimum == 0.0F);
    CHECK(viewer.GetDisplaySettings().Maximum == 1.0F);
    CHECK(viewer.GetDisplayImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(255, 0, 0));
    viewer.SelectTarget(QStringLiteral("Main/missing"));
    REQUIRE(TickUntilDisplay(preview, [&]() {
                return viewer.GetStatusText().contains(QStringLiteral("not a texture"));
            }) == true);
    CHECK(freezeOrNull->isEnabled() == false);
    CHECK(frozenOrNull->isVisible() == true);
    CHECK(viewer.GetDisplayImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(255, 0, 0));
    viewer.SelectTarget(QStringLiteral("Main/color"));
    REQUIRE(TickUntilDisplay(preview, [&]() { return freezeOrNull->isEnabled(); }) == true);
    // Queued control changes cannot publish after hiding or detaching the preview.
    const QImage retained = viewer.GetDisplayImage();
    QSignalSpy displayed(&viewer, &TextureViewer::DisplayUpdated);
    TextureDisplaySettings controls = viewer.GetDisplaySettings();
    controls.Channel = TextureChannel::Green;
    viewer.SetDisplaySettings(controls);
    controls.Channel = TextureChannel::Red;
    viewer.SetDisplaySettings(controls);
    viewer.hide();
    QApplication::processEvents();
    CHECK(displayed.count() == 0);
    CHECK(viewer.GetDisplayImage() == retained);
    viewer.show();
    REQUIRE(TickUntilDisplay(preview, [&]() { return displayed.count() == 1; }) == true);
    CHECK(viewer.GetDisplayImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(255, 255, 255));
    CHECK(frozenOrNull->isVisible() == true);
    freezeOrNull->click();
    CHECK(differenceOrNull->text().contains(QStringLiteral("0  0  0  0")) == true);
    clearOrNull->click();
    CHECK(frozenOrNull->isVisible() == false);
    controls.Channel = TextureChannel::Green;
    viewer.SetDisplaySettings(controls);
    preview.Detach();
    QApplication::processEvents();
    CHECK(displayed.count() == 1);
    CHECK(preview.GetStatistics().GetConversionWorkMilliseconds().GetCount() == 0);
}

TEST_CASE("canvas resource inspection opens the existing viewer and shares its GPU readback",
          "[editor][render-graph][resource-inspection-preview]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    QTemporaryDir project;
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT) + QStringLiteral("/tests/sdk_consumer/rg2/offscreen"));
    for (const QString& file : {QStringLiteral("main.lurender.json"), QStringLiteral("rasterize.lurender.json")})
    {
        REQUIRE(QFile::copy(source.filePath(file), QDir(project.path()).filePath(file)) == true);
    }
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.OpenGraph(QDir(project.path()).filePath(QStringLiteral("main.lurender.json"))) == true);
    workspace.show();
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    TextureViewer* viewerOrNull = workspace.findChild<TextureViewer*>();
    RenderGraphResourceInspector* inspectorOrNull = workspace.findChild<RenderGraphResourceInspector*>();
    REQUIRE(previewOrNull != nullptr);
    REQUIRE(viewerOrNull != nullptr);
    REQUIRE(inspectorOrNull != nullptr);
    RenderGraphPreview& preview = *previewOrNull;
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Waiting);
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() != 0; }) == true);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    // Settle the initial show/resize fit before taking the navigation baseline.
    QApplication::processEvents();
    canvas.SelectNode(QStringLiteral("color"));
    RenderGraphNavigation* navigationOrNull = canvas.findChild<RenderGraphNavigation*>();
    REQUIRE(navigationOrNull != nullptr);
    navigationOrNull->SetTraceDirection(RenderGraphTraceDirection::Downstream);
    const RenderGraphViewState state = canvas.CaptureViewState();
    const QByteArray before = workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json"));
    Q_EMIT canvas.ResourceInspectionRequested(QStringLiteral("raster.depth"), true);
    CHECK(inspectorOrNull->CanOpenInTextures() == true);
    CHECK(inspectorOrNull->GetStatusText().startsWith(QStringLiteral("Unverified")) == true);
    QPushButton* openOrNull = inspectorOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphOpenInTextures"));
    REQUIRE(openOrNull != nullptr);
    openOrNull->click();
    CHECK(viewerOrNull->GetSelectedTarget() == QStringLiteral("Main/depth"));
    REQUIRE(TickUntilDisplay(preview, [&]() {
                return preview.GetInspectedTarget() == QStringLiteral("Main/depth") &&
                       preview.GetInspectedTexture().Encoding == TexelEncoding::Depth32Float &&
                       preview.GetInspectedTexture().IsValid() == true &&
                       viewerOrNull->GetDisplayImage().isNull() == false;
            }) == true);
    CHECK(viewerOrNull->GetDisplayImage().isNull() == false);
    inspectorOrNull->SetPinned(true);
    Q_EMIT canvas.NodeSelected(QStringLiteral("color"));
    CHECK(viewerOrNull->GetSelectedTarget() == QStringLiteral("Main/depth"));
    CHECK(canvas.GetSelectedNodes() == state.Selection);
    CHECK(canvas.CaptureViewState().Trace == state.Trace);
    CHECK(canvas.CaptureViewState().CentreScene == state.CentreScene);
    CHECK(canvas.CaptureViewState().Zoom == state.Zoom);
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json")) == before);
    inspectorOrNull->SetPinned(false);
    Q_EMIT canvas.NodeSelected(QStringLiteral("color"));
    CHECK(viewerOrNull->GetSelectedTarget() == QStringLiteral("Main/color"));

    // The original package had runtime names only. Bind both digests for a verified producer visit.
    QPushButton* producerOrNull = inspectorOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphGoToProducer"));
    REQUIRE(producerOrNull != nullptr);
    CHECK(producerOrNull->isEnabled() == false);
    const RenderGraphPreviewSource provenance =
    {
        .InputIdentity = ComputeRenderGraphBuildIdentity(workspace.GetDocument(), QStringLiteral("Default")),
        .Configuration = QStringLiteral("Default"),
        .Generation = QJsonDocument::fromJson(ReadFixtureNames())
                          .object()
                          .value(QStringLiteral("generation"))
                          .toString()
                          .toLatin1(),
        .RuntimeIdentity = QCryptographicHash::hash(ReadFixture(), QCryptographicHash::Sha256).toHex(),
        .RootFile = workspace.GetDocument().GetRootGraph(),
    };
    REQUIRE(provenance.InputIdentity.isEmpty() == false);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE), {}, provenance) ==
            RenderGraphPreviewLoad::Staged);
    const uint64 generation = preview.GetReport().CandidateGeneration;
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == generation; }) == true);
    Q_EMIT canvas.ResourceInspectionRequested(QStringLiteral("output.texture"), false);
    REQUIRE(inspectorOrNull->GetStatusText().startsWith(QStringLiteral("Current")) == true);
    CHECK(inspectorOrNull->GetDetailsText().contains(QStringLiteral("Main/raster/draw.color")) == true);
    REQUIRE(producerOrNull->isEnabled() == true);
    producerOrNull->click();
    CHECK(canvas.GetFile() == QStringLiteral("rasterize.lurender.json"));
    CHECK(canvas.GetSelectedNodes() == QStringList{QStringLiteral("draw")});
    REQUIRE(canvas.GetHistory().Back() == true);
    CHECK(canvas.GetFile() == QStringLiteral("main.lurender.json"));
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json")) == before);
    const QImage retained = preview.GetImage();
    preview.Detach();
    CHECK(inspectorOrNull->CanOpenInTextures() == false);
    CHECK(preview.GetImage() == retained);
    inspectorOrNull->close();
}

namespace
{
/// Sampled pixels of `image` that show the default graph's mapped green or blue emission.
usize CountEmissionSamples(const QImage& image, bool isBlue)
{
    constexpr int32 PRIMARY_MARGIN = 55;
    constexpr int32 DARK_MARGIN = 10;
    constexpr int32 SAMPLE_STRIDE = 4;
    const QColor expected = MapDefaultGraphColor(isBlue == true ? math::Vector3{0, 0, 1} : math::Vector3{0, 1, 0});
    const int32 expectedPrimary = isBlue == true ? expected.blue() : expected.green();
    usize count = 0;
    for (int32 y = 0; y < image.height(); y += SAMPLE_STRIDE)
    {
        for (int32 x = 0; x < image.width(); x += SAMPLE_STRIDE)
        {
            const QColor pixel = image.pixelColor(x, y);
            const int32 primary = isBlue == true ? pixel.blue() : pixel.green();
            if (primary > expectedPrimary - PRIMARY_MARGIN && pixel.red() < expected.red() + DARK_MARGIN)
            {
                ++count;
            }
        }
    }
    return count;
}

QString CopyShaderHelperFixture(const QTemporaryDir& project)
{
    const QString helper = QDir(project.path()).filePath(QStringLiteral("shader-helper"));
    REQUIRE(QDir().mkpath(helper) == true);
    const QDir originalHelper(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                                  .filePath(QStringLiteral("helper")));
    for (const QString& file : originalHelper.entryList(QDir::Files))
    {
        REQUIRE(QFile::copy(originalHelper.filePath(file), QDir(helper).filePath(file)) == true);
    }
    return helper;
}
} // namespace

TEST_CASE("Compare two saved graph folders against one RT1 image and reopen each measurement",
          "[editor][render-graph][reference-capture][saved-graph-comparison]")
{
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RenderScene scene;
    tests::MakeLitScene(project.filePath(QStringLiteral("comparison-scene")), scene);
    RenderPreview preview;
    constexpr int32 SIDE = 128;
    preview.Resize(SIDE, SIDE);
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);
    if (preview.AdmitOffscreenDevice() == false)
    {
        SKIP("[capability-unavailable:portable-raster] No offscreen viewport GPU adapter");
    }

    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RendererWorkspace workspace(tooling);
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    RenderGraphBuildSettings tools;
    tools.ShouldOverrideTools = true;
    tools.Tools.Helper = CopyShaderHelperFixture(project);
    tools.Tools.Compiler = QStringLiteral(LUDUS_EDITOR_TEST_SLANG);
    tools.Tools.Validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
    tools.Tools.SpirvCross = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_CROSS);
    workspace.SetBuildSettings(tools);
    RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    REQUIRE(graphOrNull->Load(GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Waiting);

    // Both packages have the same root, configuration and export names. Only their emitted colours differ.
    const QString shader = QStringLiteral("main_shaders/color.lusl");
    const QStringList folders{QStringLiteral("graphs/Green"), QStringLiteral("graphs/Blue")};
    const RenderGraphDocument& document = workspace.GetDocument();
    for (const QString& folder : folders)
    {
        const QString path = project.filePath(folder);
        REQUIRE(QDir().mkpath(path) == true);
        REQUIRE(document.WriteSnapshot(path, RenderGraphSource::Saved) == RenderGraphDocumentStatus::Ok);
        QByteArray source = document.GetSaved(shader);
        REQUIRE(source.contains("return SampleMaterial(value);") == true);
        source.replace("return SampleMaterial(value);",
                       "SurfaceSample sample = SampleMaterial(value);\n"
                       "    sample.BaseColor = float32x4(0, 0, 0, 1);\n"
                       "    sample.Emission = float32x3(0, 1, 0);\n    return sample;");
        if (folder == folders.last())
        {
            source.replace("float32x3(0, 1, 0)", "float32x3(0, 0, 1)");
        }
        WriteBytes(project, folder + QLatin1Char('/') + shader, source);
    }
    QWidget parent;
    GraphComparisonPanel panel(parent);
    panel.Expand(workspace, nullptr);
    QPushButton* addOrNull = panel.findChild<QPushButton*>(QStringLiteral("graphComparisonAddOutput"));
    REQUIRE(addOrNull != nullptr);
    addOrNull->click();
    const QList<QComboBox*> outputs = panel.findChildren<QComboBox*>(QStringLiteral("graphComparisonTarget"));
    REQUIRE(outputs.size() == folders.size());
    for (qsizetype index = 0; index < folders.size(); ++index)
    {
        const QString label = folders.at(index) + QStringLiteral("/main.lurender.json#Default · Final output");
        const int32 choice = outputs.at(index)->findText(label);
        REQUIRE(choice > 0);
        outputs.at(index)->setCurrentIndex(choice);
    }

    ViewportReferenceSettings settings;
    settings.LongSide = SIDE;
    settings.Samples = 1;
    QString error;
    REQUIRE(panel.Start(preview, workspace, settings, error) == true);
    constexpr int32 BUILD_TIMEOUT_MILLISECONDS = 180000;
    constexpr int32 CAPTURE_TIMEOUT_MILLISECONDS = LUDUS_EDITOR_REFERENCE_TEST_COLD_TIMEOUT_SECONDS * 1000;
    REQUIRE(QTest::qWaitFor([&]() { return panel.IsRunning() == false; },
                            BUILD_TIMEOUT_MILLISECONDS + CAPTURE_TIMEOUT_MILLISECONDS) == true);
    QString saved;
    REQUIRE(panel.Save(project.path(), saved, error) == true);
    const QDir directory(saved);
    QFile report(directory.filePath(QStringLiteral("comparison.json")));
    REQUIRE(report.open(QIODevice::ReadOnly) == true);
    const QJsonObject manifest = QJsonDocument::fromJson(report.readAll()).object();
    const QJsonArray rows = manifest.value(QStringLiteral("results")).toArray();
    INFO(QJsonDocument(manifest).toJson().toStdString());
    REQUIRE(rows.size() == folders.size());
    REQUIRE(manifest.value(QStringLiteral("baseline")).toObject().value(QStringLiteral("kind")).toString() ==
            QStringLiteral("rt1"));
    QWidget* reopenedOrNull = CreateSavedGraphComparisonView(report.fileName(), &parent, error);
    REQUIRE(reopenedOrNull != nullptr);
    const QList<QGroupBox*> cards =
        reopenedOrNull->findChildren<QGroupBox*>(QStringLiteral("savedComparisonCandidate"));
    REQUIRE(cards.size() == folders.size());
    QVector<float64> luminanceBiases;
    for (qsizetype index = 0; index < folders.size(); ++index)
    {
        const QJsonObject row = rows.at(index).toObject();
        REQUIRE(row.value(QStringLiteral("state")).toString() == QStringLiteral("complete"));
        CHECK(row.value(QStringLiteral("mode")).toString() == QStringLiteral("display_frame"));
        CHECK(row.value(QStringLiteral("graphFolder")).toString() == folders.at(index));
        const QImage image(directory.filePath(row.value(QStringLiteral("image")).toString()));
        REQUIRE(image.size() == QSize(SIDE, SIDE));
        CHECK(CountEmissionSamples(image, index == 1) > CountEmissionSamples(image, index == 0));
        const QJsonObject metrics = row.value(QStringLiteral("metrics")).toObject();
        const QJsonValue rmse = metrics.value(QStringLiteral("rootMeanSquareError"));
        const QJsonValue bias = metrics.value(QStringLiteral("meanSignedLuminanceError"));
        REQUIRE(rmse.isDouble() == true);
        REQUIRE(bias.isDouble() == true);
        luminanceBiases.append(bias.toDouble());
        QStringList text;
        for (const QLabel* label : cards.at(index)->findChildren<QLabel*>())
        {
            text.append(label->text());
        }
        CHECK(text.join(QLatin1Char(' ')).contains(folders.at(index)) == true);
        CHECK(text.contains(QStringLiteral("RMSE  %1").arg(QString::number(rmse.toDouble(), 'g', 6))) == true);
        CHECK(text.contains(QStringLiteral("Luminance bias  %1").arg(QString::number(bias.toDouble(), 'g', 6))) ==
              true);
    }
    // Green and blue can have identical RGB error. Green contributes more luminance against the same reference.
    CHECK(luminanceBiases.front() > luminanceBiases.back());
    CHECK(graphOrNull->GetRequestedPackagePath() == GetDefaultRenderGraphRuntime());
}

TEST_CASE("A standalone project scene resolves its own allowed roots and loses revoked choices",
          "[editor][render-graph][world-graph][world-graph-bindings]")
{
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString scene =
        QFileInfo(WriteBytes(project, QStringLiteral("scene.luscene.json"), "{}")).canonicalFilePath();
    RendererWorkspace workspace(tooling);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.CustomizeBuiltIn() == true);
    const QString file = QStringLiteral("ludus.rendering.json");
    const QByteArray policy = QByteArrayLiteral(R"({
        "version":1, "graphs":{"room":"graphs/Main/main.lurender.json"},
        "shared":{"allowed":["room"],"default":{"graph":"room","configuration":"Default"}},
        "targets":[{"scene":"scene.luscene.json","allowed":["room","engine:raster"],
                    "default":{"graph":"engine:raster","configuration":"Default"}}]})");
    WriteBytes(project, file, policy);
    ViewportGraphBinding& binding = *workspace.GetViewportBindingOrNull();
    binding.Enter(scene, GraphBindingTarget::Scene);
    const auto waitForResolution = [&]() {
        for (const WaitBudget budget; binding.IsPending() == true && budget.HasTime() == true;)
        {
            QTest::qWait(1);
        }
        INFO(binding.GetProblem().toStdString());
        REQUIRE(binding.IsPending() == false);
        REQUIRE(binding.GetProblem().isEmpty() == true);
    };
    waitForResolution();
    REQUIRE(binding.GetGraphs() == QStringList{QStringLiteral("room"), QStringLiteral("engine:raster")});
    binding.Select(QStringLiteral("room"));
    REQUIRE(binding.IsPending() == true);
    QByteArray restricted = policy;
    restricted.replace(R"(["room","engine:raster"])", R"(["engine:raster"])");
    WriteBytes(project, file, restricted);
    binding.Refresh();
    waitForResolution();
    CHECK(binding.GetGraphs() == QStringList{QStringLiteral("engine:raster")});
    CHECK(binding.GetGraph() == QStringLiteral("engine:raster"));
    binding.Select(QStringLiteral("room"));
    CHECK(binding.IsPending() == false);
    CHECK(workspace.BuildAndPreview() == false);
    CHECK(workspace.GetDocument().IsLoaded() == true);
}

TEST_CASE("A late graph readback cannot publish after changing target sessions",
          "[editor][render-graph][world-graph][world-graph-bindings]")
{
    // A single transfer row keeps a read in flight even on a fast adapter.
    rhi::StorageLimits storage;
    storage.TransferBytes = SINGLE_ROW_TRANSFER_BYTES;
    storage.TransferSlices = 1;
    DeviceFixture device(storage);
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No raster device for viewport readback.");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    const QString runtime = QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE);
    REQUIRE(preview.Load(runtime) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    const QImage green = preview.GetImage();
    preview.SetExtraction(MakeExtraction({1, 0, 0, 1}, 2));
    REQUIRE(TickUntil(preview, [&]() { return preview.IsCopyingOutput(); }) == true);
    preview.BeginTargetSession(QStringLiteral("other.world.json"));
    REQUIRE(TickUntil(preview, [&]() { return preview.HasPendingWork() == false; }) == true);
    CHECK(preview.GetImage() == green);
    CHECK(preview.GetPresentedRevision() == 1);
    CHECK(preview.HasPresentedCatalogue() == false);
    CHECK(preview.GetReport().ActiveGeneration == 0);
    CHECK(preview.CanCaptureTarget() == false);
    CHECK(preview.Load(runtime) == RenderGraphPreviewLoad::Malformed);
    CHECK(preview.GetImage() == green);
    preview.Detach();
}

#if defined(LUDUS_EDITOR_WORLD_DEMO)
TEST_CASE("The interactive World viewport resolves restricted graphs independently of source tabs",
          "[editor][render-graph][world-graph][world-graph-bindings]")
{
    {
        const DeviceFixture device;
        if (device.IsAvailable == false)
        {
            SKIP("[capability-unavailable:portable-raster] No raster device for World graph changes.");
        }
    }
    rhi::Shutdown();
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const std::string_view room = ludus::world_demo::ExampleLevel();
    const QByteArray level(room.data(), static_cast<qsizetype>(room.size()));
    const QString first = QFileInfo(WriteBytes(project, QStringLiteral("first.world.json"), level)).canonicalFilePath();
    const QString second =
        QFileInfo(WriteBytes(project, QStringLiteral("second.world.json"), level)).canonicalFilePath();
    QByteArray moved = level;
    moved.replace(R"("camera_x": 0)", R"("camera_x": 4)");
    REQUIRE(moved != level);
    const QString third = QFileInfo(WriteBytes(project, QStringLiteral("third.world.json"), moved)).canonicalFilePath();
    const QString shader = QStringLiteral("main_shaders/color.lusl");
    const QString graphFile = QStringLiteral("graphs/Main/main.lurender.json");
    const QString shaderFile = QStringLiteral("graphs/Main/") + shader;
    QByteArray green;
    QJsonObject restored;
    {
        RendererWorkspace author(tooling);
        author.SetProject(root, 1);
        REQUIRE(author.CustomizeBuiltIn() == true);
        restored = author.GetSourceViewState();
        green = author.GetDocument().GetSaved(shader);
        REQUIRE(green.contains("return SampleMaterial(value);") == true);
        green.replace("return SampleMaterial(value);",
                      "SurfaceSample sample = SampleMaterial(value);\n"
                      "    sample.BaseColor = float32x4(0, 0, 0, 1);\n"
                      "    sample.Emission = float32x3(0, 1, 0);\n    return sample;");
    }
    WriteBytes(project, shaderFile, green);
    const QByteArray policy = QByteArrayLiteral(R"({
        "version":1, "graphs":{"room":"graphs/Main/main.lurender.json"},
        "shared":{"allowed":["engine:raster"],"default":{"graph":"engine:raster","configuration":"Default"}},
        "targets":[{"world":"second.world.json","allowed":["room","engine:raster"],
                    "default":{"graph":"room","configuration":"ZPrepass"}}]})");
    const QString file = QStringLiteral("ludus.rendering.json");
    WriteBytes(project, file, policy);
    RendererWorkspace workspace(tooling);
    WorldWorkspace world(tooling, nullptr);
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(root, 1);
    RenderGraphBuildSettings settings;
    settings.ShouldOverrideTools = true;
    settings.Tools.Helper = CopyShaderHelperFixture(project);
    settings.Tools.Compiler = QStringLiteral(LUDUS_EDITOR_TEST_SLANG);
    settings.Tools.Validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
    settings.Tools.SpirvCross = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_CROSS);
    workspace.SetBuildSettings(settings);
    world.SetProject(root, 1);
    world.resize(960, 640);
    world.show();
    RenderGraphPreview& preview = *workspace.GetPreviewOrNull();
    ViewportGraphBinding& binding = *workspace.GetViewportBindingOrNull();
    // A cold package build compiles every shader profile before the viewport can stage it.
    constexpr int64 BUILD_WAIT_MILLISECONDS = 180000;
    const auto waitFor = [&](const auto& isReady, int64 timeout = PREVIEW_WAIT_MILLISECONDS) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < timeout)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        INFO(workspace.GetRenderProblem().toStdString());
        INFO(preview.GetDisplayStatus().toStdString());
        INFO(binding.DescribeChoice().toStdString());
        INFO(preview.GetImageOrigin().TargetChoice.toStdString());
        CAPTURE(binding.IsPending(),
                workspace.IsBuildPending(),
                preview.HasPresentedCatalogue(),
                preview.IsAttached(),
                preview.GetPresentedRevision());
        REQUIRE(isReady() == true);
    };
    const auto open = [&](const QString& path) {
        REQUIRE(world.Open(path) == true);
        world.ResumePreview();
        preview.SetDirectPresentation(false);
    };
    const auto isReady = [&]() {
        return binding.IsPending() == false && preview.HasPresentedCatalogue() == true &&
               preview.GetImageOrigin().TargetChoice == binding.DescribeChoice() &&
               preview.GetImage().isNull() == false;
    };
    open(first);
    waitFor(isReady);
    REQUIRE(binding.GetGraphs() == QStringList{QStringLiteral("engine:raster")});
    const QImage initial = preview.GetImage();
    REQUIRE(workspace.OpenGraph(QDir(root).filePath(graphFile)) == true);
    REQUIRE(workspace.RestoreSourceViewState(restored) == true);
    CHECK(workspace.BuildAndPreview() == false);
    CHECK(workspace.PreviewRuntime() == false);
    workspace.SetLivePreview(true);
    CHECK(workspace.IsLivePreviewEnabled() == false);
    CHECK(preview.GetRequestedPackagePath() == GetDefaultRenderGraphRuntime());
    open(second);
    CHECK(GetViewportRasterSource(preview).PackagePath.isEmpty() == true);
    open(first);
    waitFor(isReady);
    CHECK(binding.GetGraph() == QStringLiteral("engine:raster"));
    CHECK(preview.GetImage() == initial);
    open(second);
    workspace.CancelJob();
    CHECK(binding.IsPending() == false);
    CHECK(preview.GetImage() == initial);
    WriteBytes(project, shaderFile, QByteArrayLiteral("invalid shader"));
    open(second);
    waitFor([&]() { return binding.IsPending() == false && binding.GetProblem().isEmpty() == false; });
    CHECK(preview.GetImage() == initial);
    CHECK(preview.CanCaptureTarget() == false);
    WriteBytes(project, shaderFile, green);
    binding.Select(QStringLiteral("room"));
    waitFor(isReady, BUILD_WAIT_MILLISECONDS);
    REQUIRE(binding.GetConfiguration() == QStringLiteral("ZPrepass"));
    REQUIRE(preview.GetActiveSource().Configuration == binding.GetConfiguration());
    CHECK(preview.GetImage() != initial);
    constexpr usize MINIMUM_EMISSION_SAMPLES = 20;
    CHECK(CountEmissionSamples(preview.GetImage(), false) >= MINIMUM_EMISSION_SAMPLES);
    REQUIRE(workspace.ReloadSourcesFromDisk() == true);
    QByteArray blue = green;
    blue.replace("float32x3(0, 1, 0)", "float32x3(0, 0, 1)");
    REQUIRE(workspace.GetDocument().SetText(shader, blue) == RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.BuildAndPreview() == true);
    waitFor(
        [&]() {
            return isReady() == true && workspace.IsBuildPending() == false &&
                   CountEmissionSamples(preview.GetImage(), true) >= MINIMUM_EMISSION_SAMPLES;
        },
        BUILD_WAIT_MILLISECONDS);
    const QImage rendered = preview.GetImage();
    const uint64 revision = preview.GetPresentedRevision();
    world.GetRenderPreview().Orbit(20, 10);
    waitFor([&]() { return preview.GetPresentedRevision() > revision && preview.GetImage() != rendered; });
    const QSize before = preview.GetImage().size();
    world.resize(1100, 760);
    waitFor(
        [&]() { return preview.GetImage().size() != before && preview.GetImage().size() == preview.GetTargetSize(); });
    world.GetRenderPreview().SetForceRaster(true);
    CHECK(GetViewportRasterSource(preview).PackagePath.isEmpty() == true);
    CHECK(binding.GetGraph() == QStringLiteral("room"));
    waitFor(
        [&]() { return preview.GetImageOrigin().TargetChoice.contains(QStringLiteral("Force raster diagnostic")); });
    world.GetRenderPreview().SetForceRaster(false);
    binding.Select(QStringLiteral("engine:raster"));
    waitFor(isReady);
    CHECK(binding.GetGraph() == QStringLiteral("engine:raster"));
    const uint64 switched = preview.GetPresentedRevision();
    renderer::ViewDescription oldView;
    REQUIRE(preview.TryGetPresentedView(oldView) == true);
    open(third);
    CHECK(preview.HasPresentedCatalogue() == false);
    CHECK(workspace.GetDocument().GetDraft(shader) == blue);
    waitFor(isReady);
    renderer::ViewDescription newView;
    REQUIRE(preview.TryGetPresentedView(newView) == true);
    CHECK(newView.WorldToClip != oldView.WorldToClip);
    CHECK(preview.GetPresentedRevision() > switched);
    CHECK(preview.GetImageOrigin().TargetChoice.contains(QStringLiteral("third.world.json")) == true);
    WriteBytes(project, file, QByteArrayLiteral("{"));
    waitFor([&]() { return binding.GetProblem().isEmpty() == false; });
    CHECK(preview.GetRequestedPackagePath().isEmpty() == true);
    WriteBytes(project, file, policy);
    waitFor(isReady);
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
}
#endif

#if defined(Q_OS_LINUX)
TEST_CASE("Vulkan sampled resource diagnostics locate the binding and preserve the drawable graph",
          "[editor][render-graph][sampled-resource-limit]")
{
    const QString compiler = QStringLiteral(LUDUS_EDITOR_TEST_SLANG);
    const QString validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    if (QFileInfo(compiler).isExecutable() == false || QFileInfo(validator).isExecutable() == false ||
        QFileInfo(python).isExecutable() == false)
    {
        SKIP("Pinned SPIR-V shader tools are required.");
    }
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No Vulkan adapter on this host.");
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString variants = project.filePath(QStringLiteral("graphs"));
    constexpr int32 BUILD_TIMEOUT_MILLISECONDS = 60000;
    QProcess prepare;
    prepare.start(python,
                  {QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/verify_sampled_resource_limit.py"),
                   QStringLiteral("--prepare"),
                   variants});
    REQUIRE(prepare.waitForFinished(BUILD_TIMEOUT_MILLISECONDS) == true);
    INFO(prepare.readAllStandardError().toStdString());
    REQUIRE(prepare.exitCode() == 0);
    const QString root = QStringLiteral("main.lurender.json");
    const QString shader = QStringLiteral("main_shaders/named_sampled_colors.slang");
    const QString configuration = QStringLiteral("NamedColorInputs");
    const auto read = [](const QString& path) {
        QFile file(path);
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        return file.readAll();
    };

    RendererWorkspace workspace({python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(variants).filePath(QStringLiteral("at/") + root)) == true);
    workspace.SetLivePreview(false);
    workspace.SetConfiguration(configuration);
    RenderGraphBuildSettings settings = workspace.GetBuildSettings();
    settings.ShouldOverrideTools = true;
    settings.Tools.Helper = CopyShaderHelperFixture(project);
    settings.Tools.Compiler = compiler;
    settings.Tools.Validator = validator;
    workspace.SetBuildSettings(settings);
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    REQUIRE(previewOrNull->Attach(device.Device, device.Surface) == true);
    previewOrNull->SetReferenceSize({WIDTH, HEIGHT});
    RenderGraphExtraction extraction = MakeExtraction({1, 1, 1, 1}, 1);
    extraction.View.OrthographicCamera = true;
    previewOrNull->SetExtraction(extraction);
    rhi::DeviceInfo deviceInfo;
    REQUIRE(rhi::GetDeviceInfo(device.Device, deviceInfo) == rhi::DeviceStatus::Ready);
    REQUIRE(deviceInfo.Startup.SelectedBackend == rhi::Backend::Vulkan);
    INFO(deviceInfo.Adapter.Name.GetData());
    CAPTURE(deviceInfo.Profile.Binding.MaxSampledTexturesPerStage);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    const auto build = [&]() {
        finished.clear();
        REQUIRE(workspace.BuildAndPreview() == true);
        REQUIRE((finished.count() != 0 || finished.wait(BUILD_TIMEOUT_MILLISECONDS) == true));
        INFO(workspace.GetLastResult().Message.toStdString());
    };
    const auto edit = [&](const QString& variant) {
        const QDir source(QDir(variants).filePath(variant));
        for (const QString& file : {root, shader})
        {
            const QByteArray bytes = read(source.filePath(file));
            if (bytes != workspace.GetDocument().GetDraft(file))
            {
                REQUIRE(workspace.GetDocument().SetText(file, bytes) == RenderGraphDocumentStatus::Ok);
            }
        }
    };
    const auto requireFrameAfter = [&](uint64 previous) {
        static_cast<void>(TickUntil(*previewOrNull, [&]() {
            const renderer::RenderGraphCandidateState candidate = previewOrNull->GetReport().Candidate;
            return previewOrNull->GetPresentedGeneration() > previous ||
                   candidate == renderer::RenderGraphCandidateState::Failed ||
                   candidate == renderer::RenderGraphCandidateState::RestartRequired ||
                   previewOrNull->GetLoadProblem().isEmpty() == false;
        }));
        INFO(previewOrNull->GetDisplayStatus().toStdString());
        REQUIRE(previewOrNull->GetPresentedGeneration() > previous);
    };
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    requireFrameAfter(0);
    const uint64 generation = previewOrNull->GetPresentedGeneration();
    const QImage image = previewOrNull->GetImage();
    REQUIRE(image.size() == QSize(WIDTH, HEIGHT));
    constexpr int32 FULL_CHANNEL = 255;
    CHECK(image.pixelColor(0, 0) == QColor(0, FULL_CHANNEL, FULL_CHANNEL));
    CHECK(image.pixelColor(WIDTH - 1, HEIGHT - 1) == QColor(0, 0, 0));
    const QJsonObject report = workspace.GetLastResult().Payload.value(QStringLiteral("build")).toObject();
    const QJsonArray admitted = report.value(QStringLiteral("sampled_resources")).toArray();
    REQUIRE(admitted.size() == 1);
    const QJsonObject stage = admitted.first().toObject();
    const int32 allowed = stage.value(QStringLiteral("allowed")).toInt();
    REQUIRE(allowed > 0);
    CHECK(deviceInfo.Profile.Binding.MaxSampledTexturesPerStage > static_cast<uint32>(allowed));
    const QString reflectionPath =
        QDir(report.value(QStringLiteral("package")).toString())
            .filePath(
                QStringLiteral("programs/%1/reflection.json").arg(stage.value(QStringLiteral("artifact")).toString()));
    const QJsonArray entryPoints =
        QJsonDocument::fromJson(read(reflectionPath)).object().value(QStringLiteral("entryPoints")).toArray();
    REQUIRE(entryPoints.size() == 1);
    const QJsonArray reflected = entryPoints.first().toObject().value(QStringLiteral("bindings")).toArray();
    const QJsonArray bindings = stage.value(QStringLiteral("bindings")).toArray();
    REQUIRE(bindings.size() == allowed);
    for (const QJsonValueConstRef value : bindings)
    {
        const QJsonObject binding = value.toObject();
        bool isLive = false;
        for (const QJsonValueConstRef reflectedValue : reflected)
        {
            const QJsonObject entry = reflectedValue.toObject();
            const QJsonObject slot = entry.value(QStringLiteral("binding")).toObject();
            isLive =
                isLive == true || (entry.value(QStringLiteral("name")) == binding.value(QStringLiteral("name")) &&
                                   slot.value(QStringLiteral("index")) == binding.value(QStringLiteral("binding")) &&
                                   slot.value(QStringLiteral("used")).toInt() == 1);
        }
        CHECK(isLive == true);
    }
    const auto publishedHash = [&]() {
        return QCryptographicHash::hash(read(workspace.GetRuntimePackagePath()), QCryptographicHash::Sha256).toHex();
    };
    const QByteArray published = publishedHash();
    const QByteArray atGraph = workspace.GetDocument().GetDraft(root);
    const QByteArray atShader = workspace.GetDocument().GetDraft(shader);

    edit(QStringLiteral("over"));
    build();
    REQUIRE(workspace.GetLastResult().Code == QStringLiteral("RenderGraphBuildSampledResourceLimit"));
    const QJsonObject diagnostic = workspace.GetLastResult().GetDiagnostic(0);
    const QJsonObject rejected = diagnostic.value(QStringLiteral("sampled_resources")).toObject();
    CHECK(rejected.value(QStringLiteral("actual")).toInt() == allowed + 1);
    CHECK(rejected.value(QStringLiteral("allowed")).toInt() == allowed);
    const QJsonArray rejectedBindings = rejected.value(QStringLiteral("bindings")).toArray();
    REQUIRE(rejectedBindings.size() == allowed + 1);
    for (qsizetype binding = 0; binding < bindings.size(); ++binding)
    {
        CHECK(rejectedBindings.at(binding) == bindings.at(binding));
    }
    CHECK(diagnostic.value(QStringLiteral("repair")).toString().contains(QStringLiteral("unused graph input")));
    const QList<ErrorListEntry> rows = MakeRenderGraphErrorEntries(workspace.GetLastResult());
    REQUIRE(rows.size() == allowed + 2);
    CHECK(rows.last().Description.contains(QStringLiteral("shade.diffraction")));
    CHECK(rows.last().Description.contains(QStringLiteral("black fallback")));
    REQUIRE(workspace.ActivateDiagnostic(rows.last().SourceIndex) == true);
    CHECK(workspace.GetSelection() == root + QStringLiteral("#") + configuration + QStringLiteral("/shade"));
    CHECK(workspace.GetCanvas().GetDiagnostics().GetErrorCount() == 1);
    CHECK(publishedHash() == published);
    CHECK(previewOrNull->GetPresentedGeneration() == generation);
    CHECK(previewOrNull->GetImage() == image);

    REQUIRE(workspace.GetDocument().SetText(root, atGraph) == RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.GetDocument().SetText(shader, atShader) == RenderGraphDocumentStatus::Ok);
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    CHECK(workspace.GetCanvas().GetDiagnostics().GetErrorCount() == 0);
    CHECK(publishedHash() == published);
    requireFrameAfter(generation);
    const uint64 repairedGeneration = previewOrNull->GetPresentedGeneration();
    CHECK(previewOrNull->GetImage() == image);
    edit(QStringLiteral("repeat"));
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    const QJsonArray repeated = workspace.GetLastResult()
                                    .Payload.value(QStringLiteral("build"))
                                    .toObject()
                                    .value(QStringLiteral("sampled_resources"))
                                    .toArray();
    REQUIRE(repeated.size() == 1);
    CHECK(repeated.first().toObject().value(QStringLiteral("bindings")).toArray() == bindings);
    requireFrameAfter(repairedGeneration);
    CHECK(previewOrNull->GetImage() == image);
}

TEST_CASE("Vulkan reflected texture conflicts identify the forwarded consumer and retain its drawable",
          "[editor][render-graph][resource-contract]")
{
    const QString compiler = QStringLiteral(LUDUS_EDITOR_TEST_SLANG);
    const QString validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    if (QFileInfo(compiler).isExecutable() == false || QFileInfo(validator).isExecutable() == false ||
        QFileInfo(python).isExecutable() == false)
    {
        SKIP("Pinned SPIR-V shader tools are required.");
    }
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:compute-storage] No Vulkan adapter on this host.");
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString source = project.filePath(QStringLiteral("graphs"));
    constexpr int32 BUILD_TIMEOUT_MILLISECONDS = 60000;
    QProcess prepare;
    prepare.start(python,
                  {QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/verify_resource_contract.py"),
                   QStringLiteral("--prepare"),
                   source});
    REQUIRE(prepare.waitForFinished(BUILD_TIMEOUT_MILLISECONDS) == true);
    INFO(prepare.readAllStandardError().toStdString());
    REQUIRE(prepare.exitCode() == 0);

    QWidget propertiesWindow;
    QWidget evidenceWindow;
    RendererWorkspace workspace({python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    const QString graph = QStringLiteral("main.lurender.json");
    REQUIRE(workspace.OpenGraph(QDir(source).filePath(graph)) == true);
    workspace.SetLivePreview(false);
    workspace.SetConfiguration(QStringLiteral("NamedColorInputs"));
    QWidget* inspectorOrNull = workspace.TakeInspectorPanel(&propertiesWindow);
    REQUIRE(inspectorOrNull != nullptr);
    inspectorOrNull->hide();
    const QString evidencePath = qEnvironmentVariable("LUDUS_RESOURCE_CONTRACT_EVIDENCE");
    if (evidencePath.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(evidencePath) == true);
        QHBoxLayout* layout = new QHBoxLayout(&evidenceWindow);
        layout->addWidget(&workspace, 2);
        layout->addWidget(workspace.TakePreviewPanel(&evidenceWindow), 1);
        evidenceWindow.resize(1440, 900);
        evidenceWindow.show();
        workspace.GetCanvas().ResetZoom();
    }
    const auto capture = [&](const QString& name) {
        if (evidencePath.isEmpty() == false)
        {
            QCoreApplication::processEvents();
            const QImage screenshot = evidenceWindow.grab().toImage();
            REQUIRE(screenshot.save(QDir(evidencePath).filePath(name + QStringLiteral(".png"))) == true);
            const QImage grayscale = screenshot.convertToFormat(QImage::Format_Grayscale8);
            REQUIRE(grayscale.save(QDir(evidencePath).filePath(name + QStringLiteral("-grayscale.png"))) == true);
        }
    };
    RenderGraphBuildSettings settings = workspace.GetBuildSettings();
    settings.ShouldOverrideTools = true;
    settings.WorkerSocket.clear();
    settings.Tools.Helper = CopyShaderHelperFixture(project);
    settings.Tools.Compiler = compiler;
    settings.Tools.Validator = validator;
    workspace.SetBuildSettings(settings);

    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    REQUIRE(previewOrNull->Attach(device.Device, device.Surface) == true);
    previewOrNull->SetReferenceSize({WIDTH, HEIGHT});
    RenderGraphExtraction extraction = MakeExtraction({1, 1, 1, 1}, 1);
    extraction.View.OrthographicCamera = true;
    previewOrNull->SetExtraction(extraction);
    rhi::DeviceInfo deviceInfo;
    REQUIRE(rhi::GetDeviceInfo(device.Device, deviceInfo) == rhi::DeviceStatus::Ready);
    REQUIRE(deviceInfo.Startup.SelectedBackend == rhi::Backend::Vulkan);
    INFO(deviceInfo.Adapter.Name.GetData());
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    const auto build = [&]() {
        finished.clear();
        REQUIRE(workspace.BuildAndPreview() == true);
        REQUIRE((finished.count() != 0 || finished.wait(BUILD_TIMEOUT_MILLISECONDS) == true));
        INFO(workspace.GetLastResult().Message.toStdString());
    };
    const auto requireFrameAfter = [&](uint64 previous) {
        static_cast<void>(TickUntil(*previewOrNull, [&]() {
            return previewOrNull->GetPresentedGeneration() > previous ||
                   previewOrNull->GetLoadProblem().isEmpty() == false;
        }));
        INFO(previewOrNull->GetDisplayStatus().toStdString());
        REQUIRE(previewOrNull->GetPresentedGeneration() > previous);
        return previewOrNull->GetPresentedGeneration();
    };
    const auto readPackage = [&]() {
        QFile file(workspace.GetRuntimePackagePath());
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        return file.readAll();
    };

    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    uint64 generation = requireFrameAfter(0);
    const QImage accepted = previewOrNull->GetImage();
    constexpr int32 FULL_CHANNEL = 255;
    REQUIRE(accepted.size() == QSize(WIDTH, HEIGHT));
    CHECK(accepted.pixelColor(0, 0) == QColor(0, FULL_CHANNEL, FULL_CHANNEL));
    CHECK(accepted.pixelColor(WIDTH - 1, HEIGHT - 1) == QColor(0, 0, 0));
    QByteArray retainedPackage = readPackage();
    capture(QStringLiteral("accepted"));
    const QString shader = QStringLiteral("main_shaders/resource_contract.slang");
    const QString control = QStringLiteral("main_shaders/resource_contract_control.slang");
    const QByteArray acceptedShader = workspace.GetDocument().GetDraft(shader);
    const QByteArray acceptedControl = workspace.GetDocument().GetDraft(control);
    const QByteArray expectedDeclaration("#define Weights GraphColorInput");
    const QByteArray adjacentDeclaration("#define Mask GraphSampledTexture1");
    const QByteArray kindConflict("[[vk::binding(12, 0)]] Texture2D<float> Weights;");
    const QByteArray accessConflict("[[vk::binding(12, 0)]] [format(\"rgba8\")] RWTexture2D<float4> Weights;");
    REQUIRE(acceptedShader.count(expectedDeclaration) == 1);
    enum class Conflict
    {
        Kind,
        ReorderedKind,
        Access,
    };
    for (const Conflict conflict : {Conflict::Kind, Conflict::ReorderedKind, Conflict::Access})
    {
        const bool isReordered = conflict == Conflict::ReorderedKind;
        const QByteArray& conflictingDeclaration = conflict == Conflict::Access ? accessConflict : kindConflict;
        QByteArray broken = acceptedShader;
        broken.replace(expectedDeclaration, conflictingDeclaration);
        if (isReordered == true)
        {
            broken.replace(conflictingDeclaration + '\n' + adjacentDeclaration,
                           adjacentDeclaration + '\n' + conflictingDeclaration);
        }
        REQUIRE(workspace.GetDocument().SetText(shader, broken) == RenderGraphDocumentStatus::Ok);
        build();
        const RenderGraphJobResult& result = workspace.GetLastResult();
        REQUIRE(result.Code == QStringLiteral("RenderGraphBuildResourceContract"));
        REQUIRE(result.GetDiagnosticCount() == 1);
        const QJsonObject issue = result.GetDiagnostic(0);
        const QJsonObject contract = issue.value(QStringLiteral("resource_contract")).toObject();
        CHECK(contract.value(QStringLiteral("root_configuration")).toString() == QStringLiteral("NamedColorInputs"));
        CHECK(contract.value(QStringLiteral("pass")).toString() == QStringLiteral("Main/shade"));
        CHECK(contract.value(QStringLiteral("binding")).toInt() == 12);
        CHECK(contract.value(QStringLiteral("resource")).toString() == QStringLiteral("Main/weights"));
        CHECK(issue.value(QStringLiteral("expected")).toString().contains(QStringLiteral("Texture2D (read")));
        const QString actual = conflict == Conflict::Access ? QStringLiteral("Texture2D (readWrite")
                                                            : QStringLiteral("TextureDepth2D (read");
        CHECK(issue.value(QStringLiteral("actual")).toString().contains(actual));
        CHECK(issue.value(QStringLiteral("repair")).toString().contains(QStringLiteral("GraphColorInput")));
        REQUIRE(workspace.ActivateDiagnostic(0) == true);
        CHECK(workspace.GetSelection() == graph + QStringLiteral("#NamedColorInputs/shade"));
        CHECK(workspace.GetStatusText().contains(
            QStringLiteral("Draft revision %1 rejected").arg(result.Request.DraftRevision)));
        CHECK(workspace.GetStatusText().contains(QStringLiteral("Showing generation %1").arg(generation)));
        CHECK(workspace.GetViewportRenderRecovery().Message ==
              QStringLiteral("Draft revision %1 rejected. Showing retained generation %2.")
                  .arg(result.Request.DraftRevision)
                  .arg(generation));
        if (evidencePath.isEmpty() == false && conflict != Conflict::ReorderedKind)
        {
            const QString name = conflict == Conflict::Kind ? QStringLiteral("rejected") : QStringLiteral("access");
            capture(name);
            const RenderGraphViewState normal = workspace.GetCanvas().CaptureViewState();
            RenderGraphViewState smaller = normal;
            smaller.Zoom = 0.4;
            REQUIRE(workspace.GetCanvas().RestoreViewState(smaller) == true);
            capture(name + QStringLiteral("-small"));
            REQUIRE(workspace.GetCanvas().RestoreViewState(normal) == true);
        }
        const QJsonArray sites = issue.value(QStringLiteral("sites")).toArray();
        REQUIRE(sites.size() == 4);
        REQUIRE(workspace.ActivateDiagnosticSite(result.Request.Request, 0, static_cast<int32>(sites.size() - 1)) ==
                true);
        CHECK(workspace.GetSourceFile() == shader);
        CHECK(workspace.GetSourceLine() == (isReordered == true ? 2 : 1));
        CHECK(inspectorOrNull->isVisible() == false);
        CHECK(readPackage() == retainedPackage);
        CHECK(previewOrNull->GetPresentedGeneration() == generation);
        CHECK(previewOrNull->GetImage() == accepted);

        broken.replace(conflictingDeclaration, expectedDeclaration);
        QPlainTextEdit* sourceEditor = workspace.findChild<QPlainTextEdit*>(QStringLiteral("renderGraphSource"));
        REQUIRE(sourceEditor != nullptr);
        sourceEditor->setPlainText(QString::fromUtf8(broken));
        REQUIRE(workspace.GetDocument().GetDraft(shader) == broken);
        build();
        CHECK(sourceEditor->toPlainText() == QString::fromUtf8(broken));
        REQUIRE(workspace.GetLastResult().IsSuccessful == true);
        generation = requireFrameAfter(generation);
        retainedPackage = readPackage();
        CHECK(previewOrNull->GetImage() == accepted);
        CHECK(workspace.GetCanvas().GetDiagnostics().GetErrorCount() == 0);
        CHECK(workspace.GetDocument().GetDraft(control) == acceptedControl);
    }

    capture(QStringLiteral("repaired"));
    workspace.SetConfiguration(QStringLiteral("Control"));
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    generation = requireFrameAfter(generation);
    CHECK(previewOrNull->GetImage() == accepted);
    workspace.SetConfiguration(QStringLiteral("NamedColorInputs"));
    const QString producer = QStringLiteral("main_shaders/named_sampled_colors.slang");
    QByteArray changed = workspace.GetDocument().GetDraft(producer);
    const QByteArray color("resources.Weights[launch.PositionPixel] = float4(1, 0, 0, 1)");
    REQUIRE(changed.count(color) == 1);
    changed.replace(color, "resources.Weights[launch.PositionPixel] = float4(0, 0, 0, 1)");
    REQUIRE(workspace.GetDocument().SetText(producer, changed) == RenderGraphDocumentStatus::Ok);
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    generation = requireFrameAfter(generation);
    CHECK(previewOrNull->GetImage().pixelColor(0, 0) == QColor(0, 0, FULL_CHANNEL));
    workspace.SetConfiguration(QStringLiteral("Control"));
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    static_cast<void>(requireFrameAfter(generation));
    CHECK(previewOrNull->GetImage() == accepted);
}
#endif

TEST_CASE("Cold project shader timeout keeps the default rendering the current World",
          "[editor][render-graph][world-graph][fallback]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 60000;
    const QString compiler = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    if (QFileInfo(compiler).isExecutable() == false || QFileInfo(python).isExecutable() == false)
    {
        SKIP("pinned shader tools are required for the project recovery test");
    }
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const ToolingPaths tooling{python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    {
        RendererWorkspace seed(tooling);
        seed.SetProject(project.path(), 1);
        REQUIRE(seed.CustomizeBuiltIn() == true);
    }
    const QString helper = CopyShaderHelperFixture(project);
    const QString helperScript = QDir(helper).filePath(QStringLiteral("compile_shader.py"));
    QFile originalScript(helperScript);
    REQUIRE(originalScript.open(QIODevice::ReadOnly) == true);
    const QByteArray script = originalScript.readAll();
    originalScript.close();
    const auto writeHelper = [&](const QByteArray& bytes) {
        QSaveFile output(helperScript);
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        REQUIRE(output.write(bytes) == bytes.size());
        REQUIRE(output.commit() == true);
    };
    // Exercise the real job/error mapping without waiting for the worker's 120-second deadline.
    writeHelper(
        QByteArrayLiteral("import sys\nprint('Ludus shader build: timed out', file=sys.stderr)\nsys.exit(1)\n"));
    RendererWorkspace workspace(tooling);
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.resize(800, 600);
    viewport.show();
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.IsBuiltIn() == false);
    workspace.SetBuildTools(helper, compiler);
    // SPIR-V profiles require the validator; without it the build stops at
    // RenderGraphBuildTools before the shader timeout this case exercises.
    const QString validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
    if (QFileInfo(validator).isExecutable() == true)
    {
        RenderGraphBuildSettings settings = workspace.GetBuildSettings();
        settings.Tools.Validator = validator;
        workspace.SetBuildSettings(settings);
    }
    workspace.EnableWorldRendering();
    QSignalSpy failed(&source, &RenderPreview::Failed);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        INFO(workspace.GetStatusText().toStdString());
        INFO(workspace.GetPreviewOrNull()->GetStatus().toStdString());
        return isReady();
    };
    REQUIRE(workspace.BuildAndPreview() == true);
    REQUIRE(waitFor([&]() {
                return workspace.GetLastResult().Request.Request != 0 && workspace.IsJobActive() == false;
            }) == true);
    REQUIRE(workspace.GetLastResult().IsSuccessful == false);
    CHECK(workspace.GetLastResult().Code == QStringLiteral("RenderGraphBuildShader"));
    CHECK(workspace.GetRenderProblem().contains(QStringLiteral("timed out")) == true);
    CHECK(workspace.GetScenePreparationProblem().isEmpty() == true);
    REQUIRE(source.SetScene(MakeScene({1, 0, 0, 1})) == true);
    REQUIRE(source.Start() == true);
    WorldGraphView* graphViewOrNull = viewport.findChild<WorldGraphView*>();
    REQUIRE(graphViewOrNull != nullptr);
    QLabel* statusOrNull = viewport.findChild<QLabel*>(QStringLiteral("worldGraphStatus"));
    REQUIRE(statusOrNull != nullptr);
    QPushButton* detailsOrNull = viewport.findChild<QPushButton*>(QStringLiteral("viewportRenderRecoveryDetails"));
    REQUIRE(detailsOrNull != nullptr);
    REQUIRE(detailsOrNull->isVisible() == true);
    CHECK(statusOrNull->text().contains(QStringLiteral("Show in Error List")) == false);
    CHECK(graphViewOrNull->HasProblemChip() == false);
    detailsOrNull->click();
    QDialog* diagnosticsOrNull = viewport.findChild<QDialog*>(QStringLiteral("viewportRenderDiagnosticsDialog"));
    REQUIRE(diagnosticsOrNull != nullptr);
    const QPlainTextEdit* technicalOrNull = diagnosticsOrNull->findChild<QPlainTextEdit*>();
    REQUIRE(technicalOrNull != nullptr);
    CHECK(technicalOrNull->isHidden() == true);
    QPushButton* copyOrNull =
        diagnosticsOrNull->findChild<QPushButton*>(QStringLiteral("viewportCopyRenderDiagnostics"));
    REQUIRE(copyOrNull != nullptr);
    copyOrNull->click();
    CHECK(QApplication::clipboard()->text().contains(QStringLiteral("timed out")) == true);
    CHECK(QApplication::clipboard()->text().contains(QStringLiteral("Configuration:")) == true);
    diagnosticsOrNull->close();
    REQUIRE(waitFor([&]() { return graphViewOrNull->GetImage().isNull() == false; }) == true);
    CHECK(workspace.IsUsingDefaultRenderer() == true);
    CHECK(source.FrameAvailable() == true);
    CHECK(failed.isEmpty() == true);
    const QImage initial = graphViewOrNull->GetImage();
    const uint64 generation = workspace.GetPreviewOrNull()->GetPresentedGeneration();
    const uint64 revision = workspace.GetPreviewOrNull()->GetPresentedRevision();
    RenderScene changed = MakeScene({0, 1, 0, 1});
    changed.Identity = QByteArrayLiteral("changed-world-during-shader-failure");
    REQUIRE(source.SetScene(changed) == true);
    REQUIRE(waitFor([&]() {
                return workspace.GetPreviewOrNull()->GetPresentedRevision() > revision &&
                       graphViewOrNull->GetImage() != initial;
            }) == true);
    CHECK(workspace.GetPreviewOrNull()->GetPresentedGeneration() == generation);
    const uint64 beforeNavigation = workspace.GetPreviewOrNull()->GetPresentedRevision();
    source.Orbit(20, 10);
    REQUIRE(waitFor([&]() { return workspace.GetPreviewOrNull()->GetPresentedRevision() > beforeNavigation; }) == true);
    source.Stop();
    QCoreApplication::processEvents();
    REQUIRE(source.Start() == true);
    REQUIRE(waitFor([&]() { return source.FrameAvailable() == true; }) == true);
    CHECK(workspace.GetRenderProblem().contains(QStringLiteral("timed out")) == true);
    CHECK(failed.isEmpty() == true);
    writeHelper(script);
    REQUIRE(workspace.BuildAndPreview() == true);
    REQUIRE(waitFor([&]() { return workspace.GetPreviewOrNull()->GetPresentedGeneration() > generation; }) == true);
    CHECK(workspace.IsUsingDefaultRenderer() == false);
    CHECK(workspace.GetRenderProblem().isEmpty() == true);
    CHECK(workspace.GetScenePreparationProblem().isEmpty() == true);
    CHECK(failed.isEmpty() == true);
#if defined(Q_OS_MACOS)
    // Metal keeps the failed session bound after a command-buffer error. A later
    // successful shader build must reach a new device without a manual restart.
    workspace.SetLivePreview(false);
    const uint64 failedDeviceSerial = source.GetDeviceSerial();
    const uint64 previousBuild = workspace.GetLastResult().Request.Request;
    const QImage previousFrame = graphViewOrNull->GetImage();
    rhi::DeviceInfo deviceInformation;
    REQUIRE(rhi::GetDeviceInfo(source.GetDevice(), deviceInformation) == rhi::DeviceStatus::Ready);
    rhi::internal::FaultRasterSession();
    REQUIRE(rhi::GetDeviceInfo(source.GetDevice(), deviceInformation) == rhi::DeviceStatus::Failed);
    REQUIRE(workspace.BuildAndPreview() == true);
    CHECK(graphViewOrNull->GetImage() == previousFrame);
    REQUIRE(waitFor([&]() {
                return workspace.GetLastResult().Request.Request > previousBuild && workspace.IsJobActive() == false;
            }) == true);
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    REQUIRE(source.GetDeviceSerial() != failedDeviceSerial);
    REQUIRE(waitFor([&]() {
                return source.FrameAvailable() == true &&
                       workspace.GetPreviewOrNull()->GetActivePackagePath() == workspace.GetRuntimePackagePath();
            }) == true);
    CHECK(workspace.GetRenderProblem().isEmpty() == true);
#endif
    source.Stop();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

namespace
{
/// A renderer workspace drawing the engine's default graph for a delegating preview, serviced by the test.
struct DelegatedPreviewFixture final
{
    QTemporaryDir Project;
    RendererWorkspace Workspace{ToolingPaths{}};
    RenderPreview Source;
    bool IsAdmitted = false;

    DelegatedPreviewFixture()
    {
        rhi::Shutdown();
        QObject::connect(&Source, &RenderPreview::DeviceRequested, &Source, [this]() {
            IsAdmitted = Source.AdmitOffscreenDevice();
        });
        Source.UseProjectGraph();
        Source.Resize(WIDTH, HEIGHT);
        Workspace.SetPreviewSource(&Source);
        Workspace.SetProject(Project.path(), 1);
        Workspace.EnableWorldRendering();
    }

    ~DelegatedPreviewFixture()
    {
        Source.Stop();
        Workspace.SetPreviewSource(nullptr);
        rhi::Shutdown();
    }

    DelegatedPreviewFixture(const DelegatedPreviewFixture&) = delete;
    DelegatedPreviewFixture& operator=(const DelegatedPreviewFixture&) = delete;

    template <typename Predicate>
    [[nodiscard]] bool WaitFor(const Predicate& isReady)
    {
        const WaitBudget budget;
        while (isReady() == false && budget.HasTime() == true)
        {
            QTest::qWait(1);
            Workspace.ServicePreview();
        }
        return isReady();
    }

    /// Service without returning to the event loop until the graph submits another frame. Only a later
    /// service observes its completion.
    [[nodiscard]] bool SubmitFrame()
    {
        const uint64 next = Source.GetNextProfileFrameId();
        const WaitBudget budget;
        while (Source.GetNextProfileFrameId() == next && budget.HasTime() == true)
        {
            Workspace.ServicePreview();
        }
        return Source.GetNextProfileFrameId() != next;
    }
};
} // namespace

TEST_CASE("A delegated graph frame completes only the World request it extracted",
          "[editor][render-graph][world-graph][gpu]")
{
    DelegatedPreviewFixture fixture;
    RenderPreview& source = fixture.Source;
    const RenderScene first = MakeScene({1, 0, 0, 1});
    REQUIRE(source.SetScene(first) == true);
    const bool hasStarted = source.Start();
    if (fixture.IsAdmitted == false)
    {
        SKIP("[capability-unavailable:portable-raster] No headless Vulkan device; install lavapipe");
    }
    REQUIRE(hasStarted == true);
    REQUIRE(fixture.WaitFor([&source]() { return source.HasCurrentSceneFrame(); }) == true);
    RenderScene second = MakeScene({0, 1, 0, 1});
    second.Identity = QByteArrayLiteral("second-world");
    REQUIRE(source.SetScene(second) == true);
    // The second World's frame is now in flight.
    REQUIRE(fixture.SubmitFrame() == true);
    const uint64 submittedRevision = source.GetWorldRevision();
    REQUIRE(source.HasCurrentSceneFrame() == false);
    RenderGraphPreview& graph = *fixture.Workspace.GetPreviewOrNull();
    const uint64 firstRevision = graph.GetPresentedRevision();
    QSignalSpy presented(&graph, &RenderGraphPreview::FramePresented);
    QSignalSpy frames(&source, &RenderPreview::FrameReady);

    SECTION("a World reopened with the same identity waits for its own frame")
    {
        REQUIRE(source.SetScene(first) == true);
        REQUIRE(source.SetScene(second) == true);
        REQUIRE(source.GetWorldRevision() != submittedRevision);
        uint64 overtakenRevision = 0;
        QObject::connect(&graph, &RenderGraphPreview::FramePresented, &source, [&]() {
            if (frames.isEmpty() == true)
            {
                overtakenRevision = graph.GetPresentedRevision();
            }
        });
        REQUIRE(fixture.WaitFor([&frames]() { return frames.isEmpty() == false; }) == true);
        // The late frame was presented, and did not complete the reopened World.
        CHECK(overtakenRevision > firstRevision);
        CHECK(graph.GetPresentedRevision() > overtakenRevision);
        CHECK(source.HasCurrentSceneFrame() == true);
    }
    SECTION("an empty World, which extracts nothing, is not completed by the frame before it")
    {
        RenderScene empty;
        empty.Identity = QByteArrayLiteral("empty-world");
        REQUIRE(empty.ShouldUseEmptyWorldView() == true);
        REQUIRE(source.SetScene(empty) == true);
        REQUIRE(fixture.WaitFor([&presented]() { return presented.isEmpty() == false; }) == true);
        CHECK(frames.isEmpty() == true);
        CHECK(source.HasCurrentSceneFrame() == false);
    }
}

TEST_CASE("A World extraction failure belongs to the World that failed", "[editor][render-graph][world-graph][gpu]")
{
    DelegatedPreviewFixture fixture;
    RenderPreview& source = fixture.Source;
    const RenderScene accepted = MakeCookedScene();
    REQUIRE(source.SetScene(accepted) == true);
    const bool hasStarted = source.Start();
    if (fixture.IsAdmitted == false)
    {
        SKIP("[capability-unavailable:portable-raster] No headless Vulkan device; install lavapipe");
    }
    REQUIRE(hasStarted == true);
    REQUIRE(fixture.WaitFor([&source]() { return source.HasCurrentSceneFrame(); }) == true);
    RendererWorkspace& workspace = fixture.Workspace;
    QSignalSpy problems(&workspace, &RendererWorkspace::RenderProblemChanged);
    // Extraction refuses a mesh table that differs from the cooked definition.
    RenderScene firstRejected = accepted;
    firstRejected.Meshes.append(firstRejected.Meshes.first());
    firstRejected.Identity = QByteArrayLiteral("first-rejected");
    REQUIRE(source.SetScene(firstRejected) == true);
    workspace.ServicePreview();
    const QString problem = workspace.GetScenePreparationProblem();
    REQUIRE(problem.isEmpty() == false);
    REQUIRE(problems.isEmpty() == false);

    // Delivered late, that failure must not reject the World requested since.
    RenderScene secondRejected = firstRejected;
    secondRejected.Identity = QByteArrayLiteral("second-rejected");
    REQUIRE(source.SetScene(secondRejected) == true);
    CHECK(workspace.GetScenePreparationProblem().isEmpty() == true);
    // Its own failure has the same text and is still announced, or its operation would wait forever.
    problems.clear();
    workspace.ServicePreview();
    CHECK(workspace.GetScenePreparationProblem() == problem);
    CHECK(problems.size() == 1);

    REQUIRE(source.SetScene(accepted) == true);
    CHECK(workspace.GetScenePreparationProblem().isEmpty() == true);
    REQUIRE(fixture.WaitFor([&source]() { return source.HasCurrentSceneFrame(); }) == true);
    CHECK(workspace.GetRenderProblem().isEmpty() == true);
}

TEST_CASE("Force raster starts a World with a decoded runtime after a project shader build fails",
          "[editor][render-graph][world-graph][fallback]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 60000;
    const QString compiler = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    if (QFileInfo(compiler).isExecutable() == false || QFileInfo(python).isExecutable() == false)
    {
        SKIP("pinned shader tools are required for the project recovery test");
    }
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const ToolingPaths tooling{python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RendererWorkspace workspace(tooling);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.CustomizeBuiltIn() == true);
    workspace.EnableWorldRendering();
    workspace.SetLivePreview(false);
    const QString helper = CopyShaderHelperFixture(project);
    QSaveFile shaderCompiler(QDir(helper).filePath(QStringLiteral("compile_shader.py")));
    const QByteArray diagnostic =
        QByteArrayLiteral("import sys\nprint('Ludus shader build: invalid replacement shader', file=sys.stderr)\n"
                          "sys.exit(1)\n");
    REQUIRE(shaderCompiler.open(QIODevice::WriteOnly) == true);
    REQUIRE(shaderCompiler.write(diagnostic) == diagnostic.size());
    REQUIRE(shaderCompiler.commit() == true);
    workspace.SetBuildTools(helper, compiler);
    const QString validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
    if (QFileInfo(validator).isExecutable() == true)
    {
        RenderGraphBuildSettings settings = workspace.GetBuildSettings();
        settings.Tools.Validator = validator;
        workspace.SetBuildSettings(settings);
    }
    // A previously cooked package is valid even though recompiling the current shader will fail.
    const QString projectRuntime = workspace.GetRuntimePackagePath();
    REQUIRE(projectRuntime.isEmpty() == false);
    REQUIRE(QDir().mkpath(QFileInfo(projectRuntime).absolutePath()) == true);
    REQUIRE(QFile::copy(GetDefaultRenderGraphRuntime(), projectRuntime) == true);
    REQUIRE(workspace.PreviewRuntime() == true);
    REQUIRE(workspace.GetPreviewOrNull()->IsAttached() == false);
    REQUIRE(workspace.GetPreviewOrNull()->GetTargetSize().isEmpty() == false);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.BuildAndPreview() == true);
    const bool hasFinished = finished.count() != 0 || finished.wait(TIMEOUT_MILLISECONDS) == true;
    REQUIRE(hasFinished == true);
    REQUIRE(workspace.GetLastResult().IsSuccessful == false);
    CHECK(workspace.GetLastResult().Code == QStringLiteral("RenderGraphBuildShader"));
    CHECK(workspace.GetScenePreparationProblem().isEmpty() == true);
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.resize(800, 600);
    viewport.show();
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    QSignalSpy failed(&source, &RenderPreview::Failed);
    QPushButton* rasterOrNull = viewport.findChild<QPushButton*>(QStringLiteral("viewportRenderRecoveryRaster"));
    REQUIRE(rasterOrNull != nullptr);
    REQUIRE(rasterOrNull->isVisible() == true);
    rasterOrNull->click();
    CHECK(source.ShouldForceRaster() == true);
    REQUIRE(source.SetScene(MakeScene({0, 0, 1, 1})) == true);
    REQUIRE(source.Start() == true);
    QElapsedTimer timer;
    timer.start();
    while (source.FrameAvailable() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(1);
        workspace.ServicePreview();
    }
    INFO(source.Status().toStdString());
    INFO(workspace.GetPreviewOrNull()->GetDisplayStatus().toStdString());
    REQUIRE(source.FrameAvailable() == true);
    CHECK(workspace.GetPreviewOrNull()->GetActivePackagePath() == GetDefaultRenderGraphRuntime());
    CHECK(workspace.GetRenderProblem().contains(QStringLiteral("invalid replacement shader")) == true);
    CHECK(failed.isEmpty() == true);
    const uint64 oldDevice = source.GetDeviceSerial();
    REQUIRE(workspace.RestoreViewportPreview(true) == true);
    CHECK(source.GetDeviceSerial() > oldDevice);
    CHECK(source.ShouldForceRaster() == true);
    timer.restart();
    while (source.FrameAvailable() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(1);
        workspace.ServicePreview();
    }
    REQUIRE(source.FrameAvailable() == true);
    CHECK(workspace.GetPreviewOrNull()->GetActivePackagePath() == GetDefaultRenderGraphRuntime());
    source.Stop();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("Graph viewport Stats toggle is visible and persists with navigation",
          "[editor][render-graph][graph-statistics]")
{
    constexpr int32 STATISTICS_VIEWPORT_WIDTH = 1200;
    constexpr int32 STATISTICS_VIEWPORT_HEIGHT = 600;
    // The overlay starts as a chip; this test walks the open grid first.
    SetViewportStatisticsOverlayCollapsed(false);
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    QToolButton* statistics = viewport.findChild<QToolButton*>(QStringLiteral("viewportStatistics"));
    QLabel* overlay = viewport.findChild<QLabel*>(QStringLiteral("worldGraphStatisticsOverlay"));
    REQUIRE(statistics != nullptr);
    REQUIRE(overlay != nullptr);
    // The controls live in a toolbar, which only reveals its widgets once it is laid out.
    viewport.resize(STATISTICS_VIEWPORT_WIDTH, STATISTICS_VIEWPORT_HEIGHT);
    viewport.show();
    QApplication::processEvents();
    CHECK(statistics->isVisible() == true);
    CHECK(overlay->isHidden() == true);
    statistics->click();
    CHECK(source.IsStatisticsVisible() == true);
    CHECK(overlay->isHidden() == false);
    CHECK(overlay->testAttribute(Qt::WA_TransparentForMouseEvents) == false);
    CHECK(viewport.GetStatisticsText().contains(QStringLiteral("Updates:")) == true);
    // Output readback has a row only once a readback has been measured.
    CHECK(viewport.GetStatisticsText().contains(QStringLiteral("Editor CPU per frame:")) == true);
    const QString expanded = overlay->text();
    CHECK(expanded.startsWith(QStringLiteral("▾ Stats")) == true);
    QTest::mouseClick(overlay, Qt::LeftButton);
    CHECK(overlay->text().startsWith(QStringLiteral("▸ ")) == true);
    CHECK(overlay->text().size() < expanded.size());
    // The clipboard and status queries still return the full timing text.
    CHECK(viewport.GetStatisticsText().contains(QStringLiteral("Editor CPU per frame:")) == true);
    QTest::mouseClick(overlay, Qt::LeftButton);
    CHECK(overlay->text() == expanded);
    const QJsonObject navigation = source.Navigation();
    statistics->click();
    CHECK(overlay->isHidden() == true);
    CHECK(viewport.GetStatisticsText().isEmpty() == true);
    source.RestoreNavigation(navigation);
    CHECK(statistics->isChecked() == true);
    CHECK(overlay->isHidden() == false);
    workspace.SetPreviewSource(nullptr);
}

#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
TEST_CASE("ReSTIR DI reports a rejected provider at the project binding and keeps the preview",
          "[editor][render-graph][world-graph][restir-proposal-preview]")
{
    DeviceFixture device({}, true);
    rhi::RayCapabilities capabilities;
    if (device.IsAvailable == false ||
        rhi::GetRayCapabilities(device.Device, capabilities) == rhi::RasterStatus::Unsupported)
    {
        SKIP("[capability-unavailable:inline-ray-queries] ReSTIR DI requires native ray queries");
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    constexpr int32 BUILD_TIMEOUT_MILLISECONDS = 120000;
    REQUIRE(workspace.CreateGraph(QStringLiteral("Proposal"), QStringLiteral("restir-di")) == true);
    REQUIRE((finished.isEmpty() == false || finished.wait(BUILD_TIMEOUT_MILLISECONDS) == true));
    INFO(workspace.GetStatusText().toStdString());
    RenderGraphBuildSettings settings = workspace.GetBuildSettings();
    settings.ShouldOverrideTools = true;
    settings.WorkerSocket.clear();
    settings.Tools.Helper = CopyShaderHelperFixture(project);
    settings.Tools.Compiler = QStringLiteral(LUDUS_EDITOR_TEST_SLANG);
#    if defined(Q_OS_MACOS)
    settings.Tools.SpirvCross = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_CROSS);
#    else
    settings.Tools.Validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
#    endif
    workspace.SetBuildSettings(settings);
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    REQUIRE(previewOrNull->Attach(device.Device, device.Surface) == true);
    previewOrNull->SetReferenceSize({WIDTH, HEIGHT});
    RenderGraphExtraction extraction = MakeExtraction({1, 1, 1, 1}, 1);
    extraction.View.OrthographicCamera = true;
    previewOrNull->SetExtraction(extraction);
    const auto build = [&]() {
        finished.clear();
        REQUIRE(workspace.BuildAndPreview() == true);
        REQUIRE((finished.count() != 0 || finished.wait(BUILD_TIMEOUT_MILLISECONDS) == true));
    };
    const QString binding = QStringLiteral("main_shaders/initial_candidate_proposal.luslh");
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray accepted = document.GetDraft(binding);
    REQUIRE(accepted.contains("StandardEmitterProposal") == true);
    build();
    INFO(workspace.GetLastResult().Message.toStdString());
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    const bool hasPresented = TickUntil(*previewOrNull, [&]() { return previewOrNull->GetPresentedGeneration() != 0; });
    INFO(previewOrNull->GetStatus().toStdString());
    REQUIRE(hasPresented == true);
    const uint64 generation = previewOrNull->GetPresentedGeneration();
    const QImage image = previewOrNull->GetImage();
    REQUIRE(image.isNull() == false);
    QByteArray incompatible = accepted;
    incompatible.replace("StandardEmitterProposal", "InitialEmitterSelection");
    REQUIRE(document.SetText(binding, incompatible) == RenderGraphDocumentStatus::Ok);
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == false);
    REQUIRE(workspace.ActivateDiagnostic(0) == true);
    CHECK(workspace.GetSourceFile() == binding);
    CHECK(workspace.GetSourceLine() > 0);
    CHECK(previewOrNull->GetPresentedGeneration() == generation);
    CHECK(previewOrNull->GetImage() == image);
    REQUIRE(document.SetText(binding, accepted) == RenderGraphDocumentStatus::Ok);
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    // A successful build retains its informational summary in the Error List.
    CHECK(workspace.GetLastResult().Diagnostics.isEmpty() == true);
    CHECK(workspace.GetLastResult().GetDiagnostic(0).isEmpty() == true);
    CHECK(TickUntil(*previewOrNull, [&]() { return previewOrNull->GetPresentedGeneration() > generation; }) == true);
}

TEST_CASE("The interactive World keeps drawing during a rejected sampling edit and switches after repair",
          "[editor][render-graph][world-graph][operation-library-preview]")
{
    {
        DeviceFixture probe({}, true);
        rhi::RayCapabilities capabilities;
        if (probe.IsAvailable == false ||
            rhi::GetRayCapabilities(probe.Device, capabilities) == rhi::RasterStatus::Unsupported)
        {
            SKIP("[capability-unavailable:compute-storage] Scene compute needs a storage-capable adapter.");
        }
    }
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString package = ludus::editor::testing::MakeProposalProject(project);
    QWidget evidence;
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.IsBuiltIn() == false);
    REQUIRE(QFileInfo(workspace.GetDocument().GetPackageRoot()).canonicalFilePath() ==
            QFileInfo(package).canonicalFilePath());
    RenderGraphBuildSettings settings = workspace.GetBuildSettings();
    settings.ShouldOverrideTools = true;
    settings.WorkerSocket.clear();
    settings.Tools.Helper = CopyShaderHelperFixture(project);
    settings.Tools.Compiler = QStringLiteral(LUDUS_EDITOR_TEST_SLANG);
#    if defined(Q_OS_MACOS)
    settings.Tools.SpirvCross = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_CROSS);
#    else
    settings.Tools.Validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
#    endif
    workspace.SetBuildSettings(settings);
    workspace.EnableWorldRendering();
    workspace.SetLivePreview(false);
    RenderGraphProviderLibraryWindow library;
    workspace.SetProviderLibraryWindow(&library);
    QHBoxLayout layout(&evidence);
    layout.addWidget(&viewport, 4);
    layout.addWidget(&library, 5);
    evidence.resize(1800, 880);
    evidence.show();
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    WorldGraphView* viewOrNull = viewport.findChild<WorldGraphView*>();
    REQUIRE(viewOrNull != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        constexpr int32 TIMEOUT_MILLISECONDS = 120000;
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        if (isReady() == false)
        {
            WARN(workspace.GetStatusText().toStdString()
                 << " / " << previewOrNull->GetStatus().toStdString() << " / " << library.GetStatus().toStdString());
        }
        return isReady();
    };
    const auto capture = [&](const QString& name) {
        const QString directory = qEnvironmentVariable("LUDUS_OPERATION_EVIDENCE");
        if (directory.isEmpty() == false)
        {
            REQUIRE(QDir().mkpath(directory) == true);
            QCoreApplication::processEvents();
            REQUIRE(evidence.grab().save(QDir(directory).filePath(name)) == true);
        }
    };
    const auto build = [&]() {
        REQUIRE(waitFor([&]() { return workspace.IsJobActive() == false; }) == true);
        REQUIRE(workspace.BuildAndPreview() == true);
        REQUIRE(waitFor([&]() { return workspace.IsJobActive() == false; }) == true);
    };
    const auto isPresented = [&]() {
        const QByteArray expected = workspace.GetLastResult()
                                        .Payload.value(QStringLiteral("runtime"))
                                        .toObject()
                                        .value(QStringLiteral("generation"))
                                        .toString()
                                        .toLatin1();
        return expected.isEmpty() == false && previewOrNull->GetActiveSource().Generation == expected &&
               previewOrNull->HasPresentedCatalogue() == true && viewOrNull->GetImage().isNull() == false &&
               viewOrNull->GetImage().cacheKey() == previewOrNull->GetImage().cacheKey();
    };
    REQUIRE(source.SetScene(MakeScene({0, 1, 1, 1})) == true);
    REQUIRE(source.Start() == true);
    build();
    INFO(workspace.GetLastResult().Message.toStdString());
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    REQUIRE(waitFor(isPresented) == true);
    REQUIRE(workspace.IsUsingDefaultRenderer() == false);
    const uint64 generation = previewOrNull->GetPresentedGeneration();
    const uint64 revision = previewOrNull->GetPresentedRevision();
    const QImage first = viewOrNull->GetImage();
    const QColor firstColor = first.pixelColor(first.rect().center());
    CHECK(firstColor.blue() > firstColor.red());
    RenderScene changed = MakeScene({1, .5F, 0, 1});
    changed.Identity = QByteArrayLiteral("proposal-edited-world");
    REQUIRE(source.SetScene(changed) == true);
    REQUIRE(waitFor([&]() {
                return previewOrNull->GetPresentedRevision() > revision && viewOrNull->GetImage() != first;
            }) == true);
    const auto hasEditedMaterial = [&]() {
        const QImage& current = viewOrNull->GetImage();
        const QColor color = current.pixelColor(current.rect().center());
        return color.red() > color.green() && color.green() > color.blue();
    };
    REQUIRE(waitFor(hasEditedMaterial) == true);
    const QString program = QStringLiteral("EstimateUniform / Bounce / receiver / Opaque");
    const RenderGraphNodeSelection caller{QStringLiteral("transport.lurender.json"),
                                          QStringLiteral("Uniform"),
                                          QStringLiteral("trace")};
    library.SetCaller(caller);
    library.Refresh();
    REQUIRE(waitFor([&]() { return library.IsCurrent(); }) == true);
    REQUIRE(library.SelectProvider(QStringLiteral("ProposalStudy.Bounce.Uniform"), program) == true);
    capture(QStringLiteral("uniform.png"));

    RenderGraphDocument& document = workspace.GetDocument();
    const QString file = QStringLiteral("main.lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(file)).object();
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    QJsonObject root = programs.at(0).toObject();
    QJsonObject operation = root.value(QStringLiteral("operation")).toObject();
    const QJsonObject missing{{QStringLiteral("id"), QStringLiteral("Bounce")},
                              {QStringLiteral("class"), QStringLiteral("Opaque")},
                              {QStringLiteral("provider"), QStringLiteral("Gone")}};
    operation.insert(QStringLiteral("selections"), QJsonArray{missing});
    root.insert(QStringLiteral("operation"), operation);
    programs.replace(0, root);
    manifest.insert(QStringLiteral("programs"), programs);
    REQUIRE(document.SetText(file, QJsonDocument(manifest).toJson()) == RenderGraphDocumentStatus::Ok);
    build();
    CHECK(workspace.GetLastResult().IsSuccessful == false);
    REQUIRE(workspace.GetLastResult().Message.contains(QStringLiteral("Gone")) == true);
    const uint64 beforeNavigation = previewOrNull->GetPresentedRevision();
    source.Orbit(10, 5);
    REQUIRE(waitFor([&]() { return previewOrNull->GetPresentedRevision() > beforeNavigation; }) == true);
    CHECK(previewOrNull->GetPresentedGeneration() == generation);
    REQUIRE(viewOrNull->GetImage().isNull() == false);
    CHECK(hasEditedMaterial() == true);
    library.Refresh();
    REQUIRE(waitFor([&]() { return library.IsCurrent(); }) == true);
    REQUIRE(library.SelectProvider(QStringLiteral("ProposalStudy.Bounce.Cosine"), program) == true);
    library.RefreshPreviewState();
    capture(QStringLiteral("repair.png"));
    QTimer::singleShot(0, &library, []() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(boxOrNull != nullptr);
        QPushButton* applyOrNull =
            boxOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphProviderBindConfirmationApply"));
        REQUIRE(applyOrNull != nullptr);
        applyOrNull->click();
    });
    REQUIRE(library.BindCurrent() == true);
    REQUIRE(workspace.Save() == true);
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    REQUIRE(waitFor(isPresented) == true);
    CHECK(previewOrNull->GetPresentedGeneration() > generation);
    CHECK(hasEditedMaterial() == true);
    library.Refresh();
    REQUIRE(waitFor([&]() { return library.IsCurrent(); }) == true);
    REQUIRE(library.SelectProvider(QStringLiteral("ProposalStudy.Bounce.Cosine"), program) == true);
    CHECK(workspace.GetRenderProblem().isEmpty() == true);
    capture(QStringLiteral("cosine.png"));
    workspace.SetProviderLibraryWindow(nullptr);
    source.Stop();
}

TEST_CASE("A provider that fails to build keeps the drawing generation and reports its candidate apart",
          "[editor][render-graph][world-graph][provider-library-preview]")
{
    DeviceFixture device({}, true);
    rhi::RayCapabilities capabilities;
    if (device.IsAvailable == false ||
        rhi::GetRayCapabilities(device.Device, capabilities) == rhi::RasterStatus::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute ray providers require compute storage");
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    constexpr int32 BUILD_TIMEOUT_MILLISECONDS = 120000;
    REQUIRE(workspace.CreateGraph(QStringLiteral("Provider"), QStringLiteral("compute-ray-tracing")) == true);
    REQUIRE((finished.isEmpty() == false || finished.wait(BUILD_TIMEOUT_MILLISECONDS) == true));
    INFO(workspace.GetStatusText().toStdString());
    RenderGraphBuildSettings settings = workspace.GetBuildSettings();
    settings.ShouldOverrideTools = true;
    settings.WorkerSocket.clear();
    settings.Tools.Helper = CopyShaderHelperFixture(project);
    settings.Tools.Compiler = QStringLiteral(LUDUS_EDITOR_TEST_SLANG);
#    if defined(Q_OS_MACOS)
    settings.Tools.SpirvCross = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_CROSS);
#    else
    settings.Tools.Validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
#    endif
    workspace.SetBuildSettings(settings);
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    REQUIRE(previewOrNull->Attach(device.Device, device.Surface) == true);
    previewOrNull->SetReferenceSize({WIDTH, HEIGHT});
    RenderGraphExtraction extraction = MakeExtraction({1, 1, 1, 1}, 1);
    extraction.View.OrthographicCamera = true;
    previewOrNull->SetExtraction(extraction);
    const auto build = [&]() {
        finished.clear();
        REQUIRE(workspace.BuildAndPreview() == true);
        REQUIRE((finished.count() != 0 || finished.wait(BUILD_TIMEOUT_MILLISECONDS) == true));
    };

    // Both passes use a project copy of the engine's triangle loop, so one broken file breaks the candidate.
    RenderGraphDocument& document = workspace.GetDocument();
    QFile example(
        QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/shaders/triangle_loop_queries.luslh"));
    REQUIRE(example.open(QIODevice::ReadOnly) == true);
    const QString resource = QStringLiteral("Triangles");
    QueryProviderDraft draft;
    draft.SlotId = QStringLiteral("SceneTriangles");
    draft.Slot = QJsonObject{{QStringLiteral("id"), draft.SlotId},
                             {QStringLiteral("interface"), QStringLiteral("TriangleQueries")},
                             {QStringLiteral("role"), QStringLiteral("SceneTraversal")},
                             {QStringLiteral("stage"), QStringLiteral("compute")},
                             {QStringLiteral("resources"), QJsonArray{resource}},
                             {QStringLiteral("providers"), QJsonArray{}}};
    draft.Provider = QStringLiteral("Mine");
    draft.Type = QStringLiteral("MineQueries");
    draft.Source = QStringLiteral("main_shaders/mine_queries.luslh");
    draft.ExampleText = example.readAll();
    draft.ExampleType = QStringLiteral("TriangleLoopQueries");
    draft.ExampleId = QStringLiteral("Ludus.TriangleLoop");
    draft.ExampleDeclaration = QJsonObject{{QStringLiteral("resources"), QJsonArray{resource}}};
    draft.ShouldRemoveOptions = true;
    // The new project names the template's library file, so find its scene ray passes.
    QList<RenderGraphNodeSelection> passes;
    for (const QString& file : document.GetFiles())
    {
        if (file.endsWith(QStringLiteral(".lurender.json")) == false)
        {
            continue;
        }
        const QJsonObject graph = QJsonDocument::fromJson(document.GetDraft(file)).object();
        for (const QJsonValueConstRef configuration : graph.value(QStringLiteral("configurations")).toArray())
        {
            for (const QJsonValueConstRef node : configuration.toObject().value(QStringLiteral("nodes")).toArray())
            {
                const QString identity = node.toObject().value(QStringLiteral("id")).toString();
                if (node.toObject().contains(QStringLiteral("invocation")) == true &&
                    (identity == QStringLiteral("primary") || identity == QStringLiteral("shade")))
                {
                    passes.append({file, configuration.toObject().value(QStringLiteral("id")).toString(), identity});
                }
            }
        }
    }
    REQUIRE(passes.size() >= 2);
    QString error;
    const RenderGraphDocumentStatus created = document.CreateQueryProviderDraft(draft, passes.first(), error);
    INFO(error.toStdString());
    REQUIRE(created == RenderGraphDocumentStatus::Ok);
    QueryProviderChoice shared;
    shared.SlotId = draft.SlotId;
    shared.Provider = draft.Provider;
    shared.ShouldRemoveOptions = true;
    for (const RenderGraphNodeSelection& pass : passes)
    {
        REQUIRE(document.BindQueryProvider(pass, shared, error) == RenderGraphDocumentStatus::Ok);
    }
    build();
    INFO(workspace.GetLastResult().Message.toStdString());
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    const bool hasPresented = TickUntil(*previewOrNull, [&]() { return previewOrNull->GetPresentedGeneration() != 0; });
    INFO(previewOrNull->GetStatus().toStdString());
    REQUIRE(hasPresented == true);
    const uint64 generation = previewOrNull->GetPresentedGeneration();
    const QImage image = previewOrNull->GetImage();
    REQUIRE(image.isNull() == false);

    RenderGraphProviderLibraryWindow window;
    workspace.SetProviderLibraryWindow(&window);
    const QLabel* previewLabelOrNull = window.findChild<QLabel*>(QStringLiteral("renderGraphProviderPreview"));
    REQUIRE(previewLabelOrNull != nullptr);
    const QByteArray accepted = document.GetDraft(draft.Source);
    QByteArray broken = accepted;
    broken.replace("TraceTriangleLoop(", "TraceMissingLoop(");
    REQUIRE(broken != accepted);
    REQUIRE(document.SetText(draft.Source, broken) == RenderGraphDocumentStatus::Ok);
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == false);
    CHECK(previewOrNull->GetPresentedGeneration() == generation);
    CHECK(previewOrNull->GetImage() == image);
    const QString described = previewLabelOrNull->text();
    INFO(described.toStdString());
    CHECK(described.startsWith(QStringLiteral("Drawing generation %1").arg(generation)) == true);
    CHECK(described.contains(QStringLiteral("The latest candidate did not replace it:")) == true);

    // Undo repairs the source, and the replacement then draws with no candidate problem left.
    REQUIRE(document.Undo() == true);
    REQUIRE(document.GetDraft(draft.Source) == accepted);
    build();
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    CHECK(TickUntil(*previewOrNull, [&]() { return previewOrNull->GetPresentedGeneration() > generation; }) == true);
    window.RefreshPreviewState();
    CHECK(previewLabelOrNull->text().contains(QStringLiteral("did not replace")) == false);
    workspace.SetProviderLibraryWindow(nullptr);
}
#endif

namespace
{
/// Set the default graph's Antialias mode through the node's canvas context menu, with Properties hidden.
void ChangeAntialiasingOnCanvas(RendererWorkspace& inoutWorkspace, const QString& mode)
{
    constexpr int32 WORKSPACE_WIDTH = 1200;
    constexpr int32 WORKSPACE_HEIGHT = 800;
    constexpr QPointF NODE_INSET(20, 10);
    const QString node = QStringLiteral("antialias");
    inoutWorkspace.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    inoutWorkspace.show();
    QWidget* properties = inoutWorkspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();
    REQUIRE(inoutWorkspace.SelectNode(inoutWorkspace.GetDocument().GetRootGraph(), QStringLiteral("Default"), node) ==
            true);
    QCoreApplication::processEvents();
    RenderGraphCanvas& canvas = inoutWorkspace.GetCanvas();
    canvas.Rebuild();
    bool hasEdited = false;
    QTimer::singleShot(0, &canvas, [&canvas, &hasEdited, &mode, properties]() {
        QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menu != nullptr);
        QAction* edit = menu->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
        REQUIRE(edit != nullptr);
        QTimer::singleShot(0, &canvas, [&hasEdited, &mode, properties]() {
            QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialog != nullptr);
            CHECK(properties->isVisible() == false);
            QComboBox* modes = dialog->findChild<QComboBox*>(QStringLiteral("renderGraphField_mode"));
            REQUIRE(modes != nullptr);
            modes->setCurrentText(mode);
            Q_EMIT modes->activated(modes->currentIndex());
            hasEdited = true;
            dialog->reject();
        });
        menu->close();
        edit->trigger();
    });
    const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(node) + NODE_INSET);
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QApplication::sendEvent(canvas.viewport(), &context);
    REQUIRE(hasEdited == true);
    CHECK(inoutWorkspace.GetDocument()
              .GetDraft(inoutWorkspace.GetDocument().GetRootGraph())
              .contains("\"mode\": \"" + mode.toUtf8() + "\"") == true);
}
} // namespace

TEST_CASE("World viewport follows project shaders and keeps drawable output after a failed edit",
          "[editor][render-graph][world-graph]")
{
    // Each edit recooks the whole deferred default, as render_graph_default_tests.cpp's build does.
    constexpr int32 TIMEOUT_MILLISECONDS = 120000;
    // Display codes a sample may lose to grid blending and lighting below the mapped primary emission,
    // or gain above the mapped other channels.
    constexpr int32 PRIMARY_MARGIN = 55;
    constexpr int32 DARK_MARGIN = 10;
    constexpr int32 SAMPLE_STRIDE = 4;
    constexpr usize COLORED_SAMPLE_MINIMUM = 100;
    const QString compiler = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    if (QFileInfo(compiler).isExecutable() == false || QFileInfo(python).isExecutable() == false)
    {
        SKIP("pinned shader tools are required for the real project reload test");
    }
    // The World grid draws over part of the triangle, so count an area of the edited primary colour
    // instead of reading one pixel a grid line may cross. The default graph's ToneMap desaturates the
    // emission, so its red channel is lifted above zero.
    const auto countPrimarySamples = [](const QImage& image, bool isBlue) {
        const QColor expected = MapDefaultGraphColor(isBlue == true ? math::Vector3{0, 0, 1} : math::Vector3{0, 1, 0});
        const int32 expectedPrimary = isBlue == true ? expected.blue() : expected.green();
        usize count = 0;
        for (int32 y = 0; y < image.height(); y += SAMPLE_STRIDE)
        {
            for (int32 x = 0; x < image.width(); x += SAMPLE_STRIDE)
            {
                const QColor pixel = image.pixelColor(x, y);
                const int32 primary = isBlue == true ? pixel.blue() : pixel.green();
                if (primary > expectedPrimary - PRIMARY_MARGIN && pixel.red() < expected.red() + DARK_MARGIN)
                {
                    ++count;
                }
            }
        }
        return count;
    };
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.resize(800, 600);
    viewport.show();
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.IsBuiltIn() == true);
    REQUIRE(source.SetScene(MakeScene({1, 1, 1, 1})) == true);
    source.SetStatisticsVisible(true);
    REQUIRE(source.Start() == true);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        // Scoped messages would end with this call, before the caller's assertion could report them.
        const bool hasFinished = isReady();
        if (hasFinished == false)
        {
            UNSCOPED_INFO("Timed out: " << workspace.GetStatusText().toStdString() << "; "
                                        << workspace.GetPreviewOrNull()->GetStatus().toStdString());
        }
        return hasFinished;
    };
    WorldGraphView* graphView = viewport.findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    REQUIRE(waitFor([&]() { return graphView->GetImage().isNull() == false; }) == true);
    CHECK(source.FrameAvailable() == true);
    CHECK(source.Frames() != 0);
    const GraphViewportStatistics& measured = workspace.GetPreviewOrNull()->GetStatistics();
    REQUIRE(measured.GetCpuMilliseconds().GetCount() != 0);
    CHECK(measured.GetCpuMilliseconds().GetAverage() > 0);
    REQUIRE(measured.GetReadbackMilliseconds().GetCount() != 0);
    CHECK(measured.GetReadbackMilliseconds().GetAverage() > 0);
    QLabel* overlay = viewport.findChild<QLabel*>(QStringLiteral("worldGraphStatisticsOverlay"));
    REQUIRE(overlay != nullptr);
    CHECK(overlay->isVisible() == true);
    REQUIRE(waitFor([&]() { return source.GetStatistics().GpuState != ViewportGpuTimeState::Waiting; }) == true);
    CHECK(QFileInfo::exists(QDir(project.path()).filePath(QStringLiteral("graphs"))) == false);
    REQUIRE(workspace.CustomizeBuiltIn() == true);
    workspace.SetBuildTools(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                                .filePath(QStringLiteral("helper")),
                            compiler);
    const QString validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
    if (QFileInfo(validator).isExecutable() == true)
    {
        RenderGraphBuildSettings settings = workspace.GetBuildSettings();
        settings.Tools.Validator = validator;
        workspace.SetBuildSettings(settings);
    }
    const QString file =
        QDir(workspace.GetDocument().GetPackageRoot()).filePath(QStringLiteral("main_shaders/color.lusl"));
    QFile original(file);
    REQUIRE(original.open(QIODevice::ReadOnly) == true);
    const QByteArray shader = original.readAll();
    original.close();
    const auto saveShader = [&](const QByteArray& text) {
        QSaveFile output(file);
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        REQUIRE(output.write(text) == text.size());
        REQUIRE(output.commit() == true);
    };
    // The default's material callback feeds both its forward and deferred profiles.
    const auto makeEmissive = [&shader](const char* emission) {
        QByteArray edited = shader;
        edited.replace("return SampleMaterial(value);",
                       QByteArray("SurfaceSample sample = SampleMaterial(value);\n"
                                  "    sample.BaseColor = float32x4(0, 0, 0, 1);\n"
                                  "    sample.Emission = ") +
                           emission + ";\n    return sample;");
        return edited;
    };
    const QByteArray green = makeEmissive("float32x3(0, 1, 0)");
    REQUIRE(green != shader);
    saveShader(green);
    REQUIRE(waitFor([&]() {
                return workspace.GetDocument().GetDraft(QStringLiteral("main_shaders/color.lusl")) == green &&
                       countPrimarySamples(graphView->GetImage(), false) >= COLORED_SAMPLE_MINIMUM;
            }) == true);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_GRAPH_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(viewport.grab().save(capture) == true);
    }
    // Antialias mode edits on the canvas, with Properties hidden, rebuild the graph behind the drawable view.
    const QImage filtered = graphView->GetImage();
    const uint64 filteredGeneration = workspace.GetPreviewOrNull()->GetPresentedGeneration();
    ChangeAntialiasingOnCanvas(workspace, QStringLiteral("Off"));
    REQUIRE(workspace.Save() == true);
    bool hasLostView = false;
    REQUIRE(waitFor([&]() {
                hasLostView = hasLostView == true || graphView->GetImage().isNull() == true;
                return workspace.GetPreviewOrNull()->GetPresentedGeneration() > filteredGeneration &&
                       graphView->GetImage() != filtered;
            }) == true);
    CHECK(hasLostView == false);
    CHECK(countPrimarySamples(graphView->GetImage(), false) >= COLORED_SAMPLE_MINIMUM);
    const QImage lastGood = graphView->GetImage();
    const uint64 generation = workspace.GetPreviewOrNull()->GetPresentedGeneration();
    const QWidget* noticeOrNull = viewport.findChild<QWidget*>(QStringLiteral("viewportRenderRecovery"));
    REQUIRE(noticeOrNull != nullptr);
    // A failed edit shows the recovery notice below the graph view, which then redraws the retained generation in the
    // remaining height. An image compared as soon as the edit fails is from before or after that redraw, depending on
    // the machine (batch 51151353932), so wait for the shorter image and check what it shows.
    const auto checkRetained = [&](uint64 expectedGeneration, bool isBlue) {
        const RenderGraphPreview& preview = *workspace.GetPreviewOrNull();
        REQUIRE(waitFor([&]() {
                    const QSize shown = graphView->GetImage().size();
                    return noticeOrNull->isVisible() == true && shown == preview.GetTargetSize() &&
                           shown.height() < lastGood.height();
                }) == true);
        CHECK(preview.GetPresentedGeneration() == expectedGeneration);
        CHECK(countPrimarySamples(graphView->GetImage(), isBlue) >= COLORED_SAMPLE_MINIMUM);
    };
    // camera -> raster -> tonemap already supplies the displayed World. Dropping the tone-mapped
    // color back on camera.target must leave that published generation drawable.
    const uint64 beforeCycle = workspace.GetDocument().GetRevision();
    QSignalSpy rejected(&workspace.GetCanvas(), &RenderGraphCanvas::LinkRejected);
    REQUIRE(workspace.GetCanvas().RequestLink(QStringLiteral("tonemap.color"), QStringLiteral("camera.target"), true) ==
            false);
    REQUIRE(rejected.count() == 1);
    CHECK(rejected.first().first().toString().contains(QStringLiteral("within-frame dependency cycle")) == true);
    workspace.ServicePreview();
    CHECK(workspace.GetDocument().GetRevision() == beforeCycle);
    CHECK(workspace.GetPreviewOrNull()->GetPresentedGeneration() == generation);
    CHECK(graphView->GetImage() == lastGood);
    const QString graphPath =
        QDir(workspace.GetDocument().GetPackageRoot()).filePath(workspace.GetDocument().GetRootGraph());
    const QByteArray graphBytes = workspace.GetDocument().GetSaved(workspace.GetDocument().GetRootGraph());
    QFile graphFile(graphPath);
    REQUIRE(graphFile.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    const QByteArray oversizedGraph(RenderGraphDocument::MAX_FILE_BYTES + 1, ' ');
    REQUIRE(graphFile.write(oversizedGraph) == oversizedGraph.size());
    graphFile.close();
    REQUIRE(waitFor([&]() { return workspace.GetRenderProblem().isEmpty() == false; }) == true);
    checkRetained(generation, false);
    REQUIRE(graphFile.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(graphFile.write(graphBytes) == graphBytes.size());
    graphFile.close();
    REQUIRE(waitFor([&]() { return workspace.GetRenderProblem().isEmpty() == true; }) == true);
    // Without the notice the retained generation fills the view again and draws the same pixels.
    REQUIRE(waitFor([&]() { return graphView->GetImage() == lastGood; }) == true);
    saveShader(QByteArrayLiteral("float4 PSMain(RasterVarying value) { return brokenIdentifier; }"));
    REQUIRE(waitFor([&]() {
                return workspace.IsJobActive() == false && workspace.GetLastResult().IsSuccessful == false &&
                       workspace.GetLastResult().Request.Request != 0;
            }) == true);
    checkRetained(generation, false);
    saveShader(shader);
    REQUIRE(waitFor([&]() { return workspace.GetPreviewOrNull()->GetPresentedGeneration() > generation; }) == true);
    QComboBox* sourceFiles = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    QPlainTextEdit* sourceText = workspace.findChild<QPlainTextEdit*>(QStringLiteral("renderGraphSource"));
    REQUIRE(sourceFiles != nullptr);
    REQUIRE(sourceText != nullptr);
    sourceFiles->setCurrentText(QStringLiteral("main_shaders/color.lusl"));
    const QByteArray blue = makeEmissive("float32x3(0, 0, 1)");
    REQUIRE(blue != shader);
    sourceText->setPlainText(QString::fromUtf8(blue));
    const uint64 beforeSave = workspace.GetPreviewOrNull()->GetPresentedGeneration();
    QTest::qWait(600);
    CHECK(workspace.GetPreviewOrNull()->GetPresentedGeneration() == beforeSave);
    REQUIRE(workspace.Save() == true);
    REQUIRE(waitFor([&]() { return countPrimarySamples(graphView->GetImage(), true) >= COLORED_SAMPLE_MINIMUM; }) ==
            true);
    REQUIRE(original.open(QIODevice::ReadOnly) == true);
    CHECK(original.readAll() == blue);
    original.close();
    const uint64 savedGeneration = workspace.GetPreviewOrNull()->GetPresentedGeneration();
    const QByteArray savedGraph = workspace.GetDocument().GetSaved(workspace.GetDocument().GetRootGraph());
    const uint64 beforeInvalidGraph = workspace.GetLastResult().Request.Request;
    REQUIRE(workspace.GetDocument().SetText(workspace.GetDocument().GetRootGraph(), QByteArrayLiteral("{}")) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.Save() == true);
    REQUIRE(waitFor([&]() {
                return workspace.IsJobActive() == false && workspace.GetLastResult().IsSuccessful == false &&
                       workspace.GetLastResult().Request.Request > beforeInvalidGraph;
            }) == true);
    checkRetained(savedGeneration, true);
    REQUIRE(workspace.GetDocument().SetText(workspace.GetDocument().GetRootGraph(), savedGraph) ==
            RenderGraphDocumentStatus::Ok);
    // Direct document edits above bypass the source controller. Rebind through the selector
    // so the next shader edit uses the restored graph's current revision.
    sourceFiles->setCurrentText(workspace.GetDocument().GetRootGraph());
    sourceFiles->setCurrentText(QStringLiteral("main_shaders/color.lusl"));
    REQUIRE(sourceFiles->currentText() == QStringLiteral("main_shaders/color.lusl"));
    const uint64 beforeInvalidShader = workspace.GetLastResult().Request.Request;
    sourceText->setPlainText(QStringLiteral("broken shader source"));
    REQUIRE(workspace.GetDocument().GetDraft(QStringLiteral("main_shaders/color.lusl")) ==
            QByteArrayLiteral("broken shader source"));
    REQUIRE(workspace.Save() == true);
    REQUIRE(waitFor([&]() {
                return workspace.IsJobActive() == false && workspace.GetLastResult().IsSuccessful == false &&
                       workspace.GetLastResult().Request.Request > beforeInvalidShader;
            }) == true);
    checkRetained(savedGeneration, true);
    sourceText->setPlainText(QString::fromUtf8(blue));
    REQUIRE(workspace.Save() == true);
    REQUIRE(waitFor([&]() { return workspace.GetPreviewOrNull()->GetPresentedGeneration() > savedGeneration; }) ==
            true);
    const uint64 revision = workspace.GetPreviewOrNull()->GetPresentedRevision();
    QTest::mousePress(&viewport, Qt::LeftButton, Qt::AltModifier, QPoint(100, 200));
    QMouseEvent movement(QEvent::MouseMove,
                         QPointF(140, 220),
                         QPointF(viewport.mapToGlobal(QPoint(140, 220))),
                         Qt::NoButton,
                         Qt::LeftButton,
                         Qt::AltModifier);
    QCoreApplication::sendEvent(&viewport, &movement);
    QTest::mouseRelease(&viewport, Qt::LeftButton, Qt::AltModifier, QPoint(140, 220));
    REQUIRE(waitFor([&]() { return workspace.GetPreviewOrNull()->GetPresentedRevision() > revision; }) == true);
    QComboBox* targets = viewport.findChild<QComboBox*>(QStringLiteral("worldGraphTargets"));
    REQUIRE(targets != nullptr);
    CHECK(targets->count() >= 3);
    targets->setCurrentIndex(2);
    REQUIRE(waitFor([&]() { return graphView->GetImage() != lastGood; }) == true);
    source.Stop();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

namespace
{
/// The shared-device viewport's Qt Quick window, whose grab reads the presented pixels.
QQuickWindow* FindLiveViewportWindowOrNull()
{
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport"))
        {
            return qobject_cast<QQuickWindow*>(window);
        }
    }
    return nullptr;
}

QByteArray ReadLiveShaderFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) == true ? file.readAll() : QByteArray();
}

/// A temporary project whose customized engine default renderer draws a fixed one-triangle World
/// in a shown shared-device viewport (native macOS/Metal), with the pinned Slang and this
/// checkout's tooling, as an author edits it. Construct it after rhi::Shutdown().
struct LiveShaderViewport final
{
    static constexpr int32 TIMEOUT_MILLISECONDS = 120000;
    /// Sampled pixels that show an emission color.
    static constexpr usize COLORED_SAMPLE_MINIMUM = 100;
    QTemporaryDir Project;
    RendererWorkspace Workspace{{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)}};
    RenderPreview Source;
    PreviewViewport Viewport{&Source};
    const QString ShaderFile = QStringLiteral("main_shaders/color.slang");
    QString ShaderPath;
    /// The saved color.slang after Start.
    QByteArray Shader;

    /// Why the run cannot happen here, or empty.
    [[nodiscard]] static QString GetUnavailableReason()
    {
        if (QFileInfo(getCompiler()).isExecutable() == false ||
            QFileInfo(QString::fromUtf8(LUDUS_TEST_PYTHON)).isExecutable() == false)
        {
            return QStringLiteral("pinned shader tools are required");
        }
        if (PreviewViewport::GetPresentation() != ViewportPresentation::SharedDevice)
        {
            return QStringLiteral("native shared-device presentation (macOS/Metal) is required");
        }
        return {};
    }

    /// Service the preview until `isReady`, at most TIMEOUT_MILLISECONDS.
    template <typename Predicate>
    [[nodiscard]] bool WaitFor(const Predicate& isReady)
    {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            Workspace.ServicePreview();
        }
        return isReady();
    }

    /// The presented pixels of the viewport window.
    [[nodiscard]] static QImage Grab()
    {
        QQuickWindow* windowOrNull = FindLiveViewportWindowOrNull();
        return windowOrNull == nullptr ? QImage() : windowOrNull->grabWindow();
    }

    [[nodiscard]] bool IsShowing(bool isBlue) const
    {
        return CountEmissionSamples(Grab(), isBlue) >= COLORED_SAMPLE_MINIMUM;
    }

    [[nodiscard]] uint64 GetGeneration()
    {
        const RenderGraphPreview* previewOrNull = Workspace.GetPreviewOrNull();
        return previewOrNull == nullptr ? 0 : previewOrNull->GetPresentedGeneration();
    }

    /// Show the World, customize the default, and save color.slang with its material callback
    /// replaced by `material` (which returns `sample`); returns once the green emission it must
    /// set draws.
    void Start(const QByteArray& material, CodeEditorArea* codeAreaOrNull)
    {
        REQUIRE(Project.isValid() == true);
        Viewport.resize(800, 600);
        Viewport.show();
        Viewport.raise();
        Viewport.activateWindow();
        REQUIRE(QTest::qWaitForWindowExposed(&Viewport) == true);
        Viewport.UseProjectGraph(Workspace);
        Workspace.SetPreviewSource(&Source);
        Workspace.EnableWorldRendering();
        if (codeAreaOrNull != nullptr)
        {
            Workspace.SetCodeEditorArea(*codeAreaOrNull);
        }
        Workspace.SetProject(Project.path(), 1);
        REQUIRE(Source.SetScene(MakeScene({1, 1, 1, 1})) == true);
        REQUIRE(Source.Start() == true);
        const bool hasFirstFrame = WaitFor([this]() { return Viewport.PresentedFrames() > 0; });
        INFO("status: " << Workspace.GetStatusText().toStdString());
        // macOS does not draw a covered window.
        INFO("viewport window exposed: " << (FindLiveViewportWindowOrNull() != nullptr &&
                                             FindLiveViewportWindowOrNull()->isExposed() == true));
        REQUIRE(hasFirstFrame == true);
        REQUIRE(Workspace.CustomizeBuiltIn() == true);
        Workspace.SetBuildTools(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                                    .filePath(QStringLiteral("helper")),
                                getCompiler());
        ShaderPath = QDir(Workspace.GetDocument().GetPackageRoot()).filePath(ShaderFile);
        // The default's material callback feeds both its forward and deferred profiles.
        Shader = ReadLiveShaderFile(ShaderPath);
        REQUIRE(Shader.contains("return SampleMaterial(value);") == true);
        Shader.replace("return SampleMaterial(value);", material);
        QSaveFile output(ShaderPath);
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        REQUIRE(output.write(Shader) == Shader.size());
        REQUIRE(output.commit() == true);
        const bool isDrawn = WaitFor([this]() {
            return Workspace.GetDocument().GetDraft(ShaderFile) == Shader && Workspace.IsJobActive() == false &&
                   IsShowing(false) == true;
        });
        INFO("problem: " << Workspace.GetRenderProblem().toStdString());
        REQUIRE(isDrawn == true);
    }

private:
    [[nodiscard]] static QString getCompiler()
    {
        return QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    }
};
} // namespace

// Recorded run for code editor M7 (CE15): an unsaved one-line color edit with Live Preview, timed
// from the edit to the first presented frame of the new generation and split into its phases, then
// the same edit through Save and Build & Preview. Native macOS/Metal only (shared-device
// presentation); run it with the cocoa platform plugin and the display awake. See
// docs/development/code-editor.md#live-preview-timing.
TEST_CASE("Live Preview times an unsaved shader edit to its first presented frame", "[.live-preview-timing]")
{
    // Longer than the draft idle delay, so a build Live Preview would start has started.
    constexpr int32 DISABLED_SETTLE_MILLISECONDS = 2000;
    constexpr int32 WARMUP_EDITS = 2;
    constexpr int32 MEASURED_EDITS = 8;
    const QString unavailable = LiveShaderViewport::GetUnavailableReason();
    if (unavailable.isEmpty() == false)
    {
        SKIP(unavailable.toStdString());
    }
    rhi::Shutdown();
    LiveShaderViewport live;
    QElapsedTimer clock;
    clock.start();
    // The first frame that reaches presentation with each preview generation.
    QHash<uint64, int64> firstPresented;
    const QMetaObject::Connection presentedConnection =
        QObject::connect(&live.Viewport, &PreviewViewport::ImagePresented, &live.Viewport, [&](uint64) {
            const uint64 generation = live.GetGeneration();
            if (firstPresented.contains(generation) == false)
            {
                firstPresented.insert(generation, clock.nsecsElapsed());
            }
        });
    live.Start("SurfaceSample sample = SampleMaterial(value);\n"
               "    sample.BaseColor = float4(0, 0, 0, 1);\n"
               "    sample.Emission = float3(0, 1, 0);\n"
               "    return sample;",
               nullptr);
    RendererWorkspace& workspace = live.Workspace;
    const QString& shaderFile = live.ShaderFile;
    const QByteArray& shader = live.Shader;
    QComboBox* sourceFiles = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    QPlainTextEdit* sourceText = workspace.findChild<QPlainTextEdit*>(QStringLiteral("renderGraphSource"));
    REQUIRE(sourceFiles != nullptr);
    REQUIRE(sourceText != nullptr);
    sourceFiles->setCurrentText(shaderFile);
    REQUIRE(sourceText->toPlainText().toUtf8() == shader);
    const QString emissionPrefix = QStringLiteral("sample.Emission = ");
    // One-based line of the edited emission, as build diagnostics count lines.
    const int32 emissionLine = sourceText->document()->find(emissionPrefix).blockNumber() + 1;
    REQUIRE(emissionLine > 1);
    // Replace the emission line's value as a typed one-line edit and return when it was made.
    const auto editEmission = [&](const QString& value) {
        QTextCursor cursor = sourceText->document()->find(emissionPrefix);
        REQUIRE(cursor.isNull() == false);
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        cursor.insertText(emissionPrefix + value);
        return clock.nsecsElapsed();
    };
    QTextStream report(stdout);
    // Time one edit through the build to its first presented frame and check its pixels.
    const auto measure = [&](const char* path, int32 sample, bool isBlue, bool shouldSaveAndBuild) {
        const uint64 generation = live.GetGeneration();
        // Green is spelled differently from the saved line, so no edit restores the saved bytes,
        // whose generation Live Preview would not build again.
        const int64 edited = editEmission(isBlue == true ? QStringLiteral("float3(0, 0, 1);")
                                                         : QStringLiteral("float3(0.0, 1.0, 0.0);"));
        if (shouldSaveAndBuild == true)
        {
            REQUIRE(workspace.Save() == true);
            REQUIRE(workspace.BuildAndPreview() == true);
        }
        const bool hasStarted = live.WaitFor([&]() { return workspace.IsJobActive() == true; });
        INFO(path << ' ' << sample << " status: " << workspace.GetStatusText().toStdString());
        // macOS does not draw a covered window, so a missing frame there is not a Live Preview delay.
        INFO("viewport window exposed: " << (FindLiveViewportWindowOrNull() != nullptr &&
                                             FindLiveViewportWindowOrNull()->isExposed() == true));
        INFO("problem: " << workspace.GetRenderProblem().toStdString());
        REQUIRE(hasStarted == true);
        const int64 requested = clock.nsecsElapsed();
        REQUIRE(live.WaitFor([&]() { return workspace.IsJobActive() == false; }) == true);
        const int64 built = clock.nsecsElapsed();
        REQUIRE(workspace.GetLastResult().IsSuccessful == true);
        REQUIRE(live.WaitFor([&]() { return live.GetGeneration() > generation; }) == true);
        const uint64 published = live.GetGeneration();
        const int64 publishedAt = clock.nsecsElapsed();
        REQUIRE(live.WaitFor([&]() { return firstPresented.contains(published) == true; }) == true);
        const int64 presented = firstPresented.value(published);
        CHECK(live.IsShowing(isBlue) == true);
        report << "EDLIVEPREVIEW," << path << ',' << sample << ',' << (requested - edited) << ',' << (built - requested)
               << ',' << (publishedAt - built) << ',' << (presented - publishedAt) << ',' << (presented - edited)
               << '\n';
        report.flush();
    };
    report << "EDLIVEPREVIEW,path,sample,idle_ns,build_ns,publish_ns,present_ns,total_ns\n";

    // Live Preview on: each unsaved edit builds once typing pauses, without saving.
    workspace.SetLivePreview(true);
    for (int32 sample = 0; sample < WARMUP_EDITS + MEASURED_EDITS; ++sample)
    {
        measure(sample < WARMUP_EDITS ? "draft-warmup" : "draft", sample, sample % 2 == 0, false);
    }
    CHECK(ReadLiveShaderFile(live.ShaderPath) == shader);

    // An unsaved syntax error points at the draft line, and the last image stays presented.
    const QString runtimePackage = workspace.GetRuntimePackagePath();
    REQUIRE(runtimePackage.isEmpty() == false);
    const QByteArray lastPackage = ReadLiveShaderFile(runtimePackage);
    REQUIRE(lastPackage.isEmpty() == false);
    const bool isLastBlue = live.IsShowing(true);
    const uint64 lastGeneration = live.GetGeneration();
    const uint64 beforeError = workspace.GetLastResult().Request.Request;
    static_cast<void>(editEmission(QStringLiteral("float3(0, 1, 0;")));
    REQUIRE(live.WaitFor([&]() {
        return workspace.IsJobActive() == false && workspace.GetLastResult().Request.Request > beforeError;
    }) == true);
    REQUIRE(workspace.GetLastResult().IsSuccessful == false);
    CHECK(workspace.GetLastResult().Request.Source == RenderGraphSource::Draft);
    bool hasLineDiagnostic = false;
    for (const QJsonValueConstRef value : workspace.GetLastResult().Diagnostics)
    {
        const QJsonObject location = value.toObject().value(QStringLiteral("location")).toObject();
        UNSCOPED_INFO(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact).toStdString());
        hasLineDiagnostic = hasLineDiagnostic == true ||
                            (location.value(QStringLiteral("source")).toString().endsWith(shaderFile) == true &&
                             location.value(QStringLiteral("line")).toInt() == emissionLine);
    }
    CHECK(hasLineDiagnostic == true);
    CHECK(workspace.GetRenderProblem().isEmpty() == false);
    CHECK(live.GetGeneration() == lastGeneration);
    CHECK(live.IsShowing(isLastBlue) == true);
    CHECK(ReadLiveShaderFile(live.ShaderPath) == shader);
    CHECK(ReadLiveShaderFile(runtimePackage) == lastPackage);

    // The repaired line clears the diagnostic and presents the expected pixels.
    measure("draft-repair", 0, isLastBlue == false, false);
    CHECK(workspace.GetRenderProblem().isEmpty() == true);
    CHECK(ReadLiveShaderFile(live.ShaderPath) == shader);

    // Live Preview off: the same unsaved edit builds nothing by itself.
    workspace.SetLivePreview(false);
    const uint64 beforeDisabled = workspace.GetLastResult().Request.Request;
    static_cast<void>(editEmission(isLastBlue == true ? QStringLiteral("float3(0, 0, 1);")
                                                      : QStringLiteral("float3(0.0, 1.0, 0.0);")));
    QTest::qWait(DISABLED_SETTLE_MILLISECONDS);
    CHECK(workspace.IsJobActive() == false);
    CHECK(workspace.GetLastResult().Request.Request == beforeDisabled);

    // The saved-source path: Save, then Build & Preview, for the same edits.
    for (int32 sample = 0; sample < WARMUP_EDITS + MEASURED_EDITS; ++sample)
    {
        measure(sample < WARMUP_EDITS ? "saved-warmup" : "saved", sample, sample % 2 == 1, true);
    }
    QObject::disconnect(presentedConnection);
    rhi::Shutdown();
}

// Code editor M7 (CE15): the color picker on an annotated shader color, as the PLDI '21 fixture of
// #1266 asks. The picker edits the ColorRgb literal in a shader Code tab; Live Preview presents the
// picked color; one Undo restores the source and the matching image; an Undo during the picked
// color's build never publishes it; a rejected compile keeps the image; Save and Build & Preview
// cook the accepted shader through the SDK helper as the round-trip control. The literal-level
// half (two identical literals, the exact range, a stale picker) is in code_literal_tests.cpp.
// Native macOS/Metal only, like the timing run above.
TEST_CASE("The color picker edits an annotated shader color and Live Preview follows it and one Undo",
          "[.color-annotation-preview]")
{
    // Longer than the 100 ms gesture delay and a build, so a result that would still publish has.
    constexpr int32 SETTLE_MILLISECONDS = 3000;
    const QString unavailable = LiveShaderViewport::GetUnavailableReason();
    if (unavailable.isEmpty() == false)
    {
        SKIP(unavailable.toStdString());
    }
    rhi::Shutdown();
    CodeEditorArea codeArea;
    LiveShaderViewport live;
    // The scene interface includes math.slang, which declares ColorRgb.
    live.Start("SurfaceSample sample = SampleMaterial(value);\n"
               "    sample.BaseColor = float4(0, 0, 0, 1);\n"
               "    ColorRgb emission = float3(0.0, 1.0, 0.0);\n"
               "    sample.Emission = emission;\n"
               "    return sample;",
               &codeArea);
    RendererWorkspace& workspace = live.Workspace;
    workspace.SetLivePreview(true);
    REQUIRE(workspace.OpenGraphSource(live.ShaderFile) == true);
    CodeDocumentTab* tabOrNull = codeArea.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    CodeEditor& editor = tabOrNull->GetEditor();
    const QString saved = QString::fromUtf8(live.Shader);
    REQUIRE(editor.toPlainText() == saved);
    const QString green = QStringLiteral("float3(0.0, 1.0, 0.0)");
    const int32 constructor = static_cast<int32>(saved.indexOf(green));
    REQUIRE(constructor > 0);
    REQUIRE(live.WaitFor([&]() { return editor.GetColorSwatchRect(constructor).isEmpty() == false; }) == true);
    // The independent text edit the picker must match.
    QString typed = saved;
    typed.replace(constructor, green.size(), QStringLiteral("float3(0.0, 0.0, 1.0)"));
    const auto pickBlue = [&]() {
        REQUIRE(editor.PickColor(constructor) == true);
        QColorDialog* picker = editor.GetLiteralAdjustment().GetPickerOrNull();
        REQUIRE(picker != nullptr);
        picker->setCurrentColor(QColor(Qt::blue));
        picker->accept();
        CHECK(editor.toPlainText().toStdString() == typed.toStdString());
    };
    const auto isSettledOn = [&](bool isBlue, uint64 after) {
        return workspace.IsJobActive() == false && live.GetGeneration() > after && live.IsShowing(isBlue) == true;
    };

    // The picked color reaches the preview from the unsaved draft.
    const uint64 greenGeneration = live.GetGeneration();
    pickBlue();
    REQUIRE(live.WaitFor([&]() { return isSettledOn(true, greenGeneration); }) == true);
    CHECK(workspace.GetDocument().GetDraft(live.ShaderFile) == typed.toUtf8());
    CHECK(ReadLiveShaderFile(live.ShaderPath) == live.Shader);

    // One Undo restores the source and the image that matches it.
    const uint64 blueGeneration = live.GetGeneration();
    editor.Undo();
    CHECK(editor.toPlainText().toStdString() == saved.toStdString());
    CHECK(workspace.GetDocument().GetDraft(live.ShaderFile) == live.Shader);
    INFO("status: " << workspace.GetStatusText().toStdString());
    REQUIRE(live.WaitFor([&]() { return isSettledOn(false, blueGeneration); }) == true);

    // An Undo while the picked color builds: that build's result never reaches the screen.
    pickBlue();
    REQUIRE(live.WaitFor([&]() { return workspace.IsJobActive() == true; }) == true);
    editor.Undo();
    CHECK(editor.toPlainText().toStdString() == saved.toStdString());
    QElapsedTimer settle;
    settle.start();
    uint64 checkedGeneration = live.GetGeneration();
    while (settle.elapsed() < SETTLE_MILLISECONDS || workspace.IsJobActive() == true)
    {
        QTest::qWait(1);
        workspace.ServicePreview();
        if (live.GetGeneration() != checkedGeneration)
        {
            checkedGeneration = live.GetGeneration();
            CHECK(live.IsShowing(true) == false);
        }
    }
    CHECK(live.IsShowing(false) == true);

    // A rejected compile keeps the last image.
    const uint64 beforeError = workspace.GetLastResult().Request.Request;
    const uint64 keptGeneration = live.GetGeneration();
    QTextCursor cursor(editor.document());
    cursor.setPosition(constructor + static_cast<int32>(green.size()) - 1);
    cursor.deleteChar();
    REQUIRE(live.WaitFor([&]() {
        return workspace.IsJobActive() == false && workspace.GetLastResult().Request.Request > beforeError;
    }) == true);
    CHECK(workspace.GetLastResult().IsSuccessful == false);
    CHECK(live.GetGeneration() == keptGeneration);
    CHECK(live.IsShowing(false) == true);
    editor.Undo();
    CHECK(editor.toPlainText().toStdString() == saved.toStdString());

    // The round-trip control: the saved shader through Save and Build & Preview.
    const uint64 beforeSaved = live.GetGeneration();
    pickBlue();
    REQUIRE(live.WaitFor([&]() { return isSettledOn(true, beforeSaved); }) == true);
    const uint64 draftGeneration = live.GetGeneration();
    workspace.SetLivePreview(false);
    REQUIRE(workspace.Save() == true);
    CHECK(ReadLiveShaderFile(live.ShaderPath) == typed.toUtf8());
    REQUIRE(workspace.BuildAndPreview() == true);
    REQUIRE(live.WaitFor([&]() { return isSettledOn(true, draftGeneration); }) == true);
    CHECK(workspace.GetLastResult().IsSuccessful == true);
    rhi::Shutdown();
}

// Exercise the complete import and presentation path on demand. The cook-only check cannot detect
// extraction failures, and a retained or wireframe frame is not evidence of a drawable replacement.
TEST_CASE("The Glass Chandelier illuminates the Cornell box in the World viewport and reference capture",
          "[.glass-chandelier]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 1200000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QDir root(QFileInfo(project.path()).canonicalFilePath());
    const QDir original(QDir(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT))
                            .filePath(QStringLiteral("tests/scenes/specular_transport/GlassChandelier")));
    const QDir copy(root.filePath(QStringLiteral("chandelier")));
    REQUIRE(QDir().mkpath(copy.path()) == true);
    for (const QString& file : original.entryList(QDir::Files))
    {
        REQUIRE(QFile::copy(original.filePath(file), copy.filePath(file)) == true);
    }
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(root.path(), 1);
    world.SetProject(root.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Create(root.filePath(QStringLiteral("chandelier.world.json"))) == true);
    const bool hasGlass = GENERATE(false, true);
    CAPTURE(hasGlass);
    const QString entry = hasGlass == true ? QStringLiteral("scene-v4.pbrt") : QStringLiteral("direct.pbrt");
    REQUIRE(world.ImportScene(copy.filePath(entry)) == true);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        return isReady();
    };
    REQUIRE(waitFor([&]() { return world.CanSave() == true; }) == true);
    world.ResumePreview();
    RenderPreview& source = world.GetRenderPreview();
    REQUIRE(waitFor([&]() { return source.Scene().Objects.size() == (hasGlass == true ? 8 : 7); }) == true);
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    WorldGraphView* graphViewOrNull = world.findChild<WorldGraphView*>();
    REQUIRE(graphViewOrNull != nullptr);
    const bool hasFrame = waitFor([&]() {
        return previewOrNull->GetPresentedRevision() != 0 && graphViewOrNull->GetImage().isNull() == false &&
               source.IsBuiltInViewShown() == false && previewOrNull->HasPendingWork() == false;
    });
    INFO(previewOrNull->GetStatus().toStdString());
    REQUIRE(hasFrame == true);
    REQUIRE(previewOrNull->GetStatus().contains(QStringLiteral("CapacityExceeded")) == false);
    QString output = qEnvironmentVariable("LUDUS_CHANDELIER_OUTPUT");
    if (output.isEmpty() == false)
    {
        output += hasGlass == true ? QStringLiteral("-glass") : QStringLiteral("-direct");
    }
    const QImage frame = graphViewOrNull->GetImage();
    // Opposing wall colours in the middle row distinguish lit receivers from a grid or a visible bulb alone.
    const QColor left = frame.pixelColor(frame.width() / 8, frame.height() / 2);
    const QColor right = frame.pixelColor(frame.width() * 7 / 8, frame.height() / 2);
    CHECK(left.red() > left.green() * 2);
    CHECK(right.green() > right.red());
    if (output.isEmpty() == false)
    {
        REQUIRE(frame.save(output + QStringLiteral("-viewport.png")) == true);
    }
    const uint64 revision = previewOrNull->GetPresentedRevision();
    world.resize(1100, 760);
    REQUIRE(waitFor([&]() {
                return previewOrNull->GetPresentedRevision() > revision &&
                       graphViewOrNull->GetImage().size() != frame.size();
            }) == true);

    constexpr uint32 CAPTURE_WIDTH = 128;
    constexpr uint32 CAPTURE_HEIGHT = 96;
    const QSize extent(CAPTURE_WIDTH, CAPTURE_HEIGHT);
    QString error;
    renderer::ViewDescription view;
    REQUIRE(source.DescribeView(CAPTURE_WIDTH, CAPTURE_HEIGHT, view, error) == true);
    ViewportReferenceSettings settings;
    settings.MaxDepth = 8;
    settings.Samples = qEnvironmentVariableIsSet("LUDUS_CHANDELIER_LONG") == true ? 1024 : 64;
    settings.LongSide = CAPTURE_WIDTH;
    settings.Seed = 1;
    if (qEnvironmentVariableIsSet("LUDUS_CHANDELIER_GPU") == true)
    {
        settings.Traversal = renderer::ReferenceTraversal::GpuCompute;
    }
    ViewportReferenceCapture capture;
    const bool isStarted =
        capture.Start(source.GetDevice(), source.GetSurface(), source.Scene(), view, extent, settings, error);
    INFO(error.toStdString());
    REQUIRE(isStarted == true);
    QElapsedTimer timer;
    timer.start();
    while ((capture.GetPhase() == ViewportReferencePhase::Preparing ||
            capture.GetPhase() == ViewportReferencePhase::Tracing) &&
           timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        capture.Service(10000000);
        QThread::msleep(1);
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == ViewportReferencePhase::Complete);
    if (output.isEmpty() == false)
    {
        REQUIRE(capture.Save(output + QStringLiteral(".luhdr"), error) == true);
    }
    Array<renderer::ReferencePixel> pixels;
    REQUIRE(capture.CopyPixels(pixels, error) == true);
    REQUIRE(pixels.GetSize() == usize{CAPTURE_WIDTH} * CAPTURE_HEIGHT);
    // Average wall patches over many paths. Bright pixels in the fixture cannot satisfy these checks.
    math::Vector3 leftWall{};
    math::Vector3 rightWall{};
    float64 totalRed = 0;
    for (usize i = 0; i < pixels.GetSize(); ++i)
    {
        const renderer::ReferencePixel& pixel = pixels[i];
        REQUIRE(pixel.Samples == settings.Samples);
        REQUIRE(math::IsFinite(pixel.Radiance) == true);
        totalRed += static_cast<float64>(pixel.Radiance.X);
        const usize x = i % CAPTURE_WIDTH;
        const usize y = i / CAPTURE_WIDTH;
        if (y >= 32 && y < 64)
        {
            if (x >= 14 && x < 23)
            {
                leftWall = leftWall + pixel.Radiance;
            }
            if (x >= 105 && x < 114)
            {
                rightWall = rightWall + pixel.Radiance;
            }
        }
    }
    const float64 meanRed = totalRed / static_cast<float64>(pixels.GetSize());
    CAPTURE(meanRed, leftWall.X, leftWall.Y, rightWall.X, rightWall.Y);
    CHECK(leftWall.X > 2 * leftWall.Y);
    CHECK(rightWall.Y > rightWall.X);
    // Broad linear-light smoke bounds around the independent Mitsuba runs. No pixel equality across BSDFs.
    CHECK(meanRed == Catch::Approx(hasGlass == true ? 0.32 : 0.62).epsilon(0.45));
    renderer::ReferenceCaptureInfo info;
    REQUIRE(capture.GetInfo(info) == true);
    CHECK(info.Traversal == settings.Traversal);
    CHECK(info.MinimumSamples == settings.Samples);
    capture.Release();
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

#if defined(LUDUS_EDITOR_WORLD_DEMO)
TEST_CASE("Selected project World edits reach the delegated graph viewport", "[editor][render-graph][world-graph]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    constexpr int32 PAUSE_OBSERVATION_MILLISECONDS = 100;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const std::string_view level = ludus::world_demo::ExampleLevel();
    const QString path = QFileInfo(WriteBytes(project,
                                              QStringLiteral("room.world.json"),
                                              QByteArray(level.data(), static_cast<qsizetype>(level.size()))))
                             .canonicalFilePath();
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Open(path) == true);
    world.ResumePreview();
    QWidget* viewport = world.findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    WorldGraphView* graphView = viewport->findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        return isReady();
    };
    REQUIRE(waitFor([&]() { return graphView->GetImage().isNull() == false; }) == true);
    const QByteArray identity = world.GetRenderPreview().Scene().Identity;
    const QImage initial = graphView->GetImage();
    QTreeWidget* entitiesOrNull = world.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(entitiesOrNull != nullptr);
    const QString player = world.Document().FindEntityKey(QStringLiteral("player-start"));
    for (int32 row = 0; row < entitiesOrNull->topLevelItemCount(); ++row)
    {
        if (entitiesOrNull->topLevelItem(row)->data(0, Qt::UserRole).toString() == player)
        {
            entitiesOrNull->setCurrentItem(entitiesOrNull->topLevelItem(row));
        }
    }
    QLineEdit* position = world.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
    REQUIRE(position != nullptr);
    position->setFocus();
    position->selectAll();
    QTest::keyClicks(position, QStringLiteral("-3"));
    REQUIRE(world.Apply() == true);
    REQUIRE(waitFor([&]() {
                return world.GetRenderPreview().Scene().Identity != identity && graphView->GetImage() != initial;
            }) == true);
    RenderGraphPreview* preview = workspace.GetPreviewOrNull();
    REQUIRE(preview != nullptr);
    const QImage lastImage = graphView->GetImage();
    const uint64 lastRevision = preview->GetPresentedRevision();
    QSignalSpy submitted(preview, &RenderGraphPreview::SubmissionRecorded);
    viewport->hide();
    world.GetRenderPreview().Orbit(1, 0);
    workspace.ServicePreview();
    QTest::qWait(PAUSE_OBSERVATION_MILLISECONDS);
    CHECK(submitted.count() == 0);
    CHECK(graphView->GetImage() == lastImage);
    viewport->show();
    REQUIRE(waitFor([&]() { return preview->GetPresentedRevision() > lastRevision; }) == true);

    const uint64 visibleRevision = preview->GetPresentedRevision();
    submitted.clear();
    RenderPreview& source = world.GetRenderPreview();
    source.BeginGpuCapture();
    source.Orbit(1, 0);
    workspace.ServicePreview();
    QTest::qWait(PAUSE_OBSERVATION_MILLISECONDS);
    CHECK(submitted.count() == 0);
    CHECK(preview->GetPresentedRevision() == visibleRevision);
    source.EndGpuCapture();
    REQUIRE(waitFor([&]() { return preview->GetPresentedRevision() > visibleRevision; }) == true);

    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_WORLD_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(world.grab().save(capture) == true);
    }
    // While a monitor frame is open, the primary graph and other captures must both yield.
    const uint64 revisionBeforeMonitor = preview->GetPresentedRevision();
    submitted.clear();
    source.SetMonitorSubmissionOpen(true);
    CHECK(source.HasOpenViewportSubmission() == true);
    source.Orbit(1, 0);
    workspace.ServicePreview();
    QTest::qWait(PAUSE_OBSERVATION_MILLISECONDS);
    CHECK(submitted.count() == 0);
    source.SetMonitorSubmissionOpen(false);
    CHECK(source.HasActiveGpuCapture() == false);
    REQUIRE(waitFor([&]() { return preview->GetPresentedRevision() > revisionBeforeMonitor; }) == true);

    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}
#endif

// Exercise the complete import and presentation path on demand. The cook-only check cannot detect
// extraction failures, and a retained or wireframe frame is not evidence of a drawable replacement.
TEST_CASE("PureLight Flower survives World extraction and lights a reference capture", "[.purelight-flower]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 1200000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QDir root(QFileInfo(project.path()).canonicalFilePath());
    const QDir original(QDir(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT))
                            .filePath(QStringLiteral("tests/scenes/specular_transport/PureLight-Flower")));
    const QDir copy(root.filePath(QStringLiteral("flower")));
    REQUIRE(QDir().mkpath(copy.path()) == true);
    for (const QString& file : original.entryList(QDir::Files))
    {
        REQUIRE(QFile::copy(original.filePath(file), copy.filePath(file)) == true);
    }
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(root.path(), 1);
    world.SetProject(root.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Create(root.filePath(QStringLiteral("flower.world.json"))) == true);
    REQUIRE(world.ImportScene(copy.filePath(QStringLiteral("scene-v4.pbrt"))) == true);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        return isReady();
    };
    REQUIRE(waitFor([&]() { return world.CanSave() == true; }) == true);
    world.ResumePreview();
    RenderPreview& source = world.GetRenderPreview();
    REQUIRE(waitFor([&]() { return source.Scene().Objects.size() == 19; }) == true);
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    WorldGraphView* graphViewOrNull = world.findChild<WorldGraphView*>();
    REQUIRE(graphViewOrNull != nullptr);
    const bool hasFrame = waitFor([&]() {
        return previewOrNull->GetPresentedRevision() != 0 && graphViewOrNull->GetImage().isNull() == false &&
               source.IsBuiltInViewShown() == false && previewOrNull->HasPendingWork() == false;
    });
    INFO(previewOrNull->GetStatus().toStdString());
    REQUIRE(hasFrame == true);
    REQUIRE(previewOrNull->GetStatus().contains(QStringLiteral("CapacityExceeded")) == false);
    const QString output = qEnvironmentVariable("LUDUS_FLOWER_OUTPUT");
    const QImage frame = graphViewOrNull->GetImage();
    if (output.isEmpty() == false)
    {
        REQUIRE(frame.save(output + QStringLiteral("-viewport.png")) == true);
    }
    // Opaque raster glass can hide the filament completely. Verify a real surface response, then turn
    // the viewport-only inspection light off and require the original image before tracing.
    REQUIRE(previewOrNull->CanShowWorkLight() == true);
    const float32 previousExposure = source.GetRasterExposureStops();
    source.SetRasterExposureStops(renderer::ViewDescription::MAXIMUM_RASTER_EXPOSURE_STOPS);
    previewOrNull->SetWorkLightEnabled(true);
    REQUIRE(waitFor([&]() { return graphViewOrNull->GetImage() != frame; }) == true);
    if (output.isEmpty() == false)
    {
        REQUIRE(graphViewOrNull->GetImage().save(output + QStringLiteral("-inspection.png")) == true);
    }
    source.SetRasterExposureStops(previousExposure);
    previewOrNull->SetWorkLightEnabled(false);
    REQUIRE(waitFor([&]() { return graphViewOrNull->GetImage() == frame; }) == true);
    const uint64 revision = previewOrNull->GetPresentedRevision();
    world.resize(1100, 760);
    REQUIRE(waitFor([&]() {
                return previewOrNull->GetPresentedRevision() > revision &&
                       graphViewOrNull->GetImage().size() != frame.size();
            }) == true);

    constexpr uint32 SIDE = 64;
    const QSize extent(SIDE, SIDE);
    QString error;
    renderer::ViewDescription view;
    REQUIRE(source.DescribeView(SIDE, SIDE, view, error) == true);
    ViewportReferenceSettings settings;
    settings.MaxDepth = MAXIMUM_REFERENCE_DEPTH;
    settings.Samples = 64;
    settings.LongSide = SIDE;
    // Selected to exercise a rare filament path at pixel 2143, sample 52, through 20 scattering
    // events. This is a transport regression fixture, never a convergence or brightness baseline.
    settings.Seed = 118453;
    if (qEnvironmentVariableIsSet("LUDUS_FLOWER_GPU") == true)
    {
        settings.Traversal = renderer::ReferenceTraversal::GpuCompute;
    }
    ViewportReferenceCapture capture;
    const bool isStarted =
        capture.Start(source.GetDevice(), source.GetSurface(), source.Scene(), view, extent, settings, error);
    INFO(error.toStdString());
    REQUIRE(isStarted == true);
    QElapsedTimer timer;
    timer.start();
    while ((capture.GetPhase() == ViewportReferencePhase::Preparing ||
            capture.GetPhase() == ViewportReferencePhase::Tracing) &&
           timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        capture.Service(10000000);
        QThread::msleep(1);
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == ViewportReferencePhase::Complete);
    if (output.isEmpty() == false)
    {
        REQUIRE(capture.Save(output + QStringLiteral(".luhdr"), error) == true);
    }
    Array<renderer::ReferencePixel> pixels;
    REQUIRE(capture.CopyPixels(pixels, error) == true);
    REQUIRE(pixels.GetSize() == usize{SIDE} * SIDE);
    usize illuminated = 0;
    float64 total = 0;
    for (const renderer::ReferencePixel& pixel : pixels)
    {
        REQUIRE(pixel.Samples == settings.Samples);
        REQUIRE(math::IsFinite(pixel.Radiance) == true);
        if (pixel.Indirect.X > 0)
        {
            total += static_cast<float64>(pixel.Indirect.X);
            ++illuminated;
        }
    }
    renderer::ReferenceCaptureInfo info;
    REQUIRE(capture.GetInfo(info) == true);
    CHECK(info.Traversal == settings.Traversal);
    CHECK(info.MinimumSamples == settings.Samples);
    CAPTURE(illuminated, total, info.ClosestQueries, info.RouletteTerminations);
    constexpr usize FILAMENT_PIXEL = 2143;
    CHECK(pixels[FILAMENT_PIXEL].Indirect.X > 0);
    capture.Release();
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("The World viewport draws the character bust through light edits, orbit and resize",
          "[editor][render-graph][world-graph][skin][hair-card][eye]")
{
    namespace format = ludus::content::scene_format;
    bool shouldAssignHair = false;
    bool shouldAssignEye = false;
    SECTION("skin diffusion in clustered deferred") {}
    SECTION("hair cards in forward lit")
    {
        shouldAssignHair = true;
    }
    SECTION("open eyes in clustered deferred")
    {
        shouldAssignEye = true;
    }
    const format::MaterialModel model = shouldAssignHair == true  ? format::MaterialModel::HairCard
                                        : shouldAssignEye == true ? format::MaterialModel::Eye
                                                                  : format::MaterialModel::Skin;
    constexpr int32 TIMEOUT_MILLISECONDS = 60000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QDir root(QFileInfo(project.path()).canonicalFilePath());
    const QString bustName =
        shouldAssignEye == true ? QStringLiteral("open-eye-bust") : QStringLiteral("infinite-head");
    const QDir bust(QDir(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT))
                        .filePath(QStringLiteral("tests/scenes/characters/") + bustName));
    const QDir copy(root.filePath(bustName));
    REQUIRE(QDir().mkpath(copy.path()) == true);
    for (const QString& file : bust.entryList(QDir::Files))
    {
        REQUIRE(QFile::copy(bust.filePath(file), copy.filePath(file)) == true);
    }
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(root.path(), 1);
    world.SetProject(root.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Create(root.filePath(QStringLiteral("bust.world.json"))) == true);
    const QString sceneFile = shouldAssignHair == true  ? QStringLiteral("infinite-head-hair.gltf")
                              : shouldAssignEye == true ? QStringLiteral("open-eye-bust.gltf")
                                                        : QStringLiteral("infinite-head-lit.gltf");
    REQUIRE(world.ImportScene(copy.filePath(sceneFile)) == true);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        return isReady();
    };
    // Importing can replace the World's preview, so read it afresh.
    const auto source = [&world]() -> RenderPreview& { return world.GetRenderPreview(); };
    REQUIRE(waitFor([&]() { return world.CanSave() == true; }) == true);
    // Importing pauses the preview; it resumes on the validated World.
    world.ResumePreview();
    REQUIRE(waitFor([&]() { return source().Scene().Objects.isEmpty() == false; }) == true);
    const std::string_view slotName = shouldAssignHair == true ? "Hair" : shouldAssignEye == true ? "Eye left" : "Skin";
    QString slot;
    QString skinSlot;
    for (const PreviewObject& object : source().Scene().Objects)
    {
        const ludus::resources::SceneMaterial* materialOrNull =
            GetSceneObjectMaterialOrNull(source().Scene(), object.Id);
        if (materialOrNull != nullptr && materialOrNull->Name.View() == "Skin")
        {
            skinSlot = object.Id;
        }
        if (materialOrNull != nullptr && materialOrNull->Name.View() == slotName)
        {
            slot = object.Id;
        }
    }
    REQUIRE(slot.isEmpty() == false);
    QWidget* viewport = world.findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    WorldGraphView* graphView = viewport->findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    // Wait for a frame after `revision` that differs from `previous`.
    const auto waitForNewFrame = [&](uint64 revision, const QImage& previous) {
        return waitFor([&]() {
            return previewOrNull->GetPresentedRevision() > revision && graphView->GetImage().isNull() == false &&
                   graphView->GetImage() != previous;
        });
    };
    if (shouldAssignHair == true)
    {
        // Wait for the viewport to attach its device before selecting the built forward template.
        REQUIRE(waitFor([&]() { return graphView->GetImage().isNull() == false; }) == true);
        const QString forward = QStringLiteral(LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE);
        REQUIRE(previewOrNull->Load(forward, GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Staged);
        REQUIRE(waitFor([&]() {
                    return previewOrNull->GetActivePackagePath() == forward && graphView->GetImage().isNull() == false;
                }) == true);
    }
    if (shouldAssignEye == true)
    {
        REQUIRE(skinSlot.isEmpty() == false);
        REQUIRE(source().FrameEntity(skinSlot) == true);
        source().SetAxisView(EditorAxisView::Front);
        source().SetOrthographic(false);
    }
    else
    {
        REQUIRE(source().FrameEntity(slot) == true);
    }
    REQUIRE(waitFor([&]() {
                return graphView->GetImage().isNull() == false && source().IsBuiltInViewShown() == false;
            }) == true);
    REQUIRE(waitFor([&]() { return previewOrNull->HasPendingWork() == false; }) == true);
    const QImage metallicRoughness = graphView->GetImage();
    uint64 revision = previewOrNull->GetPresentedRevision();

    REQUIRE(world.SelectEntity(slot) == true);
    const QString assignButton = shouldAssignHair == true  ? QStringLiteral("worldAssignHairCard")
                                 : shouldAssignEye == true ? QStringLiteral("worldAssignEye")
                                                           : QStringLiteral("worldAssignSkin");
    QAction* assignOrNull = world.findChild<QAction*>(assignButton);
    REQUIRE(assignOrNull != nullptr);
    assignOrNull->trigger();
    REQUIRE(waitFor([&]() {
                const ludus::resources::SceneMaterial* materialOrNull =
                    GetSceneObjectMaterialOrNull(source().Scene(), slot);
                return materialOrNull != nullptr && materialOrNull->Scattering.Model == model;
            }) == true);
    REQUIRE(waitForNewFrame(revision, metallicRoughness) == true);
    REQUIRE(waitFor([&]() { return previewOrNull->HasPendingWork() == false; }) == true);
    INFO(workspace.GetRenderProblem().toStdString());
    CHECK(workspace.GetRenderProblem().isEmpty() == true);
    QImage image = graphView->GetImage();
    revision = previewOrNull->GetPresentedRevision();
    if (shouldAssignHair == true)
    {
        QLineEdit* strandOrNull =
            world.findChild<QLineEdit*>(QStringLiteral("worldField:scene/hair_card/strand_direction_degrees"));
        REQUIRE(strandOrNull != nullptr);
        strandOrNull->setFocus();
        strandOrNull->selectAll();
        QTest::keyClicks(strandOrNull, QStringLiteral("200"));
        CHECK(world.Apply() == false);
        REQUIRE(previewOrNull->GetPresentedRevision() == revision);
        CHECK(graphView->GetImage() == image);
        strandOrNull->selectAll();
        QTest::keyClicks(strandOrNull, QStringLiteral("90"));
        REQUIRE(world.Apply() == true);
        REQUIRE(waitForNewFrame(revision, image) == true);
        image = graphView->GetImage();
        revision = previewOrNull->GetPresentedRevision();
    }

    if (shouldAssignEye == true)
    {
        QLineEdit* limbusOrNull = world.findChild<QLineEdit*>(QStringLiteral("worldField:scene/eye/limbus_radius"));
        REQUIRE(limbusOrNull != nullptr);
        limbusOrNull->setFocus();
        limbusOrNull->selectAll();
        QTest::keyClicks(limbusOrNull, QStringLiteral("0.3"));
        CHECK(world.Apply() == false);
        QLabel* errorOrNull = world.findChild<QLabel*>(QStringLiteral("worldEyeError"));
        REQUIRE(errorOrNull != nullptr);
        CHECK(errorOrNull->text().contains(QStringLiteral("beyond the iris radius")) == true);
        CHECK(previewOrNull->GetPresentedRevision() == revision);
        CHECK(graphView->GetImage() == image);
        limbusOrNull->selectAll();
        QTest::keyClicks(limbusOrNull, QStringLiteral("0.65"));
        REQUIRE(world.Apply() == true);
        REQUIRE(waitForNewFrame(revision, image) == true);
        image = graphView->GetImage();
        revision = previewOrNull->GetPresentedRevision();
    }

    // A lighting edit: switching the imported key light off presents a new frame.
    WorldLightsPanel* lightsOrNull = world.findChild<WorldLightsPanel*>();
    REQUIRE(lightsOrNull != nullptr);
    REQUIRE(lightsOrNull->GetRows().size() == 2);
    QTreeWidget* lightTreeOrNull = lightsOrNull->findChild<QTreeWidget*>(QStringLiteral("worldLights"));
    REQUIRE(lightTreeOrNull != nullptr);
    QTreeWidgetItem* keyOrNull = lightTreeOrNull->topLevelItem(0);
    REQUIRE(keyOrNull != nullptr);
    keyOrNull->setCheckState(0, Qt::Unchecked);
    REQUIRE(waitForNewFrame(revision, image) == true);
    image = graphView->GetImage();
    revision = previewOrNull->GetPresentedRevision();

    // Orbit and resize present the World from the new camera and at the new extent.
    source().Orbit(20, 0);
    REQUIRE(waitForNewFrame(revision, image) == true);
    image = graphView->GetImage();
    revision = previewOrNull->GetPresentedRevision();
    const QSize extent = image.size();
    world.resize(1200, 820);
    REQUIRE(waitFor([&]() {
                return previewOrNull->GetPresentedRevision() > revision && graphView->GetImage().size() != extent;
            }) == true);
    INFO(workspace.GetRenderProblem().toStdString());
    CHECK(workspace.GetRenderProblem().isEmpty() == true);
    if (shouldAssignHair == true)
    {
        CHECK(previewOrNull->GetActivePackagePath() == QStringLiteral(LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE));
    }
    // Optional matched reference capture for the standalone hair/skin qualification (#1400): save the
    // Editor's bust viewport so tests/sdk_consumer/hair_skin_bust/verify.py can compare it with the
    // clean SDK package on the same fixture. The driver sets the per-feature path.
    const QString capture = qEnvironmentVariable(shouldAssignHair == true ? "LUDUS_EDITOR_WORLD_CAPTURE_HAIR"
                                                                          : "LUDUS_EDITOR_WORLD_CAPTURE_SKIN");
    if (capture.isEmpty() == false)
    {
        REQUIRE(graphView->GetImage().save(capture) == true);
    }
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("The Infinite head triangle exports survive a World save and reopen", "[.volume-uv-world]")
{
    const QDir fixture(qEnvironmentVariable("LUDUS_VOLUME_UV_HEAD_DIRECTORY"));
    REQUIRE(fixture.exists(QStringLiteral("infinite-head-retessellated.gltf")) == true);
    constexpr int32 CAPTURE_EXTENT = 768;
    constexpr int32 TIMEOUT_MILLISECONDS = 120'000;
    constexpr float32 HALF_VIEW_WIDTH_METRES = 0.10f;
    constexpr float32 HEAD_TRANSLATION_METRES = 0.07945f;
    constexpr float32 CAMERA_DISTANCE_METRES = 0.30f;
    constexpr float32 NEAR_METRES = 0.02f;
    constexpr float32 FAR_METRES = 1;
    const QSize requestedExtent(CAPTURE_EXTENT, CAPTURE_EXTENT);
    const math::Vector3 eyeWorld{0, HEAD_TRANSLATION_METRES, CAMERA_DISTANCE_METRES};
    const math::Vector3 targetWorld{0, HEAD_TRANSLATION_METRES, 0};
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    REQUIRE(math::TryLookAt(eyeWorld, targetWorld, {0, 1, 0}, worldToView) == math::MathStatus::Success);
    REQUIRE(math::TryOrthographicReverseZ(-HALF_VIEW_WIDTH_METRES,
                                          HALF_VIEW_WIDTH_METRES,
                                          -HALF_VIEW_WIDTH_METRES,
                                          HALF_VIEW_WIDTH_METRES,
                                          NEAR_METRES,
                                          FAR_METRES,
                                          viewToClip) == math::MathStatus::Success);
    renderer::ViewDescription view;
    view.WorldToClip = viewToClip * worldToView;
    view.Depth = renderer::DepthConvention::ReverseZ;
    view.CameraPosition = eyeWorld;
    view.CameraForward = {0, 0, -1};

    rhi::Shutdown();
    QTemporaryDir project(fixture.filePath(QStringLiteral("world-project-XXXXXX")));
    REQUIRE(project.isValid() == true);
    const QDir root(QFileInfo(project.path()).canonicalFilePath());
    const QDir art(root.filePath(QStringLiteral("infinite-head")));
    REQUIRE(QDir().mkpath(art.path()) == true);
    const QStringList inputs{
        QStringLiteral("infinite-head-lit.gltf"),
        QStringLiteral("infinite-head-retessellated.gltf"),
        QStringLiteral("infinite-head.bin"),
        QStringLiteral("infinite-head-retessellated.bin"),
        QStringLiteral("Map-COL.jpg"),
        QStringLiteral("Infinite-Level_02_Tangent_SmoothUV.jpg"),
        QStringLiteral("LICENSE.txt"),
    };
    for (const QString& input : inputs)
    {
        REQUIRE(QFile::copy(fixture.filePath(input), art.filePath(input)) == true);
    }
    const auto waitFor = [](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
        }
        return isReady();
    };
    const auto exportScene = [&](const WorldDocument& document, const QString& label, RenderScene& outScene) {
        const QString scenePath = root.filePath(label + QStringLiteral(".luscn"));
        const QString manifestPath = root.filePath(label + QStringLiteral(".manifest.json"));
        QString error;
        const bool isExported =
            ExportCookedWorldScene(root.path(), document, scenePath, manifestPath, error, &outScene);
        INFO(error.toStdString());
        REQUIRE(isExported == true);
        REQUIRE(outScene.Objects.isEmpty() == false);
        QFile file(scenePath);
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        const QByteArray bytes = file.readAll();
        REQUIRE(bytes.isEmpty() == false);
        return bytes;
    };

    const auto capture = [&](const DeviceFixture& device, const QString& label, const RenderScene& scene) {
        ViewportRasterSource source;
        source.PackagePath = GetDefaultRenderGraphRuntime();
        ViewportRasterCapture raster;
        QSize extent;
        QString error;
        REQUIRE(raster.Load(device.Device, device.Surface, source, requestedExtent, extent, error) == true);
        REQUIRE(extent == requestedExtent);
        REQUIRE(raster.Begin(scene, view, error) == true);
        REQUIRE(waitFor([&]() { return raster.Service() != ViewportRasterPhase::Rendering; }) == true);
        INFO(raster.GetError().toStdString());
        REQUIRE(raster.GetPhase() == ViewportRasterPhase::Complete);
        const QImage image = raster.GetImage();
        REQUIRE(image.size() == extent);
        REQUIRE(image.pixelColor(extent.width() / 2, extent.height() / 2) != image.pixelColor(0, 0));
        REQUIRE(image.save(fixture.filePath(label + QStringLiteral(".png"))) == true);
        return image;
    };

    QImage sourceImage;
    for (const QString& name : {QStringLiteral("infinite-head-lit"), QStringLiteral("infinite-head-retessellated")})
    {
        INFO(name.toStdString());
        const QString savedLabel = name + QStringLiteral("-world");
        const QString reopenedLabel = name + QStringLiteral("-world-reopened");
        RenderScene savedScene;
        RenderScene reopenedScene;
        {
            RendererWorkspace workspace({});
            WorldWorkspace world;
            world.UseProjectGraph(workspace);
            workspace.SetPreviewSource(&world.GetRenderPreview());
            QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
                workspace.SetPreviewSource(&world.GetRenderPreview());
            });
            workspace.EnableWorldRendering();
            workspace.SetProject(root.path(), 1);
            world.SetProject(root.path(), 1);
            world.resize(requestedExtent);
            world.show();
            const QLabel* statusOrNull = world.findChild<QLabel*>(QStringLiteral("worldStatus"));
            REQUIRE(statusOrNull != nullptr);
            const QString path = root.filePath(name + QStringLiteral(".world.json"));
            REQUIRE(world.Create(path) == true);
            REQUIRE(world.ImportScene(art.filePath(name + QStringLiteral(".gltf"))) == true);
            const bool hasSettled = waitFor([&]() {
                workspace.ServicePreview();
                return world.CanSave() == true;
            });
            INFO(statusOrNull->text().toStdString());
            REQUIRE(hasSettled == true);
            REQUIRE(world.Document().SceneLevel().isEmpty() == false);
            REQUIRE(world.Save() == true);
            REQUIRE(waitFor([&]() {
                        workspace.ServicePreview();
                        return world.Dirty() == false;
                    }) == true);
            const QByteArray before = exportScene(world.Document(), savedLabel, savedScene);
            REQUIRE(world.Open(path) == true);
            const QByteArray reopened = exportScene(world.Document(), reopenedLabel, reopenedScene);
            CHECK(reopened == before);
            world.StopPreview();
            workspace.SetPreviewSource(nullptr);
        }

        // Give the offscreen device the RHI session after the World preview releases it.
        DeviceFixture device(MakeViewportDeviceDescription().Storage);
        REQUIRE(device.IsAvailable == true);
        const QImage beforeImage = capture(device, savedLabel, savedScene);
        const QImage reopenedImage = capture(device, reopenedLabel, reopenedScene);
        CHECK(reopenedImage == beforeImage);
        if (sourceImage.isNull() == true)
        {
            sourceImage = beforeImage;
        }
        else
        {
            CHECK(sourceImage != beforeImage);
        }
    }
    project.setAutoRemove(false);
}

// Same-World source of truth for the standalone hair/skin SDK qualification (#1400). Unlike the
// behavioural test above, this imports the bust, assigns both slots, SAVES the World and EXPORTS its
// cooked scene.luscn (the exact bytes the SDK app's SceneDefinition::Decode consumes) ONCE, with a
// manifest of the World and cooked-scene hashes. It then renders that exported composition through
// both packaged profiles with the Editor's offscreen raster capture (the Reference comparison's
// ViewportRasterCapture) at the saved camera and a fixed extent: forward-lit for hair, the
// clustered-deferred default for skin. verify.py sets LUDUS_BUST_EXPORT_DIRECTORY and compares these
// captures with the SDK app drawing the same scene.luscn. The capture view uses the SDK app's camera
// math, planes and extent (tests/sdk_consumer/hair_skin_bust/capture.cpp), recorded in the manifest.
TEST_CASE("The character bust World exports its cooked scene and matched captures", "[.sdk-hair-skin-bust-export]")
{
    namespace format = ludus::content::scene_format;
    const QString exportPath = qEnvironmentVariable("LUDUS_BUST_EXPORT_DIRECTORY");
    REQUIRE(exportPath.isEmpty() == false);
    const QDir output(exportPath);
    REQUIRE(QDir().mkpath(output.path()) == true);
    const QString scenePath = output.filePath(QStringLiteral("scene.luscn"));
    const QString manifestPath = output.filePath(QStringLiteral("scene.manifest.json"));
    // The SDK app renders a fixed 1600x1080 finite reverse-Z view with these planes; match it here.
    constexpr int32 CAPTURE_WIDTH = 1600;
    constexpr int32 CAPTURE_HEIGHT = 1080;
    constexpr uint64 CAPTURE_NEAR_MICROMETRES = 20'000;
    constexpr uint64 CAPTURE_FAR_MICROMETRES = 2'000'000;
    constexpr float32 MICROMETRES_PER_METRE = 1'000'000;
    constexpr int32 TIMEOUT_MILLISECONDS = 120000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QDir root(QFileInfo(project.path()).canonicalFilePath());
    const QDir bust(QDir(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT))
                        .filePath(QStringLiteral("tests/scenes/characters/infinite-head")));
    const QDir copy(root.filePath(QStringLiteral("infinite-head")));
    REQUIRE(QDir().mkpath(copy.path()) == true);
    for (const QString& file : bust.entryList(QDir::Files))
    {
        REQUIRE(QFile::copy(bust.filePath(file), copy.filePath(file)) == true);
    }
    RenderScene exported;
    QByteArray savedWorld;
    {
        RendererWorkspace workspace({});
        WorldWorkspace world;
        world.UseProjectGraph(workspace);
        workspace.SetPreviewSource(&world.GetRenderPreview());
        QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
            workspace.SetPreviewSource(&world.GetRenderPreview());
        });
        workspace.EnableWorldRendering();
        workspace.SetProject(root.path(), 1);
        world.SetProject(root.path(), 1);
        world.resize(1000, 700);
        world.show();
        const QString worldPath = root.filePath(QStringLiteral("bust.world.json"));
        REQUIRE(world.Create(worldPath) == true);
        // infinite-head-hair.gltf carries both the Skin and Hair material slots under a key and fill light.
        REQUIRE(world.ImportScene(copy.filePath(QStringLiteral("infinite-head-hair.gltf"))) == true);
        const auto waitFor = [&](const auto& isReady) {
            QElapsedTimer timer;
            timer.start();
            while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
            {
                QTest::qWait(1);
                workspace.ServicePreview();
            }
            return isReady();
        };
        const auto source = [&world]() -> RenderPreview& { return world.GetRenderPreview(); };
        REQUIRE(waitFor([&]() { return world.CanSave() == true; }) == true);
        world.ResumePreview();
        REQUIRE(waitFor([&]() { return source().Scene().Objects.isEmpty() == false; }) == true);
        const auto findSlot = [&](std::string_view name) {
            QString slot;
            for (const PreviewObject& object : source().Scene().Objects)
            {
                const ludus::resources::SceneMaterial* materialOrNull =
                    GetSceneObjectMaterialOrNull(source().Scene(), object.Id);
                if (materialOrNull != nullptr && materialOrNull->Name.View() == name)
                {
                    slot = object.Id;
                }
            }
            return slot;
        };
        const QString hairSlot = findSlot("Hair");
        const QString skinSlot = findSlot("Skin");
        REQUIRE(hairSlot.isEmpty() == false);
        REQUIRE(skinSlot.isEmpty() == false);
        // Assign both typed materials, exactly as Make Hair Card / Make Skin do. Selecting an entity does
        // not move the camera, so the saved start view stays the imported one.
        // The material model names the Assign action, so the two strings are not interchangeable.
        const auto assignSlot = [&](const QString& slot, format::MaterialModel expected) {
            const QString button = expected == format::MaterialModel::Skin ? QStringLiteral("worldAssignSkin")
                                                                           : QStringLiteral("worldAssignHairCard");
            REQUIRE(world.SelectEntity(slot) == true);
            QAction* assignOrNull = world.findChild<QAction*>(button);
            REQUIRE(assignOrNull != nullptr);
            assignOrNull->trigger();
            REQUIRE(waitFor([&]() {
                        const ludus::resources::SceneMaterial* materialOrNull =
                            GetSceneObjectMaterialOrNull(source().Scene(), slot);
                        return materialOrNull != nullptr && materialOrNull->Scattering.Model == expected;
                    }) == true);
        };
        assignSlot(skinSlot, format::MaterialModel::Skin);
        assignSlot(hairSlot, format::MaterialModel::HairCard);

        // The imported start view looks at the bust's back, away from the key and fill lights. Store the lit
        // face as the start view through the View menu, as a user would: Front, back to Perspective, then
        // Set start view from this view.
        LevelWorkspace* levelOrNull = world.findChild<LevelWorkspace*>();
        REQUIRE(levelOrNull != nullptr);
        RenderPreview& level = levelOrNull->GetRenderPreview();
        level.SetAxisView(EditorAxisView::Front);
        level.SetOrthographic(false);
        PreviewStartView front;
        REQUIRE(level.TryDescribeStartView(front) == true);
        REQUIRE(front.EyeWorld.Z > front.TargetWorld.Z);
        QAction& saveStartView = levelOrNull->GetViewport().GetStartViewSaveAction();
        REQUIRE(waitFor([&]() { return saveStartView.isVisible() == true && saveStartView.isEnabled() == true; }) ==
                true);
        saveStartView.trigger();
        REQUIRE(waitFor([&]() {
                    PreviewStartView stored;
                    return TryParseStartView(world.Document().SceneLevel().value(QStringLiteral("camera")).toObject(),
                                             stored) == true &&
                           stored.EyeWorld.Z > stored.TargetWorld.Z && world.CanSave() == true;
                }) == true);

        // Save the World once and export its cooked scene (one scene.luscn with both slots) for the SDK app.
        // A World with a scene level validates assets on a worker first, so Save returns pending; pump
        // until the document is no longer dirty (the write completed).
        REQUIRE(world.Save() == true);
        REQUIRE(waitFor([&]() { return world.Dirty() == false; }) == true);
        QString exportError;
        const bool isExported =
            ExportCookedWorldScene(root.path(), world.Document(), scenePath, manifestPath, exportError, &exported);
        INFO(exportError.toStdString());
        REQUIRE(isExported == true);
        QFile saved(worldPath);
        REQUIRE(saved.open(QIODevice::ReadOnly) == true);
        savedWorld = saved.readAll();
        world.StopPreview();
        workspace.SetPreviewSource(nullptr);
        rhi::Shutdown();
    }

    // Identities: the exported packet and the saved World file are the ones the manifest names.
    QFile manifestFile(manifestPath);
    REQUIRE(manifestFile.open(QIODevice::ReadOnly) == true);
    QJsonObject manifest = QJsonDocument::fromJson(manifestFile.readAll()).object();
    manifestFile.close();
    QFile sceneFile(scenePath);
    REQUIRE(sceneFile.open(QIODevice::ReadOnly) == true);
    const QString sceneDigest =
        QString::fromLatin1(QCryptographicHash::hash(sceneFile.readAll(), QCryptographicHash::Sha256).toHex());
    CHECK(sceneDigest == manifest.value(QStringLiteral("sceneSha256")).toString());
    QSaveFile worldCopy(output.filePath(QStringLiteral("bust.world.json")));
    REQUIRE(worldCopy.open(QIODevice::WriteOnly) == true);
    REQUIRE(worldCopy.write(savedWorld) == savedWorld.size());
    REQUIRE(worldCopy.commit() == true);
    manifest.insert(QStringLiteral("savedWorldSha256"),
                    QString::fromLatin1(QCryptographicHash::hash(savedWorld, QCryptographicHash::Sha256).toHex()));
    REQUIRE(exported.Definition != nullptr);

    // The capture view: the SDK app's MakeCamera at the exported packet's saved camera.
    const ludus::resources::SceneDefinition& definition = *exported.Definition;
    renderer::ViewDescription view;
    math::Matrix4 viewToClip;
    math::Matrix4 worldToView;
    math::Vector3 forward;
    REQUIRE(math::TryPerspectiveReverseZ(definition.VerticalFov,
                                         static_cast<float32>(CAPTURE_WIDTH) / static_cast<float32>(CAPTURE_HEIGHT),
                                         static_cast<float32>(CAPTURE_NEAR_MICROMETRES) / MICROMETRES_PER_METRE,
                                         static_cast<float32>(CAPTURE_FAR_MICROMETRES) / MICROMETRES_PER_METRE,
                                         viewToClip) == math::MathStatus::Success);
    REQUIRE(math::TryLookAt(definition.Eye, definition.Target, definition.Up, worldToView) ==
            math::MathStatus::Success);
    REQUIRE(math::TryNormalize(definition.Target - definition.Eye, forward) == math::MathStatus::Success);
    view.WorldToClip = viewToClip * worldToView;
    view.Depth = renderer::DepthConvention::ReverseZ;
    view.CameraPosition = definition.Eye;
    view.CameraForward = forward;
    manifest.insert(QStringLiteral("captureView"),
                    QJsonObject{{QStringLiteral("width"), CAPTURE_WIDTH},
                                {QStringLiteral("height"), CAPTURE_HEIGHT},
                                {QStringLiteral("nearMicrometres"), static_cast<qint64>(CAPTURE_NEAR_MICROMETRES)},
                                {QStringLiteral("farMicrometres"), static_cast<qint64>(CAPTURE_FAR_MICROMETRES)},
                                {QStringLiteral("depth"), QStringLiteral("reverse-z")}});

    // Render the one exported composition through each packaged profile on a fresh viewport device.
    DeviceFixture device(MakeViewportDeviceDescription().Storage);
    REQUIRE(device.IsAvailable == true);
    struct ProfileCapture final
    {
        const char* Feature;
        QString PackagePath;
    };
    const ProfileCapture profiles[] = {
        {"hair", QStringLiteral(LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE)},
        {"skin", GetDefaultRenderGraphRuntime()},
    };
    QJsonObject captures;
    for (const ProfileCapture& profile : profiles)
    {
        INFO(profile.Feature);
        ViewportRasterSource rasterSource;
        rasterSource.PackagePath = profile.PackagePath;
        ViewportRasterCapture capture;
        QSize extent;
        QString error;
        const bool isLoaded = capture.Load(device.Device,
                                           device.Surface,
                                           rasterSource,
                                           QSize(CAPTURE_WIDTH, CAPTURE_HEIGHT),
                                           extent,
                                           error);
        INFO(error.toStdString());
        REQUIRE(isLoaded == true);
        REQUIRE(extent == QSize(CAPTURE_WIDTH, CAPTURE_HEIGHT));
        REQUIRE(capture.Begin(exported, view, error) == true);
        QElapsedTimer timer;
        timer.start();
        ViewportRasterPhase phase = capture.GetPhase();
        while (phase == ViewportRasterPhase::Rendering && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            phase = capture.Service();
        }
        INFO(capture.GetError().toStdString());
        REQUIRE(phase == ViewportRasterPhase::Complete);
        CHECK(capture.GetRenderedPackagePath() == profile.PackagePath);
        CHECK(capture.WasStillAccumulating() == false);
        const QImage image = capture.GetImage().convertToFormat(QImage::Format_RGBA8888);
        REQUIRE(image.size() == QSize(CAPTURE_WIDTH, CAPTURE_HEIGHT));
        const QString name = QStringLiteral("editor-%1.png").arg(QLatin1StringView(profile.Feature));
        REQUIRE(image.save(output.filePath(name)) == true);
        QFile package(profile.PackagePath);
        REQUIRE(package.open(QIODevice::ReadOnly) == true);
        captures.insert(
            QLatin1StringView(profile.Feature),
            QJsonObject{
                {QStringLiteral("image"), name},
                {QStringLiteral("package"), QFileInfo(profile.PackagePath).fileName()},
                {QStringLiteral("packageSha256"),
                 QString::fromLatin1(QCryptographicHash::hash(package.readAll(), QCryptographicHash::Sha256).toHex())},
                {QStringLiteral("frames"), static_cast<qint64>(capture.GetFrameCount())}});
    }
    manifest.insert(QStringLiteral("captures"), captures);
    QSaveFile updated(manifestPath);
    REQUIRE(updated.open(QIODevice::WriteOnly) == true);
    const QByteArray manifestBytes = QJsonDocument(manifest).toJson(QJsonDocument::Indented);
    REQUIRE(updated.write(manifestBytes) == manifestBytes.size());
    REQUIRE(updated.commit() == true);
}

#if defined(LUDUS_EDITOR_WORLD_DEMO)
TEST_CASE("Graph output menu offers built-in debug views drawn by the World preview",
          "[editor][render-graph][world-graph][shading]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const std::string_view level = ludus::world_demo::ExampleLevel();
    const QString path = QFileInfo(WriteBytes(project,
                                              QStringLiteral("room.world.json"),
                                              QByteArray(level.data(), static_cast<qsizetype>(level.size()))))
                             .canonicalFilePath();
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Open(path) == true);
    world.ResumePreview();
    QWidget* viewport = world.findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    WorldGraphView* graphView = viewport->findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        return isReady();
    };
    const bool hasGraphFrame = waitFor([&]() {
        const RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
        return graphView->GetImage().isNull() == false ||
               (graphOrNull != nullptr && graphOrNull->HasGpuFrame() == true);
    });
    INFO(workspace.GetStatusText().toStdString());
    INFO(workspace.GetRenderProblem().toStdString());
    REQUIRE(hasGraphFrame == true);
    RenderPreview& preview = world.GetRenderPreview();
    const PreviewShading original = preview.GetShading();
    QComboBox* targets = viewport->findChild<QComboBox*>(QStringLiteral("worldGraphTargets"));
    REQUIRE(targets != nullptr);
    // Every built-in debug view follows the graph's own outputs, named and explained.
    QStringList debugItems;
    for (int32 i = 0; i < targets->count(); ++i)
    {
        if (targets->itemText(i).startsWith(QStringLiteral("Debug: ")) == true)
        {
            debugItems.append(targets->itemText(i));
            CHECK(targets->itemData(i, Qt::ToolTipRole).toString().contains(QStringLiteral(" — ")) == true);
        }
    }
    usize expectedCount = 0;
    for (usize i = 0; i < PREVIEW_SHADING_COUNT; ++i)
    {
        expectedCount += IsPreviewGraphDebugView(static_cast<PreviewShading>(i)) == true ? 1U : 0U;
    }
    CHECK(static_cast<usize>(debugItems.size()) == expectedCount);
    CHECK(debugItems.contains(QStringLiteral("Debug: Albedo")) == true);
    CHECK(debugItems.contains(QStringLiteral("Debug: Normal")) == true);
    CHECK(debugItems.contains(QStringLiteral("Debug: Wireframe")) == true);
    CHECK(debugItems.contains(QStringLiteral("Debug: Opaque Wireframe")) == true);
    const int32 baselineIndex = targets->findText(QStringLiteral("Raster: Lit"));
    const int32 trialIndex = targets->findText(QStringLiteral("Raster: Clear coat (experimental)"));
    REQUIRE(baselineIndex >= 0);
    REQUIRE(trialIndex >= 0);
    targets->setCurrentIndex(baselineIndex);
    CHECK(preview.GetShading() == PreviewShading::Lit);
    targets->setCurrentIndex(trialIndex);
    CHECK(preview.GetShading() == PreviewShading::ClearCoatTrial);
    CHECK(preview.IsBuiltInViewShown() == true);
    targets->setCurrentIndex(0);
    CHECK(preview.GetShading() == original);
    const auto selectDebugView = [&](PreviewShading shading) {
        const int32 index = targets->findText(QStringLiteral("Debug: %1").arg(GetPreviewShadingName(shading)));
        REQUIRE(index >= 0);
        targets->setCurrentIndex(index);
    };
    // Optional render evidence: the preview's displayed debug frame of the example level.
    const QString shotDirectory = qEnvironmentVariable("LUDUS_VIEWPORT_DEBUG_SHOTS");
    const auto saveShot = [&](PreviewShading shading) {
        if (shotDirectory.isEmpty() == true)
        {
            return;
        }
        REQUIRE(waitFor([&]() { return preview.HasPendingFrame(); }) == true);
        renderer::ViewportFrame frame;
        renderer::ViewportImage image;
        REQUIRE(preview.TakeFrame(frame, image) == true);
        OffscreenFrameReader reader;
        REQUIRE(reader.Begin(preview.GetDevice(), image.Texture, image.Width, image.Height) == true);
        OffscreenReadStatus status = OffscreenReadStatus::Pending;
        REQUIRE(waitFor([&]() {
                    static_cast<void>(rhi::PollLifetime(preview.GetDevice()));
                    status = reader.Poll();
                    return status != OffscreenReadStatus::Pending;
                }) == true);
        REQUIRE(status == OffscreenReadStatus::Complete);
        const QString name = QStringLiteral("%1/world-%2.png").arg(shotDirectory, GetPreviewShadingKey(shading));
        CHECK(reader.TakeImage().save(name) == true);
        preview.ReleaseFrame(frame);
    };
    PreviewShading chosen = PreviewShading::Solid;
    CHECK(graphView->TryGetDebugView(chosen) == false);
    // A debug view hands frame production to the World preview, which draws that shading itself.
    selectDebugView(PreviewShading::Normal);
    REQUIRE(graphView->TryGetDebugView(chosen) == true);
    CHECK(chosen == PreviewShading::Normal);
    CHECK(preview.GetShading() == PreviewShading::Normal);
    CHECK(preview.IsBuiltInViewShown() == true);
    // Saved navigation keeps the earlier shading; a debug view chosen here is not persisted.
    CHECK(preview.Navigation().value(QStringLiteral("shading")).toString() == GetPreviewShadingKey(original));
    // The graph image no longer covers the viewport, as during ray path inspection.
    CHECK(graphView->isHidden() == true);
    // The status names the shading only after the preview drew a frame with it.
    REQUIRE(waitFor([&]() {
                return preview.Status().contains(GetPreviewShadingStatus(PreviewShading::Normal)) == true;
            }) == true);
    saveShot(PreviewShading::Normal);
    // Switching between debug views keeps the preview in charge; Wireframe draws edges when the device can.
    selectDebugView(PreviewShading::Wireframe);
    CHECK(preview.GetShading() == PreviewShading::Wireframe);
    CHECK(preview.IsBuiltInViewShown() == true);
    REQUIRE(waitFor([&]() {
                return preview.Status().contains(GetPreviewShadingStatus(PreviewShading::Wireframe)) == true ||
                       preview.Status().contains(QStringLiteral("line rasterization")) == true;
            }) == true);
    saveShot(PreviewShading::Wireframe);
    selectDebugView(PreviewShading::OpaqueWireframe);
    REQUIRE(graphView->TryGetDebugView(chosen) == true);
    CHECK(chosen == PreviewShading::OpaqueWireframe);
    CHECK(preview.GetShading() == chosen);
    REQUIRE(waitFor([&]() { return preview.Status().contains(GetPreviewShadingStatus(chosen)) == true; }) == true);
    saveShot(chosen);
    // The graph's final output returns frame production to the graph and restores the earlier shading.
    targets->setCurrentIndex(0);
    CHECK(preview.Navigation().value(QStringLiteral("shading")).toString() == GetPreviewShadingKey(original));
    CHECK(graphView->TryGetDebugView(chosen) == false);
    CHECK(preview.IsBuiltInViewShown() == false);
    CHECK(preview.GetShading() == original);
    const RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    CHECK(graphView->isHidden() == graphOrNull->HasGpuFrame());
    // Moving between graph outputs leaves the preview's shading alone.
    REQUIRE(targets->count() > 1);
    targets->setCurrentIndex(1);
    CHECK(preview.GetShading() == original);
    CHECK(preview.IsBuiltInViewShown() == false);
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}
#endif

TEST_CASE("DDGI resolves continuous bounce near a brightly lit floor", "[editor][render-graph][preview][ddgi]")
{
    DeviceFixture device(MakeViewportDeviceDescription().Storage, true);
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    renderer::RenderGraphRenderer automatic;
    REQUIRE(renderer::SelectRenderGraphRenderer(device.Device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    if (automatic != renderer::RenderGraphRenderer::HardwareRayTracing)
    {
        SKIP("[capability-unavailable:inline-ray-queries] DDGI needs native inline ray queries");
    }

    RenderScene scene = MakeScene({.7F, .7F, .7F, 1});
    scene.Lit = true;
    PreviewMesh& mesh = scene.Meshes[0];
    mesh.Positions = {{-4, -1, 0}, {4, -1, 0}, {4, 2, 0}, {-4, 2, 0}, {-4, -1, 0}, {-4, -1, 4}, {4, -1, 4}, {4, -1, 0}};
    mesh.Indices = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    mesh.Normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}};
    scene.AuthoredLights.Count = 1;
    scene.AuthoredLights.Lights[0] =
    {
        .SourceId = 1,
        .Kind = renderer::LightKind::Point,
        .Intensity = 8,
        .Position = {-.5F, -.95F, 1.4F},
        .Range = 4,
    };

    renderer::ViewDescription view;
    view.OrthographicCamera = true;
    view.CameraPosition = {0, 0, 6};
    view.WorldToClip.Columns[0].X = .5F;
    view.WorldToClip.Columns[1].Y = .8F;
    view.WorldToClip.Columns[2].Z = -.1F;
    view.WorldToClip.Columns[3].Z = .75F;
    view.DiffuseBounce = renderer::ScreenSpaceDiffuse::DynamicProbes;
    view.LightingView = renderer::DeferredLightingView::IndirectDiffuse;

    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment());
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    const QSize extent(384, 288);
    preview.SetReferenceSize(extent);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    INFO(preview.GetPresentedIndirectDiffuseStatus().toStdString());
    REQUIRE(preview.GetPresentedIndirectDiffuseStatus().contains(QStringLiteral("DDGI is active")) == true);
    const QImage image = preview.GetImage();
    REQUIRE(image.size() == extent);

    // A strip entirely inside the flat, untextured wall, just above the floor.
    constexpr int32 TOP_PIXEL = 210;
    constexpr int32 BOTTOM_PIXEL = 255;
    constexpr int32 SIDE_MARGIN_PIXELS = 40;
    constexpr int32 MIN_PEAK_CODE = 10;
    constexpr int32 MAX_ADJACENT_STEP_CODES = 8;
    int32 peak = 0;
    int32 jump = 0;
    for (int32 y = TOP_PIXEL; y < BOTTOM_PIXEL; ++y)
    {
        for (int32 x = SIDE_MARGIN_PIXELS; x < extent.width() - SIDE_MARGIN_PIXELS; ++x)
        {
            const int32 value = image.pixelColor(x, y).red();
            peak = math::Max(peak, value);
            jump = math::Max(jump, qAbs(value - image.pixelColor(x + 1, y).red()));
            jump = math::Max(jump, qAbs(value - image.pixelColor(x, y + 1).red()));
        }
    }
    CAPTURE(peak, jump);
    CHECK(peak >= MIN_PEAK_CODE);
    CHECK(jump <= MAX_ADJACENT_STEP_CODES);

    // Thanks to Rasmus Rønn Nielsen, Scaling Realtime Global Illumination Across Every Device,
    // GPC 2026, slides 35–43 and 79–82 (https://graphicsprogrammingconference.com/archive/2026/).
    // Projected patch coverage can change with the camera. Use our fixed world-space field as
    // a control: changing magnification must preserve the bounce at matching wall points.
    constexpr int32 ZOOM = 3;
    constexpr int32 MAX_MATCH_ERROR_CODES = 1; // Allow rounding across an 8-bit display threshold.
    renderer::ViewDescription zoomed = view;
    zoomed.WorldToClip.Columns[0].X *= ZOOM;
    zoomed.WorldToClip.Columns[1].Y *= ZOOM;
    // Keep the bottom edge at clip y = -1 so the strip above the floor stays in view.
    zoomed.WorldToClip.Columns[3].Y = ZOOM - 1;
    zoomed.CameraPosition.Y = -zoomed.WorldToClip.Columns[3].Y / zoomed.WorldToClip.Columns[1].Y;
    preview.SetCamera(zoomed, 2);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 2; }) == true);
    REQUIRE(preview.GetPresentedIndirectDiffuseStatus().contains(QStringLiteral("DDGI is active")) == true);
    const QImage& detail = preview.GetImage();
    REQUIRE(detail.size() == extent);

    // An odd zoom puts each original pixel centre at the centre of its magnified block.
    const int32 cropWidth = extent.width() / ZOOM;
    const int32 leftPixel = (extent.width() - cropWidth) / 2;
    const int32 topPixel = extent.height() - extent.height() / ZOOM;
    int32 matchError = 0;
    int32 screenChange = 0;
    for (int32 y = TOP_PIXEL; y < BOTTOM_PIXEL; ++y)
    {
        const int32 detailY = (y - topPixel) * ZOOM + ZOOM / 2;
        for (int32 x = leftPixel; x < leftPixel + cropWidth; ++x)
        {
            const int32 detailX = (x - leftPixel) * ZOOM + ZOOM / 2;
            const int32 value = detail.pixelColor(detailX, detailY).red();
            matchError = math::Max(matchError, qAbs(value - image.pixelColor(x, y).red()));
            screenChange = math::Max(screenChange, qAbs(value - image.pixelColor(detailX, detailY).red()));
        }
    }
    CAPTURE(matchError, screenChange);
    CHECK(screenChange > MAX_MATCH_ERROR_CODES);
    CHECK(matchError <= MAX_MATCH_ERROR_CODES);
    preview.Detach();
}

TEST_CASE("DDGI presents a selected World through the editor viewport", "[.ddgi-room]")
{
    const QString root = qEnvironmentVariable("LUDUS_DDGI_PROJECT");
    const QString path = QDir(root).filePath(qEnvironmentVariable("LUDUS_DDGI_WORLD"));
    const QDir output(qEnvironmentVariable("LUDUS_DDGI_OUTPUT"));
    REQUIRE(root.isEmpty() == false);
    REQUIRE(QFileInfo(path).isFile() == true);
    REQUIRE(qEnvironmentVariableIsSet("LUDUS_DDGI_OUTPUT") == true);
    REQUIRE(output.exists() == true);
    rhi::Shutdown();
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(root, 1);
    world.SetProject(root, 1);
    world.resize(1600, 960);
    world.show();
    REQUIRE(world.Open(path) == true);
    world.ResumePreview();
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    // Both viewports share the graph, but each output picker changes only its own camera.
    PreviewViewport* viewportOrNull = nullptr;
    for (PreviewViewport* viewport : world.findChildren<PreviewViewport*>())
    {
        if (viewport->isVisible() == true)
        {
            REQUIRE(viewportOrNull == nullptr);
            viewportOrNull = viewport;
        }
    }
    REQUIRE(viewportOrNull != nullptr);
    QComboBox* targetsOrNull = viewportOrNull->findChild<QComboBox*>(QStringLiteral("worldGraphTargets"));
    QAction* trialOrNull = viewportOrNull->findChild<QAction*>(QStringLiteral("viewportDynamicGiAction"));
    REQUIRE(targetsOrNull != nullptr);
    REQUIRE(trialOrNull != nullptr);
    uint64 revision = 0;
    const auto capture = [&](const QString& name,
                             renderer::ScreenSpaceDiffuse bounce,
                             renderer::DeferredLightingView view,
                             qsizetype expectedLights = -1) {
        QElapsedTimer timer;
        timer.start();
        constexpr int32 TIMEOUT_MILLISECONDS = 60000;
        renderer::ViewDescription presented;
        while (timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
            const uint64 presentedRevision = previewOrNull->GetPresentedRevision();
            // Both ordinary frames must include the current probe bake, even if the
            // first drawable frame after opening or relighting arrived before it.
            if (bounce == renderer::ScreenSpaceDiffuse::Off)
            {
                const WorldProbeBakeStatus status = world.GetRenderPreview().GetProbeBakeStatus();
                const QSharedPointer<const WorldSurfaceBake> bake = world.GetRenderPreview().GetSurfaceBake();
                if (status == WorldProbeBakeStatus::Queued || status == WorldProbeBakeStatus::Baking ||
                    (status == WorldProbeBakeStatus::Ready &&
                     (bake.isNull() == true || previewOrNull->GetPublishedLighting().BakeKey != bake->LightingKey)))
                {
                    continue;
                }
            }
            // Scene assembly can expose an intermediate redraw of the previous light list.
            if (presentedRevision > revision && presentedRevision == previewOrNull->GetReport().LatestSceneRevision &&
                (expectedLights < 0 || previewOrNull->GetExtractionLights().size() == expectedLights) &&
                previewOrNull->TryGetPresentedView(presented) == true && presented.DiffuseBounce == bounce &&
                presented.LightingView == view && previewOrNull->GetImage().isNull() == false)
            {
                break;
            }
        }
        INFO(previewOrNull->GetStatus().toStdString());
        REQUIRE(timer.elapsed() < TIMEOUT_MILLISECONDS);
        revision = previewOrNull->GetPresentedRevision();
        const QImage image = previewOrNull->GetImage();
        REQUIRE(image.save(output.filePath(name + QStringLiteral(".png"))) == true);
        return image;
    };
    const QImage baseline =
        capture(QStringLiteral("baseline"), renderer::ScreenSpaceDiffuse::Off, renderer::DeferredLightingView::Final);
    REQUIRE(trialOrNull->isEnabled() == true);
    trialOrNull->trigger();
    const QImage combined = capture(QStringLiteral("combined"),
                                    renderer::ScreenSpaceDiffuse::DynamicProbes,
                                    renderer::DeferredLightingView::Final);
    REQUIRE(combined != baseline);
    const int32 indirect = targetsOrNull->findText(QStringLiteral("Lighting: DDGI"));
    REQUIRE(indirect >= 0);
    targetsOrNull->setCurrentIndex(indirect);
    REQUIRE(world.GetRenderPreview().GetLightingView() == renderer::DeferredLightingView::IndirectDiffuse);
    const QImage bounce = capture(QStringLiteral("indirect"),
                                  renderer::ScreenSpaceDiffuse::DynamicProbes,
                                  renderer::DeferredLightingView::IndirectDiffuse);
    REQUIRE(previewOrNull->GetPresentedIndirectDiffuseStatus().contains(QStringLiteral("DDGI is active")) == true);
    REQUIRE(bounce != combined);
    QTreeWidget* lightsOrNull = world.findChild<QTreeWidget*>(QStringLiteral("worldLights"));
    REQUIRE(lightsOrNull != nullptr);
    REQUIRE(lightsOrNull->topLevelItemCount() > 0);
    const QString lightName = qEnvironmentVariable("LUDUS_DDGI_LIGHT", lightsOrNull->topLevelItem(0)->text(0));
    const auto findLight = [&]() {
        const QList<QTreeWidgetItem*> items = lightsOrNull->findItems(lightName, Qt::MatchExactly);
        REQUIRE(items.size() == 1);
        return items.front();
    };
    REQUIRE(findLight()->checkState(0) == Qt::Checked);
    const qsizetype lightCount = previewOrNull->GetExtractionLights().size();
    REQUIRE(lightCount > 0);
    findLight()->setCheckState(0, Qt::Unchecked);
    const QImage dark = capture(QStringLiteral("key-off"),
                                renderer::ScreenSpaceDiffuse::DynamicProbes,
                                renderer::DeferredLightingView::IndirectDiffuse,
                                lightCount - 1);
    REQUIRE(dark != bounce);
    REQUIRE(lightsOrNull->topLevelItemCount() > 0);
    findLight()->setCheckState(0, Qt::Checked);
    const QImage relit = capture(QStringLiteral("key-on"),
                                 renderer::ScreenSpaceDiffuse::DynamicProbes,
                                 renderer::DeferredLightingView::IndirectDiffuse,
                                 lightCount);
    REQUIRE(relit == bounce);
    targetsOrNull->setCurrentIndex(0);
    trialOrNull->trigger();
    const QImage restored =
        capture(QStringLiteral("restored"), renderer::ScreenSpaceDiffuse::Off, renderer::DeferredLightingView::Final);
    CHECK(restored == baseline);
    trialOrNull->trigger();
    REQUIRE(capture(QStringLiteral("reenabled"),
                    renderer::ScreenSpaceDiffuse::DynamicProbes,
                    renderer::DeferredLightingView::Final) == combined);
    world.GetRenderPreview().Orbit(20, 0);
    REQUIRE(capture(QStringLiteral("orbit"),
                    renderer::ScreenSpaceDiffuse::DynamicProbes,
                    renderer::DeferredLightingView::Final) != combined);
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("Graph output menu offers the deferred resolve's lighting views", "[editor][render-graph][world-graph]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    // A default World with a cube and one named point light.
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument document;
    REQUIRE(document.LoadSchema(schema, error) == true);
    REQUIRE(document.New(error) == true);
    const identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    QString cube;
    QString lamp;
    REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Cube"), cube, error) == true);
    REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Point Light"), lamp, error) == true);
    const QJsonObject lampEntity = document.Entity(lamp);
    REQUIRE(document.Edit(lamp,
                          lampEntity.value(QStringLiteral("components")).toObject(),
                          QStringLiteral("Desk lamp"),
                          error) == true);
    const QString path =
        QFileInfo(WriteBytes(project, QStringLiteral("lamp.world.json"), document.Encode())).canonicalFilePath();
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Open(path) == true);
    world.ResumePreview();
    QWidget* viewport = world.findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    WorldGraphView* graphView = viewport->findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        return isReady();
    };
    REQUIRE(waitFor([&]() { return graphView->GetImage().isNull() == false; }) == true);
    RenderPreview& preview = world.GetRenderPreview();
    QComboBox* targets = viewport->findChild<QComboBox*>(QStringLiteral("worldGraphTargets"));
    REQUIRE(targets != nullptr);
    // The engine default graph resolves through the clustered deferred pass, so its lighting views follow the
    // built-in debug views, each explained.
    const QStringList terms{QStringLiteral("Direct lights"),
                            QStringLiteral("Sky diffuse"),
                            QStringLiteral("Sky specular"),
                            QStringLiteral("Area lights"),
                            QStringLiteral("Aerial perspective"),
                            QStringLiteral("Dominant light"),
                            QStringLiteral("Sky visibility")};
    for (const QString& term : terms)
    {
        const int32 index = targets->findText(QStringLiteral("Lighting: %1").arg(term));
        INFO(term.toStdString());
        REQUIRE(index >= 0);
        CHECK(targets->itemData(index, Qt::ToolTipRole).toString().isEmpty() == false);
    }
    CHECK(preview.GetLightingView() == renderer::DeferredLightingView::Final);

    // Choosing a lighting view keeps the graph drawing and hands the view to the graph camera.
    const uint64 presented = graphView->GetPresentedFrames();
    targets->setCurrentIndex(targets->findText(QStringLiteral("Lighting: Sky visibility")));
    CHECK(preview.GetLightingView() == renderer::DeferredLightingView::SkyVisibility);
    CHECK(preview.GetLightingViewSourceId() == 0);
    PreviewShading chosen = PreviewShading::Solid;
    CHECK(graphView->TryGetDebugView(chosen) == false);
    CHECK(graphView->isHidden() == false);
    REQUIRE(waitFor([&]() { return graphView->GetPresentedFrames() > presented; }) == true);

    // The dominant-light view names its colours: the sky, the area lights and every analytic light.
    targets->setCurrentIndex(targets->findText(QStringLiteral("Lighting: Dominant light")));
    QLabel* legend = graphView->findChild<QLabel*>(QStringLiteral("worldGraphLightingLegend"));
    REQUIRE(legend != nullptr);
    CHECK(legend->isHidden() == false);
    CHECK(legend->text().contains(QStringLiteral("Sky")) == true);
    CHECK(legend->text().contains(QStringLiteral("Area lights")) == true);

    CHECK(legend->text().contains(QStringLiteral("Desk lamp")) == true);

    // The light has its own contribution and shadow coverage entries, named as in the World's Lights list.
    const int32 lampLight = targets->findText(QStringLiteral("Light: Desk lamp"));
    REQUIRE(lampLight >= 0);
    targets->setCurrentIndex(lampLight);
    CHECK(preview.GetLightingView() == renderer::DeferredLightingView::Light);
    CHECK(preview.GetLightingViewSourceId() == ComputeEntitySourceId(lamp));
    const int32 lampCoverage = targets->findText(QStringLiteral("Shadow coverage: Desk lamp"));
    REQUIRE(lampCoverage >= 0);
    targets->setCurrentIndex(lampCoverage);
    CHECK(preview.GetLightingView() == renderer::DeferredLightingView::ShadowCoverage);
    CHECK(preview.GetLightingViewSourceId() == ComputeEntitySourceId(lamp));
    CHECK(legend->isHidden() == true);

    // The final output returns the graph camera to ordinary shading.
    targets->setCurrentIndex(0);
    CHECK(preview.GetLightingView() == renderer::DeferredLightingView::Final);
    CHECK(preview.GetLightingViewSourceId() == 0);
    CHECK(legend->isHidden() == true);

    const int32 diffuse = targets->findText(QStringLiteral("Lighting: Screen-space diffuse GI"));
    REQUIRE(diffuse >= 0);
    QAction* trialOrNull = viewport->findChild<QAction*>(QStringLiteral("viewportScreenSpaceGiAction"));
    REQUIRE(trialOrNull != nullptr);
    targets->setCurrentIndex(diffuse);
    CHECK(preview.GetLightingView() == renderer::DeferredLightingView::IndirectDiffuse);
    CHECK(graphView->TryGetDebugView(chosen) == false);
    CHECK(trialOrNull->isEnabled() == true);
    const QLabel* statusOrNull = graphView->findChild<QLabel*>(QStringLiteral("worldGraphStatus"));
    REQUIRE(statusOrNull != nullptr);
    REQUIRE(waitFor([&]() { return statusOrNull->text().contains(QStringLiteral("Screen-space GI is off")); }) == true);
    trialOrNull->trigger();
    REQUIRE(waitFor([&]() {
                const QString status = statusOrNull->text();
                return status.contains(QStringLiteral("Screen-space diffuse GI is active")) ||
                       status.contains(QStringLiteral("Screen-space GI is unavailable"));
            }) == true);
    const int32 lightCount =
        targets->findText(QStringLiteral("Debug: %1").arg(GetPreviewShadingName(PreviewShading::LightCount)));
    REQUIRE(lightCount >= 0);
    targets->setCurrentIndex(lightCount);
    CHECK(preview.IsBuiltInViewShown() == true);
    CHECK(statusOrNull->text().contains(QStringLiteral("Screen-space")) == false);
    targets->setCurrentIndex(0);
    CHECK(trialOrNull->isChecked() == true);
    CHECK(statusOrNull->text().contains(QStringLiteral("Screen-space")) == false);
    CHECK(preview.GetLightingView() == renderer::DeferredLightingView::Final);
    QAction* dynamicOrNull = viewport->findChild<QAction*>(QStringLiteral("viewportDynamicGiAction"));
    REQUIRE(dynamicOrNull != nullptr);
    REQUIRE(dynamicOrNull->isEnabled() == true);
    dynamicOrNull->trigger();
    CHECK(dynamicOrNull->isChecked() == true);
    CHECK(trialOrNull->isChecked() == false);
    CHECK(targets->findText(QStringLiteral("Lighting: DDGI")) == diffuse);
    trialOrNull->trigger();
    CHECK(dynamicOrNull->isChecked() == false);
    CHECK(trialOrNull->isChecked() == true);
    CHECK(targets->findText(QStringLiteral("Lighting: Screen-space diffuse GI")) == diffuse);
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

#if defined(LUDUS_EDITOR_WORLD_DEMO)
TEST_CASE("An empty World shows the World preview's own view instead of the previous World's graph image",
          "[editor][render-graph][world-graph][empty-world]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const std::string_view level = ludus::world_demo::ExampleLevel();
    const QString roomPath = QFileInfo(WriteBytes(project,
                                                  QStringLiteral("room.world.json"),
                                                  QByteArray(level.data(), static_cast<qsizetype>(level.size()))))
                                 .canonicalFilePath();
    // Exactly what New World writes: the default schema with no entities.
    const QString emptyPath =
        QFileInfo(WriteBytes(project,
                             QStringLiteral("empty.world.json"),
                             QByteArrayLiteral(R"({"entities":[],"schema":"ludus.world.default.v1","version":1})")))
            .canonicalFilePath();
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Open(roomPath) == true);
    world.ResumePreview();
    QWidget* viewport = world.findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    WorldGraphView* graphView = viewport->findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        return isReady();
    };
    REQUIRE(waitFor([&]() { return graphView->GetImage().isNull() == false; }) == true);
    RenderPreview& preview = world.GetRenderPreview();
    CHECK(preview.IsBuiltInViewShown() == false);
    // Opening the empty World must neither report missing geometry bounds nor keep presenting the room.
    REQUIRE(world.Open(emptyPath) == true);
    world.ResumePreview();
    REQUIRE(waitFor([&]() {
                return preview.Scene().Identity.isEmpty() == false && preview.Scene().Objects.isEmpty() == true;
            }) == true);
    REQUIRE(waitFor([&]() { return preview.IsBuiltInViewShown() == true; }) == true);
    CHECK(graphView->isHidden() == true);
    // The built-in view draws the empty World (its grid) from the editor camera.
    REQUIRE(waitFor([&]() {
                return preview.Status().contains(GetPreviewShadingStatus(preview.GetShading())) == true;
            }) == true);
    INFO(workspace.GetScenePreparationProblem().toStdString());
    CHECK(workspace.GetScenePreparationProblem().isEmpty() == true);
    CHECK(workspace.GetRenderProblem().contains(QStringLiteral("finite geometry bounds")) == false);
    // Returning to a World with geometry hands frame production back to the graph.
    REQUIRE(world.Open(roomPath) == true);
    world.ResumePreview();
    REQUIRE(waitFor([&]() { return preview.IsBuiltInViewShown() == false; }) == true);
    REQUIRE(waitFor([&]() { return graphView->GetImage().isNull() == false; }) == true);
    CHECK(graphView->isHidden() == false);
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}
#endif

TEST_CASE("Undoing deletion of the last imported entity restores its viewport frame",
          "[editor][render-graph][world-graph][empty-world]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    rhi::Shutdown();
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = directory.filePath(QStringLiteral("project"));
    const QString source = directory.filePath(QStringLiteral("source"));
    const QString levelPath = QStringLiteral("room.lulevel");
    QString error;
    REQUIRE(tests::CreateFixtureSource(source) == true);
    const bool hasImportedLevel = tests::PrepareImportedLevel(projectPath, levelPath, source, error);
    INFO(error.toStdString());
    REQUIRE(hasImportedLevel == true);
    const QDir project(QFileInfo(projectPath).canonicalFilePath());

    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Open(project.filePath(levelPath)) == true);
    REQUIRE(QTest::qWaitFor([&world]() { return world.CanSave() == true; }, TIMEOUT_MILLISECONDS) == true);

    const RenderPreview& preview = world.GetRenderPreview();
    REQUIRE(preview.Scene().Objects.size() == 1);
    const QString objectId = preview.Scene().Objects.front().Id;
    const uint64 deviceSerial = preview.GetDeviceSerial();
    const RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    const uint64 originalRevision = graphOrNull->GetPresentedRevision();
    const uint64 originalGeneration = graphOrNull->GetPresentedGeneration();
    const bool canPresent = PreviewViewport::CanPresent();
    if (canPresent == true)
    {
        REQUIRE(originalRevision != 0);
        REQUIRE(preview.HasDevice() == true);
    }

    QTreeWidget* entitiesOrNull = world.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(entitiesOrNull != nullptr);
    entitiesOrNull->selectAll();
    QAction* deleteOrNull = world.findChild<QAction*>(QStringLiteral("worldDelete"));
    REQUIRE(deleteOrNull != nullptr);
    REQUIRE(deleteOrNull->isEnabled() == true);
    QTimer::singleShot(0, []() {
        QMessageBox* confirmationOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(confirmationOrNull != nullptr);
        QPushButton* removeOrNull = confirmationOrNull->findChild<QPushButton*>(QStringLiteral("worldDeleteConfirm"));
        REQUIRE(removeOrNull != nullptr);
        removeOrNull->click();
    });
    deleteOrNull->trigger();
    REQUIRE(QTest::qWaitFor([&world]() { return world.CanUndo() == true; }, TIMEOUT_MILLISECONDS) == true);
    CHECK(entitiesOrNull->topLevelItemCount() == 0);
    CHECK(preview.Scene().ShouldUseEmptyWorldView() == true);
    if (canPresent == true)
    {
        CHECK(preview.IsBuiltInViewShown() == true);
        CHECK(preview.HasDevice() == true);
    }

    world.Undo();
    REQUIRE(QTest::qWaitFor([&world]() { return world.CanRedo() == true; }, TIMEOUT_MILLISECONDS) == true);
    CHECK(entitiesOrNull->topLevelItemCount() == 1);
    REQUIRE(preview.Scene().Objects.size() == 1);
    CHECK(preview.Scene().Objects.front().Id == objectId);
    CHECK(preview.GetDeviceSerial() == deviceSerial);
    if (canPresent == true)
    {
        CHECK(preview.IsBuiltInViewShown() == false);
        CHECK(graphOrNull->GetPresentedRevision() > originalRevision);
        CHECK(graphOrNull->GetPresentedGeneration() == originalGeneration);
        CHECK(workspace.GetRenderProblem().isEmpty() == true);
    }
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("A debug view the World preview cannot prepare returns to the graph's final output",
          "[editor][render-graph][world-graph][shading]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 60000;
    constexpr int32 IMPORT_TIMEOUT_MILLISECONDS = 30000;
    // One more separate emissive patch than the built-in raster preview has area-proxy lights.
    constexpr int32 EMITTER_COUNT = static_cast<int32>(renderer::MAX_DIRECT_LIGHTS) + 1;
    constexpr int32 EMITTER_COLUMNS = 16;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    QByteArray positions;
    QByteArray indices;
    for (int32 i = 0; i < EMITTER_COUNT; ++i)
    {
        // Disjoint triangles share no edge, so each one is its own planar patch and area proxy.
        const float32 x = static_cast<float32>(i % EMITTER_COLUMNS) * .25F - 2.0F;
        const int32 emitterRow = i / EMITTER_COLUMNS;
        const float32 z = static_cast<float32>(emitterRow) * .25F - 1.0F;
        positions += QStringLiteral("%1 2 %2  %3 2 %2  %1 2 %4  ")
                         .arg(static_cast<float64>(x))
                         .arg(static_cast<float64>(z))
                         .arg(static_cast<float64>(x + .1F))
                         .arg(static_cast<float64>(z + .1F))
                         .toUtf8();
        indices +=
            QByteArray::number(i * 3) + ' ' + QByteArray::number(i * 3 + 1) + ' ' + QByteArray::number(i * 3 + 2) + ' ';
    }
    const QString source = QDir(project.path()).filePath(QStringLiteral("source/emitters.pbrt"));
    REQUIRE(QDir().mkpath(QFileInfo(source).absolutePath()) == true);
    {
        QFile file(source);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray scene =
            QByteArrayLiteral("LookAt 0 3 6  0 0 0  0 1 0\n"
                              "Camera \"perspective\" \"float fov\" [45]\nWorldBegin\n"
                              "AttributeBegin\n"
                              "AreaLightSource \"diffuse\" \"rgb L\" [4 4 4]\n"
                              "Shape \"trianglemesh\" \"point3 P\" [") +
            positions + QByteArrayLiteral("]\n\"integer indices\" [") + indices +
            QByteArrayLiteral("]\nAttributeEnd\n"
                              "Material \"diffuse\" \"rgb reflectance\" [.6 .5 .4]\n"
                              "Shape \"trianglemesh\" \"point3 P\" [-3 0 -3  3 0 -3  3 0 3  -3 0 3]\n"
                              "\"integer indices\" [0 1 2  0 2 3]\n");
        REQUIRE(file.write(scene) == scene.size());
        QFile license(QDir(QFileInfo(source).absolutePath()).filePath(QStringLiteral("LICENSE.txt")));
        REQUIRE(license.open(QIODevice::WriteOnly) == true);
        REQUIRE(license.write(QByteArrayLiteral("CC0 synthetic fixture\n")) > 0);
    }
    const ToolingPaths tools{{}, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    const QString path = QDir(root).filePath(QStringLiteral("emitters.world.json"));
    {
        WorldWorkspace importer(tools, nullptr);
        importer.SetProject(root, 1);
        REQUIRE(importer.Create(path) == true);
        REQUIRE(importer.ImportScene(source) == true);
        REQUIRE(QTest::qWaitFor([&importer]() { return importer.CanSave() == true; }, IMPORT_TIMEOUT_MILLISECONDS) ==
                true);
        REQUIRE(importer.Save() == true);
        REQUIRE(QTest::qWaitFor([&importer]() { return importer.CanSave() == true; }, IMPORT_TIMEOUT_MILLISECONDS) ==
                true);
        importer.StopPreview();
    }
    rhi::Shutdown();
    RendererWorkspace workspace({});
    WorldWorkspace world(tools, nullptr);
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(root, 1);
    world.SetProject(root, 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Open(path) == true);
    // An imported World opens asynchronously; the viewport starts once its scene is published.
    REQUIRE(QTest::qWaitFor([&world]() { return world.CanSave() == true; }, IMPORT_TIMEOUT_MILLISECONDS) == true);
    world.ResumePreview();
    // An imported scene draws in the level viewport, not the panel viewport of authored Worlds.
    QWidget* viewport = world.findChild<QWidget*>(QStringLiteral("worldSceneViewport"));
    REQUIRE(viewport != nullptr);
    REQUIRE(viewport->isVisible() == true);
    WorldGraphView* graphView = viewport->findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        return isReady();
    };
    REQUIRE(waitFor([&]() { return graphView->GetImage().isNull() == false; }) == true);
    RenderPreview& preview = world.GetRenderPreview();
    const PreviewShading original = preview.GetShading();
    QComboBox* targets = viewport->findChild<QComboBox*>(QStringLiteral("worldGraphTargets"));
    REQUIRE(targets != nullptr);
    const int32 lightCount =
        targets->findText(QStringLiteral("Debug: %1").arg(GetPreviewShadingName(PreviewShading::LightCount)));
    REQUIRE(lightCount >= 0);
    targets->setCurrentIndex(lightCount);
    CHECK(preview.IsBuiltInViewShown() == true);
    // Light count cannot count 129 area proxies in the built-in raster preview, so the menu falls back to the
    // final output.
    REQUIRE(waitFor([&]() { return graphView->GetDebugViewProblem().isEmpty() == false; }) == true);
    INFO(graphView->GetDebugViewProblem().toStdString());
    CHECK(graphView->GetDebugViewProblem().contains(QStringLiteral("final output")) == true);
    CHECK(targets->currentIndex() == 0);
    PreviewShading chosen = PreviewShading::Solid;
    CHECK(graphView->TryGetDebugView(chosen) == false);
    CHECK(preview.IsBuiltInViewShown() == false);
    CHECK(preview.GetShading() == original);
    // The shared device and the graph's last image survive, instead of an empty "Open a World" viewport.
    CHECK(preview.Running() == true);
    CHECK(graphView->isHidden() == false);
    CHECK(graphView->GetImage().isNull() == false);
    // The graph keeps rendering: a camera move presents a new final-output image.
    const uint64 presented = graphView->GetPresentedFrames();
    preview.Orbit(10, 0);
    REQUIRE(waitFor([&]() { return graphView->GetPresentedFrames() > presented; }) == true);
    // Views that read no lighting need no lighting budget: Normal draws this World, and choosing it clears the
    // explanation.
    const int32 normal =
        targets->findText(QStringLiteral("Debug: %1").arg(GetPreviewShadingName(PreviewShading::Normal)));
    REQUIRE(normal >= 0);
    targets->setCurrentIndex(normal);
    CHECK(graphView->GetDebugViewProblem().isEmpty() == true);
    CHECK(preview.IsBuiltInViewShown() == true);
    REQUIRE(waitFor([&]() {
                return preview.Status().contains(GetPreviewShadingStatus(PreviewShading::Normal)) == true;
            }) == true);
    CHECK(targets->currentIndex() == normal);
    CHECK(graphView->GetDebugViewProblem().isEmpty() == true);
    targets->setCurrentIndex(0);
    CHECK(preview.IsBuiltInViewShown() == false);
    CHECK(preview.Running() == true);
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

#if defined(LUDUS_EDITOR_WORLD_DEMO)
TEST_CASE("Reference capture window names the viewport's render graph and follows its toolbar",
          "[editor][render-graph][world-graph][reference-capture]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const std::string_view level = ludus::world_demo::ExampleLevel();
    const QString path = QFileInfo(WriteBytes(project,
                                              QStringLiteral("room.world.json"),
                                              QByteArray(level.data(), static_cast<qsizetype>(level.size()))))
                             .canonicalFilePath();
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Open(path) == true);
    world.ResumePreview();
    QWidget* viewport = world.findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    WorldGraphView* graphView = viewport->findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        return isReady();
    };
    REQUIRE(waitFor([&]() { return graphView->GetImage().isNull() == false; }) == true);
    // A project without graphs draws the engine default; the capture window must say so instead of leaving the
    // Render graph source's graph implicit.
    REQUIRE(workspace.IsUsingDefaultRenderer() == true);
    QToolButton* open = viewport->findChild<QToolButton*>(QStringLiteral("viewportReference"));
    REQUIRE(open != nullptr);
    open->click();
    ReferenceCaptureWindow* window = world.findChild<ReferenceCaptureWindow*>();
    REQUIRE(window != nullptr);
    CHECK(window->GetGraphText() == QStringLiteral("Engine default renderer · Final output"));
    QComboBox* source = window->findChild<QComboBox*>(QStringLiteral("referenceSource"));
    REQUIRE(source != nullptr);
    const QStandardItemModel* sources = qobject_cast<const QStandardItemModel*>(source->model());
    REQUIRE(sources != nullptr);
    CHECK(sources->item(CAPTURE_SOURCE_GRAPH_INDEX)->isEnabled() == true);
    // The engine default draws its output with raster passes. The window says so before any click and keeps
    // Capture disabled for the Render graph source, while the RT1 reference stays available.
    CHECK(window->GetGraphCaptureProblem().contains(QStringLiteral("raster passes")) == true);
    QPushButton* capture = window->findChild<QPushButton*>(QStringLiteral("referenceCapture"));
    REQUIRE(capture != nullptr);
    QLabel* problem = window->findChild<QLabel*>(QStringLiteral("referenceGraphProblem"));
    REQUIRE(problem != nullptr);
    CHECK(capture->isEnabled() == true);
    CHECK(problem->isVisible() == false);
    source->setCurrentIndex(CAPTURE_SOURCE_GRAPH_INDEX);
    CHECK(capture->isEnabled() == false);
    CHECK(problem->isVisible() == true);
    CHECK(problem->text().contains(window->GetGraphCaptureProblem()) == true);
    // Force raster is explained the same way and clears again when it is turned off.
    workspace.GetPreviewOrNull()->SetForceRaster(true);
    CHECK(window->GetGraphCaptureProblem().startsWith(QStringLiteral("Force raster")) == true);
    workspace.GetPreviewOrNull()->SetForceRaster(false);
    CHECK(window->GetGraphCaptureProblem().contains(QStringLiteral("raster passes")) == true);
    source->setCurrentIndex(CAPTURE_SOURCE_REFERENCE_INDEX);
    CHECK(capture->isEnabled() == true);
    CHECK(problem->isVisible() == false);
    // Choosing another attachment in the viewport toolbar renames the output while the window stays open.
    QComboBox* targets = viewport->findChild<QComboBox*>(QStringLiteral("worldGraphTargets"));
    REQUIRE(targets != nullptr);
    REQUIRE(targets->count() >= 2);
    targets->setCurrentIndex(1);
    CHECK(window->GetGraphText() ==
          QStringLiteral("Engine default renderer · output %1").arg(targets->currentData().toString()));
    // Reopening reuses the window and keeps describing the current choice.
    open->click();
    CHECK(world.findChildren<ReferenceCaptureWindow*>().size() == 1);
    CHECK(window->GetGraphText().endsWith(targets->currentData().toString()) == true);
    window->close();
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}
#endif

TEST_CASE("Graph comparison offers each graph output and None as its baseline", "[editor][reference-capture]")
{
    QWidget parent;
    RendererWorkspace workspace({});
    GraphComparisonPanel panel(parent);
    panel.Expand(workspace, nullptr);
    QPushButton* addOrNull = panel.findChild<QPushButton*>(QStringLiteral("graphComparisonAddOutput"));
    QComboBox* baselineOrNull = panel.findChild<QComboBox*>(QStringLiteral("graphComparisonBaseline"));
    QLabel* countOrNull = nullptr;
    REQUIRE(addOrNull != nullptr);
    REQUIRE(baselineOrNull != nullptr);
    addOrNull->click();
    for (QLabel* label : panel.findChildren<QLabel*>())
    {
        countOrNull = label->text().startsWith(QStringLiteral("Renders")) == true ? label : countOrNull;
    }
    REQUIRE(countOrNull != nullptr);
    const QStringList expected{QStringLiteral("RT1 reference"),
                               QStringLiteral("Graph output 1"),
                               QStringLiteral("Graph output 2"),
                               QStringLiteral("None"),
                               QStringLiteral("Choose display image…")};
    QStringList choices;
    for (int32 index = 0; index < baselineOrNull->count(); ++index)
    {
        choices.append(baselineOrNull->itemText(index));
    }
    CHECK(choices == expected);
    CHECK(panel.UsesReferenceBaseline() == true);
    CHECK(countOrNull->text() == QStringLiteral("Renders 3 images"));

    // The second output becomes the baseline: nothing else renders, and the rows keep their order.
    constexpr int32 SECOND_OUTPUT_INDEX = 2;
    baselineOrNull->activated(SECOND_OUTPUT_INDEX);
    CHECK(panel.GetBaselineKind() == GraphComparisonBaselineKind::FirstCandidate);
    CHECK(panel.UsesReferenceBaseline() == false);
    CHECK(panel.HasFileBaseline() == false);
    CHECK(panel.UsesPairedCapture(nullptr) == false);
    CHECK(baselineOrNull->currentIndex() == SECOND_OUTPUT_INDEX);
    CHECK(countOrNull->text() == QStringLiteral("Renders 2 images"));
    // Removing the baseline row returns to RT1 instead of silently picking another row.
    const QList<QPushButton*> remove = panel.findChildren<QPushButton*>(QStringLiteral("graphComparisonRemoveOutput"));
    REQUIRE(remove.size() == 2);
    remove.back()->click();
    CHECK(panel.GetBaselineKind() == GraphComparisonBaselineKind::Reference);
    CHECK(baselineOrNull->currentText() == QStringLiteral("RT1 reference"));
    CHECK(countOrNull->text() == QStringLiteral("Renders 2 images"));

    const int32 noneIndex = baselineOrNull->findText(QStringLiteral("None"));
    REQUIRE(noneIndex > 0);
    baselineOrNull->activated(noneIndex);
    CHECK(panel.GetBaselineKind() == GraphComparisonBaselineKind::None);
    CHECK(baselineOrNull->currentText() == QStringLiteral("None"));
    CHECK(countOrNull->text() == QStringLiteral("Renders 1 image"));

    // The result chooser keeps room for a graph label and its state instead of collapsing to its arrow.
    QComboBox* resultOrNull = panel.GetResultView()->findChild<QComboBox*>(QStringLiteral("graphComparisonResult"));
    REQUIRE(resultOrNull != nullptr);
    resultOrNull->addItem(QStringLiteral("ComputeRayTracing / Default / color · complete"));
    constexpr int32 READABLE_CHARACTERS = 24;
    CHECK(resultOrNull->minimumSizeHint().width() >=
          resultOrNull->fontMetrics().averageCharWidth() * READABLE_CHARACTERS);
    QTabWidget* tabsOrNull = panel.GetResultView()->findChild<QTabWidget*>();
    REQUIRE(tabsOrNull != nullptr);
    CHECK(tabsOrNull->tabText(2) == QStringLiteral("Grid"));
}

TEST_CASE("RT1 failure unlocks the window before its raster comparison finishes",
          "[editor][render-graph][world-graph][reference-capture]")
{
    rhi::Shutdown();
    // Raster extraction accepts this finite transform, but RT1 rejects it during scene admission.
    RenderScene unsupported = MakeCookedScene();
    unsupported.Lit = true;
    constexpr float32 TRANSLATION_OUTSIDE_REFERENCE_RANGE = 2'000'000;
    unsupported.Objects.front().Transform.Translation.X = TRANSLATION_OUTSIDE_REFERENCE_RANGE;
    RenderPreview preview;
    preview.Resize(WIDTH, HEIGHT);
    REQUIRE(preview.SetScene(unsupported) == true);
    REQUIRE(preview.Start() == true);
    if (preview.AdmitOffscreenDevice() == false)
    {
        SKIP("No offscreen viewport GPU adapter");
    }
    RendererWorkspace workspace({});
    RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    REQUIRE(graphOrNull->Load(GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Waiting);
    graphOrNull->SetForceRaster(true);
    ReferenceCaptureWindow window(&preview);
    window.SetProjectGraph(&workspace);
    QPushButton* compareOrNull = window.findChild<QPushButton*>(QStringLiteral("referenceCompareWith"));
    QPushButton* captureOrNull = window.findChild<QPushButton*>(QStringLiteral("referenceCapture"));
    QPushButton* stopOrNull = window.findChild<QPushButton*>(QStringLiteral("referenceStop"));
    REQUIRE(compareOrNull != nullptr);
    REQUIRE(captureOrNull != nullptr);
    REQUIRE(stopOrNull != nullptr);
    compareOrNull->click();
    QSignalSpy finished(&window, &ReferenceCaptureWindow::CaptureFinished);
    const bool hasStarted = window.StartCapture();
    INFO(window.GetStatusText().toStdString());
    REQUIRE(hasStarted == true);
    CHECK(captureOrNull->isEnabled() == false);
    CHECK(stopOrNull->isEnabled() == true);
    constexpr int32 CAPTURE_TIMEOUT_MILLISECONDS = 30'000;
    const bool hasFinished = finished.wait(CAPTURE_TIMEOUT_MILLISECONDS);
    INFO(window.GetStatusText().toStdString());
    REQUIRE(hasFinished == true);
    CHECK(window.GetCapture().GetPhase() == ViewportReferencePhase::Failed);
    QLabel* comparisonOrNull = window.findChild<QLabel*>(QStringLiteral("referenceComparison"));
    REQUIRE(comparisonOrNull != nullptr);
    CHECK(comparisonOrNull->text().contains(QStringLiteral("before the comparison finished")) == true);
    CHECK(captureOrNull->isEnabled() == true);
    CHECK(stopOrNull->isEnabled() == false);
    CHECK(window.findChild<QWidget*>(QStringLiteral("graphComparisonPanel"))->isEnabled() == true);
    CHECK(preview.HasActiveGpuCapture() == false);
}

TEST_CASE("Raster comparison reports a terminal failure for an infinite-far view",
          "[editor][render-graph][world-graph][reference-capture]")
{
    DeviceFixture device(MakeViewportDeviceDescription().Storage);
    if (device.IsAvailable == false)
    {
        SKIP("No offscreen viewport GPU adapter");
    }
    ViewportRasterSource source;
    source.PackagePath = GetDefaultRenderGraphRuntime();
    ViewportRasterCapture capture;
    QSize extent;
    QString error;
    REQUIRE(capture.Load(device.Device, device.Surface, source, QSize(WIDTH, HEIGHT), extent, error) == true);
    const RenderScene scene = MakeCookedScene();
    RenderPreview viewport;
    REQUIRE(viewport.SetScene(scene) == true);
    renderer::ViewDescription view;
    REQUIRE(
        viewport.DescribeView(static_cast<uint32>(extent.width()), static_cast<uint32>(extent.height()), view, error) ==
        true);
    REQUIRE(view.InfiniteFar == true);
    REQUIRE(capture.Begin(scene, view, error) == true);
    ViewportRasterPhase phase = capture.GetPhase();
    for (const WaitBudget budget; phase == ViewportRasterPhase::Rendering && budget.HasTime() == true;)
    {
        phase = capture.Service();
        QThread::usleep(200);
    }
    INFO(capture.GetError().toStdString());
    CHECK(phase == ViewportRasterPhase::Failed);
    CHECK(capture.GetError().contains(QStringLiteral("failed to prepare for capture")) == true);
    CHECK(capture.GetError().contains(QStringLiteral("infinite far plane")) == true);
    CHECK(capture.GetError().contains(QStringLiteral("Give the camera a finite far plane.")) == true);
}

#if defined(LUDUS_EDITOR_WORLD_DEMO)
#    if LUDUS_TARGET_OS == LUDUS_OS_MACOS
namespace
{
// Track the yellow player in the actual raster, independent of telemetry or
// sensor thresholds. The unsaved edit places it left of the optical axis.
QPointF FindPlayerCenterPixel(const QImage& image)
{
    QPointF sumPixel;
    int32 count = 0;
    for (int32 y = 0; y < image.height(); ++y)
    {
        for (int32 x = 0; x < image.width(); ++x)
        {
            const QColor color = image.pixelColor(x, y);
            if (color.red() > 200 && color.green() > 150 && color.blue() < 135)
            {
                sumPixel += QPointF(x, y);
                ++count;
            }
        }
    }
    REQUIRE(count > 0);
    return sumPixel / count;
}

void CheckTrackedTranslation(const RenderPreview& preview, const RenderGraphPreview& graph)
{
    LiveCamera tracker;
    LiveMeasurement measurement;
    measurement.Sample.CaptureUs = 1000;
    measurement.Sample.Sequence = 1;
    measurement.NowUs = 1001;
    // Portrait sensor. No rotation changes are allowed to move the pixels.
    constexpr float32 HALF_ROOT_TWO = 0.70710678F;
    measurement.Sample.DeviceToTracking.Orientation = {0, 0, HALF_ROOT_TWO, HALF_ROOT_TWO};
    REQUIRE(tracker.Calibrate(preview.GetVisibleCameraSample(), 1, measurement) == true);
    ViewportRasterSource source = GetViewportRasterSource(graph);
    source.ShouldForceRaster = true;
    source.OutputTarget.clear();
    ViewportRasterCapture capture;
    QString error;
    QSize extent;
    REQUIRE(capture.Load(preview.GetDevice(), preview.GetSurface(), source, QSize(640, 360), extent, error) == true);
    capture.EnableContinuousPresentation();
    const auto render = [&](math::Vector3d positionTracking) {
        ++measurement.Sample.Sequence;
        ++measurement.Sample.CaptureUs;
        ++measurement.NowUs;
        measurement.Sample.DeviceToTracking.Position = positionTracking;
        ludus::gameplay::camera::CameraSample shot;
        REQUIRE(tracker.Present(measurement, 1, shot) == true);
        renderer::ViewDescription view;
        REQUIRE(PrepareCameraView(preview.Scene(), extent, shot, view, error, nullptr) == true);
        if (capture.GetPhase() == ViewportRasterPhase::Idle)
        {
            REQUIRE(capture.Begin(preview.Scene(), view, error) == true);
        }
        else
        {
            REQUIRE(capture.AdvanceCamera(view) == true);
        }
        for (const WaitBudget budget; capture.Service() == ViewportRasterPhase::Rendering && budget.HasTime() == true;)
        {
            QThread::usleep(200);
        }
        REQUIRE(capture.GetPhase() == ViewportRasterPhase::Complete);
        return FindPlayerCenterPixel(capture.GetImage());
    };
    const QPointF start = render({});
    const QPointF right = render({0.5, 0, 0});
    const QPointF up = render({0, 0.5, 0});
    const QPointF forward = render({0, 0, -0.5});
    CHECK(right.x() < start.x() - 1);
    CHECK(qAbs(right.y() - start.y()) < 1);
    CHECK(up.y() > start.y() + 1);
    CHECK(qAbs(up.x() - start.x()) < 1);
    CHECK(forward.x() < start.x());
    CHECK(render({}) == start);
}

void PairVirtualCameraTracker(QDialog& inoutMonitor,
                              QProcess& inoutTracker,
                              bool shouldStayStill,
                              int32 timeoutMilliseconds)
{
    QPushButton* pairOrNull = inoutMonitor.findChild<QPushButton*>(QStringLiteral("trackerPair"));
    QPushButton* approveOrNull = inoutMonitor.findChild<QPushButton*>(QStringLiteral("trackerApprove"));
    QLabel* instructionOrNull = inoutMonitor.findChild<QLabel*>(QStringLiteral("trackerInstruction"));
    REQUIRE(pairOrNull != nullptr);
    REQUIRE(approveOrNull != nullptr);
    REQUIRE(instructionOrNull != nullptr);
    pairOrNull->click();
    QLabel* codeOrNull = inoutMonitor.findChild<QLabel*>(QStringLiteral("trackerCode"));
    REQUIRE(codeOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([&]() { return codeOrNull->isVisible() == true && codeOrNull->pixmap().isNull() == false; },
                            timeoutMilliseconds) == true);
    QBuffer image;
    REQUIRE(image.open(QIODevice::WriteOnly) == true);
    REQUIRE(codeOrNull->pixmap().save(&image, "PNG") == true);
    inoutTracker.start(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ludus_pose_link_tests")),
                       {QStringLiteral("--simulate-tracker")});
    REQUIRE(inoutTracker.waitForStarted() == true);
    inoutTracker.write(image.data().toBase64() + '\n');
    REQUIRE(QTest::qWaitFor([&]() { return approveOrNull->isVisible(); }, timeoutMilliseconds) == true);
    REQUIRE(codeOrNull->isVisible() == false);
    REQUIRE(codeOrNull->pixmap().isNull() == true);
    REQUIRE(instructionOrNull->text().contains(QStringLiteral("2 of 4")) == true);
    approveOrNull->click();
    REQUIRE(instructionOrNull->text().contains(QStringLiteral("3 of 4")) == true);
    inoutTracker.write(shouldStayStill == true ? "start-still\n" : "start\n");
    inoutTracker.closeWriteChannel();
}

void CheckVirtualCameraReconnection(QDialog& inoutMonitor,
                                    QProcess& inoutTracker,
                                    const QLabel& image,
                                    int32 timeoutMilliseconds)
{
    QPushButton* revokeOrNull = inoutMonitor.findChild<QPushButton*>(QStringLiteral("trackerRevoke"));
    QPushButton* resumeOrNull = inoutMonitor.findChild<QPushButton*>(QStringLiteral("trackerResume"));
    QLabel* offsetOrNull = inoutMonitor.findChild<QLabel*>(QStringLiteral("trackerShotOffset"));
    REQUIRE(revokeOrNull != nullptr);
    REQUIRE(resumeOrNull != nullptr);
    REQUIRE(offsetOrNull != nullptr);
    const QImage held = image.pixmap().toImage();
    REQUIRE(held.isNull() == false);
    revokeOrNull->click();
    REQUIRE(QTest::qWaitFor([&]() { return inoutTracker.state() == QProcess::NotRunning; }, timeoutMilliseconds) ==
            true);
    REQUIRE(inoutTracker.exitCode() == 0);
    CHECK(offsetOrNull->isVisible() == false);
    PairVirtualCameraTracker(inoutMonitor, inoutTracker, true, timeoutMilliseconds);
    REQUIRE(QTest::qWaitFor([&]() { return resumeOrNull->isVisible(); }, timeoutMilliseconds) == true);
    CHECK(image.pixmap().size() == held.size());
    CHECK(image.pixmap().toImage() == held);
    resumeOrNull->click();
    REQUIRE(QTest::qWaitFor([&]() { return offsetOrNull->isVisible(); }, timeoutMilliseconds) == true);
    CHECK(offsetOrNull->text().contains(QStringLiteral("Right 0 cm")) == true);
    CHECK(image.pixmap().size() == held.size());
    CHECK(image.pixmap().toImage() == held);
}
} // namespace
#    endif

namespace
{
/// Work the monitor's own controls from the keyboard: hold a framing, change its lens, refuse a value, then cut.
void OperateShot(QDialog& inoutMonitor, const QLabel& image, const QString& captureDirectory)
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    constexpr int32 SETTLING_MILLISECONDS = 500;
    QLineEdit* focalLengthOrNull = inoutMonitor.findChild<QLineEdit*>(QStringLiteral("shotFocalLength"));
    QLabel* errorOrNull = inoutMonitor.findChild<QLabel*>(QStringLiteral("shotError"));
    REQUIRE(focalLengthOrNull != nullptr);
    REQUIRE(errorOrNull != nullptr);
    const auto save = [&](const char* name) {
        if (captureDirectory.isEmpty() == false)
        {
            REQUIRE(inoutMonitor.grab().save(QDir(captureDirectory).filePath(QString::fromLatin1(name))) == true);
        }
    };
    const auto settle = [&]() {
        QTest::qWait(SETTLING_MILLISECONDS);
        return image.pixmap().toImage();
    };
    const auto enter = [&](const QString& text) {
        focalLengthOrNull->setFocus();
        focalLengthOrNull->selectAll();
        QTest::keyClicks(focalLengthOrNull, text);
        QTest::keyClick(focalLengthOrNull, Qt::Key_Return);
    };

    QTest::keyPress(&inoutMonitor, Qt::Key_C);
    QTest::keyClick(&inoutMonitor, Qt::Key_T);
    const QImage held = settle();
    CHECK(settle() == held);
    save("shot-before.png");
    enter(QStringLiteral("60"));
    const QImage close = settle();
    CHECK(close != held);
    CHECK(errorOrNull->isVisible() == false);
    save("shot-after.png");
    enter(QStringLiteral("0"));
    CHECK(errorOrNull->isVisible() == true);
    CHECK(settle() == close);
    save("shot-refused.png");
    QTest::keyRelease(&inoutMonitor, Qt::Key_C);
    REQUIRE(QTest::qWaitFor([&]() { return image.pixmap().toImage() != close; }, TIMEOUT_MILLISECONDS) == true);
}
} // namespace

TEST_CASE("Virtual Camera replays the open World without changing its primary viewport",
          "[editor][render-graph][world-graph][virtual-camera][gpu]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const std::string_view level = ludus::world_demo::ExampleLevel();
    const QString path = QFileInfo(WriteBytes(project,
                                              QStringLiteral("room.world.json"),
                                              QByteArray(level.data(), static_cast<qsizetype>(level.size()))))
                             .canonicalFilePath();
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1440, 760);
    world.show();
    REQUIRE(world.Open(path) == true);
    world.ResumePreview();
    PreviewViewport* viewportOrNull = world.findChild<PreviewViewport*>(QStringLiteral("worldViewport"));
    REQUIRE(viewportOrNull != nullptr);
    RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    // Shared-device viewports present textures directly and never populate WorldGraphView's CPU image.
    const auto waitForFrame = [&](uint64 afterRevision) {
        return QTest::qWaitFor(
            [&]() {
                workspace.ServicePreview();
                if (graphOrNull->GetPresentedRevision() <= afterRevision)
                {
                    return false;
                }
                if (graphOrNull->HasGpuFrame() == true)
                {
                    // A covered window may not get a display tick until the test requests a draw.
                    QQuickWindow* windowOrNull = FindLiveViewportWindowOrNull();
                    if (windowOrNull != nullptr)
                    {
                        static_cast<void>(windowOrNull->grabWindow());
                    }
                    const uint64 serial = graphOrNull->GetDisplayFrames().GetLatestSerial();
                    return serial != 0 && viewportOrNull->GetPresentedGraphFrameSerial() == serial;
                }
                return viewportOrNull->HasRetainedGraphFrame();
            },
            TIMEOUT_MILLISECONDS);
    };
    REQUIRE(waitForFrame(0) == true);
    const uint64 beforePerspective = graphOrNull->GetPresentedRevision();
    world.GetRenderPreview().SetOrthographic(false);
    world.GetRenderPreview().Zoom(-5);
    REQUIRE(waitForFrame(beforePerspective) == true);
#    if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    const bool shouldTrack = qEnvironmentVariableIsSet("LUDUS_EDITOR_TRACKER_LOOPBACK");
    if (shouldTrack == true)
    {
        const QByteArray identity = world.GetRenderPreview().Scene().Identity;
        QTreeWidget* entitiesOrNull = world.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
        REQUIRE(entitiesOrNull != nullptr);
        const QString player = world.Document().FindEntityKey(QStringLiteral("player-start"));
        for (int32 row = 0; row < entitiesOrNull->topLevelItemCount(); ++row)
        {
            if (entitiesOrNull->topLevelItem(row)->data(0, Qt::UserRole).toString() == player)
            {
                entitiesOrNull->setCurrentItem(entitiesOrNull->topLevelItem(row));
            }
        }
        QLineEdit* positionOrNull = world.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
        REQUIRE(positionOrNull != nullptr);
        positionOrNull->setFocus();
        positionOrNull->selectAll();
        QTest::keyClicks(positionOrNull, QStringLiteral("-3"));
        REQUIRE(world.Apply() == true);
        REQUIRE(QTest::qWaitFor([&]() { return world.GetRenderPreview().Scene().Identity != identity; },
                                TIMEOUT_MILLISECONDS) == true);
        REQUIRE(world.CanUndo() == true);
        REQUIRE(world.Dirty() == true);
        entitiesOrNull->clearSelection();
        entitiesOrNull->setCurrentItem(nullptr);
        CheckTrackedTranslation(world.GetRenderPreview(), *graphOrNull);
    }
#    endif
    const QJsonObject navigation = world.GetRenderPreview().Navigation();
    const bool isInitiallyDirty = world.Dirty();
    const uint64 revision = world.GetRenderPreview().GetWorldRevision();
    QAction* replayOrNull = viewportOrNull->findChild<QAction*>(QStringLiteral("viewportVirtualCamera"));
    REQUIRE(replayOrNull != nullptr);
    replayOrNull->trigger();
    QDialog* monitorOrNull = viewportOrNull->findChild<QDialog*>(QStringLiteral("virtualCameraReplay"));
    REQUIRE(monitorOrNull != nullptr);
    QLabel* imageOrNull = monitorOrNull->findChild<QLabel*>(QStringLiteral("virtualCameraImage"));
    REQUIRE(imageOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([imageOrNull]() { return imageOrNull->pixmap().isNull() == false; },
                            TIMEOUT_MILLISECONDS) == true);
#    if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    QProcess tracker;
    QPixmap guideImage;
    if (shouldTrack == true)
    {
        QLabel* informationOrNull = monitorOrNull->findChild<QLabel*>(QStringLiteral("trackerInformation"));
        QLabel* offsetOrNull = monitorOrNull->findChild<QLabel*>(QStringLiteral("trackerShotOffset"));
        REQUIRE(offsetOrNull != nullptr);
        REQUIRE(offsetOrNull->isVisible() == false);
        QPushButton* calibrateOrNull = monitorOrNull->findChild<QPushButton*>(QStringLiteral("trackerCalibrate"));
        QLabel* instructionOrNull = monitorOrNull->findChild<QLabel*>(QStringLiteral("trackerInstruction"));
        QPushButton* movementOrNull = monitorOrNull->findChild<QPushButton*>(QStringLiteral("trackerMovement"));
        QPushButton* travelOrNull = monitorOrNull->findChild<QPushButton*>(QStringLiteral("trackerTravel"));
        QPushButton* markOrNull = monitorOrNull->findChild<QPushButton*>(QStringLiteral("trackerSetMark"));
        QPushButton* endOrNull = monitorOrNull->findChild<QPushButton*>(QStringLiteral("trackerEndCheck"));
        QPushButton* detailsOrNull = monitorOrNull->findChild<QPushButton*>(QStringLiteral("trackerDetails"));
        REQUIRE(instructionOrNull != nullptr);
        REQUIRE(movementOrNull != nullptr);
        REQUIRE(travelOrNull != nullptr);
        REQUIRE(markOrNull != nullptr);
        REQUIRE(endOrNull != nullptr);
        REQUIRE(detailsOrNull != nullptr);
        REQUIRE(informationOrNull != nullptr);
        REQUIRE(calibrateOrNull != nullptr);
        PairVirtualCameraTracker(*monitorOrNull, tracker, false, TIMEOUT_MILLISECONDS);
        REQUIRE(QTest::qWaitFor([&]() { return calibrateOrNull->isVisible(); }, TIMEOUT_MILLISECONDS) == true);
        REQUIRE(instructionOrNull->text().contains(QStringLiteral("4 of 4")) == true);
        calibrateOrNull->click();
        REQUIRE(QTest::qWaitFor([&]() { return informationOrNull->text().contains(QStringLiteral("age p50/p95")); },
                                TIMEOUT_MILLISECONDS) == true);
        REQUIRE(instructionOrNull->text().contains(QStringLiteral("Starting position set")) == true);
        REQUIRE(informationOrNull->isVisible() == false);
        REQUIRE(calibrateOrNull->isVisible() == false);
        REQUIRE(movementOrNull->isVisible() == true);
        QPushButton* resumeOrNull = monitorOrNull->findChild<QPushButton*>(QStringLiteral("trackerResume"));
        REQUIRE(resumeOrNull != nullptr);
        const QString guideCapture = qEnvironmentVariable("LUDUS_EDITOR_VIRTUAL_CAMERA_CAPTURE");
        if (qEnvironmentVariableIsSet("LUDUS_EDITOR_TRACKER_TIMING") == true)
        {
            REQUIRE(guideCapture.isEmpty() == false);
            // Read the actual monitor's first complete window, preserving
            // failures rather than auto-resuming into a different window.
            constexpr int32 TIMING_TIMEOUT_MS = 60000;
            // qWaitFor sleeps up to 10 ms between event passes. Leave the
            // GUI dispatching pose notifications normally during measurement.
            constexpr int32 OBSERVATION_INTERVAL_MS = 2;
            QEventLoop events;
            QTimer observer;
            QObject::connect(&observer, &QTimer::timeout, &events, [&]() {
                if (informationOrNull->text().contains(QStringLiteral("ms (300)")) == true ||
                    resumeOrNull->isVisible() == true || tracker.state() == QProcess::NotRunning)
                {
                    events.quit();
                }
            });
            QTimer::singleShot(TIMING_TIMEOUT_MS, &events, &QEventLoop::quit);
            observer.start(OBSERVATION_INTERVAL_MS);
            events.exec();
            observer.stop();
            INFO(informationOrNull->text().toStdString());
            REQUIRE(tracker.state() == QProcess::Running);
            REQUIRE(resumeOrNull->isVisible() == false);
            REQUIRE(informationOrNull->text().contains(QStringLiteral("ms (300)")) == true);
            QFile timing(QDir(guideCapture).filePath(QStringLiteral("timing.txt")));
            REQUIRE(timing.open(QIODevice::WriteOnly) == true);
            const QByteArray report = informationOrNull->text().section(QStringLiteral(" · "), 2).toUtf8();
            REQUIRE(timing.write(report) == report.size());
        }
        movementOrNull->click();
        REQUIRE(instructionOrNull->text().contains(QStringLiteral("Slide")) == true);
        // A busy test host can exceed the freshness budget. Exercise the
        // operator's recovery path without changing the camera time limits.
        const bool hasAdvanced = QTest::qWaitFor(
            [&]() {
                if (resumeOrNull->isVisible() == true)
                {
                    resumeOrNull->click();
                }
                return instructionOrNull->text().contains(QStringLiteral("Lift"));
            },
            TIMEOUT_MILLISECONDS);
        INFO(instructionOrNull->text().toStdString());
        REQUIRE(hasAdvanced == true);
        // The synthetic sender slides horizontally and never rotates. This
        // readout follows the presented camera, even while Details is hidden.
        REQUIRE(offsetOrNull->isVisible() == true);
        CHECK(offsetOrNull->text().contains(QStringLiteral("Shot from start")) == true);
        CHECK(offsetOrNull->text().contains(QStringLiteral("Up 0 cm · Forward 0 cm")) == true);
        endOrNull->click();
        REQUIRE(travelOrNull->isVisible() == true);
        travelOrNull->click();
        REQUIRE(instructionOrNull->text().contains(QStringLiteral("50 cm")) == true);
        REQUIRE(markOrNull->isVisible() == true);
        if (guideCapture.isEmpty() == false)
        {
            QCoreApplication::processEvents();
            guideImage = monitorOrNull->grab();
        }
        markOrNull->click();
        INFO(instructionOrNull->text().toStdString());
        REQUIRE(markOrNull->isVisible() == false);
        REQUIRE(instructionOrNull->text().contains(QStringLiteral("Trip 1")) == true);
        endOrNull->click();
        REQUIRE(endOrNull->isVisible() == false);
        detailsOrNull->click();
        REQUIRE(informationOrNull->isVisible() == true);
        detailsOrNull->click();
        REQUIRE(informationOrNull->isVisible() == false);
    }
#    endif
    const QImage first = imageOrNull->pixmap().toImage();
    const bool hasMoved = QTest::qWaitFor([imageOrNull, &first]() { return imageOrNull->pixmap().toImage() != first; },
                                          TIMEOUT_MILLISECONDS);
#    if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    if (shouldTrack == true && hasMoved == false)
    {
        QLabel* statusOrNull = monitorOrNull->findChild<QLabel*>(QStringLiteral("trackerInformation"));
        REQUIRE(statusOrNull != nullptr);
        FAIL_CHECK(statusOrNull->text().toUtf8().constData());
    }
#    endif
    REQUIRE(hasMoved == true);
    CHECK(world.GetRenderPreview().Navigation() == navigation);
    CHECK(world.GetRenderPreview().GetWorldRevision() == revision);
    CHECK(world.Dirty() == isInitiallyDirty);
#    if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    if (shouldTrack == false)
#    endif
    {
        OperateShot(*monitorOrNull, *imageOrNull, qEnvironmentVariable("LUDUS_EDITOR_VIRTUAL_CAMERA_CAPTURE"));
        CHECK(world.GetRenderPreview().Navigation() == navigation);
        CHECK(world.Dirty() == isInitiallyDirty);
    }
    // Move only the observer back and to one side so the monitor's frustum fits in the World view.
    const uint64 beforeOrbit = graphOrNull->GetPresentedRevision();
    world.GetRenderPreview().Orbit(215, 95);
    world.GetRenderPreview().Zoom(-7);
    world.GetRenderPreview().Pan(-100, -25);
    REQUIRE(waitForFrame(beforeOrbit) == true);
    // This World has no selection, so the camera is the only source of outline segments.
    const auto countOutlineLines = [&]() {
        ViewportObjectOverlay overlay;
        viewportOrNull->GetObjectInteraction().BuildOverlay(viewportOrNull->GetInteractionFrame(), overlay);
        return overlay.OutlineLinesPixel.GetSize();
    };
    if (PreviewViewport::CanPresent() == true)
    {
        constexpr usize FRUSTUM_EDGES = 12;
        REQUIRE(countOutlineLines() == FRUSTUM_EDGES);
    }
    const QString captureDirectory = qEnvironmentVariable("LUDUS_EDITOR_VIRTUAL_CAMERA_CAPTURE");
    if (captureDirectory.isEmpty() == false)
    {
        INFO("Use a native display for the World overlay. Qt's offscreen platform disables interaction.");
        REQUIRE(PreviewViewport::CanPresent() == true);
        QImage overview;
        if (graphOrNull->HasGpuFrame() == true)
        {
            QQuickWindow* windowOrNull = FindLiveViewportWindowOrNull();
            REQUIRE(windowOrNull != nullptr);
            overview = windowOrNull->grabWindow();
        }
        else
        {
            overview = viewportOrNull->grab().toImage();
        }
        REQUIRE(overview.save(QDir(captureDirectory).filePath(QStringLiteral("world.png"))) == true);
        REQUIRE(monitorOrNull->grab().save(QDir(captureDirectory).filePath(QStringLiteral("camera.png"))) == true);
#    if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        if (shouldTrack == true)
        {
            REQUIRE(guideImage.save(QDir(captureDirectory).filePath(QStringLiteral("guide.png"))) == true);
        }
#    endif
    }
#    if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    if (shouldTrack == true)
    {
        CheckVirtualCameraReconnection(*monitorOrNull, tracker, *imageOrNull, TIMEOUT_MILLISECONDS);
        REQUIRE(world.CanUndo() == true);
        REQUIRE(world.Dirty() == true);
        world.Undo();
        REQUIRE(world.CanUndo() == false);
        world.SetProject(project.path(), 2);
        REQUIRE(QTest::qWaitFor([&]() { return tracker.state() == QProcess::NotRunning; }, TIMEOUT_MILLISECONDS) ==
                true);
        CHECK(tracker.exitCode() == 0);
        CHECK(world.findChild<QDialog*>(QStringLiteral("virtualCameraReplay")) == nullptr);
        return;
    }
#    endif
    monitorOrNull->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(countOutlineLines() == 0);
    CHECK(viewportOrNull->findChild<QDialog*>(QStringLiteral("virtualCameraReplay")) == nullptr);
}

TEST_CASE("Reference capture window offers the render graph source once the viewport requests its graph",
          "[editor][render-graph][world-graph][reference-capture]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const std::string_view level = ludus::world_demo::ExampleLevel();
    const QString path = QFileInfo(WriteBytes(project,
                                              QStringLiteral("room.world.json"),
                                              QByteArray(level.data(), static_cast<qsizetype>(level.size()))))
                             .canonicalFilePath();
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    // Open the window before the viewport has requested any graph, as when Reference… is clicked early.
    ReferenceCaptureWindow window(&world.GetRenderPreview());
    window.SetProjectGraph(&workspace);
    REQUIRE(workspace.GetPreviewOrNull()->GetRequestedPackagePath().isEmpty() == true);
    QComboBox* source = window.findChild<QComboBox*>(QStringLiteral("referenceSource"));
    REQUIRE(source != nullptr);
    const QStandardItemModel* sources = qobject_cast<const QStandardItemModel*>(source->model());
    REQUIRE(sources != nullptr);
    CHECK(sources->item(CAPTURE_SOURCE_GRAPH_INDEX)->isEnabled() == false);
    CHECK(window.GetGraphText().startsWith(QStringLiteral("None.")) == true);
    QComboBox* referenceTraversalOrNull = window.findChild<QComboBox*>(QStringLiteral("referenceTraversal"));
    REQUIRE(referenceTraversalOrNull != nullptr);
    CHECK(referenceTraversalOrNull->currentText() == QStringLiteral("CPU oracle"));
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Open(path) == true);
    world.ResumePreview();
    QWidget* viewport = world.findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    WorldGraphView* graphView = viewport->findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    QElapsedTimer timer;
    timer.start();
    while (graphView->GetImage().isNull() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(1);
        workspace.ServicePreview();
    }
    REQUIRE(graphView->GetImage().isNull() == false);
    // The open window followed the viewport without SetProjectGraph being called again.
    CHECK(sources->item(CAPTURE_SOURCE_GRAPH_INDEX)->isEnabled() == true);
    CHECK(window.GetGraphText() == QStringLiteral("Engine default renderer · Final output"));
    QPushButton* compareOrNull = window.findChild<QPushButton*>(QStringLiteral("referenceCompareWith"));
    QPushButton* captureOrNull = window.findChild<QPushButton*>(QStringLiteral("referenceCapture"));
    GraphComparisonPanel* panelOrNull = window.findChild<GraphComparisonPanel*>(QStringLiteral("graphComparisonPanel"));
    REQUIRE(compareOrNull != nullptr);
    REQUIRE(captureOrNull != nullptr);
    REQUIRE(panelOrNull != nullptr);
    window.show();
    CHECK(compareOrNull->isEnabled() == true);
    CHECK(compareOrNull->property("visualRole").toString() == QStringLiteral("ghost"));
    CHECK(panelOrNull->isHidden() == true);
    CHECK(window.findChildren<QPushButton*>(QStringLiteral("referenceCapture")).size() == 1);
    CHECK(captureOrNull->text() == QStringLiteral("Capture"));
    source->setCurrentIndex(CAPTURE_SOURCE_REFERENCE_INDEX);
    const QStandardItemModel* traversalsOrNull =
        qobject_cast<const QStandardItemModel*>(referenceTraversalOrNull->model());
    REQUIRE(traversalsOrNull != nullptr);
    constexpr int32 COMPUTE_INDEX = static_cast<int32>(renderer::ReferenceTraversal::GpuCompute);
    rhi::ComputeCapabilities capabilities;
    const bool hasCompute =
        rhi::GetComputeCapabilities(world.GetRenderPreview().GetDevice(), capabilities) == rhi::RasterStatus::Ready;
    REQUIRE(traversalsOrNull->item(COMPUTE_INDEX) != nullptr);
    CHECK(traversalsOrNull->item(COMPUTE_INDEX)->isEnabled() == hasCompute);
    const QString defaultTraversal = hasCompute == true ? QStringLiteral("GPU compute") : QStringLiteral("CPU oracle");
    CHECK(referenceTraversalOrNull->currentText() == defaultTraversal);
    if (hasCompute == true)
    {
        QTest::keyClick(referenceTraversalOrNull, Qt::Key_Up);
        REQUIRE(referenceTraversalOrNull->currentText() == QStringLiteral("CPU oracle"));
    }
    // The demo World above exercises graph publication. Use the authored-lighting fixture for RT1.
    RenderScene litScene;
    tests::MakeLitScene(project.filePath(QStringLiteral("lit-capture-fixture")), litScene);
    REQUIRE(world.GetRenderPreview().SetScene(litScene) == true);
    QSpinBox* longSideOrNull = window.findChild<QSpinBox*>(QStringLiteral("referenceLongSide"));
    QSpinBox* samplesOrNull = window.findChild<QSpinBox*>(QStringLiteral("referenceSamples"));
    REQUIRE(longSideOrNull != nullptr);
    REQUIRE(samplesOrNull != nullptr);
    constexpr int32 TEST_EXTENT = 64;
    longSideOrNull->setValue(TEST_EXTENT);
    samplesOrNull->setValue(1);
    QCoreApplication::processEvents();
    QSignalSpy finished(&window, &ReferenceCaptureWindow::CaptureFinished);
    QSignalSpy clicked(captureOrNull, &QPushButton::clicked);
    REQUIRE(captureOrNull->isEnabled() == true);
    QTest::mouseClick(captureOrNull, Qt::LeftButton);
    REQUIRE(clicked.size() == 1);
    INFO(window.GetStatusText().toStdString());
    REQUIRE(world.GetRenderPreview().HasActiveGpuCapture() == true);
    REQUIRE(finished.wait(TIMEOUT_MILLISECONDS) == true);
    INFO(window.GetStatusText().toStdString());
    CHECK(window.GetCapture().GetPhase() == ViewportReferencePhase::Complete);
    CHECK(window.GetImage().isNull() == false);
    CHECK(window.HasComparison() == false);
    CHECK(window.GetGraphCapture().GetPhase() == renderer::RenderGraphCapturePhase::Idle);
    CHECK(window.GetRasterImage().isNull() == true);
    CHECK(window.GetDifferenceImage().isNull() == true);
    CHECK(finished.size() == 1);

    QTest::mouseClick(compareOrNull, Qt::LeftButton);
    CHECK(panelOrNull->isVisibleTo(&window) == true);
    CHECK(panelOrNull->isWindow() == false);
    CHECK(compareOrNull->isHidden() == true);
    CHECK(referenceTraversalOrNull->currentText() == QStringLiteral("CPU oracle"));
    CHECK(world.GetRenderPreview().HasActiveGpuCapture() == false);
    QPushButton* addOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("graphComparisonAddOutput"));
    REQUIRE(addOrNull != nullptr);
    addOrNull->click();
    const QList<QPushButton*> remove =
        panelOrNull->findChildren<QPushButton*>(QStringLiteral("graphComparisonRemoveOutput"));
    REQUIRE(remove.size() == 2);
    for (QPushButton* button : remove)
    {
        button->click();
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(panelOrNull->isHidden() == true);
    CHECK(compareOrNull->isHidden() == false);
    CHECK(source->currentIndex() == CAPTURE_SOURCE_REFERENCE_INDEX);
    CHECK(window.GetImage().isNull() == false);
    CHECK(captureOrNull->isEnabled() == true);

    // Two routes share one externally supplied baseline. Move the live camera after Start:
    // both private producers must still render the same frozen view.
    QImage baseline(TEST_EXTENT, TEST_EXTENT, QImage::Format_RGB32);
    baseline.fill(Qt::black);
    GraphComparisonCandidate viewportCandidate;
    viewportCandidate.IsDisplayFrame = true;
    const QVector<GraphComparisonCandidate> candidates{viewportCandidate, viewportCandidate};
    QTemporaryDir results;
    REQUIRE(results.isValid() == true);
    GraphComparisonRun comparison;
    QString error;
    REQUIRE(comparison.Start(world.GetRenderPreview(),
                             workspace,
                             {},
                             candidates,
                             {GraphComparisonBaselineKind::DisplayImage, baseline, QStringLiteral("external.png")},
                             results.path(),
                             error) == true);
    world.GetRenderPreview().RestoreNavigation(QJsonObject{{QStringLiteral("yaw"), 90}});
    timer.restart();
    while (comparison.IsRunning() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        comparison.Service();
        QTest::qWait(1);
    }
    INFO(comparison.GetStatus().toStdString());
    REQUIRE(comparison.IsRunning() == false);
    REQUIRE(comparison.GetResults().size() == candidates.size());
    for (const QJsonValueConstRef result : comparison.GetResults())
    {
        const QJsonObject row = result.toObject();
        INFO(QJsonDocument(row).toJson().toStdString());
        CHECK(row.value(QStringLiteral("state")).toString() == QStringLiteral("complete"));
        CHECK(row.value(QStringLiteral("metrics")).toObject().value(QStringLiteral("space")).toString() ==
              QStringLiteral("display"));
    }
    const QString graph = QFileInfo(GetDefaultRenderGraphRuntime()).completeBaseName();
    const QString firstStem = QStringLiteral("01-%1--Default--final-output").arg(graph);
    const QString secondStem = QStringLiteral("02-%1--Default--final-output").arg(graph);
    const QString firstName = firstStem + QStringLiteral(".png");
    const QString secondName = secondStem + QStringLiteral(".png");
    const QString secondDifference = secondStem + QStringLiteral(".difference.png");
    CHECK(comparison.GetResults().at(0).toObject().value(QStringLiteral("image")).toString() == firstName);
    CHECK(comparison.GetResults().at(1).toObject().value(QStringLiteral("image")).toString() == secondName);
    CHECK(comparison.GetResults().at(1).toObject().value(QStringLiteral("difference")).toString() == secondDifference);
    CHECK(comparison.GetResults().at(1).toObject().value(QStringLiteral("label")).toString().contains(graph) == true);
    const QImage first(QDir(results.path()).filePath(firstName));
    const QImage second(QDir(results.path()).filePath(secondName));
    REQUIRE(first.isNull() == false);
    CHECK(first == second);

    // The first output can be the baseline: it renders first and the second is measured against it, no RT1.
    // Another run can render the outputs without any baseline.
    const auto runWithBaseline = [&](GraphComparisonBaselineKind kind, const QString& directory) {
        GraphComparisonRun run;
        REQUIRE(run.Start(world.GetRenderPreview(), workspace, {}, candidates, {kind, {}, {}}, directory, error) ==
                true);
        timer.restart();
        while (run.IsRunning() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            run.Service();
            QTest::qWait(1);
        }
        INFO(run.GetStatus().toStdString());
        REQUIRE(run.IsRunning() == false);
        REQUIRE(run.GetResults().size() == candidates.size());
        QFile manifest(QDir(directory).filePath(QStringLiteral("comparison.json")));
        REQUIRE(manifest.open(QIODevice::ReadOnly) == true);
        return QJsonDocument::fromJson(manifest.readAll()).object();
    };
    QTemporaryDir graphBaselineResults;
    REQUIRE(graphBaselineResults.isValid() == true);
    const QJsonObject graphBaseline =
        runWithBaseline(GraphComparisonBaselineKind::FirstCandidate, graphBaselineResults.path());
    const QJsonObject graphBaselineRecord = graphBaseline.value(QStringLiteral("baseline")).toObject();
    CHECK(graphBaselineRecord.value(QStringLiteral("kind")).toString() == QStringLiteral("graph"));
    CHECK(graphBaselineRecord.value(QStringLiteral("state")).toString() == QStringLiteral("complete"));
    CHECK(graphBaselineRecord.contains(QStringLiteral("traversal")) == false);
    CHECK(QFileInfo::exists(QDir(graphBaselineResults.path()).filePath(QStringLiteral("baseline.png"))) == true);
    CHECK(QFileInfo::exists(QDir(graphBaselineResults.path()).filePath(QStringLiteral("baseline.luhdr"))) == false);
    const QJsonArray graphBaselineRows = graphBaseline.value(QStringLiteral("results")).toArray();
    const QJsonObject baselineRow = graphBaselineRows.at(0).toObject();
    const QJsonObject measuredRow = graphBaselineRows.at(1).toObject();
    CHECK(baselineRow.value(QStringLiteral("isBaseline")).toBool() == true);
    CHECK(baselineRow.contains(QStringLiteral("metrics")) == false);
    CHECK(baselineRow.contains(QStringLiteral("difference")) == false);
    INFO(QJsonDocument(measuredRow).toJson().toStdString());
    const QJsonObject measuredMetrics = measuredRow.value(QStringLiteral("metrics")).toObject();
    CHECK(measuredMetrics.value(QStringLiteral("space")).toString() == QStringLiteral("display"));
    // Both rows render the same frozen view through the same graph.
    CHECK(measuredMetrics.value(QStringLiteral("maximumAbsoluteError")).toDouble() == 0);
    CHECK(measuredRow.value(QStringLiteral("summary")).toString().contains(QStringLiteral(" · vs ")) == true);
    CHECK(measuredRow.value(QStringLiteral("difference")).toString().isEmpty() == false);

    QTemporaryDir unmeasuredResults;
    REQUIRE(unmeasuredResults.isValid() == true);
    const QJsonObject unmeasured = runWithBaseline(GraphComparisonBaselineKind::None, unmeasuredResults.path());
    CHECK(unmeasured.value(QStringLiteral("baseline")).toObject().value(QStringLiteral("kind")).toString() ==
          QStringLiteral("none"));
    CHECK(QFileInfo::exists(QDir(unmeasuredResults.path()).filePath(QStringLiteral("baseline.png"))) == false);
    for (const QJsonValueConstRef value : unmeasured.value(QStringLiteral("results")).toArray())
    {
        const QJsonObject row = value.toObject();
        INFO(QJsonDocument(row).toJson().toStdString());
        CHECK(row.value(QStringLiteral("state")).toString() == QStringLiteral("complete"));
        CHECK(row.value(QStringLiteral("image")).toString().isEmpty() == false);
        CHECK(row.contains(QStringLiteral("metrics")) == false);
        CHECK(row.contains(QStringLiteral("difference")) == false);
        CHECK(row.contains(QStringLiteral("comparisonError")) == false);
    }
    QWidget* unmeasuredViewOrNull =
        CreateSavedGraphComparisonView(QDir(unmeasuredResults.path()).filePath(QStringLiteral("comparison.json")),
                                       &window,
                                       error);
    REQUIRE(unmeasuredViewOrNull != nullptr);
    CHECK(unmeasuredViewOrNull->findChildren<QLabel*>(QStringLiteral("savedComparisonThumbnail")).size() ==
          candidates.size());

    // The inline draft uses the same Capture action and can be saved after the run.
    compareOrNull->click();
    addOrNull->click();
    const QList<QComboBox*> outputs = panelOrNull->findChildren<QComboBox*>(QStringLiteral("graphComparisonTarget"));
    REQUIRE(outputs.size() == 2);
    for (QComboBox* output : outputs)
    {
        output->setCurrentIndex(CAPTURE_GRAPH_VIEWPORT_INDEX);
    }
    finished.clear();
    REQUIRE(captureOrNull->isEnabled() == true);
    captureOrNull->click();
    REQUIRE(panelOrNull->IsRunning() == true);
    CHECK(panelOrNull->CanSave() == false);
    REQUIRE(finished.wait(TIMEOUT_MILLISECONDS) == true);
    INFO(window.GetStatusText().toStdString());
    CHECK(panelOrNull->GetResultView()->isVisibleTo(&window) == true);
    // Two outputs open on the grid: the RT1 baseline and each output, every one with its image.
    QTabWidget* resultTabsOrNull = panelOrNull->GetResultView()->findChild<QTabWidget*>();
    REQUIRE(resultTabsOrNull != nullptr);
    CHECK(resultTabsOrNull->tabText(resultTabsOrNull->currentIndex()) == QStringLiteral("Grid"));
    const QList<CapturedImageView*> tiles =
        panelOrNull->GetResultView()->findChildren<CapturedImageView*>(QStringLiteral("graphComparisonTileImage"));
    REQUIRE(tiles.size() == 3);
    for (const CapturedImageView* tile : tiles)
    {
        CHECK(tile->GetImage().isNull() == false);
    }
    CHECK(panelOrNull->GetResultView()
              ->findChild<QWidget*>(QStringLiteral("graphComparisonResultChooser"))
              ->isVisibleTo(&window) == true);
    QList<QPushButton*> inspect =
        panelOrNull->GetResultView()->findChildren<QPushButton*>(QStringLiteral("graphComparisonTileInspect"));
    REQUIRE(inspect.size() == 2);
    inspect.back()->click();
    CHECK(resultTabsOrNull->tabText(resultTabsOrNull->currentIndex()) == QStringLiteral("Side by side"));
    CHECK(
        panelOrNull->GetResultView()->findChild<QComboBox*>(QStringLiteral("graphComparisonResult"))->currentIndex() ==
        1);
    REQUIRE(panelOrNull->CanSave() == true);
    QString savedDirectory;
    REQUIRE(panelOrNull->Save(results.path(), savedDirectory, error) == true);
    QFile savedManifest(QDir(savedDirectory).filePath(QStringLiteral("comparison.json")));
    REQUIRE(savedManifest.open(QIODevice::ReadOnly) == true);
    const QJsonArray savedRows =
        QJsonDocument::fromJson(savedManifest.readAll()).object().value(QStringLiteral("results")).toArray();
    REQUIRE(savedRows.size() == 2);
    for (const QJsonValueConstRef value : savedRows)
    {
        const QJsonObject row = value.toObject();
        INFO(QJsonDocument(row).toJson().toStdString());
        CHECK(row.value(QStringLiteral("state")).toString() == QStringLiteral("complete"));
        const QString difference = row.value(QStringLiteral("difference")).toString();
        CHECK(difference.isEmpty() == false);
        CHECK(QFileInfo::exists(QDir(savedDirectory).filePath(difference)) == true);
    }
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();

    // Reopen the exported run after releasing the live graph and device.
    QWidget* savedOrNull =
        CreateSavedGraphComparisonView(QDir(results.path()).filePath(QStringLiteral("comparison.json")),
                                       &window,
                                       error);
    INFO(error.toStdString());
    REQUIRE(savedOrNull != nullptr);
    const QList<QGroupBox*> cards = savedOrNull->findChildren<QGroupBox*>(QStringLiteral("savedComparisonCandidate"));
    REQUIRE(cards.size() == candidates.size());
    constexpr qsizetype EXPECTED_THUMBNAILS = 5;
    CHECK(savedOrNull->findChildren<QLabel*>(QStringLiteral("savedComparisonThumbnail")).size() == EXPECTED_THUMBNAILS);
    for (const QGroupBox* card : cards)
    {
        const QList<QLabel*> labels = card->findChildren<QLabel*>();
        bool hasRmse = false;
        for (const QLabel* label : labels)
        {
            hasRmse = hasRmse || label->text().startsWith(QStringLiteral("RMSE"));
        }
        CHECK(hasRmse == true);
    }

    // A missing artifact keeps the rest of the series and its metrics visible.
    REQUIRE(QFile::remove(QDir(results.path()).filePath(secondDifference)) == true);
    QWidget* incompleteOrNull =
        CreateSavedGraphComparisonView(QDir(results.path()).filePath(QStringLiteral("comparison.json")),
                                       &window,
                                       error);
    REQUIRE(incompleteOrNull != nullptr);
    CHECK(incompleteOrNull->findChildren<QGroupBox*>(QStringLiteral("savedComparisonCandidate")).size() ==
          candidates.size());
    CHECK(incompleteOrNull->findChildren<QLabel*>(QStringLiteral("savedComparisonThumbnail")).size() ==
          EXPECTED_THUMBNAILS - 1);
}
#endif

namespace
{
/// Assemble the selected World's actual catalog closure and keep its immutable geometry alive.
RenderScene LoadSuppliedWorldScene(const QString& root, const QString& worldPath)
{
    WorldDocument world;
    QString error;
    REQUIRE(world.LoadSchema(QByteArrayLiteral("{\"version\":1,\"id\":\"ludus.world.default.v1\","
                                               "\"label\":\"World\",\"components\":[],\"assets\":[]}"),
                             error) == true);
    QFile file(QDir(root).filePath(worldPath));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    REQUIRE(world.Load(file.readAll(), error) == true);
    const QJsonObject level = world.SceneLevel();
    const QByteArray levelBytes = QJsonDocument(level).toJson(QJsonDocument::Compact);
    const QByteArray projectRoot = root.toUtf8();
    Array<uint8> bundle;
    ludus::content::scene_cook::AssetError assetError;
    const bool hasBundle = ludus::content::scene_cook::AssembleLevel(
        {projectRoot.constData(), static_cast<usize>(projectRoot.size())},
        {reinterpret_cast<const uint8*>(levelBytes.constData()), static_cast<usize>(levelBytes.size())},
        {},
        bundle,
        assetError);
    INFO(assetError.Message.View());
    REQUIRE(hasBundle == true);
    const QByteArray cooked(reinterpret_cast<const char*>(bundle.GetData()), static_cast<qsizetype>(bundle.GetSize()));
    RenderScene scene;
    const bool hasScene = RenderScene::LoadCooked(cooked, level, scene, error, {});
    INFO(error.toStdString());
    REQUIRE(hasScene == true);
    if (worldPath == QStringLiteral("assets/sponza.world.json"))
    {
        REQUIRE(scene.Objects.size() == 28);
    }
    return scene;
}
} // namespace

TEST_CASE("Prepare the complete supplied Intel Sponza World", "[.prepare-full-sponza]")
{
    namespace cook = ludus::content::scene_cook;
    const QString root = qEnvironmentVariable("LUDUS_FULL_SPONZA_PROJECT");
    const QFileInfo entry(qEnvironmentVariable("LUDUS_FULL_SPONZA_ENTRY"));
    if (root.isEmpty() == true || entry.isFile() == false)
    {
        SKIP("Set LUDUS_FULL_SPONZA_PROJECT to a new isolated project directory and LUDUS_FULL_SPONZA_ENTRY to the "
             "supplied glTF.");
    }
    REQUIRE(QFileInfo::exists(QDir(root).filePath(QStringLiteral("assets/catalog.json"))) == false);
    REQUIRE(QDir().mkpath(root) == true);
    const QByteArray rootBytes = root.toUtf8();
    const QByteArray sourceBytes = entry.absolutePath().toUtf8();
    const QByteArray entryBytes = entry.fileName().toUtf8();
    const identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    threading::JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = 4 }) == threading::JobStatus::Ok);
    cook::AssetOptions options;
    options.EntropyOrNull = &entropy;
    options.JobsOrNull = &jobs;
    options.SourceEntry = {entryBytes.constData(), static_cast<usize>(entryBytes.size())};
    const QByteArray environment = qEnvironmentVariable("LUDUS_FULL_SPONZA_ENVIRONMENT").toUtf8();
    options.EnvironmentFile = {environment.constData(), static_cast<usize>(environment.size())};
    cook::AssetError assetError;
    Array<uint8> created;
    REQUIRE(cook::CreateLevel("Intel Sponza", options, created, assetError) == true);
    cook::EditorSceneRequest request;
    request.Root = {rootBytes.constData(), static_cast<usize>(rootBytes.size())};
    request.Source = {sourceBytes.constData(), static_cast<usize>(sourceBytes.size())};
    request.Level = {created.GetData(), created.GetSize()};
    request.Operation = cook::EditorSceneOperation::Import;
    cook::EditorSceneResult imported;
    const bool isImported = cook::OperateEditorScene(request, options, imported, assetError);
    INFO(assetError.Message.View());
    REQUIRE(isImported == true);
    const QJsonObject response =
        QJsonDocument::fromJson(QByteArray(reinterpret_cast<const char*>(imported.Response.GetData()),
                                           static_cast<qsizetype>(imported.Response.GetSize())))
            .object();
    const QJsonObject level = response.value(QStringLiteral("level")).toObject();
    const QByteArray levelBytes = QJsonDocument(level).toJson(QJsonDocument::Compact);
    request.Operation = cook::EditorSceneOperation::CommitImport;
    request.Level = {reinterpret_cast<const uint8*>(levelBytes.constData()), static_cast<usize>(levelBytes.size())};
    request.Catalog = {imported.Catalog.GetData(), imported.Catalog.GetSize()};
    cook::EditorSceneResult committed;
    REQUIRE(cook::OperateEditorScene(request, options, committed, assetError) == true);
    WorldDocument world;
    QString error;
    REQUIRE(world.LoadSchema(QByteArrayLiteral("{\"version\":1,\"id\":\"ludus.world.default.v1\",\"label\":\"World\","
                                               "\"components\":[],\"assets\":[]}"),
                             error) == true);
    REQUIRE(world.Load(QByteArrayLiteral("{\"version\":1,\"schema\":\"ludus.world.default.v1\",\"entities\":[]}"),
                       error) == true);
    REQUIRE(world.ImportScene(level, error) == true);
    QSaveFile file(QDir(root).filePath(QStringLiteral("assets/sponza.world.json")));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(world.Encode()) > 0);
    REQUIRE(file.commit() == true);
}

TEST_CASE("Supplied World replaces a drawable frame through its authored ray graph",
          "[.sponza-ray-project][.supplied-ray-project]")
{
    const QString root =
        qEnvironmentVariable("LUDUS_RAY_TEST_PROJECT", qEnvironmentVariable("LUDUS_SPONZA_TEST_PROJECT"));
    const QString runtime =
        qEnvironmentVariable("LUDUS_RAY_TEST_RUNTIME", qEnvironmentVariable("LUDUS_SPONZA_TEST_RUNTIME"));
    if (root.isEmpty() == true || runtime.isEmpty() == true)
    {
        SKIP("Set LUDUS_SPONZA_TEST_PROJECT to an isolated project copy and LUDUS_SPONZA_TEST_RUNTIME to its ray "
             "package.");
    }
    const QString worldPath = qEnvironmentVariable("LUDUS_RAY_TEST_WORLD", QStringLiteral("assets/sponza.world.json"));
    DeviceFixture device(MakeViewportDeviceDescription().Storage, true);
    REQUIRE(device.IsAvailable == true);
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    const QImage previous = preview.GetImage();
    const RenderScene scene = LoadSuppliedWorldScene(root, worldPath);
    RenderPreview viewport;
    REQUIRE(viewport.SetScene(scene) == true);
    constexpr uint32 TARGET_WIDTH = 640;
    constexpr uint32 TARGET_HEIGHT = 480;
    preview.SetReferenceSize(QSize(TARGET_WIDTH, TARGET_HEIGHT));
    QString error;
    renderer::ViewDescription view;
    REQUIRE(viewport.DescribeConventionalView(TARGET_WIDTH, TARGET_HEIGHT, view, error) == true);
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 2, extraction, error) == true);
    extraction.ContentRevision = 2;
    usize triangleCount = 0;
    constexpr usize CORNERS_PER_TRIANGLE = 3;
    for (const renderer::RenderGraphMesh& mesh : extraction.Meshes)
    {
        triangleCount += mesh.Geometry.IndexCount / CORNERS_PER_TRIANGLE;
    }
    REQUIRE(triangleCount != 0);
    if (worldPath == QStringLiteral("assets/sponza.world.json"))
    {
        REQUIRE(triangleCount == 3747018);
    }
    QFile runtimeFile(runtime);
    REQUIRE(runtimeFile.open(QIODevice::ReadOnly) == true);
    const QByteArray runtimeBytes = runtimeFile.readAll();
    renderer::RenderGraphPackage package;
    REQUIRE(package.Decode({reinterpret_cast<const uint8*>(runtimeBytes.constData()),
                            static_cast<usize>(runtimeBytes.size())}) == renderer::RenderGraphPackageStatus::Ready);
    bool hasRayPass = false;
    usize rayPassCount = 0;
    const renderer::RenderGraphPlan plan = package.GetPlan();
    for (usize passIndex = 0; passIndex < plan.Passes.GetSize(); ++passIndex)
    {
        hasRayPass = hasRayPass == true || plan.Passes[passIndex].Program == format::Technique::RayTracing;
        rayPassCount += plan.Passes[passIndex].Program == format::Technique::RayTracing ? 1 : 0;
    }
    REQUIRE(hasRayPass == true);
    WARN("Supplied graph ray passes: " << rayPassCount);
    REQUIRE(preview.Load(runtime) == RenderGraphPreviewLoad::Staged);
    const uint64 rayGeneration = preview.GetReport().CandidateGeneration;
    preview.SetExtraction(extraction);
    CHECK(preview.GetImage() == previous);
    constexpr int32 TIMEOUT_MILLISECONDS = 600000;
    QElapsedTimer timer;
    timer.start();
    while ((preview.GetPresentedRevision() != 2 || preview.GetPresentedGeneration() != rayGeneration) &&
           timer.elapsed() < TIMEOUT_MILLISECONDS &&
           preview.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed &&
           preview.GetStatus().contains(QStringLiteral("CapacityExceeded")) == false)
    {
        preview.Tick();
        QTest::qWait(1);
    }
    INFO(preview.GetStatus().toStdString());
    REQUIRE(preview.GetPresentedRevision() == 2);
    REQUIRE(preview.GetPresentedGeneration() == rayGeneration);
    CHECK(preview.GetImage().isNull() == false);
    CHECK(preview.GetImage() != previous);
    const QImage firstRayFrame = preview.GetImage();
    viewport.Look(20, 0);
    REQUIRE(viewport.DescribeConventionalView(TARGET_WIDTH, TARGET_HEIGHT, extraction.View, error) == true);
    extraction.Revision = 3;
    preview.SetExtraction(extraction);
    CHECK(preview.GetImage() == firstRayFrame);
    timer.restart();
    while (preview.GetPresentedRevision() != 3 && timer.elapsed() < TIMEOUT_MILLISECONDS &&
           preview.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed &&
           preview.GetStatus().contains(QStringLiteral("CapacityExceeded")) == false)
    {
        preview.Tick();
        QTest::qWait(1);
    }
    INFO(preview.GetStatus().toStdString());
    REQUIRE(preview.GetPresentedRevision() == 3);
    CHECK(preview.GetPresentedGeneration() == rayGeneration);
    // A physically lit authored graph can remain black when the World has no lights.
    // The declared diagnostic graph must visibly follow the camera.
    if (runtime == QStringLiteral(LUDUS_EDITOR_RAY_GRAPH_FIXTURE))
    {
        CHECK(preview.GetImage() != firstRayFrame);
    }
    // A content edit retains two complete GPU scenes until the replacement is ready.
    // Camera-only navigation above reuses the uploaded scene and cannot prove this peak.
    const QImage navigated = preview.GetImage();
    extraction.Items[0].MeshToWorld.Translation.X += .5F;
    extraction.ContentRevision += 1;
    extraction.Revision = 4;
    preview.SetExtraction(extraction);
    CHECK(preview.GetImage() == navigated);
    uint64 peakResourceBytes = 0;
    bool hasPreservedPendingFrame = true;
    timer.restart();
    while (preview.GetPresentedRevision() != 4 && timer.elapsed() < TIMEOUT_MILLISECONDS &&
           preview.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed &&
           preview.GetStatus().contains(QStringLiteral("CapacityExceeded")) == false)
    {
        preview.Tick();
        rhi::StorageUsage usage;
        REQUIRE(rhi::GetStorageUsage(device.Device, usage) == rhi::RasterStatus::Ready);
        peakResourceBytes = math::Max(peakResourceBytes, usage.PeakResourceBytes);
        if (preview.GetPresentedRevision() != 4)
        {
            // Progressive authored graphs can keep refining the old view while the
            // replacement prepares. Its presented identity and drawable image must survive.
            hasPreservedPendingFrame = hasPreservedPendingFrame == true && preview.GetPresentedRevision() == 3 &&
                                       preview.GetImage().isNull() == false;
        }
        QTest::qWait(1);
    }
    INFO(preview.GetStatus().toStdString());
    REQUIRE(preview.GetPresentedRevision() == 4);
    CHECK(hasPreservedPendingFrame == true);
    rhi::StorageUsage finalUsage;
    REQUIRE(rhi::GetStorageUsage(device.Device, finalUsage) == rhi::RasterStatus::Ready);
    WARN("Full scene replacement peak logical RHI bytes: " << peakResourceBytes << "; peak host metadata/index bytes: "
                                                           << finalUsage.PeakHostBytes);
    if (worldPath == QStringLiteral("assets/sponza.world.json"))
    {
        constexpr uint64 PREVIOUS_DEVICE_BYTES = uint64{2} * 1024 * 1024 * 1024;
        CHECK(peakResourceBytes > PREVIOUS_DEVICE_BYTES);
    }
    const QString capture =
        qEnvironmentVariable("LUDUS_RAY_TEST_IMAGE", qEnvironmentVariable("LUDUS_SPONZA_TEST_IMAGE"));
    if (capture.isEmpty() == false)
    {
        REQUIRE(preview.GetImage().save(capture) == true);
    }
}

TEST_CASE("Supplied World renders its luminaires through the slice-sampling-luminaire template",
          "[.supplied-luminaire-capture]")
{
    // Opens an isolated copy of a project World, optionally applies the editor's luminaire repair and saves the World,
    // then renders the slice-sampling-luminaire template package on it from the World's start view and saves the
    // image. LUDUS_LUMINAIRE_TEST_RUNTIME names the template's `.lurgrt`, for example the renderer tests'
    // rg2_slice_sampling_luminaire_template.lurgrt.
    const QString root = qEnvironmentVariable("LUDUS_LUMINAIRE_TEST_PROJECT");
    const QString runtime = qEnvironmentVariable("LUDUS_LUMINAIRE_TEST_RUNTIME");
    if (root.isEmpty() == true || runtime.isEmpty() == true)
    {
        SKIP("Set LUDUS_LUMINAIRE_TEST_PROJECT to an isolated project copy and LUDUS_LUMINAIRE_TEST_RUNTIME to the "
             "slice-sampling-luminaire package.");
    }
    const QString worldPath =
        qEnvironmentVariable("LUDUS_LUMINAIRE_TEST_WORLD", QStringLiteral("assets/staircase2.world.json"));
    constexpr int32 TIMEOUT_MILLISECONDS = 600000;
    constexpr int32 POLL_MILLISECONDS = 10;
    const QString pbrt = qEnvironmentVariable("LUDUS_LUMINAIRE_TEST_PBRT");
    ToolingPaths tooling;
    if (pbrt.isEmpty() == false)
    {
        tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    }
    WorldWorkspace world(tooling, nullptr);
    world.SetProject(root, 1);
    world.resize(1000, 700);
    const QString worldFile = QDir(root).filePath(worldPath);
    if (pbrt.isEmpty() == true)
    {
        REQUIRE(world.Open(worldFile) == true);
    }
    else
    {
        REQUIRE(QFileInfo::exists(worldFile) == false);
        REQUIRE(world.Create(worldFile) == true);
        REQUIRE(world.ImportScene(pbrt) == true);
    }
    QElapsedTimer timer;
    const auto waitUntilSettled = [&]() {
        timer.restart();
        while (world.CanSave() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(POLL_MILLISECONDS);
        }
        REQUIRE(world.CanSave() == true);
    };
    waitUntilSettled();
    // An imported World presents through its scene workspace's viewport.
    LevelWorkspace* levelOrNull = world.findChild<LevelWorkspace*>();
    REQUIRE(levelOrNull != nullptr);
    RenderPreview& worldPreview = levelOrNull->GetRenderPreview();
    // The assembled scene, with the World's authored bindings, replaces the cooked one once its operation ends.
    timer.restart();
    while ((levelOrNull->CanStartOperation() == false || worldPreview.Scene().TransformBinding.isEmpty() == true) &&
           timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(POLL_MILLISECONDS);
    }
    if (pbrt.isEmpty() == false)
    {
        constexpr float32 PANEL_HEIGHT_WORLD = 0.97F; // benchmark.py CENTER
        RenderGraphLuminaireCoverage placement;
        placement.Repair = RenderGraphLuminaireRepair::AddLuminaire;
        placement.Placement.PositionWorld.Y = PANEL_HEIGHT_WORLD;
        placement.Placement.RotationDegrees.X = WORLD_LUMINAIRE_DOWNWARD_DEGREES;
        REQUIRE(world.ApplyLuminaireRepair(placement) == true);
        waitUntilSettled();
        QElapsedTimer panelTimer;
        panelTimer.start();
        while (worldPreview.Scene().Luminaires.Count == 0 && panelTimer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(POLL_MILLISECONDS);
        }
        REQUIRE(world.Save() == true);
    }
    else if (qEnvironmentVariableIntValue("LUDUS_LUMINAIRE_TEST_REPAIR") != 0)
    {
        // The repair the Error List offers, fitted around the World's start view.
        const RenderScene& presented = worldPreview.Scene();
        const ludus::gameplay::camera::CameraPose& pose = worldPreview.GetVisibleCameraSample().Pose;
        RenderGraphLuminaireView view;
        view.EyeWorld = {static_cast<float32>(pose.Position.X),
                         static_cast<float32>(pose.Position.Y),
                         static_cast<float32>(pose.Position.Z)};
        view.ForwardWorld = math::Rotate(pose.Orientation, {0, 0, -1});
        const RenderGraphLuminaireCoverage repair = DescribeRenderGraphLuminaireCoverage(
            SummarizeRenderGraphLuminaireWorld(presented, presented.LuminaireBinding.isEmpty() == false, &view));
        INFO(repair.Warning.toStdString());
        REQUIRE(repair.Repair != RenderGraphLuminaireRepair::None);
        WARN("Luminaire repair: " << repair.Warning.toStdString());
        REQUIRE(world.ApplyLuminaireRepair(repair) == true);
        waitUntilSettled();
        timer.restart();
        while (worldPreview.Scene().Luminaires.Count == 0 && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(POLL_MILLISECONDS);
        }
        REQUIRE(world.Save() == true);
    }
    const RenderScene scene = worldPreview.Scene();
    REQUIRE(scene.Luminaires.Count != 0);
    const RenderGraphLuminaireCoverage coverage =
        DescribeRenderGraphLuminaireCoverage(SummarizeRenderGraphLuminaireWorld(scene, false, nullptr));
    INFO(coverage.Warning.toStdString());
    CHECK(coverage.Warning.isEmpty() == true);
    for (uint32 i = 0; i < scene.Luminaires.Count; ++i)
    {
        const renderer::PanelLuminaire& luminaire = scene.Luminaires.Luminaires[i];
        WARN("Luminaire " << i << " at " << luminaire.CenterWorld.X << ", " << luminaire.CenterWorld.Y << ", "
                          << luminaire.CenterWorld.Z << " half extent " << luminaire.HalfExtentWorld);
    }
    DeviceFixture device(MakeViewportDeviceDescription().Storage, true);
    REQUIRE(device.IsAvailable == true);
    const QString rawCapture = qEnvironmentVariable("LUDUS_LUMINAIRE_TEST_RAW");
    if (rawCapture.isEmpty() == false)
    {
        REQUIRE(QFileInfo::exists(rawCapture) == false);
        const QString exportId =
            qEnvironmentVariable("LUDUS_LUMINAIRE_TEST_EXPORT", QStringLiteral("SliceSamplingLuminaire/output"));
        bool hasSamples = false;
        const uint32 samples = qEnvironmentVariable("LUDUS_LUMINAIRE_TEST_SAMPLES").toUInt(&hasSamples);
        REQUIRE(hasSamples == true);
        REQUIRE(samples != 0);
        constexpr int32 DEFAULT_SIDE = 128;
        constexpr int32 MAXIMUM_SIDE = 512;
        bool hasSide = false;
        const int32 configuredSide = qEnvironmentVariableIntValue("LUDUS_LUMINAIRE_TEST_SIDE", &hasSide);
        const int32 side = hasSide == true ? configuredSide : DEFAULT_SIDE;
        REQUIRE(side > 0);
        REQUIRE(side <= MAXIMUM_SIDE);
        const QSize requested(side, side);
        ViewportRasterSource source;
        source.PackagePath = runtime;
        QString error;
        const bool hasExport = ViewportGraphCapture::FindExportResource(runtime,
                                                                        exportId,
                                                                        source.OutputResource,
                                                                        error,
                                                                        &source.OutputTarget);
        INFO(error.toStdString());
        REQUIRE(hasExport == true);
        ViewportGraphCapture capture;
        QSize extent;
        timer.restart();
        REQUIRE(scene.Identity.size() == static_cast<qsizetype>(format::CAPTURE_IDENTITY_BYTES));
        REQUIRE(
            capture
                .Load(device.Device, device.Surface, source, {}, requested, samples, extent, error, scene.Identity) ==
            true);
        REQUIRE(extent == requested);
        renderer::ViewDescription view;
        REQUIRE(worldPreview.DescribeConventionalView(side, side, view, error) == true);
        REQUIRE(capture.Begin(scene, view, error) == true);
        while (capture.IsRunning() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            static_cast<void>(capture.Service());
            QTest::qWait(1);
        }
        const int64 captureWallMilliseconds = timer.elapsed();
        INFO(capture.GetError().toStdString());
        REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
        CHECK(capture.GetInfo().MinimumSamples == samples);
        CHECK(capture.GetInfo().SubmittedSamples == samples);
        REQUIRE(capture.Save(rawCapture, error) == true);
        QFile saved(rawCapture);
        REQUIRE(saved.open(QIODevice::ReadOnly) == true);
        CHECK(saved.read(format::CAPTURE_HEADER_BYTES)
                  .mid(format::CAPTURE_SCENE_IDENTITY_OFFSET, format::CAPTURE_IDENTITY_BYTES) == scene.Identity);
        WARN("Raw World graph capture, " << exportId.toStdString() << ", " << samples << " spp, "
                                         << captureWallMilliseconds << " ms including preparation and readback");
        capture.Release();
        world.StopPreview();
        return;
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    constexpr uint32 TARGET_WIDTH = 640;
    constexpr uint32 TARGET_HEIGHT = 480;
    preview.SetReferenceSize(QSize(TARGET_WIDTH, TARGET_HEIGHT));
    QString error;
    renderer::ViewDescription view;
    REQUIRE(worldPreview.DescribeConventionalView(TARGET_WIDTH, TARGET_HEIGHT, view, error) == true);
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);
    extraction.ContentRevision = 1;
    REQUIRE(extraction.ShaderInputs.Luminaires.GetSize() == scene.Luminaires.Count);
    REQUIRE(preview.Load(runtime) == RenderGraphPreviewLoad::Staged);
    preview.SetExtraction(extraction);
    timer.restart();
    while (preview.GetPresentedRevision() != 1 && timer.elapsed() < TIMEOUT_MILLISECONDS &&
           preview.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed)
    {
        preview.Tick();
        QTest::qWait(1);
    }
    INFO(preview.GetStatus().toStdString());
    REQUIRE(preview.GetPresentedRevision() == 1);
    // Let the accumulating outputs converge before saving the presented image.
    const int32 seconds = qEnvironmentVariableIsSet("LUDUS_LUMINAIRE_TEST_SECONDS") == true
                              ? qEnvironmentVariableIntValue("LUDUS_LUMINAIRE_TEST_SECONDS")
                              : 20;
    timer.restart();
    while (timer.elapsed() < static_cast<int64>(seconds) * 1000)
    {
        preview.Tick();
        QTest::qWait(1);
    }
    const QImage image = preview.GetImage();
    REQUIRE(image.isNull() == false);
    float64 luminance = 0;
    for (int32 y = 0; y < image.height(); ++y)
    {
        for (int32 x = 0; x < image.width(); ++x)
        {
            const QColor color = image.pixelColor(x, y);
            // Rec. 709 luma weights of the displayed sRGB values.
            luminance += 0.2126 * static_cast<float64>(color.redF()) + 0.7152 * static_cast<float64>(color.greenF()) +
                         0.0722 * static_cast<float64>(color.blueF());
        }
    }
    luminance /= static_cast<float64>(image.width() * image.height());
    WARN("Mean display luminance: " << luminance);
    // A black image is the failure this test guards against: the luminaire must light the World.
    constexpr float64 MINIMUM_MEAN_LUMINANCE = 0.01;
    CHECK(luminance > MINIMUM_MEAN_LUMINANCE);
    const QString capture = qEnvironmentVariable("LUDUS_LUMINAIRE_TEST_IMAGE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(image.save(capture) == true);
    }
    world.StopPreview();
}

TEST_CASE("Full Intel Sponza presents through the native editor viewport", "[.full-sponza-native]")
{
    const QString root = qEnvironmentVariable("LUDUS_SPONZA_TEST_PROJECT");
    if (root.isEmpty() == true)
    {
        SKIP("Set LUDUS_SPONZA_TEST_PROJECT to an isolated full-scene project prepared with [.prepare-full-sponza].");
    }
    REQUIRE(PreviewViewport::GetPresentation() == ViewportPresentation::SharedDevice);
    rhi::Shutdown();
    const RenderScene scene = LoadSuppliedWorldScene(root, QStringLiteral("assets/sponza.world.json"));
    const bool shouldExpectEnvironment = qEnvironmentVariableIntValue("LUDUS_SPONZA_TEST_EXPECT_ENVIRONMENT") == 1;
    if (shouldExpectEnvironment == true)
    {
        REQUIRE(scene.Definition.Get() != nullptr);
        CHECK(scene.Definition->Environment.Width == 4096);
        CHECK(scene.Definition->Environment.Height == 2048);
        float32 peakRadiance = 0;
        for (const math::Vector3 pixel : scene.Definition->Environment.Pixels)
        {
            peakRadiance = math::Max(peakRadiance, pixel.X * scene.Definition->Environment.Rgb.X);
        }
        CHECK(peakRadiance > 10000);
        REQUIRE(scene.Definition->Lights.GetSize() == 24);
        for (const ludus::resources::SceneLight& light : scene.Definition->Lights)
        {
            CHECK(light.IsEnabled == false);
            CHECK(light.IntensityRgb == math::Vector3{});
        }
        CHECK(scene.AuthoredLights.Count == 0);
    }
    usize triangles = 0;
    REQUIRE(scene.Definition.Get() != nullptr);
    for (const ludus::resources::SceneMesh& mesh : scene.Definition->Meshes)
    {
        triangles += mesh.Indices.GetSize() / 3;
    }
    REQUIRE(triangles == 3747018);
    for (const ludus::resources::SceneMaterial& material : scene.Definition->Materials)
    {
        // Material acceptance uses a newly imported v7 project, rather than an old
        // v6 fixture whose texture reductions and factors cannot exercise this path.
        REQUIRE(material.HasSourceMaterial == true);
    }
    RendererWorkspace workspace({});
    workspace.SetProject(root, 1);
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    REQUIRE(workspace.PreviewRuntime() == true);
    RenderGraphPreview& graph = *workspace.GetPreviewOrNull();
    viewport.resize(640, 480);
    viewport.show();
    REQUIRE(source.SetScene(scene) == true);
    if (shouldExpectEnvironment == true)
    {
        // Inspect the imported World from its stored courtyard camera, through the
        // same editor navigation restore operation that the viewport persists.
        const ludus::resources::SceneDefinition& definition = *scene.Definition;
        math::Vector3 forwardWorld;
        REQUIRE(math::TryNormalize(definition.Target - definition.Eye, forwardWorld) == math::MathStatus::Success);
        math::Quaternion forwardOrientationWorld;
        REQUIRE(math::TryRotationBetween({0, 0, -1}, forwardWorld, forwardOrientationWorld) ==
                math::MathStatus::Success);
        const math::Vector3 cameraUpWorld = math::Rotate(forwardOrientationWorld, {0, 1, 0});
        math::Vector3 upWorld;
        REQUIRE(math::TryNormalize(definition.Up - forwardWorld * math::Dot(definition.Up, forwardWorld), upWorld) ==
                math::MathStatus::Success);
        math::Quaternion rollWorld;
        REQUIRE(math::TryFromAxisAngle(forwardWorld,
                                       math::Atan2(math::Dot(forwardWorld, math::Cross(cameraUpWorld, upWorld)),
                                                   math::Dot(cameraUpWorld, upWorld)),
                                       rollWorld) == math::MathStatus::Success);
        math::Quaternion orientationWorld;
        REQUIRE(math::TryNormalize(rollWorld * forwardOrientationWorld, orientationWorld) == math::MathStatus::Success);
        QJsonObject navigation = source.Navigation();
        navigation.insert(QStringLiteral("eyeX"), static_cast<float64>(definition.Eye.X));
        navigation.insert(QStringLiteral("eyeY"), static_cast<float64>(definition.Eye.Y));
        navigation.insert(QStringLiteral("eyeZ"), static_cast<float64>(definition.Eye.Z));
        navigation.insert(QStringLiteral("rotationX"), static_cast<float64>(orientationWorld.X));
        navigation.insert(QStringLiteral("rotationY"), static_cast<float64>(orientationWorld.Y));
        navigation.insert(QStringLiteral("rotationZ"), static_cast<float64>(orientationWorld.Z));
        navigation.insert(QStringLiteral("rotationW"), static_cast<float64>(orientationWorld.W));
        navigation.insert(QStringLiteral("fov"), static_cast<float64>(definition.VerticalFov));
        navigation.insert(QStringLiteral("distance"),
                          static_cast<float64>(math::Length(definition.Target - definition.Eye)));
        source.RestoreNavigation(navigation);
        CHECK(source.GetVisibleCameraSample().Pose.Position.X == static_cast<float64>(definition.Eye.X));
    }
    REQUIRE(source.Start() == true);
    QQuickWindow* windowOrNull = nullptr;
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport") && window->isVisible() == true)
        {
            windowOrNull = static_cast<QQuickWindow*>(window);
        }
    }
    REQUIRE(windowOrNull != nullptr);
    REQUIRE(QTest::qWaitForWindowExposed(windowOrNull) == true);
    const auto waitFor = [&graph, windowOrNull](auto predicate) {
        QElapsedTimer timer;
        timer.start();
        constexpr int32 TIMEOUT_MILLISECONDS = 600000;
        while (predicate() == false && timer.elapsed() < TIMEOUT_MILLISECONDS &&
               graph.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed &&
               graph.GetStatus().contains(QStringLiteral("CapacityExceeded")) == false)
        {
            QTest::qWait(1);
            // Drive the native consumer even when the test window is occluded.
            static_cast<void>(windowOrNull->grabWindow());
        }
        return predicate();
    };
    const bool hasPresented = waitFor([&]() { return viewport.PresentedFrames() > 0; });
    INFO(source.Status().toStdString());
    INFO(graph.GetStatus().toStdString());
    REQUIRE(hasPresented == true);
    REQUIRE(graph.HasGpuFrame() == true);
    CHECK(graph.GetImage().isNull() == true);
    CHECK(viewport.HasRetainedGraphFrame() == true);
    // Ordinary raster navigation admits the complete World independently of ray setup.
    const QImage raster = windowOrNull->grabWindow();
    REQUIRE(raster.isNull() == false);
    if (shouldExpectEnvironment == true)
    {
        usize litPixels = 0;
        for (int32 y = raster.height() / 4; y < raster.height() * 3 / 4; ++y)
        {
            for (int32 x = raster.width() / 4; x < raster.width() * 3 / 4; ++x)
            {
                const QRgb pixel = raster.pixel(x, y);
                litPixels += qRed(pixel) + qGreen(pixel) + qBlue(pixel) > 48 ? 1 : 0;
            }
        }
        // Exclude the corner overlays; a grid over the dark source cannot pass.
        CHECK(litPixels > static_cast<usize>(raster.width()) * static_cast<usize>(raster.height()) / 40);
    }

    const QString capture = qEnvironmentVariable("LUDUS_SPONZA_NATIVE_IMAGE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(raster.save(capture + QStringLiteral(".raster.png")) == true);
    }
    const uint64 rasterRevision = graph.GetPresentedRevision();
    const uint64 beforeRasterNavigation = viewport.PresentedFrames();
    source.Look(10, 0);
    REQUIRE(waitFor([&]() {
                return graph.GetPresentedRevision() > rasterRevision &&
                       viewport.PresentedFrames() > beforeRasterNavigation;
            }) == true);
    // The legacy material-average ray fixture is optional for this raster/material
    // acceptance. Its full-scene navigation is not reference-path parity evidence;
    // dedicated opacity tests exercise CPU, compute-BVH and native-query coverage.
    if (qEnvironmentVariableIsSet("LUDUS_SPONZA_TEST_LEGACY_RAY") == true)
    {
        const uint64 rasterFrames = viewport.PresentedFrames();
        // The declared diagnostic ray graph shows authored base-color averages without
        // inventing illumination for Sponza's zero-intensity punctual lights.
        const uint64 beforeRayGeneration = graph.GetPresentedGeneration();
        REQUIRE(graph.Load(QStringLiteral(LUDUS_EDITOR_RAY_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
        REQUIRE(waitFor([&]() {
                    static_cast<void>(windowOrNull->grabWindow());
                    return graph.GetPresentedGeneration() > beforeRayGeneration &&
                           viewport.PresentedFrames() > rasterFrames;
                }) == true);
        const QImage first = windowOrNull->grabWindow();
        REQUIRE(first.isNull() == false);
        bool hasVariation = false;
        usize errorPixels = 0;
        const QRgb firstPixel = first.pixel(0, 0);
        for (int32 y = 0; y < first.height(); ++y)
        {
            for (int32 x = 0; x < first.width(); ++x)
            {
                const QRgb pixel = first.pixel(x, y);
                hasVariation = hasVariation == true || pixel != firstPixel;
                errorPixels += qRed(pixel) == 255 && qGreen(pixel) == 0 && qBlue(pixel) == 255 ? 1 : 0;
            }
        }
        CHECK(hasVariation == true);
        CHECK(errorPixels == 0);
        const uint64 initialRevision = graph.GetPresentedRevision();
        const uint64 initialFrame = viewport.PresentedFrames();
        source.Look(20, 0);
        REQUIRE(waitFor([&]() {
                    static_cast<void>(windowOrNull->grabWindow());
                    return graph.GetPresentedRevision() > initialRevision && viewport.PresentedFrames() > initialFrame;
                }) == true);
        const QImage navigated = windowOrNull->grabWindow();
        CHECK(navigated != first);
    }
    const uint64 beforeResize = viewport.PresentedFrames();
    const QSize beforeResizeSize = windowOrNull->grabWindow().size();
    viewport.resize(800, 550);
    REQUIRE(waitFor([&]() {
                // Drive the native capture before checking its consumer counter;
                // a static raster view need not schedule another continuous frame.
                const QImage resized = windowOrNull->grabWindow();
                return viewport.PresentedFrames() > beforeResize && resized.size() != beforeResizeSize;
            }) == true);
    CHECK(graph.GetStatistics().GetReadbackMilliseconds().GetAverage() == 0);
    if (capture.isEmpty() == false)
    {
        REQUIRE(windowOrNull->grabWindow().save(capture) == true);
    }
    // Inspect all imported base maps through textured raster shading independently of
    // the source's illumination. This chart is a diagnostic World, not a relit Sponza.
    RenderScene chart = MakeScene({1, 1, 1, 1});
    chart.Identity = QByteArrayLiteral("sponza-material-chart");
    chart.Textures = scene.Textures;
    chart.Surfaces = scene.Surfaces;
    PreviewMesh& tile = chart.Meshes[0];
    tile.Positions = {{-.5F, -.5F, 0}, {.5F, -.5F, 0}, {.5F, .5F, 0}, {-.5F, .5F, 0}};
    tile.Uvs = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    tile.Normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    tile.Indices = {0, 1, 2, 0, 2, 3};
    chart.Objects.clear();
    constexpr int32 CHART_COLUMNS = 5;
    constexpr float32 TILE_SPACING = 1.2F;
    constexpr float32 CHART_TOP_ROW_CENTER = 2.5F;
    constexpr int32 CHART_EYE_DISTANCE_WORLD = 7;
    for (int32 surface = 0; surface < chart.Surfaces.size(); ++surface)
    {
        const int32 chartRow = surface / CHART_COLUMNS;
        PreviewObject object;
        object.Id = QString::number(surface);
        object.Surface = surface;
        object.Texture = chart.Surfaces[surface].Texture;
        object.Transform.Translation = {static_cast<float32>(surface % CHART_COLUMNS - 2) * TILE_SPACING,
                                        (CHART_TOP_ROW_CENTER - static_cast<float32>(chartRow)) * TILE_SPACING,
                                        0};
        chart.Objects.append(object);
    }
    const uint64 beforeChartRevision = graph.GetPresentedRevision();
    REQUIRE(source.SetScene(chart) == true);
    QJsonObject navigation = source.Navigation();
    navigation.insert(QStringLiteral("camera"), QString{});
    navigation.insert(QStringLiteral("eyeX"), 0);
    navigation.insert(QStringLiteral("eyeY"), 0);
    navigation.insert(QStringLiteral("eyeZ"), CHART_EYE_DISTANCE_WORLD);
    navigation.insert(QStringLiteral("rotationX"), 0);
    navigation.insert(QStringLiteral("rotationY"), 0);
    navigation.insert(QStringLiteral("rotationZ"), 0);
    navigation.insert(QStringLiteral("rotationW"), 1);
    navigation.insert(QStringLiteral("distance"), CHART_EYE_DISTANCE_WORLD);
    source.RestoreNavigation(navigation);
    const uint64 beforeChart = viewport.PresentedFrames();
    const uint64 beforeChartGeneration = graph.GetPresentedGeneration();
    REQUIRE(graph.Load(GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Staged);
    REQUIRE(waitFor([&]() {
                return graph.GetPresentedGeneration() > beforeChartGeneration &&
                       graph.GetPresentedRevision() > beforeChartRevision && viewport.PresentedFrames() > beforeChart;
            }) == true);
    const uint64 chartSerial = graph.GetDisplayFrames().GetLatestSerial();
    REQUIRE(waitFor([&]() {
                static_cast<void>(windowOrNull->grabWindow());
                return viewport.GetPresentedGraphFrameSerial() >= chartSerial;
            }) == true);
    const QImage chartImage = windowOrNull->grabWindow();
    // Flat material averages have only tile-boundary transitions. Texture detail
    // must occupy a substantial part of the chart, away from the corner overlays.
    usize textureTransitions = 0;
    constexpr int32 CHART_CENTRAL_DIVISOR = 4;
    constexpr usize MINIMUM_TEXTURE_TRANSITION_DIVISOR = 20;
    for (int32 y = 0; y < chartImage.height(); ++y)
    {
        for (int32 x = chartImage.width() / CHART_CENTRAL_DIVISOR;
             x < chartImage.width() - chartImage.width() / CHART_CENTRAL_DIVISOR;
             ++x)
        {
            textureTransitions += chartImage.pixel(x, y) != chartImage.pixel(x - 1, y) ? 1 : 0;
        }
    }
    CHECK(textureTransitions > static_cast<usize>(chartImage.width()) * static_cast<usize>(chartImage.height()) /
                                   MINIMUM_TEXTURE_TRANSITION_DIVISOR);
    if (capture.isEmpty() == false)
    {
        REQUIRE(chartImage.save(capture + QStringLiteral(".materials.png")) == true);
    }
    QFile chartRuntime(GetDefaultRenderGraphRuntime());
    REQUIRE(chartRuntime.open(QIODevice::ReadOnly) == true);
    const QByteArray chartBytes = chartRuntime.readAll();
    renderer::RenderGraphPackage chartPackage;
    REQUIRE(chartPackage.Decode({reinterpret_cast<const uint8*>(chartBytes.constData()),
                                 static_cast<usize>(chartBytes.size())}) == renderer::RenderGraphPackageStatus::Ready);
    const renderer::RenderGraphPrograms chartPrograms = chartPackage.GetPrograms({}, {});
    CHECK(chartPrograms.ForwardVertex.Inputs.IsEmpty() == false);
    CHECK(graph.GetRequestedPackagePath() == GetDefaultRenderGraphRuntime());
    source.Stop();
    workspace.SetPreviewSource(nullptr);
}

TEST_CASE("Supplied staircase2 World stays drawable through the engine default fallback", "[.staircase2-project]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    const QString root = qEnvironmentVariable("LUDUS_EDITOR_STAIRCASE_PROJECT");
    if (root.isEmpty() == true)
    {
        SKIP("Set LUDUS_EDITOR_STAIRCASE_PROJECT to an isolated copy of the supplied project.");
    }
    const QString python = QString::fromUtf8(LUDUS_TEST_PYTHON);
    const QString compiler = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    const ToolingPaths tooling{python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RendererWorkspace renderer(tooling);
    WorldWorkspace world(tooling, nullptr);
    world.UseProjectGraph(renderer);
    renderer.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &renderer, [&]() {
        renderer.SetPreviewSource(&world.GetRenderPreview());
    });
    renderer.SetProject(root, 1);
    renderer.SetBuildTools(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                               .filePath(QStringLiteral("helper")),
                           compiler);
    renderer.EnableWorldRendering();
    // The generic timeout regression exercises build failure/recovery. This supplied-scene
    // check isolates fallback geometry from the project's potentially stalled custom compiler.
    renderer.CancelJob();
    world.SetProject(root, 1);
    world.resize(1000, 700);
    world.show();
    QElapsedTimer timer;
    timer.start();
    REQUIRE(world.Open(QDir(root).filePath(QStringLiteral("assets/staircase2.world.json"))) == true);
    while ((world.CanSave() == false || world.GetRenderPreview().Frames() == 0) &&
           timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(1);
        renderer.ServicePreview();
    }
    INFO(renderer.GetStatusText().toStdString());
    INFO(renderer.GetRenderProblem().toStdString());
    REQUIRE(world.CanSave() == true);
    REQUIRE(world.GetRenderPreview().Frames() != 0);
    CHECK(world.GetRenderPreview().Scene().Objects.size() == 17);
    const QImage& image = renderer.GetPreviewOrNull()->GetImage();
    REQUIRE(image.isNull() == false);
    CHECK(renderer.IsUsingDefaultRenderer() == true);
    bool hasGeometry = false;
    // A white wall can cover the complete frame. Compare against the default raster clear,
    // rather than assuming that geometry must contain more than one flat material color.
    const QRgb background = qRgb(0, 0, 0);
    for (int32 y = 0; y < image.height(); ++y)
    {
        for (int32 x = 0; x < image.width(); ++x)
        {
            hasGeometry = hasGeometry == true || image.pixel(x, y) != background;
        }
    }
    CHECK(hasGeometry == true);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_WORLD_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(world.grab().save(capture) == true);
    }
    QString depthTarget;
    for (const RenderGraphTarget& target : renderer.GetPreviewOrNull()->GetTargetCatalogue().Targets)
    {
        if (target.IsDepth == true)
        {
            depthTarget = target.Name;
            break;
        }
    }
    REQUIRE(depthTarget.isEmpty() == false);
    const QImage color = image;
    renderer.GetPreviewOrNull()->SetOutputTarget(depthTarget);
    timer.restart();
    while (renderer.GetPreviewOrNull()->GetImage() == color && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(1);
        renderer.ServicePreview();
    }
    const QImage depth = renderer.GetPreviewOrNull()->GetImage();
    REQUIRE(depth != color);
    bool hasDepthVariation = false;
    const QRgb firstDepth = depth.pixel(0, 0);
    for (int32 y = 0; y < depth.height(); ++y)
    {
        for (int32 x = 0; x < depth.width(); ++x)
        {
            hasDepthVariation = hasDepthVariation == true || depth.pixel(x, y) != firstDepth;
        }
    }
    CHECK(hasDepthVariation == true);
    if (capture.isEmpty() == false)
    {
        REQUIRE(depth.save(capture + QStringLiteral(".depth.png")) == true);
    }
    world.StopPreview();
    renderer.SetPreviewSource(nullptr);
}

TEST_CASE("Staircase2 previews typed glass and exports the same World for the SDK", "[.staircase2-clear-glass]")
{
    const QString source = qEnvironmentVariable("LUDUS_STAIRCASE2_SOURCE");
    const QString output = qEnvironmentVariable("LUDUS_STAIRCASE2_CLEAR_GLASS_EXPORT");
    if (source.isEmpty() == true || output.isEmpty() == true)
    {
        SKIP("Set LUDUS_STAIRCASE2_SOURCE to scene-v4.pbrt and LUDUS_STAIRCASE2_CLEAR_GLASS_EXPORT to an evidence "
             "directory.");
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QDir exportDirectory(output);
    REQUIRE(QDir().mkpath(exportDirectory.path()) == true);
    const ToolingPaths tooling{{}, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RendererWorkspace workspace(tooling);
    WorldWorkspace world(tooling, nullptr);
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    const QString worldPath = QDir(project.path()).filePath(QStringLiteral("staircase2.world.json"));
    REQUIRE(world.Create(worldPath) == true);
    LevelWorkspace* levelOrNull = world.findChild<LevelWorkspace*>();
    REQUIRE(levelOrNull != nullptr);
    REQUIRE(world.ImportScene(source) == true);
    constexpr int32 TIMEOUT_MILLISECONDS = 120000;
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (isReady() == false && elapsed.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        INFO(workspace.GetStatusText().toStdString());
        INFO(workspace.GetRenderProblem().toStdString());
        INFO(levelOrNull->StatusText().toStdString());
        REQUIRE(isReady() == true);
    };
    waitFor([&]() { return world.CanSave() == true; });
    world.ResumePreview();
    waitFor([&]() { return world.GetRenderPreview().Scene().Objects.isEmpty() == false; });
    const RenderScene& extracted = world.GetRenderPreview().Scene();
    bool hasTypedGlass = false;
    for (const PreviewObject& object : extracted.Objects)
    {
        const ludus::resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(extracted, object.Id);
        hasTypedGlass = hasTypedGlass == true ||
                        (materialOrNull != nullptr &&
                         ludus::content::scene_format::IsDielectricModel(materialOrNull->Scattering.Model) == true);
    }
    REQUIRE(hasTypedGlass == true);
    REQUIRE(world.Save() == true);
    waitFor([&]() { return world.Dirty() == false; });
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    previewOrNull->SetDirectPresentation(false);
    QComboBox* sizeOrNull = levelOrNull->GetViewport().findChild<QComboBox*>(QStringLiteral("viewportSize"));
    REQUIRE(sizeOrNull != nullptr);
    const int32 fixedSize = sizeOrNull->findText(QStringLiteral("720p"));
    REQUIRE(fixedSize >= 0);
    sizeOrNull->setCurrentIndex(fixedSize);
    const QSize fixedExtent(1280, 720);
    waitFor([&]() {
        return workspace.IsUsingDefaultRenderer() == true && previewOrNull->GetImage().size() == fixedExtent;
    });
    const QImage baseline = previewOrNull->GetImage();
    QAction* glassOrNull = world.findChild<QAction*>(QStringLiteral("viewportClearGlassAction"));
    REQUIRE(glassOrNull != nullptr);
    glassOrNull->trigger();
    waitFor([&]() {
        renderer::ViewDescription presented;
        return previewOrNull->TryGetPresentedView(presented) == true && presented.RasterClearGlassThicknessMetres > 0 &&
               previewOrNull->GetImage().size() == fixedExtent && previewOrNull->GetImage() != baseline;
    });
    REQUIRE(baseline.save(exportDirectory.filePath(QStringLiteral("world-baseline.png"))) == true);
    REQUIRE(previewOrNull->GetImage().save(exportDirectory.filePath(QStringLiteral("world-glass.png"))) == true);
    glassOrNull->trigger();
    waitFor([&]() {
        renderer::ViewDescription presented;
        return previewOrNull->TryGetPresentedView(presented) == true &&
               presented.RasterClearGlassThicknessMetres == 0 && previewOrNull->GetImage() == baseline;
    });

    QString exportError;
    const bool isExported = ExportCookedWorldScene(project.path(),
                                                   world.Document(),
                                                   exportDirectory.filePath(QStringLiteral("scene.luscn")),
                                                   exportDirectory.filePath(QStringLiteral("scene.manifest.json")),
                                                   exportError);
    INFO(exportError.toStdString());
    REQUIRE(isExported == true);
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
}

TEST_CASE("Viewport exposure adjusts the live frame without editing the graph",
          "[editor][render-graph][world-graph][viewport-exposure]")
{
    {
        const DeviceFixture probe;
        if (probe.IsAvailable == false)
        {
            SKIP("No GPU adapter on this host");
        }
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    REQUIRE(source.SetScene(MakeScene({.25F, .5F, .75F, 1})) == true);
    REQUIRE(source.Start() == true);
    RenderGraphPreview* graph = workspace.GetPreviewOrNull();
    REQUIRE(graph != nullptr);
    const auto waitForRevision = [&](uint64 previous) {
        for (const WaitBudget budget; budget.HasTime() == true;)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
            if (graph->GetPresentedRevision() > previous)
            {
                return true;
            }
        }
        return false;
    };
    REQUIRE(waitForRevision(0) == true);
    const QImage authored = graph->GetImage();
    REQUIRE(authored.isNull() == false);
    QAction* button = viewport.findChild<QAction*>(QStringLiteral("viewportExposureAction"));
    QDoubleSpinBox* exposure = viewport.findChild<QDoubleSpinBox*>(QStringLiteral("viewportExposureStops"));
    QAction* reset = viewport.findChild<QAction*>(QStringLiteral("viewportResetExposure"));
    QComboBox* targets = viewport.findChild<QComboBox*>(QStringLiteral("worldGraphTargets"));
    REQUIRE(button != nullptr);
    REQUIRE(exposure != nullptr);
    REQUIRE(reset != nullptr);
    REQUIRE(targets != nullptr);
    CHECK(button->isEnabled() == true);
    CHECK(exposure->value() == 0);
    CHECK(reset->isEnabled() == false);

    const uint64 generation = graph->GetPresentedGeneration();
    const uint64 revision = graph->GetPresentedRevision();
    const QJsonObject navigation = source.Navigation();
    exposure->setValue(-2);
    REQUIRE(waitForRevision(revision) == true);
    const QImage darkened = graph->GetImage();
    CHECK(darkened != authored);
    CHECK(graph->GetPresentedGeneration() == generation);
    CHECK(source.Navigation() == navigation);
    CHECK(workspace.IsDirty() == false);

    const int32 debug = targets->findText(QStringLiteral("Debug: Albedo"));
    REQUIRE(debug > 0);
    targets->setCurrentIndex(debug);
    CHECK(button->isEnabled() == false);
    CHECK(exposure->isEnabled() == false);
    targets->setCurrentIndex(0);
    CHECK(button->isEnabled() == true);
    CHECK(exposure->value() == -2);
    CHECK(reset->isEnabled() == true);
    const uint64 beforeReset = graph->GetPresentedRevision();
    reset->trigger();
    REQUIRE(waitForRevision(beforeReset) == true);
    CHECK(graph->GetImage() == authored);
    CHECK(graph->GetPresentedGeneration() == generation);
    CHECK(exposure->value() == 0);
    CHECK(workspace.IsDirty() == false);

    // Without an Atmosphere, Automatic keeps the graph's exposure. Typing an EV100 selects the physical camera.
    QAction* automatic = viewport.findChild<QAction*>(QStringLiteral("viewportExposureAutomatic"));
    QAction* graphExposure = viewport.findChild<QAction*>(QStringLiteral("viewportExposureGraph"));
    QDoubleSpinBox* exposureValue = viewport.findChild<QDoubleSpinBox*>(QStringLiteral("viewportExposureValue100"));
    REQUIRE(automatic != nullptr);
    REQUIRE(graphExposure != nullptr);
    REQUIRE(exposureValue != nullptr);
    CHECK(automatic->isChecked() == true);
    CHECK(source.ResolveExposure().Mode == renderer::ExposureMode::Graph);
    constexpr float64 MANUAL_EXPOSURE_VALUE = 3;
    const uint64 beforeManual = graph->GetPresentedRevision();
    exposureValue->setValue(MANUAL_EXPOSURE_VALUE);
    REQUIRE(waitForRevision(beforeManual) == true);
    CHECK(source.GetExposureMode() == ViewportExposureMode::Manual);
    CHECK(source.ResolveExposure().Mode == renderer::ExposureMode::Physical);
    CHECK(source.ResolveExposure().ExposureValue100 == static_cast<float32>(MANUAL_EXPOSURE_VALUE));
    CHECK(graph->GetImage() != authored);
    CHECK(graph->GetPresentedGeneration() == generation);
    const uint64 beforeGraph = graph->GetPresentedRevision();
    graphExposure->trigger();
    REQUIRE(waitForRevision(beforeGraph) == true);
    CHECK(source.GetExposureMode() == ViewportExposureMode::Graph);
    CHECK(graph->GetImage() == authored);
    CHECK(workspace.IsDirty() == false);

    source.Stop();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("Automatic viewport exposure meters the World's Sun, sky and Moon", "[editor][render-graph][exposure]")
{
    RenderPreview source;
    RenderScene scene = MakeScene({1, 1, 1, 1});
    constexpr float32 EARTH_SUN_LUX = 133'800;
    constexpr uint64 SUN_SOURCE_ID = 11;
    scene.Atmosphere.IsEnabled = true;
    scene.Atmosphere.ShouldLightScene = true;
    scene.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    scene.Atmosphere.SolarIlluminance = {EARTH_SUN_LUX, EARTH_SUN_LUX, EARTH_SUN_LUX};
    scene.Atmosphere.SunSourceId = SUN_SOURCE_ID;
    // The linked Sun's own light is metered through the Atmosphere, after transmittance, not again here.
    scene.AuthoredLights.Lights[0] =
    {
        .SourceId = SUN_SOURCE_ID,
        .Kind = renderer::LightKind::Directional,
        .Intensity = EARTH_SUN_LUX,
        .Direction = {0, -1, 0},
    };
    scene.AuthoredLights.Count = 1;
    REQUIRE(source.SetScene(scene) == true);
    CHECK(source.GetExposureMode() == ViewportExposureMode::Automatic);
    const ViewportExposure noon = source.ResolveExposure();
    CHECK(noon.Mode == renderer::ExposureMode::Physical);
    CHECK(noon.ExposureValue100 > 14);
    CHECK(noon.ExposureValue100 < 16);

    // At night the natural night sky sets the exposure, and a full Moon overhead brightens the reading.
    constexpr float32 NIGHT_SINE = -0.5F;
    scene.Atmosphere.DirectionToSunWorld = {math::Sqrt(1 - NIGHT_SINE * NIGHT_SINE), NIGHT_SINE, 0};
    scene.Identity = QByteArrayLiteral("exposure-night");
    REQUIRE(source.SetScene(scene) == true);
    const ViewportExposure night = source.ResolveExposure();
    CHECK(night.ExposureValue100 == Catch::Approx(renderer::ComputeIncidentExposureValue100(0)).margin(0.01));
    constexpr float32 FULL_MOON_LUX = 0.25F;
    constexpr uint64 MOON_SOURCE_ID = 12;
    scene.AuthoredLights.Lights[1] =
    {
        .SourceId = MOON_SOURCE_ID,
        .Kind = renderer::LightKind::Directional,
        .Intensity = FULL_MOON_LUX,
        .Direction = {0, -1, 0},
    };
    scene.AuthoredLights.Count = 2;
    scene.Identity = QByteArrayLiteral("exposure-moonlight");
    REQUIRE(source.SetScene(scene) == true);
    const ViewportExposure moonlight = source.ResolveExposure();
    CHECK(moonlight.ExposureValue100 ==
          Catch::Approx(renderer::ComputeIncidentExposureValue100(static_cast<float64>(FULL_MOON_LUX))).margin(0.01));

    // The physical camera and graph exposure ignore the meter; invalid values preserve the camera.
    constexpr float32 MANUAL_EXPOSURE_VALUE = 12;
    source.SetManualExposureValue100(MANUAL_EXPOSURE_VALUE);
    source.SetManualExposureValue100(renderer::MAX_EXPOSURE_VALUE_100 + 1);
    source.SetExposureMode(ViewportExposureMode::Manual);
    CHECK(source.ResolveExposure().ExposureValue100 == MANUAL_EXPOSURE_VALUE);
    source.SetExposureMode(ViewportExposureMode::Graph);
    CHECK(source.ResolveExposure().Mode == renderer::ExposureMode::Graph);

    // Worlds without an Atmosphere keep the graph exposure their lights were authored for.
    source.SetExposureMode(ViewportExposureMode::Automatic);
    scene.Atmosphere.IsEnabled = false;
    scene.Identity = QByteArrayLiteral("exposure-no-atmosphere");
    REQUIRE(source.SetScene(scene) == true);
    CHECK(source.ResolveExposure().Mode == renderer::ExposureMode::Graph);
}

TEST_CASE("Viewport Work Light follows the live camera without entering the scene or capture view",
          "[editor][render-graph][world-graph][work-light]")
{
    {
        const DeviceFixture probe;
        if (probe.IsAvailable == false)
        {
            SKIP("No GPU adapter on this host");
        }
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    const RenderScene scene = MakeCookedScene();
    REQUIRE(source.SetScene(scene) == true);
    REQUIRE(source.Start() == true);
    RenderGraphPreview* graph = workspace.GetPreviewOrNull();
    REQUIRE(graph != nullptr);
    const auto waitForRevision = [&](uint64 previous) {
        for (const WaitBudget budget; budget.HasTime() == true;)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
            if (graph->GetPresentedRevision() > previous)
            {
                return true;
            }
        }
        return false;
    };
    REQUIRE(waitForRevision(0) == true);
    const QImage dark = graph->GetImage();
    REQUIRE(dark.isNull() == false);
    QAction* workLightButton = viewport.findChild<QAction*>(QStringLiteral("viewportWorkLightAction"));
    REQUIRE(workLightButton != nullptr);
    REQUIRE(workLightButton->isEnabled() == true);
    CHECK(workLightButton->isChecked() == false);
    const uint64 generation = graph->GetPresentedGeneration();
    const uint64 darkRevision = graph->GetPresentedRevision();
    const QJsonObject navigation = source.Navigation();
    workLightButton->trigger();
    REQUIRE(waitForRevision(darkRevision) == true);
    CHECK(workLightButton->isChecked() == true);
    CHECK(graph->GetImage() != dark);
    CHECK(graph->GetExtractionLights().isEmpty() == true);
    CHECK(source.Scene().AuthoredLights.Count == 0);
    CHECK(source.Scene().Identity == scene.Identity);
    CHECK(source.Navigation() == navigation);
    CHECK(workspace.IsDirty() == false);

    const QSize extent = graph->GetImage().size();
    renderer::ViewDescription captureView;
    QString error;
    REQUIRE(source.DescribeConventionalView(static_cast<uint32>(extent.width()),
                                            static_cast<uint32>(extent.height()),
                                            captureView,
                                            error) == true);
    CHECK(captureView.ShouldShowWorkLight == false);

    // Moving the camera beyond the light's range leaves the test triangle dark even with Work Light on.
    const uint64 litRevision = graph->GetPresentedRevision();
    constexpr float32 DISTANCE_BEYOND_WORK_LIGHT_METRES = 24;
    source.SetOrbitDistance(DISTANCE_BEYOND_WORK_LIGHT_METRES);
    REQUIRE(waitForRevision(litRevision) == true);
    const QImage distant = graph->GetImage();
    const uint64 distantRevision = graph->GetPresentedRevision();
    workLightButton->trigger();
    REQUIRE(waitForRevision(distantRevision) == true);
    CHECK(workLightButton->isChecked() == false);
    CHECK(graph->GetImage() == distant);
    CHECK(graph->GetPresentedGeneration() == generation);

    source.Stop();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("World graph frames wait for import publication without erasing the last view",
          "[editor][render-graph][world-graph]")
{
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    REQUIRE(source.SetScene(MakeScene({1, 0, 0, 1})) == true);
    REQUIRE(source.Start() == true);
    const auto waitForRevision = [&](uint64 previous) {
        for (const WaitBudget budget; budget.HasTime() == true;)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
            if (workspace.GetPreviewOrNull()->GetPresentedRevision() > previous)
            {
                return true;
            }
        }
        return false;
    };
    REQUIRE(waitForRevision(0) == true);
    WorldGraphView* graphView = viewport.findChild<WorldGraphView*>();
    REQUIRE(graphView != nullptr);
    CHECK(graphView->GetImage().isNull() == true);
    viewport.ShowFrame();
    const QImage shown = graphView->GetImage();
    REQUIRE(shown.isNull() == false);
    const uint64 revision = workspace.GetPreviewOrNull()->GetPresentedRevision();
    viewport.HoldFrame();
    RenderScene replacement = MakeScene({0, 0, 1, 1});
    replacement.Identity = QByteArrayLiteral("replacement-candidate");
    REQUIRE(source.SetScene(replacement) == true);
    REQUIRE(waitForRevision(revision) == true);
    CHECK(graphView->GetImage() == shown);
    CHECK(workspace.GetPreviewOrNull()->GetImage() != shown);
    viewport.ShowFrame();
    CHECK(graphView->GetImage() == workspace.GetPreviewOrNull()->GetImage());
    source.Stop();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("Changing graph output during readback never publishes the superseded attachment",
          "[editor][render-graph][world-graph]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("no headless GPU adapter");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    preview.SetExtraction(MakeExtraction({1, 0, 0, 1}, 1));
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() != 0; }) == true);
    const QImage color = preview.GetImage();
    QString depth;
    for (const RenderGraphTarget& target : preview.GetTargetCatalogue().Targets)
    {
        if (target.IsDepth == true)
        {
            depth = target.Name;
        }
    }
    REQUIRE(depth.isEmpty() == false);
    preview.SetOutputTarget(depth);
    REQUIRE(TickUntil(preview, [&]() { return preview.IsCopyingOutput() == true; }) == true);
    QSignalSpy presented(&preview, &RenderGraphPreview::FramePresented);
    preview.SetOutputTarget({});
    REQUIRE(TickUntil(preview, [&]() { return presented.isEmpty() == false; }) == true);
    CHECK(preview.GetImage() == color);
    preview.Detach();
}

TEST_CASE("World grid uses scene depth without writing it in the project graph", "[editor][grid][render-graph-preview]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    RenderScene scene = MakeScene({.9F, .2F, .8F, 1});
    scene.Meshes[0].Positions = {{-.6F, -.6F, 1}, {.6F, -.6F, 1}, {.6F, .6F, 1}, {-.6F, .6F, 1}};
    scene.Meshes[0].Indices = {0, 1, 2, 2, 3, 0};
    scene.Meshes[0].Normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    renderer::ViewDescription view;
    view.OrthographicCamera = true;
    view.CameraPosition = {0, 0, 5};
    // Conventional finite camera: Z=1 is in front of the grid's Z=0 plane.
    view.WorldToClip.Columns[2].Z = -.1F;
    view.WorldToClip.Columns[3].Z = .5F;
    uint64 revision = 0;
    const auto render = [&](bool isGridVisible) {
        view.WorldGrid = { .IsVisible = isGridVisible, .FocusDistance = 5, .Width = WIDTH, .Height = HEIGHT };
        RenderGraphExtraction extraction;
        QString error;
        REQUIRE(MakeRenderGraphExtraction(scene, view, ++revision, extraction, error) == true);
        preview.SetExtraction(extraction);
        REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision; }) == true);
        return preview.GetImage().copy();
    };
    const QImage sceneOnly = render(false);
    preview.SetInspectedTarget(QStringLiteral("Main/depth"));
    REQUIRE(TickUntil(preview, [&]() { return preview.GetInspectedRevision() == revision; }) == true);
    REQUIRE(preview.GetInspectedTexture().IsValid() == true);
    const QByteArray depthWithoutGrid = preview.GetInspectedTexture().Bytes;
    const QImage withGrid = render(true);
    preview.SetInspectedTarget(QStringLiteral("Main/depth"));
    REQUIRE(TickUntil(preview, [&]() { return preview.GetInspectedRevision() == revision; }) == true);
    REQUIRE(preview.GetInspectedTexture().IsValid() == true);
    CHECK(preview.GetInspectedTexture().Bytes == depthWithoutGrid);
    usize changedOutside = 0;
    for (int32 y = 0; y < HEIGHT; ++y)
    {
        for (int32 x = 0; x < WIDTH; ++x)
        {
            const bool isInterior = x > WIDTH / 4 && x < WIDTH * 3 / 4 && y > HEIGHT / 4 && y < HEIGHT * 3 / 4;
            if (isInterior == true)
            {
                CHECK(withGrid.pixel(x, y) == sceneOnly.pixel(x, y));
            }
            else if (withGrid.pixel(x, y) != sceneOnly.pixel(x, y))
            {
                ++changedOutside;
            }
        }
    }
    CHECK(changedOutside > 20);
    // Geometry behind the grid must remain visible between lines, while the axes cross it.
    for (math::Vector3& positionWorld : scene.Meshes[0].Positions)
    {
        positionWorld.Z = -1;
    }
    const QImage behindOnly = render(false);
    const QImage behindGrid = render(true);
    CHECK(behindGrid.pixel(WIDTH / 2, HEIGHT / 2) != behindOnly.pixel(WIDTH / 2, HEIGHT / 2));
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_SCENE_GRID_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(withGrid.save(capture) == true);
        REQUIRE(behindGrid.save(capture + QStringLiteral("-behind.png")) == true);
    }
    preview.Detach();
}

TEST_CASE("Live preview fits the tightest ray buffer at the runtime's rounded extent",
          "[editor][render-graph][preview][size]")
{
    // A 96-byte hit record at full size, plus a second buffer at half scale.
    StaticArray<format::Resource, 2> buffers{};
    format::Resource& hits = buffers[0];
    hits.Kind = format::Aspect::Buffer;
    hits.Width = 96;
    hits.Height = 1;
    hits.ViewNumerator = 1;
    hits.BytesPerPixel = hits.Width;
    format::Resource& history = buffers[1];
    history = hits;
    history.ViewDenominator = 2;
    history.Width = 512;
    history.BytesPerPixel = history.Width;
    const BorrowedView<const format::Resource> resources{buffers.GetData(), buffers.GetSize()};
    const QSize drawable(3840, 2160);
    const QSize fitted = FitGraphPreviewSize(drawable, resources);
    CHECK(fitted.width() < drawable.width());
    CHECK(fitted.height() < drawable.height());
    CHECK(fitted == drawable.scaled(fitted.width(), fitted.width(), Qt::KeepAspectRatio));
    format::Resource resolved{};
    for (const format::Resource& buffer : resources)
    {
        REQUIRE(renderer::ResolveRenderGraphResource(buffer,
                                                     static_cast<uint32>(fitted.width()),
                                                     static_cast<uint32>(fitted.height()),
                                                     resolved) == rhi::RasterStatus::Ready);
    }
    const QSize next = drawable.scaled(fitted.width() + 1, fitted.width() + 1, Qt::KeepAspectRatio);
    CHECK(renderer::ResolveRenderGraphResource(history,
                                               static_cast<uint32>(next.width()),
                                               static_cast<uint32>(next.height()),
                                               resolved) == rhi::RasterStatus::CapacityExceeded);
    history.ViewNumerator = 0;
    CHECK(FitGraphPreviewSize(drawable, resources).width() > fitted.width());
    CHECK(FitGraphPreviewSize({1920, 1080}, resources) == QSize(1920, 1080));
    CHECK(FitGraphPreviewSize({0, 0}, resources) == QSize(0, 0));
    hits.ViewNumerator = 0;
    CHECK(FitGraphPreviewSize(drawable, resources) == drawable);
}

TEST_CASE("Live preview sizes the incoming compute graph independently of exact requests and raster",
          "[editor][render-graph][preview][size]")
{
    // Decode the shipped compute graph without allocating a large GPU buffer. Its 32-byte hit records fit
    // a 4K viewport, but a larger drawable needs a smaller reference before the first Stage.
    const QSize large(5120, 2880);
    const QSize smaller(3840, 2160);
    RenderGraphPreview preview = MakePreview();
    preview.SetViewportSize(large);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_COMPUTE_BVH_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Waiting);
    const QSize fitted = preview.GetTargetSize();
    CHECK(fitted.width() < large.width());
    CHECK(fitted.height() < large.height());
    CHECK(fitted.width() >= smaller.width());
    preview.SetViewportSize(smaller);
    CHECK(preview.GetTargetSize() == smaller);
    preview.SetReferenceSize(large);
    CHECK(preview.GetTargetSize() == large);
    preview.SetViewportSize(large);
    CHECK(preview.GetTargetSize() == fitted);
    REQUIRE(preview.Load(GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Waiting);
    CHECK(preview.GetTargetSize() == large);
}

TEST_CASE("view-relative preview resizes without losing its last completed image",
          "[editor][render-graph][preview][size][resource-inspection-preview]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No headless GPU adapter is available");
    }
    QByteArray relative = ReadFixture();
    constexpr qsizetype VIEW_NUMERATOR_FIELD = 6;
    constexpr qsizetype VIEW_DENOMINATOR_FIELD = 7;
    const uint32 version = ReadFixtureWord(relative, sizeof(uint32));
    const qsizetype headerBytes = static_cast<qsizetype>(format::GetPackageHeaderBytes(version));
    for (qsizetype resource = 0; resource < static_cast<qsizetype>(host::RESOURCE_COUNT); ++resource)
    {
        const qsizetype start = headerBytes + resource * static_cast<qsizetype>(format::RESOURCE_RECORD_BYTES);
        // Fixture is little-endian; a one-byte change suffices for the small test ratios.
        relative[start + VIEW_NUMERATOR_FIELD * static_cast<qsizetype>(sizeof(uint32))] = 1;
        relative[start + VIEW_DENOMINATOR_FIELD * static_cast<qsizetype>(sizeof(uint32))] = 2;
    }
    QTemporaryDir directory;
    const QString runtime = WriteBytes(directory, QStringLiteral("relative.lurgrt"), relative);
    RenderGraphPreview preview = MakePreview();
    preview.SetReferenceSize({192, 128});
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, 1));
    REQUIRE(preview.Load(runtime) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetImage().size() == QSize(96, 64); }) == true);
    const QImage first = preview.GetImage();
    CHECK(preview.HasPresentedCatalogue() == true);
    bool hasAwaitedPresentation = false;
    QObject resizeObserver;
    QObject::connect(&preview, &RenderGraphPreview::TargetsChanged, &resizeObserver, [&]() {
        CHECK(preview.HasPresentedCatalogue() == false);
        hasAwaitedPresentation = true;
    });
    preview.SetReferenceSize({193, 129});
    CHECK(preview.GetImage() == first);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetImage().size() == QSize(97, 65); }) == true);
    CHECK(hasAwaitedPresentation == true);
    CHECK(preview.HasPresentedCatalogue() == true);
    CHECK(preview.GetPresentedGeneration() == 1);
    CHECK(preview.GetPresentedRevision() == 1);
    const QImage resized = preview.GetImage();
    preview.SetReferenceSize({0, 0});
    preview.Tick();
    CHECK(preview.GetImage() == resized);
    preview.SetReferenceSize({100000, 100000});
    preview.Tick();
    CHECK(preview.GetImage() == resized);
    CHECK(preview.GetDisplayStatus().contains(QStringLiteral("rejected")) == true);
    preview.SetReferenceSize({257, 193});
    REQUIRE(TickUntil(preview, [&]() { return preview.GetImage().size() == QSize(129, 97); }) == true);
    // Another preview owns its own reference; a fixed export does not inherit the first view's size.
    RenderGraphPreview fixed = MakePreview();
    fixed.SetReferenceSize({3840, 2160});
    REQUIRE(fixed.Attach(device.Device, device.Surface) == true);
    fixed.SetExtraction(MakeExtraction({1, 0, 0, 1}, 1));
    REQUIRE(fixed.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(fixed, [&]() { return fixed.GetImage().size() == QSize(WIDTH, HEIGHT); }) == true);
    CHECK(preview.GetImage().size() == QSize(129, 97));
}

TEST_CASE("drawable reference pixels are retained before the edit preview cap", "[editor][render-graph][preview][size]")
{
    RenderPreview viewport;
    viewport.Resize(3840, 2160);
    CHECK(viewport.GetDrawableSize() == QSize(3840, 2160));
    CHECK(viewport.WindowInfo().Width < 3840);
    viewport.Resize(0, 0);
    CHECK(viewport.GetDrawableSize().isEmpty() == true);
}

TEST_CASE("Viewport forces authored raster before attaching a device", "[editor][render-graph][selection]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment());
    preview.SetForceRaster(true);
    const QString ray = QStringLiteral(LUDUS_EDITOR_RAY_GRAPH_FIXTURE);
    const QString raster = GetDefaultRenderGraphRuntime();
    REQUIRE(preview.Load(ray, raster) == RenderGraphPreviewLoad::Waiting);
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(MakeExtraction({.25F, .5F, .75F, 1}, 1));
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() != 0; }) == true);
    CHECK(preview.GetReport().ActiveRenderer == renderer::RenderGraphRenderer::Raster);
    CHECK(preview.GetStatus().contains(QStringLiteral("Force raster")) == true);
    const QColor center =
        preview.GetImage().pixelColor(preview.GetImage().width() / 2, preview.GetImage().height() / 2);
    // The forced raster fallback is the engine default graph, whose ToneMap maps the unlit tint's emission.
    CheckColor(center, MapDefaultGraphColor({.25F, .5F, .75F}));
    const QImage last = preview.GetImage();
    CHECK(preview.Load(ray, ray) == RenderGraphPreviewLoad::Unsupported);
    CHECK(preview.GetImage().cacheKey() == last.cacheKey());
    CHECK(preview.Load(ray) == RenderGraphPreviewLoad::Unsupported);
    CHECK(preview.GetImage().cacheKey() == last.cacheKey());
    preview.Detach();
}
TEST_CASE("Force raster draws the engine default graph instead of an authored raster graph",
          "[editor][render-graph][selection]")
{
    // A project graph without a RayTracing pass (an authored raster graph, or one tracing rays in compute
    // pipelines) used to ignore Force raster. A graph without the clustered deferred programs draws a World with an
    // Atmosphere without its cloud layer. Force raster uses the engine default graph to draw clouds.
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment());
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    const auto isCloudLayerOmitted = [&preview]() {
        return (preview.GetUnrenderedWorldFeatures() &
                renderer::GetWorldFeatureBit(renderer::WorldFeature::CloudLayer)) != 0;
    };
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument document;
    REQUIRE(document.LoadSchema(schema, error) == true);
    REQUIRE(document.New(error) == true);
    const identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    QString cubeId;
    QString sunId;
    QString atmosphereId;
    REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Cube"), cubeId, error) == true);
    constexpr float32 SUN_ILLUMINANCE_LUX = 120000;
    const WorldSunPlacement placement
    {
        .RotationDegrees = ComputeWorldLightRotationDegrees({0, -1, 0}),
        .IlluminanceLux = SUN_ILLUMINANCE_LUX,
    };
    REQUIRE(CreateWorldSun(document, entropy, placement, sunId, error) == true);
    REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Atmosphere"), atmosphereId, error) == true);
    const QJsonObject entity = document.Entity(atmosphereId);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    const QString atmosphereComponent = GetWorldAtmosphereComponentId();
    QJsonObject atmosphere = components.value(atmosphereComponent).toObject();
    atmosphere.insert(QStringLiteral("sun"), sunId);
    const auto extractSavedWorld = [&](bool hasClouds, uint64 revision, RenderGraphExtraction& outExtraction) {
        const QJsonValue climate =
            hasClouds == true ? QJsonValue(tests::MakeGoldenWorldClimate()) : QJsonValue(QJsonValue::Undefined);
        REQUIRE(document.SetClimate(climate, error) == true);
        atmosphere.insert(QStringLiteral("clouds"), false);
        atmosphere.insert(QStringLiteral("localFog"), hasClouds == true ? 0.1 : 0.0);
        atmosphere.insert(QStringLiteral("fogVolume"), cubeId);
        atmosphere.insert(QStringLiteral("climateFog"), hasClouds);
        components.insert(atmosphereComponent, atmosphere);
        REQUIRE(document.Edit(atmosphereId, components, entity.value(QStringLiteral("name")).toString(), error) ==
                true);
        QFile savedWorld(WriteBytes(directory, QStringLiteral("clouds.world.json"), document.Encode()));
        REQUIRE(savedWorld.open(QIODevice::ReadOnly) == true);
        WorldDocument loaded;
        REQUIRE(loaded.LoadSchema(schema, error) == true);
        REQUIRE(loaded.Load(savedWorld.readAll(), error) == true);
        RenderScene scene;
        REQUIRE(RenderScene::Load(directory.path(), loaded, scene, error) == true);
        renderer::ViewDescription view;
        REQUIRE(scene.View({ .Width = WIDTH, .Height = HEIGHT, .ShouldUseConventionalDepth = true }, view, error) ==
                true);
        REQUIRE(MakeRenderGraphExtraction(scene, view, revision, outExtraction, error) == true);
        CHECK(outExtraction.View.Atmosphere.IsEnabled == true);
        CHECK(outExtraction.View.Atmosphere.Clouds.IsEnabled == hasClouds);
    };
    RenderGraphExtraction extraction;
    extractSavedWorld(true, 1, extraction);
    const renderer::CloudWeatherMap authoredMap = extraction.View.Atmosphere.Clouds.Weather.Map;
    REQUIRE(authoredMap.IsEnabled == true);
    preview.SetExtraction(extraction);
    const QString forward = QStringLiteral(LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE);
    const QString raster = GetDefaultRenderGraphRuntime();
    REQUIRE(raster.isEmpty() == false);
    QFile runtime(forward);
    QFile names(GetTargetNamesPath(forward));
    REQUIRE(runtime.open(QIODevice::ReadOnly) == true);
    REQUIRE(names.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = runtime.readAll();
    const RenderGraphPreviewSource source =
    {
        .InputIdentity = QByteArrayLiteral("forward-source"),
        .Configuration = QStringLiteral("Forward"),
        .Generation =
            QJsonDocument::fromJson(names.readAll()).object().value(QStringLiteral("generation")).toString().toLatin1(),
        .RuntimeIdentity = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(),
    };
    REQUIRE(preview.Load(forward, raster, source) == RenderGraphPreviewLoad::Staged);
    // The forward graph has no clustered deferred programs, so it draws the World and omits the Atmosphere.
    const bool hasForwardFrame = TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; });
    INFO(preview.GetStatus().toStdString());
    REQUIRE(hasForwardFrame == true);
    CHECK(preview.WasExtractionRejected(1) == false);
    CHECK(isCloudLayerOmitted() == true);
    CHECK(preview.GetActivePackagePath() == forward);
    CHECK(preview.CanSwitchToRasterFallback() == true);

    const uint64 forwardGeneration = preview.GetPresentedGeneration();
    const QImage forwardImage = preview.GetImage();
    const QString forwardWarning = preview.GetWorldFeatureWarning();
    CHECK(forwardWarning.contains(QStringLiteral("Graph configuration “Forward”")) == true);
    // Thanks to Fan Lei et al., "GeoLinter: A Linting Framework for Choropleth Maps", IEEE TVCG 30(2), 2024,
    // https://arxiv.org/abs/2310.13707. This fixture checks the warning's diagnosis and applies its suggested repair.
    CHECK(forwardWarning.contains(QStringLiteral("Cloud layer")) == true);
    CHECK(forwardWarning.contains(QStringLiteral("Height and local fog")) == true);
    CHECK(forwardWarning.contains(QStringLiteral("Force raster")) == true);
    renderer::WorldFeatureSupport support{};
    REQUIRE(preview.GetWorldFeatureSupport(renderer::WorldFeature::CloudLayer, support) == true);
    CHECK(support == renderer::WorldFeatureSupport::NotRendered);

    RenderGraphPreviewSource replacement = source;
    replacement.Configuration = QStringLiteral("Rejected");
    const QString rejected = WriteBytes(directory, QStringLiteral("truncated.lurgrt"), bytes.left(TRUNCATED_BYTES));
    CHECK(preview.Load(rejected, raster, replacement) == RenderGraphPreviewLoad::Malformed);
    CHECK(preview.GetLoadProblem().contains(QStringLiteral("The runtime generation was rejected")) == true);
    CHECK(preview.GetImage() == forwardImage);
    CHECK(preview.GetPresentedGeneration() == forwardGeneration);
    CHECK(preview.GetWorldFeatureWarning() == forwardWarning);
    REQUIRE(preview.GetWorldFeatureSupport(renderer::WorldFeature::CloudLayer, support) == true);
    CHECK(support == renderer::WorldFeatureSupport::NotRendered);

    preview.SetForceRaster(true);
    CHECK(preview.GetWorldFeatureWarning() == forwardWarning);
    // The default graph replaces the forward graph and draws the same revision with the Atmosphere.
    const bool hasForcedFrame =
        TickUntil(preview, [&]() { return preview.GetPresentedGeneration() > forwardGeneration; });
    INFO(preview.GetStatus().toStdString());
    REQUIRE(hasForcedFrame == true);
    CHECK(preview.GetPresentedRevision() == 1);
    CHECK(preview.GetActivePackagePath() == raster);
    CHECK(preview.GetRequestedPackagePath() == rejected);
    CHECK(preview.GetReport().ActiveRenderer == renderer::RenderGraphRenderer::Raster);
    CHECK(isCloudLayerOmitted() == false);
    CHECK(preview.GetWorldFeatureWarning().isEmpty() == true);
    REQUIRE(preview.GetWorldFeatureSupport(renderer::WorldFeature::CloudLayer, support) == true);
    CHECK(support == renderer::WorldFeatureSupport::Supported);
    CHECK(preview.GetStatus().contains(QStringLiteral("Force raster")) == true);
    CHECK(preview.CanSwitchToRasterFallback() == false);
    renderer::ViewDescription restored;
    REQUIRE(preview.TryGetPresentedView(restored) == true);
    CHECK(restored.Atmosphere.Fog.LocalExtinctionPerMetre == 0.1F);
    CHECK(restored.Atmosphere.Fog.Volume.HalfSizeWorld.X > 0);
    CHECK(restored.Atmosphere.Fog.ShouldUseClimate == true);
    CHECK(restored.Atmosphere.Clouds.Weather.Map == authoredMap);
    CHECK(restored.Atmosphere.Clouds.Weather.Erosion > 0);

    // Reopen the valid project graph. Turning Force raster off makes it draw the World again.
    REQUIRE(preview.Load(forward, raster, source) == RenderGraphPreviewLoad::Staged);
    const uint64 forcedGeneration = preview.GetPresentedGeneration();
    preview.SetForceRaster(false);
    const bool hasRequestedFrame =
        TickUntil(preview, [&]() { return preview.GetPresentedGeneration() > forcedGeneration; });
    INFO(preview.GetStatus().toStdString());
    REQUIRE(hasRequestedFrame == true);
    CHECK(preview.GetPresentedRevision() == 1);
    CHECK(preview.GetActivePackagePath() == forward);
    CHECK(isCloudLayerOmitted() == true);
    CHECK(preview.CanSwitchToRasterFallback() == true);

    extractSavedWorld(false, 2, extraction);
    preview.SetExtraction(extraction);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == extraction.Revision; }) == true);
    CHECK(isCloudLayerOmitted() == false);
    CHECK(preview.GetWorldFeatureWarning().contains(QStringLiteral("Cloud layer")) == false);
    CHECK(preview.GetWorldFeatureWarning().contains(QStringLiteral("Atmosphere sky")) == true);
    preview.Detach();
}
TEST_CASE("Raster recovery loads the default package when the project package is missing",
          "[editor][render-graph][selection][viewport-recovery]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString requested = QDir(project.path()).filePath(QStringLiteral("missing.lurgrt"));
    const QString raster = GetDefaultRenderGraphRuntime();
    REQUIRE(raster.isEmpty() == false);
    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment());
    REQUIRE(preview.Load(requested, raster) == RenderGraphPreviewLoad::Unreadable);
    CHECK(preview.GetAttemptedPackagePath() == requested);
    CHECK(preview.GetLoadProblem().contains(QStringLiteral("missing.lurgrt")) == true);
    REQUIRE(preview.HasRasterRecovery() == true);
    preview.SetForceRaster(true);
    REQUIRE(preview.Load(requested, raster) == RenderGraphPreviewLoad::Waiting);
    CHECK(preview.GetLoadProblem().isEmpty() == true);
    CHECK(preview.GetAttemptedPackagePath() == raster);
    CHECK(preview.GetRequestedPackagePath() == requested);
    CHECK(preview.HasRasterRecovery() == false);

    const QString missingFallback = QDir(project.path()).filePath(QStringLiteral("missing-fallback.lurgrt"));
    REQUIRE(preview.Load(requested, missingFallback) == RenderGraphPreviewLoad::Unreadable);
    CHECK(preview.GetAttemptedPackagePath() == missingFallback);
    CHECK(preview.GetLoadProblem().contains(QStringLiteral("missing-fallback.lurgrt")) == true);
    CHECK(preview.HasRasterRecovery() == false);
}

#if defined(LUDUS_DEDICATED_RAY_WORLD)
TEST_CASE("Saved World selects the dedicated Metal ray graph and its authored raster fallback",
          "[editor][render-graph][selection][dedicated-ray]")
{
    DeviceFixture device({}, true);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    const QString root = QStringLiteral(LUDUS_DEDICATED_RAY_WORLD_ROOT);
    QFile schema(QDir(root).filePath(QStringLiteral("authoring/world.schema.json")));
    QFile savedWorld(QStringLiteral(LUDUS_DEDICATED_RAY_WORLD));
    REQUIRE(schema.open(QIODevice::ReadOnly) == true);
    REQUIRE(savedWorld.open(QIODevice::ReadOnly) == true);
    WorldDocument world;
    QString error;
    REQUIRE(world.LoadSchema(schema.readAll(), error) == true);
    REQUIRE(world.Load(savedWorld.readAll(), error) == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root, world, scene, error) == true);
    REQUIRE(scene.Objects.size() == 1);
    REQUIRE(scene.Cameras.size() == 1);
    constexpr uint32 EXTENT = 96;
    renderer::ViewDescription view;
    REQUIRE(scene.View({ .Camera = 0, .Width = EXTENT, .Height = EXTENT, .ShouldUseConventionalDepth = true },
                       view,
                       error) == true);
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);

    rhi::RayCapabilities capabilities;
    const rhi::RasterStatus status = rhi::GetRayCapabilities(device.Device, capabilities);
    REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Unsupported));
    const bool hasDedicatedPipeline = status == rhi::RasterStatus::Ready && capabilities.RayPipelines == true;
    const QString hardware = QStringLiteral(LUDUS_DEDICATED_RAY_HARDWARE);
    const QString raster = QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE);
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetReferenceSize(QSize(EXTENT, EXTENT));
    preview.SetExtraction(extraction);
    if (hasDedicatedPipeline == false)
    {
        REQUIRE(preview.Load(hardware) == RenderGraphPreviewLoad::Unsupported);
        CHECK(preview.GetStatus().contains(QStringLiteral("hardware RT pipeline is unavailable")) == true);
    }
    const RenderGraphPreviewLoad loaded = preview.Load(hardware, raster);
    INFO(preview.GetStatus().toStdString());
    REQUIRE(loaded == RenderGraphPreviewLoad::Staged);
    const bool hasPresentedWorld = TickUntil(preview, [&] { return preview.GetPresentedGeneration() == 1; });
    INFO(preview.GetStatus().toStdString());
    REQUIRE(hasPresentedWorld == true);
    CHECK(preview.GetActivePackagePath() == (hasDedicatedPipeline == true ? hardware : raster));
    CHECK(preview.GetPresentedRevision() == 1);
    const auto hasRedWorldPixels = [](const QImage& image) {
        for (int row = 0; row < image.height(); ++row)
        {
            for (int column = 0; column < image.width(); ++column)
            {
                const QColor pixel = image.pixelColor(column, row);
                if (pixel.red() > pixel.green() && pixel.red() > pixel.blue())
                {
                    return true;
                }
            }
        }
        return false;
    };
    CHECK(hasRedWorldPixels(preview.GetImage()) == true);
    if (hasDedicatedPipeline == false)
    {
        CHECK(preview.GetStatus().contains(QStringLiteral("hardware RT pipeline unavailable")) == true);
    }
    if (hasDedicatedPipeline == true)
    {
        const QImage previous = preview.GetImage();
        preview.SetForceRaster(true);
        CHECK(preview.GetImage().cacheKey() == previous.cacheKey());
        const bool hasPresentedRaster = TickUntil(preview, [&] {
            return preview.GetPresentedGeneration() > 1 && preview.GetActivePackagePath() == raster;
        });
        INFO(preview.GetStatus().toStdString());
        CAPTURE(static_cast<uint32>(preview.GetReport().CandidateFailureStage));
        REQUIRE(hasPresentedRaster == true);
    }
    CHECK(preview.GetActivePackagePath() == raster);
    CHECK(preview.GetReport().ActiveRenderer == renderer::RenderGraphRenderer::Raster);
    CHECK(preview.GetPresentedRevision() == 1);
    CHECK(hasRedWorldPixels(preview.GetImage()) == true);
    preview.Detach();
}
#endif

TEST_CASE("Force raster switches the live hardware renderer and restores automatic selection",
          "[editor][render-graph][selection]")
{
    DeviceFixture device({}, true);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    renderer::RenderGraphRenderer automatic;
    REQUIRE(renderer::SelectRenderGraphRenderer(device.Device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment());
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    RenderGraphExtraction extraction = MakeExtraction({1, 0, 0, 1}, 1);
    // Identity WorldToClip describes an orthographic camera for native camera-ray generation.
    extraction.View.OrthographicCamera = true;
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RAY_GRAPH_FIXTURE), GetDefaultRenderGraphRuntime()) ==
            RenderGraphPreviewLoad::Staged);
    const bool hasFirstFrame = TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 1; });
    INFO(preview.GetStatus().toStdString());
    REQUIRE(hasFirstFrame == true);
    CHECK(preview.GetReport().ActiveRenderer == automatic);
    const QImage initial = preview.GetImage();
    preview.SetForceRaster(true);
    CHECK(preview.GetImage().cacheKey() == initial.cacheKey());
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 2; }) == true);
    CHECK(preview.GetReport().ActiveRenderer == renderer::RenderGraphRenderer::Raster);
    CHECK(preview.GetStatus().contains(QStringLiteral("Force raster")) == true);
    const QImage raster = preview.GetImage();
    preview.SetForceRaster(false);
    CHECK(preview.GetImage().cacheKey() == raster.cacheKey());
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedGeneration() == 3; }) == true);
    CHECK(preview.GetReport().ActiveRenderer == automatic);
    CHECK(preview.GetPresentedRevision() == 1);
    preview.Detach();
}

TEST_CASE("A slow ray renderer suggests its raster fallback until a viewport claims it",
          "[editor][render-graph][selection][slow-frames]")
{
    DeviceFixture device({}, true);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    renderer::RenderGraphRenderer automatic;
    REQUIRE(renderer::SelectRenderGraphRenderer(device.Device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    if (automatic == renderer::RenderGraphRenderer::Raster)
    {
        SKIP("The ray fixture falls back to raster on this host");
    }
    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment());
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    // Every frame counts as slow, so the streak is reached without a slow GPU.
    preview.SetSlowFrameMilliseconds(0);
    RenderGraphExtraction extraction = MakeExtraction({1, 0, 0, 1}, 1);
    extraction.View.OrthographicCamera = true;
    preview.SetExtraction(extraction);
    QSignalSpy presented(&preview, &RenderGraphPreview::FramePresented);
    QSignalSpy slow(&preview, &RenderGraphPreview::SlowFramesDetected);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RAY_GRAPH_FIXTURE), GetDefaultRenderGraphRuntime()) ==
            RenderGraphPreviewLoad::Staged);
    // Each camera update draws one more frame, as navigating does.
    uint64 revision = 1;
    const auto presentUntil = [&](auto predicate) {
        return TickUntil(preview, [&]() {
            if (preview.GetPresentedRevision() == revision)
            {
                ++revision;
                preview.SetCamera(extraction.View, revision);
            }
            return predicate();
        });
    };
    REQUIRE(presentUntil([&]() { return presented.count() >= 1; }) == true);
    CHECK(slow.count() == 0); // The cold first frame never counts.
    REQUIRE(preview.CanSwitchToRasterFallback() == true);
    const qsizetype firstStreak = 1 + static_cast<qsizetype>(ViewportSlowFrameMonitor::SLOW_FRAME_STREAK);
    REQUIRE(presentUntil([&]() { return slow.count() >= 1; }) == true);
    CHECK(presented.count() == firstStreak);
    CHECK(slow.takeFirst().at(0).toDouble() >= 0);
    // Unclaimed (no visible viewport), the suggestion is announced again after the next streak.
    REQUIRE(presentUntil([&]() { return slow.count() >= 1; }) == true);
    slow.clear();
    CHECK(preview.TakeSlowFrameSuggestion() == true);
    CHECK(preview.TakeSlowFrameSuggestion() == false); // The second viewport does not ask again.
    const qsizetype claimedAt = presented.count();
    const qsizetype laterFrames = 2 * static_cast<qsizetype>(ViewportSlowFrameMonitor::SLOW_FRAME_STREAK);
    REQUIRE(presentUntil([&]() { return presented.count() >= claimedAt + laterFrames; }) == true);
    CHECK(slow.count() == 0);
    // Switching (the suggestion's action) selects the raster fallback, which nothing can replace.
    const uint64 rayGeneration = preview.GetPresentedGeneration();
    preview.SetForceRaster(true);
    REQUIRE(presentUntil([&]() { return preview.GetPresentedGeneration() != rayGeneration; }) == true);
    CHECK(preview.GetReport().ActiveRenderer == renderer::RenderGraphRenderer::Raster);
    CHECK(preview.CanSwitchToRasterFallback() == false);
    CHECK(preview.TakeSlowFrameSuggestion() == false);
    const qsizetype rasterAt = presented.count();
    REQUIRE(presentUntil([&]() { return presented.count() >= rasterAt + laterFrames; }) == true);
    CHECK(slow.count() == 0);
    preview.Detach();
    CHECK(preview.CanSwitchToRasterFallback() == false);
}

TEST_CASE("Runtime activation selects the authored hardware or raster package", "[editor][render-graph][selection]")
{
    bool shouldRequestRay = false;
    SECTION("Default device features") {}
    SECTION("Native ray features preferred")
    {
        shouldRequestRay = true;
    }
    DeviceFixture device({}, shouldRequestRay);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    const auto loadPackage = [](const QString& path) {
        QFile file(path);
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        const QByteArray bytes = file.readAll();
        renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        ludus::foundation::UniquePtr<renderer::RenderGraphPackage> package(allocationOrNull);
        REQUIRE(package.Get() != nullptr);
        REQUIRE(package->Decode({reinterpret_cast<const uint8*>(bytes.constData()),
                                 static_cast<usize>(bytes.size())}) == renderer::RenderGraphPackageStatus::Ready);
        return package;
    };
    renderer::RenderGraphActivation activation;
    REQUIRE(activation.Initialize(
                device.Device,
                {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
                shaders::renderer_composite::Vertex(),
                shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    REQUIRE(activation.Resize(WIDTH, HEIGHT) == rhi::RasterStatus::Ready);
    renderer::RenderGraphRenderer automatic;
    REQUIRE(renderer::SelectRenderGraphRenderer(device.Device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    rhi::RasterStatus staged = activation.StageSelected(loadPackage(GetDefaultRenderGraphRuntime()),
                                                        loadPackage(QStringLiteral(LUDUS_EDITOR_RAY_GRAPH_FIXTURE)));
    REQUIRE((staged == rhi::RasterStatus::Ready || staged == rhi::RasterStatus::Pending));
    CHECK(activation.GetReport().CandidateRenderer == automatic);
    staged = activation.StageSelected(loadPackage(GetDefaultRenderGraphRuntime()),
                                      loadPackage(QStringLiteral(LUDUS_EDITOR_RAY_GRAPH_FIXTURE)),
                                      renderer::RenderGraphPreference::ForceRaster);
    REQUIRE((staged == rhi::RasterStatus::Ready || staged == rhi::RasterStatus::Pending));
    CHECK(activation.GetReport().CandidateRenderer == renderer::RenderGraphRenderer::Raster);
    staged = activation.StageSelected(loadPackage(GetDefaultRenderGraphRuntime()), {});
    REQUIRE((staged == rhi::RasterStatus::Ready || staged == rhi::RasterStatus::Pending));
    CHECK(activation.GetReport().CandidateRenderer == renderer::RenderGraphRenderer::Raster);
    activation.Reset();
}

TEST_CASE("World renderer follows the viewport Force raster preference", "[editor][render-graph][selection]")
{
    RendererWorkspace workspace({});
    RenderPreview source;
    source.SetForceRaster(true);
    workspace.SetPreviewSource(&source);
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    CHECK(previewOrNull->ShouldForceRaster() == true);
    source.SetForceRaster(false);
    CHECK(previewOrNull->ShouldForceRaster() == false);
    source.SetForceRaster(true);
    CHECK(previewOrNull->ShouldForceRaster() == true);
    workspace.SetPreviewSource(nullptr);
}

TEST_CASE("Graph GPU display snapshots retain consumers and bypass frame readback",
          "[editor][render-graph][preview][gpu-display][world-graph-bindings]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No headless GPU adapter for display leases.");
    }
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetDirectPresentation(true);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    GraphDisplayFrames& display = preview.GetDisplayFrames();
    struct Reads final
    {
        GraphDisplayFrames& Display;
        rhi::NativeDeviceLease Device;
        StaticArray<ViewportFrameRead, DISPLAY_READ_COUNT> Held;
        QMetaObject::Connection ResetConnection;
        void Drain() noexcept
        {
            for (ViewportFrameRead& read : Held)
            {
                if (read.Token != 0)
                {
                    Display.DrainFrameRead(read);
                }
            }
        }
        ~Reads()
        {
            QObject::disconnect(ResetConnection);
            Drain();
            static_cast<void>(rhi::ReleaseNativeDevice(Device));
        }
    } reads{display, {}, {}, {}};
    REQUIRE(rhi::AcquireNativeDevice(device.Device, reads.Device) == rhi::RasterStatus::Ready);
    rhi::NativeDeviceInfo native;
    REQUIRE(rhi::GetNativeDeviceInfo(reads.Device, native) == rhi::RasterStatus::Ready);
    reads.ResetConnection =
        QObject::connect(&display, &ViewportFrameSource::ResettingFrames, &display, [&reads]() { reads.Drain(); });
    QSignalSpy released(&display, &GraphDisplayFrames::CapacityAvailable);
    for (usize i = 0; i < reads.Held.GetSize(); ++i)
    {
        const uint64 revision = i + 1;
        preview.SetExtraction(MakeExtraction({1, 0, 0, 1}, revision));
        REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == revision; }) == true);
        REQUIRE(display.TakeFrameRead(reads.Device, native.Identity, reads.Held[i]) == rhi::RasterStatus::Ready);
        CHECK(reads.Held[i].Image.Width == WIDTH);
        CHECK(reads.Held[i].Image.Height == HEIGHT);
        CHECK(preview.GetImage().isNull() == true);
        CHECK(preview.HasGpuFrame() == true);
        CHECK(preview.GetDisplayStatus().isEmpty() == true);
    }
    const uint64 retainedSerial = display.GetLatestSerial();
    constexpr uint64 BLOCKED_REVISION = 4;
    preview.SetExtraction(MakeExtraction({0, 1, 0, 1}, BLOCKED_REVISION));
    constexpr usize BACKPRESSURE_POLLS = 100;
    for (usize i = 0; i < BACKPRESSURE_POLLS; ++i)
    {
        preview.Tick();
        QThread::usleep(200);
    }
    CHECK(display.GetLatestSerial() == retainedSerial);
    CHECK(preview.GetPresentedRevision() == reads.Held.GetSize());
    display.DrainFrameRead(reads.Held[0]);
    CHECK(released.count() == 1);
    const bool hasResumed = TickUntil(preview, [&]() { return preview.GetPresentedRevision() == BLOCKED_REVISION; });
    INFO(preview.GetStatus().toStdString());
    INFO("copying=" << display.IsCopying() << ", latest=" << display.GetLatestSerial());
    REQUIRE(hasResumed == true);
    CHECK(display.GetLatestSerial() > retainedSerial);
    for (usize i = 1; i < reads.Held.GetSize(); ++i)
    {
        rhi::NativeTextureInfo retained;
        REQUIRE(rhi::GetNativeTextureInfo(reads.Held[i].Read, retained) == rhi::RasterStatus::Ready);
        CHECK(retained.Revision == reads.Held[i].Image.Revision);
        CHECK(retained.ProducerOrdinal == reads.Held[i].Image.ProducerOrdinal);
    }
    CHECK(preview.GetStatistics().GetReadbackMilliseconds().GetAverage() == 0);
    const uint64 lastGood = display.GetLatestSerial();
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CHECK(preview.Load(WriteBytes(directory, QStringLiteral("bad.lurgrt"), QByteArrayLiteral("bad"))) ==
          RenderGraphPreviewLoad::Malformed);
    CHECK(display.GetLatestSerial() == lastGood);
    preview.BeginTargetSession(QStringLiteral("incoming.world.json"));
    REQUIRE(TickUntil(preview, [&]() { return preview.HasPendingWork() == false; }) == true);
    CHECK(display.GetLatestSerial() == lastGood);
    CHECK(preview.GetReport().ActiveGeneration == 0);
    for (usize i = 1; i < reads.Held.GetSize(); ++i)
    {
        rhi::NativeTextureInfo retained;
        REQUIRE(rhi::GetNativeTextureInfo(reads.Held[i].Read, retained) == rhi::RasterStatus::Ready);
        CHECK(retained.ProducerOrdinal == reads.Held[i].Image.ProducerOrdinal);
    }
    preview.Detach();
    REQUIRE(preview.GetImage().isNull() == false);
    CHECK(preview.GetImage().pixelColor(WIDTH / 2, HEIGHT / 2) == QColor(0, 255, 0));
    CHECK(reads.Held[1].Token == 0);
    CHECK(reads.Held[2].Token == 0);
}

#if defined(LUDUS_EDITOR_WORLD_DEMO)
TEST_CASE("A saved bilinear graph presents the selected World on Metal", "[.authored-pooling-viewport]")
{
    REQUIRE(PreviewViewport::GetPresentation() == ViewportPresentation::SharedDevice);
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString graphRoot = QDir(project.path()).filePath(QStringLiteral("graphs/Main"));
    const QDir package(graphRoot);
    REQUIRE(package.mkpath(QStringLiteral("main_shaders")) == true);
    const QDir fixtures(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2"));
    const QString rootGraph = QStringLiteral("main.lurender.json");
    for (const QString& name : {rootGraph,
                                QStringLiteral("rasterize.lurender.json"),
                                QStringLiteral("main_shaders/geometry.slang"),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang")})
    {
        REQUIRE(QFile::copy(fixtures.filePath(QStringLiteral("offscreen/") + name), package.filePath(name)) == true);
    }
    QFile manifest(fixtures.filePath(QStringLiteral("offscreen/main.lushader.json.in")));
    REQUIRE(manifest.open(QIODevice::ReadOnly) == true);
    WriteBytes(project,
               QStringLiteral("graphs/Main/main.lushader.json"),
               manifest.readAll().replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]"));
    QFile authored(fixtures.filePath(QStringLiteral("authored_bilinear/main.lurender.json")));
    REQUIRE(authored.open(QIODevice::ReadOnly) == true);
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RendererWorkspace renderer(tooling);
    renderer.SetProject(project.path(), 1);
    REQUIRE(renderer.IsBuiltIn() == false);
    REQUIRE(renderer.GetDocument().SetText(rootGraph, authored.readAll()) == RenderGraphDocumentStatus::Ok);
    REQUIRE(renderer.Save() == true);
    renderer.SetBuildTools(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                               .filePath(QStringLiteral("helper")),
                           QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc"));

    WorldWorkspace world(tooling, nullptr);
    world.UseProjectGraph(renderer);
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &renderer, [&]() {
        renderer.SetPreviewSource(&world.GetRenderPreview());
    });
    renderer.SetPreviewSource(&world.GetRenderPreview());
    renderer.EnableWorldRendering();
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    const std::string_view room = ludus::world_demo::ExampleLevel();
    const QString path = WriteBytes(project,
                                    QStringLiteral("room.world.json"),
                                    QByteArray(room.data(), static_cast<qsizetype>(room.size())));
    REQUIRE(world.Open(QFileInfo(path).canonicalFilePath()) == true);
    world.ResumePreview();
    RenderGraphPreview& graph = *renderer.GetPreviewOrNull();
    QQuickWindow* windowOrNull = nullptr;
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < PREVIEW_WAIT_MILLISECONDS)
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
    REQUIRE(waitFor([&] {
                for (QWindow* window : QGuiApplication::allWindows())
                {
                    if (window->objectName() == QStringLiteral("LudusGpuViewport") && window->isExposed() == true)
                    {
                        windowOrNull = static_cast<QQuickWindow*>(window);
                        return true;
                    }
                }
                return false;
            }) == true);
    PreviewViewport* viewportOrNull = world.findChild<PreviewViewport*>(QStringLiteral("worldViewport"));
    REQUIRE(viewportOrNull != nullptr);
    PreviewViewport& viewport = *viewportOrNull;
    const bool hasPublished = waitFor([&] {
        return world.GetRenderPreview().Scene().Objects.isEmpty() == false &&
               renderer.GetLastResult().IsSuccessful == true && renderer.IsUsingDefaultRenderer() == false &&
               graph.GetActivePackagePath() == renderer.GetRuntimePackagePath() && graph.HasGpuFrame() == true &&
               graph.GetTargetCatalogue().Operations.size() >= 2 &&
               graph.GetTargetCatalogue().Operations[1].Id == QStringLiteral("Main/upscale");
    });
    INFO(renderer.GetStatusText().toStdString());
    INFO(renderer.GetRenderProblem().toStdString());
    INFO(graph.GetStatus().toStdString());
    INFO(graph.GetActivePackagePath().toStdString());
    INFO(renderer.GetRuntimePackagePath().toStdString());
    REQUIRE(hasPublished == true);
    const uint64 authoredFrame = graph.GetDisplayFrames().GetLatestSerial();
    REQUIRE(authoredFrame != 0);
    REQUIRE(waitFor([&] { return viewport.GetPresentedGraphFrameSerial() >= authoredFrame; }) == true);
    const QImage first = windowOrNull->grabWindow();
    REQUIRE(first.isNull() == false);
    const uint64 revision = graph.GetPresentedRevision();
    const uint64 serial = viewport.GetPresentedGraphFrameSerial();
    world.GetRenderPreview().Orbit(120, 40);
    REQUIRE(waitFor([&] {
                return graph.GetPresentedRevision() > revision && viewport.GetPresentedGraphFrameSerial() > serial;
            }) == true);
    CHECK(windowOrNull->grabWindow() != first);
    const uint64 navigated = viewport.GetPresentedGraphFrameSerial();
    const QSize previousTarget = graph.GetTargetSize();
    world.resize(850, 600);
    REQUIRE(waitFor([&] {
                return viewport.GetPresentedGraphFrameSerial() > navigated && graph.GetTargetSize() != previousTarget &&
                       windowOrNull->grabWindow().size() != first.size();
            }) == true);
    CHECK(graph.GetImage().isNull() == true);
    CHECK(graph.GetStatistics().GetReadbackMilliseconds().GetAverage() == 0);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_WORLD_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(windowOrNull->grabWindow().save(capture) == true);
    }
    world.StopPreview();
    renderer.SetPreviewSource(nullptr);
}
#endif

TEST_CASE("Live graph viewport presents GPU images through navigation and resize", "[.render-native][gpu-display]")
{
    REQUIRE(PreviewViewport::GetPresentation() == ViewportPresentation::SharedDevice);
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    REQUIRE(workspace.PreviewRuntime() == true);
    viewport.resize(640, 480);
    viewport.show();
    REQUIRE(source.SetScene(MakeScene({0, 1, 0, 1})) == true);
    REQUIRE(source.Start() == true);
    viewport.raise();
    viewport.activateWindow();
    QQuickWindow* windowOrNull = nullptr;
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport") && window->isVisible() == true)
        {
            windowOrNull = static_cast<QQuickWindow*>(window);
        }
    }
    REQUIRE(windowOrNull != nullptr);
    REQUIRE(QTest::qWaitForWindowExposed(windowOrNull) == true);
    const auto waitFor = [](auto predicate) {
        QElapsedTimer timer;
        timer.start();
        constexpr int32 DEADLINE_MILLISECONDS = 10'000;
        while (predicate() == false && timer.elapsed() < DEADLINE_MILLISECONDS)
        {
            QTest::qWait(1);
        }
        return predicate();
    };
    RenderGraphPreview& graph = *workspace.GetPreviewOrNull();
    const bool hasPresented = waitFor([&]() { return viewport.PresentedFrames() > 0; });
    INFO(source.Status().toStdString());
    INFO(graph.GetStatus().toStdString());
    INFO("Qt initialized=" << windowOrNull->isSceneGraphInitialized() << ", exposed=" << windowOrNull->isExposed());
    REQUIRE(hasPresented == true);
    CHECK(graph.HasGpuFrame() == true);
    CHECK(graph.GetImage().isNull() == true);
    CHECK(viewport.HasRetainedGraphFrame() == true);
    // Test-only framebuffer capture independently checks the actual shared GPU presentation.
    const QImage first = windowOrNull->grabWindow();
    REQUIRE(first.isNull() == false);
    CHECK(first.pixelColor(first.width() / 2, first.height() / 2) != first.pixelColor(0, 0));
    const uint64 firstRevision = graph.GetPresentedRevision();
    const uint64 firstPaint = viewport.PresentedFrames();
    source.Orbit(120, 40);
    REQUIRE(waitFor([&]() {
                return graph.GetPresentedRevision() > firstRevision && viewport.PresentedFrames() > firstPaint;
            }) == true);
    const QImage navigated = windowOrNull->grabWindow();
    CHECK(navigated != first);
    viewport.resize(800, 550);
    const uint64 beforeResize = viewport.PresentedFrames();
    source.Orbit(20, 10);
    REQUIRE(waitFor([&]() { return viewport.PresentedFrames() > beforeResize; }) == true);
    CHECK(windowOrNull->grabWindow().size() != first.size());
    CHECK(graph.GetImage().isNull() == true);
    CHECK(graph.GetStatistics().GetReadbackMilliseconds().GetAverage() == 0);
    QString depthTarget;
    for (const RenderGraphTarget& target : graph.GetTargetCatalogue().Targets)
    {
        if (target.IsDepth == true)
        {
            depthTarget = target.Name;
            break;
        }
    }
    REQUIRE(depthTarget.isEmpty() == false);
    const uint64 beforeDepth = viewport.PresentedFrames();
    graph.SetOutputTarget(depthTarget);
    REQUIRE(waitFor([&]() { return graph.HasGpuFrame() == false && viewport.PresentedFrames() > beforeDepth; }) ==
            true);
    CHECK(windowOrNull->grabWindow().isNull() == false);
    const uint64 beforeColor = viewport.PresentedFrames();
    graph.SetOutputTarget({});
    REQUIRE(waitFor([&]() { return graph.HasGpuFrame() == true && viewport.PresentedFrames() > beforeColor; }) == true);
    source.SetStatisticsVisible(true);
    // Showing statistics can trigger one more frame; the overlay reports idle a second after the last one.
    // Sanitized builds draw slowly, so poll for idle instead of sleeping a fixed interval past that second.
    const bool isIdle =
        waitFor([&]() { return viewport.GetStatisticsText().contains(QStringLiteral("Updates: idle")) == true; });
    INFO(viewport.GetStatisticsText().toStdString());
    CHECK(isIdle == true);
    const uint64 lastGeneration = graph.GetPresentedGeneration();
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CHECK(graph.Load(WriteBytes(directory, QStringLiteral("broken.lurgrt"), QByteArrayLiteral("bad"))) ==
          RenderGraphPreviewLoad::Malformed);
    CHECK(graph.GetPresentedGeneration() == lastGeneration);
    CHECK(viewport.HasRetainedGraphFrame() == true);
    source.Stop();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("A GPU viewport recreated for an empty World presents its built-in view, not the previous graph image",
          "[.render-native][gpu-display][empty-world]")
{
    REQUIRE(PreviewViewport::GetPresentation() == ViewportPresentation::SharedDevice);
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    REQUIRE(workspace.PreviewRuntime() == true);
    RenderGraphPreview& graph = *workspace.GetPreviewOrNull();
    viewport.resize(640, 480);
    viewport.show();
    const auto waitFor = [](auto predicate) {
        QElapsedTimer timer;
        timer.start();
        constexpr int32 DEADLINE_MILLISECONDS = 10'000;
        while (predicate() == false && timer.elapsed() < DEADLINE_MILLISECONDS)
        {
            QTest::qWait(1);
        }
        return predicate();
    };
    // Each World switch stops the preview, which destroys the GPU window, and restarts it afterwards.
    const auto restart = [&](const RenderScene& scene) {
        source.Stop();
        REQUIRE(source.SetScene(scene) == true);
        REQUIRE(waitFor([&]() { return source.Start(); }) == true);
        const uint64 presented = viewport.PresentedFrames();
        REQUIRE(waitFor([&]() { return viewport.PresentedFrames() > presented; }) == true);
    };
    REQUIRE(source.SetScene(MakeScene({0, 1, 0, 1})) == true);
    REQUIRE(source.Start() == true);
    REQUIRE(waitFor([&]() { return viewport.PresentedFrames() > 0; }) == true);
    CHECK(&viewport.GetFrameSource() == &graph.GetDisplayFrames());
    // New World publishes a World without objects while no window exists.
    RenderScene empty = MakeScene({0, 1, 0, 1});
    empty.Identity = QByteArrayLiteral("empty-world");
    empty.Objects.clear();
    restart(empty);
    CHECK(source.IsBuiltInViewShown() == true);
    CHECK(&viewport.GetFrameSource() == &source);
    // Opening a World with objects hands the recreated window back to the graph.
    restart(MakeScene({1, 0, 0, 1}));
    CHECK(source.IsBuiltInViewShown() == false);
    CHECK(&viewport.GetFrameSource() == &graph.GetDisplayFrames());
    source.Stop();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("Forward-lit template follows World materials camera and viewport extent",
          "[editor][render-graph][preview][forward-lit]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    RenderScene scene = MakeScene({1, 1, 1, 1});
    scene.Lit = true;
    PreviewSurface surface;
    surface.Emission = {1, 0, 0};
    scene.Surfaces.append(surface);
    scene.Objects[0].Surface = 0;
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetReferenceSize({WIDTH, HEIGHT});
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    INFO(preview.GetStatus().toStdString());
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    CheckCenter(preview.GetImage(), 255, 0, 0);
    const QImage previous = preview.GetImage();
    scene.Surfaces[0].Emission = {0, 1, 0};
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 2, extraction, error) == true);
    preview.SetExtraction(extraction);
    CHECK(preview.GetImage() == previous);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 2; }) == true);
    CheckCenter(preview.GetImage(), 0, 255, 0);
    // The existing camera path must update the actual extraction and leave asset preparation reusable.
    renderer::ViewDescription view;
    view.WorldToClip.Columns[3].X = 2;
    preview.SetCamera(view, 3);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 3; }) == true);
    CheckCenter(preview.GetImage(), 0, 0, 0);
    preview.SetCamera({}, 4);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 4; }) == true);
    CheckCenter(preview.GetImage(), 0, 255, 0);
    preview.SetReferenceSize({WIDTH * 2, HEIGHT * 2});
    REQUIRE(TickUntil(preview, [&]() { return preview.GetImage().size() == QSize(WIDTH * 2, HEIGHT * 2); }) == true);
    const QImage retained = preview.GetImage();
    scene.Meshes[0].Normals.clear();
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 5, extraction, error) == true);
    preview.SetExtraction(extraction);
    REQUIRE(TickUntil(preview, [&]() { return preview.HasPendingWork() == false; }) == true);
    CHECK(preview.GetPresentedRevision() == 4);
    CHECK(preview.GetImage() == retained);
    preview.Detach();
}

TEST_CASE("A viewport graph capture converges an accumulating ray output and saves the linear mean",
          "[editor][render-graph][render-graph-capture]")
{
    DeviceFixture device({}, true);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    renderer::RenderGraphRenderer automatic;
    REQUIRE(renderer::SelectRenderGraphRenderer(device.Device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    if (automatic != renderer::RenderGraphRenderer::HardwareRayTracing)
    {
        SKIP("[capability-unavailable:inline-ray-queries] The progressive ray fixture needs native ray queries");
    }
    // A lit World, so the fixture's material scatters stochastic samples.
    RenderScene scene = MakeScene({1, 0, 0, 1});
    scene.Lit = true;
    scene.Identity = QCryptographicHash::hash(QByteArrayLiteral("fixture World"), QCryptographicHash::Sha256);
    renderer::ViewDescription view{};
    view.OrthographicCamera = true;
    ViewportRasterSource source;
    source.PackagePath = QStringLiteral(LUDUS_EDITOR_PROGRESSIVE_RAY_FIXTURE);
    constexpr uint32 SAMPLES = 4;
    const QSize requested(32, 32);
    ViewportGraphCapture capture;
    QSize extent;
    QString error;
    const QByteArray expectedIdentity = scene.Identity;
    REQUIRE(
        capture.Load(device.Device, device.Surface, source, {}, requested, SAMPLES, extent, error, expectedIdentity) ==
        true);
    scene.Identity = QCryptographicHash::hash(QByteArrayLiteral("edited fixture World"), QCryptographicHash::Sha256);
    CHECK(capture.Begin(scene, view, error) == false);
    CHECK(error.contains(QStringLiteral("World changed")) == true);
    CHECK(capture.GetPhase() == renderer::RenderGraphCapturePhase::Idle);
    scene.Identity = expectedIdentity;
    REQUIRE(
        capture.Load(device.Device, device.Surface, source, {}, requested, SAMPLES, extent, error, expectedIdentity) ==
        true);
    CHECK(extent.isEmpty() == false);
    CHECK(capture.IsCaptureProfile() == false);
    REQUIRE(capture.Begin(scene, view, error) == true);
    constexpr int64 CAPTURE_TIMEOUT_MILLISECONDS = 30000;
    QElapsedTimer timer;
    timer.start();
    while (capture.IsRunning() == true && timer.elapsed() < CAPTURE_TIMEOUT_MILLISECONDS)
    {
        static_cast<void>(capture.Service());
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
    const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
    CHECK(info.SubmittedSamples == SAMPLES);
    CHECK(info.MinimumSamples == SAMPLES);
    REQUIRE(capture.GetPixels().GetSize() == static_cast<usize>(extent.width()) * extent.height());
    const ViewportDisplayTransform display = capture.GetDisplayTransform();
    CHECK(display.Exposure == 1);
    CHECK(display.Curve == renderer::ToneCurve::Reinhard);
    const QImage image = capture.MakeDisplayImage(display);
    CHECK(image.size() == extent);

    QTemporaryDir directory;
    const QString path = QDir(directory.path()).filePath(QStringLiteral("capture.lurgcap"));
    REQUIRE(capture.Save(path, error, display) == true);
    QFile saved(path);
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = saved.readAll();
    CHECK(bytes.startsWith(QByteArray("LURGCAP\0", 8)) == true);
    CHECK(static_cast<usize>(bytes.size()) == format::CAPTURE_HEADER_BYTES + static_cast<usize>(extent.width()) *
                                                                                 extent.height() *
                                                                                 format::CAPTURE_PIXEL_BYTES);
    // The package identity is the SHA-256 of the cooked bytes the capture decoded.
    QFile package(source.PackagePath);
    REQUIRE(package.open(QIODevice::ReadOnly) == true);
    CHECK(bytes.mid(format::CAPTURE_PACKAGE_IDENTITY_OFFSET, format::CAPTURE_IDENTITY_BYTES) ==
          QCryptographicHash::hash(package.readAll(), QCryptographicHash::Sha256));
    CHECK(bytes.mid(format::CAPTURE_SCENE_IDENTITY_OFFSET, format::CAPTURE_IDENTITY_BYTES) == expectedIdentity);
    const QImage savedImage(ViewportGraphCapture::GetDisplayImagePath(path));
    CHECK(savedImage.convertToFormat(image.format()) == image);
    capture.Release();
    CHECK(capture.GetPhase() == renderer::RenderGraphCapturePhase::Idle);
}

TEST_CASE("A library capture names its captured Export rather than the package's first exported colour",
          "[editor][render-graph][render-graph-capture]")
{
    DeviceFixture device({}, true);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    renderer::RenderGraphRenderer automatic;
    REQUIRE(renderer::SelectRenderGraphRenderer(device.Device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    if (automatic == renderer::RenderGraphRenderer::Raster)
    {
        SKIP("The triangle-loop template needs GPU compute");
    }
    const QString package = QStringLiteral(LUDUS_EDITOR_LIBRARY_CAPTURE_FIXTURE);
    const QString capturedExport = QString::fromLatin1(LIBRARY_CAPTURE_EXPORT);
    uint32 captured = format::ABSENT;
    uint32 required = format::ABSENT;
    QString error;
    const bool hasCaptured = ViewportGraphCapture::FindExportResource(package, capturedExport, captured, error);
    INFO(error.toStdString());
    REQUIRE(hasCaptured == true);
    // The library's required colour output has its own Export, which runs first: an unnamed output would capture it.
    REQUIRE(ViewportGraphCapture::FindExportResource(package,
                                                     QStringLiteral("LibraryCapture/required_color"),
                                                     required,
                                                     error) == true);
    CHECK(captured != required);
    uint32 missing = format::ABSENT;
    CHECK(ViewportGraphCapture::FindExportResource(package, QStringLiteral("LibraryCapture/missing"), missing, error) ==
          false);
    CHECK(error.contains(QStringLiteral("has no Export LibraryCapture/missing")) == true);
    CHECK(missing == format::ABSENT);

    RenderScene scene = MakeScene({1, 0, 0, 1});
    scene.Lit = true;
    renderer::ViewDescription view{};
    view.OrthographicCamera = true;
    ViewportRasterSource source;
    source.PackagePath = package;
    source.OutputTarget = capturedExport;
    source.OutputResource = captured;
    constexpr uint32 SAMPLES = 2;
    ViewportGraphCapture capture;
    QSize extent;
    REQUIRE(capture.Load(device.Device, device.Surface, source, {}, QSize(32, 32), SAMPLES, extent, error) == true);
    REQUIRE(capture.Begin(scene, view, error) == true);
    constexpr int64 CAPTURE_TIMEOUT_MILLISECONDS = 60000;
    QElapsedTimer timer;
    timer.start();
    while (capture.IsRunning() == true && timer.elapsed() < CAPTURE_TIMEOUT_MILLISECONDS)
    {
        static_cast<void>(capture.Service());
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
    CHECK(capture.GetInfo().MinimumSamples == SAMPLES);
    capture.Release();
}

TEST_CASE("A viewport graph capture decodes its generation's capture profile in place of the runtime package",
          "[editor][render-graph][render-graph-capture]")
{
    DeviceFixture device({}, true);
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    renderer::RenderGraphRenderer automatic;
    REQUIRE(renderer::SelectRenderGraphRenderer(device.Device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    if (automatic != renderer::RenderGraphRenderer::HardwareRayTracing)
    {
        SKIP("[capability-unavailable:inline-ray-queries] The progressive ray fixture needs native ray queries");
    }
    RenderScene scene = MakeScene({1, 0, 0, 1});
    scene.Lit = true;
    renderer::ViewDescription view{};
    view.OrthographicCamera = true;
    ViewportRasterSource source;
    source.PackagePath = QStringLiteral(LUDUS_EDITOR_PROGRESSIVE_RAY_FIXTURE);
    // The Reference window requests the profile of this identity from the workspace.
    QByteArray identity;
    QString error;
    REQUIRE(ViewportGraphCapture::ReadGenerationIdentity(source, identity, error) == true);
    CHECK(identity.isEmpty() == false);
    constexpr uint32 SAMPLES = 2;
    const QString profilePath = QStringLiteral(LUDUS_EDITOR_PROGRESSIVE_CAPTURE_PROFILE_FIXTURE);
    ViewportGraphCapture capture;
    QSize extent;
    REQUIRE(capture.Load(device.Device, device.Surface, source, profilePath, QSize(32, 32), SAMPLES, extent, error) ==
            true);
    CHECK(capture.IsCaptureProfile() == true);
    REQUIRE(capture.Begin(scene, view, error) == true);
    constexpr int64 CAPTURE_TIMEOUT_MILLISECONDS = 30000;
    QElapsedTimer timer;
    timer.start();
    while (capture.IsRunning() == true && timer.elapsed() < CAPTURE_TIMEOUT_MILLISECONDS)
    {
        static_cast<void>(capture.Service());
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
    CHECK(capture.GetInfo().MinimumSamples == SAMPLES);
    // The saved provenance names the profile's bytes, which the capture decoded.
    QTemporaryDir directory;
    const QString path = QDir(directory.path()).filePath(QStringLiteral("profile.lurgcap"));
    REQUIRE(capture.Save(path, error) == true);
    QFile saved(path);
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    QFile profile(profilePath);
    REQUIRE(profile.open(QIODevice::ReadOnly) == true);
    CHECK(saved.readAll().mid(format::CAPTURE_PACKAGE_IDENTITY_OFFSET, format::CAPTURE_IDENTITY_BYTES) ==
          QCryptographicHash::hash(profile.readAll(), QCryptographicHash::Sha256));
    capture.Release();
    CHECK(capture.IsCaptureProfile() == false);
}

TEST_CASE("The viewport names the check that turned graph pixels magenta",
          "[editor][render-graph][render-graph-failures][graph-failure-text]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    // A lit receiver and ten small emissive triangles: the polygonal-light template's interactive budget covers
    // eight, so every shaded pixel latches the visibility budget.
    RenderScene scene = MakeScene({1, 1, 1, 1});
    scene.Lit = true;
    PreviewSurface receiver;
    PreviewSurface lamp;
    constexpr float32 LAMP_RADIANCE = 4;
    lamp.Emission = {LAMP_RADIANCE, LAMP_RADIANCE, LAMP_RADIANCE};
    scene.Surfaces = {receiver, lamp};
    scene.Objects[0].Surface = 0;
    PreviewMesh lamps;
    lamps.Id = QStringLiteral("lamps");
    constexpr uint32 LAMP_COUNT = 10;
    constexpr float32 LAMP_SPACING = .08F;
    constexpr float32 LAMP_SIZE = .05F;
    constexpr float32 LAMP_DEPTH = .2F;
    for (uint32 index = 0; index < LAMP_COUNT; ++index)
    {
        const float32 x = -.4F + LAMP_SPACING * static_cast<float32>(index);
        const uint32 first = static_cast<uint32>(lamps.Positions.size());
        lamps.Positions.append(
            {{x, .4F, LAMP_DEPTH}, {x + LAMP_SIZE, .4F, LAMP_DEPTH}, {x, .4F + LAMP_SIZE, LAMP_DEPTH}});
        lamps.Normals.append({{0, 0, 1}, {0, 0, 1}, {0, 0, 1}});
        lamps.Indices.append({first, first + 1, first + 2});
    }
    scene.Meshes.append(lamps);
    PreviewObject lampObject;
    lampObject.Id = QStringLiteral("lamps");
    lampObject.Mesh = 1;
    lampObject.Surface = 1;
    scene.Objects.append(lampObject);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    extraction.View.OrthographicCamera = true;
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_POLYGONAL_LIGHT_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    const auto tickUntil = [&](const auto& isReady, int64 timeout) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < timeout)
        {
            preview.Tick();
            QApplication::processEvents();
            QThread::msleep(1);
        }
        return timer.elapsed();
    };
    // A software adapter first compiles the package's ray kernels, for a time that varies several-fold between runs.
    constexpr int64 FIRST_FRAME_TIMEOUT_MILLISECONDS = LUDUS_EDITOR_REFERENCE_TEST_COLD_TIMEOUT_SECONDS * 1000;
    const int64 firstFrameMilliseconds =
        tickUntil([&]() { return preview.GetPresentedGeneration() != 0; }, FIRST_FRAME_TIMEOUT_MILLISECONDS);
    // The preview reads the failure summaries about twice a second, one ray pass at a time.
    constexpr int64 FAILURE_TIMEOUT_MILLISECONDS = 150000;
    const int64 failureMilliseconds =
        tickUntil([&]() { return preview.GetFailureText().isEmpty() == false; }, FAILURE_TIMEOUT_MILLISECONDS);
    CAPTURE(firstFrameMilliseconds, failureMilliseconds);
    INFO(preview.GetStatus().toStdString());
    REQUIRE(preview.GetFailureText().isEmpty() == false);
    CHECK(preview.GetFailureText().contains(QStringLiteral("visibility_queries")) == true);
    // A replacement candidate may be preparing meanwhile; the active graph's explanation stays in the status.
    INFO(preview.GetDisplayStatus().toStdString());
    CHECK(preview.GetDisplayStatus().endsWith(preview.GetFailureText()) == true);
    preview.Detach();
}

TEST_CASE("A viewport graph capture explains outputs it cannot capture before using the device",
          "[editor][render-graph][render-graph-capture]")
{
    ViewportRasterSource source;
    source.PackagePath = QStringLiteral(LUDUS_EDITOR_PROGRESSIVE_RAY_FIXTURE);
    QString profilePath;
    QString expected;
    SECTION("a runtime package named as the capture profile")
    {
        // Only RenderGraphPackage::DecodeCaptureProfile admits the profile's magic, and it refuses a runtime package.
        profilePath = source.PackagePath;
        expected = QStringLiteral("capture profile");
    }
    SECTION("a missing capture profile")
    {
        profilePath = QStringLiteral("missing.lurgcp");
        expected = QStringLiteral("capture again to rebuild it");
    }
    SECTION("Force raster")
    {
        source.ShouldForceRaster = true;
        expected = QStringLiteral("Force raster");
    }
    SECTION("an output name the active generation does not have")
    {
        source.OutputTarget = QStringLiteral("missing");
        expected = QStringLiteral("not part of the active graph generation");
    }
    SECTION("a raster graph")
    {
        source.PackagePath = QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE);
        expected = QStringLiteral("raster passes");
    }
    ViewportGraphCapture capture;
    QSize extent;
    QString error;
    CHECK(capture.Load({}, {}, source, profilePath, QSize(16, 16), 1, extent, error) == false);
    INFO(error.toStdString());
    CHECK(error.contains(expected) == true);
    CHECK(capture.GetPhase() == renderer::RenderGraphCapturePhase::Idle);
    CHECK(extent.isEmpty() == true);
}

TEST_CASE("Graph display frames draw the selection outline on the GPU and move it without a new graph frame",
          "[editor][render-graph][preview][gpu-display][selection-outline]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No headless GPU adapter");
    }
    RenderPreview viewport;
    viewport.Resize(WIDTH, HEIGHT);
    REQUIRE(viewport.SetScene(MakeCookedScene(MakeTexture({{255, 0, 0, 255}}))) == true);
    renderer::ViewDescription view;
    QString error;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, view, error) == true);
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(viewport.Scene(), view, 1, extraction, error) == true);
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetDirectPresentation(true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)) == RenderGraphPreviewLoad::Staged);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; }) == true);
    REQUIRE(preview.HasGpuFrame() == true);
    GraphDisplayFrames& display = preview.GetDisplayFrames();
    REQUIRE(display.CanDrawSelectionOutline() == true);
    const auto readShown = [&](QImage& outImage) {
        rhi::ReadbackTicket ticket;
        REQUIRE(display.RequestShownReadback(ticket) == rhi::RasterStatus::Pending);
        rhi::RasterStatus status = rhi::RasterStatus::Pending;
        for (const WaitBudget budget; status == rhi::RasterStatus::Pending && budget.HasTime() == true;)
        {
            status = rhi::GetStatus(device.Device, ticket);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        const QSize size = display.GetShownSize();
        outImage = QImage(size, QImage::Format_RGBA8888);
        REQUIRE(rhi::CopyReadback(device.Device, ticket, outImage.bits(), static_cast<usize>(outImage.sizeInBytes())) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(device.Device, ticket) == rhi::RasterStatus::Ready);
    };
    const auto countOutline = [](const QImage& image) {
        usize count = 0;
        for (int32 y = 0; y < image.height(); ++y)
        {
            for (int32 x = 0; x < image.width(); ++x)
            {
                const QRgb pixel = image.pixel(x, y);
                count += qRed(pixel) > 230 && qGreen(pixel) > 100 && qGreen(pixel) < 160 && qBlue(pixel) < 40 ? 1 : 0;
            }
        }
        return count;
    };
    QImage clean;
    readShown(clean);
    CHECK(countOutline(clean) == 0);
    rhi::NativeDeviceLease nativeLease;
    REQUIRE(rhi::AcquireNativeDevice(device.Device, nativeLease) == rhi::RasterStatus::Ready);
    ViewportFrameRead cleanRead;
    ViewportFrameRead restoredRead;
    const QScopeGuard releaseNativeRead([&]() {
        for (ViewportFrameRead* read : {&cleanRead, &restoredRead})
        {
            if (read->Token != 0)
            {
                display.DrainFrameRead(*read);
            }
        }
        static_cast<void>(rhi::ReleaseNativeDevice(nativeLease));
    });
    rhi::NativeDeviceInfo native;
    REQUIRE(rhi::GetNativeDeviceInfo(nativeLease, native) == rhi::RasterStatus::Ready);
    REQUIRE(display.TakeFrameRead(nativeLease, native.Identity, cleanRead) == rhi::RasterStatus::Ready);
    // The scene's triangle is the selection, drawn through the camera of the shown frame.
    const RenderScene& scene = viewport.Scene();
    REQUIRE(scene.Objects.size() == 1);
    SelectionOutlineRequest request;
    request.SceneIdentity = scene.Identity;
    request.Mesh = scene.Objects[0].Mesh;
    request.PositionsMesh = GetRenderSceneMeshPositions(scene, request.Mesh);
    request.Indices = GetRenderSceneMeshIndices(scene, request.Mesh);
    request.MeshToWorld = scene.Objects[0].Transform;
    request.OutlineColor = {1, 0.5F, 0, 1};
    request.CasingColor = {0, 0, 0, 0.5F};
    const uint64 cleanSerial = display.GetLatestSerial();
    REQUIRE(display.SetSelectionOutline(request) == true);
    REQUIRE(TickUntil(preview, [&]() { return display.GetLatestSerial() > cleanSerial; }) == true);
    QImage outlined;
    readShown(outlined);
    CHECK(countOutline(outlined) > 0);
    // Away from the silhouette the image is the graph's own.
    CHECK(outlined.pixel(WIDTH / 2, HEIGHT / 2) == clean.pixel(WIDTH / 2, HEIGHT / 2));
    CHECK(outlined.pixel(0, 0) == clean.pixel(0, 0));
    // A moved candidate redraws from the same clean frame: no graph frame is produced.
    const uint64 outlinedSerial = display.GetLatestSerial();
    request.MeshToWorld.Translation.X += 0.25F;
    REQUIRE(display.SetSelectionOutline(request) == true);
    REQUIRE(TickUntil(preview, [&]() { return display.GetLatestSerial() > outlinedSerial; }) == true);
    CHECK(preview.GetPresentedRevision() == 1);
    QImage moved;
    readShown(moved);
    CHECK(countOutline(moved) > 0);
    CHECK(moved != outlined);
    // Clearing shows the clean snapshot again.
    const uint64 movedSerial = display.GetLatestSerial();
    display.ClearSelectionOutline();
    REQUIRE(TickUntil(preview, [&]() { return display.GetLatestSerial() > movedSerial; }) == true);
    // Qt can still hold a read of the clean snapshot from before the outline was shown, and takes another to show it
    // again. The compositions sampled that snapshot in between, so its last submission is no longer its copy.
    REQUIRE(display.TakeFrameRead(nativeLease, native.Identity, restoredRead) == rhi::RasterStatus::Ready);
    CHECK(restoredRead.Slot == cleanRead.Slot);
    CHECK(restoredRead.Token == display.GetLatestSerial());
    display.DrainFrameRead(cleanRead);
    CHECK(cleanRead.Token == 0);
    display.DrainFrameRead(restoredRead);
    CHECK(restoredRead.Token == 0);
    QImage restored;
    readShown(restored);
    CHECK(restored == clean);
    // A new graph frame is composed with the outline before it is shown.
    REQUIRE(display.SetSelectionOutline(request) == true);
    REQUIRE(TickUntil(preview, [&]() { return display.HasPendingSelectionOutline() == false; }) == true);
    preview.SetCamera(view, 2);
    REQUIRE(TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 2; }) == true);
    REQUIRE(TickUntil(preview, [&]() { return display.HasPendingSelectionOutline() == false; }) == true);
    QImage next;
    readShown(next);
    CHECK(countOutline(next) > 0);
    preview.Detach();
}

TEST_CASE("The selected World viewport renders its authored Atmosphere entity",
          "[editor][render-graph][world-graph][atmosphere]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    RendererWorkspace rendererWorkspace({});
    WorldWorkspace world;
    world.UseProjectGraph(rendererWorkspace);
    rendererWorkspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &rendererWorkspace, [&]() {
        rendererWorkspace.SetPreviewSource(&world.GetRenderPreview());
    });
    rendererWorkspace.EnableWorldRendering();
    rendererWorkspace.SetProject(root, 1);
    world.SetProject(root, 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Create(QDir(root).filePath(QStringLiteral("sky.world.json"))) == true);
    QAction* cubeOrNull = world.findChild<QAction*>(QStringLiteral("worldCreateCube"));
    QAction* sunOrNull = world.findChild<QAction*>(QStringLiteral("worldCreateSun"));
    QAction* atmosphereOrNull = world.findChild<QAction*>(QStringLiteral("worldCreateAtmosphere"));
    QAction* deleteOrNull = world.findChild<QAction*>(QStringLiteral("worldDelete"));
    REQUIRE(cubeOrNull != nullptr);
    REQUIRE(sunOrNull != nullptr);
    REQUIRE(atmosphereOrNull != nullptr);
    REQUIRE(deleteOrNull != nullptr);
    cubeOrNull->trigger();
    sunOrNull->trigger();
    QComboBox* roleOrNull = world.findChild<QComboBox*>(QStringLiteral("worldField:light/celestialRole"));
    QComboBox* driverOrNull = world.findChild<QComboBox*>(QStringLiteral("worldField:light/celestialDriver"));
    QDateTimeEdit* dateTimeOrNull = world.findChild<QDateTimeEdit*>(QStringLiteral("worldEarthDateTime"));
    REQUIRE(roleOrNull != nullptr);
    REQUIRE(driverOrNull != nullptr);
    REQUIRE(dateTimeOrNull != nullptr);
    roleOrNull->setCurrentText(QStringLiteral("Dynamic Celestial"));
    driverOrNull->setCurrentText(QStringLiteral("Earth Sun"));
    dateTimeOrNull->setDateTime(QDateTime::fromString(QStringLiteral("2000-01-02T00:00:00Z"), Qt::ISODate));
    REQUIRE(world.Apply() == true);
    world.ResumePreview();

    QWidget* viewportOrNull = world.findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewportOrNull != nullptr);
    WorldGraphView* graphViewOrNull = viewportOrNull->findChild<WorldGraphView*>();
    REQUIRE(graphViewOrNull != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            rendererWorkspace.ServicePreview();
        }
        return isReady();
    };
    const bool hasInitialImage = waitFor([&]() { return graphViewOrNull->GetImage().isNull() == false; });
    INFO(rendererWorkspace.GetStatusText().toStdString());
    INFO(rendererWorkspace.GetRenderProblem().toStdString());
    INFO(world.GetRenderPreview().Scene().Objects.size());
    REQUIRE(hasInitialImage == true);
    const QImage clear = graphViewOrNull->GetImage();

    atmosphereOrNull->trigger();
    QComboBox* sunFieldOrNull = world.findChild<QComboBox*>(QStringLiteral("worldField:atmosphere/sun"));
    REQUIRE(sunFieldOrNull != nullptr);
    REQUIRE(sunFieldOrNull->count() == 2);
    QComboBox* moonFieldOrNull = world.findChild<QComboBox*>(QStringLiteral("worldField:atmosphere/moon"));
    REQUIRE(moonFieldOrNull != nullptr);
    CHECK(moonFieldOrNull->count() == 2);
    QCheckBox* starsFieldOrNull = world.findChild<QCheckBox*>(QStringLiteral("worldField:atmosphere/stars"));
    REQUIRE(starsFieldOrNull != nullptr);
    CHECK(starsFieldOrNull->isChecked() == true);
    sunFieldOrNull->setCurrentIndex(1);
    REQUIRE(world.Apply() == true);
    REQUIRE(waitFor([&]() {
                return world.GetRenderPreview().Scene().Atmosphere.Celestial.MilkyWayRadiance > 0 &&
                       graphViewOrNull->GetImage() != clear;
            }) == true);
    const QImage nightSky = graphViewOrNull->GetImage();
    starsFieldOrNull->setChecked(false);
    REQUIRE(world.Apply() == true);
    REQUIRE(waitFor([&]() {
                return world.GetRenderPreview().Scene().Atmosphere.Celestial.MilkyWayRadiance == 0 &&
                       graphViewOrNull->GetImage() != nightSky;
            }) == true);
    world.Undo();
    REQUIRE(waitFor([&]() { return graphViewOrNull->GetImage() == nightSky; }) == true);
    RenderGraphPreview* previewOrNull = rendererWorkspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);

    RenderPreview& source = world.GetRenderPreview();
    source.SetExposureMode(ViewportExposureMode::Graph);
    math::Vector3 forwardWorld;
    REQUIRE(math::TryNormalize(math::Vector3{0, 0.39F, 1}, forwardWorld) == math::MathStatus::Success);
    math::Quaternion orientation;
    REQUIRE(math::TryRotationBetween({0, 0, -1}, forwardWorld, orientation) == math::MathStatus::Success);
    QJsonObject navigation = source.Navigation();
    navigation.insert(QStringLiteral("camera"), QString{});
    navigation.insert(QStringLiteral("eyeX"), 0);
    navigation.insert(QStringLiteral("eyeY"), 2);
    navigation.insert(QStringLiteral("eyeZ"), 0);
    navigation.insert(QStringLiteral("rotationX"), static_cast<float64>(orientation.X));
    navigation.insert(QStringLiteral("rotationY"), static_cast<float64>(orientation.Y));
    navigation.insert(QStringLiteral("rotationZ"), static_cast<float64>(orientation.Z));
    navigation.insert(QStringLiteral("rotationW"), static_cast<float64>(orientation.W));
    const uint64 priorView = previewOrNull->GetPresentedRevision();
    source.RestoreNavigation(navigation);
    REQUIRE(waitFor([&]() { return previewOrNull->GetPresentedRevision() > priorView; }) == true);
    const QImage withoutAurora = graphViewOrNull->GetImage();

    QCheckBox* auroraOrNull = world.findChild<QCheckBox*>(QStringLiteral("worldField:atmosphere/aurora"));
    QLineEdit* emissionOrNull = world.findChild<QLineEdit*>(QStringLiteral("worldField:atmosphere/auroraEmission"));
    REQUIRE(auroraOrNull != nullptr);
    REQUIRE(emissionOrNull != nullptr);
    auroraOrNull->setChecked(true);
    emissionOrNull->setText(QStringLiteral("0.00005"));
    REQUIRE(world.Apply() == true);
    REQUIRE(waitFor([&]() {
                renderer::ViewDescription presented;
                return previewOrNull->TryGetPresentedView(presented) == true &&
                       presented.Atmosphere.Aurora.IsEnabled == true && graphViewOrNull->GetImage() != withoutAurora;
            }) == true);

    const uint64 skyRevision = previewOrNull->GetPresentedRevision();
    world.GetRenderPreview().Orbit(2, 0);
    REQUIRE(waitFor([&]() { return previewOrNull->GetPresentedRevision() > skyRevision; }) == true);
    QComboBox* sizeFieldOrNull = viewportOrNull->findChild<QComboBox*>(QStringLiteral("viewportSize"));
    REQUIRE(sizeFieldOrNull != nullptr);
    const int32 fixedSizeIndex = sizeFieldOrNull->findText(QStringLiteral("720p"));
    REQUIRE(fixedSizeIndex >= 0);
    sizeFieldOrNull->setCurrentIndex(fixedSizeIndex);
    const QSize resizedExtent(1280, 720);
    REQUIRE(waitFor([&]() { return graphViewOrNull->GetImage().size() == resizedExtent; }) == true);
    const QImage resizedSky = graphViewOrNull->GetImage();
    CHECK(resizedSky.size() != nightSky.size());

    REQUIRE(deleteOrNull->isEnabled() == true);
    QTimer::singleShot(0, &world, []() {
        QMessageBox* confirmationOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(confirmationOrNull != nullptr);
        QPushButton* removeOrNull = confirmationOrNull->findChild<QPushButton*>(QStringLiteral("worldDeleteConfirm"));
        REQUIRE(removeOrNull != nullptr);
        removeOrNull->click();
    });
    deleteOrNull->trigger();
    REQUIRE(waitFor([&]() {
                return world.GetRenderPreview().Scene().Atmosphere.IsEnabled == false &&
                       graphViewOrNull->GetImage() != resizedSky;
            }) == true);
    world.Undo();
    REQUIRE(waitFor([&]() {
                return world.GetRenderPreview().Scene().Atmosphere.IsEnabled == true &&
                       graphViewOrNull->GetImage() == resizedSky;
            }) == true);
    // Apply a climate to the same selected World. Its regional controls must reach the actual presented view.
    WorldEnvironmentPanel* environmentOrNull =
        world.findChild<WorldEnvironmentPanel*>(QStringLiteral("worldEnvironmentPanel"));
    REQUIRE(environmentOrNull != nullptr);
    environmentOrNull->ApplyRequested(tests::MakeGoldenWorldClimate());
    // The stars and aurora cases used midnight. Compare the actual cloud pixels under the same midday Sun.
    ludus::gameplay::weather::WeatherSimulation simulation;
    QString weatherError;
    REQUIRE(TryMountWorldStartWeather(world.Document().Draft(), simulation, weatherError) == true);
    PreviewEnvironment noonEnvironment;
    noonEnvironment.HasCalendar = true;
    noonEnvironment.UtcDays = 1;
    noonEnvironment.HasWeather = true;
    REQUIRE(ludus::first_person::TrySamplePlayableClouds(simulation, noonEnvironment.CloudDeck) == true);
    REQUIRE(noonEnvironment.CloudDeck.Map.IsEnabled == true);
    REQUIRE(waitFor([&]() { return noonEnvironment.CloudDeck.Map == source.Scene().Atmosphere.Clouds.Weather.Map; }) ==
            true);
    source.SetEnvironmentPreview(noonEnvironment);
    const auto hasWeatherFrame = [&](float32 eyeHeightMetres) {
        renderer::ViewDescription presented;
        return previewOrNull->TryGetPresentedView(presented) == true &&
               presented.Atmosphere.DirectionToSunWorld.Y > 0 &&
               presented.Atmosphere.Clouds.Weather.Map.IsEnabled == true &&
               presented.Atmosphere.Clouds.Weather.Erosion > 0 && presented.CameraPosition.Y == eyeHeightMetres &&
               previewOrNull->GetUnrenderedWorldFeatures() == 0 && graphViewOrNull->GetImage().isNull() == false &&
               graphViewOrNull->GetImage().cacheKey() == previewOrNull->GetImage().cacheKey();
    };
    const QString captureDirectory = qEnvironmentVariable("LUDUS_EDITOR_CLOUD_CAPTURE");
    const auto captureWeather = [&](const QString& name, float32 heightMetres, float32 slope) {
        math::Vector3 directionWorld;
        REQUIRE(math::TryNormalize(math::Vector3{0, slope, -1}, directionWorld) == math::MathStatus::Success);
        math::Quaternion rotation;
        REQUIRE(math::TryRotationBetween({0, 0, -1}, directionWorld, rotation) == math::MathStatus::Success);
        navigation.insert(QStringLiteral("eyeY"), static_cast<float64>(heightMetres));
        navigation.insert(QStringLiteral("rotationX"), static_cast<float64>(rotation.X));
        navigation.insert(QStringLiteral("rotationY"), static_cast<float64>(rotation.Y));
        navigation.insert(QStringLiteral("rotationZ"), static_cast<float64>(rotation.Z));
        navigation.insert(QStringLiteral("rotationW"), static_cast<float64>(rotation.W));
        const uint64 revision = previewOrNull->GetPresentedRevision();
        source.RestoreNavigation(navigation);
        REQUIRE(waitFor([&]() {
                    return previewOrNull->GetPresentedRevision() > revision && hasWeatherFrame(heightMetres) == true;
                }) == true);
        if (captureDirectory.isEmpty() == false)
        {
            REQUIRE(graphViewOrNull->GetImage().save(QDir(captureDirectory).filePath(name)) == true);
        }
    };
    constexpr float32 VIEW_SLOPE = 0.45F;
    constexpr float32 ABOVE_METRES = 1000;
    source.SetExposureMode(ViewportExposureMode::Automatic);
    captureWeather(QStringLiteral("below.png"), 2, VIEW_SLOPE);
    const QImage below = graphViewOrNull->GetImage();
    const auto showWeather = [&](const PreviewEnvironment& environment) {
        const uint64 revision = previewOrNull->GetPresentedRevision();
        source.SetEnvironmentPreview(environment);
        REQUIRE(waitFor([&]() {
                    return previewOrNull->GetPresentedRevision() > revision && hasWeatherFrame(2) == true;
                }) == true);
    };
    PreviewEnvironment empty = noonEnvironment;
    for (renderer::CloudWeatherCell& cell : empty.CloudDeck.Map.Cells)
    {
        cell.Coverage = 0;
    }
    showWeather(empty);
    CHECK(graphViewOrNull->GetImage() != below);
    PreviewEnvironment moved = noonEnvironment;
    constexpr math::Vector3d WIND_TRAVEL_METRES{-800, 0, -400};
    moved.CloudDisplacementWorld = WIND_TRAVEL_METRES;
    showWeather(moved);
    CHECK(graphViewOrNull->GetImage() != below);
    showWeather(noonEnvironment);
    CHECK(graphViewOrNull->GetImage() == below);
    const renderer::CloudLayerDescription clouds = source.Scene().Atmosphere.Clouds;
    captureWeather(QStringLiteral("inside.png"), clouds.BaseHeightMetres + clouds.ThicknessMetres * 0.5F, 0);
    CHECK(graphViewOrNull->GetImage() != below);
    captureWeather(QStringLiteral("above.png"),
                   clouds.BaseHeightMetres + clouds.ThicknessMetres + ABOVE_METRES,
                   -VIEW_SLOPE);
    CHECK(graphViewOrNull->GetImage() != below);
    world.StopPreview();
    rendererWorkspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("Saved World fog survives a window crossing, camera cut and viewport resize",
          "[editor][render-graph][world-graph][world-fog][atmosphere][fog]")
{
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString relative = QStringLiteral("fog-window.world.json");
    const QString file = project.filePath(relative);
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/fog-window.world.json"),
                        file) == true);
    const QString output = qEnvironmentVariable("LUDUS_EDITOR_FOG_CAPTURE", project.path());
    REQUIRE(QDir().mkpath(output) == true);
    QString error;
    const bool isPrepared = PrepareSavedPlayableWorld(project.path(),
                                                      relative,
                                                      QStringLiteral("raster"),
                                                      QDir(output).filePath(QStringLiteral("window.luplay")),
                                                      error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    RenderPreview& source = world.GetRenderPreview();
    workspace.SetPreviewSource(&source);
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&source);
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    REQUIRE(world.Open(QFileInfo(file).canonicalFilePath()) == true);
    world.ResumePreview();
    PreviewViewport* viewportOrNull = world.findChild<PreviewViewport*>(QStringLiteral("worldViewport"));
    REQUIRE(viewportOrNull != nullptr);
    RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    QComboBox* sizeOrNull = viewportOrNull->findChild<QComboBox*>(QStringLiteral("viewportSize"));
    REQUIRE(sizeOrNull != nullptr);
    // Like the other native viewport journeys, service Qt Quick even when the test window is occluded.
    // An idle display link can otherwise leave both presentation and the asynchronous grab waiting.
    const auto waitForFrame = [&](const auto& isReady) {
        constexpr int32 TIMEOUT_MILLISECONDS = LUDUS_EDITOR_REFERENCE_TEST_COLD_TIMEOUT_SECONDS * 1000;
        constexpr int32 DRAW_INTERVAL_MILLISECONDS = 100;
        qint64 nextDraw = DRAW_INTERVAL_MILLISECONDS;
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
            if (graphOrNull->HasGpuFrame() == true && timer.elapsed() >= nextDraw)
            {
                QQuickWindow* windowOrNull = FindLiveViewportWindowOrNull();
                if (windowOrNull != nullptr)
                {
                    static_cast<void>(windowOrNull->grabWindow());
                }
                nextDraw = timer.elapsed() + DRAW_INTERVAL_MILLISECONDS;
            }
        }
        return isReady();
    };
    REQUIRE(waitForFrame([&]() { return source.HasDevice() == true && source.Scene().Identity.isEmpty() == false; }) ==
            true);
    source.SetExposureMode(ViewportExposureMode::Graph);
    const bool isEvidence = qEnvironmentVariableIsSet("LUDUS_EDITOR_FOG_CAPTURE");
    // Linux CI draws on a software Vulkan device. A 1080p fog frame there outlasted the preview's 10 s producer
    // deadline on every retry (batch 52436951882), so the journey draws at the viewport's own size and resizes by
    // aspect ratio.
#if defined(Q_OS_LINUX)
    const bool shouldUseFixedSizes = isEvidence;
#else
    constexpr bool shouldUseFixedSizes = true;
#endif
    const QString windowSize = shouldUseFixedSizes == true ? QStringLiteral("720p") : QStringLiteral("16:9");
    const QString exteriorSize = shouldUseFixedSizes == true ? QStringLiteral("1080p") : QStringLiteral("21:9");
    const auto capture = [&](const QString& name,
                             int32 eyeZ,
                             const QString& size,
                             float32 extinction = 0,
                             float32 stride = 0,
                             const ludus::testing::FogProbe* probeOrNull = nullptr) {
        const int32 index = sizeOrNull->findText(size);
        REQUIRE(index >= 0);
        const uint64 revision = graphOrNull->GetPresentedRevision();
        if (stride > 0 || probeOrNull != nullptr)
        {
            RenderScene control = source.MakeSequencePreviewScene();
            if (probeOrNull != nullptr)
            {
                probeOrNull->Apply(control.Atmosphere);
            }
            else
            {
                ludus::testing::SetFogPartition(control.Atmosphere, extinction, stride);
            }
            // A saved edit normally changes the scene identity. These synthetic controls share its assets.
            control.Identity = name.toUtf8();
            REQUIRE(source.SetScene(control) == true);
        }
        sizeOrNull->setCurrentIndex(index);
        const QSize drawable = source.GetDrawableSize();
        QJsonObject navigation = source.Navigation();
        navigation.insert(QStringLiteral("camera"), QString{});
        const float32 x = probeOrNull == nullptr ? 0 : probeOrNull->EyeX;
        const float32 halfAngle = probeOrNull == nullptr ? 0 : std::asin(probeOrNull->Sine) * 0.5F;
        navigation.insert(QStringLiteral("eyeX"), static_cast<float64>(x));
        navigation.insert(QStringLiteral("eyeY"), 2);
        navigation.insert(QStringLiteral("eyeZ"), eyeZ);
        navigation.insert(QStringLiteral("rotationX"), static_cast<float64>(std::sin(halfAngle)));
        navigation.insert(QStringLiteral("rotationY"), 0);
        navigation.insert(QStringLiteral("rotationZ"), 0);
        navigation.insert(QStringLiteral("rotationW"), static_cast<float64>(std::cos(halfAngle)));
        source.RestoreNavigation(navigation);
        renderer::ViewDescription view;
        const auto hasPresented = [&]() {
            return graphOrNull->GetPresentedRevision() > revision && graphOrNull->TryGetPresentedView(view) == true &&
                   view.CameraPosition.Z == static_cast<float32>(eyeZ) && view.CameraPosition.Y == 2 &&
                   view.Atmosphere.Fog.MinimumLocalStepMetres == stride && view.CameraPosition.X == x &&
                   (stride > 0 || probeOrNull != nullptr ? view.Atmosphere.Fog.LocalExtinctionPerMetre == extinction
                                                         : view.Atmosphere.Fog.LocalExtinctionPerMetre > 0) &&
                   (graphOrNull->HasGpuFrame() == true ? viewportOrNull->GetPresentedGraphFrameSerial() ==
                                                             graphOrNull->GetDisplayFrames().GetLatestSerial()
                                                       : graphOrNull->GetImage().size() == drawable);
        };
        const bool isPresented = waitForFrame(hasPresented);
        CAPTURE(revision,
                graphOrNull->GetPresentedRevision(),
                viewportOrNull->GetPresentedGraphFrameSerial(),
                graphOrNull->GetDisplayFrames().GetLatestSerial());
        INFO(graphOrNull->GetStatus().toStdString());
        INFO(workspace.GetRenderProblem().toStdString());
        REQUIRE(isPresented == true);
        if (stride == 0 && probeOrNull == nullptr)
        {
            CHECK(view.Atmosphere.Fog.LightRangeMetres == 16);
            CHECK(view.Atmosphere.Fog.SecondBlocker.HalfSizeWorld.Z > 0);
        }
        CHECK(graphOrNull->GetUnrenderedWorldFeatures() == 0);
        const QString path = QDir(output).filePath(name);
        REQUIRE(viewportOrNull->SaveScreenshot(path, error) == true);
        REQUIRE(waitForFrame([&]() { return viewportOrNull->IsTakingScreenshot() == false; }) == true);
        INFO(viewportOrNull->GetScreenshotError().toStdString());
        REQUIRE(viewportOrNull->GetScreenshotError().isEmpty() == true);
        REQUIRE(viewportOrNull->GetScreenshotPath() == path);
        const QImage image(path);
        REQUIRE(image.size() == drawable);
        return image;
    };
    const QImage window = capture(QStringLiteral("window.png"), 0, windowSize);
    const QImage exterior = capture(QStringLiteral("exterior.png"), -5, exteriorSize);
    CHECK(exterior.height() != window.height());
    if (shouldUseFixedSizes == true)
    {
        CHECK(window.size() == QSize(1280, 720));
        CHECK(exterior.size() == QSize(1920, 1080));
    }
    CHECK(exterior.pixelColor(exterior.width() / 2, exterior.height() / 2) !=
          window.pixelColor(window.width() / 2, window.height() / 2));
    CHECK(capture(QStringLiteral("returned.png"), 0, windowSize) == window);
    // The renderer's repartitioning case checks every extinction against its analytic value. One of them shows here
    // that the viewport presents the same result; the evidence capture still draws them all.
    constexpr float32 PRESENTED_EXTINCTION = 0.15F;
    for (const float32 extinction : {0.0F, 0.00001F, PRESENTED_EXTINCTION, 2.0F})
    {
        if (isEvidence == false && extinction != PRESENTED_EXTINCTION)
        {
            continue;
        }
        int32 first = 0;
        for (const float32 stride : {7.0F, 1.0F, 2.0F})
        {
            const QString path = QStringLiteral("partition-%1-%2.png")
                                     .arg(static_cast<float64>(extinction))
                                     .arg(static_cast<float64>(stride));
            const QImage image = capture(path, 0, windowSize, extinction, stride);
            const int32 green = image.pixelColor(image.width() / 2, image.height() / 2).green();
            if (stride == 7)
            {
                first = green;
            }
            CAPTURE(extinction, stride, first, green);
            CHECK(std::abs(first - green) <= 1);
        }
    }
    if (isEvidence == true)
    {
        int32 index = 0;
        const auto captureProbe = [&](const ludus::testing::FogProbe& probe) {
            const QString path = QStringLiteral("probe-%1.png").arg(++index);
            const QImage image = capture(path, probe.EyeZ, windowSize, probe.Extinction, 0, &probe);
            return image.isNull() == false;
        };
        REQUIRE(ludus::testing::CheckFogProbes(captureProbe) == true);
    }
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
    rhi::Shutdown();
}

TEST_CASE("The native World viewport sweeps the orbital terminator at matched limb directions",
          "[editor][render-graph][world-graph][atmosphere][orbital-limb]")
{
    namespace orbital = ludus::graphics::renderer::testing;
    constexpr float32 SUN_ILLUMINANCE_LUX = 8;
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    const identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    RenderPreview& source = world.GetRenderPreview();
    workspace.SetPreviewSource(&source);
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&source);
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(project.path(), 1);
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    PreviewViewport* viewportOrNull = world.findChild<PreviewViewport*>(QStringLiteral("worldViewport"));
    REQUIRE(viewportOrNull != nullptr);
    WorldGraphView* graphViewOrNull = viewportOrNull->findChild<WorldGraphView*>();
    REQUIRE(graphViewOrNull != nullptr);
    StaticArray<QColor, orbital::ORBITAL_PROBE_COUNT> daylightSamples{};
    QColor twilightLimb;
    for (const bool isTwilight : {false, true})
    {
        const math::Vector3 sunWorld = orbital::GetOrbitalSunDirection(isTwilight);
        WorldDocument document;
        REQUIRE(document.LoadSchema(schema, error) == true);
        REQUIRE(document.New(error) == true);
        QString sunId;
        const WorldSunPlacement placement
        {
            .RotationDegrees = ComputeWorldLightRotationDegrees(-sunWorld),
            .IlluminanceLux = SUN_ILLUMINANCE_LUX,
        };
        REQUIRE(CreateWorldSun(document, entropy, placement, sunId, error) == true);
        QString atmosphereId;
        REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Atmosphere"), atmosphereId, error) == true);
        const QJsonObject entity = document.Entity(atmosphereId);
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        const QString component = GetWorldAtmosphereComponentId();
        QJsonObject atmosphere = components.value(component).toObject();
        atmosphere.insert(QStringLiteral("sun"), sunId);
        atmosphere.insert(QStringLiteral("stars"), false);
        components.insert(component, atmosphere);
        REQUIRE(document.Edit(atmosphereId, components, entity.value(QStringLiteral("name")).toString(), error) ==
                true);
        const QString fileName =
            isTwilight == true ? QStringLiteral("twilight.world.json") : QStringLiteral("day.world.json");
        const QString worldPath = QFileInfo(WriteBytes(project, fileName, document.Encode())).canonicalFilePath();
        REQUIRE(world.Open(worldPath) == true);
        world.ResumePreview();
        source.SetExposureMode(ViewportExposureMode::Graph);
        RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
        REQUIRE(graphOrNull != nullptr);
        for (usize i = 0; i < orbital::ORBITAL_PROBE_COUNT; ++i)
        {
            const orbital::OrbitalProbe& probe = orbital::ORBITAL_PROBES[i];
            const float64 tangentAltitude = probe.TangentAltitudeKilometres;
            const math::Vector3d directionWorld = orbital::GetOrbitalProbeDirection(tangentAltitude);
            const math::Vector3 forwardWorld{0,
                                             static_cast<float32>(directionWorld.Y),
                                             static_cast<float32>(directionWorld.Z)};
            math::Quaternion orientation;
            REQUIRE(math::TryRotationBetween({0, 0, -1}, forwardWorld, orientation) == math::MathStatus::Success);
            QJsonObject navigation = source.Navigation();
            navigation.insert(QStringLiteral("camera"), QString{});
            navigation.insert(QStringLiteral("eyeX"), 0);
            navigation.insert(QStringLiteral("eyeY"), static_cast<float64>(orbital::ORBIT_HEIGHT_METRES));
            navigation.insert(QStringLiteral("eyeZ"), 0);
            navigation.insert(QStringLiteral("rotationX"), static_cast<float64>(orientation.X));
            navigation.insert(QStringLiteral("rotationY"), static_cast<float64>(orientation.Y));
            navigation.insert(QStringLiteral("rotationZ"), static_cast<float64>(orientation.Z));
            navigation.insert(QStringLiteral("rotationW"), static_cast<float64>(orientation.W));
            navigation.insert(QStringLiteral("fov"), static_cast<float64>(orbital::ORBIT_VERTICAL_FOV_RADIANS));
            const uint64 revision = graphOrNull->GetPresentedRevision();
            source.RestoreNavigation(navigation);
            QElapsedTimer timer;
            timer.start();
            constexpr int32 TIMEOUT_MILLISECONDS = LUDUS_EDITOR_REFERENCE_TEST_COLD_TIMEOUT_SECONDS * 1000;
            const auto hasMatchedFrame = [&]() {
                renderer::ViewDescription presented;
                constexpr float32 DIRECTION_TOLERANCE = 0.00002F;
                if (graphOrNull->GetPresentedRevision() <= revision ||
                    graphOrNull->TryGetPresentedView(presented) == false || presented.OrthographicCamera == true ||
                    presented.Atmosphere.IsEnabled == false ||
                    presented.CameraPosition.Y != orbital::ORBIT_HEIGHT_METRES ||
                    math::Length(presented.CameraForward - forwardWorld) >= DIRECTION_TOLERANCE ||
                    math::Length(presented.Atmosphere.DirectionToSunWorld - sunWorld) >= DIRECTION_TOLERANCE)
                {
                    return false;
                }
                if (graphOrNull->HasGpuFrame() == true)
                {
                    return viewportOrNull->GetPresentedGraphFrameSerial() ==
                           graphOrNull->GetDisplayFrames().GetLatestSerial();
                }
                return graphViewOrNull->GetImage().isNull() == false &&
                       graphViewOrNull->GetImage().cacheKey() == graphOrNull->GetImage().cacheKey();
            };
            while (hasMatchedFrame() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
            {
                QTest::qWait(1);
                workspace.ServicePreview();
            }
            CAPTURE(isTwilight,
                    tangentAltitude,
                    revision,
                    graphOrNull->GetPresentedRevision(),
                    viewportOrNull->GetPresentedGraphFrameSerial(),
                    graphOrNull->GetDisplayFrames().GetLatestSerial());
            INFO(graphOrNull->GetStatus().toStdString());
            INFO(workspace.GetRenderProblem().toStdString());
            REQUIRE(hasMatchedFrame() == true);
            const QString path = project.filePath(fileName + QString::number(i) + QStringLiteral(".png"));
            timer.restart();
            const bool hasStarted = viewportOrNull->SaveScreenshot(path, error);
            INFO(error.toStdString());
            REQUIRE(hasStarted == true);
            while (viewportOrNull->IsTakingScreenshot() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
            {
                QTest::qWait(1);
            }
            INFO(viewportOrNull->GetScreenshotError().toStdString());
            const QImage image(path);
            REQUIRE(image.isNull() == false);
            const QColor center = image.pixelColor(image.width() / 2, image.height() / 2);
            CAPTURE(center.red(), center.green(), center.blue());
            if (probe.Ray == orbital::OrbitalRay::Miss || probe.Ray == orbital::OrbitalRay::OuterChord)
            {
                // Space and the tenuous outer chord quantize to black at this fixed exposure.
                CHECK(center.red() <= 2);
                CHECK(center.green() <= 2);
                CHECK(center.blue() <= 2);
            }
            else if (isTwilight == false)
            {
                CHECK(center.red() > 32);
                CHECK(center.blue() > 32);
                daylightSamples[i] = center;
            }
            else
            {
                // The normal World also includes higher scattering orders. Compare the same camera
                // and exposure across the two authored Suns, allowing their diffuse twilight fill.
                CHECK(center.red() < daylightSamples[i].red() / 2);
                CHECK(center.blue() < daylightSamples[i].blue() / 2);
                if (probe.Ray == orbital::OrbitalRay::AboveGroundTangent)
                {
                    twilightLimb = center;
                }
                else
                {
                    // A partially lit chord retains a red rim above the shadowed ground hit.
                    REQUIRE(twilightLimb.isValid() == true);
                    CHECK(twilightLimb.red() > center.red() + 8);
                }
            }
        }
    }
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
}

namespace
{
/// Unit-length tolerance for single-precision derived normals.
constexpr float32 NORMAL_LENGTH_TOLERANCE = 1e-5F;

/// Loads one World of the live-edit sample as the editor's World viewport does.
RenderScene LoadLiveEditWorld(const QString& worldName)
{
    const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/live-edit-game");
    QFile schema(root + QStringLiteral("/authoring/world.schema.json"));
    REQUIRE(schema.open(QIODevice::ReadOnly) == true);
    QFile world(root + QStringLiteral("/authoring/") + worldName + QStringLiteral(".world.json"));
    REQUIRE(world.open(QIODevice::ReadOnly) == true);
    WorldDocument document;
    QString error;
    REQUIRE(document.LoadSchema(schema.readAll(), error) == true);
    REQUIRE(document.Load(world.readAll(), error) == true);
    RenderScene scene;
    const bool isLoaded = RenderScene::Load(root, document, scene, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return scene;
}
} // namespace

TEST_CASE("Render-graph extraction derives the normals authored meshes do not carry", "[editor][render-graph][preview]")
{
    // The live-edit sample's cube document has positions, uvs and indices only (issue 3005).
    const RenderScene scene = LoadLiveEditWorld(QStringLiteral("rendering"));
    REQUIRE(scene.Definition.Get() == nullptr);
    REQUIRE(scene.Meshes.isEmpty() == false);
    REQUIRE(scene.Meshes[0].Normals.isEmpty() == true);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    REQUIRE(extraction.Meshes.size() == scene.Meshes.size());
    const renderer::RenderGraphMesh& record = extraction.Meshes[0];
    REQUIRE(record.Geometry.Normals != nullptr);
    for (usize vertex = 0; vertex < record.Geometry.VertexCount; ++vertex)
    {
        CHECK(math::Length(record.Geometry.Normals[vertex]) == Catch::Approx(1).margin(NORMAL_LENGTH_TOLERANCE));
    }
    // The source scene keeps its authored, normal-free mesh.
    CHECK(scene.Meshes[0].Normals.isEmpty() == true);
}

TEST_CASE("Live-edit sample Worlds draw through the editor's default render graph", "[editor][render-graph][preview]")
{
    const QString worldName = GENERATE(QStringLiteral("rendering"), QStringLiteral("navigation-room"));
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    // Before issue 3005 every rendered live-edit World was rejected with InvalidDescription: the forward scene
    // resources refuse a mesh without normals, and authored mesh documents carry none.
    RenderPreview viewport;
    viewport.Resize(WIDTH, HEIGHT);
    REQUIRE(viewport.SetScene(LoadLiveEditWorld(worldName)) == true);
    renderer::ViewDescription view;
    QString error;
    REQUIRE(viewport.DescribeConventionalView(WIDTH, HEIGHT, view, error) == true);
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(viewport.Scene(), view, 1, extraction, error) == true);
    RenderGraphPreview preview = MakePreview();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    preview.SetExtraction(extraction);
    REQUIRE(preview.Load(GetDefaultRenderGraphRuntime()) == RenderGraphPreviewLoad::Staged);
    const bool isPresented = TickUntil(preview, [&]() { return preview.GetPresentedRevision() == 1; });
    INFO(worldName.toStdString() << ": " << preview.GetStatus().toStdString());
    CHECK(isPresented == true);
    CHECK(preview.GetStatus().contains(QStringLiteral("rejected")) == false);
    preview.Detach();
}
