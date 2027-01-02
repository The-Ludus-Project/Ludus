// Hosted World presentation (docs/decisions/0028-hosted-world-presentation.md): the prepared-World catalog,
// Renderer admission, the built-in provider and Engine Raster drawing on FramePresenter's explicit device.

#include "internal/frame_admission.h"
#include "internal/frame_presenter.h"
#include "internal/host_session.h"
#include "internal/identity.h"
#include "internal/module_loader.h"
#include "internal/prepared_world.h"
#include "internal/render_frame_pool.h"
#include "internal/world_presentation.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/gameplay/playable_world/playable_resource_keys.h>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/platform/base/window.h>

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <new>
#include <string_view>

namespace ludus::runtime::game_host::tests
{
struct FramePresenterAccess
{
    static RunResult StartOnWindow(FramePresenter& inoutPresenter,
                                   foundation::core::UniquePtr<platform::Window> window) noexcept
    {
        inoutPresenter.mWindow = foundation::core::Move(window);
        return inoutPresenter.startOnWindow();
    }
};
} // namespace ludus::runtime::game_host::tests

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::game_host;
namespace game_api = ludus::runtime::game_api;
namespace first_person = ludus::first_person;
namespace platform = ludus::platform;
namespace rhi = ludus::graphics::rhi;

constexpr std::string_view FIXTURE_DIRECTORY = LUDUS_WORLD_FIXTURE_DIRECTORY;
constexpr uint32 TARGET_WIDTH = 64;
constexpr uint32 TARGET_HEIGHT = 48;
/// Cold Engine Raster preparation compiles pipelines; the renderer's own cold budget is a minute.
constexpr uint64 PREPARATION_SECONDS = 60;
/// Seconds per simulated frame of the provider-driven loops.
constexpr float64 FRAME_SECONDS = 1.0 / 60.0;
/// Angular size of a Sun that a cooked World supplies.
constexpr float32 SUN_RADIUS_RADIANS = 0.005F;

Array<uint8> ReadFixture(std::string_view name)
{
    filesystem::Directory directory;
    filesystem::File file;
    REQUIRE(directory.Open(FIXTURE_DIRECTORY).Succeeded() == true);
    REQUIRE(directory.OpenRead(name, file).Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == bytes.GetSize());
    return bytes;
}

BorrowedView<const uint8> View(const Array<uint8>& bytes) noexcept
{
    return {bytes.GetData(), bytes.GetSize()};
}

game_api::RenderFrameResource MakeResource(game_api::RenderFrameResourceKind kind, uint64 key) noexcept
{
    game_api::RenderFrameResource resource;
    resource.Key = key;
    resource.Kind = static_cast<uint32>(kind);
    return resource;
}

/// One hand-built snapshot over the fixture: the floor and wall drawn from mesh and material keys.
struct Snapshot final
{
    game_api::RenderFrameCamera Camera;
    game_api::RenderFrameResource Resources[4] = {
        MakeResource(game_api::RenderFrameResourceKind::Scene, first_person::PLAYABLE_SCENE_RESOURCE_KEY),
        MakeResource(game_api::RenderFrameResourceKind::Mesh, first_person::GetPlayableResourceKey(0)),
        MakeResource(game_api::RenderFrameResourceKind::Mesh, first_person::GetPlayableResourceKey(1)),
        MakeResource(game_api::RenderFrameResourceKind::Material, first_person::GetPlayableResourceKey(0)),
    };
    game_api::RenderFrameDraw Draws[2];
    game_api::RenderFrameLight Lights[1];

    Snapshot() noexcept
    {
        for (usize i = 0; i < game_api::RENDER_FRAME_MATRIX_ELEMENTS; i += game_api::RENDER_FRAME_VECTOR_ELEMENTS + 1)
        {
            Camera.WorldToClip[i] = 1;
        }
        Camera.ForwardWorld[2] = -1;
        Camera.Depth = static_cast<uint32>(game_api::RenderFrameDepth::ReverseZ);
        for (uint32 i = 0; i < 2; ++i)
        {
            Draws[i].ObjectId = i + 1;
            Draws[i].MeshToWorld[0] = 1;
            Draws[i].MeshToWorld[4] = 1;
            Draws[i].MeshToWorld[8] = 1;
            Draws[i].Mesh = 1 + i;
            Draws[i].Material = 3;
        }
        Lights[0].SourceId = 3;
        Lights[0].Kind = static_cast<uint32>(game_api::RenderFrameLightKind::Directional);
        Lights[0].Flags = game_api::RENDER_FRAME_LIGHT_CASTS_SHADOWS;
        Lights[0].Color[0] = 1;
        Lights[0].Color[1] = 1;
        Lights[0].Color[2] = 1;
        Lights[0].Intensity = 100;
        Lights[0].DirectionWorld[1] = -1;
        Lights[0].IntensityScale = 1;
    }

