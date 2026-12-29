// Voxel assets in a World: import a .vox file through the World's scene import, draw it with the default graph, save,
// reopen and prepare it for Play. The cells and Ludus::ContentVoxel's CPU ray oracle state what must be visible.
#include "internal/builtin_world.h"
#include "internal/editor_camera_controller.h"
#include "internal/level_workspace.h"
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_graph_capture.h"
#include "internal/viewport_raster_capture.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"
#include "voxel_golden_corpus.h"
#include "voxel_physics_fixture.h"

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/voxel/magica_voxel.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/platform/entropy.h>

#include <QColor>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSize>
#include <QTemporaryDir>
#include <QTest>
#include <QtMath>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

namespace ludus::editor::tests
{
namespace
{
using namespace Qt::StringLiterals;
using namespace foundation;
using content::voxel::VoxelFace;
using content::voxel::VoxelGrid;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;

constexpr QLatin1StringView WORLD_FILE{"voxels.world.json"};
constexpr QLatin1StringView SOURCE_FILE{"model.vox"};
constexpr QLatin1StringView SNAPSHOT_FILE{"world.luplay"};
constexpr int32 TIMEOUT_MILLISECONDS = 120000;
constexpr int32 WIDTH = 1280;
constexpr int32 HEIGHT = 720;
/// Extent of the ray-traced capture, small enough for a CPU adapter.
constexpr uint32 RAY_WIDTH = 320;
constexpr uint32 RAY_HEIGHT = 180;
/// Faces of a cell, in VoxelFace order after None.
constexpr uint32 FACE_COUNT = 6;
constexpr float64 MICROMETRES_PER_METRE = 1.0e6;
/// Palette index of the golden corpus's blue entry; its other entries are warm.
constexpr uint16 BLUE_MATERIAL = 2;
constexpr uint16 GOLDEN_MATERIAL_COUNT = 3;
/// The sun shines down, away from +X and +Z, so it lights the sides the test camera sees.
constexpr float64 SUN_PITCH_DEGREES = -50;
constexpr float64 SUN_YAW_DEGREES = 30;

QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Read a .vox file the way the importer does, at its default cell size.
VoxelGrid ReadGrid(const QByteArray& bytes)
{
    VoxelGrid grid;
    REQUIRE(content::voxel::TryImportMagicaVoxel(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
                content::scene_cook::DEFAULT_MAGICA_VOXEL_CELL_SIZE_MICROMETRES,
                grid)
                .IsSuccess() == true);
    return grid;
}

math::Vector3d GetFaceNormal(uint32 face)
{
    const float64 sign = face % 2 == 0 ? -1.0 : 1.0;
    return {face / 2 == 0 ? sign : 0.0, face / 2 == 1 ? sign : 0.0, face / 2 == 2 ? sign : 0.0};
}

/// One exposed face: its cell's palette index and its centre in cells.
struct ExposedFace
{
    uint32 CellX = 0;
    uint32 CellY = 0;
    uint32 CellZ = 0;
    uint32 Face = 0;
    uint16 Material = 0;
    math::Vector3d CenterGrid{};
};

quint64 MakeFaceKey(const VoxelGrid& grid, uint32 x, uint32 y, uint32 z, uint32 face)
{
    return quint64{content::voxel::GetVoxelCellIndex(grid, x, y, z)} * FACE_COUNT + face;
}

/// Every face between a filled cell and an empty or outside one, found cell by cell.
QHash<quint64, ExposedFace> CollectExposedFaces(const VoxelGrid& grid)
{
    QHash<quint64, ExposedFace> faces;
    const auto isFilled = [&grid](math::Vector3d cell) {
        return cell.X >= 0.0 && cell.Y >= 0.0 && cell.Z >= 0.0 && cell.X < grid.SizeX && cell.Y < grid.SizeY &&
               cell.Z < grid.SizeZ &&
               grid.Cells[content::voxel::GetVoxelCellIndex(grid,
                                                            static_cast<uint32>(cell.X),
                                                            static_cast<uint32>(cell.Y),
                                                            static_cast<uint32>(cell.Z))] != 0;
    };
    for (uint32 z = 0; z < grid.SizeZ; ++z)
    {
        for (uint32 y = 0; y < grid.SizeY; ++y)
        {
            for (uint32 x = 0; x < grid.SizeX; ++x)
            {
                const uint16 material = grid.Cells[content::voxel::GetVoxelCellIndex(grid, x, y, z)];
                if (material == 0)
                {
                    continue;
                }
                const math::Vector3d cell{static_cast<float64>(x), static_cast<float64>(y), static_cast<float64>(z)};
                for (uint32 face = 0; face < FACE_COUNT; ++face)
                {
                    const math::Vector3d normal = GetFaceNormal(face);
                    if (isFilled(cell + normal) == false)
                    {
                        faces.insert(MakeFaceKey(grid, x, y, z, face),
                                     {x, y, z, face, material, cell + math::Vector3d{0.5, 0.5, 0.5} + normal * 0.5});
                    }
                }
            }
        }
    }
    return faces;
}

/// Write a project World holding a floor, a sun and a player that faces the imported grid.
void WriteStageWorld(const QDir& project, const VoxelGrid& grid, QString& outFloor, QString& outPlayer)
{
    QString error;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const identity::EntropySource entropy = platform::GetSystemEntropySource();
    const auto edit = [&](const QString& key, QLatin1StringView component, const QJsonObject& values) {
        const QJsonObject entity = world.Entity(key);
        QJsonObject components = entity.value("components"_L1).toObject();
        QJsonObject target = components.value(component).toObject();
        for (QJsonObject::const_iterator value = values.begin(); value != values.end(); ++value)
        {
            target.insert(value.key(), value.value());
        }
        components.insert(component, target);
        REQUIRE(world.Edit(key, components, entity.value("name"_L1).toString(), error) == true);
    };
    const float64 metres = grid.CellSizeMicrometres / MICROMETRES_PER_METRE;
    const float64 width = grid.SizeX * metres;
    const float64 depth = grid.SizeZ * metres;
    const float64 height = grid.SizeY * metres;
    const float64 extent = qMax(width, qMax(height, depth));

    QString sun;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Cube"), outFloor, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), outPlayer, error) == true);
    constexpr float64 FLOOR_THICKNESS = 0.1;
    // A gap below the grid keeps its bottom faces apart from the floor's top.
    constexpr float64 FLOOR_GAP = 0.01;
    edit(outFloor,
         "transform"_L1,
         {{"x"_L1, 0.5 * width},
          {"y"_L1, -FLOOR_GAP - 0.5 * FLOOR_THICKNESS},
          {"z"_L1, 0.5 * depth},
          {"sx"_L1, 4 * extent},
          {"sy"_L1, FLOOR_THICKNESS},
          {"sz"_L1, 4 * extent}});
    REQUIRE(world.Attach(outFloor, error, GetStaticColliderComponentId()) == true);
    edit(sun, "transform"_L1, {{"rx"_L1, SUN_PITCH_DEGREES}, {"ry"_L1, SUN_YAW_DEGREES}});
    edit(sun, "light"_L1, {{"intensity"_L1, 4}});
    // Look down over the front of the grid at its centre.
    constexpr float64 RISE = 0.35;
    const float64 eyeHeight = height + RISE * extent;
    const float64 pitchDegrees = -qRadiansToDegrees(std::atan2(eyeHeight - 0.5 * height, extent + 0.5 * depth));
    edit(outPlayer,
         "transform"_L1,
         {{"x"_L1, 0.5 * width}, {"y"_L1, eyeHeight}, {"z"_L1, depth + extent}, {"rx"_L1, pitchDegrees}});
    WriteBytes(project.filePath(WORLD_FILE), world.Encode());
}

/// Unit direction from any point towards the sun of WriteStageWorld.
math::Vector3d GetSunDirection()
{
    const float64 pitch = qDegreesToRadians(SUN_PITCH_DEGREES);
    const float64 yaw = qDegreesToRadians(SUN_YAW_DEGREES);
    return {std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
}

/// Whether the sun reaches a face's centre past every filled cell.
bool IsSunlit(const VoxelGrid& grid, const ExposedFace& face)
{
    const math::Vector3d normal = GetFaceNormal(face.Face);
    content::voxel::VoxelRay ray;
    ray.Direction = GetSunDirection();
    if (math::Dot(normal, ray.Direction) <= 0)
    {
        return false;
    }
    // Start a little outside the cell, so the ray cannot meet the face it leaves.
    constexpr float64 OFFSET_CELLS = 1.0e-3;
    ray.Origin = face.CenterGrid + normal * OFFSET_CELLS;
    ray.MaxDistance = static_cast<float64>(grid.SizeX) + grid.SizeY + grid.SizeZ;
    content::voxel::VoxelRayHit hit;
    REQUIRE(content::voxel::RaycastVoxelCells(grid, ray, hit) == content::voxel::VoxelStatus::Success);
    return hit.IsHit == false;
}

/// How an image agreed with the cells, over the sunlit faces whose centres the oracle sees.
struct ImageCheck
{
    StaticArray<uint32, GOLDEN_MATERIAL_COUNT + 1> SeenByMaterial{};
    uint32 WrongHueCount = 0;
};

/// Project every sunlit face's centre into an image, keep the ones the ray oracle reaches first and compare their hue
/// with the palette: the corpus has one blue entry and two warm ones.
/// @param getColor Returns the red, green and blue of a pixel, given its column and row from the top left.
template <typename GetColor>
ImageCheck
CheckImage(const VoxelGrid& grid, const QSize& size, const renderer::ViewDescription& view, const GetColor& getColor)
{
    ImageCheck check;
    const float64 metres = grid.CellSizeMicrometres / MICROMETRES_PER_METRE;
    const math::Vector3d eyeGrid = math::Vector3d{static_cast<float64>(view.CameraPosition.X),
                                                  static_cast<float64>(view.CameraPosition.Y),
                                                  static_cast<float64>(view.CameraPosition.Z)} *
                                   (1.0 / metres);
    const QHash<quint64, ExposedFace> faces = CollectExposedFaces(grid);
    for (const ExposedFace& face : faces)
    {
        if (IsSunlit(grid, face) == false)
        {
            continue;
        }
        const math::Vector3d centerWorld = face.CenterGrid * metres;
        const math::Vector4 clip = view.WorldToClip * math::Vector4{static_cast<float32>(centerWorld.X),
                                                                    static_cast<float32>(centerWorld.Y),
                                                                    static_cast<float32>(centerWorld.Z),
                                                                    1};
        if (clip.W <= 0)
        {
            continue;
        }
        const int32 column = static_cast<int32>((0.5F + 0.5F * clip.X / clip.W) * static_cast<float32>(size.width()));
        const int32 row = static_cast<int32>((0.5F - 0.5F * clip.Y / clip.W) * static_cast<float32>(size.height()));
        // The oracle reports the face whose cell the ray enters first; it must be this one.
        content::voxel::VoxelRay ray;
        ray.Origin = eyeGrid;
        ray.Direction = face.CenterGrid - eyeGrid;
        ray.MaxDistance = 2;
        content::voxel::VoxelRayHit hit;
        REQUIRE(content::voxel::RaycastVoxelCells(grid, ray, hit) == content::voxel::VoxelStatus::Success);
        const bool isSeen = hit.IsHit == true && hit.CellX == face.CellX && hit.CellY == face.CellY &&
                            hit.CellZ == face.CellZ && static_cast<uint32>(hit.EnteredFace) == face.Face + 1;
        if (isSeen == false || QRect({}, size).contains(column, row) == false)
        {
            continue;
        }
        const math::Vector3 color = getColor(column, row);
        const bool isBlue = color.Z > color.X;
        const bool isLit = qMax(color.X, color.Z) > 0;
        const bool isMatching = isLit == true && isBlue == (face.Material == BLUE_MATERIAL);
        ++check.SeenByMaterial[face.Material];
        check.WrongHueCount += isMatching == true ? 0 : 1;
    }
    return check;
}

void RequireImageCheck(const ImageCheck& check)
{
    // The camera sees the top and two sides: hundreds of stone faces and some of each other entry.
    constexpr uint32 MINIMUM_STONE_FACES = 300;
    constexpr uint32 MINIMUM_BLUE_FACES = 12;
    constexpr uint32 MINIMUM_WARM_FACES = 12;
    CAPTURE(check.SeenByMaterial[1], check.SeenByMaterial[2], check.SeenByMaterial[3]);
    CHECK(check.SeenByMaterial[1] >= MINIMUM_STONE_FACES);
    CHECK(check.SeenByMaterial[2] >= MINIMUM_BLUE_FACES);
    CHECK(check.SeenByMaterial[3] >= MINIMUM_WARM_FACES);
    CHECK(check.WrongHueCount == 0);
}

void RequireVoxelImage(const VoxelGrid& grid, const QImage& image, const renderer::ViewDescription& view)
{
    const ImageCheck check = CheckImage(grid, image.size(), view, [&image](int32 column, int32 row) {
        const QColor color = image.pixelColor(column, row);
        return math::Vector3{static_cast<float32>(color.red()),
                             static_cast<float32>(color.green()),
                             static_cast<float32>(color.blue())};
    });
    RequireImageCheck(check);
}

/// Whether this host has any GPU adapter the portable raster viewport can use.
bool HasRasterAdapter()
{
    rhi::Shutdown();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus status =
        rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, device, surface, &startup);
    rhi::Shutdown();
    REQUIRE((status == rhi::DeviceStatus::Ready || startup.Error == rhi::StartupError::AdapterUnavailable));
    return status == rhi::DeviceStatus::Ready;
}

/// A World workspace whose viewport draws through the default World graph at a fixed size.
class VoxelViewport final
{
public:
    explicit VoxelViewport(const QDir& project) : mWorkspace(ToolingPaths{})
    {
        mWorld.UseProjectGraph(mWorkspace);
        mWorkspace.SetPreviewSource(&mWorld.GetRenderPreview());
        QObject::connect(&mWorld, &WorldWorkspace::RenderPreviewChanged, &mWorkspace, [this]() {
            mWorkspace.SetPreviewSource(&mWorld.GetRenderPreview());
        });
        mWorkspace.EnableWorldRendering();
        mWorkspace.SetProject(project.path(), 1);
        mWorld.SetProject(project.path(), 1);
        mWorld.resize(WIDTH, HEIGHT);
        mWorld.show();
        LevelWorkspace* levelOrNull = mWorld.findChild<LevelWorkspace*>();
        REQUIRE(levelOrNull != nullptr);
        QComboBox* sizeOrNull = levelOrNull->GetViewport().findChild<QComboBox*>(QStringLiteral("viewportSize"));
        REQUIRE(sizeOrNull != nullptr);
        const int32 fixedSize = sizeOrNull->findText(QStringLiteral("720p"));
        REQUIRE(fixedSize >= 0);
        sizeOrNull->setCurrentIndex(fixedSize);
    }
    VoxelViewport(const VoxelViewport&) = delete;
    VoxelViewport& operator=(const VoxelViewport&) = delete;
    ~VoxelViewport()
    {
        mWorld.StopPreview();
        mWorkspace.SetPreviewSource(nullptr);
    }

