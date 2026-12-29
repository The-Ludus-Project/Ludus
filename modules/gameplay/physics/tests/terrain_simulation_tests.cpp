#include "terrain_physics_fixture.h"

#include <ludus/gameplay/physics/terrain_simulation.h>
#include <ludus/gameplay/terrain/terrain_stream.h>
#include <ludus/gameplay/world/entity_registry.h>

#include <catch2/catch_test_macros.hpp>

bool ExerciseInstalledTerrainPhysics() noexcept;

TEST_CASE("The installed terrain sibling and the source build agree on fixed ticks and frozen sweeps", "[physics]")
{
    REQUIRE(ExerciseInstalledTerrainPhysics() == true);
}

TEST_CASE("A page exit rolls back and a pending destruction prevents further ticks", "[physics]")
{
    using namespace terrain_physics_fixture;
    using namespace ludus::gameplay::terrain;
    namespace world = ludus::gameplay::world;
    using Status = TerrainStreamStatus;
    world::EntityRegistry registry;
    world::EntityId entity;
    REQUIRE(registry.TryInitialize(1) == world::Status::Success);
    REQUIRE(registry.TryCreate(entity) == world::Status::Success);
    TerrainSimulation simulation;
    TerrainStream stream;
    REQUIRE(stream.TryInitialize(1, CELLS) == Status::Success);
    const TerrainMotion motion{ .PositionWorld = {0.5, 2, 2}, .VelocityWorld = {-60, 0, 0}, .RadiusMetres = RADIUS };
    CHECK(simulation.TryInstall(registry, entity, stream, 0, motion) == Status::NotResident);
    surface::TerrainCookedRevision cooked;
    REQUIRE(TryCook(INITIAL_PAGE, cooked) == true);
    uint64 generation = 0;
    constexpr usize PAGE = 0;
    REQUIRE(stream.TryBegin(cooked.GetManifestBytes(), {{}, {&PAGE, 1}}, generation) == Status::Success);
    TerrainPageRequest request;
    REQUIRE(stream.GetNext(request) == Status::Pending);
    REQUIRE(stream.TrySupply(request, cooked.GetPagePackBytes()) == Status::Success);
    REQUIRE(stream.TryCommit(generation) == Status::Success);
    REQUIRE(simulation.TryInstall(registry, entity, stream, PAGE, motion) == Status::Success);
    const TerrainFrame before = simulation.GetFrame();
    registry.SetStructuralPhase(false);
    CHECK(simulation.TryInstall(registry, entity, stream, PAGE, motion) == Status::InvalidArgument);
    for (usize attempt = 0; attempt < 2; ++attempt)
    {
        CHECK(simulation.TryStep(registry) == world::Status::InvalidConfiguration);
        CHECK(simulation.GetFrame().Motion.PositionWorld == motion.PositionWorld);
        CHECK(simulation.GetFrame().Motion.Tick == 0);
        CHECK(simulation.GetFrame().StateHash == before.StateHash);
    }
    REQUIRE(registry.MarkPendingDestroy(entity) == world::Status::Success);
    CHECK(simulation.TryStep(registry) == world::Status::InvalidEntity);
}
