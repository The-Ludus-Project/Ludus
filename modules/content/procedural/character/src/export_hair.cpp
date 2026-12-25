// The measurements are the command's output, including in Release. Use the logging
// header's Info threshold in this translation unit even when the engine strips Info.
#if defined(LUDUS_COMPILED_LOG_LEVEL)
#    undef LUDUS_COMPILED_LOG_LEVEL
#endif

#include "export_hair.h"

#include "export_files.h"

#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
using foundation::Array;
using foundation::float64;
using foundation::math::Max;

constexpr GenerationCacheLimits HAIR_CACHE_LIMITS{10, usize{8} << 20U};
constexpr usize HAIR_TRACE_CAPACITY = 10;
constexpr float64 MILLIMETRES = 1000;

std::string_view GetDocumentName(HumanHairDocument document) noexcept
{
    switch (document)
    {
        case HumanHairDocument::Appearance:
            return "the face and surface inputs";
        case HumanHairDocument::Library:
            return "hair.json";
        case HumanHairDocument::Part:
            return "the hair part";
        case HumanHairDocument::Map:
            return "the strand map";
        case HumanHairDocument::Recipe:
            return "the hair recipe";
        default:
            return "the inputs";
    }
}

std::string_view GetPoseName(const HumanHairReport& report) noexcept
{
    return report.Pose.View().empty() == true ? std::string_view{"exported"} : report.Pose.View();
}

// Offer the other style, or say why there is none.
void ReportStyleRepair(const HumanHairReport& report) noexcept
{
    const std::string_view region = GetHumanHairRegionId(report.Region);
    if (report.RepairStyle.View().empty() == false)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG, "Set {}.style to '{}', which fits.", region, report.RepairStyle.View());
    }
    else if (report.IsLocked == true)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "'{}' is locked, so no other style is offered. Set {}.locked to false to choose another one.",
                        report.Style.View(),
                        region);
    }
    else
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "No other {} style fits. Use {{\"excluded\": true}} to leave the region bare.",
                        region);
    }
}

void ReportRecipeFailure(const HumanHairReport& report) noexcept
{
    const std::string_view region = GetHumanHairRegionId(report.Region);
    switch (report.Issue)
    {
        case HumanHairIssue::UnknownStyle:
            LUDUS_LOG_ERROR(HUMAN_LOG, "'{}' is not a {} style in hair.json.", report.Style.View(), region);
            ReportStyleRepair(report);
            break;
        case HumanHairIssue::UnknownDye:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "'{}' is not a dye in hair.json. Set {}.dye to '{}' or another ID from dyeOrder.",
                            report.Dye.View(),
                            region,
                            report.RepairDye.View());
            break;
        case HumanHairIssue::UnknownHairline:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "'{}' is not a hairline in hair.json. Set hairline to '{}' or another ID from "
                            "hairlineOrder.",
                            report.Hairline.View(),
                            report.RepairHairline.View());
            break;
        case HumanHairIssue::StaleFit:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "'{}' was fitted at revision {} and is now at revision {}. Set {}.fitRevision to {} after "
                            "checking the style.",
                            report.Style.View(),
                            report.Value,
                            report.RepairRevision,
                            region,
                            report.RepairRevision);
            break;
        case HumanHairIssue::IncompatibleHairline:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "'{}' covers the {}, which the '{}' hairline leaves bare.",
                            report.Style.View(),
                            report.Coverage.View(),
                            report.Hairline.View());
            if (report.RepairHairline.View().empty() == false)
            {
                LUDUS_LOG_ERROR(HUMAN_LOG, "Set hairline to '{}' to keep the style.", report.RepairHairline.View());
            }
            ReportStyleRepair(report);
            break;
        default:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The {} style '{}' occupies the same skin as the {} style '{}'.",
                            region,
                            report.Style.View(),
                            GetHumanHairRegionId(report.OtherRegion),
                            report.OtherStyle.View());
            ReportStyleRepair(report);
            break;
    }
}

std::string_view GetMeasureName(HumanHairIssue issue) noexcept
{
    switch (issue)
    {
        case HumanHairIssue::RootGap:
            return "floats above the skin";
        case HumanHairIssue::RootPenetration:
            return "sinks its root under the skin";
        case HumanHairIssue::CardPenetration:
            return "enters the skin";
        case HumanHairIssue::EyePenetration:
            return "enters the eye";
        default:
            return "reaches past the head's outline";
    }
}

void ReportFitFailure(const HumanHairReport& report) noexcept
{
    if (report.Issue == HumanHairIssue::DegenerateFrame)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Card {} of '{}' has no strand direction, because the skin under its root collapsed in the {} "
                        "pose. Use a less extreme face.",
                        report.Card,
                        report.Style.View(),
                        GetPoseName(report));
    }
    else
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Card {} of '{}' {} by {} mm at row {} in the {} pose, above the limit {} mm.",
                        report.Card,
                        report.Style.View(),
                        GetMeasureName(report.Issue),
                        report.Value * MILLIMETRES,
                        report.Row,
                        GetPoseName(report),
                        report.Limit * MILLIMETRES);
    }
    ReportStyleRepair(report);
}

