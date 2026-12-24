#include <ludus/content/procedural/character/human_rig.h>

#include "internal/human_rig_model.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
using namespace human;
using animation::AnimationStatus;
using foundation::Array;
using foundation::Fingerprint128;
using namespace foundation::math;

constexpr uint32 RIG_COOK_VERSION = 1;
constexpr uint32 TRANSFER_OPERATOR = 0x48575447;   // HWTG
constexpr uint32 SKELETON_OPERATOR = 0x48534B4C;   // HSKL
constexpr uint32 BINDING_OPERATOR = 0x48424E44;    // HBND
constexpr uint32 DEFINITION_OPERATOR = 0x48524947; // HRIG
/// Scope of the stages that read no shape.
constexpr uint32 TRANSFER_SCOPE = 2;
/// Scope of the stages adapted to one build.
constexpr uint32 RIG_SCOPE = 3;
constexpr uint32 TRANSFER_STAGE = 1;
constexpr uint32 SKELETON_STAGE = 1;
constexpr uint32 BINDING_STAGE = 2;
constexpr uint32 DEFINITION_STAGE = 3;
/// Positions in the rig plan after the two body stages.
constexpr usize TRANSFER_INDEX = BODY_PLAN_STAGES;
constexpr usize SKELETON_INDEX = TRANSFER_INDEX + 1;
constexpr usize BINDING_INDEX = SKELETON_INDEX + 1;
constexpr usize DEFINITION_INDEX = BINDING_INDEX + 1;
constexpr usize RIG_PLAN_STAGES = DEFINITION_INDEX + 1;
/// Input order of the binding stage.
constexpr usize BINDING_SURFACE_INPUT = 0;
constexpr usize BINDING_TRANSFER_INPUT = 1;
constexpr usize BINDING_SKELETON_INPUT = 2;
constexpr usize BINDING_INPUTS = 3;
/// Body definition, weights, skeleton and binding.
constexpr usize DEFINITION_INPUTS = 4;

using RigPlan = StaticArray<GenerationStage, RIG_PLAN_STAGES>;

bool HasParameters(const GenerationStage& stage, Input product) noexcept
{
    GenerationByteReader reader(product);
    return reader.ReadDigest() == ComputeGenerationDigest(stage.Parameters) && reader.HasFailed() == false;
}

GenerationStatus FinishProduct(const GenerationByteWriter& product) noexcept
{
    return product.HasFailed() == true ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}

GenerationStatus RejectPreparation(HumanRigIssue issue, AnimationStatus animation, HumanRigReport& outReport) noexcept
{
    outReport.Animation = animation;
    return RejectRig(HumanRigDocument::Rig,
                     issue,
                     animation == AnimationStatus::OutOfMemory ? GenerationStatus::OutOfMemory
                                                               : GenerationStatus::ConstraintFailed,
                     outReport);
}

/// What the binding stage needs besides its input products.
struct BindingParameters final
{
    uint64 SkeletonId = 0;
    uint64 Revision = 0;
    float64 Tolerance = 0;
    float64 MinimumAlignment = 0;
    Array<Vector3d> Neutral;
};

bool TryReadBindingParameters(Input parameters, BindingParameters& outParameters) noexcept
{
    GenerationByteReader reader(parameters);
    outParameters.SkeletonId = reader.ReadUInt64();
    outParameters.Revision = reader.ReadUInt64();
    outParameters.Tolerance = ReadFloat(reader);
    outParameters.MinimumAlignment = ReadFloat(reader);
    const uint32 count = reader.ReadUInt32();
    if (count > MAX_HUMAN_VERTICES || outParameters.Neutral.TryResize(count) == false)
    {
        return false;
    }
    for (Vector3d& point : outParameters.Neutral)
    {
        point = ReadVector(reader);
    }
    return reader.IsAtEnd() == true && IsFinite(outParameters.Tolerance) == true &&
           IsFinite(outParameters.MinimumAlignment) == true;
}

