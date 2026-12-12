#include "player_fluid_surface.h"

#include <ludus/gameplay/playable_world/playable_snapshot.h>

#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::first_person
{
using namespace foundation;
namespace format = content::scene_format;
namespace fluid = physics::fluid;
namespace world = gameplay::world;
namespace renderer = graphics::renderer;

namespace
{
constexpr usize GRID_WIDTH = 17;
constexpr usize CELL_COUNT = GRID_WIDTH * GRID_WIDTH;
constexpr usize LAST_CELL = GRID_WIDTH - 1;
constexpr usize INDICES_PER_QUAD = 6;
constexpr usize INDEX_COUNT = LAST_CELL * LAST_CELL * INDICES_PER_QUAD;
constexpr float64 FIXED_DELTA = 1.0 / format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr float64 RIPPLE_BLEND = 0.5;
constexpr usize MAX_ADVANCE_ATTEMPTS = 2;

bool TryMeasurePlane(const resources::SceneMesh& mesh, math::Aabb3& outBoundsMesh) noexcept
{
    if (mesh.Positions.IsEmpty() == true)
    {
        return false;
    }
    math::Vector3 minimumMesh = mesh.Positions[0];
    math::Vector3 maximumMesh = minimumMesh;
    for (const math::Vector3 positionMesh : mesh.Positions)
    {
        minimumMesh = {math::Min(minimumMesh.X, positionMesh.X),
                       math::Min(minimumMesh.Y, positionMesh.Y),
                       math::Min(minimumMesh.Z, positionMesh.Z)};
        maximumMesh = {math::Max(maximumMesh.X, positionMesh.X),
                       math::Max(maximumMesh.Y, positionMesh.Y),
                       math::Max(maximumMesh.Z, positionMesh.Z)};
    }
    if (maximumMesh.Y - minimumMesh.Y > format::PLAYABLE_FLUID_PLANE_TOLERANCE ||
        maximumMesh.X - minimumMesh.X < format::MIN_PLAYABLE_FLUID_PLANE_SPAN ||
        maximumMesh.Z - minimumMesh.Z < format::MIN_PLAYABLE_FLUID_PLANE_SPAN)
    {
        return false;
    }
    outBoundsMesh = {minimumMesh, maximumMesh};
    return true;
}
} // namespace

bool PlayerFluidSurfaces::Open(const PlayableSnapshot& snapshot,
                               Array<renderer::RenderGraphMesh>& inoutMeshes,
                               Array<renderer::RenderGraphItem>& inoutItems) noexcept
{
    if (mSurfaces.TryResize(snapshot.FluidSurfaces.GetSize()) == false)
    {
        return false;
    }
    const world::TickPolicy policy{ .TicksPerSecond = format::PLAYABLE_WORLD_TICKS_PER_SECOND };
    if (mTickDriver.Configure(policy) != world::Status::Success)
    {
        return false;
    }
    for (usize index = 0; index < mSurfaces.GetSize(); ++index)
    {
        const PlayerFluidSurface& settings = snapshot.FluidSurfaces[index];
        const resources::SceneObject& object = snapshot.Scene.Objects[settings.ObjectIndex];
        Surface& surface = mSurfaces[index];
        math::Aabb3 boundsMesh;
        if (TryMeasurePlane(snapshot.Scene.Meshes[object.Mesh], boundsMesh) == false ||
            surface.PositionsMesh.TryResize(CELL_COUNT) == false ||
            surface.NormalsMesh.TryResize(CELL_COUNT) == false ||
            surface.TextureCoordinates.TryResize(CELL_COUNT) == false ||
            surface.Indices.TryResize(INDEX_COUNT) == false)
        {
            return false;
        }
        surface.RestHeightMesh = boundsMesh.Min.Y;
        const math::Vector3 spanMesh = boundsMesh.Max - boundsMesh.Min;
        fluid::Config configuration;
        configuration.Width = GRID_WIDTH;
        configuration.Height = GRID_WIDTH;
        configuration.HalfExtent = {static_cast<float64>(spanMesh.X) * 0.5, static_cast<float64>(spanMesh.Z) * 0.5};
        configuration.Depth = settings.RestingDepth;
        configuration.MomentumDamping = settings.Damping;
        Array<fluid::CellState> initial;
        if (surface.Field.TryInitialize(configuration) != fluid::Status::Success ||
            initial.TryResize(CELL_COUNT) == false)
        {
            return false;
        }
        // Seed a centered, zero-mean elevation with still water. Each axis uses an even
        // closed-basin mode, so the initial disturbance has no side-to-side tilt.
        const float64 closedBasinWaveNumber = 2 * math::kPi / GRID_WIDTH;
        for (usize z = 0; z < GRID_WIDTH; ++z)
        {
            const float64 gridZ = static_cast<float64>(z);
            const float64 modeZ = -math::Cos(closedBasinWaveNumber * (gridZ + 0.5));
            for (usize x = 0; x < GRID_WIDTH; ++x)
            {
                const usize vertex = z * GRID_WIDTH + x;
                const float64 gridX = static_cast<float64>(x);
                const float64 modeX = -math::Cos(closedBasinWaveNumber * (gridX + 0.5));
                initial[vertex].Height = settings.InitialRipple * (modeX + modeZ) * RIPPLE_BLEND;
                const float32 u = static_cast<float32>(gridX / LAST_CELL);
                const float32 v = static_cast<float32>(gridZ / LAST_CELL);
                surface.PositionsMesh[vertex] = {boundsMesh.Min.X + u * spanMesh.X,
                                                 0,
                                                 boundsMesh.Min.Z + v * spanMesh.Z};
                surface.TextureCoordinates[vertex] = {u, v};
            }
        }
        for (usize z = 0; z < LAST_CELL; ++z)
        {
            for (usize x = 0; x < LAST_CELL; ++x)
            {
                const uint32 top = static_cast<uint32>(z * GRID_WIDTH + x);
                const uint32 bottom = top + static_cast<uint32>(GRID_WIDTH);
                usize corner = (z * LAST_CELL + x) * INDICES_PER_QUAD;
                surface.Indices[corner++] = top;
                surface.Indices[corner++] = bottom;
                surface.Indices[corner++] = top + 1;
                surface.Indices[corner++] = top + 1;
                surface.Indices[corner++] = bottom;
                surface.Indices[corner] = bottom + 1;
            }
        }
        if (surface.Field.TryReset({}, {initial.GetData(), initial.GetSize()}) != fluid::Status::Success)
        {
            return false;
        }
        surface.UpdateGeometry();
        renderer::RenderGraphMesh mesh;
        mesh.Geometry.Positions = surface.PositionsMesh.GetData();
        mesh.Geometry.Normals = surface.NormalsMesh.GetData();
        mesh.Geometry.VertexCount = CELL_COUNT;
        mesh.Geometry.Texcoords = surface.TextureCoordinates.GetData();
        mesh.Geometry.Indices = surface.Indices.GetData();
        mesh.Geometry.IndexCount = INDEX_COUNT;
        inoutItems[settings.ObjectIndex].MeshIndex = static_cast<uint32>(inoutMeshes.GetSize());
        if (inoutMeshes.TryAdd(mesh) == false)
        {
            return false;
        }
    }
    return true;
}

bool PlayerFluidSurfaces::Surface::Advance() noexcept
{
    float64 remaining = FIXED_DELTA;
    for (usize attempt = 0; attempt < MAX_ADVANCE_ATTEMPTS; ++attempt)
    {
        fluid::StepInfo progress;
        const fluid::Status result = Field.TryAdvance(remaining, progress);
        if (result == fluid::Status::Success)
        {
            return true;
        }
        if (result != fluid::Status::WorkLimit || progress.AdvancedSeconds <= 0 ||
            progress.AdvancedSeconds >= remaining)
        {
            return false;
        }
        remaining -= progress.AdvancedSeconds;
    }
    return false;
}

void PlayerFluidSurfaces::Surface::UpdateGeometry() noexcept
{
    for (usize z = 0; z < GRID_WIDTH; ++z)
    {
        for (usize x = 0; x < GRID_WIDTH; ++x)
        {
            PositionsMesh[z * GRID_WIDTH + x].Y = RestHeightMesh + static_cast<float32>(Field.GetCell(x, z).Height);
        }
    }
    for (usize z = 0; z < GRID_WIDTH; ++z)
    {
        for (usize x = 0; x < GRID_WIDTH; ++x)
        {
            const usize west = x == 0 ? x : x - 1;
            const usize east = x == LAST_CELL ? x : x + 1;
            const usize north = z == 0 ? z : z - 1;
            const usize south = z == LAST_CELL ? z : z + 1;
            const math::Vector3 alongZMesh =
                PositionsMesh[south * GRID_WIDTH + x] - PositionsMesh[north * GRID_WIDTH + x];
            const math::Vector3 alongXMesh =
                PositionsMesh[z * GRID_WIDTH + east] - PositionsMesh[z * GRID_WIDTH + west];
            math::Vector3 normalMesh{0, 1, 0};
            static_cast<void>(math::TryNormalize(math::Cross(alongZMesh, alongXMesh), normalMesh));
            NormalsMesh[z * GRID_WIDTH + x] = normalMesh;
        }
    }
}

world::Status PlayerFluidSurfaces::tick(void* contextOrNull, world::TickInput) noexcept
{
    LUDUS_ASSERT(contextOrNull != nullptr);
    PlayerFluidSurfaces& state = *static_cast<PlayerFluidSurfaces*>(contextOrNull);
    for (Surface& surface : state.mSurfaces)
    {
        if (surface.Advance() == false)
        {
            return world::Status::InvalidConfiguration;
        }
    }
    for (Surface& surface : state.mSurfaces)
    {
        surface.UpdateGeometry();
    }
    ++state.mRevision;
    return world::Status::Success;
}

bool PlayerFluidSurfaces::Advance(time::Timestamp now, bool isVisible) noexcept
{
    return mSurfaces.IsEmpty() == true ||
           mTickDriver.Advance({tick, this}, now, {}, isVisible) == world::Status::Success;
}

void PlayerFluidSurfaces::SetPaused(bool isPaused) noexcept
{
    mTickDriver.SetMode(isPaused == true ? world::TickMode::Paused : world::TickMode::Playing);
}

bool PlayerFluidSurfaces::Step() noexcept
{
    return mSurfaces.IsEmpty() == true || mTickDriver.Step({tick, this}) == world::Status::Success;
}

uint64 PlayerFluidSurfaces::GetRevision() const noexcept
{
    return mRevision;
}
} // namespace ludus::first_person
