#include <ludus/content/procedural/character/human_face.h>

#include "internal/human_body_cook.h"
#include "internal/human_face_model.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
using namespace human;
using foundation::Array;
using namespace foundation::math;

constexpr uint32 FACE_VERSION = 1;
constexpr uint32 IDENTITY_OPERATOR = 0x48464944;   // HFID
constexpr uint32 POSE_TEST_OPERATOR = 0x48465054;  // HFPT
constexpr uint32 DEFINITION_OPERATOR = 0x48464446; // HFDF
constexpr uint32 FACE_SCOPE = 1;
constexpr uint32 COMBINED_FACE_SCOPE = BODY_SCOPE + 1;
constexpr usize COMBINED_DEFINITION_INPUTS = 3;
constexpr uint32 IDENTITY_STAGE = 1;
constexpr uint32 POSE_TEST_STAGE = 2;
constexpr uint32 DEFINITION_STAGE = 3;
constexpr usize PLAN_STAGES = 3;
constexpr usize IDENTITY_INDEX = 0;
constexpr usize POSE_TEST_INDEX = 1;
constexpr usize DEFINITION_INDEX = 2;
constexpr usize MEASUREMENT_VALUES = 9;
constexpr usize QUALITY_VALUES = 9;
/// Halvings of the repair interval; locates the boundary to about 1e-12 of the rejected value.
constexpr usize REPAIR_STEPS = 40;
/// cos 45 degrees = sin 45 degrees, the image axes of the three-quarter camera.
constexpr float64 THREE_QUARTER_AXIS = 0.70710678118654752440;

void WriteMeasurements(const HumanFaceMeasurements& measurements, GenerationByteWriter& inoutWriter) noexcept
{
    for (float64 value : {measurements.EyeSeparation,
                          measurements.LeftGlobeRadius,
                          measurements.RightGlobeRadius,
                          measurements.LeftLidGap,
                          measurements.RightLidGap,
                          measurements.LipGap,
                          measurements.MouthWidth,
                          measurements.NoseProjection,
                          measurements.JawWidth})
    {
        WriteFloat(value, inoutWriter);
    }
    for (const HumanFaceView& view : measurements.Views)
    {
        WriteFloat(view.Width, inoutWriter);
        WriteFloat(view.Height, inoutWriter);
    }
}

HumanFaceMeasurements ReadMeasurements(GenerationByteReader& inoutReader) noexcept
{
    HumanFaceMeasurements measurements;
    StaticArray<float64*, MEASUREMENT_VALUES> fields{{&measurements.EyeSeparation,
                                                      &measurements.LeftGlobeRadius,
                                                      &measurements.RightGlobeRadius,
                                                      &measurements.LeftLidGap,
                                                      &measurements.RightLidGap,
                                                      &measurements.LipGap,
                                                      &measurements.MouthWidth,
                                                      &measurements.NoseProjection,
                                                      &measurements.JawWidth}};
    for (float64* field : fields)
    {
        *field = ReadFloat(inoutReader);
    }
    for (HumanFaceView& view : measurements.Views)
    {
        view.Width = ReadFloat(inoutReader);
        view.Height = ReadFloat(inoutReader);
    }
    return measurements;
}

void WriteQuality(const HumanFaceQuality& quality, GenerationByteWriter& inoutWriter) noexcept
{
    for (float64 value : {quality.MinimumAreaRatio,
                          quality.MaximumAreaRatio,
                          quality.MinimumNormalAlignment,
                          quality.MaximumTransitionStretch,
                          quality.MaximumSeamDisplacement,
                          quality.MinimumLidClearance,
                          quality.MaximumLidClearance,
                          quality.MinimumTeethClearance,
                          quality.MaximumAnchorDrift})
    {
        WriteFloat(value, inoutWriter);
    }
    inoutWriter.WriteUInt32(quality.NewIntersections);
}

