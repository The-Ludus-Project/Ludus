#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/measurement.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
using renderer::MeasurementAssignment;
using renderer::MeasurementContribution;
using renderer::MeasurementDomain;
using renderer::MeasurementEvent;
using renderer::MeasurementOwner;
using renderer::MeasurementRoute;
using renderer::MeasurementUnits;
using renderer::SensorBand;
using renderer::SensorField;
using Status = renderer::MeasurementStatus;

namespace
{
constexpr MeasurementDomain CHANNEL{1, 2, 3, 4, MeasurementUnits::LinearChannel};
constexpr MeasurementEvent FIRST{1, 2, 1, 0};
constexpr MeasurementEvent SECOND{1, 2, 1, 1};
constexpr usize BAND_COUNT = 2;
constexpr usize FIELD_COUNT = 4;
constexpr usize ROUTE_COUNT = 4;
constexpr StaticArray<SensorBand, BAND_COUNT> BANDS{{{450, 1, 0.25}, {650, 1, 0.75}}};
// Nonadjacent coherent terms at 650 nm. At 450 nm, independent opposite phases cannot cancel.
constexpr StaticArray<SensorField, FIELD_COUNT> FIELDS{{
    {650, 1, {0, 1}},
    {450, 1, {1, 0}},
    {450, 2, {-1, 0}},
    {650, 1, {0, 1}},
}};
} // namespace

TEST_CASE("Sensor integration preserves interference within a band and independence across groups",
          "[renderer][measurement]")
{
    MeasurementContribution result;
    StaticArray<SensorField, FIELD_COUNT> fields = FIELDS;
    REQUIRE(IntegrateSensorChannel(CHANNEL, FIRST, BANDS, fields, result) == Status::Ready);
    CHECK(result.Value == 3.5);
    CHECK(result.Route == MeasurementRoute::Independent);
    CHECK(result.Domain.Response == CHANNEL.Response);
    fields[3].Amplitude.Imaginary = -1;
    REQUIRE(IntegrateSensorChannel(CHANNEL, FIRST, BANDS, fields, result) == Status::Ready);
    CHECK(result.Value == 0.5);
    fields[3].Group = 2;
    REQUIRE(IntegrateSensorChannel(CHANNEL, FIRST, BANDS, fields, result) == Status::Ready);
    CHECK(result.Value == 2);
    StaticArray<SensorBand, BAND_COUNT> calibration = BANDS;
    calibration[1].PowerScale = 2;
    REQUIRE(IntegrateSensorChannel(CHANNEL, FIRST, calibration, fields, result) == Status::Ready);
    CHECK(result.Value == 3.5);
    calibration[1].PowerScale = 0;
    CHECK(IntegrateSensorChannel(CHANNEL, FIRST, calibration, fields, result) == Status::MissingConversion);
    CHECK(IntegrateSensorChannel(CHANNEL, FIRST, {}, fields, result) == Status::MissingConversion);
    calibration[1] = calibration[0];
    CHECK(IntegrateSensorChannel(CHANNEL, FIRST, calibration, fields, result) == Status::Overlap);
    CHECK(IntegrateSensorChannel(CHANNEL, FIRST, BANDS, {}, result) == Status::Gap);
    fields[3].WavelengthNanometers = 510;
    CHECK(IntegrateSensorChannel(CHANNEL, FIRST, BANDS, fields, result) == Status::MissingConversion);
    CHECK(result.Value == 3.5);
}

