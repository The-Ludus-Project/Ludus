#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/dynamic_ray_scene.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::rhi::backend
{
extern foundation::uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace reference = rhi::reference;
using Status = rhi::RasterStatus;

constexpr usize RESIDENT = 1024;
constexpr usize SCRATCH = 128;
constexpr usize VERTICES = 3;
constexpr usize BUDGET = 65536;
struct Session final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    Session()
    {
        rhi::Shutdown();
        reference::Reset();
        reference::IsRayAvailable = true;
        reference::RayResidentBytes = RESIDENT;
        reference::RayScratchBytes = SCRATCH;
        reference::RayBuildResult = Status::Ready;
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        REQUIRE(rhi::CreateDevice({}, {}, description, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() noexcept
    {
        rhi::Shutdown();
    }
};
} // namespace

TEST_CASE("Dynamic ray scenes publish complete revisions and retain submitted sources", "[renderer][rt3]")
{
    Session session;
    DynamicRayScene scene(session.Device);
    StaticArray<math::Vector3, VERTICES> vertices{{{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}}};
    StaticArray<uint32, VERTICES> indices{0, 1, 2};
    DynamicRayGeometry geometry;
    geometry.Id = 1;
    geometry.PositionsMesh = vertices;
    geometry.Indices = indices;
    DynamicRayInstance item;
    item.SourceId = 42;
    DynamicRayFrame frame{1, {&geometry, 1}, {&item, 1}, {}, BUDGET};
    REQUIRE(scene.Queue(frame) == Status::Pending);
    REQUIRE(scene.GetReport().Generation == 0);
    REQUIRE(scene.Poll() == Status::Ready);
    REQUIRE(scene.GetReport().Built == 1);
    REQUIRE(scene.GetReport().IsSceneBuilt == true);
    CHECK(scene.GetReport().PeakResidentBytes == 2 * RESIDENT);
    CHECK(scene.GetReport().PeakScratchBytes == SCRATCH);
    CHECK(scene.GetReport().PeakTotalBytes == 2 * RESIDENT + SCRATCH);
    frame.Generation = 2;
    const auto checkRetained = [&]() {
        CHECK(scene.GetReport().Generation == 1);
        CHECK(scene.GetSourceId(1, 0) == 42);
        CHECK(scene.GetSourceId(2, 0) == 0);
        CHECK(rhi::GetStatus(session.Device, scene.GetScene()) == Status::Ready);
        CHECK(scene.Poll() == Status::InvalidState);
    };
    SECTION("Morph in bind space before blending and rebase before narrowing")
    {
        // A one-metre displacement, blended Z scale of two and translation of -2 cancel exactly.
        // Applying the morph last would move the surface, forcing an unnecessary BLAS refit.
        StaticArray<math::Vector3, VERTICES> deltas{};
        StaticArray<SkinInfluence, VERTICES> influences{};
        StaticArray<math::Affine3, 2> palette{};
        palette[0].Translation.Z = -2;
        palette[1].Translation.Z = -2;
        palette[1].Columns[2].Z = 3;
        for (usize i = 0; i < VERTICES; ++i)
        {
            deltas[i].Z = 1;
            influences[i].Palette[1] = 1;
            influences[i].Weights[0] = 0.5F;
            influences[i].Weights[1] = 0.5F;
        }
        geometry.MorphDeltasMesh = deltas;
        geometry.Influences = influences;
        geometry.Palette = palette;
        frame.OriginWorld.X = 1.0e12;
        item.RegionWorld.X = frame.OriginWorld.X + 0.125;
        item.MeshToWorld.Translation.X = -0.125F;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        REQUIRE(scene.Poll() == Status::Ready);
        CHECK(scene.GetReport().Reused == 1);
        CHECK(scene.GetReport().IsSceneBuilt == false);
        CHECK(scene.GetReport().IsSceneRefitted == false);
    }
    SECTION("Changing a stable identity alone publishes a new mapping over the same scene")
    {
        item.SourceId = 99;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        item.SourceId = 100;
        REQUIRE(scene.Poll() == Status::Ready);
        CHECK(scene.GetSourceId(1, 0) == 0);
        CHECK(scene.GetSourceId(2, 0) == 99);
        CHECK(scene.GetReport().Reused == 1);
        CHECK(scene.GetReport().IsSceneBuilt == false);
        CHECK(scene.GetReport().IsSceneRefitted == false);
    }
    SECTION("Static reuse and a rigid refit preserve the local BLAS")
    {
        REQUIRE(scene.Queue(frame) == Status::Pending);
        REQUIRE(scene.Poll() == Status::Ready);
        CHECK(scene.GetReport().Reused == 1);
        CHECK(scene.GetReport().IsSceneBuilt == false);
        CHECK(scene.GetReport().IsSceneRefitted == false);
        item.MeshToWorld.Translation.X = 5;
        frame.Generation = 3;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        REQUIRE(scene.Poll() == Status::Ready);
        REQUIRE(reference::RaySceneUpdates == 1);
        REQUIRE(reference::RayGeometryUpdates == 0);
        CHECK(scene.GetReport().PeakResidentBytes == 3 * RESIDENT);
    }
    SECTION("A failed asynchronous BLAS leaves the old scene and identities available")
    {
        reference::RayBuildResult = Status::Pending;
        vertices[0].Z = 1;
        item.SourceId = 99;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        REQUIRE(scene.Poll() == Status::Pending);
        REQUIRE(reference::RayGeometryUpdates == 1);
        reference::RayBuildPoll = Status::Failed;
        REQUIRE(scene.Poll() == Status::Failed);
        checkRetained();
    }
    SECTION("A visibility mask refit publishes only after the scene completes")
    {
        item.Mask = 1;
        reference::RayBuildResult = Status::Pending;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        REQUIRE(scene.Poll() == Status::Pending);
        CHECK(scene.GetReport().Generation == 1);
        CHECK(reference::RaySceneUpdates == 1);
        reference::RayBuildPoll = Status::Ready;
        REQUIRE(scene.Poll() == Status::Ready);
        CHECK(scene.GetReport().Generation == 2);
        CHECK(scene.GetReport().Reused == 1);
        CHECK(scene.GetReport().IsSceneRefitted == true);
    }
    SECTION("An invalid replacement also cancels its pending predecessor")
    {
        reference::RayBuildResult = Status::Pending;
        vertices[0].Z = 1;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        frame.Generation = 3;
        item.SourceId = 0;
        REQUIRE(scene.Queue(frame) == Status::InvalidDescription);
        reference::RayBuildPoll = Status::Ready;
        checkRetained();
    }
    SECTION("A failed TLAS never steals a reused BLAS")
    {
        item.MeshToWorld.Columns[0] = {};
        REQUIRE(scene.Queue(frame) == Status::Pending);
        REQUIRE(scene.Poll() == Status::InvalidDescription);
        checkRetained();
    }
    SECTION("Budget includes the previous generation")
    {
        frame.ByteBudget = 2 * RESIDENT;
        vertices[0].Z = 1;
        REQUIRE(scene.Queue(frame) == Status::CapacityExceeded);
        checkRetained();
    }
    SECTION("Changes to the index order and opacity classification cannot refit")
    {
        indices = {1, 2, 0};
        REQUIRE(scene.Queue(frame) == Status::Pending);
        REQUIRE(scene.Poll() == Status::Ready);
        REQUIRE(scene.GetReport().Built == 1);
        geometry.IsMasked = true;
        frame.Generation = 3;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        REQUIRE(scene.Poll() == Status::Ready);
        CHECK(scene.GetReport().Built == 1);
        CHECK(reference::RayGeometryUpdates == 0);
    }
    SECTION("Only the newest request can publish, including a streamed empty scene")
    {
        vertices[0].Z = 1;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        frame.Generation = 3;
        frame.Instances = {};
        frame.Geometry = {};
        REQUIRE(scene.Queue(frame) == Status::Pending);
        frame.Generation = 2;
        REQUIRE(scene.Queue(frame) == Status::InvalidState);
        REQUIRE(scene.Poll() == Status::Ready);
        CHECK(scene.GetReport().Generation == 3);
        CHECK(scene.GetSourceId(1, 0) == 0);
        CHECK(scene.GetSourceId(3, 0) == 0);
        frame.Generation = 4;
        frame.ShouldRebuild = true;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        REQUIRE(scene.Poll() == Status::Ready);
        CHECK(scene.GetReport().IsSceneBuilt == true);
    }
    SECTION("Invalid poses fail without publication")
    {
        StaticArray<SkinInfluence, VERTICES> influences{};
        math::Affine3 palette;
        geometry.Influences = influences;
        geometry.Palette = {&palette, 1};
        REQUIRE(scene.Queue(frame) == Status::InvalidDescription);
        checkRetained();
    }
    SECTION("Loss during a refit requires a fresh device")
    {
        reference::RayBuildResult = Status::Pending;
        vertices[0].Z = 1;
        REQUIRE(scene.Queue(frame) == Status::Pending);
        rhi::internal::Fail(rhi::backend::PendingToken, rhi::StartupError::DeviceLost);
        CHECK(scene.Poll() == Status::DeviceLost);
        CHECK(rhi::GetStatus(session.Device, scene.GetScene()) == Status::DeviceLost);
    }
}
