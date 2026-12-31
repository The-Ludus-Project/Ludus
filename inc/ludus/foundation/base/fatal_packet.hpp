#pragma once

#include <ludus/foundation/base/types.h>

/// @file
/// @brief Out-of-process reader contract for the terminal fatal-assertion packet.
///
/// A crash collector reads the packet from a frozen copy of the failed process: a minidump, a core file or an
/// external handler that suspended the process. It never reads the live packet while the process runs, and the
/// failing thread never calls into the collector. See docs/architecture/assertions.md section 13.
///
/// The packet is one process-lifetime object at the address returned by GetFatalPacketStorage(). Its byte layout is
/// described by the constants below in the host's native byte order (little-endian on every supported target).
/// A reader must check the magic and version, then accept each text region only after its ready byte is nonzero
/// and its size is no larger than its capacity. The minimal region names the failure kind, thread, site and
/// expression; the complete region adds build identity, function and message. A packet whose complete region is
/// not ready was interrupted or never reached that stage; its minimal region remains valid evidence.

namespace ludus::foundation::diagnostics
{
/// Identifies a fatal packet ("LUFP" read as a little-endian uint32).
inline constexpr uint32 FATAL_PACKET_MAGIC = 0x5046554Cu;
/// Layout version. Readers reject any other version instead of guessing offsets.
inline constexpr uint32 FATAL_PACKET_VERSION = 2u;

/// Byte offset of the uint32 magic.
inline constexpr usize FATAL_PACKET_MAGIC_OFFSET = 0u;
/// Byte offset of the uint32 layout version.
inline constexpr usize FATAL_PACKET_VERSION_OFFSET = 4u;
/// Byte offset of the uint8 minimal-region ready flag (nonzero once the region is complete).
inline constexpr usize FATAL_PACKET_MINIMAL_READY_OFFSET = 8u;
/// Byte offset of the uint8 complete-region ready flag (nonzero once the region is complete).
inline constexpr usize FATAL_PACKET_COMPLETE_READY_OFFSET = 9u;
/// Byte offset of the uint8 delivery-status ready flag.
inline constexpr usize FATAL_PACKET_DELIVERY_READY_OFFSET = 10u;
/// Byte offset of the uint8 DeliveryStatus of the minimal region's emergency write.
inline constexpr usize FATAL_PACKET_MINIMAL_DELIVERY_OFFSET = 11u;
/// Byte offset of the uint8 DeliveryStatus of the complete region's emergency write.
inline constexpr usize FATAL_PACKET_COMPLETE_DELIVERY_OFFSET = 12u;
/// Byte offset of the uint32 byte count of the minimal text, excluding its terminator.
inline constexpr usize FATAL_PACKET_MINIMAL_SIZE_OFFSET = 16u;
/// Byte offset of the uint32 byte count of the complete text, excluding its terminator.
inline constexpr usize FATAL_PACKET_COMPLETE_SIZE_OFFSET = 20u;
/// Byte offset of the minimal text region.
inline constexpr usize FATAL_PACKET_MINIMAL_TEXT_OFFSET = 24u;
/// Capacity of the minimal text region in bytes, including its terminator.
inline constexpr usize FATAL_PACKET_MINIMAL_CAPACITY = 512u;
/// Byte offset of the complete text region.
inline constexpr usize FATAL_PACKET_COMPLETE_TEXT_OFFSET =
    FATAL_PACKET_MINIMAL_TEXT_OFFSET + FATAL_PACKET_MINIMAL_CAPACITY;
/// Capacity of the complete text region in bytes, including its terminator. Matches the bounded report size.
inline constexpr usize FATAL_PACKET_COMPLETE_CAPACITY = 2048u;
/// Total packet size in bytes.
inline constexpr usize FATAL_PACKET_SIZE = FATAL_PACKET_COMPLETE_TEXT_OFFSET + FATAL_PACKET_COMPLETE_CAPACITY;

/// Address and size of the process's terminal fatal packet.
struct FatalPacketStorage
{
    const void* Address; ///< Start of the packet; never null and valid for the process lifetime.
    usize Size;          ///< FATAL_PACKET_SIZE.
};

/// @brief Locate the terminal fatal packet so a crash collector can read it out of process.
///
/// Call from healthy startup code, for example to publish the address to an external crash handler. The storage is
/// static, so the result never changes and the call neither allocates nor locks. Readers in the live process must
/// not inspect the packet; use a frozen snapshot instead.
/// @return The packet address and FATAL_PACKET_SIZE.
[[nodiscard]] FatalPacketStorage GetFatalPacketStorage() noexcept;
} // namespace ludus::foundation::diagnostics
