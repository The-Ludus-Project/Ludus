#pragma once

#include "image_reader.h"

namespace ludus::content::scene_cook::importers
{
/// Meaning of the stored channels when reducing an imported texture.
enum class ImageReductionProfile : uint8
{
    SrgbColor,       ///< Decode RGB before filtering independently of alpha.
    SrgbMaskedColor, ///< Weight linear RGB by coverage and return straight colour with mean coverage.
    LinearData,      ///< Independently filter linear scalar channels.
    TangentNormal,   ///< Reconstruct and average RG normals; BA remain linear scalar multipliers.
};

/// Reduce mip zero by a two-by-two box, clamping one-texel dimensions.
/// The destination extent is floor(source/2), with a minimum of one texel.
/// @return False for invalid storage or allocation failure, preserving inoutImage.
[[nodiscard]] bool TryHalveImage(DecodedImage& inoutImage, ImageReductionProfile profile) noexcept;

/// Copies of an image laid side by side along one axis.
struct ImageAxisCopies final
{
    uint32 Count = 1;        ///< Positive number of copies.
    bool IsMirrored = false; ///< Reflect every second copy, starting with the second.
};
/// Lay copies of an image in a grid, without changing any texel value.
/// @param columns Copies along x.
/// @param rows Copies along y.
/// @return False for invalid storage, a zero count, an extent overflow or allocation failure, preserving inoutImage.
[[nodiscard]] bool
TryRepeatImage(DecodedImage& inoutImage, const ImageAxisCopies& columns, const ImageAxisCopies& rows) noexcept;
} // namespace ludus::content::scene_cook::importers
