#pragma once

// Byte-exact standard output and error for ludus-cook commands.

#include <ludus/foundation/base/core.h>

#include <string_view>

namespace ludus::tools::cook
{
/// Exit status of a successful command.
inline constexpr int EXIT_OK = 0;
/// Exit status of a failed command.
inline constexpr int EXIT_FAILED = 1;
/// Exit status of a malformed command line.
inline constexpr int EXIT_USAGE = 2;

/// Write every byte of text to a descriptor (1 standard output, 2 standard error), retrying short writes.
void WriteAll(int descriptor, std::string_view text) noexcept;
} // namespace ludus::tools::cook
