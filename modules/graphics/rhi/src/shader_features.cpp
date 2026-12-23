#include "internal/shader_features.h"
#include "internal/dxil_container.h"
#include "internal/resources.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/logging/category.hpp>
#include <ludus/foundation/logging/log_format.hpp>

namespace ludus::graphics::rhi::internal
{
namespace
{
using namespace foundation;
constexpr logging::LogCategory LOG_RHI{"RHI"};

// Thanks to Khronos, SPIR-V Specification, Logical Layout of a Module and OpCapability
// https://registry.khronos.org/SPIR-V/specs/unified1/SPIRV.html
// Capabilities form the first section. Never search arbitrary operands or literal strings for the tag.
bool ReadSpirvFloat64Requirement(BorrowedView<const uint32> words, bool& outIsRequired) noexcept
{
    constexpr uint32 OPCODE_MASK = 0xffff;
    constexpr uint32 OP_CAPABILITY = 17;
    constexpr uint32 WORD_COUNT_SHIFT = 16;
    constexpr uint32 CAPABILITY_WORDS = 2;
    constexpr uint32 FLOAT64_CAPABILITY = 10;
    if (words.IsValid() == false || words.GetSize() < SPIRV_HEADER_WORDS || words[0] != SPIRV_MAGIC)
    {
        return false;
    }
    bool isRequired = false;
    for (usize offset = SPIRV_HEADER_WORDS; offset < words.GetSize(); offset += CAPABILITY_WORDS)
    {
        if ((words[offset] & OPCODE_MASK) != OP_CAPABILITY)
        {
            break;
        }
        if ((words[offset] >> WORD_COUNT_SHIFT) != CAPABILITY_WORDS || words.GetSize() - offset < CAPABILITY_WORDS)
        {
            return false;
        }
        if (words[offset + 1] == FLOAT64_CAPABILITY)
        {
            isRequired = true;
        }
    }
    outIsRequired = isRequired;
    return true;
}
} // namespace

void ReportShaderFloat64Unavailable() noexcept
{
    LUDUS_LOG_ERROR(LOG_RHI,
                    "Native float64 shaders require Vulkan shaderFloat64 or Direct3D 12 shader model 6.0 with "
                    "DoublePrecisionFloatShaderOps. Select a supporting adapter or explicitly rebuild the shader "
                    "using float32 and Complex32.");
}

RasterStatus CheckShaderFeatures(const ShaderDescription& shader, const StartupInfo& startup) noexcept
{
    bool isRequired = false;
    if ((startup.SelectedBackend == Backend::Vulkan &&
         ReadSpirvFloat64Requirement(shader.Spirv, isRequired) == false) ||
        (startup.SelectedBackend == Backend::Direct3D12 &&
         ReadDxilFloat64Requirement(shader.Dxil, isRequired) == false))
    {
        return RasterStatus::InvalidDescription;
    }
    if (isRequired == true && startup.Capabilities.HasShaderFloat64 == false)
    {
        ReportShaderFloat64Unavailable();
        return RasterStatus::Unsupported;
    }
    return RasterStatus::Ready;
}
} // namespace ludus::graphics::rhi::internal
