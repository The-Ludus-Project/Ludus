#include "terrain_route_reference.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain::tests
{
namespace
{
namespace math = foundation::math;
using foundation::Array;

constexpr float64 INFINITE_COST = 1.0e30;
constexpr float64 HALF_BEND = 0.41421356237309503;
constexpr int32 REACH = 4;

struct Direction final
{
    int32 X = 0;
    int32 Z = 0;
    float64 Length = 0;
    uint32 BendRun = 1;
    uint32 EndRun = 1;
};

struct Point final
{
    float64 X = 0;
    float64 Z = 0;
};

/// A graded piece of road or a crossing along one direction.
struct Piece final
{
    bool IsAllowed = false;
    uint32 Steps = 0;
    float64 Cost = 0;
};

class Reference final
{
public:
    Reference(const TerrainRouteScene& scene, const TerrainRouteClass& routeClass) : mScene(scene), mClass(routeClass)
    {
        for (int32 z = -REACH; z <= REACH; ++z)
        {
            for (int32 x = -REACH; x <= REACH; ++x)
            {
                bool isPrimitive = x != 0 || z != 0;
                for (int32 divisor = 2; divisor <= REACH; ++divisor)
                {
                    isPrimitive = isPrimitive == true && (x % divisor != 0 || z % divisor != 0);
                }
                if (isPrimitive == true)
                {
                    Direction direction;
                    direction.X = x;
                    direction.Z = z;
                    direction.Length = getLength(x * getSpacingX(), z * getSpacingZ());
                    const float64 leg = 2 * HALF_BEND * static_cast<float64>(mClass.MinimumBendRadiusMetres);
                    direction.BendRun = countRun(leg, direction.Length);
                    direction.EndRun = countRun(leg / 2, direction.Length);
                    mDirections.Add(direction);
                }
            }
        }
    }

    [[nodiscard]] RouteReference Solve(uint32 from, uint32 to)
    {
        // State: sample, direction, whether the route has turned, steps since the last turn (capped).
        uint32 cap = 1;
        for (const Direction& direction : mDirections)
        {
            cap = math::Max(cap, direction.BendRun);
        }
        const uint32 samples = mScene.Grid.Columns * mScene.Grid.Rows;
        const uint32 runs = cap + 1;
        const uint32 directions = static_cast<uint32>(mDirections.GetSize());
        const auto getState = [runs, directions](uint32 sample, uint32 direction, uint32 hasTurned, uint32 run) {
            return (((((sample * directions) + direction) * 2) + hasTurned) * runs) + run;
        };
        Array<Piece> pieces;
        Array<float64> pads;
        for (uint32 sample = 0; sample < samples; ++sample)
        {
            pads.Add(getPadCost(sample));
            for (const Direction& direction : mDirections)
            {
                pieces.Add(makePiece(sample, direction));
            }
        }
        Array<float64> costs;
        costs.Resize(static_cast<usize>(samples) * directions * 2 * runs, INFINITE_COST);
        for (uint32 direction = 0; direction < directions; ++direction)
        {
            costs[getState(from, direction, 0, 0)] = 0;
        }
        bool hasChanged = true;
        while (hasChanged == true)
        {
            hasChanged = false;
            const auto lower = [&costs, &hasChanged](uint32 state, float64 cost) {
                if (cost < costs[state])
                {
                    costs[state] = cost;
                    hasChanged = true;
                }
            };
            for (uint32 sample = 0; sample < samples; ++sample)
            {
                for (uint32 direction = 0; direction < directions; ++direction)
                {
                    const Piece& piece = pieces[(static_cast<usize>(sample) * directions) + direction];
                    for (uint32 hasTurned = 0; hasTurned < 2; ++hasTurned)
                    {
                        const Direction& heading = mDirections[direction];
                        for (uint32 run = 0; run < runs; ++run)
                        {
                            const float64 cost = costs[getState(sample, direction, hasTurned, run)];
                            if (cost >= INFINITE_COST)
                            {
                                continue;
                            }
                            if (piece.IsAllowed == true)
                            {
                                lower(getState(step(sample, heading, piece.Steps),
                                               direction,
                                               hasTurned,
                                               math::Min(run + piece.Steps, cap)),
                                      cost + piece.Cost);
                            }
                            if (run < (hasTurned == 0 ? heading.EndRun : heading.BendRun))
                            {
                                continue;
                            }
                            for (uint32 next = 0; next < directions; ++next)
                            {
                                const float64 turn = next == direction
                                                         ? INFINITE_COST
                                                         : getTurnCost(heading, mDirections[next], pads[sample]);
                                if (turn < INFINITE_COST)
                                {
                                    lower(getState(sample, next, 1, 0), cost + turn);
                                }
                            }
                        }
                    }
                }
            }
        }
        RouteReference result;
        result.CostMetres = INFINITE_COST;
        for (uint32 direction = 0; direction < directions; ++direction)
        {
            for (uint32 run = 1; run < runs; ++run)
            {
                // A straight route has no bend to fit; the last leg of any other needs half a bend's length.
                result.CostMetres = math::Min(result.CostMetres, costs[getState(to, direction, 0, run)]);
                if (run >= mDirections[direction].EndRun)
                {
                    result.CostMetres = math::Min(result.CostMetres, costs[getState(to, direction, 1, run)]);
                }
            }
        }
        result.HasRoute = result.CostMetres < INFINITE_COST;
        return result;
    }

private:
    [[nodiscard]] float64 getSpacingX() const
    {
        return static_cast<float64>(mScene.Grid.SpacingXMetres);
    }
    [[nodiscard]] float64 getSpacingZ() const
    {
        return static_cast<float64>(mScene.Grid.SpacingZMetres);
    }
    [[nodiscard]] static float64 getLength(float64 x, float64 z)
    {
        return math::Sqrt((x * x) + (z * z));
    }
    [[nodiscard]] static uint32 countRun(float64 metres, float64 step)
    {
        uint32 count = 1;
        while (static_cast<float64>(count) * step < metres - (step * 1.0e-6))
        {
            ++count;
        }
        return count;
    }
    [[nodiscard]] Point getPoint(uint32 sample) const
    {
        const uint32 row = sample / mScene.Grid.Columns;
        return
        {
            .X = static_cast<float64>(sample % mScene.Grid.Columns) * getSpacingX(),
            .Z = static_cast<float64>(row) * getSpacingZ(),
        };
    }
    [[nodiscard]] bool canStep(uint32 sample, const Direction& direction, uint32 steps) const
    {
        const int32 x = static_cast<int32>(sample % mScene.Grid.Columns) + (direction.X * static_cast<int32>(steps));
        const int32 z = static_cast<int32>(sample / mScene.Grid.Columns) + (direction.Z * static_cast<int32>(steps));
        return x >= 0 && z >= 0 && x < static_cast<int32>(mScene.Grid.Columns) &&
               z < static_cast<int32>(mScene.Grid.Rows);
    }
    [[nodiscard]] uint32 step(uint32 sample, const Direction& direction, uint32 steps) const
    {
        const int32 offset =
            ((direction.Z * static_cast<int32>(mScene.Grid.Columns)) + direction.X) * static_cast<int32>(steps);
        return static_cast<uint32>(static_cast<int32>(sample) + offset);
    }

    /// Barycentric interpolation inside the cell's two triangles.
    [[nodiscard]] float64 interpolate(foundation::BorrowedView<const float32> field, Point point) const
    {
        const float64 columns = static_cast<float64>(mScene.Grid.Columns - 1);
        const float64 rows = static_cast<float64>(mScene.Grid.Rows - 1);
        const float64 x = math::Min(math::Max(point.X / getSpacingX(), 0.0), columns);
        const float64 z = math::Min(math::Max(point.Z / getSpacingZ(), 0.0), rows);
        const float64 column = math::Min(math::Floor(x), columns - 1);
        const float64 row = math::Min(math::Floor(z), rows - 1);
        const auto get = [this, field, column, row](uint32 right, uint32 down) {
            const usize index =
                ((static_cast<usize>(row) + down) * mScene.Grid.Columns) + static_cast<usize>(column) + right;
            return static_cast<float64>(field[index]);
        };
        const float64 u = x - column;
        const float64 v = z - row;
        return u + v <= 1 ? (get(0, 0) * (1 - u - v)) + (get(1, 0) * u) + (get(0, 1) * v)
                          : (get(1, 1) * (u + v - 1)) + (get(0, 1) * (1 - u)) + (get(1, 0) * (1 - v));
    }
    [[nodiscard]] float64 getGround(Point point) const
    {
        return interpolate(mScene.ElevationMetres, point);
    }
    [[nodiscard]] float64 getWater(Point point) const
    {
        const float64 depth = mScene.WaterSurfaceMetres.GetSize() == 0
                                  ? 0
                                  : interpolate(mScene.WaterSurfaceMetres, point) - getGround(point);
        return depth > 0.01 ? depth : 0;
    }
    [[nodiscard]] bool isDryAcross(Point point, Point side) const
    {
        return getWater(point) == 0 && getWater({ .X = point.X + side.X, .Z = point.Z + side.Z }) == 0 &&
               getWater({ .X = point.X - side.X, .Z = point.Z - side.Z }) == 0;
    }
    [[nodiscard]] bool isProtected(Point from, Point to, float64 reach) const
    {
        for (const TerrainProtectedArea& area : mScene.ProtectedAreas)
        {
            // Distance to the segment by its perpendicular foot or its nearer end.
            const float64 dx = to.X - from.X;
            const float64 dz = to.Z - from.Z;
            const float64 length = getLength(dx, dz);
            const float64 ax = static_cast<float64>(area.CentreMetres.X) - from.X;
            const float64 az = static_cast<float64>(area.CentreMetres.Y) - from.Z;
            const float64 along = length > 0 ? ((ax * dx) + (az * dz)) / length : 0;
            float64 distance = math::Min(getLength(ax, az), getLength(ax - dx, az - dz));
            if (along > 0 && along < length)
            {
                distance = math::Abs((ax * dz) - (az * dx)) / length;
            }
            if (distance < reach + static_cast<float64>(area.RadiusMetres))
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] Piece makePiece(uint32 sample, const Direction& direction) const
    {
        Piece piece;
        if (canStep(sample, direction, 1) == false)
        {
            return piece;
        }
        const Point from = getPoint(sample);
        const float64 half = static_cast<float64>(mClass.WidthMetres) / 2;
        const Point side
        {
            .X = -static_cast<float64>(direction.Z) * getSpacingZ() * half / direction.Length,
            .Z = static_cast<float64>(direction.X) * getSpacingX() * half / direction.Length,
        };
        piece.Steps = 1;
        if (isWet(from, getPoint(step(sample, direction, 1)), side) == true)
        {
            if (mClass.Crossing == TerrainCrossingPolicy::None || isDryAcross(from, side) == false)
            {
                return piece;
            }
            while (isDryAcross(getPoint(step(sample, direction, piece.Steps)), side) == false)
            {
                ++piece.Steps;
                if (canStep(sample, direction, piece.Steps) == false)
                {
                    return piece;
                }
            }
            measureCrossing(from, getPoint(step(sample, direction, piece.Steps)), side, piece);
            return piece;
        }
        measureRoad(from, getPoint(step(sample, direction, 1)), side, piece);
        return piece;
    }
    [[nodiscard]] uint32 countStations(Point from, Point to) const
    {
        const float64 spacing = math::Min(getSpacingX(), getSpacingZ());
        return math::Max(static_cast<uint32>(math::Ceil(getLength(to.X - from.X, to.Z - from.Z) / spacing)), 1U);
    }
    [[nodiscard]] static Point mix(Point from, Point to, float64 share)
    {
        return { .X = from.X + ((to.X - from.X) * share), .Z = from.Z + ((to.Z - from.Z) * share) };
    }
    [[nodiscard]] bool isWet(Point from, Point to, Point side) const
    {
        const uint32 stations = countStations(from, to);
        for (uint32 station = 0; station <= stations; ++station)
        {
            if (isDryAcross(mix(from, to, static_cast<float64>(station) / stations), side) == false)
            {
                return true;
            }
        }
        return false;
    }
    void measureRoad(Point from, Point to, Point side, Piece& outPiece) const
    {
        const float64 length = getLength(to.X - from.X, to.Z - from.Z);
        const float64 rise = getGround(to) - getGround(from);
        const uint32 stations = countStations(from, to);
        float64 volume = 0;
        float64 deepest = 0;
        for (uint32 station = 0; station <= stations; ++station)
        {
            const float64 share = static_cast<float64>(station) / stations;
            const Point centre = mix(from, to, share);
            const float64 road = getGround(from) + (rise * share);
            const float64 middle = math::Abs(getGround(centre) - road);
            const float64 left = math::Abs(getGround({ .X = centre.X + side.X, .Z = centre.Z + side.Z }) - road);
            const float64 right = math::Abs(getGround({ .X = centre.X - side.X, .Z = centre.Z - side.Z }) - road);
            const float64 area = static_cast<float64>(mClass.WidthMetres) * ((left / 4) + (middle / 2) + (right / 4));
            volume += area * (length / stations) * (station == 0 || station == stations ? 0.5 : 1);
            deepest = math::Max(deepest, math::Max(middle, math::Max(left, right)));
        }
        outPiece.IsAllowed = math::Abs(rise) / length <= static_cast<float64>(mClass.MaximumGrade) &&
                             deepest <= static_cast<float64>(mClass.MaximumEarthworkMetres) &&
                             isProtected(from, to, static_cast<float64>(mClass.WidthMetres) / 2) == false;
        outPiece.Cost = length + (static_cast<float64>(mClass.ClimbCost) * math::Abs(rise)) +
                        (static_cast<float64>(mClass.EarthworkCost) * volume);
    }
    void measureCrossing(Point from, Point to, Point side, Piece& outPiece) const
    {
        const float64 length = getLength(to.X - from.X, to.Z - from.Z);
        const float64 rise = getGround(to) - getGround(from);
        const uint32 stations = countStations(from, to);
        bool isClear = true;
        float64 depth = 0;
        for (uint32 station = 0; station <= stations; ++station)
        {
            const float64 share = static_cast<float64>(station) / stations;
            const Point centre = mix(from, to, share);
            const float64 deck = getGround(from) + (rise * share);
            for (const float64 sign : {-1.0, 0.0, 1.0})
            {
                const Point point{ .X = centre.X + (side.X * sign), .Z = centre.Z + (side.Z * sign) };
                const float64 water = getWater(point);
                depth = math::Max(depth, water);
                isClear = isClear == true && (water == 0 || getGround(point) + water <= deck) &&
                          getGround(point) - deck <= static_cast<float64>(mClass.MaximumEarthworkMetres);
            }
        }
        outPiece.IsAllowed = length <= static_cast<float64>(mClass.MaximumSpanMetres) &&
                             math::Abs(rise) / length <= static_cast<float64>(mClass.MaximumGrade) &&
                             isProtected(from, to, static_cast<float64>(mClass.WidthMetres) / 2) == false &&
                             (mClass.Crossing == TerrainCrossingPolicy::Ford
                                  ? depth <= static_cast<float64>(mClass.MaximumFordDepthMetres)
                                  : isClear);
        outPiece.Cost = static_cast<float64>(mClass.CrossingCost) +
                        (length * static_cast<float64>(mClass.CrossingCostPerMetre)) +
                        (static_cast<float64>(mClass.ClimbCost) * math::Abs(rise));
    }
    [[nodiscard]] float64 getPadCost(uint32 sample) const
    {
        const Point centre = getPoint(sample);
        const float64 radius =
            static_cast<float64>(mClass.MinimumBendRadiusMetres) + (static_cast<float64>(mClass.WidthMetres) / 2);
        if (centre.X < radius || centre.Z < radius ||
            centre.X + radius > static_cast<float64>(mScene.Grid.Columns - 1) * getSpacingX() ||
            centre.Z + radius > static_cast<float64>(mScene.Grid.Rows - 1) * getSpacingZ() ||
            isProtected(centre, centre, radius) == true)
        {
            return INFINITE_COST;
        }
        float64 volume = 0;
        for (uint32 other = 0; other < mScene.Grid.Columns * mScene.Grid.Rows; ++other)
        {
            const Point point = getPoint(other);
            if (getLength(point.X - centre.X, point.Z - centre.Z) > radius)
            {
                continue;
            }
            const float64 deviation = math::Abs(getGround(point) - getGround(centre));
            if (deviation > static_cast<float64>(mClass.MaximumEarthworkMetres) || getWater(point) > 0)
            {
                return INFINITE_COST;
            }
            volume += deviation * getSpacingX() * getSpacingZ();
        }
        return static_cast<float64>(mClass.SwitchbackCost) + (volume * static_cast<float64>(mClass.EarthworkCost));
    }
    [[nodiscard]] float64 getTurnCost(const Direction& from, const Direction& to, float64 padCost) const
    {
        const float64 cosine =
            ((from.X * getSpacingX() * to.X * getSpacingX()) + (from.Z * getSpacingZ() * to.Z * getSpacingZ())) /
            (from.Length * to.Length);
        // 45 and 160 degrees.
        return cosine > 0.7071067 ? 0 : (cosine > -0.9396926 ? padCost : INFINITE_COST);
    }

    TerrainRouteScene mScene;
    TerrainRouteClass mClass;
    Array<Direction> mDirections;
};
} // namespace

RouteReference SolveRouteReference(const TerrainRouteScene& scene,
                                   const TerrainRouteClass& routeClass,
                                   uint32 fromSample,
                                   uint32 toSample)
{
    return Reference(scene, routeClass).Solve(fromSample, toSample);
}
} // namespace ludus::content::terrain::tests
