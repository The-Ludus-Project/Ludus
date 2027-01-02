#include <ludus/content/procedural/character/human_body.h>

#include "internal/human_body_cook.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
using namespace human;
using foundation::Array;
using namespace foundation::math;

constexpr uint32 BODY_VERSION = 1;
constexpr uint32 SURFACE_OPERATOR = 0x48424459;    // HBDY
constexpr uint32 DEFINITION_OPERATOR = 0x48444546; // HDEF
constexpr uint32 SURFACE_STAGE = 1;
constexpr uint32 DEFINITION_STAGE = 2;
/// Halvings of a control range when resolving a measurement request; reaches float64 resolution.
constexpr usize RESOLUTION_STEPS = 64;
/// Halvings of the repair interval; locates the boundary to about 1e-12 of the requested value.
constexpr usize REPAIR_STEPS = 40;
/// Distance from 1 to the next float64.
constexpr float64 FLOAT64_EPSILON = 0x1p-52;

/// Two values that were chosen to reach a combination's limit may add up to slightly more than it. Reading each value
/// and the limit, and adding, rounds by half a unit in the last place each; the allowance covers twice that.
float64 GetSumRounding(float64 first, float64 second, float64 limit) noexcept
{
    return FLOAT64_EPSILON * (Abs(first) + Abs(second) + Abs(limit));
}

bool TryReadSurface(const GenerationStage& stage, Input product, HumanBody& outBody) noexcept
{
    GenerationByteReader reader(product);
    if (reader.ReadDigest() != ComputeGenerationDigest(stage.Parameters))
    {
        return false;
    }
    HumanBody body;
    const uint32 vertexCount = reader.ReadUInt32();
    body.Topology = reader.ReadDigest();
    body.Positions = reader.ReadDigest();
    const usize positionBytes = usize{vertexCount} * CORNERS * sizeof(uint64);
    if (vertexCount < CORNERS || vertexCount > MAX_HUMAN_VERTICES || reader.GetRemainingSize() < positionBytes ||
        ComputeGenerationDigest({product.GetDataOrNull() + (product.GetSize() - reader.GetRemainingSize()),
                                 positionBytes}) != body.Positions)
    {
        return false;
    }
    for (uint32 i = 0; i < vertexCount; ++i)
    {
        (void)ReadVector(reader);
    }
    const uint32 guideCount = reader.ReadUInt32();
    if (guideCount > MAX_HUMAN_GUIDES)
    {
        return false;
    }
    for (uint32 i = 0; i < guideCount; ++i)
    {
        (void)ReadVector(reader);
    }
    HumanInspection& landmarks = body.Landmarks;
    for (Vector3d* field : {&landmarks.Crown,
                            &landmarks.Sole,
                            &landmarks.LeftShoulder,
                            &landmarks.RightShoulder,
                            &landmarks.LeftEye,
                            &landmarks.RightEye})
    {
        *field = ReadVector(reader);
    }
    landmarks.Stature = landmarks.Crown.Y - landmarks.Sole.Y;
    landmarks.ShoulderBreadth = Distance(landmarks.LeftShoulder, landmarks.RightShoulder);
    landmarks.EyeSeparation = Distance(landmarks.LeftEye, landmarks.RightEye);
    HumanBodyMeasurements& measurements = body.Measurements;
    for (float64* field : {&measurements.Stature,
                           &measurements.ShoulderBreadth,
                           &measurements.EyeSeparation,
                           &measurements.LeftArmLength,
                           &measurements.RightArmLength,
                           &measurements.LeftLegLength,
                           &measurements.RightLegLength,
                           &measurements.ChestGirth,
                           &measurements.WaistGirth,
                           &measurements.HipGirth,
                           &measurements.SilhouetteWidth,
                           &measurements.SilhouetteDepth,
                           &measurements.SilhouetteHeight})
    {
        *field = ReadFloat(reader);
    }
    HumanBodyQuality& quality = body.Quality;
    for (float64* field : {&quality.MinimumAreaRatio,
                           &quality.MaximumAreaRatio,
                           &quality.MinimumNormalAlignment,
                           &quality.MaximumSeamStretch,
                           &quality.MaximumGuideDrift,
                           &quality.MinimumBoneLength})
    {
        *field = ReadFloat(reader);
    }
    quality.NewIntersections = reader.ReadUInt32();
    if (reader.IsAtEnd() == false || AreLandmarksOrdered(landmarks) == false || quality.NewIntersections != 0 ||
        IsFinite(measurements.Stature) == false)
    {
        return false;
    }
    outBody = body;
    return true;
}

