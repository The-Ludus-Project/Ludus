#include "../shaders/skinning_layout.h"
#include "internal/skin_pose_table.h"
#include "internal/terrain_normals.h"
#include "motion_probe.h"
#include "renderer_clustered_authored.h"
#include "renderer_clustered_authored_depth.h"
#include "renderer_clustered_authored_shadow.h"
#include "renderer_clustered_authored_skinned.h"
#include "renderer_clustered_authored_skinned_depth.h"
#include "renderer_clustered_authored_skinned_shadow.h"
#include "renderer_composite.h"
#include "renderer_compute_skinning.h"
#include "renderer_flat.h"
#include "renderer_motion.h"
#include "renderer_motion_computed.h"
#include "renderer_motion_skinned.h"
#include "renderer_output.h"
#include "renderer_shadow.h"
#include "skinned_bar.h"

#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstdlib>

// The oracle draws the same mesh posed on the CPU by TrySkinVertex through the rigid programs. Both paths share the
// rasterizer and the fragment stage, so any difference beyond rounding comes from the skinned vertex stage.
namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;
constexpr uint32 SIZE = 192;
constexpr usize CHANNELS = 4;
constexpr usize PIXELS = usize{SIZE} * SIZE;
constexpr uint64 TIMEOUT = 60 * time::NANOSECONDS_PER_SECOND;
constexpr uint32 SHADOW_SIZE = 256;
constexpr uint32 OBJECT_CAPACITY = 32;
/// RGBA8 codes two paths may differ by through float rounding.
constexpr int32 COLOR_TOLERANCE_CODES = 2;
/// Pixels along silhouettes may change coverage when a vertex rounds differently.
constexpr usize MAX_COVERAGE_PIXELS = 12;
/// Motion tolerance in pixels, above the probe's encoding and half-float steps.
constexpr float32 MOTION_TOLERANCE_PIXELS = 0.05F;
using Image = Array<uint8>;

bool IsAccepted(Status status)
{
    return status == Status::Ready || status == Status::Pending;
}
template <typename Poll>
void Wait(rhi::DeviceHandle device, Status status, const Poll& poll)
{
    REQUIRE(IsAccepted(status) == true);
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT)
    {
        threading::YieldThread();
        REQUIRE(rhi::PollLifetime(device) == Status::Ready);
        status = poll();
    }
    REQUIRE(status == Status::Ready);
}

