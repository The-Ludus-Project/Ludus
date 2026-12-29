#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/terrain/terrain_stream.h>
#include <ludus/gameplay/world/entity_id.h>
#include <ludus/gameplay/world/entity_registry.h>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/debug_overlay.h>

namespace ludus::gameplay::terrain
{
/// Portable sphere state at a tick barrier. Positions use the committed page's minimum XZ corner
/// and absolute elevation, in metres. Reload rebuilds contacts and does not restore a solver checkpoint.
struct TerrainMotion final
{
    foundation::math::Vector3d PositionWorld{};      ///< Sphere centre in metres.
    foundation::math::Quaternion OrientationWorld{}; ///< Body rotation.
    foundation::math::Vector3d VelocityWorld{};      ///< Linear velocity in metres per second.
    foundation::math::Vector3d SpinWorld{};          ///< Angular velocity in radians per second.
    foundation::float64 RadiusMetres = 0.5;          ///< Positive radius for mass and collision.
    foundation::uint64 Tick = 0;                     ///< Completed GameWorld ticks, carried across reload.
};

/// Copy after each successful step for inspection or same-build comparison. No borrowed solver state.
struct TerrainFrame final
{
    world::EntityId Entity{};         ///< Runtime identity, never persist across sessions.
    foundation::uint64 Revision = 0;  ///< Accepted physical terrain revision.
    foundation::usize Page = 0;       ///< Row-major page index.
    TerrainMotion Motion{};           ///< Value payload to bind to a newly resolved entity after reload.
    foundation::usize Contacts = 0;   ///< Solved contact points this tick, zero after installation.
    foundation::uint64 StateHash = 0; ///< Rigid state fingerprint within this solver generation.
};

/// Sweep answer and the exact snapshot behind it. A miss is meaningful only after a successful query.
struct TerrainProbe final
{
    foundation::uint64 Revision = 0;                 ///< Accepted terrain revision, independent of pending stream work.
    foundation::uint64 Tick = 0;                     ///< Completed simulation ticks.
    foundation::uint64 Epoch = 0;                    ///< Collision read epoch within this installation.
    physics::collision::WorldConvexCastResult Hit{}; ///< Closest terrain contact. Handle expires on reload.
};

/// Single-owner, one-page simulation of one entity. All calls are synchronous and non-reentrant.
/// Install between ticks, then advance from a GameplayWorld TickDriver callback at its default rate.
/// Retain the old simulation during preparation. No stream or entity registry pointers are stored.
class TerrainSimulation final
{
public:
    /// Start empty. No world or collision storage until installation.
    TerrainSimulation() noexcept;
    /// Release bodies before geometry on the owner thread.
    ~TerrainSimulation() noexcept;
    /// Worlds have one owner.
    TerrainSimulation(const TerrainSimulation&) = delete;
    /// Worlds have one owner.
    TerrainSimulation& operator=(const TerrainSimulation&) = delete;

    /// Build an independent candidate from committed physical coverage during the registry's structural phase.
    /// Use one stream and page per simulation. For a newer revision pass the last published motion.
    /// Invalid input, stale revisions, missing coverage and allocation or cooking errors keep the old world.
    [[nodiscard]] TerrainStreamStatus TryInstall(const world::EntityRegistry& registry,
                                                 world::EntityId entity,
                                                 TerrainStream& inoutStream,
                                                 foundation::usize page,
                                                 const TerrainMotion& motion) noexcept;
    /// Advance one fixed tick in the nonstructural phase. Reject stale entities and roll back an exit from
    /// physical coverage. On failure the published frame stays unchanged. Rebind after a solver fault.
    [[nodiscard]] world::Status TryStep(const world::EntityRegistry& registry) noexcept;
    /// Last accepted values, revision zero before the first install.
    [[nodiscard]] LUDUS_INLINE const TerrainFrame& GetFrame() const noexcept
    {
        return mFrame;
    }
    /// Sweep a sphere in page space against terrain alone without advancing time. Supply an empty line buffer.
    /// NotResident means the swept footprint leaves the page. BudgetExceeded reports incomplete lines
    /// through the buffer's required count. Only success replaces the answer.
    [[nodiscard]] TerrainStreamStatus TryProbe(foundation::math::Vector3d startWorld,
                                               foundation::math::Vector3d endWorld,
                                               foundation::float64 radiusMetres,
                                               physics::collision::DebugLineBuffer& inoutLines,
                                               TerrainProbe& outProbe) noexcept;

private:
    struct State;
    foundation::UniquePtr<State> mStateOrNull;
    TerrainFrame mFrame;
};
} // namespace ludus::gameplay::terrain
