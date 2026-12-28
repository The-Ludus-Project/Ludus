// The raster environment diffuse against the reference path tracer. A flat white receiver under a uniform unit
// environment is drawn by the lit program, in LUSL and as its Slang original, into a linear target, and captured by
// CpuOracle with the same geometry, camera and environment. The reference's white-minus-black difference isolates
// the diffuse lobe that both declare: a dielectric's specular lobe does not depend on its base colour.

#include "baseline_renderer_lit.h"
#include "baseline_renderer_lit_shadow.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_shadow.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;

constexpr uint32 EXTENT = 8;
constexpr usize PIXEL_BYTES = 4;
constexpr float32 UNORM_SCALE = 255;
constexpr float32 PLANE_Z = 0.5F;
// Declared before measuring, in radiance under a unit environment: about 1% of the facing receiver's radiance. It
// covers the RGBA8 target's rounding (0.002), the reference's noise and the analytic fit's error.
constexpr float32 RADIANCE_TOLERANCE = 0.01F;

struct DeviceGuard final
{
    ~DeviceGuard()
    {
        rhi::Shutdown();
    }
};

[[nodiscard]] bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

template <typename Poll>
void WaitUntilReady(Poll poll)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    Status status = poll();
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::YieldThread();
        status = poll();
    }
    REQUIRE(status == Status::Ready);
}

/// An oblique orthographic camera whose view direction makes viewCosine with the +z receiver normal. The shear keeps
/// the receiver plane on the same pixels at every angle.
struct ObliqueCamera final
{
    math::Matrix4 WorldToClip;
    math::Vector3 ForwardWorld;
};

[[nodiscard]] ObliqueCamera MakeObliqueCamera(float32 viewCosine) noexcept
{
    const float32 shear = math::Sqrt(1 - viewCosine * viewCosine) / viewCosine;
    const float32 shearOffset = PLANE_Z * shear;
    ObliqueCamera camera;
    camera.WorldToClip = math::Matrix4::Identity();
    camera.WorldToClip.Columns[2] = {-shear, 0, -1, 0};
    camera.WorldToClip.Columns[3] = {shearOffset, 0, 1, 1};
    camera.ForwardWorld = {-shear, 0, -1};
    return camera;
}

class ReceiverFixture final
{
public:
    ReceiverFixture(rhi::DeviceHandle device, rhi::SurfaceHandle surface) : mDevice(device), mSurface(surface)
    {
        REQUIRE(mRenderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
                Status::Ready);
        REQUIRE(mRenderer.InitializeViews(shaders::renderer_composite::Vertex(),
                                          shaders::renderer_composite::Fragment()) == Status::Ready);
        REQUIRE(mRenderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                             shaders::renderer_output::Fragment(),
                                             shaders::renderer_shadow::Fragment()) == Status::Ready);
        constexpr usize BUDGET_BYTES = usize{16} << 20U;
        const rr::ReferenceRenderingOptions options
        {
            .Traversal = rr::ReferenceTraversal::CpuOracle,
            .CpuByteBudget = BUDGET_BYTES,
            .RayByteBudget = BUDGET_BYTES,
            .TilePixels = EXTENT * EXTENT,
        };
        REQUIRE(mRenderer.EnableReferenceRendering({}, options) == Status::Ready);
        REQUIRE(rhi::CreateTexture(device, {EXTENT, EXTENT, rhi::RasterFormat::Rgba8Unorm, true}, {}, mTarget) ==
                Status::Ready);
        constexpr usize VERTEX_COUNT = 4;
        constexpr usize INDEX_COUNT = 6;
        // Larger than the view, so every reference pixel footprint stays on the receiver.
        constexpr StaticArray<math::Vector3, VERTEX_COUNT> POSITIONS_WORLD{
            {{-2, -2, PLANE_Z}, {2, -2, PLANE_Z}, {2, 2, PLANE_Z}, {-2, 2, PLANE_Z}}};
        constexpr StaticArray<math::Vector3, VERTEX_COUNT> NORMALS_WORLD{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
        constexpr StaticArray<uint32, INDEX_COUNT> INDICES{{0, 1, 2, 0, 2, 3}};
        rr::MeshDescription mesh{POSITIONS_WORLD.GetData(), VERTEX_COUNT, INDICES.GetData(), INDEX_COUNT};
        mesh.Normals = NORMALS_WORLD.GetData();
        REQUIRE(mRenderer.CreateMesh(mesh, mMesh) == Status::Ready);
        prepareProgram(shaders::renderer_lit::Vertex(),
                       shaders::renderer_lit::Fragment(),
                       shaders::renderer_lit_shadow::Fragment(),
                       mProgram);
        prepareProgram(shaders::baseline_renderer_lit::Vertex(),
                       shaders::baseline_renderer_lit::Fragment(),
                       shaders::baseline_renderer_lit_shadow::Fragment(),
                       mSlangProgram);
    }