    [[nodiscard]] WorldWorkspace& GetWorld()
    {
        return mWorld;
    }

    template <typename Condition>
    void WaitFor(const char* operation, const Condition& isReady)
    {
        QElapsedTimer elapsed;
        elapsed.start();
        while (isReady() == false && elapsed.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            mWorkspace.ServicePreview();
        }
        INFO(operation);
        INFO(mWorkspace.GetStatusText().toStdString());
        INFO(mWorkspace.GetRenderProblem().toStdString());
        REQUIRE(isReady() == true);
    }

    /// Frame the grid and take the first Final image the default World graph presents for that camera.
    [[nodiscard]] QImage Capture(const VoxelGrid& grid, int32 objectCount, renderer::ViewDescription& outView)
    {
        mWorld.ResumePreview();
        RenderGraphPreview* previewOrNull = mWorkspace.GetPreviewOrNull();
        REQUIRE(previewOrNull != nullptr);
        previewOrNull->SetDirectPresentation(false);
        WaitFor("World extraction", [&]() { return mWorld.GetRenderPreview().Scene().Objects.size() == objectCount; });
        const float32 metres = static_cast<float32>(grid.CellSizeMicrometres / MICROMETRES_PER_METRE);
        const math::Aabb3 boundsWorld
        {
            .Min = {},
            .Max = {static_cast<float32>(grid.SizeX) * metres,
                    static_cast<float32>(grid.SizeY) * metres,
                    static_cast<float32>(grid.SizeZ) * metres},
        };
        // Look from the front, 30 degrees to the +X side and 30 degrees down. A logical pixel turns a quarter degree.
        constexpr float32 PIXELS_PER_DEGREE = 4;
        constexpr float32 TURN_PIXELS = 30 * PIXELS_PER_DEGREE;
        RenderPreview& preview = mWorld.GetRenderPreview();
        preview.SetAxisView(EditorAxisView::Front);
        preview.SetOrthographic(false);
        preview.Orbit(-TURN_PIXELS, TURN_PIXELS);
        REQUIRE(preview.FrameBounds(boundsWorld) == true);
        const uint64 previousRevision = previewOrNull->GetPresentedRevision();
        WaitFor("presentation", [&]() {
            return previewOrNull->GetImage().size() == QSize(WIDTH, HEIGHT) &&
                   previewOrNull->GetPresentedRevision() > previousRevision &&
                   previewOrNull->HasPendingWork() == false && previewOrNull->TryGetPresentedView(outView) == true;
        });
        REQUIRE(mWorkspace.IsUsingDefaultRenderer() == true);
        REQUIRE(previewOrNull->GetActivePackagePath() == GetDefaultRenderGraphRuntime());
        return previewOrNull->GetImage();
    }

private:
    RendererWorkspace mWorkspace;
    WorldWorkspace mWorld;
};

/// The reopened World: its Final image, and the extracted scene with a view of it for a private capture.
struct ReopenedWorld
{
    QImage Image;
    RenderScene Scene;
    renderer::ViewDescription RayView;
};

/// Import the project's .vox into its World through the workspace, checking the Final image before saving and after
/// reopening.
ReopenedWorld ImportAndReopen(const QDir& project, const VoxelGrid& grid, bool shouldCheckHue)
{
    VoxelViewport viewport(project);
    WorldWorkspace& world = viewport.GetWorld();
    const QString path = project.filePath(WORLD_FILE);
    REQUIRE(world.Open(path) == true);
    REQUIRE(world.ImportScene(project.filePath(SOURCE_FILE)) == true);
    viewport.WaitFor("import", [&]() { return world.CanSave() == true; });
    int32 objectCount = 1;
    for (usize entry = 1; entry <= grid.Palette.GetSize(); ++entry)
    {
        bool isUsed = false;
        for (const uint16 cell : grid.Cells)
        {
            isUsed = isUsed == true || cell == entry;
        }
        objectCount += isUsed == true ? 1 : 0;
    }
    renderer::ViewDescription view;
    const QImage imported = viewport.Capture(grid, objectCount, view);
    if (shouldCheckHue == true)
    {
        RequireVoxelImage(grid, imported, view);
    }
    REQUIRE(world.Save() == true);
    viewport.WaitFor("save", [&]() { return world.Dirty() == false; });
    REQUIRE(world.Open(path) == true);
    ReopenedWorld reopened;
    reopened.Image = viewport.Capture(grid, objectCount, view);
    if (shouldCheckHue == true)
    {
        RequireVoxelImage(grid, reopened.Image, view);
    }
    QString error;
    const RenderPreview& preview = world.GetRenderPreview();
    REQUIRE(preview.DescribeConventionalView(RAY_WIDTH, RAY_HEIGHT, reopened.RayView, error) == true);
    reopened.Scene = preview.Scene();
    return reopened;
}

/// Trace the reopened World through the unchanged compute ray-tracing template, whose compute BVH needs no ray query
/// hardware, and require the voxels where the cells say they are.
void RequireRayTracedVoxels(const VoxelGrid& grid, const ReopenedWorld& world)
{
    rhi::Shutdown();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    REQUIRE(rhi::CreateDevice({}, { .Width = RAY_WIDTH, .Height = RAY_HEIGHT }, description, device, surface) ==
            rhi::DeviceStatus::Ready);
    rhi::ComputeCapabilities capabilities;
    const rhi::RasterStatus computeStatus = rhi::GetComputeCapabilities(device, capabilities);
    if (computeStatus == rhi::RasterStatus::Unsupported)
    {
        rhi::Shutdown();
        WARN("[capability-unavailable:compute-storage] The ray-tracing template needs compute storage");
        return;
    }
    REQUIRE(computeStatus == rhi::RasterStatus::Ready);
    {
        ViewportRasterSource source;
        source.PackagePath = QStringLiteral(LUDUS_EDITOR_COMPUTE_BVH_GRAPH_FIXTURE);
        const QSize size(static_cast<int32>(RAY_WIDTH), static_cast<int32>(RAY_HEIGHT));
        constexpr uint32 SAMPLES = 32;
        ViewportGraphCapture capture;
        QSize extent;
        QString error;
        const bool isLoaded = capture.Load(device, surface, source, {}, size, SAMPLES, extent, error);
        INFO(error.toStdString());
        REQUIRE(isLoaded == true);
        REQUIRE(extent == size);
        const bool hasBegun = capture.Begin(world.Scene, world.RayView, error);
        INFO(error.toStdString());
        REQUIRE(hasBegun == true);
        QElapsedTimer elapsed;
        elapsed.start();
        while (capture.IsRunning() == true && elapsed.elapsed() < TIMEOUT_MILLISECONDS)
        {
            static_cast<void>(capture.Service());
            QTest::qSleep(1);
        }
        INFO(capture.GetError().toStdString());
        REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
        const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
        REQUIRE(pixels.GetSize() == usize{RAY_WIDTH} * RAY_HEIGHT);
        const ImageCheck check = CheckImage(grid, size, world.RayView, [&pixels](int32 column, int32 row) {
            return pixels[static_cast<usize>(row) * RAY_WIDTH + static_cast<usize>(column)].Mean;
        });
        RequireImageCheck(check);
    }
    static_cast<void>(rhi::DestroyDevice(device));
    rhi::Shutdown();
}

/// Prepare the saved World as Play does and require exactly the exposed faces, with their palette materials.
void RequirePlaySnapshot(const QDir& project, const VoxelGrid& grid, const QString& floor)
{
    const QString output = project.filePath(SNAPSHOT_FILE);
    QString error;
    const bool isPrepared =
        PrepareSavedPlayableWorld(project.path(), WORLD_FILE, QStringLiteral("raster"), output, error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    const QByteArray bytes = ReadBytes(output);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(first_person::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
                snapshot) == true);
    const QHash<quint64, ExposedFace> expected = CollectExposedFaces(grid);
    const float64 cells = MICROMETRES_PER_METRE / grid.CellSizeMicrometres;
    QHash<quint64, int32> trianglesByFace;
    uint32 wrongCount = 0;
    for (const resources::SceneObject& object : snapshot.Scene.Objects)
    {
        if (object.SourceId == ComputeRenderSceneSourceId(floor))
        {
            continue;
        }
        const resources::SceneMesh& mesh = snapshot.Scene.Meshes[object.Mesh];
        const math::Vector3 reflectance = snapshot.Scene.Materials[object.Material].Reflectance;
        for (usize i = 0; i + 2 < mesh.Indices.GetSize(); i += 3)
        {
            const math::Vector3 a = math::TransformPoint(object.Transform, mesh.Positions[mesh.Indices[i]]);
            const math::Vector3 b = math::TransformPoint(object.Transform, mesh.Positions[mesh.Indices[i + 1]]);
            const math::Vector3 c = math::TransformPoint(object.Transform, mesh.Positions[mesh.Indices[i + 2]]);
            // The winding's normal points out of the cell, so half a step back along it lies inside.
            math::Vector3 normal;
            REQUIRE(math::TryNormalize(math::Cross(b - a, c - a), normal) == math::MathStatus::Success);
            const math::Vector3 inside = (a + b + c) * (static_cast<float32>(cells) / 3.0F) - normal * 0.5F;
            uint32 face = 0;
            for (uint32 candidate = 0; candidate < FACE_COUNT; ++candidate)
            {
                const math::Vector3d axis = GetFaceNormal(candidate);
                const math::Vector3 axisWorld{static_cast<float32>(axis.X),
                                              static_cast<float32>(axis.Y),
                                              static_cast<float32>(axis.Z)};
                face = math::Dot(axisWorld, normal) > 0.5F ? candidate : face;
            }
            const quint64 key = MakeFaceKey(grid,
                                            static_cast<uint32>(std::floor(inside.X)),
                                            static_cast<uint32>(std::floor(inside.Y)),
                                            static_cast<uint32>(std::floor(inside.Z)),
                                            face);
            ++trianglesByFace[key];
            const uint16 material = expected.value(key).Material;
            if (material == 0)
            {
                ++wrongCount;
                continue;
            }
            const content::voxel::VoxelMaterial& entry = grid.Palette[material - 1];
            constexpr float32 CHANNEL_MAXIMUM = 255;
            const math::Vector3 color{math::DecodeSrgb(static_cast<float32>(entry.Red) / CHANNEL_MAXIMUM),
                                      math::DecodeSrgb(static_cast<float32>(entry.Green) / CHANNEL_MAXIMUM),
                                      math::DecodeSrgb(static_cast<float32>(entry.Blue) / CHANNEL_MAXIMUM)};
            constexpr float32 COLOR_TOLERANCE = 1.0e-5F;
            wrongCount += math::Length(color - reflectance) <= COLOR_TOLERANCE ? 0 : 1;
        }
    }
    CHECK(wrongCount == 0);
    CHECK(trianglesByFace.size() == expected.size());
    for (const int32 count : trianglesByFace)
    {
        wrongCount += count == 2 ? 0 : 1;
    }
    CHECK(wrongCount == 0);
}

constexpr QLatin1StringView CELLS_FILE{"cells.luvox"};

/// A World whose Voxel Grid entity Play collides with, and the entity keys tests need.
struct CollidingWorld
{
    QString Grid;  ///< The Voxel Grid entity.
    QString Spawn; ///< The First Person Player entity.
};

/// Write a project World that places a cooked grid with a Static Collider and a player at an eye position.
CollidingWorld WriteCollidingWorld(const QDir& project, const VoxelGrid& grid, math::Vector3d eyeWorld)
{
    Array<uint8> cooked;
    REQUIRE(content::voxel::TryCookVoxelGrid(grid, cooked).IsSuccess() == true);
    WriteBytes(project.filePath(CELLS_FILE),
               {reinterpret_cast<const char*>(cooked.GetData()), static_cast<qsizetype>(cooked.GetSize())});
    CollidingWorld result;
    QString floor;
    WriteStageWorld(project, grid, floor, result.Spawn);
    QString error;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.Load(ReadBytes(project.filePath(WORLD_FILE)), error) == true);
    const identity::EntropySource entropy = platform::GetSystemEntropySource();
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Voxel Grid"), result.Grid, error) == true);
    QJsonObject components = world.Entity(result.Grid).value("components"_L1).toObject();
    components.insert(GetVoxelComponentId(), QJsonObject{{"asset"_L1, QString(CELLS_FILE)}, {"enabled"_L1, true}});
    REQUIRE(world.Edit(result.Grid, components, QStringLiteral("Course"), error) == true);
    CHECK(CanAttachWorldStaticCollider(world.Entity(result.Grid)) == true);
    REQUIRE(world.Attach(result.Grid, error, GetStaticColliderComponentId()) == true);
    QJsonObject player = world.Entity(result.Spawn).value("components"_L1).toObject();
    player.insert("transform"_L1,
                  QJsonObject{{"x"_L1, eyeWorld.X},
                              {"y"_L1, eyeWorld.Y},
                              {"z"_L1, eyeWorld.Z},
                              {"rx"_L1, 0},
                              {"ry"_L1, 0},
                              {"rz"_L1, 0},
                              {"sx"_L1, 1},
                              {"sy"_L1, 1},
                              {"sz"_L1, 1}});
    REQUIRE(world.Edit(result.Spawn, player, QStringLiteral("Player"), error) == true);
    WriteBytes(project.filePath(WORLD_FILE), world.Encode());
    return result;
}

void PrepareSnapshot(const QDir& project, first_person::PlayableSnapshot& outSnapshot, QStringList& outWarnings)
{
    const QString output = project.filePath(SNAPSHOT_FILE);
    QString error;
    const bool isPrepared =
        PrepareSavedPlayableWorld(project.path(), WORLD_FILE, QStringLiteral("raster"), output, error, &outWarnings);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    const QByteArray bytes = ReadBytes(output);
    REQUIRE(first_person::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
                outSnapshot) == true);
}
} // namespace