struct Stage final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rr::Renderer Renderer;
    rr::MaterialProgram Rigid;
    rr::MaterialProgram Skinned;
    rhi::TextureHandle Color;
    rhi::TextureHandle Motion;
    rhi::TextureHandle Packed;
    rhi::TextureHandle Relief;
    rhi::RasterPipelineHandle ProbePipeline;
    rhi::BindingSetHandle ProbeBindings;
    rhi::BufferHandle ProbeIndices;
    rr::LightClusterDescription Clusters;

    bool HasCompute = false;
    /// False when the device cannot run compute skinning; the stage is then unusable. Cases that also cover the
    /// raster path return, because a skip in one generated variant marks the whole case skipped.
    bool IsSupported = true;

    explicit Stage(bool shouldCompute = false) : HasCompute(shouldCompute)
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = SIZE, .Height = SIZE }, description, Device, Surface);
        if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("[capability-unavailable:portable-raster] No raster adapter");
        }
        REQUIRE(started == rhi::DeviceStatus::Ready);
        rhi::DeviceInfo info;
        REQUIRE(rhi::GetDeviceInfo(Device, info) == rhi::DeviceStatus::Ready);
        if (info.Profile.RasterStorage.MaxVertexStorageBuffers < 3)
        {
            SKIP("[capability-unavailable:vertex-storage-buffers] Skinning reads three vertex storage buffers");
        }
        rr::Limits limits;
        limits.Snapshots = OBJECT_CAPACITY;
        limits.Views = OBJECT_CAPACITY;
        limits.Meshes = OBJECT_CAPACITY;
        limits.Materials = OBJECT_CAPACITY;
        Wait(Device,
             Renderer.Initialize(Device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment(), limits),
             [&] { return Renderer.Poll(); });
        Wait(Device,
             Renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()),
             [&] { return Renderer.PollViews(); });
        Wait(Device,
             Renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                         shaders::renderer_output::Fragment(),
                                         shaders::renderer_shadow::Fragment()),
             [&] { return Renderer.PollLighting(); });
        if (HasCompute == true)
        {
            const Status created = Renderer.InitializeComputeSkinning(shaders::renderer_compute_skinning::Compute());
            if (created == Status::Unsupported)
            {
                IsSupported = false;
                return;
            }
            Wait(Device, created, [&] { return Renderer.PollComputeSkinning(); });
        }
        const rhi::RasterShaderDescription skinnedMotion = HasCompute == true
                                                               ? shaders::renderer_motion_computed::Vertex()
                                                               : shaders::renderer_motion_skinned::Vertex();
        Wait(Device,
             Renderer.InitializeMotion(shaders::renderer_motion::Vertex(),
                                       shaders::renderer_motion::Fragment(),
                                       &skinnedMotion),
             [&] { return Renderer.PollMotion(); });
        const rhi::RasterShaderDescription rigidDepth = shaders::renderer_clustered_authored_depth::Fragment();
        const rhi::RasterShaderDescription skinnedDepth =
            shaders::renderer_clustered_authored_skinned_depth::Fragment();
        Wait(Device,
             Renderer.PrewarmLitProgram(shaders::renderer_clustered_authored::Vertex(),
                                        shaders::renderer_clustered_authored::Fragment(),
                                        shaders::renderer_clustered_authored_shadow::Fragment(),
                                        Rigid,
                                        &rigidDepth),
             [&] { return Renderer.GetStatus(Rigid); });
        Wait(Device,
             Renderer.PrewarmLitProgram(shaders::renderer_clustered_authored_skinned::Vertex(),
                                        shaders::renderer_clustered_authored_skinned::Fragment(),
                                        shaders::renderer_clustered_authored_skinned_shadow::Fragment(),
                                        Skinned,
                                        &skinnedDepth),
             [&] { return Renderer.GetStatus(Skinned); });
        if (HasCompute == true)
        {
            Skinned = Rigid;
        }
        createTarget(rhi::RasterFormat::Rgba8Unorm, Color);
        createTarget(rhi::RasterFormat::Rgba16Float, Motion);
        createTarget(rhi::RasterFormat::Rgba8Unorm, Packed);
        // Tangent-space normals leaning along the tangent, so the image depends on the skinned tangent too.
        constexpr StaticArray<uint8, 4> LEAN{{200, 128, 255, 255}};
        Wait(Device,
             rhi::CreateTexture(Device, {1, 1, rhi::RasterFormat::Rgba8Unorm}, {{LEAN.GetData(), 4}, 4}, Relief),
             [&] { return rhi::GetStatus(Device, Relief); });
        createProbe();
        Clusters.Bounds = {{-10, -10, -10}, {10, 10, 10}};
    }
    ~Stage()
    {
        Renderer.Reset();
        rhi::Shutdown();
    }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    rr::Mesh CreateBar(const SkinnedBar& bar, bool isSkinned)
    {
        rr::MeshDescription description{bar.Positions.GetData(),
                                        bar.Positions.GetSize(),
                                        bar.Indices.GetData(),
                                        bar.Indices.GetSize()};
        description.Normals = bar.Normals.GetData();
        description.Texcoords = bar.Uvs.GetData();
        description.Tangents = {bar.Tangents.GetData(), bar.Tangents.GetSize()};
        if (isSkinned == true)
        {
            description.SkinInfluences = {bar.Influences.GetData(), bar.Influences.GetSize()};
            description.SkinPaletteSize = BAR_PALETTE_SIZE;
        }
        rr::Mesh mesh;
        Wait(Device, Renderer.CreateMesh(description, mesh), [&] { return Renderer.GetStatus(mesh); });
        return mesh;
    }
    rr::SkinPose CreatePose(rr::Mesh mesh, const BarPalette& palette, const BarPalette* previousOrNull = nullptr)
    {
        rr::SkinPoseDescription description{{palette.GetData(), palette.GetSize()}};
        if (previousOrNull != nullptr && HasCompute == true)
        {
            description.PreviousPose = CreatePose(mesh, *previousOrNull);
        }
        else if (previousOrNull != nullptr)
        {
            description.PreviousPalette = {previousOrNull->GetData(), previousOrNull->GetSize()};
        }
        rr::SkinPose pose;
        Wait(Device, Renderer.CreateSkinPose(mesh, description, pose), [&] { return Renderer.GetStatus(pose); });
        if (HasCompute == true)
        {
            if (previousOrNull != nullptr)
            {
                REQUIRE(Renderer.Release(description.PreviousPose) == Status::Ready);
            }
            SubmitFrame([&] {
                REQUIRE(Renderer.EncodeSkinning(pose, Surface) == Status::Ready);
                CHECK(Renderer.EncodeSkinning(pose, Surface) == Status::InvalidState);
            });
        }
        return pose;
    }
    static rr::DirectLight MakeSun()
    {
        rr::DirectLight sun;
        sun.SourceId = 1;
        sun.Intensity = 3;
        sun.Direction = {-0.6F, -0.7F, -0.4F};
        return sun;
    }
    rr::MaterialVersion CreateMaterial(rr::MaterialProgram program,
                                       rr::ShadowAtlas atlas = {},
                                       rr::MaterialAlpha alpha = rr::MaterialAlpha::Opaque)
    {
        const rr::DirectLight sun = MakeSun();
        rr::LitMaterialDescription description;
        description.Surface.Tint = {0.8F, 0.6F, 0.4F, 1};
        description.Surface.Alpha = alpha;
        description.SurfaceMap = Relief;
        description.AreAuthoredInputsEnabled = true;
        description.EnvironmentIrradiance = {0.3F, 0.3F, 0.4F};
        description.Lights = &sun;
        description.LightCount = 1;
        description.Clusters = &Clusters;
        description.Shadows = atlas;
        rr::MaterialVersion material;
        rr::LightSelection selection;
        Wait(Device, Renderer.CreateLitMaterial(program, description, material, selection), [&] {
            return Renderer.GetStatus(material);
        });
        return material;
    }
    rr::Snapshot CreateSnapshot(const rr::SceneItem* items, usize count)
    {
        rr::Snapshot snapshot;
        REQUIRE(Renderer.CreateSnapshot(items, count, snapshot) == Status::Ready);
        return snapshot;
    }
    rr::PreparedView PrepareView(rr::Snapshot snapshot, const rr::ViewDescription& view, rr::ViewReport& outReport)
    {
        rr::PreparedView prepared;
        Wait(Device, Renderer.PrepareView(snapshot, view, prepared, outReport), [&] {
            return Renderer.GetStatus(prepared);
        });
        return prepared;
    }
    template <typename Record>
    void SubmitFrame(const Record& record)
    {
        REQUIRE(rhi::BeginFrame(Device, Surface) == rhi::DeviceStatus::Ready);
        record();
        rhi::SubmissionToken token;
        REQUIRE(rhi::EndFrame(Device, token) == Status::Ready);
        Wait(Device, rhi::GetStatus(Device, token), [&] { return rhi::GetStatus(Device, token); });
    }
    Image Draw(rr::PreparedView prepared, bool hasDepthPrepass = false)
    {
        SubmitFrame([&] {
            rhi::RasterPassDescription pass;
            pass.Color = Color;
            if (hasDepthPrepass == true)
            {
                pass.DepthStore = rhi::RasterStore::Store;
                REQUIRE(Renderer.DrawDepthView(prepared, pass) == Status::Ready);
                pass.DepthLoad = rhi::RasterLoad::Load;
            }
            REQUIRE(Renderer.DrawView(prepared, pass) == Status::Ready);
        });
        return Read(Color);
    }
    Image DrawMotion(rr::PreparedView prepared, bool shouldRelease = false)
    {
        REQUIRE(rhi::BeginFrame(Device, Surface) == rhi::DeviceStatus::Ready);
        {
            rhi::RasterPassDescription pass;
            pass.Color = Motion;
            // Background: marked in z, with no history.
            pass.Clear[2] = 1;
            pass.Clear[3] = 0;
            REQUIRE(Renderer.DrawMotionView(prepared, pass) == Status::Ready);
            REQUIRE(rhi::BeginRasterPass(Device, { .Color = Packed }) == Status::Ready);
            rhi::RasterDraw draw;
            draw.Pipeline = ProbePipeline;
            draw.Bindings = ProbeBindings;
            draw.Indices = ProbeIndices;
            draw.IndexCount = 3;
            draw.VertexCount = 3;
            REQUIRE(rhi::DrawIndexed(Device, draw) == Status::Ready);
        }
        rhi::SubmissionToken token;
        REQUIRE(rhi::EndFrame(Device, token) == Status::Ready);
        if (shouldRelease == true)
        {
            // The final GPU reader must own both streams after all public owners are gone.
            REQUIRE(Renderer.Release(prepared) == Status::Ready);
        }
        Wait(Device, rhi::GetStatus(Device, token), [&] { return rhi::GetStatus(Device, token); });
        return Read(Packed);
    }
    Image Read(rhi::TextureHandle texture)
    {
        Image pixels;
        REQUIRE(pixels.TryResize(PIXELS * CHANNELS) == true);
        rhi::ReadbackTicket ticket;
        Wait(Device, rhi::RequestTextureReadback(Device, texture, {0, 0, 0, SIZE, SIZE}, SIZE * CHANNELS, ticket), [&] {
            return rhi::GetStatus(Device, ticket);
        });
        REQUIRE(rhi::CopyReadback(Device, ticket, pixels.GetData(), pixels.GetSize()) == Status::Ready);
        REQUIRE(rhi::Release(Device, ticket) == Status::Ready);
        return pixels;
    }

