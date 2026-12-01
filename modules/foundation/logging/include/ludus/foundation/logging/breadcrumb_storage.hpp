#pragma once

#include <ludus/foundation/base/types.h>

/// @file
/// @brief Out-of-process reader contract for the producer-side log breadcrumb ring.
///
/// Logging copies selected records into a fixed process-lifetime ring before dispatch (requirements R34 in
/// .kiro/specs/logging-redesign/requirements.md). The ring survives a crash only when an external collector reads it
/// from a frozen copy of the process, for example a crash handler that suspended the process. This header describes
/// that copy; the live process never exposes ring contents through it.
///
/// The ring is BREADCRUMB_SLOT_COUNT slots of BREADCRUMB_SLOT_SIZE bytes in the host's native byte order
/// (little-endian on every supported target). A slot is valid only when its generation is nonzero and even; an odd
/// generation marks a write that was interrupted. Order valid slots by sequence; slot position is not an order.
/// Message bytes are an uncopied prefix of the record text and may contain any data the caller logged, including
/// paths. A collector must apply its own field allowlist before sending anything off the machine.

namespace ludus::foundation::logging
{
/// Layout version. Readers reject any other version instead of guessing offsets.
inline constexpr uint32 BREADCRUMB_LAYOUT_VERSION = 1u;
/// Number of slots in the ring.
inline constexpr usize BREADCRUMB_SLOT_COUNT = 256u;
/// Bytes per slot.
inline constexpr usize BREADCRUMB_SLOT_SIZE = 232u;
/// Maximum copied message bytes per slot.
inline constexpr usize BREADCRUMB_MESSAGE_CAPACITY = 200u;

/// Byte offset in a slot of the uint64 publication generation (even = stable, odd = write in progress).
inline constexpr usize BREADCRUMB_GENERATION_OFFSET = 0u;
/// Byte offset in a slot of the uint64 process-wide log sequence number.
inline constexpr usize BREADCRUMB_SEQUENCE_OFFSET = 8u;
/// Byte offset in a slot of the uint64 FoundationTime monotonic timestamp in nanoseconds.
inline constexpr usize BREADCRUMB_TICKS_OFFSET = 16u;
/// Byte offset in a slot of the uint32 category id (HashLogCategory of the category name).
inline constexpr usize BREADCRUMB_CATEGORY_OFFSET = 24u;
/// Byte offset in a slot of the uint8 LogLevel.
inline constexpr usize BREADCRUMB_LEVEL_OFFSET = 28u;
/// Byte offset in a slot of the uint16 message byte count.
inline constexpr usize BREADCRUMB_MESSAGE_SIZE_OFFSET = 30u;
/// Byte offset in a slot of the message bytes.
inline constexpr usize BREADCRUMB_MESSAGE_OFFSET = 32u;

/// Address and size of the process's breadcrumb slots.
struct BreadcrumbStorage
{
    const void* Address; ///< First slot; never null and valid for the process lifetime.
    usize Size;          ///< BREADCRUMB_SLOT_COUNT * BREADCRUMB_SLOT_SIZE.
};

/// @brief Locate the breadcrumb ring so a crash collector can read it out of process.
///
/// Call from healthy startup code, for example to publish the address to an external crash handler. The ring exists
/// before LogSystem::Initialize() and after Shutdown(), so the result never changes. The call neither allocates nor
/// locks.
/// @return The slot array address and its byte size.
[[nodiscard]] BreadcrumbStorage GetBreadcrumbStorage() noexcept;
} // namespace ludus::foundation::logging
