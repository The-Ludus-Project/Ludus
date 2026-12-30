#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QtGlobal>

namespace ludus::editor
{
/// Reads the drawn terrain surface at any ground position, so viewport guides can lie on it.
///
/// @note Borrows the positions; they must outlive the sampler.
class TerrainSurfaceSampler final
{
public:
    /// @param positionsMesh Terrain vertices in row-major order. Each row shares one Z and rows ascend in Z.
    explicit TerrainSurfaceSampler(foundation::BorrowedView<const foundation::math::Vector3> positionsMesh)
        : mPositions(positionsMesh)
    {
        const qsizetype count = static_cast<qsizetype>(positionsMesh.GetSize());
        while (mColumns < count && getPosition(mColumns).Z == getPosition(0).Z)
        {
            ++mColumns;
        }
        mRows = mColumns == 0 ? 0 : count / mColumns;
    }

    /// Whether the positions form a grid of at least one cell. The other members need a valid sampler.
    [[nodiscard]] LUDUS_INLINE bool IsValid() const
    {
        return mColumns >= 2 && mRows >= 2 && static_cast<qsizetype>(mPositions.GetSize()) == mColumns * mRows;
    }

    [[nodiscard]] LUDUS_INLINE foundation::math::Vector2 GetMinimum() const
    {
        return {getPosition(0).X, getPosition(0).Z};
    }

    [[nodiscard]] LUDUS_INLINE foundation::math::Vector2 GetMaximum() const
    {
        const foundation::math::Vector3 last = getPosition((mColumns * mRows) - 1);
        return {last.X, last.Z};
    }

    /// Longer side of a grid cell.
    [[nodiscard]] LUDUS_INLINE foundation::float32 GetSpacing() const
    {
        return foundation::math::Max(getPosition(1).X - getPosition(0).X, getPosition(mColumns).Z - getPosition(0).Z);
    }

    /// Height on the drawn triangles, whose diagonals join a cell's (0,0) to its (1,1) sample; clamped to the border.
    /// @param getHeight Height of a sample index.
    template <typename HeightFunction>
    [[nodiscard]] foundation::float32 Sample(foundation::math::Vector2 positionMesh,
                                             const HeightFunction& getHeight) const
    {
        const foundation::math::Vector2 minimumMesh = GetMinimum();
        const foundation::math::Vector2 maximumMesh = GetMaximum();
        const foundation::float32 column =
            foundation::math::Clamp((positionMesh.X - minimumMesh.X) / (maximumMesh.X - minimumMesh.X), 0.0F, 1.0F) *
            static_cast<foundation::float32>(mColumns - 1);
        const foundation::float32 row =
            foundation::math::Clamp((positionMesh.Y - minimumMesh.Y) / (maximumMesh.Y - minimumMesh.Y), 0.0F, 1.0F) *
            static_cast<foundation::float32>(mRows - 1);
        const qsizetype cellColumn = foundation::math::Min(static_cast<qsizetype>(column), mColumns - 2);
        const qsizetype cellRow = foundation::math::Min(static_cast<qsizetype>(row), mRows - 2);
        const foundation::float32 u = column - static_cast<foundation::float32>(cellColumn);
        const foundation::float32 v = row - static_cast<foundation::float32>(cellRow);
        const qsizetype corner = (cellRow * mColumns) + cellColumn;
        const foundation::float32 origin = getHeight(corner);
        const foundation::float32 opposite = getHeight(corner + mColumns + 1);
        if (u >= v)
        {
            const foundation::float32 right = getHeight(corner + 1);
            return origin + (u * (right - origin)) + (v * (opposite - right));
        }
        const foundation::float32 below = getHeight(corner + mColumns);
        return origin + (u * (opposite - below)) + (v * (below - origin));
    }

    /// The point on the surface above or below a ground position.
    [[nodiscard]] foundation::math::Vector3 Drape(foundation::math::Vector2 positionMesh) const
    {
        const foundation::float32 height =
            Sample(positionMesh, [this](qsizetype sample) -> foundation::float32 { return getPosition(sample).Y; });
        return {positionMesh.X, height, positionMesh.Y};
    }

private:
    [[nodiscard]] LUDUS_INLINE foundation::math::Vector3 getPosition(qsizetype sample) const
    {
        return mPositions[static_cast<foundation::usize>(sample)];
    }

    foundation::BorrowedView<const foundation::math::Vector3> mPositions;
    qsizetype mColumns = 0;
    qsizetype mRows = 0;
};
} // namespace ludus::editor
