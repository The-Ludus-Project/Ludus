#pragma once

#include <ludus/foundation/base/diagnostic_output.hpp>
#include <ludus/foundation/base/fatal_packet.hpp>

#include <atomic>
#include <cstddef>

namespace ludus::foundation::diagnostics::internal
{
// Debugger/core evidence for one terminal incident. Readers acquire each ready
// flag before inspecting that immutable region. Checks never write this packet;
// secondary fatal failures never overwrite it. Out-of-process collectors read it
// through the fixed layout in fatal_packet.hpp, never through this declaration.
struct FatalPacket
{
    uint32 Magic = FATAL_PACKET_MAGIC;
    uint32 Version = FATAL_PACKET_VERSION;
    std::atomic<bool> MinimalReady{false};
    std::atomic<bool> CompleteReady{false};
    std::atomic<bool> DeliveryReady{false};
    DeliveryStatus MinimalDelivery = DeliveryStatus::Unavailable;
    DeliveryStatus CompleteDelivery = DeliveryStatus::Unavailable;
    uint32 MinimalSize = 0;
    uint32 CompleteSize = 0;
    char Minimal[FATAL_PACKET_MINIMAL_CAPACITY]{};
    char Complete[FATAL_PACKET_COMPLETE_CAPACITY]{};
};

static_assert(std::atomic<bool>::is_always_lock_free);
static_assert(sizeof(std::atomic<bool>) == 1 && sizeof(DeliveryStatus) == 1);
// The published reader layout is the contract; keep the declaration aligned to it.
static_assert(offsetof(FatalPacket, Magic) == FATAL_PACKET_MAGIC_OFFSET);
static_assert(offsetof(FatalPacket, Version) == FATAL_PACKET_VERSION_OFFSET);
static_assert(offsetof(FatalPacket, MinimalReady) == FATAL_PACKET_MINIMAL_READY_OFFSET);
static_assert(offsetof(FatalPacket, CompleteReady) == FATAL_PACKET_COMPLETE_READY_OFFSET);
static_assert(offsetof(FatalPacket, DeliveryReady) == FATAL_PACKET_DELIVERY_READY_OFFSET);
static_assert(offsetof(FatalPacket, MinimalDelivery) == FATAL_PACKET_MINIMAL_DELIVERY_OFFSET);
static_assert(offsetof(FatalPacket, CompleteDelivery) == FATAL_PACKET_COMPLETE_DELIVERY_OFFSET);
static_assert(offsetof(FatalPacket, MinimalSize) == FATAL_PACKET_MINIMAL_SIZE_OFFSET);
static_assert(offsetof(FatalPacket, CompleteSize) == FATAL_PACKET_COMPLETE_SIZE_OFFSET);
static_assert(offsetof(FatalPacket, Minimal) == FATAL_PACKET_MINIMAL_TEXT_OFFSET);
static_assert(offsetof(FatalPacket, Complete) == FATAL_PACKET_COMPLETE_TEXT_OFFSET);
static_assert(sizeof(FatalPacket) == FATAL_PACKET_SIZE);
// This is a declaration, not an initializer. The sole definition in assert.cpp
// is constinit; Clang-tidy 18 misclassifies Emscripten libc++ atomic initialization.
// NOLINTNEXTLINE(bugprone-dynamic-static-initializers)
extern constinit FatalPacket gFatalPacket;
} // namespace ludus::foundation::diagnostics::internal
