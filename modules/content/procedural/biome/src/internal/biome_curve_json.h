#pragma once

// JSON spelling of suitability curves shared by biome definitions and habitat recipes.

#include "biome_json.h"

namespace ludus::content::procedural::biome_json
{
/// Elements of a curve point: [value, suitability].
inline constexpr usize POINT_ELEMENTS = 2;
/// Every curve unit spelling, for a reader's repair text.
inline constexpr std::string_view UNIT_NAMES = "metres, rise_over_run, slope_degrees, radians_clockwise_from_north, "
                                               "degrees_clockwise_from_north, inverse_metres, unit_fraction, percent, "
                                               "sample_count, degrees_celsius, millimetres_per_hour, metres_per_second";

/// Reads an array of [value, suitability] pairs; their order and ranges are left to validation.
[[nodiscard]] inline BiomeStatus ReadCurvePoints(JsonValue points,
                                                 const PathBuffer& path,
                                                 SourceFailure& inoutFailure,
                                                 BiomeSuitabilityCurve& outCurve) noexcept
{
    if (points.Array() == false)
    {
        return inoutFailure.Malformed(path, "Expected an array of [value, suitability] pairs.");
    }
    if (points.Count() > MAX_BIOME_CURVE_POINTS)
    {
        return inoutFailure.Capacity(path, MAX_BIOME_CURVE_POINTS);
    }
    for (usize i = 0; i < points.Count(); ++i)
    {
        const JsonValue pair = points.At(i);
        const PathBuffer pointPath = MakePath(path, i);
        BiomeCurvePoint point{};
        if (pair.Array() == false || pair.Count() != POINT_ELEMENTS ||
            ReadNumber(pair.At(0), pointPath, 0, inoutFailure, point.Value) != BiomeStatus::Success ||
            ReadNumber(pair.At(1), pointPath, 0, inoutFailure, point.Suitability) != BiomeStatus::Success)
        {
            return inoutFailure.Malformed(pointPath, "Expected [value, suitability] with two finite numbers.");
        }
        if (outCurve.Points.TryAdd(point) == false)
        {
            return inoutFailure.Capacity(path, MAX_BIOME_CURVE_POINTS);
        }
    }
    return BiomeStatus::Success;
}

/// Writes the points of a curve on one line.
inline void WriteCurvePoints(const BiomeSuitabilityCurve& curve, CanonicalWriter& inoutWriter) noexcept
{
    inoutWriter.Raw("[");
    for (usize point = 0; point < curve.Points.GetSize(); ++point)
    {
        inoutWriter.Raw(point == 0 ? "[" : ", [");
        inoutWriter.Number(curve.Points[point].Value);
        inoutWriter.Raw(", ");
        inoutWriter.Number(curve.Points[point].Suitability);
        inoutWriter.Raw("]");
    }
    inoutWriter.Raw("]");
}
} // namespace ludus::content::procedural::biome_json
