#pragma once

// `ludus-cook habitat`: headless checks, plans and inspection of WB08 wildlife habitat
// (docs/architecture/environment-generation.md#wildlife-habitat-and-corridors-wb08-implemented).

namespace ludus::tools::cook
{
/// Run `ludus-cook habitat SUBCOMMAND ...` with the full process arguments. Returns EXIT_USAGE for a malformed command
/// line, which the caller answers with the usage text.
[[nodiscard]] int RunHabitat(int argc, char** argv) noexcept;
} // namespace ludus::tools::cook