    [[nodiscard]] RenderFrameView MakeView(uint64 contentGeneration) const noexcept
    {
        RenderFrameView view;
        view.Ticket = { .Slot = 0, .Incarnation = 1 };
        view.Identity = { .Session = 1, .ModuleGeneration = 1, .ContentGeneration = contentGeneration, .Sequence = 1 };
        view.CameraOrNull = &Camera;
        view.ResourcesOrNull = Resources;
        view.ResourceCount = 4;
        view.DrawsOrNull = Draws;
        view.DrawCount = 2;
        view.LightsOrNull = Lights;
        view.LightCount = 1;
        return view;
    }
};

/// The built-in provider module, created over one fixture World.
class Provider final
{
public:
    explicit Provider(std::string_view document)
    {
        REQUIRE(LoadModule(LUDUS_WORLD_PROVIDER_PATH,
                           1,
                           CurrentHostIdentity(),
                           CurrentAbiMajor(),
                           CurrentAbiMinor(),
                           mModule) == LoadStatus::Ok);
        REQUIRE(game_api::HasCapability(mModule.Metadata().Capabilities, game_api::Capability::WorldFrame) == true);
        mDocument = ReadFixture(document);
        game_api::CreateInfo info;
        info.StructSize = sizeof(info);
        info.ModuleGeneration = 1;
        info.AuthoredDocument = {mDocument.GetData(), mDocument.GetSize()};
        REQUIRE(mModule.Table().Create(&info, &mInstanceOrNull) == game_api::Status::Ok);
        REQUIRE(mInstanceOrNull != nullptr);
    }
    ~Provider()
    {
        if (mInstanceOrNull != nullptr)
        {
            mModule.Table().Destroy(mInstanceOrNull);
        }
        static_cast<void>(mModule.Close());
    }
    Provider(const Provider&) = delete;
    Provider& operator=(const Provider&) = delete;

    void Update(uint64 frame)
    {
        game_api::FrameInput input;
        input.FrameIndex = frame;
        input.DeltaSeconds = FRAME_SECONDS;
        input.ElapsedSeconds = FRAME_SECONDS * static_cast<float64>(frame);
        input.Width = TARGET_WIDTH;
        input.Height = TARGET_HEIGHT;
        game_api::RenderParams render;
        REQUIRE(mModule.Table().Update(mInstanceOrNull, &input, &render) == game_api::Status::Ok);
    }
    WorldExtraction Extract(WorldPresentation& inoutWorld) noexcept
    {
        return inoutWorld.Extract(mModule.Table(), *mInstanceOrNull, 1);
    }

private:
    LoadedModule mModule;
    Array<uint8> mDocument;
    game_api::GameInstance* mInstanceOrNull = nullptr;
};

class TargetWindow final : public platform::WindowBase
{
public:
    TargetWindow() noexcept : WindowBase(CreateInfo{})
    {
        mNativeWindowInfo.System = platform::WindowSystem::Headless;
        mNativeWindowInfo.Width = TARGET_WIDTH;
        mNativeWindowInfo.Height = TARGET_HEIGHT;
    }
    bool HandleEvent(const Event&) noexcept override
    {
        return true;
    }
};

