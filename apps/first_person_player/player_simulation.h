#pragma once

#include "player_cloud_weather.h"
#include "player_fluid_surface.h"
#include "player_voxels.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/gameplay/wildlife/population.h>
#include <ludus/gameplay/world/tick_driver.h>

namespace ludus::first_person
{
/// One fixed clock for a Play World. The simulation thread advances the mounted climate, fluid surfaces
/// and voxel grids together, before the frame samples the celestial instant and publishes the resulting view.
class PlayerSimulation final
{
public:
    /// Initialize a fresh session after mounting any climate and binding the surface geometry.
    [[nodiscard]] bool Start(const graphics::renderer::AtmosphereDescription& atmosphere) noexcept;
    /// Pause and resume both discard frame debt. The next running frame establishes a new baseline.
    void SetPaused(bool isPaused) noexcept;
    [[nodiscard]] bool Advance(foundation::time::Timestamp now, bool isVisible) noexcept;
    /// Run exactly one tick while paused.
    [[nodiscard]] bool Step() noexcept;
    /// Run a scripted tick while playing, independent of presentation timing.
    [[nodiscard]] bool AdvanceScriptedTick() noexcept;
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetTick() const noexcept
    {
        return mTick;
    }
    /// Fixed ticks since Start. A World with a starting weather begins at that weather's tick, so clocks that measure
    /// Play time (sky, sequences, light flicker) use this count instead of GetTick.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetElapsedTicks() const noexcept
    {
        return mTick - mStartTick;
    }

    /// Wind that presentation shows at a World position on the current tick, from a snapshot captured there.
    /// @return World metres per second; zero without a climate.
    [[nodiscard]] foundation::math::Vector3d
    SamplePresentedWind(const foundation::math::Vector3d& positionWorld) const noexcept;

    /// Generation of every surface this session changes, consumed by the render graph.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetGeometryRevision() const noexcept
    {
        // Both parts only grow, so the sum is new whenever either one changes.
        return Fluids.GetRevision() + Voxels.GetRevision();
    }

    /// Accepted events in tick order, borrowed until the next frame or single step.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const gameplay::weather::WeatherEvent>
    GetWeatherEvents() const noexcept
    {
        return {mEvents.GetData(), mEventCount};
    }

    /// Optional regional session, started or restored at the same tick as Weather before Start.
    /// The game keeps the population and collision context alive until unbound.
    gameplay::wildlife::Population* WildlifeOrNull = nullptr;
    gameplay::wildlife::CanTraverse CanTraverseOrNull = nullptr;
    void* WildlifeContextOrNull = nullptr;
    foundation::usize WildlifeBudget = gameplay::wildlife::MAX_WILDLIFE_MEMBERS;

    gameplay::weather::WeatherSimulation Weather;
    PlayerCloudWeather Clouds;
    PlayerFluidSurfaces Fluids;
    PlayerVoxels Voxels;

private:
    static gameplay::world::Status tick(void* contextOrNull, gameplay::world::TickInput input) noexcept;
    [[nodiscard]] bool advanceTick() noexcept;
    static constexpr foundation::usize MAX_FRAME_EVENTS =
        static_cast<foundation::usize>(gameplay::world::MAXIMUM_CATCH_UP_TICKS) *
        gameplay::weather::MAX_WEATHER_EVENTS_PER_TICK;
    foundation::StaticArray<gameplay::weather::WeatherEvent, MAX_FRAME_EVENTS> mEvents;
    foundation::usize mEventCount = 0;
    gameplay::world::TickDriver mDriver;
    foundation::uint64 mTick = 0;
    foundation::uint64 mStartTick = 0;
};
} // namespace ludus::first_person
