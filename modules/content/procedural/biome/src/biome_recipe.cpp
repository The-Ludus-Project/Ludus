// EG2 classification recipes: spellings, validation against a biome library and the canonical JSON source.
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_source.h>

#include "internal/biome_json.h"
#include "internal/biome_recipe_order.h"
#include "internal/biome_text.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
using namespace biome_json;
using foundation::BorrowedView;

constexpr std::string_view CONSTRAINT_KIND_NAMES = "lock, exclude";
/// Elements of a constraint corner: [x, z] in World metres.
constexpr usize CORNER_ELEMENTS = 2;
/// Bounds of a constraint priority.
constexpr float64 MINIMUM_PRIORITY = -2147483648.0;
constexpr float64 MAXIMUM_PRIORITY = 2147483647.0;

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

[[nodiscard]] BiomeMessageBuffer
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the texts are joined in argument order.
JoinText(std::string_view first, std::string_view second, std::string_view third) noexcept
{
    BiomeMessageBuffer text{};
    AppendBiomeText(text, first);
    AppendBiomeText(text, second);
    AppendBiomeText(text, third);
    return text;
}

[[nodiscard]] bool HasDefinition(BorrowedView<const BiomeDefinition> definitions, std::string_view id) noexcept
{
    for (const BiomeDefinition& definition : definitions)
    {
        if (definition.Id.GetView() == id)
        {
            return true;
        }
    }
    return false;
}

/// Reports a biome reference that the library or the enabled set does not contain.
void CheckBiomeReference(
    BorrowedView<const BiomeDefinition> definitions,
    const BiomeClassificationRecipe& recipe,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the property names where the biome is referenced.
    std::string_view property,
    std::string_view biome,
    RecipeFindings& inoutFindings) noexcept
{
    if (HasDefinition(definitions, biome) == false)
    {
        const BiomeMessageBuffer message = JoinText("No loaded definition is named '", biome, "'.");
        inoutFindings.Report(BiomeDiagnosticCode::MissingReference,
                             property,
                             message.GetView(),
                             "Load the definition with that ID or correct the reference.");
    }
    else if (IsBiomeEnabled(recipe, biome) == false)
    {
        const BiomeMessageBuffer message = JoinText("The recipe does not enable '", biome, "'.");
        inoutFindings.Report(BiomeDiagnosticCode::MissingReference,
                             property,
                             message.GetView(),
                             "Add the biome to 'biomes' or name an enabled one.");
    }
}

void CheckConstraint(BorrowedView<const BiomeDefinition> definitions,
                     const BiomeClassificationRecipe& recipe,
                     usize index,
                     RecipeFindings& inoutFindings) noexcept
{
    const BiomeRegionConstraint& constraint = recipe.Constraints[index];
    const BiomePropertyPath path = MakePath(MakePath({}, "constraints"), index);
    // Name constraints by ID, so a finding does not depend on the order they were written in.
    BiomePropertyPath named = path;
    if (IsBiomeIdentifier(constraint.Id.GetView()) == false)
    {
        const BiomePropertyPath idPath = MakePath(path, "id");
        inoutFindings.Report(BiomeDiagnosticCode::InvalidIdentifier,
                             idPath.GetView(),
                             "The constraint ID is empty or uses characters outside a-z, 0-9, '_', '.' and '-'.",
                             "Give the constraint an ID that starts with a lower-case letter.");
    }
    else
    {
        named = {};
        AppendBiomeText(named, "constraints[");
        AppendBiomeText(named, constraint.Id.GetView());
        AppendBiomeText(named, "]");
        const BiomePropertyPath idPath = MakePath(named, "id");
        for (usize i = 0; i < index; ++i)
        {
            if (recipe.Constraints[i].Id.GetView() == constraint.Id.GetView())
            {
                inoutFindings.Report(BiomeDiagnosticCode::DuplicateIdentifier,
                                     idPath.GetView(),
                                     "Two constraints share this ID.",
                                     "Rename one of them; the ID orders overlapping locks.");
                break;
            }
        }
    }
    const BiomePropertyPath biomePath = MakePath(named, "biome");
    const BiomePropertyPath boundsPath = MakePath(named, "maximum_metres");
    CheckBiomeReference(definitions, recipe, biomePath.GetView(), constraint.Biome.GetView(), inoutFindings);
    if (math::IsFinite(constraint.MinimumXMetres) == false || math::IsFinite(constraint.MinimumZMetres) == false ||
        math::IsFinite(constraint.MaximumXMetres) == false || math::IsFinite(constraint.MaximumZMetres) == false)
    {
        inoutFindings.Report(BiomeDiagnosticCode::InvalidValue,
                             boundsPath.GetView(),
                             "The bounds are not finite.",
                             "Write both corners as finite World metres.");
    }
    else if (constraint.MaximumXMetres < constraint.MinimumXMetres ||
             constraint.MaximumZMetres < constraint.MinimumZMetres)
    {
        inoutFindings.Report(BiomeDiagnosticCode::InvalidValue,
                             boundsPath.GetView(),
                             "The maximum corner lies below the minimum corner.",
                             "Swap the corners so that maximum_metres is at least minimum_metres on both axes.");
    }
}

