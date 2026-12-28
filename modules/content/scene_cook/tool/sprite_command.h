#pragma once

// `ludus-cook sprites`: cooks a sprite sheet and its recipe into one LUSPR atlas
// (docs/architecture/renderer-systems.md#atlas-backed-sprites).

namespace ludus::tools::cook
{
/// Run `ludus-cook sprites ROOT RECIPE OUTPUT [--check] [--untrimmed]` with the full process arguments. Returns
/// EXIT_USAGE for a malformed command line, which the caller answers with the usage text.
[[nodiscard]] int RunSprites(int argc, char** argv) noexcept;
} // namespace ludus::tools::cook
