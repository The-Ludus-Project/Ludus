#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/sequencer/sequence.hpp>
#include <ludus/gameplay/sequencer/time.hpp>
#include <ludus/gameplay/world/tick_driver.h>

namespace ludus::world_demo
{
class GameWorld;
struct RenderFrame;

/// A presentation-only opening shot for the demo rooms. Each room starts at tick zero.
class RoomShot final
{
public:
    /// Copy the authored channels once at startup. Failure retains any prepared shot.
    [[nodiscard]] gameplay::sequencer::SequenceStatus Prepare() noexcept;

    /// Absolute room ticks plus the driver's exact unconsumed fraction, after Advance.
    [[nodiscard]] static gameplay::sequencer::SequenceTime
    GetPlayhead(foundation::uint64 completedTicks, const gameplay::world::TickDriver& driver) noexcept;

    /// Sample both bindings at one absolute time before extracting the completed World.
    /// At and after the end, resume the level camera and normal player draw.
    /// A failed sample or missing player preserves the entire frame and director publication.
    [[nodiscard]] bool Extract(const GameWorld& world,
                               const gameplay::world::TickDriver& driver,
                               foundation::uint64 presentationSequence,
                               gameplay::sequencer::SequenceTime playhead,
                               gameplay::camera::CameraDirector& inoutDirector,
                               RenderFrame& outFrame) const noexcept;

private:
    gameplay::sequencer::PreparedSequence mSequence;
};
} // namespace ludus::world_demo