private:
    void createTarget(rhi::RasterFormat format, rhi::TextureHandle& outTexture)
    {
        Wait(Device, rhi::CreateTexture(Device, {SIZE, SIZE, format, true}, {}, outTexture), [&] {
            return rhi::GetStatus(Device, outTexture);
        });
    }
    void createProbe()
    {
        rhi::RasterShaderHandle vertex;
        rhi::RasterShaderHandle fragment;
        rhi::BindingLayoutHandle layout;
        Wait(Device, rhi::CreateRasterShader(Device, shaders::motion_probe::Vertex(), vertex), [&] {
            return rhi::GetStatus(Device, vertex);
        });
        Wait(Device, rhi::CreateRasterShader(Device, shaders::motion_probe::Fragment(), fragment), [&] {
            return rhi::GetStatus(Device, fragment);
        });
        REQUIRE(rhi::CreateBindingLayout(Device, shaders::motion_probe::Fragment().Bindings, layout) == Status::Ready);
        rhi::RasterBindingResource resource;
        REQUIRE(rhi::CreateTextureView(Device, Motion, resource.Texture) == Status::Ready);
        REQUIRE(rhi::CreateBindingSet(Device, layout, {&resource, 1}, ProbeBindings) == Status::Ready);
        rhi::RasterPipelineDescription description;
        description.Vertex = vertex;
        description.Fragment = fragment;
        description.Layout = layout;
        description.Target = rhi::RasterTarget::Rgba8Unorm;
        Wait(Device, rhi::CreateRasterPipeline(Device, description, ProbePipeline), [&] {
            return rhi::GetStatus(Device, ProbePipeline);
        });
        constexpr StaticArray<uint16, 4> INDICES{{0, 1, 2, 0}};
        REQUIRE(rhi::CreateBuffer(Device,
                                  { .Role = rhi::BufferRole::Index16, .Size = sizeof(INDICES) },
                                  {reinterpret_cast<const uint8*>(INDICES.GetData()), sizeof(INDICES)},
                                  ProbeIndices) == Status::Ready);
    }
};
rr::ViewDescription MakeCamera(bool isReverse, float32 eyeX = 0.4F)
{
    math::Matrix4 projection;
    math::Matrix4 camera;
    const math::Vector3 eye{eyeX, 0.9F, 2.4F};
    const math::Vector3 target{0, 0.45F, 0};
    REQUIRE(math::TryPerspectiveReverseZ(0.8F, 1, 0.1F, 20, projection) == math::MathStatus::Success);
    REQUIRE(math::TryLookAt(eye, target, {0, 1, 0}, camera) == math::MathStatus::Success);
    if (isReverse == false)
    {
        for (math::Vector4& column : projection.Columns)
        {
            column.Z = column.W - column.Z;
        }
    }
    rr::ViewDescription view;
    view.WorldToClip = projection * camera;
    view.CameraPosition = eye;
    view.CameraForward = target - eye;
    view.Depth = isReverse == true ? rr::DepthConvention::ReverseZ : rr::DepthConvention::Conventional;
    return view;
}
math::Affine3 MakeObjectTransform()
{
    math::Affine3 transform;
    transform.Columns[0] = {0.9F, 0, -0.3F};
    transform.Columns[1] = {0, 0.8F, 0};
    transform.Columns[2] = {0.3F, 0, 1.1F};
    transform.Translation = {0.1F, 0.05F, -0.2F};
    return transform;
}
struct Difference final
{
    usize Pixels = 0; ///< Pixels beyond COLOR_TOLERANCE_CODES.
    int32 Largest = 0;
};
Difference CompareImages(const Image& a, const Image& b)
{
    Difference difference;
    for (usize pixel = 0; pixel < PIXELS; ++pixel)
    {
        int32 largest = 0;
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            const usize index = pixel * CHANNELS + channel;
            largest = math::Max(largest, std::abs(static_cast<int32>(a[index]) - static_cast<int32>(b[index])));
        }
        difference.Largest = math::Max(difference.Largest, largest);
        difference.Pixels += largest > COLOR_TOLERANCE_CODES ? 1 : 0;
    }
    return difference;
}
usize CountCovered(const Image& image)
{
    usize covered = 0;
    for (usize pixel = 0; pixel < PIXELS; ++pixel)
    {
        covered += image[pixel * CHANNELS] != 0 ? 1 : 0;
    }
    return covered;
}
struct MotionTexel final
{
    math::Vector2 OffsetUv;
    bool IsBackground = false;
    bool HasHistory = false;
};
MotionTexel DecodeMotion(const Image& packed, usize pixel)
{
    constexpr uint32 FLAG = 0x8000;
    constexpr float32 SCALE = 32767;
    const uint8* bytes = packed.GetData() + pixel * CHANNELS;
    const uint32 x = static_cast<uint32>(bytes[0]) * 256 + bytes[1];
    const uint32 y = static_cast<uint32>(bytes[2]) * 256 + bytes[3];
    return {
        {static_cast<float32>(x & (FLAG - 1)) / SCALE * 2 - 1, static_cast<float32>(y & (FLAG - 1)) / SCALE * 2 - 1},
        (x & FLAG) != 0,
        (y & FLAG) != 0};
}
struct OracleTexel final
{
    float32 Depth = 2;
    math::Vector2 OffsetUv;
};
// Rasterize the posed bar on the CPU with perspective-correct previous positions.
Array<OracleTexel> ComputeExpectedMotion(const SkinnedBar& current,
                                         const SkinnedBar& previous,
                                         const math::Matrix4& meshToClip,
                                         const math::Matrix4& previousMeshToClip)
{
    Array<OracleTexel> texels;
    REQUIRE(texels.TryResize(PIXELS) == true);
    for (usize triangle = 0; triangle < current.Indices.GetSize(); triangle += 3)
    {
        StaticArray<math::Vector4, 3> clip{};
        StaticArray<math::Vector4, 3> previousClip{};
        StaticArray<math::Vector2, 3> screen{};
        for (usize corner = 0; corner < 3; ++corner)
        {
            const uint32 index = current.Indices[triangle + corner];
            const math::Vector3& p = current.Positions[index];
            const math::Vector3& q = previous.Positions[index];
            clip[corner] = meshToClip * math::Vector4{p.X, p.Y, p.Z, 1};
            previousClip[corner] = previousMeshToClip * math::Vector4{q.X, q.Y, q.Z, 1};
            screen[corner] = {(clip[corner].X / clip[corner].W * 0.5F + 0.5F) * SIZE,
                              (0.5F - clip[corner].Y / clip[corner].W * 0.5F) * SIZE};
        }
        const auto edge = [](math::Vector2 a, math::Vector2 b, math::Vector2 p) {
            return (b.X - a.X) * (p.Y - a.Y) - (b.Y - a.Y) * (p.X - a.X);
        };
        const float32 area = edge(screen[0], screen[1], screen[2]);
        if (area == 0)
        {
            continue;
        }
        for (usize pixel = 0; pixel < PIXELS; ++pixel)
        {
            const usize column = pixel % SIZE;
            const usize row = pixel / SIZE;
            const math::Vector2 center{static_cast<float32>(column) + 0.5F, static_cast<float32>(row) + 0.5F};
            const StaticArray<float32, 3> weights{edge(screen[1], screen[2], center) / area,
                                                  edge(screen[2], screen[0], center) / area,
                                                  edge(screen[0], screen[1], center) / area};
            if (weights[0] < 0 || weights[1] < 0 || weights[2] < 0)
            {
                continue;
            }
            float32 depth = 0;
            math::Vector3 was{};
            for (usize corner = 0; corner < 3; ++corner)
            {
                const float32 weight = weights[corner] / clip[corner].W;
                depth += weights[corner] * clip[corner].Z / clip[corner].W;
                was = was +
                      math::Vector3{previousClip[corner].X, previousClip[corner].Y, previousClip[corner].W} * weight;
            }
            if (depth < texels[pixel].Depth)
            {
                const math::Vector2 previousUv{was.X / was.Z * 0.5F + 0.5F, 0.5F - was.Y / was.Z * 0.5F};
                texels[pixel] = {depth, {previousUv.X - center.X / SIZE, previousUv.Y - center.Y / SIZE}};
            }
        }
    }
    return texels;
}
} // namespace

