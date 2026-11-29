#pragma once

// LUSL L5d wave 2 parity of the default-graph pixel suites (render_graph_default_render_tests.cpp and
// render_graph_atmosphere_render_tests.cpp): their cases also draw with the default graph cooked from the Slang
// originals and require every frame's bytes to match the LUSL recipes'. Test-only.

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include "render_graph_gpu_fixture.h"

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer::testing
{
/// True when the cases also draw the Slang originals. A sanitizer checks the host code, which both packages share,
/// not the GPU bytes being compared, so sanitized builds draw the LUSL recipes only; unsanitized builds keep the
/// comparison on every backend. Under MSVC ASan the second drawing doubled the WARP cost of the deferred cases and
/// took the Windows runtime qualification past its 2700 s CTest budget (dispatch 46209353724).
#if defined(LUDUS_IS_SANITIZED_BUILD)
inline constexpr bool SHOULD_DRAW_SLANG_ORIGINALS = false;
#else
inline constexpr bool SHOULD_DRAW_SLANG_ORIGINALS = true;
#endif

/// 64-bit FNV-1a of one frame's pixels, which the parity cases compare between two programs.
inline foundation::uint64
ComputeFrameDigest(const foundation::StaticArray<foundation::uint8, PIXEL_BYTES>& pixels) noexcept
{
    constexpr foundation::uint64 FNV_OFFSET_BASIS = 14695981039346656037ULL;
    constexpr foundation::uint64 FNV_PRIME = 1099511628211ULL;
    foundation::uint64 digest = FNV_OFFSET_BASIS;
    for (const foundation::uint8 value : pixels)
    {
        digest = (digest ^ value) * FNV_PRIME;
    }
    return digest;
}

/// CountDifferingFrames's result for drawings with different frame counts, or none.
inline constexpr foundation::usize MISMATCHED_FRAME_COUNTS = ~foundation::usize{0};

/// Frames whose digests differ between two drawings of the same scenes, or MISMATCHED_FRAME_COUNTS.
inline foundation::usize CountDifferingFrames(const foundation::Array<foundation::uint64>& left,
                                              const foundation::Array<foundation::uint64>& right) noexcept
{
    if (left.GetSize() != right.GetSize() || left.GetSize() == 0)
    {
        return MISMATCHED_FRAME_COUNTS;
    }
    foundation::usize differing = 0;
    for (foundation::usize frame = 0; frame < left.GetSize(); ++frame)
    {
        differing += left[frame] != right[frame] ? 1 : 0;
    }
    return differing;
}

/// The frame digests of a case with sections, drawn with both programs. Catch2 runs such a case once per leaf section,
/// in the same order for each GENERATE value, so the LUSL program's runs record their frames and the Slang program's
/// runs compare the frames of the same run. A section's runs draw in one process, so the record is static.
struct SectionedParity final
{
    foundation::Array<foundation::Array<foundation::uint64>> LuslRuns;
    foundation::usize SlangRun = 0;
};

/// Records `frames` of a LUSL run in inoutParity, or compares a Slang run's frames with the LUSL run of the same index.
inline void
CheckSectionedParity(SectionedParity& inoutParity, bool isSlang, foundation::Array<foundation::uint64>&& frames)
{
    if (isSlang == false)
    {
        REQUIRE(inoutParity.LuslRuns.TryAdd(foundation::Move(frames)) == true);
        return;
    }
    const foundation::usize run = inoutParity.SlangRun++;
    REQUIRE(run < inoutParity.LuslRuns.GetSize());
    CHECK(CountDifferingFrames(inoutParity.LuslRuns[run], frames) == 0);
}
} // namespace ludus::graphics::renderer::testing
