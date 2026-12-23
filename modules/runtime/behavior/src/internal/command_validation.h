#pragma once

#include <ludus/runtime/behavior/behavior.h>

namespace ludus::runtime::behavior::detail
{
[[nodiscard]] const Operation* FindOperation(const Contract& contract, uint32 id) noexcept;
[[nodiscard]] bool IsContractValid(const Contract& contract) noexcept;
/// Writes DIGEST_BYTES from exactly DIGEST_HEX_CHARACTERS lowercase characters; output is partial on failure.
[[nodiscard]] bool TryReadDigest(std::string_view text, uint8* output) noexcept;
[[nodiscard]] bool AreEntitiesEqual(EntityRef first, EntityRef second) noexcept;
[[nodiscard]] CommandStatus ValidateCommand(const Contract& contract,
                                            const Invocation& invocation,
                                            Services services,
                                            const Command& command) noexcept;
} // namespace ludus::runtime::behavior::detail
