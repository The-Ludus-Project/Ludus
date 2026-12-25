// Exact Euclidean distances to the water of a terrain.
//
// Reference: Pedro F. Felzenszwalb and Daniel P. Huttenlocher, "Distance Transforms of Sampled Functions", Theory of
// Computing 8 (2012), 415-428, https://doi.org/10.4086/toc.2012.v008a019. We use its linear-time lower envelope of
// parabolas along rows and then columns, with a separate sample spacing for each axis. Thanks to the authors.

#include <ludus/content/procedural/ambience/ambience_generation.h>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace math = foundation::math;

namespace
{
/// Squared distance of a sample that has no marked sample in its line.
constexpr float64 UNREACHED = 1.0e300;

/// One line of samples and the working storage of its transform.
class DistanceLine final
{
public:
    [[nodiscard]] bool TryPrepare(usize count) noexcept
    {
        return mValues.TryResize(count) == true && mRoots.TryResize(count) == true &&
               mStarts.TryResize(count + 1) == true;
    }

    /// Replace the squared distances of one line by the smallest parabola at each sample.
    /// @param stride Distance between the line's samples in the array.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a count of samples, their stride, then metres.
    void Transform(float64* inoutSquared, usize count, usize stride, float64 spacing) noexcept
    {
        usize parabolas = 0;
        for (usize i = 0; i < count; ++i)
        {
            mValues[i] = inoutSquared[i * stride];
            if (mValues[i] >= UNREACHED)
            {
                continue;
            }
            float64 start = -UNREACHED;
            while (parabolas > 0)
            {
                start = getIntersection(mRoots[parabolas - 1], i, spacing);
                if (start > mStarts[parabolas - 1])
                {
                    break;
                }
                --parabolas;
                start = -UNREACHED;
            }
            mRoots[parabolas] = i;
            mStarts[parabolas] = start;
            ++parabolas;
        }
        usize current = 0;
        for (usize i = 0; i < count && parabolas > 0; ++i)
        {
            const float64 position = static_cast<float64>(i) * spacing;
            while (current + 1 < parabolas && mStarts[current + 1] <= position)
            {
                ++current;
            }
            const float64 offset = position - (static_cast<float64>(mRoots[current]) * spacing);
            inoutSquared[i * stride] = mValues[mRoots[current]] + (offset * offset);
        }
    }

private:
    /// Position where the parabola rooted at next becomes lower than the one rooted at previous.
    [[nodiscard]] float64 getIntersection(usize previous, usize next, float64 spacing) const noexcept
    {
        const float64 previousPosition = static_cast<float64>(previous) * spacing;
        const float64 nextPosition = static_cast<float64>(next) * spacing;
        return ((mValues[next] + (nextPosition * nextPosition)) -
                (mValues[previous] + (previousPosition * previousPosition))) /
               (2 * (nextPosition - previousPosition));
    }

    foundation::Array<float64> mValues;
    foundation::Array<usize> mRoots;
    foundation::Array<float64> mStarts;
};
} // namespace

bool TryComputeAmbienceDistances(const AmbienceTerrainLattice& lattice,
                                 foundation::BorrowedView<const uint8> marked,
                                 foundation::Array<float64>& outMetres) noexcept
{
    const usize columns = lattice.Columns;
    const usize rows = lattice.Rows;
    if (columns == 0 || rows == 0 || columns > MAX_AMBIENCE_LATTICE_SAMPLES || rows > MAX_AMBIENCE_LATTICE_SAMPLES ||
        marked.GetSize() != columns * rows || math::IsFinite(lattice.SpacingXMetres) == false ||
        math::IsFinite(lattice.SpacingZMetres) == false || lattice.SpacingXMetres <= 0 || lattice.SpacingZMetres <= 0)
    {
        return false;
    }
    foundation::Array<float64> distances;
    DistanceLine line;
    if (distances.TryResize(columns * rows) == false || line.TryPrepare(math::Max(columns, rows)) == false)
    {
        return false;
    }
    for (usize i = 0; i < distances.GetSize(); ++i)
    {
        distances[i] = marked[i] != 0 ? 0 : UNREACHED;
    }
    for (usize row = 0; row < rows; ++row)
    {
        line.Transform(distances.GetData() + (row * columns), columns, 1, lattice.SpacingXMetres);
    }
    for (usize column = 0; column < columns; ++column)
    {
        line.Transform(distances.GetData() + column, rows, columns, lattice.SpacingZMetres);
    }
    for (float64& distance : distances)
    {
        distance = distance >= UNREACHED ? AMBIENCE_UNREACHABLE_METRES : math::Sqrt(distance);
    }
    outMetres.Swap(distances);
    return true;
}
} // namespace ludus::content::procedural
