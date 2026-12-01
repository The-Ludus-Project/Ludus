#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>

namespace ludus::runtime::sequence_capture::detail
{
/// Bytes of one encoded RGBA8 PNG: signature, IHDR, one IDAT holding a zlib stream of
/// stored (uncompressed) deflate blocks, and IEND.
/// @return false for a zero extent or a size that is not representable.
[[nodiscard]] bool
TryGetPngBytes(foundation::uint32 width, foundation::uint32 height, foundation::usize& outBytes) noexcept;

/// Encode RGBA8 rows into a PNG with filter type None on every row.
/// @param pixels Top-to-bottom rows of width RGBA8 pixels, each rowPitch bytes apart.
/// @param rowPitch Bytes between rows, at least width * 4.
/// @param output Exactly TryGetPngBytes(width, height) bytes; untouched on failure.
/// @return false when an extent, pitch or view size disagrees.
[[nodiscard]] bool TryEncodePng(foundation::BorrowedView<const foundation::uint8> pixels,
                                foundation::usize rowPitch,
                                foundation::uint32 width,
                                foundation::uint32 height,
                                foundation::BorrowedView<foundation::uint8> output) noexcept;

/// CRC-32 (ISO 3309, as PNG chunks use) of bytes, continuing from crc (start with zero).
[[nodiscard]] foundation::uint32 UpdateCrc32(foundation::uint32 crc,
                                             foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
} // namespace ludus::runtime::sequence_capture::detail