/// Start a World presenter on a headless frame target, or skip the case where no Raster device can start.
void StartWorldPresenter(FramePresenter& inoutPresenter)
{
    if (WorldRaster::IsAvailable() == false)
    {
        SKIP("[capability-unavailable:portable-raster] This build has no Engine Raster World presentation");
    }
    REQUIRE(inoutPresenter.Start(Presentation::Headless, true) == RunResult::Ok);
    TargetWindow* windowOrNull = new (std::nothrow) TargetWindow();
    REQUIRE(windowOrNull != nullptr);
    platform::Window* window = windowOrNull;
    if (tests::FramePresenterAccess::StartOnWindow(inoutPresenter, core::UniquePtr<platform::Window>(window)) !=
        RunResult::Ok)
    {
        SKIP("[capability-unavailable:portable-raster] No graphics device starts on a headless frame target");
    }
}

/// Run provider frames until predicate holds or the preparation budget ends.
template <typename Predicate>
bool RunUntil(Provider& inoutProvider,
              WorldPresentation& inoutWorld,
              FramePresenter& inoutPresenter,
              uint64& inoutFrame,
              const Predicate& predicate)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(PREPARATION_SECONDS)) == time::TimeStatus::Ok);
    while (predicate() == false)
    {
        if (deadline.IsExpired(time::Now()) == true)
        {
            return false;
        }
        inoutProvider.Update(inoutFrame++);
        static_cast<void>(inoutProvider.Extract(inoutWorld));
        REQUIRE(inoutWorld.Present(&inoutPresenter) == RunResult::Ok);
        threading::YieldThread();
    }
    return true;
}

uint32 ReadCenter(FramePresenter& inoutPresenter)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(PREPARATION_SECONDS)) == time::TimeStatus::Ok);
    uint32 rgb = 0;
    rhi::RasterStatus status = rhi::RasterStatus::Pending;
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(time::Now()) == false)
    {
        status = inoutPresenter.ReadWorldPixel(TARGET_WIDTH / 2, TARGET_HEIGHT / 2, rgb);
        threading::YieldThread();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    return rgb;
}

constexpr uint32 GetChannel(uint32 rgb, uint32 shift) noexcept
{
    constexpr uint32 CHANNEL_MASK = 0xFFU;
    return (rgb >> shift) & CHANNEL_MASK;
}
constexpr uint32 RED_SHIFT = 16;
constexpr uint32 BLUE_SHIFT = 0;
} // namespace

TEST_CASE("the catalog decodes a prepared World and resolves its logical keys", "[world][catalog]")
{
    const Array<uint8> bytes = ReadFixture("world.luplay");
    PreparedWorldCatalog catalog;
    CHECK(catalog.GetCurrentGeneration() == 0);
    REQUIRE(catalog.Load(View(bytes)) == PreparedWorldLoad::Ok);
    const uint64 generation = catalog.GetCurrentGeneration();
    REQUIRE(generation != 0);
    const PreparedWorldContent* contentOrNull = catalog.FindOrNull(generation);
    REQUIRE(contentOrNull != nullptr);
    CHECK(contentOrNull->Meshes.GetSize() == 2);
    CHECK(contentOrNull->Materials.GetSize() == 1);

    usize index = std::numeric_limits<usize>::max();
    CHECK(
        catalog.Resolve(generation,
                        MakeResource(game_api::RenderFrameResourceKind::Mesh, first_person::GetPlayableResourceKey(1)),
                        index) == PreparedResourceStatus::Ready);
    CHECK(index == 1);
    CHECK(catalog.Resolve(
              generation,
              MakeResource(game_api::RenderFrameResourceKind::Material, first_person::GetPlayableResourceKey(1)),
              index) == PreparedResourceStatus::Missing);
    CHECK(catalog.Resolve(
              generation,
              MakeResource(game_api::RenderFrameResourceKind::Scene, first_person::PLAYABLE_SCENE_RESOURCE_KEY),
              index) == PreparedResourceStatus::Ready);
    CHECK(catalog.Resolve(
              generation + 1,
              MakeResource(game_api::RenderFrameResourceKind::Scene, first_person::PLAYABLE_SCENE_RESOURCE_KEY),
              index) == PreparedResourceStatus::Stale);
}

