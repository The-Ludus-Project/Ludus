#pragma once

#include "internal/render_scene.h"
#include "internal/world_environment_comparison.h"

#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/playable_world/playable_rain.h>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <QJsonObject>
#include <QList>
#include <QString>

// Clock and weather of an environment preview. It reads a World and never changes one: placement, seeds, Play progress
// and the World's starting weather stay as saved. See docs/modules/gameplay/weather.md#compare-seasons-and-weather.
namespace ludus::editor
{
/// What the viewport does with one quantity of an environment.
enum class EnvironmentChannelSupport : foundation::uint8
{
    /// The project graph draws it.
    Shown,
    /// The climate computes it, but nothing in the viewport draws it.
    SimulatedOnly,
    /// No system computes it.
    NotSimulated,
    /// It cannot be computed or drawn in this World as it is; the detail names the repair.
    Unavailable,
};

/// One row of an environment readout.
struct EnvironmentChannel final
{
    QString Name;
    /// Value with its unit; empty when there is none.
    QString Value{};
    EnvironmentChannelSupport Support = EnvironmentChannelSupport::Unavailable;
    /// Why the support is what it is, and any repair.
    QString Detail{};
};

/// One opened state. Ticks run at Play's fixed rate, and jumping to a tick gives the same environment as playing to it.
class WorldEnvironmentSession final
{
public:
    /// Open a state at its saved tick. A climate that changed since the state was saved opens with its current weather,
    /// and GetClimateProblem reports that accumulated weather is unavailable.
    /// @param world Complete World document, read only during the call.
    /// @param state State to preview.
    /// @param outError On failure, the cause and its repair. Failure preserves the session.
    [[nodiscard]] bool TryOpen(const QJsonObject& world, const WorldEnvironmentState& state, QString& outError);
    /// Close the state.
    void Close();

    [[nodiscard]] LUDUS_INLINE bool IsOpen() const noexcept
    {
        return mIsOpen;
    }
    /// The state as it was opened.
    [[nodiscard]] LUDUS_INLINE const WorldEnvironmentState& GetState() const noexcept
    {
        return mState;
    }
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetTick() const noexcept
    {
        return mTick;
    }
    /// Earth date and time at the current tick. It moves only when the World's day-night cycle is on, as in Play.
    [[nodiscard]] foundation::float64 GetUtcDays() const noexcept;
    [[nodiscard]] LUDUS_INLINE bool HasWeather() const noexcept
    {
        return mSimulation.IsMounted();
    }
    /// Why accumulated weather is unavailable, with the repair; empty when it is reconstructed.
    [[nodiscard]] LUDUS_INLINE const QString& GetClimateProblem() const noexcept
    {
        return mClimateProblem;
    }

    /// Advance by whole ticks, stopping at MAX_WEATHER_START_TICK.
    void Advance(foundation::uint32 tickCount);
    /// Show another tick by replaying the climate from its baseline.
    /// @param tick At most MAX_WEATHER_START_TICK.
    /// @param outError On failure, the cause. Failure preserves the session.
    [[nodiscard]] bool TryJumpTo(foundation::uint64 tick, QString& outError);
    /// Return to the saved tick.
    [[nodiscard]] bool TryReset(QString& outError);

    /// Environment the viewport shows at the current tick. Clouds do not move while accumulated weather is unavailable.
    [[nodiscard]] PreviewEnvironment MakeEnvironment() const;
    /// The state at the current tick, to save again or to start Play from.
    [[nodiscard]] WorldEnvironmentState MakeCurrentState() const;
    /// Values at the current tick, and what the viewport does with each.
    /// @param scene The scene the viewport shows.
    [[nodiscard]] QList<EnvironmentChannel> DescribeChannels(const RenderScene& scene) const;

private:
    void appendWeatherChannels(const RenderScene& scene, QList<EnvironmentChannel>& inoutChannels) const;

    WorldEnvironmentState mState;
    /// The World's climate, kept to replay a jump; empty without a climate.
    gameplay::weather::WeatherSimulation mSimulation;
    first_person::PlayableRain mRain;
    QString mClimateProblem;
    foundation::uint64 mTick = 0;
    /// Seconds of Play per Earth day; zero keeps the calendar fixed.
    foundation::float64 mDayLengthSeconds = 0;
    bool mIsOpen = false;
};
} // namespace ludus::editor
