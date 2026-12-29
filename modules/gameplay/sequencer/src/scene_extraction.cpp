#include <ludus/gameplay/sequencer/scene_extraction.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <limits>
#include <new>

namespace ludus::gameplay::sequencer
{
using foundation::float32;
using foundation::float64;
using foundation::uint64;
using foundation::usize;
namespace math = foundation::math;

namespace detail
{
/// One affected target. Nodes are stored parents first.
struct SequenceSceneNode final
{
    usize TargetIndex = SEQUENCE_NO_INDEX;
    /// Affected parent node, or SEQUENCE_NO_INDEX when BaseParentToWorld is the whole parent transform.
    usize ParentNode = SEQUENCE_NO_INDEX;
    math::Affine3 BaseParentToWorld{};
    math::TransformTRS BaseTransformLocal{};
    math::Matrix3 BasisLocal = math::Matrix3::Identity();
    /// Active object binding, or zero for a descendant that only follows its ancestors.
    uint64 BindingId = 0;
    bool HasTransform = false;
    bool HasVisibility = false;
    bool IsBaseVisible = true;
};

struct SequenceSceneStorage final
{
    PreparedSequencePlan Plan;
    foundation::Array<SequenceSceneNode> Nodes;
};
} // namespace detail

namespace
{
const PreparedSequencePlan UNPREPARED_PLAN{};

/// Everything preparation derives for one catalog target.
struct TargetState final
{
    /// Active object binding, or zero.
    uint64 BindingId = 0;
    /// Enabled tracks writing this target's own transform channels, or null.
    const SequenceTrack* TranslationTrackOrNull = nullptr;
    const SequenceTrack* RotationTrackOrNull = nullptr;
    const SequenceTrack* ScaleTrackOrNull = nullptr;
    /// The track an imprecise position is reported against: the nearest one that moves the target, or null.
    const SequenceTrack* MovingTrackOrNull = nullptr;
    math::Affine3 BaseLocalToWorld{};
    usize NodeIndex = SEQUENCE_NO_INDEX;
    /// Upper bounds over the whole sequence, in float64: position magnitude and linear stretch.
    float64 PositionBoundWorld = 0;
    float64 LinearBound = 1;
    bool HasTransform = false;
    bool HasVisibility = false;
    bool IsQueued = false;
    bool IsDone = false;
};

SequenceStatus Fail(SequenceStatus status, SequenceDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic.Status = status;
    return status;
}

float64 GetLength(math::Vector3 value) noexcept
{
    const float64 x = float64{value.X};
    const float64 y = float64{value.Y};
    const float64 z = float64{value.Z};
    return math::Sqrt(x * x + y * y + z * z);
}

/// Largest axis stretch. A rotation keeps lengths, so this bounds the local linear map.
float64 GetLargestStretch(math::Vector3 scale) noexcept
{
    return math::Max(math::Abs(float64{scale.X}), math::Max(math::Abs(float64{scale.Y}), math::Abs(float64{scale.Z})));
}

/// Frobenius norm, which bounds how far the basis stretches any vector.
float64 GetStretchBound(const math::Matrix3& basis) noexcept
{
    float64 sum = 0;
    for (const math::Vector3& column : basis.Columns)
    {
        const float64 length = GetLength(column);
        sum += length * length;
    }
    return math::Sqrt(sum);
}

/// Parent-local affine map: translation, then the fixed basis, then rotation and scale.
math::Affine3 MakeLocalToParent(const math::TransformTRS& transform, const math::Matrix3& basis) noexcept
{
    math::Affine3 localToParent = math::ToAffine3(transform);
    if (basis != math::Matrix3::Identity())
    {
        for (math::Vector3& column : localToParent.Columns)
        {
            column = basis.Columns[0] * column.X + basis.Columns[1] * column.Y + basis.Columns[2] * column.Z;
        }
    }
    return localToParent;
}

/// Distance from a nonnegative float32 magnitude to the next larger float32.
float64 GetFloat32Spacing(float64 magnitude) noexcept
{
    const float32 value = static_cast<float32>(magnitude);
    return float64{-math::NextFloatDown(-value)} - float64{value};
}

/// Linear interpolation stays in the hull of its keys, so the keys bound every sampled value.
template <typename MeasureType>
float64 GetKeyBound(const SequenceTrack* trackOrNull, math::Vector3 base, MeasureType measure) noexcept
{
    if (trackOrNull == nullptr)
    {
        return measure(base);
    }
    float64 bound = 0;
    for (const SequenceVectorKey& key : trackOrNull->VectorKeys)
    {
        bound = math::Max(bound, measure(key.Value));
    }
    return bound;
}

void AssignTracks(const SequenceDefinition& definition, uint64 bindingId, TargetState& outState) noexcept
{
    for (const SequenceTrack& track : definition.Tracks)
    {
        if (track.IsEnabled == false || track.BindingId != bindingId)
        {
            continue;
        }
        switch (track.Channel)
        {
            case SequenceChannel::Translation:
                outState.TranslationTrackOrNull = &track;
                break;
            case SequenceChannel::Rotation:
                outState.RotationTrackOrNull = &track;
                break;
            case SequenceChannel::Scale:
                outState.ScaleTrackOrNull = &track;
                break;
            case SequenceChannel::Visibility:
                outState.HasVisibility = true;
                break;
            case SequenceChannel::CameraPosition:
            case SequenceChannel::CameraRotation:
            case SequenceChannel::CameraLens:
            case SequenceChannel::CameraFocalLength:
            case SequenceChannel::CameraFNumber:
            case SequenceChannel::CameraExposureTime:
            case SequenceChannel::CameraIso:
            case SequenceChannel::CameraFocusDistance:
                break;
        }
    }
    outState.HasTransform = outState.TranslationTrackOrNull != nullptr || outState.RotationTrackOrNull != nullptr ||
                            outState.ScaleTrackOrNull != nullptr;
}

/// Reject a position that float32 cannot store at the accepted resolution.
///
/// The bound adds the magnitudes that composition adds, so it also catches a large parent offset
/// that a child cancels: that sum has already lost the small motion.
SequenceStatus CheckPosition(const TargetState& state,
                             usize targetIndex, // NOLINT(bugprone-easily-swappable-parameters)
                             float64 resolutionWorld,
                             SequenceDiagnostic& outDiagnostic) noexcept
{
    if (state.MovingTrackOrNull == nullptr)
    {
        return SequenceStatus::Success;
    }
    const bool isRepresentable = state.PositionBoundWorld < float64{std::numeric_limits<float32>::max()} &&
                                 state.LinearBound < float64{std::numeric_limits<float32>::max()};
    const float64 spacing = isRepresentable == true ? GetFloat32Spacing(state.PositionBoundWorld) : 0;
    if (isRepresentable == true && spacing <= resolutionWorld)
    {
        return SequenceStatus::Success;
    }
    outDiagnostic.BindingId = state.MovingTrackOrNull->BindingId;
    outDiagnostic.TrackId = state.MovingTrackOrNull->TrackId;
    outDiagnostic.Index = targetIndex;
    outDiagnostic.AchievableResolutionWorld = spacing;
    return Fail(isRepresentable == true ? SequenceStatus::InsufficientPrecision : SequenceStatus::OutOfRange,
                outDiagnostic);
}

/// Derive one target from its finished parent and append a node when the sequence affects it.
SequenceStatus FinishTarget(const SequenceSceneCatalog& catalog,
                            usize targetIndex,
                            float64 resolutionWorld,
                            foundation::Array<TargetState>& inoutStates,
                            foundation::Array<detail::SequenceSceneNode>& inoutNodes,
                            SequenceDiagnostic& outDiagnostic) noexcept
{
    const SequenceSceneTarget& target = catalog.Targets[targetIndex];
    TargetState& state = inoutStates[targetIndex];
    const math::TransformTRS& base = target.BaseTransformLocal;
    if (math::IsFinite(base.Translation) == false || math::IsFinite(base.Rotation) == false ||
        math::IsFinite(base.Scale) == false || math::IsFinite(GetStretchBound(target.BasisLocal)) == false)
    {
        outDiagnostic.Index = targetIndex;
        return Fail(SequenceStatus::InvalidArgument, outDiagnostic);
    }
    const TargetState parent =
        target.ParentIndex == SEQUENCE_NO_INDEX ? TargetState{} : inoutStates[target.ParentIndex];
    if (state.TranslationTrackOrNull != nullptr)
    {
        state.MovingTrackOrNull = state.TranslationTrackOrNull;
    }
    else if (parent.RotationTrackOrNull != nullptr || parent.ScaleTrackOrNull != nullptr)
    {
        state.MovingTrackOrNull =
            parent.RotationTrackOrNull != nullptr ? parent.RotationTrackOrNull : parent.ScaleTrackOrNull;
    }
    else
    {
        state.MovingTrackOrNull = parent.MovingTrackOrNull;
    }
    state.HasTransform = state.HasTransform == true || parent.HasTransform == true;
    state.BaseLocalToWorld = math::Compose(parent.BaseLocalToWorld, MakeLocalToParent(base, target.BasisLocal));
    state.PositionBoundWorld =
        parent.PositionBoundWorld +
        parent.LinearBound * GetKeyBound(state.TranslationTrackOrNull, base.Translation, GetLength);
    const float64 basisBound = target.BasisLocal == math::Matrix3::Identity() ? 1 : GetStretchBound(target.BasisLocal);
    state.LinearBound =
        parent.LinearBound * basisBound * GetKeyBound(state.ScaleTrackOrNull, base.Scale, GetLargestStretch);
    const SequenceStatus precise = CheckPosition(state, targetIndex, resolutionWorld, outDiagnostic);
    if (precise != SequenceStatus::Success)
    {
        return precise;
    }
    if (state.HasTransform == true || state.HasVisibility == true)
    {
        state.NodeIndex = inoutNodes.GetSize();
        const detail::SequenceSceneNode node
        {
            .TargetIndex = targetIndex,
            .ParentNode = parent.HasTransform == true ? parent.NodeIndex : SEQUENCE_NO_INDEX,
            .BaseParentToWorld = parent.BaseLocalToWorld,
            .BaseTransformLocal = base,
            .BasisLocal = target.BasisLocal,
            .BindingId = state.BindingId,
            .HasTransform = state.HasTransform,
            .HasVisibility = state.HasVisibility,
            .IsBaseVisible = target.IsBaseVisible,
        };
        if (inoutNodes.TryAdd(node) == false)
        {
            return Fail(SequenceStatus::OutOfMemory, outDiagnostic);
        }
    }
    state.IsDone = true;
    return SequenceStatus::Success;
}

/// Visit every target after its parent, whatever the catalog order.
SequenceStatus BuildNodes(const SequenceSceneCatalog& catalog,
                          float64 resolutionWorld,
                          foundation::Array<TargetState>& inoutStates,
                          foundation::Array<detail::SequenceSceneNode>& outNodes,
                          SequenceDiagnostic& outDiagnostic) noexcept
{
    foundation::Array<usize> pending;
    if (pending.TryEnsureCapacity(catalog.Targets.GetSize()) == false)
    {
        return Fail(SequenceStatus::OutOfMemory, outDiagnostic);
    }
    for (usize start = 0; start < catalog.Targets.GetSize(); ++start)
    {
        usize index = start;
        while (index != SEQUENCE_NO_INDEX && inoutStates[index].IsDone == false)
        {
            if (inoutStates[index].IsQueued == true)
            {
                outDiagnostic.Index = index;
                return Fail(SequenceStatus::ParentCycle, outDiagnostic);
            }
            inoutStates[index].IsQueued = true;
            [[maybe_unused]] const bool isAdded = pending.TryAdd(index);
            LUDUS_ASSERT(isAdded == true);
            index = catalog.Targets[index].ParentIndex;
        }
        while (pending.IsEmpty() == false)
        {
            const SequenceStatus status =
                FinishTarget(catalog, pending.GetLast(), resolutionWorld, inoutStates, outNodes, outDiagnostic);
            if (status != SequenceStatus::Success)
            {
                return status;
            }
            pending.RemoveLast();
        }
    }
    return SequenceStatus::Success;
}
} // namespace

PreparedSequenceScene::PreparedSequenceScene() noexcept = default;
PreparedSequenceScene::~PreparedSequenceScene() noexcept = default;
PreparedSequenceScene::PreparedSequenceScene(PreparedSequenceScene&& other) noexcept = default;
PreparedSequenceScene& PreparedSequenceScene::operator=(PreparedSequenceScene&& other) noexcept = default;

bool PreparedSequenceScene::IsPrepared() const noexcept
{
    return mStorage.Get() != nullptr;
}

const PreparedSequencePlan& PreparedSequenceScene::GetPlan() const noexcept
{
    return mStorage.Get() == nullptr ? UNPREPARED_PLAN : mStorage->Plan;
}

usize PreparedSequenceScene::GetOverrideCount() const noexcept
{
    return mStorage.Get() == nullptr ? 0 : mStorage->Nodes.GetSize();
}

SequenceStatus TryPrepareSequenceScene(const SequenceDefinition& definition,
                                       const SequenceSceneCatalog& catalog,
                                       const SequenceExtractionSettings& settings,
                                       PreparedSequenceScene& outScene,
                                       SequenceDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (math::IsFinite(settings.PositionResolutionWorld) == false || settings.PositionResolutionWorld <= 0)
    {
        return Fail(SequenceStatus::InvalidArgument, outDiagnostic);
    }
    detail::SequenceSceneStorage* storageOrNull = new (std::nothrow) detail::SequenceSceneStorage;
    if (storageOrNull == nullptr)
    {
        return Fail(SequenceStatus::OutOfMemory, outDiagnostic);
    }
    foundation::UniquePtr<detail::SequenceSceneStorage> candidate(storageOrNull);
    const SequenceStatus planned =
        TryPrepareSequencePlan(definition, catalog, settings.Limits, candidate->Plan, outDiagnostic);
    if (planned != SequenceStatus::Success)
    {
        return planned;
    }
    foundation::Array<TargetState> states;
    if (states.TryResize(catalog.Targets.GetSize()) == false)
    {
        return Fail(SequenceStatus::OutOfMemory, outDiagnostic);
    }
    for (const SequenceResolvedBinding& binding : candidate->Plan.GetResolvedBindings())
    {
        if (binding.TargetIndex != SEQUENCE_NO_INDEX)
        {
            states[binding.TargetIndex].BindingId = binding.BindingId;
            AssignTracks(definition, binding.BindingId, states[binding.TargetIndex]);
        }
    }
    const SequenceStatus built =
        BuildNodes(catalog, settings.PositionResolutionWorld, states, candidate->Nodes, outDiagnostic);
    if (built != SequenceStatus::Success)
    {
        return built;
    }
    outScene.mStorage = foundation::Move(candidate);
    return SequenceStatus::Success;
}

SequenceStatus TryExtractSequenceOverrides(const PreparedSequenceScene& scene,
                                           SequenceTime time,
                                           foundation::BorrowedView<SequenceTargetOverride> outOverrides) noexcept
{
    if (scene.IsPrepared() == false)
    {
        return SequenceStatus::Unprepared;
    }
    const foundation::Array<detail::SequenceSceneNode>& nodes = scene.mStorage->Nodes;
    // Checked before the first write: with a proper time, sampling a prepared binding cannot fail.
    if (time.Denominator == 0 || time.Numerator >= time.Denominator || outOverrides.IsValid() == false ||
        outOverrides.GetSize() != nodes.GetSize())
    {
        return SequenceStatus::InvalidArgument;
    }
    for (usize index = 0; index < nodes.GetSize(); ++index)
    {
        const detail::SequenceSceneNode& node = nodes[index];
        SequenceObjectSample sample
        {
            .TransformLocal = node.BaseTransformLocal,
            .IsVisible = node.IsBaseVisible,
        };
        if (node.BindingId != 0)
        {
            [[maybe_unused]] const SequenceStatus sampled =
                TryEvaluateSequenceObject(scene.mStorage->Plan.GetSequence(), node.BindingId, time, sample);
            LUDUS_ASSERT(sampled == SequenceStatus::Success);
        }
        const math::Affine3 parentToWorld =
            node.ParentNode == SEQUENCE_NO_INDEX ? node.BaseParentToWorld : outOverrides[node.ParentNode].LocalToWorld;
        outOverrides[index] =
        {
            .TargetIndex = node.TargetIndex,
            .ParentToWorld = parentToWorld,
            .LocalToWorld = math::Compose(parentToWorld, MakeLocalToParent(sample.TransformLocal, node.BasisLocal)),
            .HasTransform = node.HasTransform,
            .HasVisibility = node.HasVisibility,
            .IsVisible = sample.IsVisible,
        };
    }
    return SequenceStatus::Success;
}
} // namespace ludus::gameplay::sequencer
