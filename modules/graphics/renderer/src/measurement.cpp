#include <ludus/graphics/renderer/measurement.hpp>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
using Status = MeasurementStatus;
using Contributions = BorrowedView<const MeasurementContribution>;
using Fields = BorrowedView<const SensorField>;
constexpr usize ROUTES_PER_EVENT = 3;
constexpr float64 MIS_SUM_TOLERANCE = 1e-12;

bool IsValidDomain(const MeasurementDomain& domain) noexcept
{
    return domain.Footprint != 0 && domain.Exposure != 0 && domain.Response != 0 && domain.Coherence != 0 &&
           (domain.Units == MeasurementUnits::LinearChannel || domain.Units == MeasurementUnits::RelativePower ||
            domain.Units == MeasurementUnits::BandPower);
}

bool IsValidEvent(MeasurementEvent event) noexcept
{
    return event.Receiver != 0 && event.Emitter != 0 && event.PathEvent != 0;
}

bool IsSameEvent(MeasurementEvent left, MeasurementEvent right) noexcept
{
    return left.Receiver == right.Receiver && left.Emitter == right.Emitter && left.PathEvent == right.PathEvent &&
           left.Vertex == right.Vertex;
}

Status CheckDomain(const MeasurementDomain& target, const MeasurementDomain& actual) noexcept
{
    if (IsValidDomain(actual) == false)
    {
        return Status::InvalidInput;
    }
    if (target.Units != actual.Units)
    {
        return actual.Units == MeasurementUnits::BandPower && target.Units == MeasurementUnits::LinearChannel
                   ? Status::MissingConversion
                   : Status::IncompatibleUnits;
    }
    if (actual.Footprint != target.Footprint || actual.Exposure != target.Exposure ||
        actual.Response != target.Response || actual.Coherence != target.Coherence)
    {
        return Status::IncompatibleDomain;
    }
    return Status::Ready;
}

struct Routes final
{
    const MeasurementContribution* NextEventOrNull = nullptr;
    const MeasurementContribution* ContinuationOrNull = nullptr;
    const MeasurementContribution* IndependentOrNull = nullptr;
};

Status AddRoute(const MeasurementContribution& contribution, Routes& inoutRoutes) noexcept
{
    if (math::IsFinite(contribution.Value) == false || math::IsFinite(contribution.Weight) == false)
    {
        return Status::InvalidInput;
    }
    if (contribution.Weight < 0 || contribution.Weight > 1 ||
        (contribution.Route == MeasurementRoute::Independent && contribution.Weight != 1))
    {
        return Status::InvalidWeights;
    }
    switch (contribution.Route)
    {
        case MeasurementRoute::NextEvent:
            if (inoutRoutes.NextEventOrNull != nullptr)
            {
                return Status::Overlap;
            }
            inoutRoutes.NextEventOrNull = &contribution;
            break;
        case MeasurementRoute::Continuation:
            if (inoutRoutes.ContinuationOrNull != nullptr)
            {
                return Status::Overlap;
            }
            inoutRoutes.ContinuationOrNull = &contribution;
            break;
        case MeasurementRoute::Independent:
            if (inoutRoutes.IndependentOrNull != nullptr)
            {
                return Status::Overlap;
            }
            inoutRoutes.IndependentOrNull = &contribution;
            break;
        default:
            return Status::InvalidInput;
    }
    return Status::Ready;
}

Status EvaluateEvent(const MeasurementAssignment& assignment, const Routes& routes, float64& outValue) noexcept
{
    const float64 fraction = assignment.CameraFraction;
    const MeasurementOwner owner = assignment.Owner;
    if (owner != MeasurementOwner::Camera && owner != MeasurementOwner::Replacement &&
        owner != MeasurementOwner::Mixture)
    {
        return Status::InvalidInput;
    }
    if (math::IsFinite(fraction) == false || (owner == MeasurementOwner::Camera && fraction != 1) ||
        (owner == MeasurementOwner::Replacement && fraction != 0) ||
        (owner == MeasurementOwner::Mixture && (fraction <= 0 || fraction >= 1)))
    {
        return Status::InvalidWeights;
    }
    if ((fraction == 1 && routes.IndependentOrNull != nullptr) ||
        (fraction == 0 && (routes.NextEventOrNull != nullptr || routes.ContinuationOrNull != nullptr)))
    {
        return Status::Overlap;
    }
    if ((fraction < 1 && routes.IndependentOrNull == nullptr) ||
        (fraction > 0 && (routes.NextEventOrNull == nullptr || routes.ContinuationOrNull == nullptr)))
    {
        return Status::Gap;
    }
    float64 value = 0;
    if (fraction > 0)
    {
        const MeasurementContribution& light = *routes.NextEventOrNull;
        const MeasurementContribution& hit = *routes.ContinuationOrNull;
        if (math::Abs(light.Weight + hit.Weight - 1) > MIS_SUM_TOLERANCE)
        {
            return Status::InvalidWeights;
        }
        value = fraction * (light.Value * light.Weight + hit.Value * hit.Weight);
    }
    if (fraction < 1)
    {
        value += (1 - fraction) * routes.IndependentOrNull->Value;
    }
    outValue = value;
    return Status::Ready;
}

