#pragma once

#include "device_package.h"
#include "device_renderer.h"

#include <string_view>

namespace ludus::device_player
{
/// Pixels of a saved frame: RGBA8, sRGB-coded, tightly packed from the top row down.
inline constexpr std::string_view FRAME_PIXELS_FILE = "ludus-demo-frame.rgba";
/// Its description: the package and graph identities and the size. scripts/python/device_frame_compare.py reads both.
inline constexpr std::string_view FRAME_DESCRIPTION_FILE = "ludus-demo-frame.json";
inline constexpr foundation::uint64 FRAME_VERSION = 1;

/// Save a frame of an admitted package into an existing native directory, replacing an earlier one. The device
/// apps and the desktop reference tool share it, so their files compare byte for byte in layout.
/// @return False when a file could not be written; a partial frame may remain without its description.
[[nodiscard]] bool
WriteDeviceFrame(std::string_view directory, const DevicePackage& package, const DeviceFrame& frame) noexcept;
} // namespace ludus::device_player