TEST_CASE("Play receives the cells of a Voxel Grid that has a Static Collider",
          "[editor][world][playable-world][voxel-world]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    VoxelGrid grid;
    REQUIRE(voxel_physics_fixture::MakeCourse(grid) == true);
    const CollidingWorld keys = WriteCollidingWorld(project, grid, {3, 2.2, 2});
    first_person::PlayableSnapshot snapshot;
    QStringList warnings;
    PrepareSnapshot(project, snapshot, warnings);
    CHECK(warnings.isEmpty() == true);
    REQUIRE(snapshot.VoxelGrids.GetSize() == 1);
    const first_person::PlayerVoxelGrid& prepared = snapshot.VoxelGrids[0];
    CHECK(QString::fromUtf8(prepared.Entity.data(), static_cast<qsizetype>(prepared.Entity.size())) == keys.Grid);
    REQUIRE(prepared.Grid.Cells.GetSize() == grid.Cells.GetSize());
    bool hasEqualCells = true;
    for (usize cell = 0; cell < grid.Cells.GetSize(); ++cell)
    {
        hasEqualCells = hasEqualCells == true && prepared.Grid.Cells[cell] == grid.Cells[cell];
    }
    CHECK(hasEqualCells == true);
    // Every palette material has its own drawn object, whose baked texture is that entry's colour.
    REQUIRE(prepared.Objects.GetSize() == grid.Palette.GetSize());
    for (const first_person::PlayerVoxelObject& object : prepared.Objects)
    {
        const resources::SceneObject& drawn = snapshot.Scene.Objects[object.ObjectIndex];
        const content::voxel::VoxelMaterial& entry = grid.Palette[object.Material - 1];
        const resources::SceneTexture& texture =
            snapshot.Scene.Textures[snapshot.Scene.Materials[drawn.Material].Texture];
        REQUIRE(texture.Pixels.GetSize() >= content::scene_format::TEXEL_BYTES);
        CHECK(texture.Pixels[0] == entry.Red);
        CHECK(texture.Pixels[1] == entry.Green);
        CHECK(texture.Pixels[2] == entry.Blue);
    }

    // Without the component Play still draws the grid, as a surface that nothing collides with.
    QString error;
    WorldDocument world;
    REQUIRE(LoadSavedProjectWorld(project.path(), WORLD_FILE, world, error) == true);
    REQUIRE(CollectRasterPlayOmissions(world).isEmpty() == true);
    QJsonObject components = world.Entity(keys.Grid).value("components"_L1).toObject();
    components.remove(GetStaticColliderComponentId());
    REQUIRE(world.Edit(keys.Grid, components, QStringLiteral("Course"), error) == true);
    WriteBytes(project.filePath(WORLD_FILE), world.Encode());
    first_person::PlayableSnapshot drawnOnly;
    PrepareSnapshot(project, drawnOnly, warnings);
    CHECK(drawnOnly.VoxelGrids.IsEmpty() == true);
    CHECK(drawnOnly.Scene.Objects.GetSize() == snapshot.Scene.Objects.GetSize());
}