/// Copies corrected influences onto every level. Reads no shape, so every build reuses its product.
class TransferKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts,
                                GenerationByteWriter& outProduct) noexcept override
    {
        RigModel model;
        Array<SkinTransfer> levels;
        if (TryDecodeTransferParameters(stage.Parameters, model) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        const GenerationStatus status = TryTransferSkin(model, levels, mReport);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
        WriteTransfer(levels, outProduct);
        return FinishProduct(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept override
    {
        Array<SkinTransfer> levels;
        return HasParameters(stage, product) == true && TryReadTransfer(product, levels) == true;
    }

    /// Why the last execution failed.
    [[nodiscard]] LUDUS_INLINE const HumanRigReport& GetReport() const noexcept
    {
        return mReport;
    }

private:
    HumanRigReport mReport;
};

/// Places the skeleton and sockets on the shaped surface.
class SkeletonKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        RigModel model;
        BodySurface surface;
        SkeletonFrames frames;
        if (inputs.GetSize() != 1 || TryDecodeSkeletonParameters(stage.Parameters, model) == false ||
            TryReadSurfaceGeometry(inputs[0], surface) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        const GenerationStatus status = TryAdaptSkeleton(model, surface, frames, mReport);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
        WriteFrames(frames, outProduct);
        return FinishProduct(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept override
    {
        SkeletonFrames frames;
        return HasParameters(stage, product) == true && TryReadFrames(product, frames) == true;
    }

    /// Why the last execution failed.
    [[nodiscard]] LUDUS_INLINE const HumanRigReport& GetReport() const noexcept
    {
        return mReport;
    }

private:
    HumanRigReport mReport;
};

/// Computes and checks every level's inverse binds and joint bounds.
class BindingKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        BindingParameters parameters;
        BodySurface surface;
        Array<SkinTransfer> levels;
        SkeletonFrames frames;
        Array<LevelBinding> bindings;
        animation::Skeleton skeleton;
        if (inputs.GetSize() != BINDING_INPUTS || TryReadBindingParameters(stage.Parameters, parameters) == false ||
            TryReadSurfaceGeometry(inputs[BINDING_SURFACE_INPUT], surface) == false ||
            TryReadTransfer(inputs[BINDING_TRANSFER_INPUT], levels) == false ||
            TryReadFrames(inputs[BINDING_SKELETON_INPUT], frames) == false ||
            surface.Points.GetSize() != parameters.Neutral.GetSize())
        {
            return GenerationStatus::InvalidInput;
        }
        const AnimationStatus prepared =
            TryPrepareRigSkeleton(parameters.SkeletonId, parameters.Revision, frames, skeleton);
        if (prepared != AnimationStatus::Success)
        {
            return RejectPreparation(HumanRigIssue::InvalidSkeleton, prepared, mReport);
        }
        if (bindings.TryResize(levels.GetSize()) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        for (usize l = 0; l < levels.GetSize(); ++l)
        {
            // The body cook already checked the canonical mesh.
            if (l != FULL_LEVEL_INDEX && AreLevelFacesUpright(levels[l],
                                                              parameters.Neutral,
                                                              surface.Points,
                                                              parameters.MinimumAlignment,
                                                              mReport) == false)
            {
                return GenerationStatus::ConstraintFailed;
            }
            const GenerationStatus status =
                TryBindLevel(levels[l], surface, frames, skeleton, parameters.Tolerance, bindings[l], mReport);
            if (status != GenerationStatus::Success)
            {
                return status;
            }
        }
        outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
        WriteBindings(frames.Compatibility, bindings, outProduct);
        return FinishProduct(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override
    {
        SkeletonFrames frames;
        Array<LevelBinding> bindings;
        Fingerprint128 compatibility{};
        return HasParameters(stage, product) == true && inputs.GetSize() == BINDING_INPUTS &&
               TryReadFrames(inputs[BINDING_SKELETON_INPUT], frames) == true &&
               TryReadBindings(product, compatibility, bindings) == true && compatibility == frames.Compatibility;
    }

    /// Why the last execution failed.
    [[nodiscard]] LUDUS_INLINE const HumanRigReport& GetReport() const noexcept
    {
        return mReport;
    }

private:
    HumanRigReport mReport;
};

/// Binds every product to the rig revision, provenance and body definition.
class RigDefinitionKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
        for (const Input& input : inputs)
        {
            outProduct.WriteDigest(ComputeGenerationDigest(input));
        }
        return FinishProduct(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override
    {
        GenerationByteReader reader(product);
        if (reader.ReadDigest() != ComputeGenerationDigest(stage.Parameters))
        {
            return false;
        }
        for (const Input& input : inputs)
        {
            if (reader.ReadDigest() != ComputeGenerationDigest(input))
            {
                return false;
            }
        }
        return reader.IsAtEnd();
    }
};

struct RigKernels final
{
    BodyKernels Body;
    TransferKernel Transfer;
    SkeletonKernel Skeleton;
    BindingKernel Binding;
    RigDefinitionKernel Definition;
};

void WriteDefinition(const RigModel& model, GenerationByteWriter& outWriter) noexcept
{
    WriteText(model.Rig.View(), outWriter);
    outWriter.WriteUInt64(model.Revision);
    outWriter.WriteDigest(model.Provenance);
    for (const RigSocket& socket : model.Sockets)
    {
        WriteText(socket.Id.View(), outWriter);
        outWriter.WriteUInt64(socket.SocketId);
    }
    for (const RigLoop& loop : model.Loops)
    {
        WriteText(loop.Id.View(), outWriter);
        outWriter.WriteUInt32(loop.Joint);
        for (const uint32 vertex : loop.Vertices)
        {
            outWriter.WriteUInt32(vertex);
        }
    }
    const HumanRigTolerances& tolerances = model.Tolerances;
    for (const float64 value : {tolerances.BindReconstruction,
                                tolerances.ContactSlip,
                                tolerances.GroundGap,
                                tolerances.SocketDrift,
                                tolerances.MinimumLoopRatio,
                                tolerances.MaximumLoopRatio,
                                tolerances.LevelDistance})
    {
        WriteFloat(value, outWriter);
    }
}

void WriteBindingParameters(const RigModel& model, const BodyModel& body, GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt64(model.SkeletonId);
    outWriter.WriteUInt64(model.Revision);
    WriteFloat(model.Tolerances.BindReconstruction, outWriter);
    WriteFloat(body.Tolerances.MinimumNormalAlignment, outWriter);
    outWriter.WriteUInt32(static_cast<uint32>(body.Points.GetSize()));
    for (const Vector3d& point : body.Points)
    {
        WriteVector(point, outWriter);
    }
}

/// The identity of one stage in the plan and its cache key.
struct StageIdentity final
{
    uint32 Scope = 0;
    uint32 Stage = 0;
    uint32 Operator = 0;
};

bool TryFillStage(const StageIdentity& identity,
                  BorrowedView<const usize> inputs,
                  const GenerationByteWriter& parameters,
                  GenerationStageKernel& inoutKernel,
                  GenerationStage& outStage) noexcept
{
    outStage.Scope = identity.Scope;
    outStage.Stage = identity.Stage;
    outStage.Operator = identity.Operator;
    outStage.OperatorVersion = RIG_COOK_VERSION;
    outStage.Schema = RIG_COOK_VERSION;
    outStage.KernelOrNull = &inoutKernel;
    return parameters.HasFailed() == false && outStage.Parameters.TryAddRange(parameters.GetBytes()) == true &&
           outStage.Inputs.TryAddRange(inputs) == true;
}

bool TryPlanRig(const RigModel& model, const BodyModel& body, RigKernels& inoutKernels, RigPlan& inoutPlan) noexcept
{
    constexpr StaticArray<usize, 1> SKELETON_INPUTS = {{BODY_SURFACE_INDEX}};
    constexpr StaticArray<usize, BINDING_INPUTS> BINDING_SOURCES = {
        {BODY_SURFACE_INDEX, TRANSFER_INDEX, SKELETON_INDEX}};
    constexpr StaticArray<usize, DEFINITION_INPUTS> DEFINITION_SOURCES = {
        {BODY_DEFINITION_INDEX, TRANSFER_INDEX, SKELETON_INDEX, BINDING_INDEX}};
    GenerationByteWriter transfer;
    GenerationByteWriter skeleton;
    GenerationByteWriter binding;
    GenerationByteWriter definition;
    WriteTransferParameters(model, transfer);
    WriteSkeletonParameters(model, skeleton);
    WriteBindingParameters(model, body, binding);
    WriteDefinition(model, definition);
    return TryFillStage({ .Scope = TRANSFER_SCOPE, .Stage = TRANSFER_STAGE, .Operator = TRANSFER_OPERATOR },
                        {nullptr, 0},
                        transfer,
                        inoutKernels.Transfer,
                        inoutPlan[TRANSFER_INDEX]) == true &&
           TryFillStage({ .Scope = RIG_SCOPE, .Stage = SKELETON_STAGE, .Operator = SKELETON_OPERATOR },
                        {SKELETON_INPUTS.GetData(), SKELETON_INPUTS.GetSize()},
                        skeleton,
                        inoutKernels.Skeleton,
                        inoutPlan[SKELETON_INDEX]) == true &&
           TryFillStage({ .Scope = RIG_SCOPE, .Stage = BINDING_STAGE, .Operator = BINDING_OPERATOR },
                        {BINDING_SOURCES.GetData(), BINDING_SOURCES.GetSize()},
                        binding,
                        inoutKernels.Binding,
                        inoutPlan[BINDING_INDEX]) == true &&
           TryFillStage({ .Scope = RIG_SCOPE, .Stage = DEFINITION_STAGE, .Operator = DEFINITION_OPERATOR },
                        {DEFINITION_SOURCES.GetData(), DEFINITION_SOURCES.GetSize()},
                        definition,
                        inoutKernels.Definition,
                        inoutPlan[DEFINITION_INDEX]) == true;
}

float64 MeasureLegLength(const RigModel& model, const SkeletonFrames& frames) noexcept
{
    float64 sum = 0;
    for (usize i = 0; i < model.LegJoints.GetSize(); ++i)
    {
        if (i % LIMB_CHAIN_GUIDES != 0)
        {
            sum += Distance(frames.Frames[model.LegJoints[i - 1]].Origin, frames.Frames[model.LegJoints[i]].Origin);
        }
    }
    return sum * 0.5;
}

/// Move the decoded products of one level into the public record and prepare its binding.
GenerationStatus TryBuildLevel(SkinTransfer& inoutTransfer,
                               LevelBinding& inoutBinding,
                               Fingerprint128 compatibility,
                               const BodySurface& surface,
                               const animation::Skeleton& skeleton,
                               HumanSkinLevel& outLevel,
                               HumanRigReport& outReport) noexcept
{
    outReport.Subject = inoutTransfer.Id;
    if (inoutBinding.Palette.GetSize() != inoutTransfer.Palette.GetSize())
    {
        return GenerationStatus::ConstraintFailed;
    }
    const animation::SkinBindingPackage package =
    {
        .SkeletonCompatibility = compatibility,
        .Palette = {inoutBinding.Palette.GetData(), inoutBinding.Palette.GetSize()},
    };
    const AnimationStatus status = animation::TryPrepareSkinBinding(skeleton, package, {}, outLevel.Binding);
    if (status != AnimationStatus::Success)
    {
        return RejectPreparation(HumanRigIssue::InvalidBinding, status, outReport);
    }
    if (outLevel.Positions.TryResize(inoutTransfer.SourceVertices.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize v = 0; v < outLevel.Positions.GetSize(); ++v)
    {
        const uint32 source = inoutTransfer.SourceVertices[v];
        if (source >= surface.Points.GetSize())
        {
            return GenerationStatus::ConstraintFailed;
        }
        outLevel.Positions[v] = ToSingle(surface.Points[source]);
    }
    outLevel.Level = inoutTransfer.Id;
    outLevel.BindError = inoutBinding.BindError;
    outLevel.SourceVertices = foundation::Move(inoutTransfer.SourceVertices);
    outLevel.Indices = foundation::Move(inoutTransfer.Indices);
    outLevel.Vertices = foundation::Move(inoutTransfer.Vertices);
    outLevel.Bounds = foundation::Move(inoutBinding.Bounds);
    outReport.Subject = {};
    return GenerationStatus::Success;
}

GenerationStatus TryBuildNames(RigModel& inoutModel, const SkeletonFrames& frames, HumanRig& outRig) noexcept
{
    if (outRig.Joints.TryResize(inoutModel.Joints.GetSize()) == false ||
        outRig.Sockets.TryResize(inoutModel.Sockets.GetSize()) == false ||
        outRig.Loops.TryResize(inoutModel.Loops.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize i = 0; i < outRig.Joints.GetSize(); ++i)
    {
        outRig.Joints[i] = inoutModel.Joints[i].Id;
    }
    for (usize i = 0; i < outRig.Sockets.GetSize(); ++i)
    {
        const RigSocket& source = inoutModel.Sockets[i];
        HumanSocket& socket = outRig.Sockets[i];
        socket.Socket = source.Id;
        socket.SocketId = source.SocketId;
        socket.Joint = source.Joint;
        socket.Local.Translation = frames.Sockets[i].Offset;
        socket.Anchor = frames.Sockets[i].Anchor;
        socket.Vertices = source.Vertices;
        socket.VertexCount = source.VertexCount;
    }
    for (usize i = 0; i < outRig.Loops.GetSize(); ++i)
    {
        RigLoop& source = inoutModel.Loops[i];
        outRig.Loops[i].Loop = source.Id;
        outRig.Loops[i].Joint = source.Joint;
        outRig.Loops[i].Vertices = foundation::Move(source.Vertices);
    }
    return GenerationStatus::Success;
}

/// Decode the ready products and prepare the skeleton and every binding through Animation.
GenerationStatus TryBuildRig(const GenerationCandidate& candidate,
                             RigModel& inoutModel,
                             HumanRig& outRig,
                             HumanRigReport& outReport) noexcept
{
    BodySurface surface;
    Array<SkinTransfer> transfers;
    SkeletonFrames frames;
    Array<LevelBinding> bindings;
    Fingerprint128 compatibility{};
    if (TryReadSurfaceGeometry(candidate.Products[BODY_SURFACE_INDEX].Bytes, surface) == false ||
        TryReadTransfer(candidate.Products[TRANSFER_INDEX].Bytes, transfers) == false ||
        TryReadFrames(candidate.Products[SKELETON_INDEX].Bytes, frames) == false ||
        TryReadBindings(candidate.Products[BINDING_INDEX].Bytes, compatibility, bindings) == false ||
        transfers.GetSize() != bindings.GetSize() || transfers.GetSize() != inoutModel.Levels.GetSize() ||
        frames.Joints.GetSize() != inoutModel.Joints.GetSize() ||
        frames.Sockets.GetSize() != inoutModel.Sockets.GetSize())
    {
        return GenerationStatus::ConstraintFailed;
    }
    const AnimationStatus prepared =
        TryPrepareRigSkeleton(inoutModel.SkeletonId, inoutModel.Revision, frames, outRig.Skeleton);
    if (prepared != AnimationStatus::Success)
    {
        return RejectPreparation(HumanRigIssue::InvalidSkeleton, prepared, outReport);
    }
    GenerationStatus status = TryBuildNames(inoutModel, frames, outRig);
    if (status == GenerationStatus::Success && outRig.Levels.TryResize(transfers.GetSize()) == false)
    {
        status = GenerationStatus::OutOfMemory;
    }
    for (usize l = 0; l < transfers.GetSize() && status == GenerationStatus::Success; ++l)
    {
        status = TryBuildLevel(transfers[l],
                               bindings[l],
                               compatibility,
                               surface,
                               outRig.Skeleton,
                               outRig.Levels[l],
                               outReport);
    }
    outRig.Rig = inoutModel.Rig;
    outRig.Revision = inoutModel.Revision;
    outRig.Tolerances = inoutModel.Tolerances;
    outRig.LegLength = MeasureLegLength(inoutModel, frames);
    outRig.Weights = candidate.Products[TRANSFER_INDEX].Output;
    outRig.Frames = candidate.Products[SKELETON_INDEX].Output;
    outRig.Bindings = candidate.Products[BINDING_INDEX].Output;
    outRig.Definition = candidate.Products[DEFINITION_INDEX].Output;
    return status;
}

/// Explain a failed plan: a rejected surface has a body report, every rig kernel keeps its own.
void DiagnosePlan(const BodyRequest& body, const RigKernels& kernels, HumanRigReport& outReport) noexcept
{
    for (const HumanRigReport* report :
         {&kernels.Transfer.GetReport(), &kernels.Skeleton.GetReport(), &kernels.Binding.GetReport()})
    {
        if (report->Issue != HumanRigIssue::None)
        {
            outReport = *report;
            return;
        }
    }
    DiagnoseSurface(body.Model, body.Values, outReport.Body);
    if (outReport.Body.Issue != HumanBodyIssue::None)
    {
        outReport.Document = HumanRigDocument::Body;
        outReport.Issue = HumanRigIssue::RejectedBody;
    }
}

GenerationStatus RejectBody(GenerationStatus status, HumanRigReport& outReport) noexcept
{
    return RejectRig(HumanRigDocument::Body, HumanRigIssue::RejectedBody, status, outReport);
}
} // namespace

GenerationStatus TryCookHumanRig(const HumanRigInputs& inputs,
                                 GenerationCoordinator& inoutCoordinator,
                                 GenerationTrace& inoutTrace,
                                 HumanRig& outRig,
                                 HumanRigReport& outReport) noexcept
{
    outReport = {};
    BodyRequest body;
    GenerationStatus status = TryReadBodyRequest(inputs.Body, body, outReport.Body);
    if (status != GenerationStatus::Success)
    {
        return RejectBody(status, outReport);
    }
    RigModel model;
    status = TryReadRig(inputs.Rig, inputs.Skin, body.Family, body.Model, model, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }

    RigKernels kernels;
    RigPlan plan;
    if (TryPlanBody(body, kernels.Body, plan[BODY_SURFACE_INDEX], plan[BODY_DEFINITION_INDEX]) == false ||
        TryPlanRig(model, body.Model, kernels, plan) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    const BorrowedView<const GenerationStage> stages{plan.GetData(), RIG_PLAN_STAGES};
    GenerationCandidate candidate;
    status = inoutCoordinator.TryBeginCandidate(stages, candidate);
    if (status == GenerationStatus::Success)
    {
        status = inoutCoordinator.TryRequestAll(stages, inoutTrace, candidate);
    }
    if (status == GenerationStatus::ConstraintFailed || status == GenerationStatus::InvalidInput)
    {
        DiagnosePlan(body, kernels, outReport);
    }
    HumanRig rig;
    if (status == GenerationStatus::Success)
    {
        status = TryReadBodyResult(body, plan[BODY_SURFACE_INDEX], candidate, rig.Body, outReport.Body);
        if (status != GenerationStatus::Success)
        {
            (void)RejectBody(status, outReport);
        }
    }
    if (status == GenerationStatus::Success)
    {
        status = TryBuildRig(candidate, model, rig, outReport);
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
        outRig = foundation::Move(rig);
        outReport = {};
    }
    return status;
}

bool TrySkinHumanLevel(const HumanSkinLevel& level,
                       BorrowedView<const Affine3> palette,
                       BorrowedView<Vector3> outPositions) noexcept
{
    if (palette.GetSize() != level.Binding.GetPaletteSize() || outPositions.GetSize() != level.Positions.GetSize() ||
        level.Vertices.GetSize() != level.Positions.GetSize())
    {
        return false;
    }
    for (usize v = 0; v < level.Positions.GetSize(); ++v)
    {
        outPositions[v] = SkinPosition(level.Vertices[v], level.Positions[v], palette);
    }
    return true;
}
} // namespace ludus::content::procedural