HumanFaceQuality ReadQuality(GenerationByteReader& inoutReader) noexcept
{
    HumanFaceQuality quality;
    StaticArray<float64*, QUALITY_VALUES> fields{{&quality.MinimumAreaRatio,
                                                  &quality.MaximumAreaRatio,
                                                  &quality.MinimumNormalAlignment,
                                                  &quality.MaximumTransitionStretch,
                                                  &quality.MaximumSeamDisplacement,
                                                  &quality.MinimumLidClearance,
                                                  &quality.MaximumLidClearance,
                                                  &quality.MinimumTeethClearance,
                                                  &quality.MaximumAnchorDrift}};
    for (float64* field : fields)
    {
        *field = ReadFloat(inoutReader);
    }
    quality.NewIntersections = inoutReader.ReadUInt32();
    return quality;
}

bool IsAccepted(const HumanFaceMeasurements& measurements, const HumanFaceQuality& quality) noexcept
{
    return quality.NewIntersections == 0 && IsFinite(measurements.EyeSeparation) == true &&
           IsFinite(quality.MinimumAreaRatio) == true && IsFinite(quality.MaximumAnchorDrift) == true;
}

// Identity product: parameter digest, vertex count, topology, positions digest, positions, features, measurements and
// quality. The positions digest sits at a fixed offset so the pose test stage can compare it.
bool TryReadIdentity(const GenerationStage& stage, Input product, HumanFace& outFace) noexcept
{
    GenerationByteReader reader(product);
    if (reader.ReadDigest() != ComputeGenerationDigest(stage.Parameters))
    {
        return false;
    }
    HumanFace face;
    const uint32 vertexCount = reader.ReadUInt32();
    face.Topology = reader.ReadDigest();
    face.Positions = reader.ReadDigest();
    const usize positionBytes = usize{vertexCount} * CORNERS * sizeof(uint64);
    if (vertexCount < CORNERS || vertexCount > MAX_HUMAN_VERTICES || reader.GetRemainingSize() < positionBytes ||
        ComputeGenerationDigest({product.GetDataOrNull() + (product.GetSize() - reader.GetRemainingSize()),
                                 positionBytes}) != face.Positions)
    {
        return false;
    }
    for (uint32 i = 0; i < vertexCount; ++i)
    {
        (void)ReadVector(reader);
    }
    for (Vector3d& feature : face.Features)
    {
        feature = ReadVector(reader);
    }
    face.Measurements = ReadMeasurements(reader);
    face.Quality = ReadQuality(reader);
    if (reader.IsAtEnd() == false || IsAccepted(face.Measurements, face.Quality) == false)
    {
        return false;
    }
    outFace = face;
    return true;
}

bool TryReadIdentityPositions(Input product, GenerationDigest& outPositions) noexcept
{
    GenerationByteReader reader(product);
    (void)reader.ReadDigest();
    (void)reader.ReadUInt32();
    (void)reader.ReadDigest();
    const GenerationDigest positions = reader.ReadDigest();
    if (reader.HasFailed() == true)
    {
        return false;
    }
    outPositions = positions;
    return true;
}

void WriteIdentity(const GenerationStage& stage,
                   const FaceModel& model,
                   const FaceSurface& surface,
                   const HumanFaceQuality& quality,
                   GenerationByteWriter& outProduct) noexcept
{
    outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
    outProduct.WriteUInt32(static_cast<uint32>(surface.Points.GetSize()));
    outProduct.WriteDigest(model.Topology);
    outProduct.WriteDigest(DigestPositions(surface.Points));
    for (const Vector3d& point : surface.Points)
    {
        WriteVector(point, outProduct);
    }
    for (const Vector3d& feature : surface.Features)
    {
        WriteVector(feature, outProduct);
    }
    WriteMeasurements(MeasureFace(model, surface), outProduct);
    WriteQuality(quality, outProduct);
}

