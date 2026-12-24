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

// clang-format off: it splits the names in spirv_asm. This file is included in a published module that is off too.

// Rounded binary32 operations that the compiler must not combine, reassociate or cancel. SPIR-V permits
// a driver to do so without NoContraction, and Mesa's NIR reduces (a + b) - a to b. Slang 2026.1.2
// drops `precise` from SPIR-V, so decorate the instruction directly. Metal compute libraries use safe
// math, and WGSL has no equivalent qualifier.
static float AddDoubleFloatParts(float first, float second)
{
    __target_switch
    {
        case spirv:
            return spirv_asm
            {
                %sum:$$float = OpFAdd $first $second;
                OpDecorate %sum NoContraction;
                OpCopyObject $$float result %sum
            };
        case hlsl:
            precise float sum = first + second;
            return sum;
        default:
            return first + second;
    }
}

static float SubtractDoubleFloatParts(float first, float second)
{
    __target_switch
    {
        case spirv:
            return spirv_asm
            {
                %difference:$$float = OpFSub $first $second;
                OpDecorate %difference NoContraction;
                OpCopyObject $$float result %difference
            };
        case hlsl:
            precise float difference = first - second;
            return difference;
        default:
            return first - second;
    }
}

static float MultiplyDoubleFloatParts(float first, float second)
{
    __target_switch
    {
        case spirv:
            return spirv_asm
            {
                %product:$$float = OpFMul $first $second;
                OpDecorate %product NoContraction;
                OpCopyObject $$float result %product
            };
        case hlsl:
            precise float product = first * second;
            return product;
        default:
            return first * second;
    }
}
