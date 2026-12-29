#pragma once

// `ludus-cook kit`: Worlds from the kit assemblies an environment pack installation put into a project
// (docs/architecture/open-world.md#construction-kits-wb14-implemented).

namespace ludus::tools::cook
{
/// Run `ludus-cook kit SUBCOMMAND ...` with the full process arguments. Returns EXIT_USAGE for a malformed command
/// line, which the caller answers with the usage text.
[[nodiscard]] int RunKit(int argc, char** argv) noexcept;
} // namespace ludus::tools::cook