// The body surface is the last input of both geometry stages in a combined plan.
GenerationStatus TryBindSurface(Input product, FaceModel& inoutModel) noexcept
{
    BodySurface surface;
    if (TryReadSurfaceGeometry(product, surface) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    return TryBindFace(foundation::Move(surface), inoutModel);
}

// Shapes the identity with every expression at zero and checks it at the neutral expression: lids open, lips sealed.
class IdentityKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        FaceModel model;
        FaceValues values{};
        if (inputs.GetSize() > 1 || TryDecodeFaceParameters(stage.Parameters, model, values) == false ||
            model.PoseTests.IsEmpty() == false || model.Controls.GetSize() != model.IdentityCount)
        {
            return GenerationStatus::InvalidInput;
        }
        if (inputs.IsEmpty() == false)
        {
            const GenerationStatus status = TryBindSurface(inputs[0], model);
            if (status != GenerationStatus::Success)
            {
                return status;
            }
        }
        FaceSurface surface;
        HumanFaceQuality quality;
        FaceFailure failure;
        Array<uint64> neutralPairs;
        if (TryEvaluateFace(model, values, surface) == false ||
            TryFindIntersections(model.Points, model.Faces, neutralPairs) == false ||
            TryCheckFace(model, surface, neutralPairs, FaceOpening::Open, FaceOpening::Closed, quality, failure) ==
                false)
        {
            return GenerationStatus::OutOfMemory;
        }
        if (failure.Issue != HumanFaceIssue::None)
        {
            return GenerationStatus::ConstraintFailed;
        }
        WriteIdentity(stage, model, surface, quality, outProduct);
        if (outProduct.HasFailed() == true || outProduct.GetBytes().IsEmpty() == true)
        {
            return GenerationStatus::OutOfMemory;
        }
        HumanFace face;
        return TryReadIdentity(stage, outProduct.GetBytes(), face) == true ? GenerationStatus::Success
                                                                           : GenerationStatus::ConstraintFailed;
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept override
    {
        HumanFace face;
        return TryReadIdentity(stage, product, face);
    }
};

// Pose test product: parameter digest, identity product digest, test count, then per test the posed positions digest,
// measurements and quality.
bool TryReadPoseTests(const GenerationStage& stage,
                      GenerationInputProducts inputs,
                      Input product,
                      HumanFace& inoutFace) noexcept
{
    GenerationByteReader reader(product);
    if (inputs.IsEmpty() == true || inputs.GetSize() > 2 ||
        reader.ReadDigest() != ComputeGenerationDigest(stage.Parameters) ||
        reader.ReadDigest() != ComputeGenerationDigest(inputs[0]))
    {
        return false;
    }
    const uint32 count = reader.ReadUInt32();
    if (count > MAX_HUMAN_FACE_POSE_TESTS)
    {
        return false;
    }
    StaticArray<HumanFacePoseResult, MAX_HUMAN_FACE_POSE_TESTS> results{};
    for (uint32 i = 0; i < count; ++i)
    {
        (void)reader.ReadDigest();
        results[i].Measurements = ReadMeasurements(reader);
        results[i].Quality = ReadQuality(reader);
        if (IsAccepted(results[i].Measurements, results[i].Quality) == false)
        {
            return false;
        }
    }
    if (reader.IsAtEnd() == false)
    {
        return false;
    }
    for (uint32 i = 0; i < count; ++i)
    {
        inoutFace.PoseTests[i].Measurements = results[i].Measurements;
        inoutFace.PoseTests[i].Quality = results[i].Quality;
    }
    inoutFace.PoseTestCount = count;
    return true;
}