[[nodiscard]] bool HasEnabledAspectCurve(BorrowedView<const BiomeDefinition> definitions,
                                         const BiomeClassificationRecipe& recipe) noexcept
{
    for (usize i = 0; i < definitions.GetSize(); ++i)
    {
        BiomeDefinition resolved{};
        if (IsBiomeEnabled(recipe, definitions[i].Id.GetView()) == false ||
            TryResolveBiomeDefinition(definitions, i, resolved) != BiomeStatus::Success)
        {
            continue;
        }
        for (const BiomeSuitabilityCurve& curve : resolved.Suitability)
        {
            if (curve.Channel == EnvironmentFieldChannel::Aspect)
            {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] BiomeStatus
ReadCorner(JsonValue value, const PathBuffer& path, SourceFailure& inoutFailure, float64& outX, float64& outZ) noexcept
{
    if (value.Array() == false || value.Count() != CORNER_ELEMENTS ||
        ReadNumber(value.At(0), path, 0, inoutFailure, outX) != BiomeStatus::Success ||
        ReadNumber(value.At(1), path, 0, inoutFailure, outZ) != BiomeStatus::Success)
    {
        return inoutFailure.Malformed(path, "Expected [x, z] with two finite numbers in World metres.");
    }
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus ReadConstraint(JsonValue value,
                                         const PathBuffer& path,
                                         SourceFailure& inoutFailure,
                                         BiomeRegionConstraint& outConstraint) noexcept
{
    BiomeStatus status = CheckMembers(value,
                                      {"id", "kind", "biome", "priority", "minimum_metres", "maximum_metres"},
                                      path,
                                      inoutFailure);
    if (status == BiomeStatus::Success)
    {
        status = ReadBoundedText(value.Get("id"), MakePath(path, "id"), true, inoutFailure, outConstraint.Id);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadName(
            value.Get("kind"),
            MakePath(path, "kind"),
            CONSTRAINT_KIND_NAMES,
            [](std::string_view name, BiomeConstraintKind& outKind) {
                return TryParseBiomeConstraintKind(name, outKind);
            },
            inoutFailure,
            outConstraint.Kind);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadBoundedText(value.Get("biome"), MakePath(path, "biome"), true, inoutFailure, outConstraint.Biome);
    }
    float64 priority = 0;
    const PathBuffer priorityPath = MakePath(path, "priority");
    if (status == BiomeStatus::Success)
    {
        status = ReadNumber(value.Get("priority"), priorityPath, 0, inoutFailure, priority);
    }
    if (status == BiomeStatus::Success &&
        (priority < MINIMUM_PRIORITY || priority > MAXIMUM_PRIORITY || math::Floor(priority) != priority))
    {
        status = inoutFailure.Malformed(priorityPath, "Expected a 32-bit integer.");
    }
    if (status == BiomeStatus::Success)
    {
        outConstraint.Priority = static_cast<int32>(priority);
        status = ReadCorner(value.Get("minimum_metres"),
                            MakePath(path, "minimum_metres"),
                            inoutFailure,
                            outConstraint.MinimumXMetres,
                            outConstraint.MinimumZMetres);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadCorner(value.Get("maximum_metres"),
                            MakePath(path, "maximum_metres"),
                            inoutFailure,
                            outConstraint.MaximumXMetres,
                            outConstraint.MaximumZMetres);
    }
    return status;
}

/// Reads an optional array of at most capacity elements; readElement appends one.
template <typename ReadType>
[[nodiscard]] BiomeStatus ReadSet(JsonValue array,
                                  const PathBuffer& path,
                                  usize capacity,
                                  SourceFailure& inoutFailure,
                                  const ReadType& readElement) noexcept
{
    if (array.Valid() == false)
    {
        return BiomeStatus::Success;
    }
    if (array.Array() == false)
    {
        return inoutFailure.Malformed(path, "Expected an array.");
    }
    if (array.Count() > capacity)
    {
        return inoutFailure.Capacity(path, capacity);
    }
    for (usize i = 0; i < array.Count(); ++i)
    {
        const BiomeStatus status = readElement(array.At(i), MakePath(path, i));
        if (status != BiomeStatus::Success)
        {
            return status;
        }
    }
    return BiomeStatus::Success;
}

void WriteRecipe(const BiomeClassificationRecipe& recipe, CanonicalWriter& inoutWriter) noexcept
{
    constexpr usize ROOT_DEPTH = 1;
    constexpr usize ENTRY_DEPTH = 2;
    constexpr usize MEMBER_DEPTH = 3;
    inoutWriter.Raw("{");
    inoutWriter.Key(ROOT_DEPTH, "schema", true);
    inoutWriter.Integer(BIOME_RECIPE_SCHEMA_VERSION);
    inoutWriter.Key(ROOT_DEPTH, "id", false);
    inoutWriter.Text(recipe.Id.GetView());
    inoutWriter.Key(ROOT_DEPTH, "revision", false);
    inoutWriter.Integer(recipe.Revision);
    if (recipe.Biomes.IsEmpty() == false)
    {
        inoutWriter.Key(ROOT_DEPTH, "biomes", false);
        inoutWriter.Raw("[");
        for (usize i = 0; i < recipe.Biomes.GetSize(); ++i)
        {
            inoutWriter.Raw(i == 0 ? "" : ",");
            inoutWriter.Indent(ENTRY_DEPTH);
            inoutWriter.Text(recipe.Biomes[i].GetView());
        }
        inoutWriter.Indent(ROOT_DEPTH);
        inoutWriter.Raw("]");
    }
    if (recipe.Fallback.IsEmpty() == false)
    {
        inoutWriter.Key(ROOT_DEPTH, "fallback", false);
        inoutWriter.Text(recipe.Fallback.GetView());
    }
    if (recipe.HasFlatAspectSuitability == true)
    {
        inoutWriter.Key(ROOT_DEPTH, "flat_aspect_suitability", false);
        inoutWriter.Number(recipe.FlatAspectSuitability);
    }
    inoutWriter.Key(ROOT_DEPTH, "constraints", false);
    inoutWriter.Raw("[");
    for (usize i = 0; i < recipe.Constraints.GetSize(); ++i)
    {
        const BiomeRegionConstraint& constraint = recipe.Constraints[i];
        inoutWriter.Raw(i == 0 ? "" : ",");
        inoutWriter.Indent(ENTRY_DEPTH);
        inoutWriter.Raw("{");
        inoutWriter.Key(MEMBER_DEPTH, "id", true);
        inoutWriter.Text(constraint.Id.GetView());
        inoutWriter.Key(MEMBER_DEPTH, "kind", false);
        inoutWriter.Text(GetBiomeConstraintKindName(constraint.Kind));
        inoutWriter.Key(MEMBER_DEPTH, "biome", false);
        inoutWriter.Text(constraint.Biome.GetView());
        inoutWriter.Key(MEMBER_DEPTH, "priority", false);
        const int64 priority = constraint.Priority;
        inoutWriter.Raw(priority < 0 ? "-" : "");
        inoutWriter.Integer(static_cast<uint64>(priority < 0 ? -priority : priority));
        inoutWriter.Key(MEMBER_DEPTH, "minimum_metres", false);
        inoutWriter.Raw("[");
        inoutWriter.Number(constraint.MinimumXMetres);
        inoutWriter.Raw(", ");
        inoutWriter.Number(constraint.MinimumZMetres);
        inoutWriter.Raw("]");
        inoutWriter.Key(MEMBER_DEPTH, "maximum_metres", false);
        inoutWriter.Raw("[");
        inoutWriter.Number(constraint.MaximumXMetres);
        inoutWriter.Raw(", ");
        inoutWriter.Number(constraint.MaximumZMetres);
        inoutWriter.Raw("]");
        inoutWriter.Indent(ENTRY_DEPTH);
        inoutWriter.Raw("}");
    }
    if (recipe.Constraints.IsEmpty() == false)
    {
        inoutWriter.Indent(ROOT_DEPTH);
    }
    inoutWriter.Raw("]");
    inoutWriter.Raw("\n}");
}
} // namespace

std::string_view GetBiomeConstraintKindName(BiomeConstraintKind kind) noexcept
{
    switch (kind)
    {
        case BiomeConstraintKind::Lock:
            return "lock";
        case BiomeConstraintKind::Exclude:
            return "exclude";
    }
    return "unknown";
}

bool TryParseBiomeConstraintKind(std::string_view name, BiomeConstraintKind& outKind) noexcept
{
    for (const BiomeConstraintKind kind : {BiomeConstraintKind::Lock, BiomeConstraintKind::Exclude})
    {
        if (GetBiomeConstraintKindName(kind) == name)
        {
            outKind = kind;
            return true;
        }
    }
    return false;
}

BiomeStatus ValidateBiomeClassificationRecipe(BorrowedView<const BiomeDefinition> definitions,
                                              const BiomeClassificationRecipe& recipe,
                                              BiomeDiagnostics& outDiagnostics) noexcept
{
    if (definitions.IsValid() == false || definitions.GetSize() > MAX_BIOME_LIBRARY_DEFINITIONS ||
        recipe.Biomes.GetSize() > MAX_BIOME_LIBRARY_DEFINITIONS || recipe.Constraints.GetSize() > MAX_BIOME_CONSTRAINTS)
    {
        return BiomeStatus::InvalidArgument;
    }
    RecipeFindings findings;
    if (IsBiomeIdentifier(recipe.Id.GetView()) == false)
    {
        findings.Report(BiomeDiagnosticCode::InvalidIdentifier,
                        "id",
                        "The recipe ID is empty or uses characters outside a-z, 0-9, '_', '.' and '-'.",
                        "Give the recipe an ID that starts with a lower-case letter.");
    }
    if (recipe.Revision == 0)
    {
        findings.Report(BiomeDiagnosticCode::InvalidValue,
                        "revision",
                        "The revision is zero.",
                        "Set the revision to at least one.");
    }
    if (definitions.IsEmpty() == true)
    {
        findings.Report(BiomeDiagnosticCode::MissingReference,
                        "biomes",
                        "The library holds no definition to classify.",
                        "Load at least one biome definition.");
    }
    for (usize i = 0; i < recipe.Biomes.GetSize(); ++i)
    {
        BiomePropertyPath path{};
        AppendBiomeText(path, "biomes[");
        AppendBiomeText(path, recipe.Biomes[i].GetView());
        AppendBiomeText(path, "]");
        CheckBiomeReference(definitions, recipe, path.GetView(), recipe.Biomes[i].GetView(), findings);
        for (usize j = 0; j < i; ++j)
        {
            if (recipe.Biomes[j].GetView() == recipe.Biomes[i].GetView())
            {
                findings.Report(BiomeDiagnosticCode::DuplicateIdentifier,
                                path.GetView(),
                                "The biome is enabled twice.",
                                "Remove the repeated entry.");
                break;
            }
        }
    }
    if (recipe.Fallback.IsEmpty() == false)
    {
        CheckBiomeReference(definitions, recipe, "fallback", recipe.Fallback.GetView(), findings);
    }
    if (recipe.HasFlatAspectSuitability == true)
    {
        // The negated comparison also rejects a non-finite number.
        const bool isInRange = recipe.FlatAspectSuitability >= 0 && recipe.FlatAspectSuitability <= 1;
        if (isInRange == false)
        {
            findings.Report(BiomeDiagnosticCode::InvalidValue,
                            "flat_aspect_suitability",
                            "The suitability lies outside [0, 1].",
                            "Use 0 to keep aspect rules off flat ground or 1 to ignore aspect there.");
        }
    }
    else if (HasEnabledAspectCurve(definitions, recipe) == true)
    {
        findings.Report(BiomeDiagnosticCode::InvalidValue,
                        "flat_aspect_suitability",
                        "An enabled biome reads terrain.aspect, which flat ground does not define.",
                        "Add flat_aspect_suitability: 0 keeps aspect rules off flat ground, 1 ignores aspect there.");
    }
    for (usize i = 0; i < recipe.Constraints.GetSize(); ++i)
    {
        CheckConstraint(definitions, recipe, i, findings);
    }
    return findings.Finish(outDiagnostics);
}

BiomeStatus TryReadBiomeRecipeSource(std::string_view text,
                                     BiomeClassificationRecipe& outRecipe,
                                     BiomeSourceReport& outReport) noexcept
{
    outReport = {};
    SourceFailure failure(outReport);
    parsing::JsonDocument document;
    BiomeStatus status = ReadDocument(text, MAX_BIOME_SOURCE_BYTES, document, failure);
    if (status == BiomeStatus::Success)
    {
        status =
            ReadSchema(document.Root(), BIOME_RECIPE_SCHEMA_VERSION, BIOME_RECIPE_SCHEMA_VERSION, failure, outReport);
    }
    const JsonValue root = document.Root();
    const PathBuffer rootPath{};
    if (status == BiomeStatus::Success)
    {
        status =
            CheckMembers(root,
                         {"schema", "id", "revision", "biomes", "fallback", "flat_aspect_suitability", "constraints"},
                         rootPath,
                         failure);
    }
    BiomeClassificationRecipe recipe;
    if (status == BiomeStatus::Success)
    {
        status = ReadBoundedText(root.Get("id"), MakePath(rootPath, "id"), true, failure, recipe.Id);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadUnsigned(root.Get("revision"), MakePath(rootPath, "revision"), 1, failure, recipe.Revision);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadSet(root.Get("biomes"),
                         MakePath(rootPath, "biomes"),
                         MAX_BIOME_LIBRARY_DEFINITIONS,
                         failure,
                         [&](JsonValue value, const PathBuffer& path) {
                             BiomeIdentifier biome{};
                             const BiomeStatus entryStatus = ReadBoundedText(value, path, true, failure, biome);
                             if (entryStatus == BiomeStatus::Success && recipe.Biomes.TryAdd(biome) == false)
                             {
                                 return BiomeStatus::AllocationFailed;
                             }
                             return entryStatus;
                         });
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadBoundedText(root.Get("fallback"), MakePath(rootPath, "fallback"), false, failure, recipe.Fallback);
    }
    if (status == BiomeStatus::Success)
    {
        const JsonValue flat = root.Get("flat_aspect_suitability");
        recipe.HasFlatAspectSuitability = flat.Valid();
        status =
            ReadNumber(flat, MakePath(rootPath, "flat_aspect_suitability"), 1, failure, recipe.FlatAspectSuitability);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadSet(root.Get("constraints"),
                         MakePath(rootPath, "constraints"),
                         MAX_BIOME_CONSTRAINTS,
                         failure,
                         [&](JsonValue value, const PathBuffer& path) {
                             BiomeRegionConstraint constraint{};
                             const BiomeStatus entryStatus = ReadConstraint(value, path, failure, constraint);
                             if (entryStatus == BiomeStatus::Success && recipe.Constraints.TryAdd(constraint) == false)
                             {
                                 return BiomeStatus::AllocationFailed;
                             }
                             return entryStatus;
                         });
    }
    if (status == BiomeStatus::Success)
    {
        outRecipe = foundation::Move(recipe);
    }
    return status;
}

BiomeStatus TryWriteBiomeRecipeSource(const BiomeClassificationRecipe& recipe,
                                      foundation::Array<uint8>& outBytes) noexcept
{
    BiomeClassificationRecipe canonical;
    canonical.Id = recipe.Id;
    canonical.Revision = recipe.Revision;
    canonical.Fallback = recipe.Fallback;
    canonical.HasFlatAspectSuitability = recipe.HasFlatAspectSuitability;
    canonical.FlatAspectSuitability = recipe.FlatAspectSuitability;
    if (canonical.Biomes.TryAddRange({recipe.Biomes.GetData(), recipe.Biomes.GetSize()}) == false ||
        canonical.Constraints.TryAddRange({recipe.Constraints.GetData(), recipe.Constraints.GetSize()}) == false)
    {
        return BiomeStatus::AllocationFailed;
    }
    foundation::Sort(canonical.Biomes.GetData(), canonical.Biomes.GetSize(), IsIdentifierBefore);
    foundation::Sort(canonical.Constraints.GetData(),
                     canonical.Constraints.GetSize(),
                     [](const BiomeRegionConstraint& left, const BiomeRegionConstraint& right) {
                         return IsIdentifierBefore(left.Id, right.Id);
                     });
    return TryWriteCanonical([&canonical](CanonicalWriter& inoutWriter) { WriteRecipe(canonical, inoutWriter); },
                             outBytes);
}
} // namespace ludus::content::procedural
