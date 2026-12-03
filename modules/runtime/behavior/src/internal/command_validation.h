#pragma once

#include <ludus/runtime/behavior/behavior.h>

namespace ludus::runtime::behavior::detail
{
[[nodiscard]] const Operation* FindOperation(const Contract& contract, uint32 id) noexcept;
[[nodiscard]] bool IsContractValid(const Contract& contract) noexcept;
[[nodiscard]] CommandStatus ValidateCommand(const Contract& contract,
                                            const Invocation& invocation,
                                            Services services,
                                            const Command& command) noexcept;
} // namespace ludus::runtime::behavior::detail
