#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

namespace ludus::content::procedural
{
/// EG3 surface contributions in sample order. Pass the three planes to the terrain palette builder
/// in woodland, scree, exposed rock order. The separate physical IDs of the terrain are never edited.
struct BiomeDressing final
{
    foundation::Array<float32> Ground;  ///< Three consecutive planes, each in [0,1], summing to one per sample.
    foundation::Array<uint16> Woodland; ///< Foliage mask for trees and understory, in FOLIAGE_FIELD_UNITS_ONE.
    foundation::Array<uint16> Scree;    ///< Foliage mask for stones at the foot of a slope, in the same units.
    foundation::Array<uint16> Rock;     ///< Foliage mask for outcrop meshes, in the same units.
};

/// Number of visual terrain rules consumed by the highland preset.
inline constexpr usize BIOME_DRESSING_PLANES = 3;

/// A failed composition leaves the previous dressing intact.
enum class BiomeDressingStatus : uint8
{
    Success,               ///< All planes and masks are complete.
    InvalidTerrain,        ///< Check the grid and supply one finite final elevation per sample.
    MissingMask,           ///< Supply a complete exclusion field, including explicit zeros on open ground.
    InvalidClassification, ///< Reclassify the entire source with a valid rock biome and no coverage gaps.
    AllocationFailed,      ///< Reduce the region or release temporary storage.
};

/// Project a full EG2 classification onto a woodland and cliff palette. A fraction of the lower
/// ground beneath an uphill rock sample becomes scree. Works in grid coordinates across tile edges.
/// @param terrainSource Final heights used for classification, in metres.
/// @param classification Classification of the same terrain revision and extent.
/// @param rockBiome Index in classification.GetBiomes() for exposed rock. Other biomes contribute woodland.
/// @param exclusions One byte per sample, nonzero for protected routes, footprints or banks. Mark all
/// corners of protected cells including the desired clearance. This changes placement only.
/// @param outDressing Replaced together on success. Borrowed inputs must stay alive for this synchronous call.
[[nodiscard]] BiomeDressingStatus TryComposeBiomeDressing(const EnvironmentTerrainSource& terrainSource,
                                                          const BiomeClassification& classification,
                                                          usize rockBiome,
                                                          foundation::BorrowedView<const uint8> exclusions,
                                                          BiomeDressing& outDressing) noexcept;

/// Classify a fictional woodland and escarpment from slope, then call TryComposeBiomeDressing.
/// Inputs are borrowed for this call. A nonzero source revision and a complete exclusion mask are required.
/// @return Success replaces outDressing, failure preserves it. No imagery, climate or runtime ticks are read.
[[nodiscard]] BiomeDressingStatus TryBuildHighlandDressing(const EnvironmentTerrainSource& terrainSource,
                                                           foundation::BorrowedView<const uint8> exclusions,
                                                           BiomeDressing& outDressing) noexcept;
} // namespace ludus::content::procedural