void ReportHairFailure(GenerationStatus status, const HumanHairReport& report) noexcept
{
    switch (report.Issue)
    {
        case HumanHairIssue::None:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The hair cook stopped in {} (status {}). Check the input budgets and free memory, then "
                            "retry.",
                            GetDocumentName(report.Document),
                            static_cast<uint32>(status));
            break;
        case HumanHairIssue::InvalidAppearance:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The hair cook could not use the face and surface. Export without --hair to see the "
                            "failure.");
            break;
        case HumanHairIssue::InvalidDocument:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Invalid {} {}. Check its version-one fields, IDs and ranges against the neutral-human "
                            "fixture; the recipe needs scalp, brows, lashes and facial-hair.",
                            GetDocumentName(report.Document),
                            report.File.View());
            break;
        case HumanHairIssue::StaleLibrary:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "hair.json was authored for another family, face or surface. Run generate_hair.py to "
                            "rebuild it.");
            break;
        case HumanHairIssue::MissingFile:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The recipe needs {}, which is missing. Restore the file, or run generate_hair.py.",
                            report.File.View());
            break;
        case HumanHairIssue::ChangedFile:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} changed after hair.json recorded it. Restore the file, or record its new SHA-256 and "
                            "raise the part's revision.",
                            report.File.View());
            break;
        case HumanHairIssue::InvalidMap:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} is not a valid strand map. Save it as a square 8-bit binary PGM with the size, "
                            "encoding and UV revision hair.json declares.",
                            report.File.View());
            break;
        case HumanHairIssue::DegenerateFrame:
        case HumanHairIssue::RootGap:
        case HumanHairIssue::RootPenetration:
        case HumanHairIssue::CardPenetration:
        case HumanHairIssue::EyePenetration:
        case HumanHairIssue::Silhouette:
            ReportFitFailure(report);
            break;
        default:
            ReportRecipeFailure(report);
            break;
    }
}
} // namespace

bool TryCookExportHair(const HairExportRequest& request,
                       const HumanAppearanceInputs& appearance,
                       const HumanFace& face,
                       HumanExportHair& outHair) noexcept
{
    Bytes library;
    Bytes recipe;
    Array<ResourcePath> names;
    Array<Bytes> contents;
    Array<bool> isPresent;
    Array<HumanHairFile> files;
    HumanHairReport report;
    if (TryLoadExportFile(request.Directory, "hair.json", MAX_HUMAN_HAIR_BYTES, library) == false ||
        TryLoadExportFile(request.Directory, request.Recipe, MAX_HUMAN_HAIR_RECIPE_BYTES, recipe) == false)
    {
        return false;
    }
    GenerationStatus status = TryListHumanHairFiles(Borrow(library), names, report);
    if (status != GenerationStatus::Success)
    {
        ReportHairFailure(status, report);
        return false;
    }
    if (TryLoadDeclaredFiles(request.Directory,
                             names,
                             Max(MAX_HUMAN_HAIR_PART_BYTES, MAX_HUMAN_MAP_BYTES),
                             contents,
                             isPresent) == false)
    {
        return false;
    }
    bool isStored = true;
    for (usize i = 0; i < names.GetSize(); ++i)
    {
        isStored =
            isStored == true && (isPresent[i] == false || files.TryAdd({names[i].View(), Borrow(contents[i])}) == true);
    }
    const HumanHairInputs inputs
    {
        .Face = appearance.Face,
        .Surface = appearance.Surface,
        .SurfaceMesh = appearance.SurfaceMesh,
        .Library = Borrow(library),
        .Files = {files.GetData(), files.GetSize()},
        .Recipe = Borrow(recipe),
    };
    MemoryGenerationCacheStore store(HAIR_CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(HAIR_TRACE_CAPACITY);
    status = isStored == true ? TryCookHumanHair(inputs, face, coordinator, trace, outHair.Hair, report)
                              : GenerationStatus::OutOfMemory;
    if (status == GenerationStatus::Success && request.Pose.IsEmpty() == false)
    {
        status = TryPoseHumanHair(inputs, request.Pose, face, outHair.Meshes, report);
    }
    if (status != GenerationStatus::Success)
    {
        ReportHairFailure(status, report);
        return false;
    }
    bool isRead = TryReadHumanHairTexture(coordinator.GetAccepted(), outHair.Strands);
    for (usize i = 0; request.Pose.IsEmpty() == true && i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        isRead =
            isRead == true &&
            TryReadHumanHairMesh(coordinator.GetAccepted(), static_cast<HumanHairRegion>(i), outHair.Meshes[i]) == true;
    }
    if (isRead == false)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG, "Free memory before exporting again.");
    }
    return isRead;
}

void PrintHair(const HumanHair& hair) noexcept
{
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const HumanHairAssignment& region = hair.Regions[i];
        const std::string_view slot = GetHumanHairSlotName(static_cast<HumanHairRegion>(i));
        if (region.IsExcluded == true)
        {
            LUDUS_LOG_INFO(HUMAN_LOG, "{}: excluded", slot);
            continue;
        }
        HumanHairLimits worst;
        for (usize fit = 0; fit < region.FitCount; ++fit)
        {
            const HumanHairFit& measured = region.Fits[fit];
            worst.RootGap = Max(worst.RootGap, measured.RootGap);
            worst.RootPenetration = Max(worst.RootPenetration, measured.RootPenetration);
            worst.CardPenetration = Max(worst.CardPenetration, measured.CardPenetration);
            worst.EyePenetration = Max(worst.EyePenetration, measured.EyePenetration);
            for (float64 reach : measured.Silhouette)
            {
                worst.Silhouette = Max(worst.Silhouette, reach);
            }
        }
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "{}: {} in {}, {} cards, {} triangles",
                       slot,
                       region.Style.View(),
                       region.Dye.View(),
                       region.CardCount,
                       region.TriangleCount);
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "{} worst fit in {} poses, in mm: root gap {}, root depth {}, card depth {}, eye depth {}, "
                       "outline {}",
                       slot,
                       region.FitCount,
                       worst.RootGap * MILLIMETRES,
                       worst.RootPenetration * MILLIMETRES,
                       worst.CardPenetration * MILLIMETRES,
                       worst.EyePenetration * MILLIMETRES,
                       worst.Silhouette * MILLIMETRES);
    }
}
} // namespace ludus::content::procedural
