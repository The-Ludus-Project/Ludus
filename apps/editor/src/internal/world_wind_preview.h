#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/wind.h>
#include <ludus/graphics/renderer/foliage_wind.hpp>

#include <QList>
#include <QString>

// Wind preview of the Environment tool, resolved by the runtime's own wind query so World and Play agree.
// See docs/modules/gameplay/weather.md#world-wind.
namespace ludus::editor
{
/// Latest preview tick at which the cloud tracer is shown: five minutes of Play. The displacement is the sum of every
/// earlier tick, so the preview steps through them.
inline constexpr foundation::uint64 MAX_CLOUD_TRACER_TICKS = 18000;

/// Wind of one preview tick at the inspected position.
struct WorldWindPreview final
{
    /// Readout of the ground receiver and the cloud tracer.
    QString Text;
    /// Lines the viewport draws, in World metres: each source's outer and full-strength circle at its centre's height,
    /// an arrow at the inspected position as long as the air moves in one second, and an arrow at the cloud wind height
    /// for the distance the clouds have moved.
    QList<QList<foundation::math::Vector3>> LinesWorld;
};

/// Convert an immutable GameplayWeather presentation wind snapshot into the renderer's FoliageWindDescription.
/// Returns a calm snapshot when the speed cap is nonpositive or every layer and source is zero.
[[nodiscard]] graphics::renderer::FoliageWindDescription
MakeFoliageWind(const gameplay::weather::WindSnapshot& snapshot, foundation::float32 timeSeconds = 0) noexcept;

/// Resolve the authored wind at a tick and position, without Play overrides.
/// @param climate Loaded climate.
/// @param tick Preview tick at Play's rate.
/// @param positionWorld Inspected position in metres.
/// @return An empty text when the position is outside the climate domain; the source circles are always present.
[[nodiscard]] WorldWindPreview PreviewWorldWind(const gameplay::weather::Climate& climate,
                                                foundation::uint64 tick,
                                                const foundation::math::Vector3d& positionWorld);
} // namespace ludus::editor