void WriteSurface(const GenerationStage& stage,
                  const BodyModel& model,
                  const BodySurface& surface,
                  const HumanBodyQuality& quality,
                  GenerationByteWriter& outProduct) noexcept
{
    GenerationByteWriter positions;
    for (const Vector3d& point : surface.Points)
    {
        WriteVector(point, positions);
    }
    HumanInspection landmarks;
    const HumanBodyMeasurements measurements = MeasureBody(model, surface, landmarks);
    outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
    outProduct.WriteUInt32(static_cast<uint32>(surface.Points.GetSize()));
    outProduct.WriteDigest(model.Topology);
    outProduct.WriteDigest(positions.ComputeDigest());
    for (const Vector3d& point : surface.Points)
    {
        WriteVector(point, outProduct);
    }
    outProduct.WriteUInt32(static_cast<uint32>(surface.Guides.GetSize()));
    for (const Vector3d& guide : surface.Guides)
    {
        WriteVector(guide, outProduct);
    }
    for (const Vector3d& point : {landmarks.Crown,
                                  landmarks.Sole,
                                  landmarks.LeftShoulder,
                                  landmarks.RightShoulder,
                                  landmarks.LeftEye,
                                  landmarks.RightEye})
    {
        WriteVector(point, outProduct);
    }
    for (usize m = 0; m < MEASUREMENT_COUNT; ++m)
    {
        WriteFloat(GetMeasurement(measurements, m), outProduct);
    }
    for (float64 value : {quality.MinimumAreaRatio,
                          quality.MaximumAreaRatio,
                          quality.MinimumNormalAlignment,
                          quality.MaximumSeamStretch,
                          quality.MaximumGuideDrift,
                          quality.MinimumBoneLength})
    {
        WriteFloat(value, outProduct);
    }
    outProduct.WriteUInt32(quality.NewIntersections);
    if (positions.HasFailed() == true)
    {
        outProduct.Clear();
    }
}

void SetControl(const BodyModel& model, uint32 control, ResourceId& outField) noexcept
{
    if (control != NO_INDEX)
    {
        SetReportId(model.Controls[control].Id.View(), outField);
    }
}

bool TryMeasure(const BodyModel& model,
                const ControlValues& values,
                usize measurement,
                BodySurface& inoutScratch,
                float64& outValue) noexcept
{
    if (TryEvaluateBody(model, values, inoutScratch) == false)
    {
        return false;
    }
    HumanInspection landmarks;
    outValue = GetMeasurement(MeasureBody(model, inoutScratch, landmarks), measurement);
    return true;
}

GenerationStatus RejectRecipe(HumanBodyIssue issue, GenerationStatus status, HumanBodyReport& outReport) noexcept
{
    outReport.Document = HumanBodyDocument::Recipe;
    outReport.Issue = issue;
    return status;
}

