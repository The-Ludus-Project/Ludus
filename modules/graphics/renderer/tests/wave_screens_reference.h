#pragma once
#include <ludus/foundation/base/core.h>

#include "wave_half_plane_point_reference.h"
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>

// The field of a point source behind one or two absorbing half-planes in the plane z = 0 (issue 4165), for the tests of
// the Worlds in tests/scenes/diffraction/virtual-detector. It adds Macdonald's exact field of each edge, credited in
// wave_half_plane_point_reference.h, and places its own receivers, so it shares no code with the detector. Two edges
// are added as the detector's model adds them: V + sum(u_h) with one diffraction per path. Diffraction by both edges in
// turn is absent from the reference and from the detector.
namespace wave_test
{
inline constexpr usize MAX_SCREENS = 2;
/// Simpson intervals of one edge's field. Over the Worlds' windows (k R up to about 2000) the field is within 2e-8 of
/// the default's 60,000 intervals, against an admitted error above 2e-5.
inline constexpr usize SCREEN_INTERVALS = 16000;
/// A half-plane in z = 0 whose edge is parallel to y.
struct Screen final
{
    float64 EdgeXWorld = 0;          ///< x of the edge, in metres.
    bool IsCoveringPositiveX = true; ///< Whether it blocks x above EdgeXWorld, or below it.
};
struct ScreenBench final
{
    math::Vector3d SourceWorld{}; ///< Point source with a positive z, in metres.
    ludus::foundation::StaticArray<Screen, MAX_SCREENS> Screens{};
    usize ScreenCount = 0;
    float64 WavelengthWorld = 0; ///< In metres.
};
/// The cells of a window that faces +z, with its columns along +x and its rows along +y.
struct ReceiverWindow final
{
    math::Vector3d CenterWorld{};
    float64 WidthWorld = 0;
    float64 HeightWorld = 0;
    usize Columns = 1;
    usize Rows = 1;
};
struct ReceiverCell final
{
    usize Column = 0;
    usize Row = 0;
};
/// Midpoint samples of a cell along x and y.
struct CellSamples final
{
    usize AcrossX = 1;
    usize AcrossY = 1;
};
inline float64 ComputePower(WaveField field)
{
    return field.Real * field.Real + field.Imaginary * field.Imaginary;
}
inline float64 ComputeDistance(WaveField first, WaveField second)
{
    return math::Sqrt(ComputePower({first.Real - second.Real, first.Imaginary - second.Imaginary}));
}
/// One screen's exact field at the receiver, relative to the unobstructed source.
inline WaveField
EvaluateScreenField(const ScreenBench& bench, const Screen& screen, const math::Vector3d& receiverWorld)
{
    // Angles from the covered face through +z, the side of the source.
    const float64 side = screen.IsCoveringPositiveX == true ? 1 : -1;
    const float64 sourceX = side * (bench.SourceWorld.X - screen.EdgeXWorld);
    const float64 receiverX = side * (receiverWorld.X - screen.EdgeXWorld);
    const float64 receiverAngle = math::Atan2(receiverWorld.Z, receiverX);
    return EvaluateHalfPlanePointField(
        {
            .SourceRadiusWorld = math::Sqrt(sourceX * sourceX + bench.SourceWorld.Z * bench.SourceWorld.Z),
            .ReceiverRadiusWorld = math::Sqrt(receiverX * receiverX + receiverWorld.Z * receiverWorld.Z),
            .AlongWorld = receiverWorld.Y - bench.SourceWorld.Y,
            .AngleDifference = (receiverAngle < 0 ? receiverAngle + 2 * math::kPi : receiverAngle) -
                               math::Atan2(bench.SourceWorld.Z, sourceX),
            .Wavenumber = 2 * math::kPi / bench.WavelengthWorld,
        },
        SCREEN_INTERVALS);
}
/// The coherent field at the receiver: every edge's diffracted field and the direct field, added before any power.
/// Each screen's exact field holds the direct one, so all but one of them is taken off again. The screens cover
/// disjoint parts of z = 0, so a straight path crosses at most one of them.
inline WaveField EvaluateScreensField(const ScreenBench& bench, const math::Vector3d& receiverWorld)
{
    WaveField total{1, 0};
    for (usize index = 0; index < bench.ScreenCount; ++index)
    {
        const WaveField field = EvaluateScreenField(bench, bench.Screens[index], receiverWorld);
        total = {total.Real + field.Real - 1, total.Imaginary + field.Imaginary};
    }
    return total;
}
/// Centre of midpoint sample (sampleX, sampleY) of a cell; a cell's only sample is its centre.
inline math::Vector3d ComputeReceiverPosition(const ReceiverWindow& window,
                                              const ReceiverCell& cell,
                                              const CellSamples& samples,
                                              const ReceiverCell& sample)
{
    const float64 columnFraction = (static_cast<float64>(cell.Column) + (static_cast<float64>(sample.Column) + 0.5) /
                                                                            static_cast<float64>(samples.AcrossX)) /
                                   static_cast<float64>(window.Columns);
    const float64 rowFraction = (static_cast<float64>(cell.Row) +
                                 (static_cast<float64>(sample.Row) + 0.5) / static_cast<float64>(samples.AcrossY)) /
                                static_cast<float64>(window.Rows);
    return {window.CenterWorld.X + (columnFraction - 0.5) * window.WidthWorld,
            window.CenterWorld.Y + (rowFraction - 0.5) * window.HeightWorld,
            window.CenterWorld.Z};
}
inline math::Vector3d ComputeReceiverCenter(const ReceiverWindow& window, const ReceiverCell& cell)
{
    return ComputeReceiverPosition(window, cell, {}, {});
}
/// Mean relative power over a cell's samples.
inline float64 AverageScreensPower(const ScreenBench& bench,
                                   const ReceiverWindow& window,
                                   const ReceiverCell& cell,
                                   const CellSamples& samples,
                                   bool hasLinearResponse = false)
{
    float64 sum = 0;
    float64 normalization = 0;
    for (usize row = 0; row < samples.AcrossY; ++row)
    {
        for (usize column = 0; column < samples.AcrossX; ++column)
        {
            const math::Vector3d pointWorld =
                ComputeReceiverPosition(window, cell, samples, { .Column = column, .Row = row });
            // Independent calibration from physical coordinates on this axis-aligned window.
            const float64 weight =
                hasLinearResponse == true ? 1 + 2 * (pointWorld.X - window.CenterWorld.X) / window.WidthWorld : 1;
            sum += weight * ComputePower(EvaluateScreensField(bench, pointWorld));
            normalization += weight;
        }
    }
    return sum / normalization;
}
} // namespace wave_test
