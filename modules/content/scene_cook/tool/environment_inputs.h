#pragma once

// Cooked terrain, climate and biome recipe inputs shared by the `ludus-cook biome` and `ludus-cook habitat` commands.

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <string_view>

namespace ludus::tools::cook
{
/// Where the sources of one field set lie. Paths are relative to Root.
struct EnvironmentInputs final
{
    std::string_view Root;              ///< Directory every path starts from.
    std::string_view Terrain;           ///< Directory of a cooked terrain revision.
    std::string_view Climate;           ///< LUWTH climate; empty for none.
    bool ShouldComputeDrainage = false; ///< Drainage covers the whole domain, so request it only when it is read.
};

/// Build the fields of one terrain and optional climate, reporting a failure on standard error.
[[nodiscard]] bool TryBuildFields(const EnvironmentInputs& inputs,
                                  content::procedural::EnvironmentFieldSet& outFields) noexcept;

/// Read a biome recipe and its definitions, reporting every finding on standard error.
[[nodiscard]] bool TryLoadClassifier(std::string_view root,
                                     std::string_view recipePath,
                                     foundation::BorrowedView<const std::string_view> definitionPaths,
                                     content::procedural::BiomeClassifier& outClassifier) noexcept;

/// Whether a planner or classifier reads any drainage field.
template <typename ReaderType>
[[nodiscard]] bool IsDrainageUsed(const ReaderType& reader) noexcept
{
    using content::procedural::EnvironmentFieldChannel;
    return reader.IsChannelUsed(EnvironmentFieldChannel::DrainageFlowDirection) == true ||
           reader.IsChannelUsed(EnvironmentFieldChannel::DrainageAccumulation) == true ||
           reader.IsChannelUsed(EnvironmentFieldChannel::DrainageFilledElevation) == true ||
           reader.IsChannelUsed(EnvironmentFieldChannel::Wetness) == true;
}
} // namespace ludus::tools::cook
