#pragma once

// `ludus-cook biome`: headless checks, canonical formatting, schema upgrade and digests of EG1 biome definitions and
// project palettes (docs/architecture/environment-generation.md#biome-definitions-eg1-implemented).

namespace ludus::tools::cook
{
/// Run `ludus-cook biome SUBCOMMAND ...` with the full process arguments. Returns EXIT_USAGE for a malformed command
/// line, which the caller answers with the usage text.
[[nodiscard]] int RunBiome(int argc, char** argv) noexcept;
} // namespace ludus::tools::cook
