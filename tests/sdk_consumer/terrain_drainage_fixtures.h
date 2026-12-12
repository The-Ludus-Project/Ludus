#pragma once

#include "terrain_readback_corpus.h"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::terrain::testing
{
/// The original drainage goldens use one-metre samples and 16-cell coarse pages.
inline constexpr uint32 DRAINAGE_PAGE_CELLS = 16;
inline constexpr float32 DRAINAGE_QUANTUM_METRES = 1.0F / 64.0F;
inline constexpr uint32 BASIN_COARSE_PAGES = 3;
inline constexpr float64 DIVIDE_ROW = 34;
inline constexpr float64 DIVIDE_SILL_X = 24;
inline constexpr uint32 OUTLET_COLUMN = 24;
inline constexpr uint32 OUTLET_ROW = 0;
inline constexpr uint32 CONFLUENCE_COLUMN = 24;
inline constexpr uint32 CONFLUENCE_ROW = 18;
inline constexpr uint32 TRIBUTARY_A_HEAD_COLUMN = 6;
inline constexpr uint32 TRIBUTARY_B_HEAD_COLUMN = 42;
inline constexpr uint32 TRIBUTARY_HEAD_ROW = 42;
inline constexpr uint32 DAM_FIRST_COLUMN = 20;
inline constexpr uint32 DAM_LAST_COLUMN = 47;
inline constexpr uint32 DAM_FIRST_ROW = 28;
inline constexpr uint32 DAM_LAST_ROW = 32;
inline constexpr uint32 SADDLE_COARSE_PAGES_X = 3;
inline constexpr uint32 SADDLE_COARSE_PAGES_Z = 2;
inline constexpr uint32 RIDGE_COLUMN = 16;
inline constexpr uint32 LAKE_CENTRE_COLUMN = 8;
inline constexpr uint32 LAKE_CENTRE_ROW = 16;
inline constexpr uint32 FIRST_PASS_ROW = 10;
inline constexpr uint32 SECOND_PASS_ROW = 22;
inline constexpr usize SADDLE_CASE_COUNT = 4;

/// Two pass heights and the routing they produce through the decoded pages.
struct SaddleCase final
{
    const char* Name = "";
    float32 FirstPassMetres = 0;
    float32 SecondPassMetres = 0;
    /// Whether both passes quantize to one code.
    bool IsTieExpected = false;
    /// Whether the decoded lake drains through a different pass than the source lake.
    bool ShouldOutletChange = false;
    /// Without an outlet change, the samples the decoded routing moves from the other outlet to the expected one.
    int64 ExpectedOutletGain = 0;
};

/// Pass height pairs on either side of one quantum, including both possible tie outcomes.
[[nodiscard]] const foundation::StaticArray<SaddleCase, SADDLE_CASE_COUNT>& GetSaddleCases() noexcept;

[[nodiscard]] bool TryBuildBasinField(TerrainReadbackField& outField) noexcept;
[[nodiscard]] bool TryBuildSaddleField(const SaddleCase& saddle, TerrainReadbackField& outField) noexcept;

/// Raise the dam above the divide's sill without lowering existing heights. The field is the basin fixture.
void StampBasinDam(TerrainReadbackField& inoutField) noexcept;

/// Edit region in a layout whose first page is at (0, 0).
inline constexpr TerrainSampleRegion BASIN_DAM_REGION{{DAM_FIRST_COLUMN, DAM_FIRST_ROW},
                                                      {DAM_LAST_COLUMN, DAM_LAST_ROW}};
} // namespace ludus::content::terrain::testing
