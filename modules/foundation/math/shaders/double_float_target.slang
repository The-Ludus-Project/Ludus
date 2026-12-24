#pragma once

// Only native Metal guarantees a fused result. SPIR-V translated to Metal still uses the split product.
static bool HasDoubleFloatFusedProduct()
{
    __target_switch
    {
        case metal:
            return true;
        default:
            return false;
    }
}

// A compiler may simplify (a + b) - a to b, which makes every rounding error 0; Mesa does for SPIR-V without
// NoContraction. Slang 2026.1.2 ignores precise for SPIR-V, so decorate the instruction. It also copies precise into
// Metal and WGSL, where the word is invalid. Metal compute uses safe math, and WGSL keeps the operations as written.
// clang-format off: it breaks the operand and result names in SPIR-V assembly.

// Rounded sum that compilers must evaluate as written.
static float ComputeDoubleFloatRoundedSum(float first, float second)
{
    __target_switch
    {
        case spirv:
            return spirv_asm
            {
                %exact:$$float = OpFAdd $first $second;
                OpDecorate %exact NoContraction;
                result:$$float = OpCopyObject %exact
            };
        case hlsl:
            precise float exact = first + second;
            return exact;
        default:
            return first + second;
    }
}

// Rounded product that compilers must evaluate as written.
static float ComputeDoubleFloatRoundedProduct(float first, float second)
{
    __target_switch
    {
        case spirv:
            return spirv_asm
            {
                %exact:$$float = OpFMul $first $second;
                OpDecorate %exact NoContraction;
                result:$$float = OpCopyObject %exact
            };
        case hlsl:
            precise float exact = first * second;
            return exact;
        default:
            return first * second;
    }
}