float64 MeasureBand(Fields fields, uint32 wavelength, usize& inoutMatched) noexcept
{
    float64 power = 0;
    for (usize i = 0; i < fields.GetSize(); ++i)
    {
        const SensorField& seed = fields[i];
        if (seed.WavelengthNanometers != wavelength)
        {
            continue;
        }
        ++inoutMatched;
        // Only the first term of a group emits power, including nonadjacent terms.
        WaveField sum{};
        for (usize j = 0; j < fields.GetSize(); ++j)
        {
            const SensorField& term = fields[j];
            if (term.WavelengthNanometers == wavelength && term.Group == seed.Group)
            {
                if (j < i)
                {
                    break;
                }
                sum.Real += term.Amplitude.Real;
                sum.Imaginary += term.Amplitude.Imaginary;
            }
        }
        power += sum.Real * sum.Real + sum.Imaginary * sum.Imaginary;
    }
    return power;
}
} // namespace

MeasurementStatus ComposeMeasurement(const MeasurementDomain& target,
                                     BorrowedView<const MeasurementAssignment> assignments,
                                     Contributions contributions,
                                     float64& outValue) noexcept
{
    if (IsValidDomain(target) == false || assignments.IsValid() == false || contributions.IsValid() == false ||
        assignments.GetSize() > MAX_MEASUREMENT_ROWS ||
        contributions.GetSize() > ROUTES_PER_EVENT * MAX_MEASUREMENT_ROWS)
    {
        return Status::InvalidInput;
    }
    if (assignments.IsEmpty() == true)
    {
        return Status::Gap;
    }
    usize matched = 0;
    float64 total = 0;
    for (usize i = 0; i < assignments.GetSize(); ++i)
    {
        const MeasurementAssignment& assignment = assignments[i];
        if (IsValidEvent(assignment.Event) == false)
        {
            return Status::InvalidInput;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (IsSameEvent(assignment.Event, assignments[j].Event) == true)
            {
                return Status::Overlap;
            }
        }
        Routes routes;
        for (const MeasurementContribution& contribution : contributions)
        {
            if (IsSameEvent(assignment.Event, contribution.Event) == false)
            {
                continue;
            }
            ++matched;
            const Status domain = CheckDomain(target, contribution.Domain);
            if (domain != Status::Ready)
            {
                return domain;
            }
            const Status route = AddRoute(contribution, routes);
            if (route != Status::Ready)
            {
                return route;
            }
        }
        float64 value = 0;
        const Status status = EvaluateEvent(assignment, routes, value);
        if (status != Status::Ready)
        {
            return status;
        }
        total += value;
    }
    if (matched != contributions.GetSize())
    {
        return Status::OutsideSupport;
    }
    if (math::IsFinite(total) == false)
    {
        return Status::InvalidInput;
    }
    outValue = total;
    return Status::Ready;
}

MeasurementStatus IntegrateSensorChannel(const MeasurementDomain& target,
                                         MeasurementEvent event,
                                         BorrowedView<const SensorBand> bands,
                                         Fields fields,
                                         MeasurementContribution& outEstimate) noexcept
{
    if (IsValidDomain(target) == false || IsValidEvent(event) == false || bands.IsValid() == false ||
        fields.IsValid() == false || bands.GetSize() > MAX_MEASUREMENT_ROWS || fields.GetSize() > MAX_MEASUREMENT_ROWS)
    {
        return Status::InvalidInput;
    }
    if (target.Units != MeasurementUnits::LinearChannel)
    {
        return Status::IncompatibleUnits;
    }
    if (bands.IsEmpty() == true)
    {
        return Status::MissingConversion;
    }
    for (const SensorField& field : fields)
    {
        if (field.Group == 0 || field.WavelengthNanometers == 0 || math::IsFinite(field.Amplitude.Real) == false ||
            math::IsFinite(field.Amplitude.Imaginary) == false)
        {
            return Status::InvalidInput;
        }
    }
    usize matched = 0;
    float64 value = 0;
    for (usize i = 0; i < bands.GetSize(); ++i)
    {
        const SensorBand& band = bands[i];
        if (band.WavelengthNanometers == 0 || math::IsFinite(band.PowerScale) == false || band.PowerScale <= 0 ||
            math::IsFinite(band.ResponseWeight) == false)
        {
            return Status::MissingConversion;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (bands[j].WavelengthNanometers == band.WavelengthNanometers)
            {
                return Status::Overlap;
            }
        }
        const usize before = matched;
        const float64 power = MeasureBand(fields, band.WavelengthNanometers, matched);
        if (matched == before)
        {
            return Status::Gap;
        }
        value += power * band.PowerScale * band.ResponseWeight;
    }
    if (matched != fields.GetSize())
    {
        return Status::MissingConversion;
    }
    if (math::IsFinite(value) == false)
    {
        return Status::InvalidInput;
    }
    outEstimate = { .Domain = target, .Event = event, .Value = value };
    return Status::Ready;
}
} // namespace ludus::graphics::renderer
