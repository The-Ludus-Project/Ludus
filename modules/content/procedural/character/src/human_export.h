#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_appearance.h>
#include <ludus/content/procedural/character/human_hair.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::content::procedural
{
/// File names of an exported human. The glTF names every other file except the record.
inline constexpr std::string_view HUMAN_EXPORT_SCENE = "human.gltf";
inline constexpr std::string_view HUMAN_EXPORT_BUFFER = "human.bin";
inline constexpr std::string_view HUMAN_EXPORT_RECORD = "appearance.json";
inline constexpr std::string_view HUMAN_EXPORT_LICENSE = "LICENSE.txt";

/// The strand texture of an export with hair.
inline constexpr std::string_view HUMAN_EXPORT_STRANDS = "hair-strands.png";

/// Accepted hair with the meshes to export: the accepted fit or a pose of it.
struct HumanExportHair final
{
    HumanHair Hair;
    foundation::StaticArray<HumanHairMesh, HUMAN_HAIR_REGION_COUNT> Meshes{};
    HumanHairTexture Strands;
};

/// One exported mesh with its own node and material.
struct HumanExportPart final
{
    std::string_view Name;
    /// Borrowed from the caller's slot or hair meshes; never null.
    const HumanSlotMesh* Mesh;
    /// A hair region, or HUMAN_HAIR_REGION_COUNT for one of the five face slots.
    usize HairRegion = HUMAN_HAIR_REGION_COUNT;
};
using HumanExportParts = foundation::Array<HumanExportPart>;

/// @brief List the five face slots, then every hair region that is not excluded.
/// @param meshes Slot meshes in HumanSlot order; they must outlive outParts.
/// @param hairOrNull Hair to export, which must outlive outParts, or null for none.
/// @return False when an allocation fails.
[[nodiscard]] bool TryListHumanParts(const foundation::StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& meshes,
                                     const HumanExportHair* hairOrNull,
                                     HumanExportParts& outParts) noexcept;

/// Texture file names in HumanTexture order.
[[nodiscard]] std::string_view GetHumanTextureFile(HumanTexture texture) noexcept;

/// @brief Pack the part meshes into one glTF buffer: positions, normals, texture coordinates and indices per part.
/// @return False when an allocation fails; outBuffer is then unchanged.
[[nodiscard]] bool TryPackHumanBuffer(const HumanExportParts& parts, Bytes& outBuffer) noexcept;

/// @brief Encode a texture as an opaque RGBA8 PNG.
/// @return False when an allocation fails or the image is empty; outPng is then unchanged.
[[nodiscard]] bool TryEncodeHumanTexture(const HumanTextureImage& image, Bytes& outPng) noexcept;

/// @brief Encode the strand texture as an RGBA8 PNG with coverage in alpha.
/// @return False when an allocation fails or the image is empty; outPng is then unchanged.
[[nodiscard]] bool TryEncodeHumanStrands(const HumanHairTexture& image, Bytes& outPng) noexcept;

/// @brief Describe the packed buffer, one named material per part, the fixed lights and the portrait camera as glTF.
///
/// Hair materials are two-sided and alpha tested, with the dye as the base colour factor of the strand texture.
/// @return False when the text exceeds its budget or an allocation fails; outScene is then unchanged.
[[nodiscard]] bool TryWriteHumanScene(const HumanAppearance& appearance,
                                      const HumanExportHair* hairOrNull,
                                      const HumanExportParts& parts,
                                      Bytes& outScene) noexcept;

/// @brief Record every resolved choice, factor, digest and measurement as JSON.
///
/// With hair, a `hair` member adds the styles, fit revisions, locks, exclusions, limits and measured fits.
/// @return False when the text exceeds its budget or an allocation fails; outRecord is then unchanged.
[[nodiscard]] bool
TryWriteHumanRecord(const HumanAppearance& appearance, const HumanExportHair* hairOrNull, Bytes& outRecord) noexcept;
} // namespace ludus::content::procedural