// Applies each declared test pose to the identity product and checks the declared lid and lip states.
class PoseTestKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        FaceModel model;
        FaceValues values{};
        GenerationDigest accepted;
        if (inputs.IsEmpty() == true || inputs.GetSize() > 2 ||
            TryDecodeFaceParameters(stage.Parameters, model, values) == false ||
            TryReadIdentityPositions(inputs[0], accepted) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        if (inputs.GetSize() == 2)
        {
            const GenerationStatus status = TryBindSurface(inputs[1], model);
            if (status != GenerationStatus::Success)
            {
                return status;
            }
        }
        FaceSurface surface;
        Array<uint64> neutralPairs;
        if (TryEvaluateFace(model, values, surface) == false ||
            TryFindIntersections(model.Points, model.Faces, neutralPairs) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        if (DigestPositions(surface.Points) != accepted)
        {
            return GenerationStatus::InvalidInput;
        }
        outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
        outProduct.WriteDigest(ComputeGenerationDigest(inputs[0]));
        outProduct.WriteUInt32(static_cast<uint32>(model.PoseTests.GetSize()));
        for (const FacePoseTest& test : model.PoseTests)
        {
            HumanFaceQuality quality;
            FaceFailure failure;
            if (TryEvaluateFace(model, WithExpressions(model, values, test.Weights), surface) == false ||
                TryCheckFace(model, surface, neutralPairs, test.Lids, test.Lips, quality, failure) == false)
            {
                return GenerationStatus::OutOfMemory;
            }
            if (failure.Issue != HumanFaceIssue::None)
            {
                return GenerationStatus::ConstraintFailed;
            }
            outProduct.WriteDigest(DigestPositions(surface.Points));
            WriteMeasurements(MeasureFace(model, surface), outProduct);
            WriteQuality(quality, outProduct);
        }
        if (outProduct.HasFailed() == true)
        {
            return GenerationStatus::OutOfMemory;
        }
        HumanFace face;
        return TryReadPoseTests(stage, inputs, outProduct.GetBytes(), face) == true
                   ? GenerationStatus::Success
                   : GenerationStatus::ConstraintFailed;
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override
    {
        HumanFace face;
        return TryReadPoseTests(stage, inputs, product, face);
    }
};

// Binds the accepted identity and its pose tests to the family material. A material edit reruns only this stage.
class DefinitionKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        if (inputs.GetSize() != 2 && inputs.GetSize() != COMBINED_DEFINITION_INPUTS)
        {
            return GenerationStatus::InvalidInput;
        }
        outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
        for (Input input : inputs)
        {
            outProduct.WriteDigest(ComputeGenerationDigest(input));
        }
        return outProduct.HasFailed() == true ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override
    {
        GenerationByteReader reader(product);
        if (reader.ReadDigest() != ComputeGenerationDigest(stage.Parameters))
        {
            return false;
        }
        for (Input input : inputs)
        {
            if (reader.ReadDigest() != ComputeGenerationDigest(input))
            {
                return false;
            }
        }
        return reader.IsAtEnd();
    }
};

void SetControl(const FaceModel& model, uint32 control, ResourceId& outField) noexcept
{
    if (control != NO_INDEX)
    {
        SetReportId(model.Controls[control].Id.View(), outField);
    }
}

bool IsFeatureIssue(HumanFaceIssue issue) noexcept
{
    switch (issue)
    {
        case HumanFaceIssue::CrossedEyelid:
        case HumanFaceIssue::UnexpectedLidState:
        case HumanFaceIssue::GlobePenetration:
        case HumanFaceIssue::DetachedEyelid:
        case HumanFaceIssue::CrossedLips:
        case HumanFaceIssue::UnexpectedLipState:
        case HumanFaceIssue::TeethThroughLips:
        case HumanFaceIssue::MisplacedAnchor:
            return true;
        default:
            return false;
    }
}

/// What a diagnosis evaluates: the identity and its pose tests (cook), or one transient pose.
struct FaceTrial final
{
    const FaceModel& Model;
    const Array<uint64>& NeutralPairs;
    /// The expression weights of a transient pose; null for a cook.
    const FaceValues* PoseOrNull = nullptr;
};

