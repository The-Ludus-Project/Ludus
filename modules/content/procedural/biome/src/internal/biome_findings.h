#pragma once

// Collects the findings of a recipe validation in an order that does not depend on authoring order.

#include "biome_text.h"

#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/foundation/containers/sort.hpp>

#include <string_view>

namespace ludus::content::procedural
{
/// Reports findings of one recipe; keeps the first MAX_BIOME_DIAGNOSTICS and counts the rest.
class RecipeFindings final
{
public:
    // NOLINTBEGIN(bugprone-easily-swappable-parameters): property, message and next step are distinct named texts.
    void Report(BiomeDiagnosticCode code,
                std::string_view property,
                std::string_view message,
                std::string_view nextStep) noexcept
    // NOLINTEND(bugprone-easily-swappable-parameters)
    {
        if (mFindings.Items.GetSize() >= MAX_BIOME_DIAGNOSTICS)
        {
            ++mFindings.OmittedCount;
            return;
        }
        BiomeDiagnostic diagnostic{};
        diagnostic.Code = code;
        diagnostic.Target = BiomePropertyKind::Recipe;
        AppendBiomeText(diagnostic.Property, property);
        BiomeMessageBuffer text{};
        AppendBiomeText(text, message);
        SetBiomeMessage(diagnostic.Message, text);
        BiomeMessageBuffer repair{};
        AppendBiomeText(repair, nextStep);
        SetBiomeMessage(diagnostic.Repair.Description, repair);
        mHasFailed = mFindings.Items.TryAdd(diagnostic) == false || mHasFailed == true;
    }

    [[nodiscard]] BiomeStatus Finish(BiomeDiagnostics& outDiagnostics) noexcept
    {
        if (mHasFailed == true)
        {
            return BiomeStatus::AllocationFailed;
        }
        foundation::Sort(mFindings.Items.GetData(),
                         mFindings.Items.GetSize(),
                         [](const BiomeDiagnostic& left, const BiomeDiagnostic& right) {
                             return left.Property.GetView() != right.Property.GetView()
                                        ? left.Property.GetView() < right.Property.GetView()
                                        : left.Message.View() < right.Message.View();
                         });
        outDiagnostics.Items.Swap(mFindings.Items);
        outDiagnostics.OmittedCount = mFindings.OmittedCount;
        return BiomeStatus::Success;
    }

private:
    BiomeDiagnostics mFindings;
    bool mHasFailed = false;
};

[[nodiscard]] inline BiomeMessageBuffer
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the texts are joined in argument order.
JoinText(std::string_view first, std::string_view second, std::string_view third) noexcept
{
    BiomeMessageBuffer text{};
    AppendBiomeText(text, first);
    AppendBiomeText(text, second);
    AppendBiomeText(text, third);
    return text;
}
} // namespace ludus::content::procedural
