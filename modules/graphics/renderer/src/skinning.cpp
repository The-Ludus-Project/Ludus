// CPU linear blend skinning and the previous-frame pose history; see skinning.hpp.
//
// Thanks to Ladislav Kavan, Direct Skinning Methods and Deformation Primitives, SIGGRAPH 2014 course "Skinning:
// Real-time Shape Deformation", part I, sections 2 and 6, https://skinning.org/direct-methods.pdf, for the
// linear-blend formulation and the inverse-transpose normal. The normal here uses cofactors, which equal the inverse
// transpose up to the determinant and stay defined when a blend collapses.

#include <ludus/graphics/renderer/skinning.hpp>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
/// Columns of a linear block in three-dimensional space.
constexpr usize AXIS_COUNT = 3;
using LinearColumns = StaticArray<math::Vector3d, AXIS_COUNT>;
/// Columns and translation of the blended transform.
struct BlendedTransform final
{
    LinearColumns Columns{};
    math::Vector3d Translation{};
};
math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
math::Vector3 Narrow(math::Vector3d value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}
math::Vector3d TransformLinear(const LinearColumns& columns, math::Vector3d value) noexcept
{
    return columns[0] * value.X + columns[1] * value.Y + columns[2] * value.Z;
}
} // namespace

bool TrySkinVertex(const SkinInfluence& influence,
                   BorrowedView<const math::Affine3> palette,
                   const SkinnedVertex& bind,
                   SkinnedVertex& outPosed) noexcept
{
    if (palette.IsValid() == false || math::IsFinite(bind.Position) == false || math::IsFinite(bind.Normal) == false ||
        math::IsFinite(bind.Tangent) == false)
    {
        return false;
    }
    BlendedTransform blend;
    for (usize i = 0; i < MAX_SKIN_INFLUENCES; ++i)
    {
        if (influence.Palette[i] >= palette.GetSize() || math::IsFinite(influence.Weights[i]) == false)
        {
            return false;
        }
        const float64 weight = static_cast<float64>(influence.Weights[i]);
        const math::Affine3& entry = palette[influence.Palette[i]];
        for (usize column = 0; column < blend.Columns.GetSize(); ++column)
        {
            blend.Columns[column] = blend.Columns[column] + Widen(entry.Columns[column]) * weight;
        }
        blend.Translation = blend.Translation + Widen(entry.Translation) * weight;
    }
    const LinearColumns cofactors{math::Cross(blend.Columns[1], blend.Columns[2]),
                                  math::Cross(blend.Columns[2], blend.Columns[0]),
                                  math::Cross(blend.Columns[0], blend.Columns[1])};
    const float64 orientation = math::Dot(blend.Columns[0], cofactors[0]) < 0 ? -1.0 : 1.0;
    const math::Vector3d normal = TransformLinear(cofactors, Widen(bind.Normal)) * orientation;
    const float64 normalLength = math::Sqrt(math::Dot(normal, normal));
    const math::Vector3 tangent =
        Narrow(TransformLinear(blend.Columns, Widen({bind.Tangent.X, bind.Tangent.Y, bind.Tangent.Z})));
    SkinnedVertex posed;
    posed.Position = Narrow(TransformLinear(blend.Columns, Widen(bind.Position)) + blend.Translation);
    posed.Normal = normalLength > 0 ? Narrow(normal * (1.0 / normalLength)) : math::Vector3{};
    posed.Tangent = {tangent.X, tangent.Y, tangent.Z, bind.Tangent.W * static_cast<float32>(orientation)};
    if (math::IsFinite(posed.Position) == false || math::IsFinite(posed.Normal) == false ||
        math::IsFinite(posed.Tangent) == false)
    {
        return false;
    }
    outPosed = posed;
    return true;
}

void SkinMotionHistory::Reset() noexcept
{
    mAssetGeneration = 0;
    mLevelCount = 0;
}
bool SkinMotionHistory::TryCapture(uint64 assetGeneration,
                                   BorrowedView<const BorrowedView<const math::Affine3>> palettes,
                                   const math::Affine3& meshToWorld) noexcept
{
    Reset();
    if (assetGeneration == 0 || palettes.IsValid() == false || palettes.IsEmpty() == true ||
        palettes.GetSize() > MAX_SKIN_HISTORY_LEVELS || math::IsFinite(meshToWorld) == false)
    {
        return false;
    }
    usize total = 0;
    for (const BorrowedView<const math::Affine3>& palette : palettes)
    {
        if (palette.IsValid() == false || palette.IsEmpty() == true || TryAdd(total, palette.GetSize(), total) == false)
        {
            return false;
        }
    }
    if (mPalettes.GetSize() < total && mPalettes.TryResize(total) == false)
    {
        return false;
    }
    usize written = 0;
    for (usize level = 0; level < palettes.GetSize(); ++level)
    {
        for (const math::Affine3& entry : palettes[level])
        {
            mPalettes[written] = entry;
            ++written;
        }
        mLevelEnds[level] = written;
    }
    mLevelCount = palettes.GetSize();
    mMeshToWorld = meshToWorld;
    mAssetGeneration = assetGeneration;
    return true;
}
BorrowedView<const math::Affine3>
SkinMotionHistory::GetPalette(uint64 assetGeneration, usize level, usize entryCount) const noexcept
{
    if (assetGeneration == 0 || assetGeneration != mAssetGeneration || level >= mLevelCount)
    {
        return {};
    }
    const usize first = level == 0 ? 0 : mLevelEnds[level - 1];
    if (mLevelEnds[level] - first != entryCount)
    {
        return {};
    }
    return {mPalettes.GetData() + first, entryCount};
}
const math::Affine3* SkinMotionHistory::GetTransformOrNull(uint64 assetGeneration) const noexcept
{
    return assetGeneration != 0 && assetGeneration == mAssetGeneration ? &mMeshToWorld : nullptr;
}
} // namespace ludus::graphics::renderer
