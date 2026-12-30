#pragma once

// `ludus-cook pack`: headless checks, resolution and installation of versioned environment packs
// (docs/architecture/open-world.md#environment-packs-la4-implemented).

#include <ludus/content/environment_pack/environment_pack.h>

namespace ludus::tools::cook
{
/// Print an operation's findings, each with its repair, and return whether it succeeded.
[[nodiscard]] bool ReportPackStatus(content::environment_pack::PackStatus status,
                                    const content::environment_pack::PackFindings& findings) noexcept;
/// Run `ludus-cook pack SUBCOMMAND ...` with the full process arguments. Returns EXIT_USAGE for a malformed command
/// line, which the caller answers with the usage text.
[[nodiscard]] int RunPack(int argc, char** argv) noexcept;
} // namespace ludus::tools::cook
