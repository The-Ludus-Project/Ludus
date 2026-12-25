// Parsing and canonical encoding of the H4 hair library, its parts and hair recipes.
// Contract: docs/architecture/human-character-generation.md#h4-hair-and-facial-parts.

#include "internal/human_hair_model.h"

#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;
using foundation::parsing::JsonArrayReader;

constexpr uint64 HAIR_VERSION = 1;
/// Fields of a card's root record: triangle, three weights, frame and the texture U range.
constexpr usize ROOT_FIELDS = 7;
constexpr usize ROOT_FIRST_WEIGHT = 1;
constexpr usize ROOT_FRAME = 4;
constexpr usize ROOT_FIRST_U = 5;
constexpr usize ROOT_LAST_U = 6;
/// Fields of a row record: the centre, then the half width.
constexpr usize ROW_FIELDS = 6;
constexpr usize MIN_ROWS = 2;
constexpr usize FRAME_KINDS = 3;
/// Largest distance of a card row from its root, in metres.
constexpr float64 MAX_ROW_OFFSET = 1;
/// Largest half width of a card, in metres.
constexpr float64 MAX_HALF_WIDTH = 0.1;
/// Largest authored fit limit, in metres.
constexpr float64 MAX_LIMIT_METRES = 1;
constexpr float64 WEIGHT_TOLERANCE = 1e-6;
/// Coverage entries fit the bits of HairPart::Coverage, and parts those of HairPart::Conflicts.
constexpr usize MASK_BITS = 32;
static_assert(MAX_HUMAN_HAIR_COVERAGE <= MASK_BITS && MAX_HUMAN_HAIR_PARTS <= MASK_BITS);

GenerationStatus
Load(Input input, usize limit, HumanHairDocument document, JsonDocument& outJson, HumanHairReport& outReport) noexcept
{
    if (input.GetSize() > limit)
    {
        return RejectHair(document, HumanHairIssue::None, GenerationStatus::CapacityExceeded, outReport);
    }
    const GenerationStatus status = ReadDocument(input, limit, outJson);
    if (status == GenerationStatus::Success)
    {
        return status;
    }
    const HumanHairIssue issue =
        status == GenerationStatus::OutOfMemory ? HumanHairIssue::None : HumanHairIssue::InvalidDocument;
    return RejectHair(document, issue, status, outReport);
}

/// Read an array of declared IDs as a bit mask; false for an unknown or repeated ID.
template <typename Record>
bool TryReadMask(JsonValue ids, const Array<Record>& records, uint32& outMask) noexcept
{
    if (ids.Array() == false)
    {
        return false;
    }
    outMask = 0;
    for (usize i = 0; i < ids.Count(); ++i)
    {
        std::string_view id;
        const uint32 index = TryReadId(ids.At(i), id) == true ? FindId(records, id) : NO_INDEX;
        if (index == NO_INDEX || (outMask & (1U << index)) != 0)
        {
            return false;
        }
        outMask |= 1U << index;
    }
    return true;
}

bool TryReadRegion(JsonValue value, HumanHairRegion& outRegion) noexcept
{
    std::string_view name;
    if (value.String(name) == false)
    {
        return false;
    }
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        if (GetHumanHairRegionId(static_cast<HumanHairRegion>(i)) == name)
        {
            outRegion = static_cast<HumanHairRegion>(i);
            return true;
        }
    }
    return false;
}

bool TryReadCoverage(JsonValue root, HairModel& inoutModel) noexcept
{
    const JsonValue coverage = root.Get("coverage");
    if (TryReadOrder(root.Get("coverageOrder"), coverage, MAX_HUMAN_HAIR_COVERAGE, inoutModel.Coverage) == false)
    {
        return false;
    }
    for (uint32 i = 0; i < inoutModel.Coverage.GetSize(); ++i)
    {
        const JsonValue triangles = coverage.Get(inoutModel.Coverage[i].Id.View());
        JsonArrayReader records(triangles);
        for (usize count = triangles.Count(); count > 0; --count)
        {
            uint64 triangle = 0;
            if (records.ReadNext().Integer(triangle) == false || triangle >= MAX_HUMAN_SURFACE_TRIANGLES)
            {
                return false;
            }
            Array<uint32>& owners = inoutModel.TriangleCoverage;
            while (owners.GetSize() <= triangle)
            {
                if (owners.TryAdd(NO_INDEX) == false)
                {
                    return false;
                }
            }
            if (owners[triangle] != NO_INDEX)
            {
                return false;
            }
            owners[triangle] = i;
        }
    }
    return true;
}