// The first failure of a trial, with the surface it was found on and the pose test it belongs to.
bool TryFindFailure(const FaceTrial& trial,
                    const FaceValues& values,
                    FaceSurface& outSurface,
                    FaceFailure& outFailure,
                    usize& outPoseTest) noexcept
{
    const FaceModel& model = trial.Model;
    HumanFaceQuality quality;
    outPoseTest = NO_INDEX;
    if (trial.PoseOrNull != nullptr)
    {
        return TryEvaluateFace(model, WithExpressions(model, values, *trial.PoseOrNull), outSurface) == true &&
               TryCheckFace(model,
                            outSurface,
                            trial.NeutralPairs,
                            FaceOpening::Any,
                            FaceOpening::Any,
                            quality,
                            outFailure) == true;
    }
    if (TryEvaluateFace(model, values, outSurface) == false || TryCheckFace(model,
                                                                            outSurface,
                                                                            trial.NeutralPairs,
                                                                            FaceOpening::Open,
                                                                            FaceOpening::Closed,
                                                                            quality,
                                                                            outFailure) == false)
    {
        return false;
    }
    for (usize t = 0; t < model.PoseTests.GetSize() && outFailure.Issue == HumanFaceIssue::None; ++t)
    {
        const FacePoseTest& test = model.PoseTests[t];
        if (TryEvaluateFace(model, WithExpressions(model, values, test.Weights), outSurface) == false ||
            TryCheckFace(model, outSurface, trial.NeutralPairs, test.Lids, test.Lips, quality, outFailure) == false)
        {
            return false;
        }
        outPoseTest = outFailure.Issue != HumanFaceIssue::None ? t : NO_INDEX;
    }
    return true;
}

bool Passes(const FaceTrial& trial, const FaceValues& values) noexcept
{
    FaceSurface surface;
    FaceFailure failure;
    usize test = NO_INDEX;
    return TryFindFailure(trial, values, surface, failure, test) == true && failure.Issue == HumanFaceIssue::None;
}

// Explain a rejected identity or pose: the failed check, the controls that drive it and the largest value of the
// weaker of them that may change (an identity control for a cook, an expression for a pose), moved toward zero with
// every other value fixed, that passes every check.
void DiagnoseFace(const FaceTrial& trial, const FaceValues& values, HumanFaceReport& outReport) noexcept
{
    const FaceModel& model = trial.Model;
    FaceSurface surface;
    FaceFailure failure;
    usize poseTest = NO_INDEX;
    if (TryFindFailure(trial, values, surface, failure, poseTest) == false || failure.Issue == HumanFaceIssue::None)
    {
        return;
    }
    const bool isPose = trial.PoseOrNull != nullptr;
    outReport.Issue = failure.Issue;
    outReport.Document = isPose == true ? HumanFaceDocument::Pose : HumanFaceDocument::Recipe;
    outReport.Element = failure.Element;
    outReport.OtherElement = failure.OtherElement;
    outReport.Value = failure.Value;
    outReport.Limit = failure.Limit;
    if (IsFeatureIssue(failure.Issue) == true)
    {
        SetReportId(GetFeatureName(failure.Element), outReport.Feature);
    }
    if (poseTest != NO_INDEX)
    {
        SetReportId(model.PoseTests[poseTest].Id.View(), outReport.PoseTest);
    }
    uint32 first = NO_INDEX;
    uint32 second = NO_INDEX;
    RankFaceContributions(model, surface, failure, first, second);
    SetControl(model, first, outReport.FirstControl);
    SetControl(model, second, outReport.SecondControl);
    const auto isRepairable = [&model, isPose](uint32 control) noexcept {
        return control != NO_INDEX && IsExpression(model, control) == isPose;
    };
    const uint32 repair = isRepairable(second) == true ? second : (isRepairable(first) == true ? first : NO_INDEX);
    if (repair == NO_INDEX)
    {
        return;
    }
    // A pose trial varies its expression weights; a cook trial varies the identity values.
    FaceValues pose = isPose == true ? *trial.PoseOrNull : FaceValues{};
    FaceValues identity = values;
    FaceValues& varied = isPose == true ? pose : identity;
    const float64 rejected = varied[repair];
    const FaceTrial repaired{trial.Model, trial.NeutralPairs, isPose == true ? &pose : nullptr};
    varied[repair] = 0;
    if (Passes(repaired, identity) == false)
    {
        return;
    }
    float64 lower = 0;
    float64 upper = 1;
    for (usize step = 0; step < REPAIR_STEPS; ++step)
    {
        const float64 middle = (lower + upper) * 0.5;
        varied[repair] = rejected * middle;
        if (Passes(repaired, identity) == true)
        {
            lower = middle;
        }
        else
        {
            upper = middle;
        }
    }
    SetControl(model, repair, outReport.RepairControl);
    outReport.RepairValue = rejected * lower;
    outReport.HasRepair = true;
}