TEST_CASE("Skinned lighting matches the CPU-posed mesh", "[renderer][gpu][skinning]")
{
    Stage stage(GENERATE(false, true));
    if (stage.IsSupported == false)
    {
        return;
    }
    const bool isReverse = GENERATE(false, true);
    const SkinnedBar bar = MakeSkinnedBar();
    const rr::Mesh skinnedMesh = stage.CreateBar(bar, true);
    const rr::MaterialVersion rigidMaterial = stage.CreateMaterial(stage.Rigid);
    const rr::MaterialVersion skinnedMaterial = stage.CreateMaterial(stage.Skinned);
    Image bindImage;
    // Identity first: the bind pose must reconstruct the undeformed mesh.
    const StaticArray<BarPalette, 3> palettes{BarPalette{},
                                              MakeBarPalette({ .BendRadians = 1.2F }),
                                              MakeBarPalette({ .BendRadians = -0.9F, .Squash = 0.4F })};
    for (usize i = 0; i < palettes.GetSize(); ++i)
    {
        CAPTURE(i, isReverse);
        rr::SceneItem skinned;
        skinned.SourceId = 1;
        skinned.Transform = MakeObjectTransform();
        rr::SceneItem posed = skinned;
        skinned.Geometry = skinnedMesh;
        skinned.Skin = stage.CreatePose(skinnedMesh, palettes[i]);
        skinned.Surface = skinnedMaterial;
        posed.Geometry = stage.CreateBar(i == 0 ? bar : PoseBar(bar, palettes[i]), false);
        posed.Surface = rigidMaterial;
        rr::ViewReport skinnedReport;
        rr::ViewReport posedReport;
        const rr::ViewDescription camera = MakeCamera(isReverse);
        const Image actual = stage.Draw(stage.PrepareView(stage.CreateSnapshot(&skinned, 1), camera, skinnedReport));
        const Image expected = stage.Draw(stage.PrepareView(stage.CreateSnapshot(&posed, 1), camera, posedReport));
        CHECK(skinnedReport.Visible == 1);
        CHECK(CountCovered(expected) > PIXELS / 50);
        const Difference difference = CompareImages(actual, expected);
        CAPTURE(difference.Largest);
        CHECK(difference.Pixels <= MAX_COVERAGE_PIXELS);
        const Image prepassed =
            stage.Draw(stage.PrepareView(stage.CreateSnapshot(&skinned, 1), camera, skinnedReport), true);
        CHECK(CompareImages(actual, prepassed).Pixels == 0);
        if (i == 0)
        {
            bindImage = actual;
        }
        else
        {
            CHECK(CompareImages(actual, bindImage).Pixels > PIXELS / 100);
        }
    }
}
TEST_CASE("Skinned casters shadow like the CPU-posed mesh", "[renderer][gpu][skinning]")
{
    Stage stage(GENERATE(false, true));
    if (stage.IsSupported == false)
    {
        return;
    }
    const rr::MaterialAlpha alpha = GENERATE(rr::MaterialAlpha::Opaque, rr::MaterialAlpha::Masked);
    const SkinnedBar bar = MakeSkinnedBar();
    const BarPalette palette = MakeBarPalette({ .BendRadians = 1.2F });
    const rr::Mesh skinnedMesh = stage.CreateBar(bar, true);
    const StaticArray<math::Vector3, 4> floorPositions{{{-2, 0, -2}, {-2, 0, 2}, {2, 0, 2}, {2, 0, -2}}};
    const StaticArray<math::Vector3, 4> floorNormals{{{0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}}};
    const StaticArray<math::Vector4, 4> floorTangents{{{1, 0, 0, 1}, {1, 0, 0, 1}, {1, 0, 0, 1}, {1, 0, 0, 1}}};
    const StaticArray<math::Vector2, 4> floorUvs{};
    const StaticArray<uint32, 6> floorIndices{0, 1, 2, 0, 2, 3};
    rr::MeshDescription floorDescription{floorPositions.GetData(), 4, floorIndices.GetData(), 6};
    floorDescription.Normals = floorNormals.GetData();
    floorDescription.Tangents = {floorTangents.GetData(), 4};
    floorDescription.Texcoords = floorUvs.GetData();
    rr::Mesh floorMesh;
    REQUIRE(stage.Renderer.CreateMesh(floorDescription, floorMesh) == Status::Ready);
    Image images[2];
    for (const bool isSkinned : {false, true})
    {
        rr::SceneItem caster;
        caster.SourceId = 1;
        caster.Geometry = isSkinned == true ? skinnedMesh : stage.CreateBar(PoseBar(bar, palette), false);
        caster.Surface = stage.CreateMaterial(isSkinned == true ? stage.Skinned : stage.Rigid, {}, alpha);
        if (isSkinned == true)
        {
            caster.Skin = stage.CreatePose(skinnedMesh, palette);
        }
        StaticArray<rr::SceneItem, 2> items{caster, {}};
        items[1].SourceId = 2;
        items[1].Geometry = floorMesh;
        items[1].Surface = stage.CreateMaterial(stage.Rigid);
        // The atlas applies only to views of the same casters, so it covers the whole scene.
        const rr::Snapshot casters = stage.CreateSnapshot(items.GetData(), 2);
        rr::ShadowRegion region;
        region.Light = Stage::MakeSun();
        region.Interior = {1, 1, SHADOW_SIZE - 2, SHADOW_SIZE - 2};
        REQUIRE(rr::BuildDirectionalShadowMatrix({{-1.5F, -0.1F, -1.5F}, {1.5F, 1.2F, 1.5F}},
                                                 region.Light.Direction,
                                                 SHADOW_SIZE - 2,
                                                 region.WorldToClip) == Status::Ready);
        rr::ShadowAtlas atlas;
        Wait(stage.Device,
             stage.Renderer.PrepareShadowAtlas(casters, {SHADOW_SIZE, SHADOW_SIZE, &region, 1}, atlas),
             [&] { return stage.Renderer.GetStatus(atlas); });
        stage.SubmitFrame([&] { REQUIRE(stage.Renderer.DrawShadowAtlas(atlas) == Status::Ready); });
        rr::ViewReport report;
        const Image lit =
            stage.Draw(stage.PrepareView(stage.CreateSnapshot(items.GetData(), 2), MakeCamera(true), report));
        items[1].Surface = stage.CreateMaterial(stage.Rigid, atlas);
        images[isSkinned == true ? 1 : 0] =
            stage.Draw(stage.PrepareView(stage.CreateSnapshot(items.GetData(), 2), MakeCamera(true), report));
        CHECK(report.ShadowFallbacks == 0);
        // The bar must darken the floor, or matching images would prove nothing.
        CHECK(CompareImages(lit, images[isSkinned == true ? 1 : 0]).Pixels > PIXELS / 100);
    }
    const Difference difference = CompareImages(images[0], images[1]);
    CAPTURE(difference.Largest);
    CHECK(difference.Pixels <= MAX_COVERAGE_PIXELS);
}
TEST_CASE("Motion vectors follow the previous palette, transform and camera", "[renderer][gpu][skinning]")
{
    Stage stage(GENERATE(false, true));
    if (stage.IsSupported == false)
    {
        return;
    }
    const bool isReverse = GENERATE(false, true);
    const bool isSkinned = GENERATE(false, true);
    CAPTURE(isReverse, isSkinned);
    const SkinnedBar bar = MakeSkinnedBar();
    const BarPalette palette = MakeBarPalette({ .BendRadians = 1.0F, .Squash = 0.6F });
    const BarPalette previousPalette = MakeBarPalette({ .BendRadians = 0.8F, .Squash = 0.7F });
    const SkinnedBar posed = PoseBar(bar, palette);
    // A rigid mesh keeps its shape, so only its transform and the camera move it.
    const SkinnedBar previous = isSkinned == true ? PoseBar(bar, previousPalette) : posed;
    rr::SceneItem item;
    item.SourceId = 1;
    item.Transform = MakeObjectTransform();
    item.PreviousTransform = item.Transform;
    item.PreviousTransform.Translation.Y -= 0.04F;
    item.HasPreviousTransform = true;
    item.Geometry = stage.CreateBar(isSkinned == true ? bar : posed, isSkinned);
    item.Surface = stage.CreateMaterial(isSkinned == true ? stage.Skinned : stage.Rigid);
    if (isSkinned == true)
    {
        item.Skin = stage.CreatePose(item.Geometry, palette, &previousPalette);
    }
    rr::ViewDescription camera = MakeCamera(isReverse);
    camera.ShouldPrepareMotion = true;
    camera.HasPreviousCamera = true;
    camera.PreviousWorldToClip = MakeCamera(isReverse, 0.45F).WorldToClip;
    rr::ViewReport report;
    rr::Snapshot snapshot = stage.CreateSnapshot(&item, 1);
    const rr::PreparedView view = stage.PrepareView(snapshot, camera, report);
    REQUIRE(stage.Renderer.Release(snapshot) == Status::Ready);
    if (isSkinned == true)
    {
        REQUIRE(stage.Renderer.Release(item.Skin) == Status::Ready);
    }
    const Image packed = stage.DrawMotion(view, true);
    const rr::ViewDescription conventional = MakeCamera(false);
    const Array<OracleTexel> expected =
        ComputeExpectedMotion(posed,
                              previous,
                              conventional.WorldToClip * math::ToMatrix4(item.Transform),
                              MakeCamera(false, 0.45F).WorldToClip * math::ToMatrix4(item.PreviousTransform));
    usize covered = 0;
    usize wrong = 0;
    usize coverageChanges = 0;
    float32 largest = 0;
    float32 fastest = 0;
    for (usize pixel = 0; pixel < PIXELS; ++pixel)
    {
        const MotionTexel actual = DecodeMotion(packed, pixel);
        const bool isCovered = expected[pixel].Depth <= 1;
        if (isCovered == actual.IsBackground)
        {
            ++coverageChanges;
            continue;
        }
        if (isCovered == false)
        {
            continue;
        }
        ++covered;
        REQUIRE(actual.HasHistory == true);
        const float32 error = math::Max(math::Abs(actual.OffsetUv.X - expected[pixel].OffsetUv.X),
                                        math::Abs(actual.OffsetUv.Y - expected[pixel].OffsetUv.Y)) *
                              SIZE;
        largest = math::Max(largest, error);
        wrong += error > MOTION_TOLERANCE_PIXELS ? 1 : 0;
        fastest =
            math::Max(fastest,
                      math::Max(math::Abs(expected[pixel].OffsetUv.X), math::Abs(expected[pixel].OffsetUv.Y)) * SIZE);
    }
    CAPTURE(covered, wrong, coverageChanges, largest, fastest);
    CHECK(covered > PIXELS / 50);
    CHECK(fastest > 2);
    CHECK(wrong <= MAX_COVERAGE_PIXELS);
    CHECK(coverageChanges <= MAX_COVERAGE_PIXELS);
}
TEST_CASE("Motion history ends when the camera, transform or palette has none", "[renderer][gpu][skinning]")
{
    Stage stage(GENERATE(false, true));
    if (stage.IsSupported == false)
    {
        return;
    }
    const SkinnedBar bar = MakeSkinnedBar();
    const BarPalette palette = MakeBarPalette({ .BendRadians = 1.0F });
    const BarPalette previousPalette = MakeBarPalette({ .BendRadians = 0.7F });
    const rr::Mesh mesh = stage.CreateBar(bar, true);
    const rr::MaterialVersion material = stage.CreateMaterial(stage.Skinned);
    for (const usize missing : {usize{0}, usize{1}, usize{2}})
    {
        CAPTURE(missing);
        rr::SceneItem item;
        item.SourceId = 1;
        item.Geometry = mesh;
        item.Surface = material;
        item.HasPreviousTransform = missing != 0;
        item.Skin = stage.CreatePose(mesh, palette, missing == 1 ? nullptr : &previousPalette);
        rr::ViewDescription camera = MakeCamera(true);
        camera.ShouldPrepareMotion = true;
        camera.HasPreviousCamera = missing != 2;
        camera.PreviousWorldToClip = camera.WorldToClip;
        rr::ViewReport report;
        const Image packed = stage.DrawMotion(stage.PrepareView(stage.CreateSnapshot(&item, 1), camera, report));
        usize covered = 0;
        usize usable = 0;
        for (usize pixel = 0; pixel < PIXELS; ++pixel)
        {
            const MotionTexel texel = DecodeMotion(packed, pixel);
            covered += texel.IsBackground == false ? 1 : 0;
            usable += texel.HasHistory == true ? 1 : 0;
        }
        CHECK(covered > PIXELS / 50);
        CHECK(usable == 0);
    }
}
TEST_CASE("Skinned items follow their pose's bounds and reject mismatched poses", "[renderer][gpu][skinning]")
{
    Stage stage(GENERATE(false, true));
    if (stage.IsSupported == false)
    {
        return;
    }
    const SkinnedBar bar = MakeSkinnedBar();
    const rr::Mesh mesh = stage.CreateBar(bar, true);
    const rr::Mesh other = stage.CreateBar(bar, true);
    const rr::Mesh rigidMesh = stage.CreateBar(bar, false);
    const rr::MaterialVersion skinnedMaterial = stage.CreateMaterial(stage.Skinned);
    const rr::MaterialVersion rigidMaterial = stage.CreateMaterial(stage.Rigid);
    BarPalette away;
    for (math::Affine3& entry : away)
    {
        entry.Translation = {0, 0, 50};
    }
    rr::SceneItem item;
    item.SourceId = 1;
    item.Geometry = mesh;
    item.Surface = skinnedMaterial;
    item.Skin = stage.CreatePose(mesh, away);
    // The pose carries the bar behind the camera although its bind box is in view.
    rr::ViewReport report;
    static_cast<void>(stage.PrepareView(stage.CreateSnapshot(&item, 1), MakeCamera(true), report));
    CHECK(report.Visible == 0);
    // And back: a transform out of view with a pose that returns the bar.
    item.Transform.Translation = {0, 0, 50};
    for (math::Affine3& entry : away)
    {
        entry.Translation = {0, 0, -50};
    }
    item.Skin = stage.CreatePose(mesh, away);
    static_cast<void>(stage.PrepareView(stage.CreateSnapshot(&item, 1), MakeCamera(true), report));
    CHECK(report.Visible == 1);

    const auto snapshot = [&stage](const rr::SceneItem& candidate) {
        rr::Snapshot output;
        return stage.Renderer.CreateSnapshot(&candidate, 1, output);
    };
    rr::SceneItem wrong = item;
    wrong.Skin = {};
    CHECK(snapshot(wrong) == Status::InvalidDescription);
    wrong = item;
    wrong.Skin = stage.CreatePose(other, BarPalette{});
    CHECK(snapshot(wrong) == Status::InvalidDescription);
    wrong = item;
    if (stage.HasCompute == false)
    {
        wrong.Surface = rigidMaterial;
        CHECK(snapshot(wrong) == Status::InvalidDescription);
    }
    wrong = item;
    wrong.Geometry = rigidMesh;
    CHECK(snapshot(wrong) == Status::InvalidDescription);
    wrong = item;
    wrong.LodGeometry = other;
    CHECK(snapshot(wrong) == Status::InvalidDescription);
    wrong = item;
    wrong.LodSkin = item.Skin;
    CHECK(snapshot(wrong) == Status::InvalidDescription);
    wrong = item;
    wrong.Pass = rr::Layer::Overlay;
    CHECK(IsAccepted(snapshot(wrong)) == false);

    rr::SkinPose rejected;
    const BarPalette palette;
    CHECK(stage.Renderer.CreateSkinPose(rigidMesh, {{palette.GetData(), 3}}, rejected) == Status::InvalidDescription);
    CHECK(stage.Renderer.CreateSkinPose(mesh, {{palette.GetData(), 2}}, rejected) == Status::InvalidDescription);
    CHECK(stage.Renderer.CreateSkinPose(mesh, {{palette.GetData(), 3}, {palette.GetData(), 2}}, rejected) ==
          Status::InvalidDescription);
    // A released pose stays alive for the snapshot that holds it, and its handle goes stale.
    const rr::Snapshot held = stage.CreateSnapshot(&item, 1);
    rr::SkinPose released = item.Skin;
    REQUIRE(stage.Renderer.Release(released) == Status::Ready);
    CHECK(stage.Renderer.GetStatus(item.Skin) == Status::InvalidHandle);
    CHECK(snapshot(item) == Status::InvalidHandle);
    CHECK(CountCovered(stage.Draw(stage.PrepareView(held, MakeCamera(true), report))) > PIXELS / 50);
}
TEST_CASE("A skinned level switch keeps the pose, the motion and the bounds", "[renderer][gpu][skinning]")
{
    Stage stage(GENERATE(false, true));
    if (stage.IsSupported == false)
    {
        return;
    }
    const SkinnedBar bar = MakeSkinnedBar();
    // The coarse level numbers its palette in reverse, as a separately cooked level may.
    SkinnedBar coarse = bar;
    for (rr::SkinInfluence& influence : coarse.Influences)
    {
        for (uint16& entry : influence.Palette)
        {
            entry = static_cast<uint16>(BAR_PALETTE_SIZE - 1 - entry);
        }
    }
    const auto reverse = [](const BarPalette& palette) { return BarPalette{palette[2], palette[1], palette[0]}; };
    const BarPalette palette = MakeBarPalette({ .BendRadians = 1.1F, .Squash = 0.7F });
    const BarPalette previousPalette = MakeBarPalette({ .BendRadians = 0.9F, .Squash = 0.7F });
    const BarPalette coarsePalette = reverse(palette);
    const BarPalette coarsePrevious = reverse(previousPalette);
    rr::SceneItem item;
    item.SourceId = 1;
    item.Geometry = stage.CreateBar(bar, true);
    item.LodGeometry = stage.CreateBar(coarse, true);
    item.Surface = stage.CreateMaterial(stage.Skinned);
    item.Skin = stage.CreatePose(item.Geometry, palette, &previousPalette);
    item.LodSkin = stage.CreatePose(item.LodGeometry, coarsePalette, &coarsePrevious);
    item.HasPreviousTransform = true;
    Image colors[2];
    Image motions[2];
    for (const usize level : {usize{0}, usize{1}})
    {
        rr::SceneItem selected = item;
        rr::ViewDescription view = MakeCamera(true);
        view.EnableLod = true;
        view.LodWidth = SIZE;
        view.LodHeight = SIZE;
        view.ShouldPrepareMotion = true;
        view.HasPreviousCamera = true;
        view.PreviousWorldToClip = view.WorldToClip;
        selected.LodPixels = level == 0 ? 1.0F : 4096.0F;
        rr::ViewReport report;
        const rr::PreparedView prepared = stage.PrepareView(stage.CreateSnapshot(&selected, 1), view, report);
        CHECK(report.LodObjects == level);
        colors[level] = stage.Draw(prepared);
        motions[level] = stage.DrawMotion(prepared);
    }
    CHECK(CompareImages(colors[0], colors[1]).Pixels == 0);
    CHECK(CompareImages(motions[0], motions[1]).Pixels == 0);
}

