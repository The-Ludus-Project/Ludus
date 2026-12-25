#pragma once

// Input loading and report printing shared by the `ludus-cook biome` commands.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <string_view>

namespace ludus::tools::cook
{
/// Print an unsigned decimal integer.
void WriteUnsigned(int descriptor, foundation::core::usize value) noexcept;
/// Print the shortest decimal text that reads back as the same finite value, or "?" for a non-finite one.
void WriteNumber(int descriptor, foundation::core::float64 value) noexcept;
/// Print a digest on standard output in lower-case hexadecimal.
void WriteDigest(const content::procedural::GenerationDigest& digest) noexcept;
/// Print bytes in lower-case hexadecimal.
void WriteHexadecimal(int descriptor, foundation::BorrowedView<const foundation::core::uint8> bytes) noexcept;
/// Print a finding as "file: property: message" and its repair on the next line.
void WriteDiagnostic(int descriptor,
                     std::string_view file,
                     const content::procedural::BiomeDiagnostic& diagnostic) noexcept;
/// Print the share of a total on standard output as a percentage with two decimals.
void WritePercent(foundation::core::float64 share, foundation::core::float64 total) noexcept;
/// Print World metres on standard output as "(x, z)".
void WritePosition(foundation::core::float64 xMetres, foundation::core::float64 zMetres) noexcept;
/// Print a path and what is wrong with it on standard error; always false.
[[nodiscard]] bool ReportFailure(std::string_view path, std::string_view message) noexcept;
/// Unit suffix of a field value.
[[nodiscard]] std::string_view GetUnitsText(content::procedural::EnvironmentFieldUnits units) noexcept;
/// Parse one complete JSON number; false and outValue unchanged otherwise.
[[nodiscard]] bool TryParseNumber(std::string_view text, foundation::core::float64& outValue) noexcept;
/// Read a ROOT-relative file of at most cap bytes, reporting a failure on standard error.
[[nodiscard]] bool TryReadInput(std::string_view root,
                                std::string_view path,
                                foundation::core::usize cap,
                                content::Bytes& outBytes) noexcept;
/// Append every readable definition in path order; false after reporting each failure on standard error.
[[nodiscard]] bool TryLoadDefinitions(std::string_view root,
                                      foundation::BorrowedView<const std::string_view> paths,
                                      foundation::Array<content::procedural::BiomeDefinition>& outDefinitions) noexcept;
} // namespace ludus::tools::cook