TEST_CASE("the catalog rejects unreadable and non-Raster Worlds without changing live content", "[world][catalog]")
{
    PreparedWorldCatalog catalog;
    const Array<uint8> world = ReadFixture("world.luplay");
    REQUIRE(catalog.Load(View(world)) == PreparedWorldLoad::Ok);
    const uint64 generation = catalog.GetCurrentGeneration();

    const Array<uint8> path = ReadFixture("world-path.luplay");
    CHECK(catalog.Load(View(path)) == PreparedWorldLoad::UnsupportedRenderer);
    const uint8 garbage[] = {1, 2, 3, 4};
    CHECK(catalog.Load({garbage, sizeof(garbage)}) == PreparedWorldLoad::Unreadable);
    CHECK(catalog.GetCurrentGeneration() == generation);
    CHECK(catalog.FindOrNull(generation) != nullptr);
}

TEST_CASE("a leased content generation outlives its replacement until the last lease returns", "[world][catalog]")
{
    PreparedWorldCatalog catalog;
    const Array<uint8> a = ReadFixture("world.luplay");
    const Array<uint8> b = ReadFixture("world-b.luplay");
    REQUIRE(catalog.Load(View(a)) == PreparedWorldLoad::Ok);
    const uint64 generationA = catalog.GetCurrentGeneration();
    REQUIRE(catalog.AcquireLease(generationA) == true);

    REQUIRE(catalog.Load(View(b)) == PreparedWorldLoad::Ok);
    const uint64 generationB = catalog.GetCurrentGeneration();
    CHECK(generationB > generationA);
    CHECK(catalog.FindOrNull(generationA) != nullptr);
    // The retiring slot is still leased, so a third generation must wait for it.
    CHECK(catalog.Load(View(a)) == PreparedWorldLoad::RetirementPending);
    CHECK(catalog.GetCurrentGeneration() == generationB);

    catalog.ReleaseLease(generationA);
    CHECK(catalog.FindOrNull(generationA) == nullptr);
    CHECK(catalog.AcquireLease(generationA) == false);
    CHECK(catalog.Load(View(a)) == PreparedWorldLoad::Ok);
}

TEST_CASE("admission builds the drawable and leases its content generation", "[world][admission]")
{
    PreparedWorldCatalog catalog;
    const Array<uint8> bytes = ReadFixture("world.luplay");
    REQUIRE(catalog.Load(View(bytes)) == PreparedWorldLoad::Ok);
    const uint64 generation = catalog.GetCurrentGeneration();
    Snapshot snapshot;
    snapshot.Lights[0].AngularRadiusRadians = SUN_RADIUS_RADIANS;
    FrameAdmission admission;
    const FrameAdmissionResult result = admission.Admit(snapshot.MakeView(generation), catalog);
    REQUIRE(result.Status == FrameAdmissionStatus::Ready);
    const WorldDrawable& drawable = admission.GetDrawable(0);
    CHECK(drawable.ContentGeneration == generation);
    REQUIRE(drawable.Items.GetSize() == 2);
    CHECK(drawable.Items[1].MeshIndex == 1);
    CHECK(drawable.Items[1].MaterialOverrides[0] == 0);
    REQUIRE(drawable.Lights.GetSize() == 1);
    CHECK(drawable.Lights[0].AngularRadiusRadians == SUN_RADIUS_RADIANS);
    CHECK(drawable.Inputs.Lights.GetSize() == 1);
    CHECK(drawable.View.Depth == ludus::graphics::renderer::DepthConvention::ReverseZ);
    CHECK(catalog.FindOrNull(generation)->Leases == 1);
    catalog.ReleaseLease(generation);
}

