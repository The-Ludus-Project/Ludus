#pragma once

// `ludus-cook biome classify` and `biome inspect`: headless EG2 classification of a cooked terrain revision and climate
// (docs/architecture/environment-generation.md#biome-classification-eg2-implemented).

namespace ludus::tools::cook
{
/// Run `classify`, or `inspect` when isInspection is true, with the full process arguments. Returns EXIT_USAGE for a
/// malformed command line.
[[nodiscard]] int RunBiomeClassification(int argc, char** argv, bool isInspection) noexcept;
} // namespace ludus::tools::cook
