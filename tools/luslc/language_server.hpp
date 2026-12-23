// `luslc lsp`: the LUSL language service on standard input and output
// (docs/modules/tooling/shader-language.md#language-server).
#pragma once

#include "language_service.hpp"

namespace ludus::tools::luslc
{
/// Serve until `exit`. Returns 0 after `shutdown` then `exit`, 1 otherwise.
[[nodiscard]] int RunLanguageServer(const LanguageServiceOptions& options) noexcept;
} // namespace ludus::tools::luslc
