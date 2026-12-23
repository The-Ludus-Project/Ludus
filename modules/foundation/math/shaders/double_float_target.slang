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
