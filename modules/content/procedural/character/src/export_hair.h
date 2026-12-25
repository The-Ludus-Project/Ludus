#pragma once

#include "human_export.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/character/human_appearance.h>
#include <ludus/content/procedural/character/human_face.h>

namespace ludus::content::procedural
{
/// Command-line paths of the hair stage.
struct HairExportRequest final
{
    const char* Directory = "";
    /// Hair recipe relative to Directory.
    const char* Recipe = "";
    /// Transient pose; empty exports the accepted fit.
    foundation::BorrowedView<const uint8> Pose;
};

/// @brief Load the hair library of a fixture directory, cook a recipe for an accepted face and read its meshes.
///
/// Logs the failure and its repair.
/// @param appearance The appearance inputs of the same export.
/// @param face The accepted face for appearance.Face.
/// @param outHair Replaced on true; unspecified on false.
[[nodiscard]] bool TryCookExportHair(const HairExportRequest& request,
                                     const HumanAppearanceInputs& appearance,
                                     const HumanFace& face,
                                     HumanExportHair& outHair) noexcept;

/// @brief Print each region's style, size and worst measurements against their limits.
void PrintHair(const HumanHair& hair) noexcept;
} // namespace ludus::content::procedural
