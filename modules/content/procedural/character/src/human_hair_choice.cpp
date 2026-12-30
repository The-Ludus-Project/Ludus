// What a hair library offers, and whether a recipe's choices go together. No geometry is read or built here.
// Contract: docs/architecture/human-character-generation.md#h4-hair-and-facial-parts.

#include <ludus/content/procedural/character/human_hair_choice.h>

#include "internal/human_hair_model.h"

namespace ludus::content::procedural
{
using foundation::BorrowedView;
using foundation::Move;

GenerationStatus TryReadHumanHairCatalogue(BorrowedView<const uint8> library,
                                           HumanHairCatalogue& outCatalogue,
                                           HumanHairReport& outReport) noexcept
{
    HumanHairReport report;
    human::HairModel model;
    GenerationStatus status = human::TryReadHairLibrary(library, model, report);
    if (status == GenerationStatus::Success)
    {
        HumanHairCatalogue catalogue;
        catalogue.Library = model.Library;
        catalogue.Revision = model.Revision;
        bool isStored = true;
        for (const human::Hairline& hairline : model.Hairlines)
        {
            isStored = isStored == true && catalogue.Hairlines.TryAdd(hairline.Id) == true;
        }
        for (const human::HairPart& part : model.Parts)
        {
            isStored = isStored == true && catalogue.Styles.TryAdd({part.Id, part.Region, part.Revision}) == true;
        }
        for (const human::HairDye& dye : model.Dyes)
        {
            isStored = isStored == true && catalogue.Dyes.TryAdd({dye.Id, dye.BaseColor, dye.Roughness}) == true;
        }
        if (isStored == true)
        {
            outCatalogue = Move(catalogue);
        }
        else
        {
            status = GenerationStatus::OutOfMemory;
        }
    }
    outReport = report;
    return status;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): each document has its own format, so swapped ones are rejected.
GenerationStatus TryCheckHumanHairRecipe(BorrowedView<const uint8> library,
                                         BorrowedView<const uint8> recipe,
                                         HumanHairReport& outReport) noexcept
{
    HumanHairReport report;
    human::HairModel model;
    human::HairChoices choices;
    GenerationStatus status = human::TryReadHairLibrary(library, model, report);
    if (status == GenerationStatus::Success)
    {
        status = human::TryReadHairRecipe(recipe, model, choices, report);
    }
    outReport = report;
    return status;
}
} // namespace ludus::content::procedural
