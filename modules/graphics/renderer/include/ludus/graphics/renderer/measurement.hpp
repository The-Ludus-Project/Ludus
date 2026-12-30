#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>

/// @file
/// Host audit of a finite set of raw transport estimates, one output channel at a time.
namespace ludus::graphics::renderer
{
/// Maximum connections, calibration bands or field terms in one bounded host audit.
inline constexpr foundation::usize MAX_MEASUREMENT_ROWS = 256;

/// Quantities accepted by the ownership audit.
enum class MeasurementUnits : foundation::uint8
{
    LinearChannel, ///< Calibrated linear camera or sensor channel, before display conversion.
    RelativePower, ///< Dimensionless detector output without a camera calibration.
    BandPower,     ///< Power in one wavelength band, before sensor integration.
};

/// One measurement shared by all contributions to an output. Identities are nonzero and local to the experiment.
struct MeasurementDomain final
{
    foundation::uint64 Footprint = 0; ///< Spatial integration window and its normalization.
    foundation::uint64 Exposure = 0;  ///< Time interval and its normalization.
    foundation::uint64 Response = 0;  ///< Sensor channel including calibration and quadrature, or detector response.
    foundation::uint64 Coherence = 0; ///< Identity of the partition of paths into coherent groups.
    MeasurementUnits Units = MeasurementUnits::LinearChannel; ///< Physical or sensor units of every estimate.
};

/// One eligible connection. A continuation hit names the preceding scattering vertex, just like light sampling.
struct MeasurementEvent final
{
    foundation::uint64 Receiver = 0;  ///< Nonzero receiver identity.
    foundation::uint64 Emitter = 0;   ///< Nonzero emitter identity.
    foundation::uint64 PathEvent = 0; ///< Nonzero event identity within the vertex, including lobe and support.
    foundation::uint32 Vertex = 0;    ///< Zero-based scattering vertex along the path.
};

/// Complete estimators admitted for one connection.
enum class MeasurementOwner : foundation::uint8
{
    Camera,      ///< Keep both camera routes with their multiple importance sampling weights.
    Replacement, ///< Only the independent estimate may contribute.
    Mixture,     ///< Convex combination of the complete camera and independent estimates.
};

/// One row of the required partition. Each event appears exactly once.
struct MeasurementAssignment final
{
    MeasurementEvent Event{};                          ///< Connection whose support must be covered.
    MeasurementOwner Owner = MeasurementOwner::Camera; ///< Requested estimator.
    foundation::float64 CameraFraction = 1; ///< One for Camera, zero for Replacement, strictly between for Mixture.
};

/// Ways of reaching the same event.
enum class MeasurementRoute : foundation::uint8
{
    NextEvent,    ///< Light sampling at this vertex.
    Continuation, ///< Continuation from this vertex hitting the same emitter.
    Independent,  ///< Complete second estimate, including all coherent interference.
};

/// Raw scalar estimate before applying the route weight. Keep zero draws as explicit records.
struct MeasurementContribution final
{
    MeasurementDomain Domain{};                             ///< Actual measurement produced by this route.
    MeasurementEvent Event{};                               ///< Support shared with competing routes.
    MeasurementRoute Route = MeasurementRoute::Independent; ///< How the value was obtained.
    foundation::float64 Value = 0;  ///< Finite estimate, already divided by the proposal density when applicable.
    foundation::float64 Weight = 1; ///< Paired camera MIS weight or one for a complete independent estimate.
};

/// Outcome of an audit or sensor integration. Rejection leaves the previously accepted result unchanged.
enum class MeasurementStatus : foundation::uint8
{
    Ready,              ///< The requested measurement was produced.
    InvalidInput,       ///< Supply valid views, nonzero identities and finite values within MAX_MEASUREMENT_ROWS.
    Gap,                ///< Supply every required event and both camera routes wherever the camera participates.
    Overlap,            ///< Remove duplicate ownership or declare an explicit mixture.
    OutsideSupport,     ///< Correct the receiver, emitter, event or vertex.
    IncompatibleDomain, ///< Match footprint, exposure, response and coherence or use separate outputs.
    IncompatibleUnits,  ///< Keep relative detector power separate from calibrated linear channels.
    MissingConversion,  ///< Provide the band calibration and integrate the spectrum before combining it.
    InvalidWeights,     ///< Correct the ownership fraction or normalize the paired route weights at this vertex.
};

/// Compose one scalar output from a complete finite partition, without tracing or changing any active estimator.
/// @param target Requested output. Audit distinct outputs in separate calls.
/// @param assignments One row for each required event, borrowed until return.
/// @param contributions Actual routes for those events, borrowed until return. Order is immaterial.
/// @param outValue Replaced only on Ready with the sum over the partition.
/// @return First rejected contract or Ready. Uses no allocation and retains no views.
[[nodiscard]] MeasurementStatus
ComposeMeasurement(const MeasurementDomain& target,
                   foundation::BorrowedView<const MeasurementAssignment> assignments,
                   foundation::BorrowedView<const MeasurementContribution> contributions,
                   foundation::float64& outValue) noexcept;

/// One calibrated wavelength of a linear sensor channel.
struct SensorBand final
{
    foundation::uint32 WavelengthNanometers = 0; ///< Distinct positive band centre.
    foundation::float64 PowerScale = 0;          ///< Positive power per squared unit of field amplitude.
    foundation::float64 ResponseWeight = 0;      ///< Channel response times quadrature weight, applied once.
};

/// One field term at the requested event. Supply explicit zero terms for dark bands.
struct SensorField final
{
    foundation::uint32 WavelengthNanometers = 0; ///< Must match a calibrated band.
    foundation::uint64 Group = 0;                ///< Nonzero coherent group within this wavelength.
    WaveField Amplitude{}; ///< Complex amplitude in the calibration's phase and normalization convention.
};

/// Integrate complex field terms as one independent, calibrated estimate.
/// @param target Linear channel whose response and coherence identities describe the supplied bands and grouping.
/// @param event Connection shared by every field term.
/// @param bands Borrowed calibration table for this channel. Include each wavelength exactly once.
/// @param fields Borrowed terms. Add amplitudes within a group and powers across groups and wavelengths.
/// @param outEstimate Replaced only on Ready. A relative detector power alone supplies no field or calibration.
/// @return Ready or the rejected contract. Does not allocate or retain inputs.
[[nodiscard]] MeasurementStatus IntegrateSensorChannel(const MeasurementDomain& target,
                                                       MeasurementEvent event,
                                                       foundation::BorrowedView<const SensorBand> bands,
                                                       foundation::BorrowedView<const SensorField> fields,
                                                       MeasurementContribution& outEstimate) noexcept;
} // namespace ludus::graphics::renderer