    ~ReceiverFixture()
    {
        mRenderer.Reset();
        static_cast<void>(rhi::Destroy(mDevice, mTarget));
    }
    ReceiverFixture(const ReceiverFixture&) = delete;
    ReceiverFixture& operator=(const ReceiverFixture&) = delete;

    /// The centre texel's linear red radiance of the white receiver.
    float32 MeasureRaster(float32 viewCosine, bool isSlang)
    {
        const ObliqueCamera camera = MakeObliqueCamera(viewCosine);
        rr::Snapshot snapshot = makeSnapshot(1, isSlang == true ? mSlangProgram : mProgram);
        rr::ViewDescription view;
        view.WorldToClip = camera.WorldToClip;
        view.OrthographicCamera = true;
        view.CameraForward = camera.ForwardWorld;
        rr::PreparedView prepared;
        rr::ViewReport report;
        REQUIRE(IsAccepted(mRenderer.PrepareView(snapshot, view, prepared, report)));
        WaitUntilReady([&]() { return mRenderer.GetStatus(prepared); });
        REQUIRE(rhi::BeginFrame(mDevice, mSurface) == rhi::DeviceStatus::Ready);
        REQUIRE(mRenderer.DrawView(prepared, { .Color = mTarget }) == Status::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(mDevice, completion) == Status::Ready);
        rhi::ReadbackTicket ticket;
        REQUIRE(rhi::RequestTextureReadback(mDevice,
                                            mTarget,
                                            { .X = EXTENT / 2, .Y = EXTENT / 2, .Width = 1, .Height = 1 },
                                            PIXEL_BYTES,
                                            ticket) == Status::Pending);
        WaitUntilReady([&]() {
            REQUIRE(rhi::PollLifetime(mDevice) == Status::Ready);
            return rhi::GetStatus(mDevice, ticket);
        });
        StaticArray<uint8, PIXEL_BYTES> bytes{};
        REQUIRE(rhi::CopyReadback(mDevice, ticket, bytes.GetData(), bytes.GetSize()) == Status::Ready);
        REQUIRE(rhi::Release(mDevice, ticket) == Status::Ready);
        REQUIRE(mRenderer.Release(prepared) == Status::Ready);
        REQUIRE(mRenderer.Release(snapshot) == Status::Ready);
        // Covered, and below the target's clamp.
        REQUIRE(bytes[PIXEL_BYTES - 1] == UNORM_SCALE);
        REQUIRE(bytes[0] < UNORM_SCALE);
        return static_cast<float32>(bytes[0]) / UNORM_SCALE;
    }

    /// The reference's mean red radiance of the receiver's diffuse lobe.
    float32 MeasureReference(float32 viewCosine)
    {
        const float32 white = captureReference(viewCosine, makeSnapshot(1, mProgram));
        const float32 black = captureReference(viewCosine, makeSnapshot(0, mProgram));
        return white - black;
    }

private:
    void prepareProgram(const rhi::RasterShaderDescription& vertex,
                        const rhi::RasterShaderDescription& fragment,
                        const rhi::RasterShaderDescription& shadow,
                        rr::MaterialProgram& outProgram)
    {
        REQUIRE(IsAccepted(mRenderer.PrewarmLitProgram(vertex, fragment, shadow, outProgram)));
        WaitUntilReady([&]() { return mRenderer.GetStatus(outProgram); });
    }

