#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::runtime::behavior::detail
{
using namespace foundation;

/// SHA-256 digests: raw bytes and lowercase hexadecimal characters.
inline constexpr usize DIGEST_BYTES = 32;
inline constexpr usize DIGEST_HEX_CHARACTERS = 64;
/// LUDS4PK package header, written by behavior_cook.py: magic, version, total size, Luau profile digest, contract
/// digest, cook key, program count and the byte size of the reference table that follows the programs.
inline constexpr uint8 PACKAGE_MAGIC[] = {'L', 'U', 'D', 'S', '4', 'P', 'K', 0};
inline constexpr uint32 PACKAGE_VERSION = 1;
inline constexpr usize PACKAGE_VERSION_OFFSET = sizeof(PACKAGE_MAGIC);
inline constexpr usize PACKAGE_TOTAL_OFFSET = PACKAGE_VERSION_OFFSET + sizeof(uint32);
inline constexpr usize PACKAGE_PROFILE_OFFSET = PACKAGE_TOTAL_OFFSET + sizeof(uint32);
inline constexpr usize PACKAGE_CONTRACT_OFFSET = PACKAGE_PROFILE_OFFSET + DIGEST_BYTES;
inline constexpr usize PACKAGE_KEY_OFFSET = PACKAGE_CONTRACT_OFFSET + DIGEST_BYTES;
inline constexpr usize PACKAGE_PROGRAM_COUNT_OFFSET = PACKAGE_KEY_OFFSET + DIGEST_BYTES;
inline constexpr usize PACKAGE_REFERENCE_BYTES_OFFSET = PACKAGE_PROGRAM_COUNT_OFFSET + sizeof(uint32);
inline constexpr usize PACKAGE_HEADER_BYTES = PACKAGE_REFERENCE_BYTES_OFFSET + sizeof(uint32);
/// Largest accepted package.
inline constexpr usize MAX_PACKAGE_BYTES = usize{2} * 1024 * 1024;
} // namespace ludus::runtime::behavior::detail