#if defined(LUDUS_FIRST_PERSON_PLAYER)
TEST_CASE("The player edits a prepared voxel World while boxes and the player collide with it",
          "[editor][play][voxel-world][.play-native]")
{
#    if !defined(LUDUS_FIRST_PERSON_PLAYER)
    SKIP("Needs the macOS Metal first-person player.");
#    else
    if (HasRasterAdapter() == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    VoxelGrid grid;
    REQUIRE(voxel_physics_fixture::MakeCourse(grid) == true);
    const CollidingWorld keys = WriteCollidingWorld(project, grid, {3, 2.2, 2});
    first_person::PlayableSnapshot snapshot;
    QStringList warnings;
    PrepareSnapshot(project, snapshot, warnings);
    // One box slides over the seam at 4 m and stops at the one-cell step at 6 m. Another rests across that seam,
    // loses its floor and falls. An edit into the player's feet is refused, then the player climbs the step.
    WriteBytes(project.filePath("plan.json"_L1),
               R"({"version":1,"steps":[
                   {"dropBox":[4,1.2,1],"grid":0,"halfExtents":[0.2,0.2,0.2]},
                   {"dropBox":[3,0.75,3.2],"grid":0,"halfExtents":[0.2,0.2,0.2],"velocity":[8,0,0]},
                   {"waitTicks":90},
                   {"editVoxels":"remove","grid":0,"minimum":[14,0,2],"maximum":[17,1,5]},
                   {"editVoxels":"add","grid":0,"minimum":[11,2,7],"maximum":[12,3,8],"material":3},
                   {"waitTicks":30},
                   {"walkTo":[8.5,2],"within":0.3}]})");
    REQUIRE(project.mkdir("walk"_L1) == true);
    QProcess player;
    player.start(QStringLiteral(LUDUS_FIRST_PERSON_PLAYER),
                 {project.filePath(SNAPSHOT_FILE),
                  keys.Spawn,
                  QStringLiteral("--verify-walk"),
                  project.filePath("plan.json"_L1),
                  project.filePath("walk"_L1)});
    REQUIRE(player.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    const QString log = QString::fromUtf8(player.readAllStandardOutput() + player.readAllStandardError());
    INFO(log.toStdString());
    REQUIRE(player.exitCode() == 0);
    const QJsonObject record = QJsonDocument::fromJson(ReadBytes(project.filePath("walk/voxels.json"_L1))).object();
    CHECK(record.value("revision"_L1).toInt() == 2);
    const QJsonArray edits = record.value("edits"_L1).toArray();
    REQUIRE(edits.size() == 2);
    CHECK(edits[0].toObject().value("status"_L1).toString() == "success"_L1);
    CHECK(edits[0].toObject().value("rebuiltColliders"_L1).toInt() == 2);
    CHECK(edits[1].toObject().value("status"_L1).toString() == "occupied"_L1);
    const QJsonArray boxes = record.value("boxes"_L1).toArray();
    REQUIRE(boxes.size() == 2);
    CHECK(boxes[0].toObject().value("positionWorld"_L1).toArray()[1].toDouble() < 0.5);
    constexpr float64 BLOCKED_METRES = voxel_physics_fixture::STEP_FIRST_X * voxel_physics_fixture::CELL_METRES - 0.2;
    constexpr float64 STOP_TOLERANCE_METRES = 0.1;
    const float64 stop = boxes[1].toObject().value("positionWorld"_L1).toArray()[0].toDouble();
    CHECK(stop > BLOCKED_METRES - STOP_TOLERANCE_METRES);
    CHECK(stop < BLOCKED_METRES + STOP_TOLERANCE_METRES);
    const QJsonObject walk = QJsonDocument::fromJson(ReadBytes(project.filePath("walk/walk.json"_L1))).object();
    CHECK(walk.value("outcome"_L1).toString() == "reached"_L1);
#    endif
}
#endif

