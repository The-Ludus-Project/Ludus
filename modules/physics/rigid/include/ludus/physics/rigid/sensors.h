#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/physics/collision/collision_world.h>

namespace ludus::physics::rigid
{
/// Maximum number of directed sensor occupancy pairs reservable by one rigid world.
inline constexpr foundation::uint32 MAX_RIGID_WORLD_SENSOR_PAIRS = 65536;

/// One directed pair in the last published sensor occupancy snapshot.
struct SensorOverlap final
{
    /// Sensor collider incarnation.
    collision::ColliderHandle Sensor{};
    /// Overlapping collider incarnation.
    collision::ColliderHandle Other{};
    /// Game binding value of the sensor copied at the tick boundary.
    foundation::uint64 SensorBinding = 0;
    /// Game binding value of the other collider copied at the tick boundary.
    foundation::uint64 OtherBinding = 0;
};

/// Change to one directed sensor pair between completed ticks.
enum class SensorEventKind : foundation::uint8
{
    /// Pair was absent and now overlaps.
    Begin,
    /// Pair overlaps on consecutive ticks and stay records are enabled.
    Stay,
    /// Pair was occupied and no longer qualifies.
    End,
};

/// What ended a previously occupied pair.
enum class SensorExitReason : foundation::uint8
{
    /// Begin and Stay records have no exit reason.
    None,
    /// The two shapes no longer overlap.
    Separation,
    /// The simulation category and mask pair no longer admits the overlap.
    Filtered,
    /// At least one collider was disabled or left its simulation role.
    Disabled,
    /// At least one collider incarnation was destroyed.
    Destroyed,
    /// A slot now belongs to a different collider incarnation.
    Replaced,
};

/// Tick-end sensor event containing stable copied identities, including on destruction.
struct SensorEvent final
{
    /// Directed occupancy pair. End events keep both last accepted game bindings.
    SensorOverlap Pair{};
    /// Tick transition, including optional Stay.
    SensorEventKind Kind = SensorEventKind::Begin;
    /// Reason for an End event, otherwise None.
    SensorExitReason ExitReason = SensorExitReason::None;
};

/// Completion of a caller-buffered sensor snapshot read.
struct SensorReadResult final
{
    /// Most recently accepted tick for the copied records. Meaningful only when HasCompletedTick.
    foundation::uint64 Tick = 0;
    /// Records available. An undersized caller buffer writes none.
    foundation::usize RequiredCount = 0;
    /// True after the first successful Step, including when that tick had no sensor records.
    bool HasCompletedTick = false;
};
} // namespace ludus::physics::rigid