void WriteDefinitionParameters(const FamilyModel& family,
                               const FaceModel& model,
                               GenerationByteWriter& outWriter) noexcept
{
    for (std::string_view text : {family.Family, family.Source, family.Material, family.Attribution, family.License})
    {
        WriteText(text, outWriter);
    }
    outWriter.WriteUInt64(family.Revision);
    outWriter.WriteUInt64(family.SourceRevision);
    WriteText(model.Face.View(), outWriter);
    outWriter.WriteUInt64(model.Revision);
}

struct FaceKernels final
{
    BodyKernels Body;
    IdentityKernel Identity;
    PoseTestKernel Poses;
    DefinitionKernel Definition;
};

using FacePlan = StaticArray<GenerationStage, BODY_PLAN_STAGES + PLAN_STAGES>;

// Optional H1 stages precede the three H2 stages. Only the final binding depends on the body material.
bool TryPlanFace(const FaceInputs& parsed, usize firstFace, FaceKernels& inoutKernels, FacePlan& outStages) noexcept
{
    const FaceModel& model = parsed.Model;
    FaceModel identity;
    if (TryCopyIdentity(model, identity) == false)
    {
        return false;
    }

    if (parsed.HasBody == true &&
        TryPlanBody(parsed.Body, inoutKernels.Body, outStages[BODY_SURFACE_INDEX], outStages[BODY_DEFINITION_INDEX]) ==
            false)
    {
        return false;
    }
    const StaticArray<uint32, PLAN_STAGES> stageIds{{IDENTITY_STAGE, POSE_TEST_STAGE, DEFINITION_STAGE}};
    const StaticArray<uint32, PLAN_STAGES> operators{{IDENTITY_OPERATOR, POSE_TEST_OPERATOR, DEFINITION_OPERATOR}};
    const StaticArray<GenerationStageKernel*, PLAN_STAGES> kernels{
        {&inoutKernels.Identity, &inoutKernels.Poses, &inoutKernels.Definition}};
    for (usize i = 0; i < PLAN_STAGES; ++i)
    {
        outStages[firstFace + i].Scope = parsed.HasBody == true ? COMBINED_FACE_SCOPE : FACE_SCOPE;
        outStages[firstFace + i].Stage = stageIds[i];
        outStages[firstFace + i].Operator = operators[i];
        outStages[firstFace + i].OperatorVersion = FACE_VERSION;
        outStages[firstFace + i].Schema = FACE_VERSION;
        outStages[firstFace + i].KernelOrNull = kernels[i];
    }
    GenerationByteWriter identityParameters;
    WriteFaceParameters(identity, parsed.Identity, identityParameters);
    GenerationByteWriter poseParameters;
    WriteFaceParameters(model, parsed.Identity, poseParameters);
    GenerationByteWriter binding;
    WriteDefinitionParameters(parsed.Body.Family, model, binding);
    GenerationStage& identityStage = outStages[firstFace + IDENTITY_INDEX];
    GenerationStage& poseStage = outStages[firstFace + POSE_TEST_INDEX];
    GenerationStage& definition = outStages[firstFace + DEFINITION_INDEX];
    if (identityParameters.HasFailed() == true || poseParameters.HasFailed() == true || binding.HasFailed() == true ||
        identityStage.Parameters.TryAddRange(identityParameters.GetBytes()) == false ||
        poseStage.Parameters.TryAddRange(poseParameters.GetBytes()) == false ||
        definition.Parameters.TryAddRange(binding.GetBytes()) == false ||
        poseStage.Inputs.TryAdd(firstFace + IDENTITY_INDEX) == false ||
        definition.Inputs.TryAdd(firstFace + IDENTITY_INDEX) == false ||
        definition.Inputs.TryAdd(firstFace + POSE_TEST_INDEX) == false)
    {
        return false;
    }
    return parsed.HasBody == false || (identityStage.Inputs.TryAdd(BODY_SURFACE_INDEX) == true &&
                                       poseStage.Inputs.TryAdd(BODY_SURFACE_INDEX) == true &&
                                       definition.Inputs.TryAdd(BODY_DEFINITION_INDEX) == true);
}

} // namespace

