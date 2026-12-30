// Offline controls for the linear interval assumption in the storm collar. Arbitrary
// vertex and edge motion is deliberately outside the matching-grid runtime.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>

#include <cstdio>
#include <initializer_list>

namespace ludus::world_demo::collar
{
namespace
{
using namespace foundation::math;
using foundation::uint32;

enum class Feature : foundation::uint8
{
    Vertex,
    Edge,
};

struct Sweep final
{
    float64 Offset = 0;
    float64 Height = 0;
    float64 Scale = 1;
    Feature Kind = Feature::Vertex;
    bool IsReversed = false;
    bool IsLinear = false;
    bool IsCoplanar = false;
};

struct Contacts final
{
    uint32 Count = 0;
    float64 First = 1;
};

// Both reduced features use the same ruled plane z = x(t) * u. The edge
// runs along v through the test point and meets the sloping edge at v = 0.
float64 EvaluateVolume(const Sweep& sweep, float64 time, bool& outIsInside) noexcept
{
    const float64 x = time - 0.5;
    const float64 slope = sweep.IsLinear == true ? 0 : x;
    const float64 z = sweep.IsCoplanar == true ? 0 : x / 4 + sweep.Offset;
    const Vector3d point = Vector3d{(1 + x) / 4, sweep.Height, z} * sweep.Scale;
    const Vector3d edge = Vector3d{1, 0, slope} * sweep.Scale;
    const Vector3d side{0, sweep.Scale, 0};
    const Vector3d a = sweep.IsReversed == true ? edge : Vector3d{};
    const Vector3d b = sweep.IsReversed == true ? Vector3d{} : edge;
    if (sweep.Kind == Feature::Edge)
    {
        const Vector3d other = point - side * 0.5;
        outIsInside = other.Y <= 0 && (point + side * 0.5).Y >= 0 && point.X >= 0 && point.X <= sweep.Scale;
        return Dot(other - a, Cross(b - a, side));
    }
    outIsInside = point.X >= 0 && point.Y >= 0 && point.X + point.Y <= sweep.Scale;
    return Dot(point - a, Cross(b - a, side - a));
}

// Thanks to the author of Ludus #1206 for the repeated-root control and exact
// dyadic offsets (https://github.com/The-Ludus-Project/Ludus/issues/1206#issuecomment-7247404833).
// These dyadic paths are at most quadratic. Endpoints alone miss both
// the repeated root and the two-crossing case. Touch counts as contact.
Contacts Classify(const Sweep& sweep) noexcept
{
    bool isInside = false;
    const float64 start = EvaluateVolume(sweep, 0, isInside);
    const float64 middle = EvaluateVolume(sweep, 0.5, isInside);
    const float64 end = EvaluateVolume(sweep, 1, isInside);
    const float64 quadratic = 2 * (start + end - 2 * middle);
    const float64 linear = end - start - quadratic;
    Contacts contacts;
    const auto consider = [&](float64 time) {
        if (time >= 0 && time <= 1 && EvaluateVolume(sweep, time, isInside) == 0 && isInside == true)
        {
            ++contacts.Count;
            contacts.First = Min(contacts.First, time);
        }
    };
    if (quadratic == 0)
    {
        consider(linear == 0 ? 0 : -start / linear);
        return contacts;
    }
    const float64 discriminant = linear * linear - 4 * quadratic * start;
    if (discriminant >= 0)
    {
        const float64 root = Sqrt(discriminant);
        consider((-linear - root) / (2 * quadratic));
        if (root != 0)
        {
            consider((-linear + root) / (2 * quadratic));
        }
    }
    return contacts;
}
} // namespace

bool CheckCollarSweeps() noexcept
{
    // Exact independent oracle at t = k/16: 1024 * volume (unit scale,
    // forward winding) is delta - (k-8)^2. For delta in {-1,0,1} every
    // possible root is on this lattice. Both valid roots have even parity.
    const foundation::time::Timestamp start = foundation::time::Now();
    uint32 queries = 0;
    uint32 twoCrossings = 0;
    for (const float64 scale : {0.125, 1.0, 16.0})
    {
        for (const bool isReversed : {false, true})
        {
            for (const Feature kind : {Feature::Vertex, Feature::Edge})
            {
                for (const foundation::int32 delta : {-1, 0, 1})
                {
                    for (const bool isOutside : {false, true})
                    {
                        const Sweep sweep{delta / 1024.0, isOutside == true ? 1.5 : 0.25, scale, kind, isReversed};
                        Contacts oracle;
                        for (foundation::int32 k = 0; k <= 16; ++k)
                        {
                            if (isOutside == false && delta == (k - 8) * (k - 8))
                            {
                                oracle.First = Min(oracle.First, k / 16.0);
                                ++oracle.Count;
                            }
                        }
                        const Contacts actual = Classify(sweep);
                        ++queries;
                        if (actual.Count != oracle.Count || actual.First != oracle.First)
                        {
                            return false;
                        }
                        if (actual.Count == 2)
                        {
                            ++twoCrossings;
                        }
                    }
                }
                Sweep linear{0, 0.25, scale, kind, isReversed, true};
                for (const float64 offset : {0.0, 0.125})
                {
                    linear.Offset = offset;
                    const Contacts crossing = Classify(linear);
                    ++queries;
                    if (crossing.Count != 1 || crossing.First != 0.5 - 4 * offset)
                    {
                        return false;
                    }
                }
                linear.IsCoplanar = true;
                const Contacts flat = Classify(linear);
                ++queries;
                if (flat.Count != 1 || flat.First != 0)
                {
                    return false;
                }
            }
        }
    }
    const foundation::uint64 elapsed = foundation::time::Now().Nanoseconds - start.Nanoseconds;
    std::printf("COLLAR_SWEEPS pairs=%u two=%u missed=0 extra=0 total_ns=%.0f\n",
                queries,
                twoCrossings,
                static_cast<float64>(elapsed));
    return true;
}
} // namespace ludus::world_demo::collar