TEST_CASE("admission rejects an invalid or unresolved snapshot with its reason and holds no lease",
          "[world][admission]")
{
    PreparedWorldCatalog catalog;
    const Array<uint8> bytes = ReadFixture("world.luplay");
    REQUIRE(catalog.Load(View(bytes)) == PreparedWorldLoad::Ok);
    const uint64 generation = catalog.GetCurrentGeneration();
    FrameAdmission admission;

    SECTION("a non-finite camera")
    {
        Snapshot snapshot;
        snapshot.Camera.WorldToClip[3] = std::numeric_limits<float32>::quiet_NaN();
        CHECK(admission.Admit(snapshot.MakeView(generation), catalog).Reason == FrameRejectionReason::InvalidCamera);
    }
    SECTION("a draw naming a material as its mesh")
    {
        Snapshot snapshot;
        snapshot.Draws[0].Mesh = 3;
        const FrameAdmissionResult result = admission.Admit(snapshot.MakeView(generation), catalog);
        CHECK(result.Reason == FrameRejectionReason::InvalidDraw);
        CHECK(result.RecordIndex == 0);
    }
    SECTION("a missing material key")
    {
        Snapshot snapshot;
        snapshot.Resources[3].Key = first_person::GetPlayableResourceKey(7);
        const FrameAdmissionResult result = admission.Admit(snapshot.MakeView(generation), catalog);
        CHECK(result.Reason == FrameRejectionReason::MissingResource);
        CHECK(result.ResourceKey == first_person::GetPlayableResourceKey(7));
        CHECK(result.ResourceKind == static_cast<uint32>(game_api::RenderFrameResourceKind::Material));
    }
    SECTION("a content generation that is no longer prepared")
    {
        const Snapshot snapshot;
        CHECK(admission.Admit(snapshot.MakeView(generation + 1), catalog).Reason ==
              FrameRejectionReason::StaleResource);
    }
    SECTION("a light with an unknown flag or an intensity scale above one")
    {
        Snapshot snapshot;
        snapshot.Lights[0].Flags = 1U << 7;
        CHECK(admission.Admit(snapshot.MakeView(generation), catalog).Reason == FrameRejectionReason::InvalidLight);
        snapshot.Lights[0].Flags = 0;
        snapshot.Lights[0].IntensityScale = 2;
        CHECK(admission.Admit(snapshot.MakeView(generation), catalog).Reason == FrameRejectionReason::InvalidLight);
    }
    SECTION("an angular size on a point light, above the renderer's limit, or with reserved bits")
    {
        Snapshot snapshot;
        snapshot.Lights[0].AngularRadiusRadians = 2 * ludus::graphics::renderer::MAX_DIRECTIONAL_ANGULAR_RADIUS_RADIANS;
        CHECK(admission.Admit(snapshot.MakeView(generation), catalog).Reason == FrameRejectionReason::InvalidLight);
        snapshot.Lights[0].AngularRadiusRadians = SUN_RADIUS_RADIANS;
        snapshot.Lights[0].Reserved = 1;
        CHECK(admission.Admit(snapshot.MakeView(generation), catalog).Reason == FrameRejectionReason::InvalidLight);
        snapshot.Lights[0].Reserved = 0;
        snapshot.Lights[0].Kind = static_cast<uint32>(game_api::RenderFrameLightKind::Point);
        snapshot.Lights[0].Range = 1;
        CHECK(admission.Admit(snapshot.MakeView(generation), catalog).Reason == FrameRejectionReason::InvalidLight);
    }
    CHECK(catalog.FindOrNull(generation)->Leases == 0);
}

TEST_CASE("the provider's snapshots are admitted and a headless session retires them", "[world][provider][headless]")
{
    const Array<uint8> bytes = ReadFixture("world.luplay");
    WorldPresentation world;
    REQUIRE(world.Start(View(bytes), 1) == RunResult::Ok);
    Provider provider("world.provider.json");
    FramePresenter presenter;
    REQUIRE(presenter.Start(Presentation::Headless, true) == RunResult::Ok);
    for (uint64 frame = 0; frame < 3; ++frame)
    {
        provider.Update(frame);
        CHECK(provider.Extract(world) == WorldExtraction::Accepted);
        REQUIRE(world.Present(&presenter) == RunResult::Ok);
    }
    CHECK(world.GetCounters().Accepted == 3);
    CHECK(world.GetCounters().Discarded == 3);
    CHECK(world.GetPool().GetLastAccepted().Sequence == 3);
    CHECK(world.GetCatalog().FindOrNull(world.GetCatalog().GetCurrentGeneration())->Leases == 0);
    CHECK(world.Stop(&presenter) == true);
}

TEST_CASE("a Ready snapshot defers extraction until it is submitted or discarded", "[world][provider][headless]")
{
    const Array<uint8> bytes = ReadFixture("world.luplay");
    WorldPresentation world;
    REQUIRE(world.Start(View(bytes), 1) == RunResult::Ok);
    Provider provider("world.provider.json");
    provider.Update(0);
    CHECK(provider.Extract(world) == WorldExtraction::Accepted);
    CHECK(provider.Extract(world) == WorldExtraction::Deferred);
    CHECK(world.GetPool().GetLastDeferral() == RenderFrameDeferral::ReadyOccupied);
    // Reload commit discards the older generation's Ready snapshot and releases its lease.
    world.RevokeModule(2);
    CHECK(world.GetCatalog().FindOrNull(world.GetCatalog().GetCurrentGeneration())->Leases == 0);
    CHECK(world.Stop(nullptr) == true);
}

