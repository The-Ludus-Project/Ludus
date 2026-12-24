#pragma once

#include "player_sky_clock.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <string_view>

namespace ludus::first_person
{
/// A completed frame, including gameplay state for cross-checking a paused scrub.
struct PlayerSkyFrame final
{
    foundation::float64 UtcDays = 0;
    foundation::float64 Speed = 1;
    foundation::float64 SimulationSeconds = 0;
    foundation::uint64 GameplayTick = 0;
    foundation::math::Vector3d EyeWorld;
    /// Whether the World has weather to present.
    bool HasWeather = false;
    /// World wind at the eye in metres per second; zero without weather.
    foundation::math::Vector3d WindWorld;
    /// Distance the cloud wind has carried the clouds, in World metres.
    foundation::math::Vector3d CloudDisplacementWorld;
};

/// Reads Editor commands and acknowledges them only after a frame has presented.
class PlayerSkyControl final
{
public:
    [[nodiscard]] bool Open(std::string_view directory) noexcept;
    void ReadCommand(foundation::float64 simulationSeconds, PlayerSkyClock& inoutClock) noexcept;
    void Publish(foundation::uint64 now, const PlayerSkyFrame& frame) noexcept;
    [[nodiscard]] bool IsPaused() const noexcept;
    [[nodiscard]] bool TakeStep() noexcept;

private:
    foundation::filesystem::Directory mInput;
    foundation::filesystem::WriteDirectory mOutput;
    foundation::filesystem::FileStamp mCommandStamp;
    foundation::uint64 mCommandSerial = 0;
    foundation::uint64 mPublishedSerial = 0;
    foundation::uint64 mLastPublication = 0;
    bool mIsPaused = false;
    bool mShouldStep = false;
};
} // namespace ludus::first_person