// Resolve a measurement request with every other control fixed, by bisection over the calibrated control's range.
GenerationStatus TryResolveRequest(const BodyModel& model,
                                   const MeasurementRequest& request,
                                   ControlValues& inoutValues,
                                   BodySurface& inoutScratch,
                                   HumanBodyReport& outReport) noexcept
{
    const uint32 control = model.Calibration[request.Measurement];
    const BodyControl& range = model.Controls[control];
    float64 atMinimum = 0;
    float64 atMaximum = 0;
    inoutValues[control] = range.Minimum;
    const bool hasMinimum = TryMeasure(model, inoutValues, request.Measurement, inoutScratch, atMinimum);
    inoutValues[control] = range.Maximum;
    if (hasMinimum == false || TryMeasure(model, inoutValues, request.Measurement, inoutScratch, atMaximum) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    const float64 low = Min(atMinimum, atMaximum);
    const float64 high = Max(atMinimum, atMaximum);
    if (request.Value < low || request.Value > high)
    {
        SetControl(model, control, outReport.FirstControl);
        SetControl(model, control, outReport.RepairControl);
        SetReportId(GetMeasurementName(request.Measurement), outReport.Measurement);
        outReport.Value = request.Value;
        outReport.SupportedMinimum = low;
        outReport.SupportedMaximum = high;
        outReport.HasRepair = true;
        const bool isBelow = request.Value < low;
        const bool isIncreasing = atMinimum <= atMaximum;
        outReport.RepairValue = isBelow == isIncreasing ? range.Minimum : range.Maximum;
        return RejectRecipe(HumanBodyIssue::UnreachableMeasurement, GenerationStatus::ConstraintFailed, outReport);
    }
    float64 lower = range.Minimum;
    float64 upper = range.Maximum;
    float64 lowerError = atMinimum - request.Value;
    for (usize step = 0; step < RESOLUTION_STEPS; ++step)
    {
        const float64 middle = (lower + upper) * 0.5;
        float64 measured = 0;
        inoutValues[control] = middle;
        if (TryMeasure(model, inoutValues, request.Measurement, inoutScratch, measured) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        const float64 error = measured - request.Value;
        if ((error < 0) == (lowerError < 0))
        {
            lower = middle;
            lowerError = error;
        }
        else
        {
            upper = middle;
        }
    }
    inoutValues[control] = (lower + upper) * 0.5;
    return GenerationStatus::Success;
}

GenerationStatus TryResolveControls(const BodyModel& model,
                                    const BodyRecipe& recipe,
                                    ControlValues& outValues,
                                    HumanBodyReport& outReport) noexcept
{
    ControlValues values = recipe.Values;
    StaticArray<bool, MAX_HUMAN_CONTROLS> isSet = recipe.IsExplicit;
    for (usize i = 0; i < model.Controls.GetSize(); ++i)
    {
        const BodyControl& control = model.Controls[i];
        if (values[i] < control.Minimum || values[i] > control.Maximum)
        {
            SetControl(model, static_cast<uint32>(i), outReport.FirstControl);
            SetControl(model, static_cast<uint32>(i), outReport.RepairControl);
            outReport.Value = values[i];
            outReport.SupportedMinimum = control.Minimum;
            outReport.SupportedMaximum = control.Maximum;
            outReport.HasRepair = true;
            outReport.RepairValue = Clamp(values[i], control.Minimum, control.Maximum);
            return RejectRecipe(HumanBodyIssue::ControlOutOfRange, GenerationStatus::InvalidInput, outReport);
        }
    }
    BodySurface scratch;
    for (usize r = 0; r < recipe.RequestCount; ++r)
    {
        const MeasurementRequest& request = recipe.Requests[r];
        const uint32 control = model.Calibration[request.Measurement];
        if (isSet[control] == true)
        {
            SetControl(model, control, outReport.FirstControl);
            SetReportId(GetMeasurementName(request.Measurement), outReport.Measurement);
            return RejectRecipe(HumanBodyIssue::DuplicateRequest, GenerationStatus::InvalidInput, outReport);
        }
        const GenerationStatus status = TryResolveRequest(model, request, values, scratch, outReport);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        isSet[control] = true;
    }
    for (const BodyExclusion& rule : model.Exclusions)
    {
        const float64 sum = values[rule.First] + values[rule.Second];
        if (sum <= rule.MaximumSum + GetSumRounding(values[rule.First], values[rule.Second], rule.MaximumSum))
        {
            continue;
        }
        SetControl(model, rule.First, outReport.FirstControl);
        SetControl(model, rule.Second, outReport.SecondControl);
        outReport.Value = sum;
        outReport.Limit = rule.MaximumSum;
        const BodyControl& second = model.Controls[rule.Second];
        const BodyControl& first = model.Controls[rule.First];
        const float64 secondRepair = rule.MaximumSum - values[rule.First];
        const float64 firstRepair = rule.MaximumSum - values[rule.Second];
        if (secondRepair >= second.Minimum && secondRepair <= second.Maximum)
        {
            SetControl(model, rule.Second, outReport.RepairControl);
            outReport.RepairValue = secondRepair;
            outReport.HasRepair = true;
        }
        else if (firstRepair >= first.Minimum && firstRepair <= first.Maximum)
        {
            SetControl(model, rule.First, outReport.RepairControl);
            outReport.RepairValue = firstRepair;
            outReport.HasRepair = true;
        }
        return RejectRecipe(HumanBodyIssue::IncompatibleControls, GenerationStatus::ConstraintFailed, outReport);
    }
    outValues = values;
    return GenerationStatus::Success;
}

bool Passes(const BodyModel& model, const ControlValues& values, BodySurface& inoutScratch) noexcept
{
    HumanBodyQuality quality;
    BodyFailure failure;
    return TryEvaluateBody(model, values, inoutScratch) == true &&
           TryCheckBody(model, inoutScratch, quality, failure) == true && failure.Issue == HumanBodyIssue::None;
}

} // namespace

namespace human
{
GenerationStatus BodySurfaceKernel::TryExecute(const GenerationStage& stage,
                                               GenerationInputProducts,
                                               GenerationByteWriter& outProduct) noexcept
{
    BodyModel model;
    ControlValues values{};
    if (TryDecodeBodyParameters(stage.Parameters, model, values) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    BodySurface surface;
    HumanBodyQuality quality;
    BodyFailure failure;
    if (TryEvaluateBody(model, values, surface) == false || TryCheckBody(model, surface, quality, failure) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    if (failure.Issue != HumanBodyIssue::None)
    {
        return GenerationStatus::ConstraintFailed;
    }
    WriteSurface(stage, model, surface, quality, outProduct);
    if (outProduct.HasFailed() == true || outProduct.GetBytes().IsEmpty() == true)
    {
        return GenerationStatus::OutOfMemory;
    }
    HumanBody body;
    return TryReadSurface(stage, outProduct.GetBytes(), body) == true ? GenerationStatus::Success
                                                                      : GenerationStatus::ConstraintFailed;
}

bool BodySurfaceKernel::IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept
{
    HumanBody body;
    return TryReadSurface(stage, product, body);
}

GenerationStatus BodyDefinitionKernel::TryExecute(const GenerationStage& stage,
                                                  GenerationInputProducts inputs,
                                                  GenerationByteWriter& outProduct) noexcept
{
    if (inputs.GetSize() != 1)
    {
        return GenerationStatus::InvalidInput;
    }
    outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
    outProduct.WriteDigest(ComputeGenerationDigest(inputs[0]));
    return outProduct.HasFailed() == true ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}

bool BodyDefinitionKernel::IsValidProduct(const GenerationStage& stage,
                                          GenerationInputProducts inputs,
                                          Input product) noexcept
{
    GenerationByteReader reader(product);
    return inputs.GetSize() == 1 && reader.ReadDigest() == ComputeGenerationDigest(stage.Parameters) &&
           reader.ReadDigest() == ComputeGenerationDigest(inputs[0]) && reader.IsAtEnd() == true;
}

bool TryReadSurfaceGeometry(Input product, BodySurface& outSurface) noexcept
{
    GenerationByteReader reader(product);
    (void)reader.ReadDigest();
    const uint32 vertexCount = reader.ReadUInt32();
    (void)reader.ReadDigest();
    (void)reader.ReadDigest();
    if (vertexCount > MAX_HUMAN_VERTICES || outSurface.Points.TryResize(vertexCount) == false)
    {
        return false;
    }
    for (Vector3d& point : outSurface.Points)
    {
        point = ReadVector(reader);
    }
    const uint32 guideCount = reader.ReadUInt32();
    if (guideCount > MAX_HUMAN_GUIDES || outSurface.Guides.TryResize(guideCount) == false)
    {
        return false;
    }
    for (Vector3d& guide : outSurface.Guides)
    {
        guide = ReadVector(reader);
    }
    return reader.HasFailed() == false;
}

// Explain a surface the kernel rejected: the failed check, the controls that drive it and the largest value of the
// weaker of them, moved toward zero with every other control fixed, that passes every check.
void DiagnoseSurface(const BodyModel& model, const ControlValues& values, HumanBodyReport& outReport) noexcept
{
    BodySurface surface;
    HumanBodyQuality quality;
    BodyFailure failure;
    if (TryEvaluateBody(model, values, surface) == false || TryCheckBody(model, surface, quality, failure) == false ||
        failure.Issue == HumanBodyIssue::None)
    {
        return;
    }
    outReport.Issue = failure.Issue;
    outReport.Document = HumanBodyDocument::Recipe;
    outReport.Element = failure.Element;
    outReport.OtherElement = failure.OtherElement;
    outReport.Value = failure.Value;
    outReport.Limit = failure.Limit;
    uint32 first = NO_INDEX;
    uint32 second = NO_INDEX;
    RankContributions(model, surface, failure, first, second);
    SetControl(model, first, outReport.FirstControl);
    SetControl(model, second, outReport.SecondControl);
    const uint32 repair = second != NO_INDEX ? second : first;
    if (repair == NO_INDEX)
    {
        return;
    }
    ControlValues trial = values;
    trial[repair] = 0;
    if (Passes(model, trial, surface) == false)
    {
        return;
    }
    float64 lower = 0;
    float64 upper = 1;
    for (usize step = 0; step < REPAIR_STEPS; ++step)
    {
        const float64 middle = (lower + upper) * 0.5;
        trial[repair] = values[repair] * middle;
        if (Passes(model, trial, surface) == true)
        {
            lower = middle;
        }
        else
        {
            upper = middle;
        }
    }
    SetControl(model, repair, outReport.RepairControl);
    outReport.RepairValue = values[repair] * lower;
    outReport.HasRepair = true;
}

} // namespace human

namespace
{
void WriteDefinitionParameters(const FamilyModel& family,
                               const BodyModel& model,
                               GenerationByteWriter& outWriter) noexcept
{
    for (std::string_view text : {family.Family, family.Source, family.Material, family.Attribution, family.License})
    {
        WriteText(text, outWriter);
    }
    outWriter.WriteUInt64(family.Revision);
    outWriter.WriteUInt64(family.SourceRevision);
    WriteText(model.Body.View(), outWriter);
    outWriter.WriteUInt64(model.Revision);
}

GenerationStatus CheckRequests(const BodyModel& model,
                               const BodyRecipe& recipe,
                               const HumanBody& body,
                               HumanBodyReport& outReport) noexcept
{
    for (usize r = 0; r < recipe.RequestCount; ++r)
    {
        const MeasurementRequest& request = recipe.Requests[r];
        const float64 achieved = GetMeasurement(body.Measurements, request.Measurement);
        if (Abs(achieved - request.Value) > model.Tolerances.Measurement)
        {
            SetControl(model, model.Calibration[request.Measurement], outReport.FirstControl);
            SetReportId(GetMeasurementName(request.Measurement), outReport.Measurement);
            outReport.Value = achieved;
            outReport.Limit = request.Value;
            return RejectRecipe(HumanBodyIssue::MeasurementMismatch, GenerationStatus::ConstraintFailed, outReport);
        }
    }
    return GenerationStatus::Success;
}
} // namespace

namespace human
{
GenerationStatus
TryReadBodyRequest(const HumanBodyInputs& inputs, BodyRequest& outRequest, HumanBodyReport& outReport) noexcept
{
    GenerationStatus status = TryReadFamily(inputs.Family, inputs.Mesh, outRequest.Family);
    if (status != GenerationStatus::Success)
    {
        outReport.Document = HumanBodyDocument::Family;
        outReport.Issue = status == GenerationStatus::InvalidInput || status == GenerationStatus::ConstraintFailed
                              ? HumanBodyIssue::InvalidDocument
                              : HumanBodyIssue::None;
        return status;
    }
    status = TryReadBody(inputs.Body, inputs.Targets, outRequest.Family, outRequest.Model, outReport);
    if (status == GenerationStatus::Success)
    {
        status = TryReadRecipe(inputs.Recipe, outRequest.Model, outRequest.Recipe, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        status = TryResolveControls(outRequest.Model, outRequest.Recipe, outRequest.Values, outReport);
    }
    return status;
}

bool TryPlanBody(const BodyRequest& request,
                 BodyKernels& inoutKernels,
                 GenerationStage& outSurface,
                 GenerationStage& outDefinition) noexcept
{
    outSurface.Scope = BODY_SCOPE;
    outSurface.Stage = SURFACE_STAGE;
    outSurface.Operator = SURFACE_OPERATOR;
    outSurface.OperatorVersion = BODY_VERSION;
    outSurface.Schema = BODY_VERSION;
    outSurface.KernelOrNull = &inoutKernels.Surface;
    outDefinition.Scope = BODY_SCOPE;
    outDefinition.Stage = DEFINITION_STAGE;
    outDefinition.Operator = DEFINITION_OPERATOR;
    outDefinition.OperatorVersion = BODY_VERSION;
    outDefinition.Schema = BODY_VERSION;
    outDefinition.KernelOrNull = &inoutKernels.Definition;
    GenerationByteWriter parameters;
    WriteBodyParameters(request.Model, request.Values, parameters);
    GenerationByteWriter binding;
    WriteDefinitionParameters(request.Family, request.Model, binding);
    return parameters.HasFailed() == false && binding.HasFailed() == false &&
           outSurface.Parameters.TryAddRange(parameters.GetBytes()) == true &&
           outDefinition.Parameters.TryAddRange(binding.GetBytes()) == true &&
           outDefinition.Inputs.TryAdd(BODY_SURFACE_INDEX) == true;
}

GenerationStatus TryReadBodyResult(const BodyRequest& request,
                                   const GenerationStage& surface,
                                   const GenerationCandidate& candidate,
                                   HumanBody& outBody,
                                   HumanBodyReport& outReport) noexcept
{
    HumanBody body;
    if (TryReadSurface(surface, candidate.Products[BODY_SURFACE_INDEX].Bytes, body) == false)
    {
        return GenerationStatus::ConstraintFailed;
    }
    body.ControlCount = request.Model.Controls.GetSize();
    body.Controls = request.Values;
    body.Surface = candidate.Products[BODY_SURFACE_INDEX].Output;
    body.Definition = candidate.Products[BODY_DEFINITION_INDEX].Output;
    const GenerationStatus status = CheckRequests(request.Model, request.Recipe, body, outReport);
    if (status == GenerationStatus::Success)
    {
        outBody = body;
    }
    return status;
}
} // namespace human

GenerationStatus TryCookHumanBody(const HumanBodyInputs& inputs,
                                  GenerationCoordinator& inoutCoordinator,
                                  GenerationTrace& inoutTrace,
                                  HumanBody& outBody,
                                  HumanBodyReport& outReport) noexcept
{
    HumanBodyReport report;
    BodyRequest request;
    GenerationStatus status = TryReadBodyRequest(inputs, request, report);
    if (status != GenerationStatus::Success)
    {
        outReport = report;
        return status;
    }

    BodyKernels kernels;
    StaticArray<GenerationStage, BODY_PLAN_STAGES> plan;
    if (TryPlanBody(request, kernels, plan[BODY_SURFACE_INDEX], plan[BODY_DEFINITION_INDEX]) == false)
    {
        outReport = report;
        return GenerationStatus::OutOfMemory;
    }
    const BorrowedView<const GenerationStage> stages{plan.GetData(), BODY_PLAN_STAGES};
    GenerationCandidate candidate;
    status = inoutCoordinator.TryBeginCandidate(stages, candidate);
    if (status == GenerationStatus::Success)
    {
        status = inoutCoordinator.TryRequestAll(stages, inoutTrace, candidate);
    }
    if (status == GenerationStatus::ConstraintFailed)
    {
        DiagnoseSurface(request.Model, request.Values, report);
    }
    HumanBody body;
    if (status == GenerationStatus::Success)
    {
        status = TryReadBodyResult(request, plan[BODY_SURFACE_INDEX], candidate, body, report);
    }
    if (status == GenerationStatus::Success)
    {
        status = inoutCoordinator.TryPublish(candidate);
    }
    else
    {
        inoutCoordinator.Reject(candidate);
    }
    if (status == GenerationStatus::Success)
    {
        outBody = body;
        report = {};
    }
    outReport = report;
    return status;
}
} // namespace ludus::content::procedural