TEST_CASE("a headless GameHost session plays the provider over a prepared World", "[world][session][headless]")
{
    const Array<uint8> bytes = ReadFixture("world.luplay");
    const Array<uint8> document = ReadFixture("world.provider.json");
    FramePresenter presenter;
    REQUIRE(presenter.Start(Presentation::Headless, true) == RunResult::Ok);
    HostSession session(1, 1, -1);
    REQUIRE(session.StartWorld({bytes.GetData(), bytes.GetSize()}) == RunResult::Ok);
    REQUIRE(session.LoadInitial(LUDUS_WORLD_PROVIDER_PATH, 1, {document.GetData(), document.GetSize()}) == true);
    constexpr uint64 FRAMES = 4;
    CHECK(session.RunLoop(FRAMES, &presenter) == RunResult::Ok);
    CHECK(session.GetWorld().GetCounters().Accepted >= 1);
    CHECK(session.GetWorld().GetCounters().Rejected == 0);
    CHECK(session.GetWorld().GetPool().IsDrained() == true);
}

TEST_CASE("an unreadable prepared World fails before the module is created", "[world][session][headless]")
{
    const uint8 garbage[] = {1, 2, 3, 4};
    HostSession session(1, 1, -1);
    CHECK(session.StartWorld({garbage, sizeof(garbage)}) == RunResult::BadArguments);
}

TEST_CASE("Engine Raster draws the provider's World on the explicit device", "[world][provider][gpu]")
{
    FramePresenter presenter;
    StartWorldPresenter(presenter);
    const Array<uint8> bytes = ReadFixture("world.luplay");
    WorldPresentation world;
    REQUIRE(world.Start(View(bytes), 1) == RunResult::Ok);
    Provider provider("world.provider.json");
    uint64 frame = 0;
    REQUIRE(RunUntil(provider, world, presenter, frame, [&] { return world.GetCounters().Submitted >= 2; }) == true);
    CHECK(world.GetCounters().FrameErrors == 0);
    CHECK(world.GetCounters().Rejected == 0);
    REQUIRE(world.Stop(&presenter) == true);
    // A window GameHost shows itself presents each frame at submission; Stop waits for every return.
    const WorldPresentationCounters& counters = world.GetCounters();
    CHECK(counters.Presented == counters.Submitted);
    CHECK(counters.Completed == counters.Submitted);
    CHECK(counters.Returned == counters.Submitted);
    CHECK(counters.Unshown == 0);
    CHECK(counters.Late == 0);
    CHECK(presenter.IsWorldIdle());
    // The spawn faces the orange wall two metres ahead: the centre pixel is lit and red dominates blue.
    const uint32 rgb = ReadCenter(presenter);
    CAPTURE(rgb);
    CHECK(GetChannel(rgb, RED_SHIFT) > GetChannel(rgb, BLUE_SHIFT));
    CHECK(rgb != 0);
    presenter.Stop();
}

TEST_CASE("a newer prepared World replaces the drawn wall colour", "[world][provider][gpu]")
{
    FramePresenter presenter;
    StartWorldPresenter(presenter);
    const Array<uint8> bytes = ReadFixture("world-b.luplay");
    WorldPresentation world;
    REQUIRE(world.Start(View(bytes), 1) == RunResult::Ok);
    Provider provider("world-b.provider.json");
    uint64 frame = 0;
    REQUIRE(RunUntil(provider, world, presenter, frame, [&] { return world.GetCounters().Submitted >= 2; }) == true);
    REQUIRE(world.Stop(&presenter) == true);
    const uint32 rgb = ReadCenter(presenter);
    CAPTURE(rgb);
    CHECK(GetChannel(rgb, BLUE_SHIFT) > GetChannel(rgb, RED_SHIFT));
    presenter.Stop();
}
