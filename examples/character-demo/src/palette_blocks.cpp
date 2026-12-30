// Private four-joint SoA experiment for #1182. Thanks to Eichenberger, Wu and O'Brien,
// “Vectorization for SIMD Architectures with Alignment Constraints”, PLDI 2004, pp. 82–93.
// https://perso.lisn.upsaclay.fr/waller/cours/fr/articles/old/cohen2.pdf
// Stage only valid lanes, including remapped palettes. No alignment promise on the caller's arrays.
#include "qualification.h"

#include <ludus/foundation/math/transform.hpp>

namespace ludus::character_demo::qualification
{
namespace
{
constexpr usize AXES = 3;
constexpr usize COLUMNS = AXES + 1;
constexpr usize ALIGNMENT = BLOCK_WIDTH * sizeof(float32);
using Lanes = StaticArray<float32, BLOCK_WIDTH>;
struct alignas(ALIGNMENT) Block final
{
    StaticArray<StaticArray<Lanes, AXES>, COLUMNS> Channels{};

    void Set(usize lane, const math::Affine3& value) noexcept
    {
        for (usize column = 0; column < COLUMNS; ++column)
        {
            const math::Vector3 vector = column == AXES ? value.Translation : value.Columns[column];
            Channels[column][0][lane] = vector.X;
            Channels[column][1][lane] = vector.Y;
            Channels[column][2][lane] = vector.Z;
        }
    }

    [[nodiscard]] math::Affine3 Get(usize lane) const noexcept
    {
        math::Affine3 value;
        for (usize column = 0; column < COLUMNS; ++column)
        {
            math::Vector3& vector = column == AXES ? value.Translation : value.Columns[column];
            vector = {Channels[column][0][lane], Channels[column][1][lane], Channels[column][2][lane]};
        }
        return value;
    }
};

void ComposeBlock(const Block& left, const Block& right, Block& outProduct) noexcept
{
    for (usize column = 0; column < COLUMNS; ++column)
    {
        for (usize axis = 0; axis < AXES; ++axis)
        {
            for (usize lane = 0; lane < BLOCK_WIDTH; ++lane)
            {
                const float32 product = left.Channels[0][axis][lane] * right.Channels[column][0][lane] +
                                        left.Channels[1][axis][lane] * right.Channels[column][1][lane] +
                                        left.Channels[2][axis][lane] * right.Channels[column][2][lane];
                outProduct.Channels[column][axis][lane] =
                    column == AXES ? product + left.Channels[AXES][axis][lane] : product;
            }
        }
    }
}

bool TryCompose(BorrowedView<const math::Affine3> joints,
                BorrowedView<const uint32> indices,
                BorrowedView<const math::Affine3> inverse,
                BorrowedView<math::Affine3> outCandidate) noexcept
{
    for (usize base = 0; base < indices.GetSize(); base += BLOCK_WIDTH)
    {
        Block left;
        Block right;
        Block product;
        const usize count = math::Min(BLOCK_WIDTH, indices.GetSize() - base);
        for (usize lane = 0; lane < BLOCK_WIDTH; ++lane)
        {
            left.Set(lane, lane < count ? joints[indices[base + lane]] : math::Affine3{});
            right.Set(lane, lane < count ? inverse[base + lane] : math::Affine3{});
        }
        ComposeBlock(left, right, product);
        for (usize lane = 0; lane < BLOCK_WIDTH; ++lane)
        {
            const math::Affine3 value = product.Get(lane);
            if (math::IsFinite(value) == false || (lane >= count && value != math::Affine3{}))
            {
                return false;
            }
            if (lane < count)
            {
                outCandidate[base + lane] = value;
            }
        }
    }
    return true;
}

constexpr usize MAX_WIDTH = BLOCK_WIDTH + 1;
using Poses = StaticArray<math::Affine3, MAX_WIDTH>;

// Keep every Affine3 naturally aligned while varying each channel's offset modulo 16.
// No pointer casts or vector alignment assumption on an engine-owned allocation.
struct alignas(ALIGNMENT) Channels final
{
    alignas(ALIGNMENT) float32 Offset = 0;
    Poses Joints;
    alignas(ALIGNMENT) StaticArray<float32, 2> MoreOffset{};
    Poses Inverse;
    alignas(ALIGNMENT) StaticArray<uint32, MAX_WIDTH + 1> Remap{};
    alignas(ALIGNMENT) Poses Result;
};
} // namespace

bool TryOffsets(const animation::SkinBinding& binding,
                const animation::ComponentPose& pose,
                BorrowedView<const math::Affine3> expected) noexcept
{
    const usize count = expected.GetSize();
    if (count > MAX_WIDTH || count != pose.GetJointCount() || count != binding.GetPaletteSize())
    {
        return false;
    }
    Channels inputs;
    for (usize i = 0; i < count; ++i)
    {
        inputs.Joints[i] = pose.GetJoints()[i];
        inputs.Inverse[i] = binding.GetInverseBindTransforms()[i];
        inputs.Remap[i + 1] = binding.GetJointIndices()[i];
    }
    if (TryCompose({inputs.Joints.GetData(), count},
                   {inputs.Remap.GetData() + 1, count},
                   {inputs.Inverse.GetData(), count},
                   {inputs.Result.GetData(), count}) == false)
    {
        return false;
    }
    for (usize i = 0; i < count; ++i)
    {
        if (inputs.Result[i] != expected[i])
        {
            return false;
        }
    }
    return true;
}

bool TryBuildBlocks(const animation::SkinBinding& binding,
                    const animation::ComponentPose& pose,
                    BorrowedView<math::Affine3> outCandidate) noexcept
{
    if (binding.IsPrepared() == false || pose.IsEvaluated() == false ||
        binding.GetCompatibility() != pose.GetCompatibility() || outCandidate.IsValid() == false ||
        outCandidate.GetSize() != binding.GetPaletteSize())
    {
        return false;
    }
    const BorrowedView<const math::Affine3> joints = pose.GetJoints();
    const BorrowedView<const uint32> indices = binding.GetJointIndices();
    const BorrowedView<const math::Affine3> inverse = binding.GetInverseBindTransforms();
    return TryCompose(joints, indices, inverse, outCandidate);
}
} // namespace ludus::character_demo::qualification
