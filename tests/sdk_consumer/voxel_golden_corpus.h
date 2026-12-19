#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/hash/hash.hpp>

#include <string_view>

// Golden voxel corpus shared by ludus_content_voxel_tests, tools/web-voxel-probe and the installed SDK
// consumer, so native, browser and SDK builds check one digest. Exception-free; Catch2 stays in the tests.
// See docs/modules/content/voxel.md#determinism-evidence.
namespace ludus::content::voxel::testing
{
/// Digest of the corpus's cooked bytes and oracle ray hits, recorded from the native reference build. A change
/// to the cooked layout, the ray conventions or the corpus changes it; update it only with an explained change.
inline constexpr foundation::Fingerprint128 EXPECTED_VOXEL_GOLDEN_DIGEST
{
    .Low = 0x86a59f87b6f61a81ULL,
    .High = 0x34a504192353c3a7ULL,
};

/// Hand-written voxel source of the corpus: a 20 x 18 x 17 grid with a uniform chunk, shared and uniform blocks
/// in a mixed chunk, boundary blocks and single cells.
[[nodiscard]] std::string_view GetVoxelGoldenSource() noexcept;

/// Write the same scene as a MagicaVoxel version 200 file, authored in MagicaVoxel's Z-up coordinates, with
/// scene-graph, layer and material chunks the importer skips.
/// @param outBytes Receives the file.
[[nodiscard]] bool TryBuildVoxelGoldenMagicaVoxel(foundation::Array<foundation::uint8>& outBytes) noexcept;

/// Cell size of the corpus in micrometres (0.25 m).
inline constexpr foundation::uint32 GOLDEN_CELL_SIZE_MICROMETRES = 250000;

/// Parse the source and import the `.vox` file, require identical cooked bytes on two runs and an exact decode,
/// cast the corpus rays, and write the digest of the cooked bytes and ray hits.
[[nodiscard]] bool TryComputeVoxelGoldenDigest(foundation::Fingerprint128& outDigest) noexcept;

/// Whether every route agrees and the digest equals EXPECTED_VOXEL_GOLDEN_DIGEST.
[[nodiscard]] bool RunVoxelGoldenCorpus() noexcept;
} // namespace ludus::content::voxel::testing