    [[nodiscard]] rr::Snapshot makeSnapshot(float32 albedo, rr::MaterialProgram program)
    {
        rr::LitMaterialDescription description;
        description.Surface.Tint = {albedo, albedo, albedo, 1};
        description.Roughness = 1;
        // A unit-radiance hemisphere, without the constant specular term that a dielectric's difference cancels.
        description.EnvironmentIrradiance = {math::kPiF, math::kPiF, math::kPiF};
        rr::MaterialVersion material;
        rr::LightSelection selected;
        REQUIRE(IsAccepted(mRenderer.CreateLitMaterial(program, description, material, selected)));
        WaitUntilReady([&]() { return mRenderer.GetStatus(material); });
        rr::SceneItem item;
        item.SourceId = 1;
        item.Geometry = mMesh;
        item.Surface = material;
        rr::Snapshot snapshot;
        REQUIRE(mRenderer.CreateSnapshot(&item, 1, snapshot) == Status::Ready);
        REQUIRE(mRenderer.Release(material) == Status::Ready);
        return snapshot;
    }

    /// Captures the snapshot's mean red radiance and releases the snapshot.
    [[nodiscard]] float32 captureReference(float32 viewCosine, rr::Snapshot snapshot)
    {
        constexpr uint32 SAMPLES = 4096;
        constexpr usize PIXEL_COUNT = usize{EXTENT} * EXTENT;
        const ObliqueCamera camera = MakeObliqueCamera(viewCosine);
        rr::ReferenceCaptureDescription description;
        description.WorldToClip = camera.WorldToClip;
        description.OrthographicCamera = true;
        description.Width = EXTENT;
        description.Height = EXTENT;
        description.TargetSamples = SAMPLES;
        // A flat receiver scatters once.
        description.MaxDepth = 1;
        description.RouletteDepth = 1;
        description.Environment = {1, 1, 1};
        rr::ReferenceCapture capture;
        REQUIRE(IsAccepted(mRenderer.BeginReferenceCapture(snapshot, description, capture)));
        WaitUntilReady([&]() { return mRenderer.AdvanceReferenceCapture(capture); });
        StaticArray<rr::ReferencePixel, PIXEL_COUNT> pixels{};
        REQUIRE(mRenderer.CopyReferencePixels(capture, pixels.GetData(), pixels.GetSize()) == Status::Ready);
        REQUIRE(mRenderer.Release(capture) == Status::Ready);
        REQUIRE(mRenderer.Release(snapshot) == Status::Ready);
        float64 total = 0;
        for (const rr::ReferencePixel& pixel : pixels)
        {
            REQUIRE(pixel.Samples == SAMPLES);
            // Every primary ray reaches the receiver instead of the environment.
            REQUIRE(pixel.Emission.X == 0);
            total += static_cast<float64>(pixel.Radiance.X);
        }
        return static_cast<float32>(total / static_cast<float64>(PIXEL_COUNT));
    }

    rhi::DeviceHandle mDevice;
    rhi::SurfaceHandle mSurface;
    rr::Renderer mRenderer;
    rhi::TextureHandle mTarget{};
    rr::Mesh mMesh;
    rr::MaterialProgram mProgram;
    rr::MaterialProgram mSlangProgram;
};
} // namespace

TEST_CASE("Raster environment diffuse matches the reference's Fresnel-weighted Lambert up to grazing views",
          "[renderer][gpu][environment][lit-diffuse][reference-compute]")
{
    rhi::Shutdown();
    const DeviceGuard guard;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, device, surface, &startup);
    if (started != rhi::DeviceStatus::Ready && startup.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:portable-raster] No raster adapter for the environment diffuse comparison");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    ReceiverFixture fixture(device, surface);
    for (const float32 viewCosine : {1.0F, 0.5F, 0.2F, 0.1F})
    {
        const float32 reference = fixture.MeasureReference(viewCosine);
        const float32 raster = fixture.MeasureRaster(viewCosine, false);
        const float32 slangRaster = fixture.MeasureRaster(viewCosine, true);
        WARN("view cosine " << viewCosine << ": raster / Slang raster / reference diffuse radiance " << raster << " / "
                            << slangRaster << " / " << reference);
        CHECK(math::Abs(raster - reference) <= RADIANCE_TOLERANCE);
        CHECK(math::Abs(slangRaster - reference) <= RADIANCE_TOLERANCE);
    }
}
