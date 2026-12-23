#pragma once

// Static registration shared by the preview worker and a player. The generated registry names every
// operation of one resolved plan; the same objects link into both programs.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/runtime/render_callbacks/callback.hpp>

namespace ludus::runtime::render_callbacks
{
/// Hex characters in a plan digest.
inline constexpr usize DIGEST_BYTES = 64;

/// Generated adapter: decode inputs, call the project's Evaluate and encode validated outputs.
/// Outputs are meaningful only when the returned status is Ready.
using Adapter = Status (*)(const Event& event,
                           BorrowedView<const uint8> inputs,
                           BorrowedView<uint8> outOutputs,
                           Trace& inoutTrace) noexcept;

/// One operation at its schedule position.
struct RegistryEntry final
{
    /// Packed size of all inputs, current reads before previous reads.
    uint32 InputBytes = 0;
    /// Packed size of all outputs.
    uint32 OutputBytes = 0;
    /// Null for an operation this program cannot run, such as a Luau callback.
    Adapter FunctionOrNull = nullptr;
};

/// Every operation of one plan. Static storage owned by the generated source.
struct Registry final
{
    /// DIGEST_BYTES lowercase hex characters of the plan that generated the adapters.
    const char* Digest;
    /// Entries in schedule order.
    BorrowedView<const RegistryEntry> Entries;
};

/// Evaluate one registered operation on the calling thread.
/// @return The callback's status, or Failed for an unknown operation, a missing adapter or a size
/// that disagrees with the registry.
[[nodiscard]] Status Evaluate(const Registry& registry,
                              uint32 operation,
                              const Event& event,
                              BorrowedView<const uint8> inputs,
                              BorrowedView<uint8> outOutputs,
                              Trace& inoutTrace) noexcept;
} // namespace ludus::runtime::render_callbacks