foundation::math::Vector3d ProjectHumanFacePoint(foundation::math::Vector3d point, HumanFaceCamera camera) noexcept
{
    switch (camera)
    {
        case HumanFaceCamera::ThreeQuarter:
            return {(point.X - point.Z) * THREE_QUARTER_AXIS, point.Y, (point.X + point.Z) * THREE_QUARTER_AXIS};
        case HumanFaceCamera::Profile:
            return {-point.Z, point.Y, point.X};
        default:
            return point;
    }
}

GenerationStatus TryCookHumanFace(const HumanFaceInputs& inputs,
                                  GenerationCoordinator& inoutCoordinator,
                                  GenerationTrace& inoutTrace,
                                  HumanFace& outFace,
                                  HumanFaceReport& outReport) noexcept
{
    HumanFaceReport report;
    FaceInputs parsed;
    GenerationStatus status = TryReadFacePlan(inputs, parsed, report);
    if (status != GenerationStatus::Success)
    {
        outReport = report;
        return status;
    }
    const FaceModel& model = parsed.Model;
    FaceKernels kernels;
    FacePlan stages;
    const usize firstFace = parsed.HasBody == true ? BODY_PLAN_STAGES : 0;
    if (TryPlanFace(parsed, firstFace, kernels, stages) == false)
    {
        outReport = report;
        return GenerationStatus::OutOfMemory;
    }
    const BorrowedView<const GenerationStage> fullPlan{stages.GetData(), firstFace + PLAN_STAGES};
    GenerationCandidate candidate;
    status = inoutCoordinator.TryBeginCandidate(fullPlan, candidate);
    HumanBody body;
    if (status == GenerationStatus::Success && parsed.HasBody == true)
    {
        status = inoutCoordinator.TryRequestScope(fullPlan, BODY_SCOPE, inoutTrace, candidate);
        if (status == GenerationStatus::ConstraintFailed)
        {
            DiagnoseSurface(parsed.Body.Model, parsed.Body.Values, report.Body);
        }
        if (status == GenerationStatus::Success)
        {
            status = TryReadBodyResult(parsed.Body, stages[BODY_SURFACE_INDEX], candidate, body, report.Body);
        }
        if (status != GenerationStatus::Success)
        {
            report.Document = HumanFaceDocument::Body;
            report.Issue = HumanFaceIssue::RejectedBody;
        }
    }
    if (status == GenerationStatus::Success)
    {
        status = inoutCoordinator.TryRequestAll(fullPlan, inoutTrace, candidate);
    }
    if (status == GenerationStatus::ConstraintFailed && report.Issue == HumanFaceIssue::None)
    {
        Array<uint64> neutralPairs;
        const GenerationStatus binding =
            parsed.HasBody == true ? TryBindSurface(candidate.Products[BODY_SURFACE_INDEX].Bytes, parsed.Model)
                                   : GenerationStatus::Success;
        if (binding == GenerationStatus::ConstraintFailed)
        {
            report.Document = HumanFaceDocument::Face;
            report.Issue = HumanFaceIssue::InvalidHeadHeight;
        }
        else if (binding == GenerationStatus::Success &&
                 TryFindIntersections(model.Points, model.Faces, neutralPairs) == true)
        {
            DiagnoseFace({model, neutralPairs, nullptr}, parsed.Identity, report);
        }
    }
    HumanFace face;
    if (status == GenerationStatus::Success)
    {
        const BorrowedView<const uint8> identityProduct = candidate.Products[firstFace + IDENTITY_INDEX].Bytes;
        const GenerationInputProducts poseInputs{&identityProduct, 1};
        if (TryReadIdentity(stages[firstFace + IDENTITY_INDEX], identityProduct, face) == false ||
            TryReadPoseTests(stages[firstFace + POSE_TEST_INDEX],
                             poseInputs,
                             candidate.Products[firstFace + POSE_TEST_INDEX].Bytes,
                             face) == false)
        {
            status = GenerationStatus::ConstraintFailed;
        }
    }
    if (status == GenerationStatus::Success)
    {
        face.Body = body;
        face.ControlCount = model.IdentityCount;
        for (usize i = 0; i < model.IdentityCount; ++i)
        {
            face.Controls[i] = parsed.Identity[i];
        }
        for (usize t = 0; t < face.PoseTestCount; ++t)
        {
            face.PoseTests[t].PoseTest = model.PoseTests[t].Id;
        }
        face.Identity = candidate.Products[firstFace + IDENTITY_INDEX].Output;
        face.Poses = candidate.Products[firstFace + POSE_TEST_INDEX].Output;
        face.Definition = candidate.Products[firstFace + DEFINITION_INDEX].Output;
        status = inoutCoordinator.TryPublish(candidate);
    }
    else
    {
        inoutCoordinator.Reject(candidate);
    }
    if (status == GenerationStatus::Success)
    {
        outFace = face;
        report = {};
    }
    outReport = report;
    return status;
}

