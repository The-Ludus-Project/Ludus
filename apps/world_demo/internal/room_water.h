#pragma once

#include "level.h"

#include <ludus/foundation/base/core.h>

#include <ludus/gameplay/world/status.h>
#include <ludus/physics/fluid/field.h>

namespace ludus::world_demo
{
/// Default water cells per world unit along each axis of the level bounds. A world unit is one metre.
inline constexpr float32 DEFAULT_WATER_CELLS_PER_UNIT = 2;
/// Fewest water cells along one axis, the shallow-water field's own minimum.
inline constexpr usize MIN_WATER_CELLS_PER_AXIS = 4;
/// Most water cells along one axis. Bounds storage (about 113 bytes per cell) and per-substep work.
inline constexpr usize MAX_WATER_CELLS_PER_AXIS = 64;
/// Default resting depth of the room's water, in metres.
inline constexpr float64 DEFAULT_WATER_DEPTH = 0.5;
/// Default cap on each face velocity component, in metres per second.
inline constexpr float64 DEFAULT_WATER_MAX_SPEED = 4;
/// Default linear damping of face velocity, per second, so a wake settles within a few seconds.
inline constexpr float64 DEFAULT_WATER_DAMPING = 0.5;
/// Default face speed below which calm water settles, in metres per second.
inline constexpr float64 DEFAULT_WATER_SETTLE_SPEED = 0.001;
/// Default elevation below which calm water settles, in metres.
inline constexpr float64 DEFAULT_WATER_SETTLE_HEIGHT = 0.0005;
/// Default solver substeps one Field::TryAdvance call may complete before it reports WorkLimit.
inline constexpr usize DEFAULT_WATER_SUBSTEPS_PER_ADVANCE = 8;
/// Default TryAdvance calls one tick may make; each resumes only the duration the previous call left.
inline constexpr usize DEFAULT_WATER_ADVANCES_PER_TICK = 4;
/// Default radius of the wake brush a moving body drags through the water, in metres.
inline constexpr float64 DEFAULT_WAKE_RADIUS = 0.75;
/// Default spacing of wake brush samples along a body's tick displacement, in metres.
inline constexpr float64 DEFAULT_WAKE_SPACING = 0.25;
/// Default wake strength: face velocity change in m/s per metre of displacement, scaled by the brush.
inline constexpr float64 DEFAULT_WAKE_STRENGTH = 0.5;

/// @brief Simulation policy of a room's water.
///
/// The policy is replay metadata: equal policies, levels and tick inputs give equal water at equal completed ticks.
/// The per-tick work bound is SubstepsPerAdvance * AdvancesPerTick solver substeps.
struct WaterPolicy final
{
    /// Cells per world unit along each axis, clamped to MIN_WATER_CELLS_PER_AXIS..MAX_WATER_CELLS_PER_AXIS cells.
    float32 CellsPerUnit = DEFAULT_WATER_CELLS_PER_UNIT;
    /// Resting depth in metres.
    float64 Depth = DEFAULT_WATER_DEPTH;
    /// Face velocity component cap in metres per second.
    float64 MaxSpeed = DEFAULT_WATER_MAX_SPEED;
    /// Linear face velocity damping per second.
    float64 MomentumDamping = DEFAULT_WATER_DAMPING;
    /// Face speed below which calm water settles and stops costing solver work; zero never settles.
    float64 SettleSpeed = DEFAULT_WATER_SETTLE_SPEED;
    /// Elevation in metres below which calm water settles; zero never settles.
    float64 SettleHeight = DEFAULT_WATER_SETTLE_HEIGHT;
    /// Solver substeps one Field::TryAdvance call may complete; nonzero.
    usize SubstepsPerAdvance = DEFAULT_WATER_SUBSTEPS_PER_ADVANCE;
    /// Field::TryAdvance calls one tick may make; nonzero.
    usize AdvancesPerTick = DEFAULT_WATER_ADVANCES_PER_TICK;
    /// Wake brush radius in metres.
    float64 WakeRadius = DEFAULT_WAKE_RADIUS;
    /// Wake brush sample spacing in metres.
    float64 WakeSpacing = DEFAULT_WAKE_SPACING;
    /// Wake velocity change per metre of displacement.
    float64 WakeStrength = DEFAULT_WAKE_STRENGTH;
};

/// Water work of one tick, including a tick that faulted with partial progress.
struct WaterTickProgress final
{
    /// Field::TryAdvance calls made: one normally, more when a WorkLimit was resumed.
    usize Advances = 0;
    /// Solver substeps completed across those calls; zero while the water is at rest or settled. Completed substeps
    /// are never run again.
    usize Substeps = 0;
    /// Seconds the field advanced this tick; the fixed tick duration when the tick's water is complete.
    float64 AdvancedSeconds = 0;
    /// Seconds of the tick left unadvanced; nonzero only when the tick faulted in Motion.
    float64 RemainingSeconds = 0;
    /// Wake strokes applied.
    usize Strokes = 0;
    /// Wake strokes the field rejected without forcing because they left the basin or crossed a solid cell.
    usize RejectedStrokes = 0;
};

/// Water under a point, as Gameplay read it after the tick's Motion.
struct WaterSample final
{
    /// Whether the point lies over open water; false for an absent player or a solid cell.
    bool IsWet = false;
    /// Surface elevation relative to the resting surface, in metres.
    float64 Height = 0;
    /// Depth-averaged water velocity in metres per second, in world axes.
    float64 VelocityX = 0;
    float64 VelocityY = 0;
};

/// @brief The room's one bounded shallow-water field, owned by its GameWorld.
///
/// The field spans the level bounds with a constant-depth flat bed. Cells whose centres lie inside an authored
/// collision box are solid. Only Prepare allocates; forcing, advancing and sampling reuse the field's storage.
/// Single owner thread, no callbacks. See docs/examples/world-demo.md#room-water.
class RoomWater final
{
public:
    /// Allocate the field over the level bounds and reset it at rest.
    /// @param level A validated level; its bounds and collision boxes shape the basin.
    /// @param policy Resolution, depth and per-tick work bounds.
    /// @return InvalidConfiguration for a policy or bounds the field rejects; AllocationFailure when storage is
    /// unavailable. Failure preserves the previous water.
    [[nodiscard]] gameplay::world::Status Prepare(const Level& level, const WaterPolicy& policy = {}) noexcept;
    /// Drag the wake brush along one body's tick displacement, in world coordinates.
    ///
    /// A zero displacement applies nothing. A displacement that leaves the basin or crosses a solid cell applies
    /// no forcing and counts in RejectedStrokes; otherwise Strokes counts it.
    /// @return InvalidPhase before Prepare; InvalidConfiguration for nonfinite points.
    [[nodiscard]] gameplay::world::Status
    AddWake(Vec2 startWorld, Vec2 endWorld, WaterTickProgress& inoutProgress) noexcept;
    /// Advance the field by one tick's duration.
    ///
    /// Each Field::TryAdvance call resumes only the duration earlier calls left after a WorkLimit, so completed
    /// substeps are never replayed. When AdvancesPerTick calls leave time unadvanced, the field keeps its partial
    /// progress, RemainingSeconds reports the rest and the tick must not complete.
    /// @param seconds Tick duration, from 0 to 0.25 seconds.
    /// @param inoutProgress Accumulates calls, substeps and seconds, including on failure.
    /// @return Success when the whole duration advanced; CapacityExceeded when the per-tick work bound left some
    /// unadvanced; InvalidPhase before Prepare; InvalidConfiguration for a rejected duration or a call that made
    /// no progress.
    [[nodiscard]] gameplay::world::Status Advance(float64 seconds, WaterTickProgress& inoutProgress) noexcept;
    /// Sample the water at a world position. Positions outside the basin or over a solid cell are dry.
    [[nodiscard]] WaterSample Sample(Vec2 positionWorld) const noexcept;
    /// Whether Prepare succeeded.
    [[nodiscard]] LUDUS_INLINE bool IsReady() const noexcept
    {
        return mField.IsReady();
    }
    /// Cells along the X axis.
    [[nodiscard]] LUDUS_INLINE usize GetWidth() const noexcept
    {
        return mWidth;
    }
    /// Cells along the Y axis.
    [[nodiscard]] LUDUS_INLINE usize GetHeight() const noexcept
    {
        return mHeight;
    }
    /// Policy adopted by the latest successful Prepare.
    [[nodiscard]] LUDUS_INLINE const WaterPolicy& GetPolicy() const noexcept
    {
        return mPolicy;
    }
    /// Borrow the field for diagnostics until this water is prepared again or destroyed.
    [[nodiscard]] LUDUS_INLINE const physics::fluid::Field& GetField() const noexcept
    {
        return mField;
    }

private:
    [[nodiscard]] physics::fluid::Point toField(Vec2 positionWorld) const noexcept;
    physics::fluid::Field mField;
    WaterPolicy mPolicy;
    /// Level bounds centre, the field's origin.
    physics::fluid::Point mCenterWorld{};
    usize mWidth = 0;
    usize mHeight = 0;
};
} // namespace ludus::world_demo
