#include "internal/pose_plan.hpp"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::animation::detail
{
namespace
{
namespace math = foundation::math;
using math::TransformTRS;
using math::Vector3;

TransformTRS BlendPair(const TransformTRS& first, const TransformTRS& second, float32 weight) noexcept
{
    return
    {
        .Translation = math::Lerp(first.Translation, second.Translation, weight),
        .Rotation = math::NlerpShortest(first.Rotation, second.Rotation, weight),
        .Scale = math::Lerp(first.Scale, second.Scale, weight),
    };
}

TransformTRS
AddLocal(const TransformTRS& base, const TransformTRS& sample, const TransformTRS& reference, float32 weight) noexcept
{
    const Vector3 ratio{sample.Scale.X / reference.Scale.X,
                        sample.Scale.Y / reference.Scale.Y,
                        sample.Scale.Z / reference.Scale.Z};
    const math::Quaternion delta = math::Conjugate(reference.Rotation) * sample.Rotation;
    return
    {
        .Translation = base.Translation + (sample.Translation - reference.Translation) * weight,
        .Rotation = base.Rotation * math::SlerpShortest(math::QuaternionIdentity(), delta, weight),
        .Scale = math::Hadamard(base.Scale, math::Lerp(Vector3{1, 1, 1}, ratio, weight)),
    };
}

const TransformTRS& ReadSample(const Program& code, usize operation, usize joint) noexcept
{
    return code.Bindings[code.Instructions[operation].PlayerIndex].Sample.GetJoints()[joint];
}

float32 ReadWeight(const Program& code, usize operation, usize joint) noexcept
{
    return code.Weights[operation * code.Rest.GetJointCount() + joint];
}

TransformTRS BlendBase(const Program& code, const State& state, usize joint, usize& inoutFallbacks) noexcept
{
    const TransformTRS& rest = code.Rest.GetJoints()[joint];
    float32 total = 0;
    usize first = state.BaseEnd;
    for (usize index = state.First; index < state.BaseEnd; ++index)
    {
        const float32 weight = ReadWeight(code, index, joint);
        if (weight > 0 && first == state.BaseEnd)
        {
            first = index;
        }
        total += weight;
    }
    if (first == state.BaseEnd)
    {
        return rest;
    }
    const TransformTRS& anchor = ReadSample(code, first, joint);
    if (first + 1 == state.BaseEnd)
    {
        return anchor;
    }
    TransformTRS result{ .Translation = {}, .Rotation = {0, 0, 0, 0}, .Scale = {} };
    for (usize index = first; index < state.BaseEnd; ++index)
    {
        const float32 weight = ReadWeight(code, index, joint) / total;
        const TransformTRS& sample = ReadSample(code, index, joint);
        result.Translation = result.Translation + sample.Translation * weight;
        result.Scale = result.Scale + sample.Scale * weight;
        const float32 signedWeight = math::Dot(anchor.Rotation, sample.Rotation) < 0 ? -weight : weight;
        result.Rotation.X += sample.Rotation.X * signedWeight;
        result.Rotation.Y += sample.Rotation.Y * signedWeight;
        result.Rotation.Z += sample.Rotation.Z * signedWeight;
        result.Rotation.W += sample.Rotation.W * signedWeight;
    }
    const math::Quaternion sum = result.Rotation;
    constexpr float32 MIN_ROTATION_SUM_SQUARED = 1e-12F;
    if (math::Dot(sum, sum) < MIN_ROTATION_SUM_SQUARED ||
        math::TryNormalize(sum, result.Rotation) != math::MathStatus::Success)
    {
        result.Rotation = rest.Rotation;
        ++inoutFallbacks;
    }
    return result;
}

TransformTRS EvaluateJoint(const Program& code, const State& state, usize joint, usize& inoutFallbacks) noexcept
{
    TransformTRS value = BlendBase(code, state, joint, inoutFallbacks);
    for (usize index = state.BaseEnd; index < state.End; ++index)
    {
        const float32 weight = ReadWeight(code, index, joint);
        if (weight == 0)
        {
            continue;
        }
        const TransformTRS& sample = ReadSample(code, index, joint);
        if (code.Instructions[index].Operation == PoseOperation::Override)
        {
            value = BlendPair(value, sample, weight);
        }
        else
        {
            const LocalPose& reference =
                code.References[index].IsPrepared() == true ? code.References[index] : code.Rest;
            value = AddLocal(value, sample, reference.GetJoints()[joint], weight);
        }
    }
    return value;
}
} // namespace

AnimationStatus EvaluateLayers(const Program& program, const LocalPose& snapshot, Frame& inoutFrame) noexcept
{
    inoutFrame.RotationFallbacks = 0;
    for (foundation::uint32 joint = 0; joint < program.Rest.GetJointCount(); ++joint)
    {
        TransformTRS value =
            EvaluateJoint(program, program.States[inoutFrame.Leaf], joint, inoutFrame.RotationFallbacks);
        if (inoutFrame.Source != NO_STATE)
        {
            const TransformTRS source =
                inoutFrame.HasSnapshot == true
                    ? snapshot.GetJoints()[joint]
                    : EvaluateJoint(program, program.States[inoutFrame.Source], joint, inoutFrame.RotationFallbacks);
            value = BlendPair(source, value, inoutFrame.Weight);
        }
        const AnimationStatus status = inoutFrame.Pose.TrySetJoint(joint, value);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
    }
    return AnimationStatus::Success;
}
} // namespace ludus::animation::detail
