// External consumer of the installed Windows runtime SDK (D6b). It prepares a
// built-in renderer recipe compiled to DXIL by the SDK's shader helper, uploads
// a mesh on a headless Direct3D 12 device and loads the bundled FreeType and
// HarfBuzz closure through Ludus::Text.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/text/font_system.h>

#include "renderer_flat.h"
#if defined(LUDUS_TEST_HYBRID_SHADOWS)
#    include "hybrid_shadows.h"
#    include "renderer_composite.h"
#    include <ludus/graphics/renderer/render_graph.hpp>
#    include <ludus/graphics/renderer/scene_shader.hpp>
#endif

using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using ludus::foundation::time::NANOSECONDS_PER_SECOND;
using ludus::foundation::time::NowTicks;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace text = ludus::text;

namespace
{
constexpr uint32 WIDTH = 64;
constexpr uint32 HEIGHT = 64;
/// Every asynchronous GPU step must finish well inside this bound on WARP.
constexpr uint64 TIMEOUT_NANOSECONDS = 30 * NANOSECONDS_PER_SECOND;
constexpr usize QUAD_VERTEX_COUNT = 4;
constexpr usize QUAD_INDEX_COUNT = 6;
constexpr math::Vector3 QUAD_POSITIONS[QUAD_VERTEX_COUNT]{
    {-1, -1, 0},
    {1, -1, 0},
    {1, 1, 0},
    {-1, 1, 0},
};
constexpr uint32 QUAD_INDICES[QUAD_INDEX_COUNT] = {0, 1, 2, 0, 2, 3};

/// Poll an asynchronous step to completion, servicing RHI lifetime between polls.
template <typename Poll>
rhi::RasterStatus WaitFor(rhi::DeviceHandle device, Poll poll) noexcept
{
    const uint64 started = NowTicks();
    while (NowTicks() - started < TIMEOUT_NANOSECONDS)
    {
        (void)rhi::PollLifetime(device);
        const rhi::RasterStatus status = poll();
        if (status != rhi::RasterStatus::Pending && status != rhi::RasterStatus::NotReady)
        {
            return status;
        }
    }
    return rhi::RasterStatus::Pending;
}
#if defined(LUDUS_TEST_HYBRID_SHADOWS)
void DrawHybridShadows(rhi::DeviceHandle device, rhi::SurfaceHandle surface)
{
    namespace hybrid = ludus::render_graph_packages::hybrid_shadows;
    namespace composite = ludus::shaders::renderer_composite;
    using Status = rhi::RasterStatus;
    const renderer::RenderGraphPlan plan = hybrid::MakePlan();
    const renderer::RenderGraphPrograms programs = hybrid::MakePrograms(composite::Vertex(), composite::Fragment());
    LUDUS_REQUIRE(plan.Passes.GetSize() >= 2);
    LUDUS_REQUIRE(plan.Passes[1].Traversal == ludus::content::render_graph_format::RayTraversal::ComputeBvh);
    renderer::RenderGraph graph;
    const auto finish = [&](Status status) {
        return status == Status::Pending ? WaitFor(device, [&] { return graph.Poll(); }) : status;
    };
    LUDUS_REQUIRE(finish(graph.Initialize(device, plan, programs, nullptr, WIDTH, HEIGHT)) == Status::Ready);
    renderer::RenderGraphMesh mesh;
    mesh.Geometry = {QUAD_POSITIONS, QUAD_VERTEX_COUNT, QUAD_INDICES, QUAD_INDEX_COUNT};
    constexpr uint32 MATERIAL = 0;
    mesh.MaterialBindings = {&MATERIAL, 1};
    renderer::RenderGraphItem item;
    item.SourceId = 1;
    renderer::ViewDescription camera;
    camera.OrthographicCamera = true;
    camera.CameraPosition = {0, 0, -1};
    camera.CameraForward = {0, 0, 1};
    renderer::SceneShaderMaterial material;
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Kind = renderer::LightKind::Directional;
    light.Direction = {0, 0, 1};
    light.Intensity = 1;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    inputs.Lights = {&light, 1};
    renderer::RenderGraphReport report;
    LUDUS_REQUIRE(finish(graph.Update({&mesh, 1},
                                      {&item, 1},
                                      {&camera, 1},
                                      1,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      report,
                                      &inputs,
                                      1)) == Status::Ready);
    rhi::SubmissionToken completion;
    LUDUS_REQUIRE(graph.Render(surface, WIDTH, HEIGHT, completion) == Status::Ready);
    LUDUS_REQUIRE(WaitFor(device, [&] { return rhi::GetStatus(device, completion); }) == Status::Ready);
    LUDUS_REQUIRE(graph.GetSubmittedRaySamples() != 0);
}
#endif
} // namespace

int main()
{
    text::FontSystem* fontsOrNull = nullptr;
    LUDUS_REQUIRE(text::CreateFontSystem({}, &fontsOrNull) == text::Status::Ok);
    LUDUS_REQUIRE(fontsOrNull != nullptr);
    LUDUS_REQUIRE(text::DestroyFontSystem(fontsOrNull) == text::Status::Ok);

    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
#if defined(LUDUS_TEST_HYBRID_SHADOWS)
    description.Required.Compute = true;
    description.Storage.ResourcesPerGraph = renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY;
#endif
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    const rhi::DeviceStatus created =
        rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface);
    LUDUS_REQUIRE(created == rhi::DeviceStatus::Ready || created == rhi::DeviceStatus::Pending);
    rhi::DeviceInfo info;
    const uint64 started = NowTicks();
    while (rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Pending && NowTicks() - started < TIMEOUT_NANOSECONDS)
    {
    }
    LUDUS_REQUIRE(rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready);

    {
        // The renderer owns pipelines created from the installed recipe's DXIL.
        renderer::Renderer frame;
        const rhi::RasterStatus initialized = frame.Initialize(device,
                                                               ludus::shaders::renderer_flat::Vertex(),
                                                               ludus::shaders::renderer_flat::Fragment());
        LUDUS_REQUIRE(initialized == rhi::RasterStatus::Ready || initialized == rhi::RasterStatus::Pending);
        LUDUS_REQUIRE(WaitFor(device, [&] { return frame.Poll(); }) == rhi::RasterStatus::Ready);

        renderer::MeshDescription quad;
        quad.Positions = QUAD_POSITIONS;
        quad.VertexCount = QUAD_VERTEX_COUNT;
        quad.Indices = QUAD_INDICES;
        quad.IndexCount = QUAD_INDEX_COUNT;
        renderer::Mesh mesh;
        const rhi::RasterStatus uploaded = frame.CreateMesh(quad, mesh);
        LUDUS_REQUIRE(uploaded == rhi::RasterStatus::Ready || uploaded == rhi::RasterStatus::Pending);
        LUDUS_REQUIRE(WaitFor(device, [&] { return frame.GetStatus(mesh); }) == rhi::RasterStatus::Ready);
        frame.Reset();
    }
#if defined(LUDUS_TEST_HYBRID_SHADOWS)
    DrawHybridShadows(device, surface);
#endif
    LUDUS_REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
    return 0;
}