GenerationStatus TryPoseHumanFace(const HumanFaceInputs& inputs,
                                  foundation::BorrowedView<const uint8> pose,
                                  const HumanFace& identity,
                                  HumanFacePose& outPose,
                                  HumanFaceReport& outReport) noexcept
{
    HumanFaceReport report;
    FaceInputs parsed;
    GenerationStatus status = TryReadFaceInputs(inputs, parsed, report);
    FaceRequest expressions;
    if (status == GenerationStatus::Success)
    {
        status = TryReadFaceRequest(pose, HumanFaceDocument::Pose, parsed.Model, expressions, report);
    }
    if (status != GenerationStatus::Success)
    {
        outReport = report;
        return status;
    }
    const FaceModel& model = parsed.Model;
    FaceSurface surface;
    Array<uint64> neutralPairs;
    if (TryEvaluateFace(model, parsed.Identity, surface) == false ||
        TryFindIntersections(model.Points, model.Faces, neutralPairs) == false)
    {
        outReport = report;
        return GenerationStatus::OutOfMemory;
    }
    const GenerationDigest identityPositions = DigestPositions(surface.Points);
    if (identityPositions != identity.Positions)
    {
        report.Document = HumanFaceDocument::Recipe;
        report.Issue = HumanFaceIssue::IdentityMismatch;
        outReport = report;
        return GenerationStatus::ConstraintFailed;
    }
    HumanFaceQuality quality;
    FaceFailure failure;
    if (TryEvaluateFace(model, WithExpressions(model, parsed.Identity, expressions.Values), surface) == false ||
        TryCheckFace(model, surface, neutralPairs, FaceOpening::Any, FaceOpening::Any, quality, failure) == false)
    {
        outReport = report;
        return GenerationStatus::OutOfMemory;
    }
    if (failure.Issue != HumanFaceIssue::None)
    {
        DiagnoseFace({model, neutralPairs, &expressions.Values}, parsed.Identity, report);
        outReport = report;
        return GenerationStatus::ConstraintFailed;
    }
    HumanFacePose result;
    for (usize f = 0; f < HUMAN_FACE_FEATURE_COUNT; ++f)
    {
        result.Features[f] = surface.Features[f];
    }
    result.Measurements = MeasureFace(model, surface);
    result.Quality = quality;
    result.ExpressionCount = model.Controls.GetSize() - model.IdentityCount;
    for (usize i = 0; i < result.ExpressionCount; ++i)
    {
        result.Expressions[i] = expressions.Values[model.IdentityCount + i];
    }
    result.IdentityPositions = identityPositions;
    result.Positions = DigestPositions(surface.Points);
    outPose = result;
    outReport = {};
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural
