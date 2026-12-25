#pragma once

#include "human_mesh.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/core/generation_executor.h>

// Stage helpers shared by the H3 appearance and H4 hair cooks.

namespace ludus::content::procedural::human
{
/// Borrow an array's bytes.
LUDUS_INLINE Input View(const foundation::Array<uint8>& bytes) noexcept
{
    return {bytes.GetData(), bytes.GetSize()};
}

/// The status of a finished encoding.
LUDUS_INLINE GenerationStatus GetWriterStatus(const GenerationByteWriter& writer) noexcept
{
    return writer.HasFailed() == true ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}

/// Append encoded parameters to a stage; false on allocation failure.
LUDUS_INLINE bool TrySetParameters(const GenerationByteWriter& writer, GenerationStage& inoutStage) noexcept
{
    return writer.HasFailed() == false && inoutStage.Parameters.TryAddRange(writer.GetBytes()) == true;
}

/// Binds every input product to the stage's parameters: the parameter digest, then one digest per input.
class BindingKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        outProduct.WriteDigest(ComputeGenerationDigest(View(stage.Parameters)));
        for (usize i = 0; i < inputs.GetSize(); ++i)
        {
            outProduct.WriteDigest(ComputeGenerationDigest(inputs[i]));
        }
        return GetWriterStatus(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override
    {
        GenerationByteReader reader(product);
        bool isValid = reader.ReadDigest() == ComputeGenerationDigest(View(stage.Parameters));
        for (usize i = 0; i < inputs.GetSize(); ++i)
        {
            isValid = reader.ReadDigest() == ComputeGenerationDigest(inputs[i]) && isValid == true;
        }
        return isValid == true && reader.IsAtEnd() == true;
    }
};
} // namespace ludus::content::procedural::human
