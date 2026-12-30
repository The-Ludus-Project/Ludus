#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_hair.h>
#include <ludus/content/procedural/core/generation_executor.h>

namespace ludus::content::procedural
{
/// A style a hair library offers for one region.
struct HumanHairStyle final
{
    /// The style as a recipe names it.
    ResourceId Id;
    /// The only region the style can fill.
    HumanHairRegion Region = HumanHairRegion::Scalp;
    /// The part's current revision, which a new choice stores as its `fitRevision`.
    uint64 Revision = 0;
};

/// A dye a hair library offers. Every dye suits every style.
struct HumanHairDye final
{
    /// The dye as a recipe names it.
    ResourceId Id;
    /// Linear Rec.709 colour that multiplies the strand texture.
    foundation::math::Vector3d BaseColor;
    /// Perceptual roughness of the dyed strands.
    foundation::float64 Roughness = 0;
};

/// @brief Everything a person can choose from one hair library, in the library's authored order.
///
/// The order is the one repairs follow, so the first entry of a list is its default.
struct HumanHairCatalogue final
{
    /// The library.
    ResourceId Library;
    /// The library's revision.
    uint64 Revision = 0;
    /// Hairlines; never empty.
    foundation::Array<ResourceId> Hairlines;
    /// Styles of every region.
    foundation::Array<HumanHairStyle> Styles;
    /// Dyes; never empty.
    foundation::Array<HumanHairDye> Dyes;
};

/// @brief List the hairlines, styles and dyes of a hair library without reading its parts or maps.
/// @param library `hair.json`, at most MAX_HUMAN_HAIR_BYTES.
/// @param outCatalogue Replaced on Success; unchanged on failure.
/// @param outReport Reset on Success; otherwise receives the failure explanation.
/// @return Success; InvalidInput with outReport set; CapacityExceeded; or OutOfMemory.
[[nodiscard]] GenerationStatus TryReadHumanHairCatalogue(foundation::BorrowedView<const uint8> library,
                                                         HumanHairCatalogue& outCatalogue,
                                                         HumanHairReport& outReport) noexcept;

/// @brief Check a hair recipe against its library without cooking anything.
///
/// Runs the checks TryCookHumanHair runs before it fits a card: known hairline, styles and dyes, current fit
/// revisions, hairline coverage and conflicts between regions. An editor calls it to explain a choice, and offer
/// HumanHairReport's repair, before applying the choice. The files a style needs and its fit on a particular face are
/// checked only by the cook.
/// @param library `hair.json`, at most MAX_HUMAN_HAIR_BYTES.
/// @param recipe The hair recipe, at most MAX_HUMAN_HAIR_RECIPE_BYTES.
/// @param outReport Reset on Success; otherwise the report TryCookHumanHair would give.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input; or
///         OutOfMemory.
[[nodiscard]] GenerationStatus TryCheckHumanHairRecipe(foundation::BorrowedView<const uint8> library,
                                                       foundation::BorrowedView<const uint8> recipe,
                                                       HumanHairReport& outReport) noexcept;
} // namespace ludus::content::procedural