TEST_CASE("A .vox file draws in the World viewport, survives save and reopen, and reaches Play",
          "[editor][world][playable-world][voxel-world]")
{
    if (HasRasterAdapter() == false)
    {
        SKIP("No GPU adapter on this host");
    }
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    Array<uint8> vox;
    REQUIRE(content::voxel::testing::TryBuildVoxelGoldenMagicaVoxel(vox) == true);
    const QByteArray bytes(reinterpret_cast<const char*>(vox.GetData()), static_cast<qsizetype>(vox.GetSize()));
    WriteBytes(project.filePath(SOURCE_FILE), bytes);
    const VoxelGrid grid = ReadGrid(bytes);
    QString floor;
    QString spawn;
    WriteStageWorld(project, grid, floor, spawn);
    const ReopenedWorld reopened = ImportAndReopen(project, grid, true);
    RequirePlaySnapshot(project, grid, floor);
    RequireRayTracedVoxels(grid, reopened);
#if defined(LUDUS_FIRST_PERSON_PLAYER)
    // The player's first frame looks down at the grid's stone face: warm grey, never the empty background.
    QProcess player;
    player.start(QStringLiteral(LUDUS_FIRST_PERSON_PLAYER),
                 {project.filePath(SNAPSHOT_FILE), spawn, QStringLiteral("--verify-fixture")});
    REQUIRE(player.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    const QString log = QString::fromUtf8(player.readAllStandardOutput() + player.readAllStandardError());
    INFO(log.toStdString());
    const QRegularExpression sample(QStringLiteral(R"(Fixture sample 0 rgb (\d+))"));
    const QRegularExpressionMatch match = sample.match(log);
    REQUIRE(match.hasMatch() == true);
    const QColor color(static_cast<QRgb>(match.captured(1).toUInt()));
    CHECK(color.red() > color.blue());
#endif
}

// Import LUDUS_VOXEL_WORLD/model.vox into a fresh World there, write the viewport image as editor.png and the Play
// snapshot as world.luplay. docs/modules/content/voxel.md gives the commands.
TEST_CASE("Prepare a named voxel World for measurement", "[.voxel-world-trial]")
{
    const QDir project(qEnvironmentVariable("LUDUS_VOXEL_WORLD"));
    REQUIRE(project.isAbsolute() == true);
    const VoxelGrid grid = ReadGrid(ReadBytes(project.filePath(SOURCE_FILE)));
    QString floor;
    QString spawn;
    WriteStageWorld(project, grid, floor, spawn);
    const ReopenedWorld reopened = ImportAndReopen(project, grid, false);
    REQUIRE(reopened.Image.save(project.filePath(QStringLiteral("editor.png"))) == true);
    RequirePlaySnapshot(project, grid, floor);
}

// Cook LUDUS_VOXEL_WORLD/model.vox, or the course fixture when that file is missing, into a Voxel Grid that Play
// collides with, and write world.luplay beside it. The player starts at LUDUS_VOXEL_EYE, "x,y,z" in metres.
// docs/modules/content/voxel.md gives the commands.
TEST_CASE("Prepare a named voxel World whose cells Play can edit", "[.voxel-collision-trial]")
{
    const QDir project(qEnvironmentVariable("LUDUS_VOXEL_WORLD"));
    REQUIRE(project.isAbsolute() == true);
    constexpr qsizetype COORDINATES = 3;
    const QStringList eye = qEnvironmentVariable("LUDUS_VOXEL_EYE").split(u',');
    REQUIRE(eye.size() == COORDINATES);
    VoxelGrid grid;
    if (project.exists(SOURCE_FILE) == true)
    {
        grid = ReadGrid(ReadBytes(project.filePath(SOURCE_FILE)));
    }
    else
    {
        REQUIRE(voxel_physics_fixture::MakeCourse(grid) == true);
    }
    const CollidingWorld keys =
        WriteCollidingWorld(project, grid, {eye[0].toDouble(), eye[1].toDouble(), eye[2].toDouble()});
    first_person::PlayableSnapshot snapshot;
    QStringList warnings;
    PrepareSnapshot(project, snapshot, warnings);
    REQUIRE(snapshot.VoxelGrids.GetSize() == 1);
    WriteBytes(project.filePath("spawn.txt"_L1), keys.Spawn.toUtf8());
}
} // namespace ludus::editor::tests