bool TryReadHairlines(JsonValue root, HairModel& inoutModel) noexcept
{
    const JsonValue hairlines = root.Get("hairlines");
    if (TryReadOrder(root.Get("hairlineOrder"), hairlines, MAX_HUMAN_HAIRLINES, inoutModel.Hairlines) == false ||
        inoutModel.Hairlines.IsEmpty() == true)
    {
        return false;
    }
    for (Hairline& hairline : inoutModel.Hairlines)
    {
        const JsonValue value = hairlines.Get(hairline.Id.View());
        if (value.Fields({"excludes"}) == false ||
            TryReadMask(value.Get("excludes"), inoutModel.Coverage, hairline.Excluded) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadParts(JsonValue root, HairModel& inoutModel) noexcept
{
    const JsonValue parts = root.Get("parts");
    if (TryReadOrder(root.Get("partOrder"), parts, MAX_HUMAN_HAIR_PARTS, inoutModel.Parts) == false ||
        inoutModel.Parts.IsEmpty() == true)
    {
        return false;
    }
    for (HairPart& part : inoutModel.Parts)
    {
        const JsonValue value = parts.Get(part.Id.View());
        std::string_view file;
        if (value.Fields({"file", "region", "revision", "coverage", "conflicts", "sha256"}) == false ||
            value.Get("file").String(file) == false || IsPortableFile(file) == false || part.File.Set(file) == false ||
            TryReadRegion(value.Get("region"), part.Region) == false ||
            value.Get("revision").Integer(part.Revision) == false || part.Revision == 0 ||
            TryReadMask(value.Get("coverage"), inoutModel.Coverage, part.Coverage) == false || part.Coverage == 0 ||
            TryReadMask(value.Get("conflicts"), inoutModel.Parts, part.Conflicts) == false ||
            TryReadDigest(value.Get("sha256"), part.Content) == false)
        {
            return false;
        }
    }
    // A conflict holds both ways, so both parts must declare it.
    for (uint32 i = 0; i < inoutModel.Parts.GetSize(); ++i)
    {
        for (uint32 j = 0; j < inoutModel.Parts.GetSize(); ++j)
        {
            const bool isDeclared = (inoutModel.Parts[i].Conflicts & (1U << j)) != 0;
            const bool isReturned = (inoutModel.Parts[j].Conflicts & (1U << i)) != 0;
            if (isDeclared != isReturned ||
                (isDeclared == true && inoutModel.Parts[i].Region == inoutModel.Parts[j].Region))
            {
                return false;
            }
        }
    }
    return true;
}

bool TryReadDyes(JsonValue root, Array<HairDye>& outDyes) noexcept
{
    const JsonValue dyes = root.Get("dyes");
    if (TryReadOrder(root.Get("dyeOrder"), dyes, MAX_HUMAN_HAIR_DYES, outDyes) == false || outDyes.IsEmpty() == true)
    {
        return false;
    }
    for (HairDye& dye : outDyes)
    {
        const JsonValue value = dyes.Get(dye.Id.View());
        if (value.Fields({"baseColor", "roughness"}) == false ||
            TryReadColor(value.Get("baseColor"), dye.BaseColor) == false ||
            TryReadInRange(value.Get("roughness"), 0, 1, dye.Roughness) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadLimits(JsonValue tolerances, HairModel& inoutModel) noexcept
{
    if (tolerances.Fields({"scalp", "brows", "lashes", "facial-hair"}) == false)
    {
        return false;
    }
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const JsonValue value = tolerances.Get(GetHumanHairRegionId(static_cast<HumanHairRegion>(i)));
        HumanHairLimits& limits = inoutModel.Limits[i];
        if (value.Fields({"maximumRootGapMetres",
                          "maximumRootPenetrationMetres",
                          "maximumCardPenetrationMetres",
                          "maximumEyePenetrationMetres",
                          "maximumSilhouetteMetres"}) == false ||
            TryReadInRange(value.Get("maximumRootGapMetres"), 0, MAX_LIMIT_METRES, limits.RootGap) == false ||
            TryReadInRange(value.Get("maximumRootPenetrationMetres"), 0, MAX_LIMIT_METRES, limits.RootPenetration) ==
                false ||
            TryReadInRange(value.Get("maximumCardPenetrationMetres"), 0, MAX_LIMIT_METRES, limits.CardPenetration) ==
                false ||
            TryReadInRange(value.Get("maximumEyePenetrationMetres"), 0, MAX_LIMIT_METRES, limits.EyePenetration) ==
                false ||
            TryReadInRange(value.Get("maximumSilhouetteMetres"), 0, MAX_LIMIT_METRES, limits.Silhouette) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadStrands(JsonValue strands, HairModel& inoutModel) noexcept
{
    std::string_view coverage;
    std::string_view shade;
    if (strands.Fields({"coverageMap", "shadeMap", "uvRevision", "alphaCutoff"}) == false ||
        TryReadId(strands.Get("coverageMap"), coverage) == false ||
        TryReadId(strands.Get("shadeMap"), shade) == false ||
        TryReadResourceId(strands.Get("uvRevision"), inoutModel.UvRevision) == false ||
        TryReadInRange(strands.Get("alphaCutoff"), 0, 1, inoutModel.AlphaCutoff) == false)
    {
        return false;
    }
    inoutModel.CoverageMap = FindId(inoutModel.Maps, coverage);
    inoutModel.ShadeMap = FindId(inoutModel.Maps, shade);
    return inoutModel.CoverageMap != NO_INDEX && inoutModel.ShadeMap != NO_INDEX;
}

bool IsRowValid(const HairRow& row) noexcept
{
    const float64 width = Length(row.HalfWidth);
    return Length(row.Center) <= MAX_ROW_OFFSET && width > 0 && width <= MAX_HALF_WIDTH;
}

bool IsCardValid(const HairCard& card) noexcept
{
    const Vector3d weights = card.Weights;
    return weights.X >= 0 && weights.Y >= 0 && weights.Z >= 0 &&
           Abs(weights.X + weights.Y + weights.Z - 1) <= WEIGHT_TOLERANCE && card.FirstU >= 0 &&
           card.FirstU < card.LastU && card.LastU <= 1;
}

bool TryReadCard(JsonValue record, HairCards& inoutCards) noexcept
{
    if (record.Count() < 1 + MIN_ROWS || record.Count() > 1 + MAX_HUMAN_HAIR_ROWS)
    {
        return false;
    }
    JsonArrayReader rows(record);
    const JsonValue root = rows.ReadNext();
    HairCard card;
    uint64 triangle = 0;
    uint64 frame = 0;
    if (root.Count() != ROOT_FIELDS || root.At(0).Integer(triangle) == false ||
        triangle >= MAX_HUMAN_SURFACE_TRIANGLES || TryReadFinite(root.At(ROOT_FIRST_WEIGHT), card.Weights.X) == false ||
        TryReadFinite(root.At(ROOT_FIRST_WEIGHT + 1), card.Weights.Y) == false ||
        TryReadFinite(root.At(ROOT_FIRST_WEIGHT + 2), card.Weights.Z) == false ||
        root.At(ROOT_FRAME).Integer(frame) == false || frame >= FRAME_KINDS ||
        TryReadFinite(root.At(ROOT_FIRST_U), card.FirstU) == false ||
        TryReadFinite(root.At(ROOT_LAST_U), card.LastU) == false || IsCardValid(card) == false)
    {
        return false;
    }
    card.Triangle = static_cast<uint32>(triangle);
    card.Frame = static_cast<HumanHairFrame>(frame);
    card.RowBegin = static_cast<uint32>(inoutCards.Rows.GetSize());
    card.RowCount = static_cast<uint32>(record.Count() - 1);
    for (uint32 i = 0; i < card.RowCount; ++i)
    {
        const JsonValue fields = rows.ReadNext();
        StaticArray<float64, ROW_FIELDS> values{};
        bool isValid = fields.Count() == ROW_FIELDS;
        for (usize field = 0; field < ROW_FIELDS && isValid == true; ++field)
        {
            isValid = TryReadFinite(fields.At(field), values[field]);
        }
        const HairRow row{{values[0], values[1], values[2]},
                          {values[CORNERS], values[CORNERS + 1], values[CORNERS + 2]}};
        if (isValid == false || IsRowValid(row) == false || inoutCards.Rows.TryAdd(row) == false)
        {
            return false;
        }
    }
    return inoutCards.Cards.TryAdd(card);
}

/// A region's recipe entry before it is matched with the library.
struct RegionRequest final
{
    bool IsExcluded = false;
    std::string_view Style;
    uint64 FitRevision = 0;
    std::string_view Dye;
};

bool TryReadRequest(JsonValue value, RegionRequest& outRequest, HairChoice& outChoice) noexcept
{
    if (value.Fields({"excluded"}) == true)
    {
        return value.Get("excluded").Boolean(outRequest.IsExcluded) == true && outRequest.IsExcluded == true;
    }
    return value.Fields({"style", "fitRevision", "locked", "dye"}) == true &&
           TryReadId(value.Get("style"), outRequest.Style) == true &&
           value.Get("fitRevision").Integer(outRequest.FitRevision) == true && outRequest.FitRevision > 0 &&
           value.Get("locked").Boolean(outChoice.IsLocked) == true &&
           TryReadId(value.Get("dye"), outRequest.Dye) == true;
}

/// The region's first part that suits the hairline and the other choices; NO_INDEX when there is none.
uint32 FindCompatiblePart(const HairModel& model, const HairChoices& choices, HumanHairRegion region) noexcept
{
    for (uint32 i = 0; i < model.Parts.GetSize(); ++i)
    {
        if (model.Parts[i].Region == region && i != choices.Regions[static_cast<usize>(region)].Part &&
            SuitsHairline(model.Parts[i], model.Hairlines[choices.Hairline]) == true &&
            HasConflict(model, choices, i) == false)
        {
            return i;
        }
    }
    return NO_INDEX;
}

/// Name the region's style in the report and offer a compatible one, unless the recipe locks it.
GenerationStatus RejectStyle(const HairModel& model,
                             const HairChoices& choices,
                             HumanHairRegion region,
                             HumanHairIssue issue,
                             HumanHairReport& outReport) noexcept
{
    const HairChoice& choice = choices.Regions[static_cast<usize>(region)];
    outReport.Region = region;
    outReport.IsLocked = choice.IsLocked;
    if (choice.Part != NO_INDEX)
    {
        outReport.Style = model.Parts[choice.Part].Id;
    }
    const uint32 repair = choice.IsLocked == true ? NO_INDEX : FindCompatiblePart(model, choices, region);
    if (repair != NO_INDEX)
    {
        outReport.RepairStyle = model.Parts[repair].Id;
    }
    const GenerationStatus status =
        issue == HumanHairIssue::UnknownStyle ? GenerationStatus::InvalidInput : GenerationStatus::ConstraintFailed;
    return RejectHair(HumanHairDocument::Recipe, issue, status, outReport);
}

GenerationStatus MatchChoice(const RegionRequest& request,
                             const HairModel& model,
                             HumanHairRegion region,
                             HairChoices& inoutChoices,
                             HumanHairReport& outReport) noexcept
{
    if (request.IsExcluded == true)
    {
        return GenerationStatus::Success;
    }
    HairChoice& choice = inoutChoices.Regions[static_cast<usize>(region)];
    const uint32 part = FindId(model.Parts, request.Style);
    if (part == NO_INDEX || model.Parts[part].Region != region)
    {
        const GenerationStatus status =
            RejectStyle(model, inoutChoices, region, HumanHairIssue::UnknownStyle, outReport);
        SetReportId(request.Style, outReport.Style);
        return status;
    }
    choice.Part = part;
    choice.Dye = FindId(model.Dyes, request.Dye);
    outReport.Region = region;
    outReport.IsLocked = choice.IsLocked;
    if (choice.Dye == NO_INDEX)
    {
        outReport.Style = model.Parts[part].Id;
        SetReportId(request.Dye, outReport.Dye);
        outReport.RepairDye = model.Dyes[0].Id;
        return RejectHair(HumanHairDocument::Recipe,
                          HumanHairIssue::UnknownDye,
                          GenerationStatus::InvalidInput,
                          outReport);
    }
    if (request.FitRevision != model.Parts[part].Revision)
    {
        outReport.Style = model.Parts[part].Id;
        outReport.RepairRevision = model.Parts[part].Revision;
        outReport.Value = static_cast<float64>(request.FitRevision);
        return RejectHair(HumanHairDocument::Recipe,
                          HumanHairIssue::StaleFit,
                          GenerationStatus::ConstraintFailed,
                          outReport);
    }
    return GenerationStatus::Success;
}

GenerationStatus CheckHairline(const HairModel& model, const HairChoices& choices, HumanHairReport& outReport) noexcept
{
    const Hairline& hairline = model.Hairlines[choices.Hairline];
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const uint32 part = choices.Regions[i].Part;
        if (part == NO_INDEX || SuitsHairline(model.Parts[part], hairline) == true)
        {
            continue;
        }
        const GenerationStatus status = RejectStyle(model,
                                                    choices,
                                                    static_cast<HumanHairRegion>(i),
                                                    HumanHairIssue::IncompatibleHairline,
                                                    outReport);
        outReport.Hairline = hairline.Id;
        uint32 excluded = model.Parts[part].Coverage & hairline.Excluded;
        for (usize bit = 0; bit < model.Coverage.GetSize(); ++bit)
        {
            if ((excluded & (1U << bit)) != 0)
            {
                outReport.Coverage = model.Coverage[bit].Id;
                break;
            }
        }
        for (const Hairline& other : model.Hairlines)
        {
            // The repaired hairline must suit every style the recipe keeps.
            bool isSuitable = true;
            for (const HairChoice& kept : choices.Regions)
            {
                isSuitable = isSuitable == true &&
                             (kept.Part == NO_INDEX || SuitsHairline(model.Parts[kept.Part], other) == true);
            }
            if (isSuitable == true)
            {
                outReport.RepairHairline = other.Id;
                break;
            }
        }
        return status;
    }
    return GenerationStatus::Success;
}

GenerationStatus CheckConflicts(const HairModel& model, const HairChoices& choices, HumanHairReport& outReport) noexcept
{
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        for (usize j = i + 1; j < HUMAN_HAIR_REGION_COUNT; ++j)
        {
            const HairChoice& first = choices.Regions[i];
            const HairChoice& second = choices.Regions[j];
            if (first.Part == NO_INDEX || second.Part == NO_INDEX ||
                (model.Parts[first.Part].Conflicts & (1U << second.Part)) == 0)
            {
                continue;
            }
            // Offer to change the later region unless only the earlier one may change.
            const bool isFirstReplaced = second.IsLocked == true && first.IsLocked == false;
            const usize other = isFirstReplaced == true ? j : i;
            outReport.OtherRegion = static_cast<HumanHairRegion>(other);
            outReport.OtherStyle = model.Parts[choices.Regions[other].Part].Id;
            return RejectStyle(model,
                               choices,
                               static_cast<HumanHairRegion>(isFirstReplaced == true ? i : j),
                               HumanHairIssue::ConflictingStyles,
                               outReport);
        }
    }
    return GenerationStatus::Success;
}
} // namespace

GenerationStatus RejectHair(HumanHairDocument document,
                            HumanHairIssue issue,
                            GenerationStatus status,
                            HumanHairReport& outReport) noexcept
{
    outReport.Document = document;
    outReport.Issue = issue;
    return status;
}

GenerationStatus TryReadHairLibrary(Input library, HairModel& outModel, HumanHairReport& outReport) noexcept
{
    JsonDocument document;
    const GenerationStatus status =
        Load(library, MAX_HUMAN_HAIR_BYTES, HumanHairDocument::Library, document, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const JsonValue root = document.Root();
    uint64 schema = 0;
    if (root.Fields({"schema",      "hair",          "revision",  "family",          "familyRevision",
                     "face",        "faceRevision",  "surface",   "surfaceRevision", "surfaceMeshSha256",
                     "attribution", "license",       "maps",      "strands",         "coverageOrder",
                     "coverage",    "hairlineOrder", "hairlines", "partOrder",       "parts",
                     "dyeOrder",    "dyes",          "tolerances"}) == false ||
        root.Get("schema").Integer(schema) == false || schema != HAIR_VERSION ||
        TryReadResourceId(root.Get("hair"), outModel.Library) == false ||
        root.Get("revision").Integer(outModel.Revision) == false || outModel.Revision == 0 ||
        TryReadResourceId(root.Get("family"), outModel.Family) == false ||
        root.Get("familyRevision").Integer(outModel.FamilyRevision) == false ||
        TryReadResourceId(root.Get("face"), outModel.Face) == false ||
        root.Get("faceRevision").Integer(outModel.FaceRevision) == false ||
        TryReadResourceId(root.Get("surface"), outModel.Surface) == false ||
        root.Get("surfaceRevision").Integer(outModel.SurfaceRevision) == false ||
        TryReadDigest(root.Get("surfaceMeshSha256"), outModel.SurfaceLayout) == false ||
        TryReadMessage(root.Get("attribution"), outModel.Attribution) == false ||
        TryReadMessage(root.Get("license"), outModel.License) == false ||
        TryReadMaps(root.Get("maps"), outModel.Maps) == false ||
        TryReadStrands(root.Get("strands"), outModel) == false || TryReadCoverage(root, outModel) == false ||
        TryReadHairlines(root, outModel) == false || TryReadParts(root, outModel) == false ||
        TryReadDyes(root, outModel.Dyes) == false || TryReadLimits(root.Get("tolerances"), outModel) == false)
    {
        return RejectHair(HumanHairDocument::Library,
                          HumanHairIssue::InvalidDocument,
                          GenerationStatus::InvalidInput,
                          outReport);
    }
    return GenerationStatus::Success;
}

bool HasConflict(const HairModel& model, const HairChoices& choices, uint32 part) noexcept
{
    const HairPart& candidate = model.Parts[part];
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const uint32 other = choices.Regions[i].Part;
        if (i != static_cast<usize>(candidate.Region) && other != NO_INDEX &&
            (candidate.Conflicts & (1U << other)) != 0)
        {
            return true;
        }
    }
    return false;
}

GenerationStatus
TryReadHairRecipe(Input recipe, const HairModel& model, HairChoices& outChoices, HumanHairReport& outReport) noexcept
{
    JsonDocument document;
    GenerationStatus status = Load(recipe, MAX_HUMAN_HAIR_RECIPE_BYTES, HumanHairDocument::Recipe, document, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const JsonValue root = document.Root();
    uint64 schema = 0;
    std::string_view hairline;
    HairChoices choices;
    StaticArray<RegionRequest, HUMAN_HAIR_REGION_COUNT> requests{};
    // A missing region is an error, so leaving hair out is always a recorded decision.
    bool isValid = root.Fields({"schema", "hairline", "scalp", "brows", "lashes", "facial-hair"}) == true &&
                   root.Get("schema").Integer(schema) == true && schema == HAIR_VERSION &&
                   TryReadId(root.Get("hairline"), hairline) == true;
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT && isValid == true; ++i)
    {
        isValid = TryReadRequest(root.Get(GetHumanHairRegionId(static_cast<HumanHairRegion>(i))),
                                 requests[i],
                                 choices.Regions[i]);
    }
    if (isValid == false)
    {
        return RejectHair(HumanHairDocument::Recipe,
                          HumanHairIssue::InvalidDocument,
                          GenerationStatus::InvalidInput,
                          outReport);
    }
    choices.Hairline = FindId(model.Hairlines, hairline);
    if (choices.Hairline == NO_INDEX)
    {
        SetReportId(hairline, outReport.Hairline);
        outReport.RepairHairline = model.Hairlines[0].Id;
        return RejectHair(HumanHairDocument::Recipe,
                          HumanHairIssue::UnknownHairline,
                          GenerationStatus::InvalidInput,
                          outReport);
    }
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT && status == GenerationStatus::Success; ++i)
    {
        status = MatchChoice(requests[i], model, static_cast<HumanHairRegion>(i), choices, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        outReport = {};
        status = CheckHairline(model, choices, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        status = CheckConflicts(model, choices, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        outChoices = choices;
    }
    return status;
}

GenerationStatus TryReadHairPart(Input file, const HairModel& model, const HairPart& part, HairCards& outCards) noexcept
{
    JsonDocument document;
    const GenerationStatus status = ReadDocument(file, MAX_HUMAN_HAIR_PART_BYTES, document);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const JsonValue root = document.Root();
    const JsonValue cards = root.Get("cards");
    uint64 schema = 0;
    std::string_view name;
    if (root.Fields({"schema", "part", "cards"}) == false || root.Get("schema").Integer(schema) == false ||
        schema != HAIR_VERSION || root.Get("part").String(name) == false || name != part.Id.View() ||
        cards.Count() == 0 || cards.Count() > MAX_HUMAN_HAIR_CARDS)
    {
        return GenerationStatus::InvalidInput;
    }
    JsonArrayReader records(cards);
    for (usize i = 0; i < cards.Count(); ++i)
    {
        if (TryReadCard(records.ReadNext(), outCards) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        const uint32 triangle = outCards.Cards[i].Triangle;
        const uint32 coverage =
            triangle < model.TriangleCoverage.GetSize() ? model.TriangleCoverage[triangle] : NO_INDEX;
        if (coverage == NO_INDEX || (part.Coverage & (1U << coverage)) == 0)
        {
            return GenerationStatus::InvalidInput;
        }
    }
    return GenerationStatus::Success;
}

void WriteHairCards(const HairCards& cards, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(cards.Cards.GetSize()));
    for (const HairCard& card : cards.Cards)
    {
        inoutWriter.WriteUInt32(card.Triangle);
        WriteVector(card.Weights, inoutWriter);
        inoutWriter.WriteUInt8(static_cast<uint8>(card.Frame));
        WriteFloat(card.FirstU, inoutWriter);
        WriteFloat(card.LastU, inoutWriter);
        inoutWriter.WriteUInt32(card.RowCount);
        for (uint32 row = 0; row < card.RowCount; ++row)
        {
            WriteVector(cards.Rows[card.RowBegin + row].Center, inoutWriter);
            WriteVector(cards.Rows[card.RowBegin + row].HalfWidth, inoutWriter);
        }
    }
}

bool TryReadHairCards(GenerationByteReader& inoutReader, HairCards& outCards) noexcept
{
    const uint32 count = inoutReader.ReadUInt32();
    if (count > MAX_HUMAN_HAIR_CARDS || outCards.Cards.TryResize(count) == false)
    {
        return false;
    }
    for (HairCard& card : outCards.Cards)
    {
        card.Triangle = inoutReader.ReadUInt32();
        card.Weights = ReadVector(inoutReader);
        const uint8 frame = inoutReader.ReadUInt8();
        card.FirstU = ReadFloat(inoutReader);
        card.LastU = ReadFloat(inoutReader);
        card.RowBegin = static_cast<uint32>(outCards.Rows.GetSize());
        card.RowCount = inoutReader.ReadUInt32();
        if (inoutReader.HasFailed() == true || frame >= FRAME_KINDS || card.RowCount < MIN_ROWS ||
            card.RowCount > MAX_HUMAN_HAIR_ROWS || IsCardValid(card) == false)
        {
            return false;
        }
        card.Frame = static_cast<HumanHairFrame>(frame);
        for (uint32 i = 0; i < card.RowCount; ++i)
        {
            HairRow row;
            row.Center = ReadVector(inoutReader);
            row.HalfWidth = ReadVector(inoutReader);
            if (IsRowValid(row) == false || outCards.Rows.TryAdd(row) == false)
            {
                return false;
            }
        }
    }
    return inoutReader.HasFailed() == false;
}
} // namespace ludus::content::procedural::human
