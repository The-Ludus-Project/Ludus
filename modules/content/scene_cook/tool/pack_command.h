#pragma once

// `ludus-cook pack`: headless checks, resolution and installation of versioned environment packs
// (docs/architecture/open-world.md#environment-packs-la4-implemented).

namespace ludus::tools::cook
{
/// Run `ludus-cook pack SUBCOMMAND ...` with the full process arguments. Returns EXIT_USAGE for a malformed command
/// line, which the caller answers with the usage text.
[[nodiscard]] int RunPack(int argc, char** argv) noexcept;
} // namespace ludus::tools::cook
