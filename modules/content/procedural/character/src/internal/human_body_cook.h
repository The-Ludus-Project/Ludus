#pragma once

#include "human_body_model.h"

// Private H1 cook pieces reused by plans that build on a shaped body, such as the H5 rig: read a request, plan the
// surface and definition stages, then read the accepted body back. TryCookHumanBody runs the same steps.
// Contract: docs/architecture/human-character-generation.md#h1-body-shape.

namespace ludus::content::procedural::human
{
/// Scope of the two body stages.
inline constexpr uint32 BODY_SCOPE = 1;
/// Positions of the body stages in a plan, which starts with them.
inline constexpr usize BODY_SURFACE_INDEX = 0;
inline constexpr usize BODY_DEFINITION_INDEX = 1;
inline constexpr usize BODY_PLAN_STAGES = 2;

/// @brief Validated documents of one body cook and the controls its recipe resolves to.
///
/// Family's text views borrow its own parameters; keep the request in place while it is used.
struct BodyRequest final
{
    FamilyModel Family;
    BodyModel Model;
    BodyRecipe Recipe;
    ControlValues Values{};
};

/// Evaluates, checks and measures the shaped body from the canonical model in the stage parameters.
class BodySurfaceKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override;
    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override;
};

/// Binds the accepted surface to the family material and provenance. A material edit reruns only this stage.
class BodyDefinitionKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override;
    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override;
};

/// The kernels of the two body stages; they must outlive every request using the plan.
struct BodyKernels final
{
    BodySurfaceKernel Surface;
    BodyDefinitionKernel Definition;
};

/// Validate every body document and resolve the recipe's controls. Fills outReport on a domain failure.
GenerationStatus
TryReadBodyRequest(const HumanBodyInputs& inputs, BodyRequest& outRequest, HumanBodyReport& outReport) noexcept;
/// Fill the surface and definition stages; false on allocation failure.
bool TryPlanBody(const BodyRequest& request,
                 BodyKernels& inoutKernels,
                 GenerationStage& outSurface,
                 GenerationStage& outDefinition) noexcept;
/// Explain a surface the kernel rejected, with a repair where one exists.
void DiagnoseSurface(const BodyModel& model, const ControlValues& values, HumanBodyReport& outReport) noexcept;
/// Read the accepted body from a ready candidate and verify its measurement requests.
GenerationStatus TryReadBodyResult(const BodyRequest& request,
                                   const GenerationStage& surface,
                                   const GenerationCandidate& candidate,
                                   HumanBody& outBody,
                                   HumanBodyReport& outReport) noexcept;
/// Read the shaped points and guides of a surface product the coordinator already validated.
bool TryReadSurfaceGeometry(Input product, BodySurface& outSurface) noexcept;
} // namespace ludus::content::procedural::human
