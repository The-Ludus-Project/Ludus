#pragma once

#include "fixture.hpp"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::graphics::rhi::mobile::qualification
{
// Thanks to Donaldson, Evrard, Lascu and Thomson, “Automated Testing of
// Graphics Shader Compilers” (OOPSLA 2017, §3, https://doi.org/10.1145/3133917).
// Reuse the renderer's equivalent callbacks and check both against a host oracle.
#include "driver.inc"
constexpr usize WORDS = static_cast<usize>(SIDE) * SIDE;
constexpr usize BYTES = WORDS * sizeof(uint32);
constexpr foundation::float32 TINT_GREEN = 1.5F;
constexpr foundation::float32 MATERIAL[] = {0.5F, TINT_GREEN, 2, 0.5F};
static_assert(sizeof(MATERIAL) <= BYTES);
static_assert(sizeof(REFERENCE) == BYTES && sizeof(INTEGERS) == BYTES);
using Result = foundation::core::StaticArray<uint32, WORDS>;

inline void
Compare(ReportGraphics report, const char* label, const Result& actual, const uint32 (&expected)[WORDS]) noexcept
{
    uint32 differences = 0;
    for (usize index = 0; index < WORDS; ++index)
    {
        if (actual[index] != expected[index])
        {
            ++differences;
        }
    }
    report({differences == 0 ? "driver-match" : "driver-mismatch", 0, 0, label, BYTES, differences});
    if (differences != 0)
    {
        // Preserve the entire tiny image in row-major order, including matching pixels.
        for (usize index = 0; index < WORDS; ++index)
        {
            report({"driver-word", 0, 0, label, index, actual[index], expected[index]});
        }
    }
}
} // namespace ludus::graphics::rhi::mobile::qualification