TEST_CASE("Computed vertex frames match the CPU through the partial group and survive detachment",
          "[renderer][gpu][skinning]")
{
    namespace detail = ludus::graphics::renderer::internal;
    static_assert(BAR_VERTICES % LUDUS_SKIN_GROUP_WIDTH != 0);
    constexpr float32 POSITION_METRES = 2e-6F;
    constexpr float32 DIRECTION_ERROR = 3e-6F;
    Stage stage(true);
    if (stage.IsSupported == false)
    {
        SKIP("[capability-unavailable:compute-skinning] Use Vulkan with four compute storage bindings");
    }
    const rhi::DeviceHandle device = stage.Device;
    const SkinnedBar bar = MakeSkinnedBar();
    // Rest bends about an elbow whose bind coordinates are on the straight bar.
    const BarPalette rest = MakeBarPalette({ .BendRadians = 0.6F, .Squash = 0.75F });
    const SkinnedBar expected = PoseBar(bar, rest);
    Array<detail::SkinInfluenceRecord> influences;
    Array<math::Aabb3> bounds;
    REQUIRE(detail::EncodeSkinInfluences(bar.Influences.AsView(),
                                         bar.Positions.AsView(),
                                         BAR_PALETTE_SIZE,
                                         influences,
                                         bounds) == Status::Ready);
    Array<detail::Vertex> vertices;
    REQUIRE(vertices.TryResize(BAR_VERTICES) == true);
    for (usize i = 0; i < BAR_VERTICES; ++i)
    {
        vertices[i] = {bar.Positions[i], bar.Uvs[i], bar.Normals[i], {}, bar.Tangents[i], {}, {}};
    }
    detail::SkinPoseMesh mesh;
    mesh.Generation = 1;
    mesh.EntryBounds = bounds.AsView();
    mesh.InfluenceBytes = influences.GetSize() * sizeof(detail::SkinInfluenceRecord);
    mesh.VertexBytes = vertices.GetSize() * sizeof(detail::Vertex);
    Wait(device,
         rhi::CreateBuffer(device,
                           {rhi::BufferRole::Storage, mesh.InfluenceBytes},
                           {reinterpret_cast<const uint8*>(influences.GetData()), mesh.InfluenceBytes},
                           mesh.Influences),
         [&] { return rhi::GetStatus(device, mesh.Influences); });
    Wait(device,
         rhi::CreateBuffer(device,
                           {rhi::BufferRole::StorageVertex, mesh.VertexBytes},
                           {reinterpret_cast<const uint8*>(vertices.GetData()), mesh.VertexBytes},
                           mesh.Vertices),
         [&] { return rhi::GetStatus(device, mesh.Vertices); });
    detail::SkinPoseTable table;
    REQUIRE(table.Reserve(2) == true);
    Wait(device, table.InitializeCompute(device, shaders::renderer_compute_skinning::Compute()), [&] {
        return table.PollCompute(device);
    });
    detail::SkinPoseIdentity identity;
    const rr::SkinPoseDescription description{{rest.GetData(), rest.GetSize()}};
    Wait(device, table.Create(device, mesh, description, identity), [&] {
        return table.GetStatus(device, identity.Slot, identity.Generation);
    });
    REQUIRE(rhi::BeginFrame(device, stage.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(table.Encode(device, stage.Surface, identity) == Status::Ready);
    rhi::SubmissionToken token;
    REQUIRE(rhi::EndFrame(device, token) == Status::Ready);
    rhi::ReadbackTicket ticket;
    REQUIRE(rhi::RequestBufferReadback(device, table.GetVertices(identity.Slot), 0, mesh.VertexBytes, ticket) ==
            Status::Pending);
    // A replacement incarnation cannot inherit these vertices, even with the same palette size.
    mesh.Previous = identity;
    mesh.HasPrevious = true;
    ++mesh.Generation;
    detail::SkinPoseIdentity replacement;
    Wait(device, table.Create(device, mesh, description, replacement), [&] {
        return table.GetStatus(device, replacement.Slot, replacement.Generation);
    });
    CHECK(table.HasHistory(replacement.Slot) == false);
    table.Clear(device);
    REQUIRE(rhi::Destroy(device, mesh.Vertices) == Status::Ready);
    REQUIRE(rhi::Destroy(device, mesh.Influences) == Status::Ready);
    Wait(device, rhi::GetStatus(device, ticket), [&] { return rhi::GetStatus(device, ticket); });
    REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(vertices.GetData()), mesh.VertexBytes) ==
            Status::Ready);
    REQUIRE(rhi::Release(device, ticket) == Status::Ready);
    for (usize i = 0; i < BAR_VERTICES; ++i)
    {
        CAPTURE(i);
        CHECK(math::Length(vertices[i].Position - expected.Positions[i]) <= POSITION_METRES);
        CHECK(math::Length(vertices[i].Normal - expected.Normals[i]) <= DIRECTION_ERROR);
        CHECK(math::Length(vertices[i].Tangent - expected.Tangents[i]) <= DIRECTION_ERROR);
        CHECK(vertices[i].Tangent.W == expected.Tangents[i].W);
        CHECK(vertices[i].Uv == bar.Uvs[i]);
    }
}
