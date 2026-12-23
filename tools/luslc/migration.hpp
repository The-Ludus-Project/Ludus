// `luslc migrate`: rewrite call arguments as directional bindings in several modules at once
// (docs/modules/tooling/shader-language.md#argument-migration).
#pragma once

namespace ludus::tools::luslc
{
/// Run `luslc migrate` with the process arguments. The changes go to standard output as a unified
/// diff, or to the files with `--write`; what stays unchanged is explained on standard error.
/// Returns the process exit code; EXIT_USAGE leaves printing the usage to the caller.
[[nodiscard]] int RunMigrate(int argumentCount, char** arguments) noexcept;
} // namespace ludus::tools::luslc