TEST_CASE("Each vertex owns a complete MIS pair or a calibrated replacement", "[renderer][measurement]")
{
    StaticArray<MeasurementAssignment, 2> partition{{{FIRST}, {SECOND}}};
    StaticArray<MeasurementContribution, ROUTE_COUNT> routes{{
        {CHANNEL, FIRST, MeasurementRoute::NextEvent, 2, 0.25},
        {CHANNEL, FIRST, MeasurementRoute::Continuation, 4, 0.75},
        {CHANNEL, SECOND, MeasurementRoute::Continuation, 4, 0.25},
        {CHANNEL, SECOND, MeasurementRoute::NextEvent, 8, 0.75},
    }};
    float64 value = 0;
    REQUIRE(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::Ready);
    CHECK(value == 10.5);
    routes[2].Weight = 0.75;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::InvalidWeights);
    routes[2].Weight = 0.25;
    routes[1].Event = SECOND;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::Gap);
    routes[1].Event = FIRST;
    partition[0] = {FIRST, MeasurementOwner::Replacement, 0};
    REQUIRE(IntegrateSensorChannel(CHANNEL, FIRST, BANDS, FIELDS, routes[1]) == Status::Ready);
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::Overlap);
    routes[0].Route = MeasurementRoute::Continuation;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::Overlap);
    CHECK(value == 10.5);
    const BorrowedView<const MeasurementContribution> replaced{&routes[1], ROUTE_COUNT - 1};
    REQUIRE(ComposeMeasurement(CHANNEL, partition, replaced, value) == Status::Ready);
    CHECK(value == 10.5);
    partition[1] = partition[0];
    CHECK(ComposeMeasurement(CHANNEL, partition, replaced, value) == Status::Overlap);
}

TEST_CASE("An explicit overlap weights complete estimates after camera MIS", "[renderer][measurement]")
{
    MeasurementAssignment assignment{FIRST, MeasurementOwner::Mixture, 0.25};
    const BorrowedView<const MeasurementAssignment> partition{&assignment, 1};
    constexpr usize MIXTURE_ROUTES = 3;
    StaticArray<MeasurementContribution, MIXTURE_ROUTES> routes{{
        {CHANNEL, FIRST, MeasurementRoute::NextEvent, 2, 0.5},
        {CHANNEL, FIRST, MeasurementRoute::Continuation, 4, 0.5},
        {CHANNEL, FIRST, MeasurementRoute::Independent, 5},
    }};
    float64 value = 0;
    REQUIRE(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::Ready);
    CHECK(value == 4.5);
    routes[2].Weight = 0.5;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::InvalidWeights);
    routes[2].Weight = 1;
    assignment.CameraFraction = 1;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::InvalidWeights);
    assignment.Owner = MeasurementOwner::Camera;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::Overlap);
    routes[2].Event.Emitter = 1;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::OutsideSupport);
    routes[2].Event = routes[0].Event;
    routes[2].Route = routes[0].Route;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, value) == Status::Overlap);
    CHECK(value == 4.5);
}

TEST_CASE("A rejected optical replacement leaves the active camera value unchanged", "[renderer][measurement]")
{
    const MeasurementAssignment assignment{FIRST, MeasurementOwner::Replacement, 0};
    const BorrowedView<const MeasurementAssignment> partition{&assignment, 1};
    MeasurementContribution optical{CHANNEL, FIRST, MeasurementRoute::Independent, 0.25};
    const BorrowedView<const MeasurementContribution> routes{&optical, 1};
    float64 camera = 3.5;
    optical.Domain.Units = MeasurementUnits::RelativePower;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, camera) == Status::IncompatibleUnits);
    float64 detector = 0;
    REQUIRE(ComposeMeasurement(optical.Domain, partition, routes, detector) == Status::Ready);
    CHECK(detector == optical.Value);
    optical.Domain.Units = MeasurementUnits::BandPower;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, camera) == Status::MissingConversion);
    optical.Domain = CHANNEL;
    ++optical.Domain.Coherence;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, camera) == Status::IncompatibleDomain);
    optical.Domain = CHANNEL;
    ++optical.Domain.Response;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, camera) == Status::IncompatibleDomain);
    optical.Domain = CHANNEL;
    ++optical.Domain.Footprint;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, camera) == Status::IncompatibleDomain);
    optical.Domain = CHANNEL;
    ++optical.Domain.Exposure;
    CHECK(ComposeMeasurement(CHANNEL, partition, routes, camera) == Status::IncompatibleDomain);
    CHECK(ComposeMeasurement(CHANNEL, partition, {nullptr, 1}, camera) == Status::InvalidInput);
    CHECK(ComposeMeasurement(CHANNEL, {&assignment, renderer::MAX_MEASUREMENT_ROWS + 1}, routes, camera) ==
          Status::InvalidInput);
    CHECK(camera == 3.5);
}
