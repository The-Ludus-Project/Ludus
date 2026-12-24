#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_appearance.h>

#include <string_view>

namespace ludus::content::procedural
{
/// File names of an exported human. The glTF names every other file except the record.
inline constexpr std::string_view HUMAN_EXPORT_SCENE = "human.gltf";
inline constexpr std::string_view HUMAN_EXPORT_BUFFER = "human.bin";
inline constexpr std::string_view HUMAN_EXPORT_RECORD = "appearance.json";
inline constexpr std::string_view HUMAN_EXPORT_LICENSE = "LICENSE.txt";

/// Texture file names in HumanTexture order.
[[nodiscard]] std::string_view GetHumanTextureFile(HumanTexture texture) noexcept;

/// @brief Pack the slot meshes into one glTF buffer: positions, normals, texture coordinates and indices per slot.
/// @return False when an allocation fails; outBuffer is then unchanged.
[[nodiscard]] bool TryPackHumanBuffer(const foundation::StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& meshes,
                                      Bytes& outBuffer) noexcept;

/// @brief Encode a texture as an opaque RGBA8 PNG.
/// @return False when an allocation fails or the image is empty; outPng is then unchanged.
[[nodiscard]] bool TryEncodeHumanTexture(const HumanTextureImage& image, Bytes& outPng) noexcept;

/// @brief Describe the packed buffer, one named material per slot, the fixed lights and the portrait camera as glTF.
/// @return False when the text exceeds its budget or an allocation fails; outScene is then unchanged.
[[nodiscard]] bool TryWriteHumanScene(const HumanAppearance& appearance,
                                      const foundation::StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& meshes,
                                      Bytes& outScene) noexcept;

/// @brief Record every resolved choice, factor, digest and measurement as JSON.
/// @return False when the text exceeds its budget or an allocation fails; outRecord is then unchanged.
[[nodiscard]] bool TryWriteHumanRecord(const HumanAppearance& appearance, Bytes& outRecord) noexcept;
} // namespace ludus::content::procedural
