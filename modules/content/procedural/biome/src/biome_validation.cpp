// EG1 validation: every finding names its definition or binding, the offending property and a compatible repair.
// Findings are independent of authoring order: duplicates keep the canonically first entry and the result is sorted.
#include <ludus/content/procedural/biome/biome_definition.h>

#include "internal/biome_domain.h"
#include "internal/biome_order.h"
#include "internal/biome_text.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <span>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
using foundation::BorrowedView;

/// A name within this edit distance of a typed reference is offered as its replacement.
constexpr usize MAX_SUGGESTION_DISTANCE = 3;
/// Text of a shortest round-trip number, including the writer's final newline.
constexpr usize NUMBER_TEXT_BYTES = 40;
/// Most numbered suffixes tried when making a duplicate identifier unique.
constexpr uint32 MAX_RENAME_SUFFIX = 999;
/// Separator of a generated suffix.
constexpr std::string_view RENAME_SEPARATOR = "_";

using PathBuffer = BiomePropertyPath;

class DiagnosticSink final
{
public:
    explicit DiagnosticSink(BiomeDiagnostics& inoutDiagnostics) noexcept : mDiagnostics(inoutDiagnostics) {}

    void Report(const BiomeDiagnostic& diagnostic) noexcept
    {
        if (mDiagnostics.Items.GetSize() >= MAX_BIOME_DIAGNOSTICS)
        {
            ++mDiagnostics.OmittedCount;
            return;
        }
        if (mDiagnostics.Items.TryAdd(diagnostic) == false)
        {
            mHasFailed = true;
        }
    }

    [[nodiscard]] bool HasFailed() const noexcept
    {
        return mHasFailed;
    }

private:
    BiomeDiagnostics& mDiagnostics;
    bool mHasFailed = false;
};

[[nodiscard]] float64 ClampToRange(float64 value, float64 minimum, float64 maximum, float64 fallback) noexcept
{
    return math::IsFinite(value) == true ? math::Clamp(value, minimum, maximum) : fallback;
}

/// Levenshtein distance of two identifiers, bounded by the identifier capacity.
[[nodiscard]] usize GetEditDistance(std::string_view left, std::string_view right) noexcept
{
    if (left.size() > MAX_BIOME_IDENTIFIER_BYTES || right.size() > MAX_BIOME_IDENTIFIER_BYTES)
    {
        return BIOME_NO_INDEX;
    }
    foundation::StaticArray<usize, MAX_BIOME_IDENTIFIER_BYTES + 1> previous{};
    foundation::StaticArray<usize, MAX_BIOME_IDENTIFIER_BYTES + 1> current{};
    for (usize j = 0; j <= right.size(); ++j)
    {
        previous[j] = j;
    }
    for (usize i = 1; i <= left.size(); ++i)
    {
        current[0] = i;
        for (usize j = 1; j <= right.size(); ++j)
        {
            const usize substitution = previous[j - 1] + (left[i - 1] == right[j - 1] ? 0 : 1);
            current[j] = math::Min(math::Min(previous[j] + 1, current[j - 1] + 1), substitution);
        }
        previous = current;
    }
    return previous[right.size()];
}

/// The closest candidate within MAX_SUGGESTION_DISTANCE, ties broken by name; empty when none is close.
class NearestName final
{
public:
    explicit NearestName(std::string_view target) noexcept : mTarget(target) {}

    void Consider(std::string_view candidate) noexcept
    {
        if (candidate.empty() == true || candidate == mTarget)
        {
            return;
        }
        const usize distance = GetEditDistance(mTarget, candidate);
        if (distance > MAX_SUGGESTION_DISTANCE)
        {
            return;
        }
        if (mBest.IsEmpty() == true || distance < mDistance || (distance == mDistance && candidate < mBest.GetView()))
        {
            const foundation::StringStatus status = mBest.TryAssign(candidate);
            static_cast<void>(status);
            mDistance = distance;
        }
    }

    [[nodiscard]] std::string_view GetBest() const& noexcept
    {
        return mBest.GetView();
    }

private:
    std::string_view mTarget;
    BiomeIdentifier mBest{};
    usize mDistance = BIOME_NO_INDEX;
};

/// A valid identifier close to text: lowercase, unsupported characters replaced by '_', a leading letter.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the text precedes its fallback.
[[nodiscard]] BiomeIdentifier MakeIdentifier(std::string_view text, std::string_view fallback) noexcept
{
    BiomeIdentifier result{};
    for (const char character : text)
    {
        if (result.GetSize() == MAX_BIOME_IDENTIFIER_BYTES)
        {
            break;
        }
        char mapped = character;
        if (mapped >= 'A' && mapped <= 'Z')
        {
            mapped = static_cast<char>(mapped - 'A' + 'a');
        }
        const bool isLetter = mapped >= 'a' && mapped <= 'z';
        const bool isDigit = mapped >= '0' && mapped <= '9';
        if (isLetter == false && isDigit == false && mapped != '.' && mapped != '-')
        {
            mapped = '_';
        }
        if (result.IsEmpty() == true && isLetter == false)
        {
            AppendBiomeText(result, fallback);
            AppendBiomeText(result, RENAME_SEPARATOR);
        }
        AppendBiomeText(result, std::string_view(&mapped, 1));
    }
    if (result.IsEmpty() == true)
    {
        AppendBiomeText(result, fallback);
    }
    return result;
}

/// The first "<base>_<n>" not yet taken.
template <typename IsTakenType>
[[nodiscard]] BiomeIdentifier MakeUniqueIdentifier(std::string_view base, const IsTakenType& isTaken) noexcept
{
    for (uint32 suffix = 2; suffix <= MAX_RENAME_SUFFIX; ++suffix)
    {
        BiomeMessageBuffer digits{};
        AppendBiomeUnsigned(digits, suffix);
        const usize room = MAX_BIOME_IDENTIFIER_BYTES - RENAME_SEPARATOR.size() - digits.GetSize();
        BiomeIdentifier candidate{};
        AppendBiomeText(candidate, base.substr(0, base.size() < room ? base.size() : room));
        AppendBiomeText(candidate, RENAME_SEPARATOR);
        AppendBiomeText(candidate, digits.GetView());
        if (isTaken(candidate.GetView()) == false)
        {
            return candidate;
        }
    }
    return {};
}

void SetReplacement(BiomeRepair& outRepair, std::string_view text) noexcept
{
    const bool isSet = outRepair.Replacement.Set(text);
    static_cast<void>(isSet);
}

[[nodiscard]] BiomeDiagnostic
MakeDiagnostic(BiomeDiagnosticCode code, BiomePropertyKind target, std::string_view biome, usize element) noexcept
{
    BiomeDiagnostic diagnostic{};
    diagnostic.Code = code;
    diagnostic.Target = target;
    const foundation::StringStatus status = diagnostic.Biome.TryAssign(biome.substr(0, MAX_BIOME_IDENTIFIER_BYTES));
    static_cast<void>(status);
    diagnostic.Element = element;
    return diagnostic;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the parts are path segments in reading order.
void SetPath(BiomeDiagnostic& inoutDiagnostic,
             std::string_view first,
             std::string_view second = {},
             std::string_view third = {},
             std::string_view fourth = {}) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    PathBuffer path{};
    AppendBiomeText(path, first);
    AppendBiomeText(path, second);
    AppendBiomeText(path, third);
    AppendBiomeText(path, fourth);
    inoutDiagnostic.Property = path;
}

void SetRepair(BiomeDiagnostic& inoutDiagnostic,
               BiomeRepairKind kind,
               bool isConfirmationRequired,
               std::string_view replacement,
               const BiomeMessageBuffer& description) noexcept
{
    inoutDiagnostic.Repair.Kind = kind;
    inoutDiagnostic.Repair.IsConfirmationRequired = isConfirmationRequired;
    SetReplacement(inoutDiagnostic.Repair, replacement);
    SetBiomeMessage(inoutDiagnostic.Repair.Description, description);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the parts are message segments in reading order.
[[nodiscard]] BiomeMessageBuffer Describe(std::string_view first,
                                          std::string_view second = {},
                                          std::string_view third = {},
                                          std::string_view fourth = {},
                                          std::string_view fifth = {}) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    BiomeMessageBuffer text{};
    AppendBiomeText(text, first);
    AppendBiomeText(text, second);
    AppendBiomeText(text, third);
    AppendBiomeText(text, fourth);
    AppendBiomeText(text, fifth);
    return text;
}

[[nodiscard]] usize FindDefinition(BorrowedView<const BiomeDefinition> definitions, std::string_view id) noexcept
{
    for (usize i = 0; i < definitions.GetSize(); ++i)
    {
        if (definitions[i].Id.GetView() == id)
        {
            return i;
        }
    }
    return BIOME_NO_INDEX;
}

/// Whether entry index is a later duplicate: another entry with an equal key orders canonically before it.
template <typename ElementType, typename KeyEqualType, typename BeforeType>
[[nodiscard]] bool IsLaterDuplicate(BorrowedView<const ElementType> entries,
                                    usize index,
                                    const KeyEqualType& isSameKey,
                                    const BeforeType& isBefore) noexcept
{
    for (usize other = 0; other < entries.GetSize(); ++other)
    {
        if (other == index || isSameKey(entries[other], entries[index]) == false)
        {
            continue;
        }
        const bool isOtherFirst = isBefore(entries[other], entries[index]) == true ||
                                  (isBefore(entries[index], entries[other]) == false && other < index);
        if (isOtherFirst == true)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsChannelNameKnown(EnvironmentFieldChannel channel) noexcept
{
    return static_cast<usize>(channel) < ENVIRONMENT_FIELD_CHANNEL_COUNT;
}

class LibraryValidator final
{
public:
    LibraryValidator(BorrowedView<const BiomeDefinition> definitions, DiagnosticSink& inoutSink) noexcept
        : mDefinitions(definitions), mSink(inoutSink)
    {
    }

    void ValidateAll() noexcept
    {
        for (usize i = 0; i < mDefinitions.GetSize(); ++i)
        {
            validateDefinition(i);
        }
    }

private:
    void validateDefinition(usize index) noexcept
    {
        const BiomeDefinition& definition = mDefinitions[index];
        const std::string_view id = definition.Id.GetView();
        if (IsBiomeIdentifier(id) == false)
        {
            BiomeDiagnostic diagnostic =
                MakeDiagnostic(BiomeDiagnosticCode::InvalidIdentifier, BiomePropertyKind::Id, id, index);
            SetPath(diagnostic, "id");
            const BiomeIdentifier replacement = MakeIdentifier(id, "biome");
            SetBiomeMessage(diagnostic.Message,
                            Describe("Biome ID '",
                                     id,
                                     "' must start with a lowercase letter and use only a-z, 0-9, ",
                                     "'_', '.' and '-' (at most 64 bytes)."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RenameIdentifier,
                      true,
                      replacement.GetView(),
                      Describe("Rename the biome to '", replacement.GetView(), "'; palettes must use the new ID."));
            mSink.Report(diagnostic);
        }
        else if (IsLaterDuplicate(
                     mDefinitions,
                     index,
                     [](const BiomeDefinition& left, const BiomeDefinition& right) {
                         return left.Id.GetView() == right.Id.GetView();
                     },
                     [](const BiomeDefinition& left, const BiomeDefinition& right) {
                         return GenerationDigestLess{}(ComputeBiomeDefinitionDigest(left),
                                                       ComputeBiomeDefinitionDigest(right));
                     }) == true)
        {
            BiomeDiagnostic diagnostic =
                MakeDiagnostic(BiomeDiagnosticCode::DuplicateIdentifier, BiomePropertyKind::Definition, id, index);
            SetPath(diagnostic, "id");
            const BiomeIdentifier replacement = MakeUniqueIdentifier(id, [this](std::string_view candidate) {
                return FindDefinition(mDefinitions, candidate) != BIOME_NO_INDEX;
            });
            SetBiomeMessage(diagnostic.Message,
                            Describe("Two definitions use biome ID '", id, "'; each ID must be unique in a library."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RenameIdentifier,
                      true,
                      replacement.GetView(),
                      Describe("Rename this copy to '", replacement.GetView(), "'."));
            mSink.Report(diagnostic);
        }
        if (definition.Revision == 0)
        {
            BiomeDiagnostic diagnostic =
                MakeDiagnostic(BiomeDiagnosticCode::InvalidValue, BiomePropertyKind::Revision, id, index);
            SetPath(diagnostic, "revision");
            SetBiomeMessage(diagnostic.Message, Describe("Revision 0 is invalid; revisions start at 1."));
            SetRepair(diagnostic, BiomeRepairKind::ClampValue, true, "1", Describe("Set the revision to 1."));
            mSink.Report(diagnostic);
        }
        validateNumber(index, BiomePropertyKind::Weight, "weight", definition.Weight, MAX_BIOME_WEIGHT);
        validateNumber(index,
                       BiomePropertyKind::TransitionWidth,
                       "transition_width_metres",
                       definition.TransitionWidthMetres,
                       MAX_BIOME_TRANSITION_WIDTH_METRES);
        validateBase(index);
        for (usize item = 0; item < definition.Suitability.GetSize(); ++item)
        {
            validateCurve(index, item);
        }
        for (usize item = 0; item < definition.Transitions.GetSize(); ++item)
        {
            validateTransition(index, item);
        }
        for (usize item = 0; item < definition.Slots.GetSize(); ++item)
        {
            validateSlot(index, item);
        }
        for (usize item = 0; item < definition.Seasons.GetSize(); ++item)
        {
            validateSeason(index, item);
        }
    }

    void validateNumber(usize index,
                        BiomePropertyKind target,
                        std::string_view name,
                        float64 value,
                        float64 maximum) noexcept
    {
        if (math::IsFinite(value) == true && value >= 0 && value <= maximum)
        {
            return;
        }
        const BiomeDefinition& definition = mDefinitions[index];
        BiomeDiagnostic diagnostic =
            MakeDiagnostic(BiomeDiagnosticCode::InvalidValue, target, definition.Id.GetView(), index);
        SetPath(diagnostic, name);
        BiomeMessageBuffer message = Describe("'", name, "' is ");
        AppendBiomeNumber(message, value);
        AppendBiomeText(message, "; it must lie in [0, ");
        AppendBiomeNumber(message, maximum);
        AppendBiomeText(message, "].");
        SetBiomeMessage(diagnostic.Message, message);
        const float64 replacement = ClampToRange(value, 0, maximum, target == BiomePropertyKind::Weight ? 1.0 : 0.0);
        BiomeMessageBuffer replacementText{};
        AppendBiomeNumber(replacementText, replacement);
        SetRepair(diagnostic,
                  BiomeRepairKind::ClampValue,
                  true,
                  replacementText.GetView(),
                  Describe("Set '", name, "' to ", replacementText.GetView(), "."));
        mSink.Report(diagnostic);
    }

    void validateBase(usize index) noexcept
    {
        const BiomeDefinition& definition = mDefinitions[index];
        const std::string_view id = definition.Id.GetView();
        const std::string_view base = definition.Base.GetView();
        if (base.empty() == true)
        {
            return;
        }
        BiomeDiagnostic diagnostic =
            MakeDiagnostic(BiomeDiagnosticCode::MissingReference, BiomePropertyKind::Base, id, index);
        SetPath(diagnostic, "base");
        const usize baseIndex = FindDefinition(mDefinitions, base);
        if (baseIndex == BIOME_NO_INDEX)
        {
            NearestName nearest(base);
            for (const BiomeDefinition& candidate : mDefinitions)
            {
                if (candidate.Id.GetView() != id)
                {
                    nearest.Consider(candidate.Id.GetView());
                }
            }
            SetBiomeMessage(diagnostic.Message, Describe("Base '", base, "' is not in the biome library."));
            if (nearest.GetBest().empty() == false)
            {
                SetRepair(diagnostic,
                          BiomeRepairKind::SetReference,
                          true,
                          nearest.GetBest(),
                          Describe("Change the base to '", nearest.GetBest(), "'."));
            }
            else
            {
                SetRepair(diagnostic,
                          BiomeRepairKind::ClearBase,
                          true,
                          {},
                          Describe("Remove the base; the definition keeps only its own curves, slots and seasons."));
            }
            mSink.Report(diagnostic);
            return;
        }
        // Walk the chain; it is a cycle when it returns to this definition.
        BiomeMessageBuffer chain = Describe(id);
        usize current = baseIndex;
        for (usize step = 0; step <= mDefinitions.GetSize() && current != BIOME_NO_INDEX; ++step)
        {
            AppendBiomeText(chain, " -> ");
            AppendBiomeText(chain, mDefinitions[current].Id.GetView());
            if (current == index)
            {
                diagnostic.Code = BiomeDiagnosticCode::DependencyCycle;
                BiomeMessageBuffer message = Describe("Base definitions form a cycle: ");
                AppendBiomeText(message, chain.GetView());
                AppendBiomeText(message, ".");
                SetBiomeMessage(diagnostic.Message, message);
                SetRepair(diagnostic,
                          BiomeRepairKind::ClearBase,
                          true,
                          {},
                          Describe("Remove base '", base, "' from '", id, "' to break the cycle."));
                mSink.Report(diagnostic);
                return;
            }
            const std::string_view next = mDefinitions[current].Base.GetView();
            current = next.empty() == true ? BIOME_NO_INDEX : FindDefinition(mDefinitions, next);
        }
    }

    void validateCurve(usize index, usize item) noexcept
    {
        const BiomeDefinition& definition = mDefinitions[index];
        const std::string_view id = definition.Id.GetView();
        const BiomeSuitabilityCurve& curve = definition.Suitability[item];
        if (IsChannelNameKnown(curve.Channel) == false)
        {
            return;
        }
        const std::string_view field = GetEnvironmentFieldChannelName(curve.Channel);
        const BorrowedView<const BiomeSuitabilityCurve> curves{definition.Suitability.GetData(),
                                                               definition.Suitability.GetSize()};
        BiomeDiagnostic diagnostic =
            MakeDiagnostic(BiomeDiagnosticCode::DuplicateIdentifier, BiomePropertyKind::Curve, id, index);
        diagnostic.Item = item;
        SetPath(diagnostic, "suitability[", field, "]");
        if (IsLaterDuplicate(
                curves,
                item,
                [](const BiomeSuitabilityCurve& left, const BiomeSuitabilityCurve& right) {
                    return left.Channel == right.Channel;
                },
                IsCurveBefore) == true)
        {
            SetBiomeMessage(diagnostic.Message, Describe("Two curves read ", field, "; keep one curve per field."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RemoveEntry,
                      true,
                      {},
                      Describe("Remove this duplicate curve over ", field, "."));
            mSink.Report(diagnostic);
            return;
        }
        const EnvironmentFieldUnits dimension = GetEnvironmentFieldChannelUnits(curve.Channel);
        BiomeCurveUnits canonical = BiomeCurveUnits::Metres;
        if (TryGetBiomeCanonicalCurveUnits(dimension, canonical) == false)
        {
            diagnostic.Code = BiomeDiagnosticCode::IncompatibleUnits;
            SetBiomeMessage(diagnostic.Message,
                            Describe(field,
                                     " holds categorical flow directions; suitability needs a continuous field ",
                                     "such as terrain.drainage_accumulation or terrain.wetness."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RemoveEntry,
                      true,
                      {},
                      Describe("Remove the curve over ", field, "."));
            mSink.Report(diagnostic);
            return;
        }
        if (IsBiomeCurveUnitsCompatible(curve.Channel, curve.Units) == false)
        {
            diagnostic.Code = BiomeDiagnosticCode::IncompatibleUnits;
            diagnostic.Target = BiomePropertyKind::CurveUnits;
            SetPath(diagnostic, "suitability[", field, "].units");
            const std::string_view canonicalName = GetBiomeCurveUnitsName(canonical);
            BiomeMessageBuffer message =
                Describe("Units '", GetBiomeCurveUnitsName(curve.Units), "' cannot measure ", field, ", which is in '");
            AppendBiomeText(message, canonicalName);
            AppendBiomeText(message, "'");
            appendCompatibleFields(message, curve.Units);
            AppendBiomeText(message, ".");
            SetBiomeMessage(diagnostic.Message, message);
            BiomeMessageBuffer description = Describe("Set the units to '", canonicalName, "' and check the ");
            AppendBiomeUnsigned(description, curve.Points.GetSize());
            AppendBiomeText(description, " point values, which are kept unchanged.");
            SetRepair(diagnostic, BiomeRepairKind::ConvertUnits, true, canonicalName, description);
            mSink.Report(diagnostic);
        }
        validatePoints(index, item, field);
    }

    void appendCompatibleFields(BiomeMessageBuffer& inoutMessage, BiomeCurveUnits units) noexcept
    {
        usize listed = 0;
        for (usize channelIndex = 0; channelIndex < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++channelIndex)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(channelIndex);
            if (IsBiomeCurveUnitsCompatible(channel, units) == false)
            {
                continue;
            }
            AppendBiomeText(inoutMessage, listed == 0 ? "; these units fit " : ", ");
            AppendBiomeText(inoutMessage, GetEnvironmentFieldChannelName(channel));
            ++listed;
        }
    }

    void validatePoints(usize index, usize item, std::string_view field) noexcept
    {
        const BiomeDefinition& definition = mDefinitions[index];
        const std::string_view id = definition.Id.GetView();
        const BiomeSuitabilityCurve& curve = definition.Suitability[item];
        const usize count = curve.Points.GetSize();
        BiomeDiagnostic curveDiagnostic =
            MakeDiagnostic(BiomeDiagnosticCode::InvalidCurve, BiomePropertyKind::CurvePoints, id, index);
        curveDiagnostic.Item = item;
        SetPath(curveDiagnostic, "suitability[", field, "].points");
        if (count < 2)
        {
            BiomeMessageBuffer message = Describe("The curve over ", field, " has ");
            AppendBiomeUnsigned(message, count);
            AppendBiomeText(message, " point(s); a curve needs at least 2.");
            SetBiomeMessage(curveDiagnostic.Message, message);
            curveDiagnostic.Target = BiomePropertyKind::Curve;
            SetPath(curveDiagnostic, "suitability[", field, "]");
            SetRepair(curveDiagnostic,
                      BiomeRepairKind::RemoveEntry,
                      true,
                      {},
                      Describe("Remove the curve over ", field, "; add it again with two or more points."));
            mSink.Report(curveDiagnostic);
            return;
        }
        const ValueDomain domain = GetValueDomain(curve.Units);
        bool isOrdered = true;
        bool hasSuitability = false;
        for (usize point = 0; point < count; ++point)
        {
            const BiomeCurvePoint& entry = curve.Points[point];
            BiomeMessageBuffer pointIndex{};
            AppendBiomeUnsigned(pointIndex, point);
            if (math::IsFinite(entry.Value) == false || IsInDomain(domain, entry.Value) == false)
            {
                reportPointValue(index, item, point, field, pointIndex.GetView(), domain);
            }
            if (math::IsFinite(entry.Suitability) == false || entry.Suitability < 0 || entry.Suitability > 1)
            {
                BiomeDiagnostic diagnostic = MakeDiagnostic(BiomeDiagnosticCode::InvalidCurve,
                                                            BiomePropertyKind::CurvePointSuitability,
                                                            id,
                                                            index);
                diagnostic.Item = item;
                diagnostic.SubItem = point;
                SetPath(diagnostic, "suitability[", field, "].points[", pointIndex.GetView());
                AppendBiomeText(diagnostic.Property, "].suitability");
                BiomeMessageBuffer message = Describe("Suitability ");
                AppendBiomeNumber(message, entry.Suitability);
                AppendBiomeText(message, " must lie in [0, 1].");
                SetBiomeMessage(diagnostic.Message, message);
                const float64 clamped = ClampToRange(entry.Suitability, 0, 1, 0);
                BiomeMessageBuffer replacement{};
                AppendBiomeNumber(replacement, clamped);
                SetRepair(diagnostic,
                          BiomeRepairKind::ClampValue,
                          true,
                          replacement.GetView(),
                          Describe("Set the suitability to ", replacement.GetView(), "."));
                mSink.Report(diagnostic);
            }
            else if (entry.Suitability > 0)
            {
                hasSuitability = true;
            }
            if (point > 0 && curve.Points[point - 1].Value > entry.Value)
            {
                isOrdered = false;
            }
        }
        if (isOrdered == false)
        {
            SetBiomeMessage(curveDiagnostic.Message,
                            Describe("Points of the curve over ", field, " must ascend by value."));
            SetRepair(curveDiagnostic,
                      BiomeRepairKind::SortCurvePoints,
                      false,
                      {},
                      Describe("Order the points by value; no value changes."));
            mSink.Report(curveDiagnostic);
            return;
        }
        for (usize point = 2; point < count; ++point)
        {
            if (curve.Points[point].Value == curve.Points[point - 2].Value)
            {
                BiomeDiagnostic diagnostic =
                    MakeDiagnostic(BiomeDiagnosticCode::InvalidCurve, BiomePropertyKind::CurvePointValue, id, index);
                diagnostic.Item = item;
                diagnostic.SubItem = point;
                BiomeMessageBuffer pointIndex{};
                AppendBiomeUnsigned(pointIndex, point);
                SetPath(diagnostic, "suitability[", field, "].points[", pointIndex.GetView());
                AppendBiomeText(diagnostic.Property, "]");
                BiomeMessageBuffer message = Describe("Three points share value ");
                AppendBiomeNumber(message, curve.Points[point].Value);
                AppendBiomeText(message, "; a step uses exactly two.");
                SetBiomeMessage(diagnostic.Message, message);
                SetRepair(diagnostic,
                          BiomeRepairKind::RemoveEntry,
                          true,
                          {},
                          Describe("Remove point ", pointIndex.GetView(), "."));
                mSink.Report(diagnostic);
            }
        }
        if (hasSuitability == false)
        {
            curveDiagnostic.Repair = {};
            SetBiomeMessage(curveDiagnostic.Message,
                            Describe("Every point of the curve over ",
                                     field,
                                     " has suitability 0, so the biome can never be chosen."));
            SetBiomeMessage(curveDiagnostic.Repair.Description,
                            Describe("Raise the suitability of the points where the biome belongs."));
            mSink.Report(curveDiagnostic);
        }
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): definition, curve and point indices, outer to inner.
    void reportPointValue(usize index,
                          usize item,
                          usize point,
                          std::string_view field,
                          std::string_view pointIndex,
                          const ValueDomain& domain) noexcept
    {
        const BiomeDefinition& definition = mDefinitions[index];
        const BiomeSuitabilityCurve& curve = definition.Suitability[item];
        BiomeDiagnostic diagnostic = MakeDiagnostic(BiomeDiagnosticCode::InvalidValue,
                                                    BiomePropertyKind::CurvePointValue,
                                                    definition.Id.GetView(),
                                                    index);
        diagnostic.Item = item;
        diagnostic.SubItem = point;
        SetPath(diagnostic, "suitability[", field, "].points[", pointIndex);
        AppendBiomeText(diagnostic.Property, "].value");
        BiomeMessageBuffer message = Describe("Value ");
        AppendBiomeNumber(message, curve.Points[point].Value);
        AppendBiomeText(message, " lies outside ");
        AppendBiomeText(message, domain.HasMinimum == true ? "[" : "(-inf");
        if (domain.HasMinimum == true)
        {
            AppendBiomeNumber(message, domain.Minimum);
        }
        AppendBiomeText(message, ", ");
        if (domain.HasMaximum == true)
        {
            AppendBiomeNumber(message, domain.Maximum);
        }
        AppendBiomeText(message, domain.HasMaximum == true ? "]" : "inf)");
        AppendBiomeText(message, " for units '");
        AppendBiomeText(message, GetBiomeCurveUnitsName(curve.Units));
        AppendBiomeText(message, "'.");
        SetBiomeMessage(diagnostic.Message, message);
        BiomeMessageBuffer replacement{};
        AppendBiomeNumber(replacement, ClampToDomain(domain, curve.Points[point].Value));
        SetRepair(diagnostic,
                  BiomeRepairKind::ClampValue,
                  true,
                  replacement.GetView(),
                  Describe("Set the value to ", replacement.GetView(), "."));
        mSink.Report(diagnostic);
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): definition index, then transition index.
    void validateTransition(usize index, usize item) noexcept
    {
        const BiomeDefinition& definition = mDefinitions[index];
        const std::string_view id = definition.Id.GetView();
        const BiomeTransition& transition = definition.Transitions[item];
        const std::string_view neighbour = transition.Neighbour.GetView();
        BiomeDiagnostic diagnostic =
            MakeDiagnostic(BiomeDiagnosticCode::DuplicateIdentifier, BiomePropertyKind::Transition, id, index);
        diagnostic.Item = item;
        SetPath(diagnostic, "transitions[", neighbour, "]");
        const BorrowedView<const BiomeTransition> transitions{definition.Transitions.GetData(),
                                                              definition.Transitions.GetSize()};
        if (IsLaterDuplicate(
                transitions,
                item,
                [](const BiomeTransition& left, const BiomeTransition& right) {
                    return left.Neighbour.GetView() == right.Neighbour.GetView();
                },
                IsTransitionBefore) == true)
        {
            SetBiomeMessage(diagnostic.Message, Describe("Neighbour '", neighbour, "' is listed twice."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RemoveEntry,
                      true,
                      {},
                      Describe("Remove this duplicate transition to '", neighbour, "'."));
            mSink.Report(diagnostic);
            return;
        }
        if (neighbour == id)
        {
            diagnostic.Code = BiomeDiagnosticCode::InvalidValue;
            SetBiomeMessage(diagnostic.Message, Describe("A biome cannot list itself as a neighbour."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RemoveEntry,
                      true,
                      {},
                      Describe("Remove the transition to '", neighbour, "'."));
            mSink.Report(diagnostic);
        }
        else if (FindDefinition(mDefinitions, neighbour) == BIOME_NO_INDEX)
        {
            diagnostic.Code = IsBiomeIdentifier(neighbour) == true ? BiomeDiagnosticCode::MissingReference
                                                                   : BiomeDiagnosticCode::InvalidIdentifier;
            NearestName nearest(neighbour);
            for (const BiomeDefinition& candidate : mDefinitions)
            {
                if (candidate.Id.GetView() != id)
                {
                    nearest.Consider(candidate.Id.GetView());
                }
            }
            SetBiomeMessage(diagnostic.Message, Describe("Neighbour '", neighbour, "' is not in the biome library."));
            if (nearest.GetBest().empty() == false)
            {
                diagnostic.Target = BiomePropertyKind::Transition;
                SetRepair(diagnostic,
                          BiomeRepairKind::SetReference,
                          true,
                          nearest.GetBest(),
                          Describe("Change the neighbour to '", nearest.GetBest(), "'."));
            }
            else
            {
                SetRepair(diagnostic,
                          BiomeRepairKind::RemoveEntry,
                          true,
                          {},
                          Describe("Remove the transition to '", neighbour, "'."));
            }
            mSink.Report(diagnostic);
        }
        if (math::IsFinite(transition.WidthMetres) == false || transition.WidthMetres < 0 ||
            transition.WidthMetres > MAX_BIOME_TRANSITION_WIDTH_METRES)
        {
            BiomeDiagnostic width =
                MakeDiagnostic(BiomeDiagnosticCode::InvalidValue, BiomePropertyKind::TransitionWidthEntry, id, index);
            width.Item = item;
            SetPath(width, "transitions[", neighbour, "].width_metres");
            BiomeMessageBuffer message = Describe("Width ");
            AppendBiomeNumber(message, transition.WidthMetres);
            AppendBiomeText(message, " m must lie in [0, ");
            AppendBiomeNumber(message, MAX_BIOME_TRANSITION_WIDTH_METRES);
            AppendBiomeText(message, "] m.");
            SetBiomeMessage(width.Message, message);
            BiomeMessageBuffer replacement{};
            AppendBiomeNumber(replacement,
                              ClampToRange(transition.WidthMetres, 0, MAX_BIOME_TRANSITION_WIDTH_METRES, 0));
            SetRepair(width,
                      BiomeRepairKind::ClampValue,
                      true,
                      replacement.GetView(),
                      Describe("Set the width to ", replacement.GetView(), " m."));
            mSink.Report(width);
        }
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): definition index, then slot index.
    void validateSlot(usize index, usize item) noexcept
    {
        const BiomeDefinition& definition = mDefinitions[index];
        const std::string_view id = definition.Id.GetView();
        const BiomePaletteSlot& slot = definition.Slots[item];
        const std::string_view slotId = slot.Id.GetView();
        BiomeDiagnostic diagnostic =
            MakeDiagnostic(BiomeDiagnosticCode::InvalidIdentifier, BiomePropertyKind::Slot, id, index);
        diagnostic.Item = item;
        const foundation::StringStatus status = diagnostic.Slot.TryAssign(slotId);
        static_cast<void>(status);
        SetPath(diagnostic, "slots[", slotId, "]");
        const auto isSlotTaken = [&definition](std::string_view candidate) { // ludus-style: inferred-type: closure
            for (const BiomePaletteSlot& existing : definition.Slots)
            {
                if (existing.Id.GetView() == candidate)
                {
                    return true;
                }
            }
            return false;
        };
        const BorrowedView<const BiomePaletteSlot> slots{definition.Slots.GetData(), definition.Slots.GetSize()};
        if (IsBiomeIdentifier(slotId) == false)
        {
            const BiomeIdentifier replacement = MakeIdentifier(slotId, "slot");
            SetBiomeMessage(diagnostic.Message,
                            Describe("Slot ID '",
                                     slotId,
                                     "' must start with a lowercase letter and use only a-z, ",
                                     "0-9, '_', '.' and '-'."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RenameIdentifier,
                      true,
                      replacement.GetView(),
                      Describe("Rename the slot to '", replacement.GetView(), "'; palettes must bind the new ID."));
            mSink.Report(diagnostic);
        }
        else if (IsLaterDuplicate(
                     slots,
                     item,
                     [](const BiomePaletteSlot& left, const BiomePaletteSlot& right) {
                         return left.Id.GetView() == right.Id.GetView();
                     },
                     IsSlotBefore) == true)
        {
            diagnostic.Code = BiomeDiagnosticCode::DuplicateIdentifier;
            const BiomeIdentifier replacement = MakeUniqueIdentifier(slotId, isSlotTaken);
            SetBiomeMessage(diagnostic.Message, Describe("Two slots use ID '", slotId, "'."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RenameIdentifier,
                      true,
                      replacement.GetView(),
                      Describe("Rename this slot to '", replacement.GetView(), "'."));
            mSink.Report(diagnostic);
        }
        const bool isPlaced = slot.Kind == BiomeAssetKind::Species || slot.Kind == BiomeAssetKind::RockVariant;
        const float64 density = slot.DensityLimitPerSquareMetre;
        const bool isDensityValid = math::IsFinite(density) == true && density >= 0 &&
                                    density <= MAX_BIOME_DENSITY_PER_SQUARE_METRE && (isPlaced == true || density == 0);
        if (isDensityValid == false)
        {
            BiomeDiagnostic densityDiagnostic =
                MakeDiagnostic(BiomeDiagnosticCode::InvalidValue, BiomePropertyKind::SlotDensity, id, index);
            densityDiagnostic.Item = item;
            densityDiagnostic.Slot = diagnostic.Slot;
            SetPath(densityDiagnostic, "slots[", slotId, "].density_limit_per_square_metre");
            BiomeMessageBuffer message = Describe("Density limit ");
            AppendBiomeNumber(message, density);
            if (isPlaced == true)
            {
                AppendBiomeText(message, " must lie in [0, ");
                AppendBiomeNumber(message, MAX_BIOME_DENSITY_PER_SQUARE_METRE);
                AppendBiomeText(message, "] per square metre.");
            }
            else
            {
                AppendBiomeText(message, " must be 0: ");
                AppendBiomeText(message, GetBiomeAssetKindName(slot.Kind));
                AppendBiomeText(message, " slots place nothing.");
            }
            SetBiomeMessage(densityDiagnostic.Message, message);
            BiomeMessageBuffer replacement{};
            AppendBiomeNumber(replacement,
                              isPlaced == true ? ClampToRange(density, 0, MAX_BIOME_DENSITY_PER_SQUARE_METRE, 0) : 0);
            SetRepair(densityDiagnostic,
                      BiomeRepairKind::ClampValue,
                      true,
                      replacement.GetView(),
                      Describe("Set the density limit to ", replacement.GetView(), "."));
            mSink.Report(densityDiagnostic);
        }
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): definition index, then season index.
    void validateSeason(usize index, usize item) noexcept
    {
        const BiomeDefinition& definition = mDefinitions[index];
        const std::string_view id = definition.Id.GetView();
        const BiomeSeasonalVariant& variant = definition.Seasons[item];
        const std::string_view season = GetBiomeSeasonName(variant.Season);
        BiomeDiagnostic diagnostic =
            MakeDiagnostic(BiomeDiagnosticCode::DuplicateIdentifier, BiomePropertyKind::Season, id, index);
        diagnostic.Item = item;
        const foundation::StringStatus status = diagnostic.Slot.TryAssign(variant.Slot.GetView());
        static_cast<void>(status);
        SetPath(diagnostic, "seasons[", season, "]");
        const BorrowedView<const BiomeSeasonalVariant> seasons{definition.Seasons.GetData(),
                                                               definition.Seasons.GetSize()};
        if (IsLaterDuplicate(
                seasons,
                item,
                [](const BiomeSeasonalVariant& left, const BiomeSeasonalVariant& right) {
                    return left.Season == right.Season;
                },
                IsSeasonBefore) == true)
        {
            SetBiomeMessage(diagnostic.Message, Describe("Season '", season, "' has two appearances."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RemoveEntry,
                      true,
                      {},
                      Describe("Remove this duplicate ", season, " appearance."));
            mSink.Report(diagnostic);
            return;
        }
        BiomeDefinition resolved;
        if (TryResolveBiomeDefinition(mDefinitions, index, resolved) != BiomeStatus::Success)
        {
            return; // The base finding names the repair; slot references are checked once it resolves.
        }
        const BiomePaletteSlot* slotOrNull = nullptr;
        const BiomePaletteSlot* seasonalSlotOrNull = nullptr;
        for (const BiomePaletteSlot& slot : resolved.Slots)
        {
            if (slot.Id.GetView() == variant.Slot.GetView())
            {
                slotOrNull = &slot;
            }
            if (seasonalSlotOrNull == nullptr && slot.Kind == BiomeAssetKind::SeasonalAppearance)
            {
                seasonalSlotOrNull = &slot;
            }
        }
        diagnostic.Target = BiomePropertyKind::SeasonSlot;
        SetPath(diagnostic, "seasons[", season, "].slot");
        if (slotOrNull != nullptr && slotOrNull->Kind == BiomeAssetKind::SeasonalAppearance)
        {
            return;
        }
        if (slotOrNull == nullptr)
        {
            diagnostic.Code = BiomeDiagnosticCode::MissingReference;
            SetBiomeMessage(diagnostic.Message,
                            Describe("The ",
                                     season,
                                     " appearance names slot '",
                                     variant.Slot.GetView(),
                                     "', which the definition does not declare."));
        }
        else
        {
            diagnostic.Code = BiomeDiagnosticCode::IncompatibleAsset;
            SetBiomeMessage(diagnostic.Message,
                            Describe("The ",
                                     season,
                                     " appearance needs a seasonal_appearance slot; '",
                                     variant.Slot.GetView(),
                                     "' is not one."));
        }
        if (seasonalSlotOrNull != nullptr)
        {
            SetRepair(diagnostic,
                      BiomeRepairKind::SetReference,
                      true,
                      seasonalSlotOrNull->Id.GetView(),
                      Describe("Use seasonal_appearance slot '", seasonalSlotOrNull->Id.GetView(), "'."));
        }
        else
        {
            diagnostic.Target = BiomePropertyKind::Season;
            SetRepair(diagnostic,
                      BiomeRepairKind::RemoveEntry,
                      true,
                      {},
                      Describe("Remove the ", season, " appearance, or add a seasonal_appearance slot for it."));
        }
        mSink.Report(diagnostic);
    }

    BorrowedView<const BiomeDefinition> mDefinitions;
    DiagnosticSink& mSink;
};

/// Inventory indices ordered by resource ID for binary search.
class InventoryIndex final
{
public:
    explicit InventoryIndex(BorrowedView<const BiomeAssetRecord> inventory) noexcept : mInventory(inventory) {}

    [[nodiscard]] bool TryBuild() noexcept
    {
        if (mOrder.TryResize(mInventory.GetSize()) == false)
        {
            return false;
        }
        for (usize i = 0; i < mInventory.GetSize(); ++i)
        {
            mOrder[i] = i;
        }
        foundation::Sort(mOrder.GetData(), mOrder.GetSize(), [this](usize left, usize right) {
            const std::string_view leftId = mInventory[left].Resource.View();
            const std::string_view rightId = mInventory[right].Resource.View();
            return leftId != rightId ? leftId < rightId : left < right;
        });
        return true;
    }

    /// Record with this resource ID, or null.
    [[nodiscard]] const BiomeAssetRecord* FindOrNull(std::string_view resource) const noexcept
    {
        usize low = 0;
        usize high = mOrder.GetSize();
        while (low < high)
        {
            const usize middle = low + (high - low) / 2;
            if (mInventory[mOrder[middle]].Resource.View() < resource)
            {
                low = middle + 1;
            }
            else
            {
                high = middle;
            }
        }
        return low < mOrder.GetSize() && mInventory[mOrder[low]].Resource.View() == resource ? &mInventory[mOrder[low]]
                                                                                             : nullptr;
    }

    /// First compatible resource in ID order that the binding does not already use, or null.
    [[nodiscard]] const BiomeAssetRecord* FindCompatibleOrNull(BiomeAssetKind kind,
                                                               const BiomePaletteBinding* bindingOrNull) const noexcept
    {
        for (const usize index : mOrder)
        {
            const BiomeAssetRecord& record = mInventory[index];
            if (IsBiomeCatalogKindAccepted(kind, record.Kind.GetView()) == false)
            {
                continue;
            }
            bool isUsed = false;
            if (bindingOrNull != nullptr)
            {
                for (const BiomePaletteAsset& asset : bindingOrNull->Assets)
                {
                    isUsed = isUsed == true || asset.Resource.View() == record.Resource.View();
                }
            }
            if (isUsed == false)
            {
                return &record;
            }
        }
        return nullptr;
    }

private:
    BorrowedView<const BiomeAssetRecord> mInventory;
    foundation::Array<usize> mOrder;
};

[[nodiscard]] std::string_view GetCatalogKindHint(BiomeAssetKind kind) noexcept
{
    return kind == BiomeAssetKind::Material || kind == BiomeAssetKind::SeasonalAppearance ? "material" : "mesh";
}

class PaletteValidator final
{
public:
    PaletteValidator(BorrowedView<const BiomeDefinition> definitions,
                     const BiomePalette& palette,
                     const InventoryIndex& inventory,
                     DiagnosticSink& inoutSink) noexcept
        : mDefinitions(definitions), mPalette(palette), mInventory(inventory), mSink(inoutSink)
    {
    }

    void ValidateAll() noexcept
    {
        const std::string_view paletteId = mPalette.Id.GetView();
        if (IsBiomeIdentifier(paletteId) == false)
        {
            BiomeDiagnostic diagnostic = MakeDiagnostic(BiomeDiagnosticCode::InvalidIdentifier,
                                                        BiomePropertyKind::PaletteId,
                                                        {},
                                                        BIOME_NO_INDEX);
            SetPath(diagnostic, "id");
            const BiomeIdentifier replacement = MakeIdentifier(paletteId, "palette");
            SetBiomeMessage(diagnostic.Message,
                            Describe("Palette ID '",
                                     paletteId,
                                     "' must start with a lowercase letter and use only ",
                                     "a-z, 0-9, '_', '.' and '-'."));
            SetRepair(diagnostic,
                      BiomeRepairKind::RenameIdentifier,
                      true,
                      replacement.GetView(),
                      Describe("Rename the palette to '", replacement.GetView(), "'."));
            mSink.Report(diagnostic);
        }
        if (mPalette.Revision == 0)
        {
            BiomeDiagnostic diagnostic = MakeDiagnostic(BiomeDiagnosticCode::InvalidValue,
                                                        BiomePropertyKind::PaletteRevision,
                                                        {},
                                                        BIOME_NO_INDEX);
            SetPath(diagnostic, "revision");
            SetBiomeMessage(diagnostic.Message, Describe("Revision 0 is invalid; revisions start at 1."));
            SetRepair(diagnostic, BiomeRepairKind::ClampValue, true, "1", Describe("Set the revision to 1."));
            mSink.Report(diagnostic);
        }
        for (usize index = 0; index < mPalette.Bindings.GetSize(); ++index)
        {
            validateBinding(index);
        }
        for (usize index = 0; index < mDefinitions.GetSize(); ++index)
        {
            validateCoverage(index);
        }
    }

private:
    void validateBinding(usize index) noexcept
    {
        const BiomePaletteBinding& binding = mPalette.Bindings[index];
        const std::string_view biome = binding.Biome.GetView();
        const std::string_view slotId = binding.Slot.GetView();
        BiomeDiagnostic diagnostic =
            MakeDiagnostic(BiomeDiagnosticCode::DuplicateIdentifier, BiomePropertyKind::Binding, biome, index);
        const foundation::StringStatus status = diagnostic.Slot.TryAssign(slotId);
        static_cast<void>(status);
        SetPath(diagnostic, "bindings[", biome, "/", slotId);
        AppendBiomeText(diagnostic.Property, "]");
        const BorrowedView<const BiomePaletteBinding> bindings{mPalette.Bindings.GetData(),
                                                               mPalette.Bindings.GetSize()};
        if (IsLaterDuplicate(
                bindings,
                index,
                [](const BiomePaletteBinding& left, const BiomePaletteBinding& right) {
                    return left.Biome.GetView() == right.Biome.GetView() && left.Slot.GetView() == right.Slot.GetView();
                },
                IsBindingBefore) == true)
        {
            SetBiomeMessage(diagnostic.Message, Describe("Slot '", slotId, "' of '", biome, "' is bound twice."));
            SetRepair(diagnostic, BiomeRepairKind::RemoveEntry, true, {}, Describe("Remove this duplicate binding."));
            mSink.Report(diagnostic);
            return;
        }
        const usize definitionIndex = FindDefinition(mDefinitions, biome);
        if (definitionIndex == BIOME_NO_INDEX)
        {
            diagnostic.Code = BiomeDiagnosticCode::MissingReference;
            diagnostic.Target = BiomePropertyKind::BindingBiome;
            NearestName nearest(biome);
            for (const BiomeDefinition& candidate : mDefinitions)
            {
                nearest.Consider(candidate.Id.GetView());
            }
            SetBiomeMessage(diagnostic.Message, Describe("Biome '", biome, "' is not in the biome library."));
            if (nearest.GetBest().empty() == false)
            {
                SetRepair(diagnostic,
                          BiomeRepairKind::SetReference,
                          true,
                          nearest.GetBest(),
                          Describe("Bind biome '", nearest.GetBest(), "' instead."));
            }
            else
            {
                diagnostic.Target = BiomePropertyKind::Binding;
                SetRepair(diagnostic, BiomeRepairKind::RemoveEntry, true, {}, Describe("Remove the binding."));
            }
            mSink.Report(diagnostic);
            return;
        }
        BiomeDefinition resolved;
        if (TryResolveBiomeDefinition(mDefinitions, definitionIndex, resolved) != BiomeStatus::Success)
        {
            return; // The library finding names the repair.
        }
        const BiomePaletteSlot* slotOrNull = nullptr;
        for (const BiomePaletteSlot& slot : resolved.Slots)
        {
            if (slot.Id.GetView() == slotId)
            {
                slotOrNull = &slot;
            }
        }
        if (slotOrNull == nullptr)
        {
            diagnostic.Code = BiomeDiagnosticCode::MissingReference;
            diagnostic.Target = BiomePropertyKind::BindingSlot;
            NearestName nearest(slotId);
            for (const BiomePaletteSlot& slot : resolved.Slots)
            {
                if (isSlotBound(biome, slot.Id.GetView()) == false)
                {
                    nearest.Consider(slot.Id.GetView());
                }
            }
            SetBiomeMessage(diagnostic.Message, Describe("Biome '", biome, "' declares no slot '", slotId, "'."));
            if (nearest.GetBest().empty() == false)
            {
                SetRepair(diagnostic,
                          BiomeRepairKind::SetReference,
                          true,
                          nearest.GetBest(),
                          Describe("Bind slot '", nearest.GetBest(), "' instead."));
            }
            else
            {
                diagnostic.Target = BiomePropertyKind::Binding;
                SetRepair(diagnostic, BiomeRepairKind::RemoveEntry, true, {}, Describe("Remove the binding."));
            }
            mSink.Report(diagnostic);
            return;
        }
        if (binding.Assets.IsEmpty() == true)
        {
            reportUnbound(biome, *slotOrNull, &binding, index);
            return;
        }
        for (usize item = 0; item < binding.Assets.GetSize(); ++item)
        {
            validateAsset(index, item, *slotOrNull);
        }
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): binding index, then asset index, outer to inner.
    void validateAsset(usize index, usize item, const BiomePaletteSlot& slot) noexcept
    {
        const BiomePaletteBinding& binding = mPalette.Bindings[index];
        const BiomePaletteAsset& asset = binding.Assets[item];
        const std::string_view resource = asset.Resource.View();
        BiomeDiagnostic diagnostic = MakeDiagnostic(BiomeDiagnosticCode::DuplicateIdentifier,
                                                    BiomePropertyKind::Asset,
                                                    binding.Biome.GetView(),
                                                    index);
        diagnostic.Item = item;
        diagnostic.Slot = binding.Slot;
        SetPath(diagnostic, "bindings[", binding.Biome.GetView(), "/", binding.Slot.GetView());
        AppendBiomeText(diagnostic.Property, "].assets[");
        AppendBiomeText(diagnostic.Property, resource);
        AppendBiomeText(diagnostic.Property, "]");
        const BorrowedView<const BiomePaletteAsset> assets{binding.Assets.GetData(), binding.Assets.GetSize()};
        if (IsLaterDuplicate(
                assets,
                item,
                [](const BiomePaletteAsset& left, const BiomePaletteAsset& right) {
                    return left.Resource.View() == right.Resource.View();
                },
                IsAssetBefore) == true)
        {
            SetBiomeMessage(diagnostic.Message, Describe("Resource '", resource, "' is bound twice to this slot."));
            SetRepair(diagnostic, BiomeRepairKind::RemoveEntry, true, {}, Describe("Remove the duplicate resource."));
            mSink.Report(diagnostic);
            return;
        }
        if (asset.Weight == 0 || asset.Weight > MAX_BIOME_ASSET_WEIGHT)
        {
            BiomeDiagnostic weight = diagnostic;
            weight.Code = BiomeDiagnosticCode::InvalidValue;
            weight.Target = BiomePropertyKind::AssetWeight;
            AppendBiomeText(weight.Property, ".weight");
            BiomeMessageBuffer message = Describe("Weight ");
            AppendBiomeUnsigned(message, asset.Weight);
            AppendBiomeText(message, " must lie in [1, ");
            AppendBiomeUnsigned(message, MAX_BIOME_ASSET_WEIGHT);
            AppendBiomeText(message, "].");
            SetBiomeMessage(weight.Message, message);
            BiomeMessageBuffer replacement{};
            AppendBiomeUnsigned(replacement, asset.Weight == 0 ? 1 : MAX_BIOME_ASSET_WEIGHT);
            SetRepair(weight,
                      BiomeRepairKind::ClampValue,
                      true,
                      replacement.GetView(),
                      Describe("Set the weight to ", replacement.GetView(), "."));
            mSink.Report(weight);
        }
        const BiomeAssetRecord* recordOrNull = mInventory.FindOrNull(resource);
        if (recordOrNull != nullptr && IsBiomeCatalogKindAccepted(slot.Kind, recordOrNull->Kind.GetView()) == true)
        {
            return;
        }
        const std::string_view kindName = GetBiomeAssetKindName(slot.Kind);
        if (recordOrNull == nullptr)
        {
            diagnostic.Code = BiomeDiagnosticCode::MissingAsset;
            SetBiomeMessage(diagnostic.Message,
                            Describe("Resource '", resource, "' is not in the project's asset catalog."));
        }
        else
        {
            diagnostic.Code = BiomeDiagnosticCode::IncompatibleAsset;
            BiomeMessageBuffer message =
                Describe("Resource '", resource, "' is a '", recordOrNull->Kind.GetView(), "', which cannot fill ");
            AppendBiomeText(message, kindName);
            AppendBiomeText(message, " slot '");
            AppendBiomeText(message, slot.Id.GetView());
            AppendBiomeText(message, "'.");
            SetBiomeMessage(diagnostic.Message, message);
        }
        const BiomeAssetRecord* replacementOrNull = mInventory.FindCompatibleOrNull(slot.Kind, &binding);
        if (replacementOrNull != nullptr)
        {
            SetRepair(diagnostic,
                      BiomeRepairKind::ReplaceAsset,
                      true,
                      replacementOrNull->Resource.View(),
                      Describe("Bind '", replacementOrNull->Resource.View(), "' instead of '", resource, "'."));
        }
        else
        {
            SetBiomeMessage(diagnostic.Repair.Description,
                            Describe("Import a ",
                                     GetCatalogKindHint(slot.Kind),
                                     " into the project's Content, then bind it to slot '",
                                     slot.Id.GetView(),
                                     "'."));
        }
        mSink.Report(diagnostic);
    }

    void validateCoverage(usize definitionIndex) noexcept
    {
        const std::string_view biome = mDefinitions[definitionIndex].Id.GetView();
        bool isCovered = false;
        for (const BiomePaletteBinding& binding : mPalette.Bindings)
        {
            isCovered = isCovered == true || binding.Biome.GetView() == biome;
        }
        if (isCovered == false || FindDefinition(mDefinitions, biome) != definitionIndex)
        {
            return;
        }
        BiomeDefinition resolved;
        if (TryResolveBiomeDefinition(mDefinitions, definitionIndex, resolved) != BiomeStatus::Success)
        {
            return;
        }
        for (const BiomePaletteSlot& slot : resolved.Slots)
        {
            if (isSlotBound(biome, slot.Id.GetView()) == false)
            {
                reportUnbound(biome, slot, nullptr, BIOME_NO_INDEX);
            }
        }
    }

    void reportUnbound(std::string_view biome,
                       const BiomePaletteSlot& slot,
                       const BiomePaletteBinding* bindingOrNull,
                       usize element) noexcept
    {
        BiomeDiagnostic diagnostic =
            MakeDiagnostic(BiomeDiagnosticCode::MissingBinding, BiomePropertyKind::Binding, biome, element);
        diagnostic.Slot = slot.Id;
        SetPath(diagnostic, "bindings[", biome, "/", slot.Id.GetView());
        AppendBiomeText(diagnostic.Property, "]");
        const std::string_view kindName = GetBiomeAssetKindName(slot.Kind);
        SetBiomeMessage(diagnostic.Message,
                        Describe("Slot '", slot.Id.GetView(), "' (", kindName, ") has no project asset."));
        const BiomeAssetRecord* replacementOrNull = mInventory.FindCompatibleOrNull(slot.Kind, bindingOrNull);
        if (replacementOrNull != nullptr)
        {
            SetRepair(diagnostic,
                      BiomeRepairKind::BindSlot,
                      true,
                      replacementOrNull->Resource.View(),
                      Describe("Bind '", replacementOrNull->Resource.View(), "' to slot '", slot.Id.GetView(), "'."));
        }
        else
        {
            SetBiomeMessage(diagnostic.Repair.Description,
                            Describe("Import a ",
                                     GetCatalogKindHint(slot.Kind),
                                     " into the project's Content, then bind it to slot '",
                                     slot.Id.GetView(),
                                     "'."));
        }
        mSink.Report(diagnostic);
    }

    [[nodiscard]] bool isSlotBound(std::string_view biome, std::string_view slot) const noexcept
    {
        for (const BiomePaletteBinding& binding : mPalette.Bindings)
        {
            if (binding.Biome.GetView() == biome && binding.Slot.GetView() == slot)
            {
                return true;
            }
        }
        return false;
    }

    BorrowedView<const BiomeDefinition> mDefinitions;
    const BiomePalette& mPalette;
    const InventoryIndex& mInventory;
    DiagnosticSink& mSink;
};

[[nodiscard]] bool IsDiagnosticBefore(const BiomeDiagnostic& left, const BiomeDiagnostic& right) noexcept
{
    if (left.Biome.GetView() != right.Biome.GetView())
    {
        return left.Biome.GetView() < right.Biome.GetView();
    }
    if (left.Property.GetView() != right.Property.GetView())
    {
        return left.Property.GetView() < right.Property.GetView();
    }
    if (left.Code != right.Code)
    {
        return left.Code < right.Code;
    }
    return left.Message.View() < right.Message.View();
}

[[nodiscard]] BiomeStatus
Finish(DiagnosticSink& inoutSink, BiomeDiagnostics& inoutWorking, BiomeDiagnostics& outDiagnostics) noexcept
{
    if (inoutSink.HasFailed() == true)
    {
        return BiomeStatus::AllocationFailed;
    }
    foundation::Sort(inoutWorking.Items.GetData(), inoutWorking.Items.GetSize(), IsDiagnosticBefore);
    outDiagnostics.Items.Swap(inoutWorking.Items);
    outDiagnostics.OmittedCount = inoutWorking.OmittedCount;
    return BiomeStatus::Success;
}

[[nodiscard]] bool TryParseNumber(std::string_view text, float64& outValue) noexcept
{
    foundation::parsing::JsonDocument document;
    foundation::parsing::ParseError error{};
    if (document.Read(text, error) != foundation::parsing::ParseStatus::Ok)
    {
        return false;
    }
    return document.Root().Number(outValue);
}

template <typename ElementType, usize Capacity>
[[nodiscard]] bool TryRemove(foundation::FixedArray<ElementType, Capacity>& inoutEntries, usize index) noexcept
{
    if (index >= inoutEntries.GetSize())
    {
        return false;
    }
    inoutEntries.RemoveAt(index);
    return true;
}

[[nodiscard]] BiomeStatus ApplyDefinitionRepair(const BiomeDiagnostic& diagnostic,
                                                BiomeDefinition& inoutDefinition) noexcept
{
    const BiomeRepair& repair = diagnostic.Repair;
    const std::string_view replacement = repair.Replacement.View();
    const usize item = diagnostic.Item;
    float64 number = 0;
    const bool hasNumber = TryParseNumber(replacement, number);
    switch (repair.Kind)
    {
        case BiomeRepairKind::SortCurvePoints:
            if (item >= inoutDefinition.Suitability.GetSize())
            {
                return BiomeStatus::InvalidArgument;
            }
            {
                // Insertion sort keeps equal values (steps) in their authored order.
                foundation::FixedArray<BiomeCurvePoint, MAX_BIOME_CURVE_POINTS>& points =
                    inoutDefinition.Suitability[item].Points;
                for (usize i = 1; i < points.GetSize(); ++i)
                {
                    const BiomeCurvePoint moving = points[i];
                    usize j = i;
                    while (j > 0 && points[j - 1].Value > moving.Value)
                    {
                        points[j] = points[j - 1];
                        --j;
                    }
                    points[j] = moving;
                }
            }
            return BiomeStatus::Success;
        case BiomeRepairKind::ClampValue:
            if (hasNumber == false)
            {
                return BiomeStatus::InvalidArgument;
            }
            switch (diagnostic.Target)
            {
                case BiomePropertyKind::Revision:
                    inoutDefinition.Revision = 1;
                    return BiomeStatus::Success;
                case BiomePropertyKind::Weight:
                    inoutDefinition.Weight = number;
                    return BiomeStatus::Success;
                case BiomePropertyKind::TransitionWidth:
                    inoutDefinition.TransitionWidthMetres = number;
                    return BiomeStatus::Success;
                case BiomePropertyKind::CurvePointValue:
                case BiomePropertyKind::CurvePointSuitability:
                    if (item >= inoutDefinition.Suitability.GetSize() ||
                        diagnostic.SubItem >= inoutDefinition.Suitability[item].Points.GetSize())
                    {
                        return BiomeStatus::InvalidArgument;
                    }
                    if (diagnostic.Target == BiomePropertyKind::CurvePointValue)
                    {
                        inoutDefinition.Suitability[item].Points[diagnostic.SubItem].Value = number;
                    }
                    else
                    {
                        inoutDefinition.Suitability[item].Points[diagnostic.SubItem].Suitability = number;
                    }
                    return BiomeStatus::Success;
                case BiomePropertyKind::TransitionWidthEntry:
                    if (item >= inoutDefinition.Transitions.GetSize())
                    {
                        return BiomeStatus::InvalidArgument;
                    }
                    inoutDefinition.Transitions[item].WidthMetres = number;
                    return BiomeStatus::Success;
                case BiomePropertyKind::SlotDensity:
                    if (item >= inoutDefinition.Slots.GetSize())
                    {
                        return BiomeStatus::InvalidArgument;
                    }
                    inoutDefinition.Slots[item].DensityLimitPerSquareMetre = number;
                    return BiomeStatus::Success;
                default:
                    return BiomeStatus::InvalidArgument;
            }
        case BiomeRepairKind::ConvertUnits: {
            BiomeCurveUnits units = BiomeCurveUnits::Metres;
            if (item >= inoutDefinition.Suitability.GetSize() || TryParseBiomeCurveUnits(replacement, units) == false)
            {
                return BiomeStatus::InvalidArgument;
            }
            inoutDefinition.Suitability[item].Units = units;
            return BiomeStatus::Success;
        }
        case BiomeRepairKind::RenameIdentifier:
            if (diagnostic.Target == BiomePropertyKind::Slot && item < inoutDefinition.Slots.GetSize())
            {
                return inoutDefinition.Slots[item].Id.TryAssign(replacement) == foundation::StringStatus::Ok
                           ? BiomeStatus::Success
                           : BiomeStatus::InvalidArgument;
            }
            if (diagnostic.Target == BiomePropertyKind::Id || diagnostic.Target == BiomePropertyKind::Definition)
            {
                return inoutDefinition.Id.TryAssign(replacement) == foundation::StringStatus::Ok
                           ? BiomeStatus::Success
                           : BiomeStatus::InvalidArgument;
            }
            return BiomeStatus::InvalidArgument;
        case BiomeRepairKind::RemoveEntry:
            switch (diagnostic.Target)
            {
                case BiomePropertyKind::Curve:
                    return TryRemove(inoutDefinition.Suitability, item) == true ? BiomeStatus::Success
                                                                                : BiomeStatus::InvalidArgument;
                case BiomePropertyKind::CurvePointValue:
                    if (item >= inoutDefinition.Suitability.GetSize())
                    {
                        return BiomeStatus::InvalidArgument;
                    }
                    return TryRemove(inoutDefinition.Suitability[item].Points, diagnostic.SubItem) == true
                               ? BiomeStatus::Success
                               : BiomeStatus::InvalidArgument;
                case BiomePropertyKind::Transition:
                    return TryRemove(inoutDefinition.Transitions, item) == true ? BiomeStatus::Success
                                                                                : BiomeStatus::InvalidArgument;
                case BiomePropertyKind::Slot:
                    return TryRemove(inoutDefinition.Slots, item) == true ? BiomeStatus::Success
                                                                          : BiomeStatus::InvalidArgument;
                case BiomePropertyKind::Season:
                    return TryRemove(inoutDefinition.Seasons, item) == true ? BiomeStatus::Success
                                                                            : BiomeStatus::InvalidArgument;
                default:
                    return BiomeStatus::InvalidArgument;
            }
        case BiomeRepairKind::ClearBase:
            inoutDefinition.Base = {};
            return BiomeStatus::Success;
        case BiomeRepairKind::SetReference: {
            BiomeIdentifier* targetOrNull = nullptr;
            if (diagnostic.Target == BiomePropertyKind::Base)
            {
                targetOrNull = &inoutDefinition.Base;
            }
            else if (diagnostic.Target == BiomePropertyKind::Transition && item < inoutDefinition.Transitions.GetSize())
            {
                targetOrNull = &inoutDefinition.Transitions[item].Neighbour;
            }
            else if (diagnostic.Target == BiomePropertyKind::SeasonSlot && item < inoutDefinition.Seasons.GetSize())
            {
                targetOrNull = &inoutDefinition.Seasons[item].Slot;
            }
            if (targetOrNull == nullptr || targetOrNull->TryAssign(replacement) != foundation::StringStatus::Ok)
            {
                return BiomeStatus::InvalidArgument;
            }
            return BiomeStatus::Success;
        }
        default:
            return BiomeStatus::InvalidArgument;
    }
}

[[nodiscard]] bool TrySetResource(BiomePaletteAsset& outAsset, std::string_view resource) noexcept
{
    return outAsset.Resource.Set(resource);
}

[[nodiscard]] BiomeStatus ApplyPaletteRepair(const BiomeDiagnostic& diagnostic, BiomePalette& inoutPalette) noexcept
{
    const BiomeRepair& repair = diagnostic.Repair;
    const std::string_view replacement = repair.Replacement.View();
    const usize element = diagnostic.Element;
    const usize item = diagnostic.Item;
    const bool hasBinding = element < inoutPalette.Bindings.GetSize();
    switch (repair.Kind)
    {
        case BiomeRepairKind::RenameIdentifier:
            if (diagnostic.Target != BiomePropertyKind::PaletteId)
            {
                return BiomeStatus::InvalidArgument;
            }
            return inoutPalette.Id.TryAssign(replacement) == foundation::StringStatus::Ok
                       ? BiomeStatus::Success
                       : BiomeStatus::InvalidArgument;
        case BiomeRepairKind::ClampValue: {
            float64 number = 0;
            if (TryParseNumber(replacement, number) == false)
            {
                return BiomeStatus::InvalidArgument;
            }
            if (diagnostic.Target == BiomePropertyKind::PaletteRevision)
            {
                inoutPalette.Revision = 1;
                return BiomeStatus::Success;
            }
            if (diagnostic.Target == BiomePropertyKind::AssetWeight && hasBinding == true &&
                item < inoutPalette.Bindings[element].Assets.GetSize())
            {
                inoutPalette.Bindings[element].Assets[item].Weight = static_cast<uint32>(number);
                return BiomeStatus::Success;
            }
            return BiomeStatus::InvalidArgument;
        }
        case BiomeRepairKind::RemoveEntry:
            if (hasBinding == false)
            {
                return BiomeStatus::InvalidArgument;
            }
            if (diagnostic.Target == BiomePropertyKind::Asset)
            {
                return TryRemove(inoutPalette.Bindings[element].Assets, item) == true ? BiomeStatus::Success
                                                                                      : BiomeStatus::InvalidArgument;
            }
            inoutPalette.Bindings.RemoveAt(element);
            return BiomeStatus::Success;
        case BiomeRepairKind::SetReference:
            if (hasBinding == false)
            {
                return BiomeStatus::InvalidArgument;
            }
            if (diagnostic.Target == BiomePropertyKind::BindingBiome)
            {
                return inoutPalette.Bindings[element].Biome.TryAssign(replacement) == foundation::StringStatus::Ok
                           ? BiomeStatus::Success
                           : BiomeStatus::InvalidArgument;
            }
            if (diagnostic.Target == BiomePropertyKind::BindingSlot)
            {
                return inoutPalette.Bindings[element].Slot.TryAssign(replacement) == foundation::StringStatus::Ok
                           ? BiomeStatus::Success
                           : BiomeStatus::InvalidArgument;
            }
            return BiomeStatus::InvalidArgument;
        case BiomeRepairKind::ReplaceAsset:
            if (hasBinding == false || item >= inoutPalette.Bindings[element].Assets.GetSize())
            {
                return BiomeStatus::InvalidArgument;
            }
            return TrySetResource(inoutPalette.Bindings[element].Assets[item], replacement) == true
                       ? BiomeStatus::Success
                       : BiomeStatus::InvalidArgument;
        case BiomeRepairKind::BindSlot: {
            BiomePaletteAsset asset{};
            if (TrySetResource(asset, replacement) == false)
            {
                return BiomeStatus::InvalidArgument;
            }
            if (hasBinding == true)
            {
                return inoutPalette.Bindings[element].Assets.TryAdd(asset) == true ? BiomeStatus::Success
                                                                                   : BiomeStatus::CapacityExceeded;
            }
            if (inoutPalette.Bindings.GetSize() >= MAX_BIOME_PALETTE_BINDINGS)
            {
                return BiomeStatus::CapacityExceeded;
            }
            BiomePaletteBinding binding{};
            binding.Biome = diagnostic.Biome;
            binding.Slot = diagnostic.Slot;
            if (binding.Assets.TryAdd(asset) == false || inoutPalette.Bindings.TryAdd(binding) == false)
            {
                return BiomeStatus::AllocationFailed;
            }
            return BiomeStatus::Success;
        }
        default:
            return BiomeStatus::InvalidArgument;
    }
}

[[nodiscard]] bool IsPaletteTarget(BiomePropertyKind target) noexcept
{
    return target >= BiomePropertyKind::PaletteId;
}
} // namespace

void AppendBiomeUnsigned(BiomeMessageBuffer& inoutText, uint64 value) noexcept
{
    constexpr usize MAX_DIGITS = 20;
    constexpr uint64 RADIX = 10;
    foundation::StaticArray<char, MAX_DIGITS> digits{};
    usize count = 0;
    do
    {
        digits[count] = static_cast<char>('0' + value % RADIX);
        value /= RADIX;
        ++count;
    } while (value != 0 && count < MAX_DIGITS);
    while (count > 0)
    {
        --count;
        AppendBiomeText(inoutText, std::string_view(&digits[count], 1));
    }
}

void AppendBiomeNumber(BiomeMessageBuffer& inoutText, float64 value) noexcept
{
    if (math::IsFinite(value) == false)
    {
        AppendBiomeText(inoutText, "non-finite");
        return;
    }
    foundation::StaticArray<uint8, NUMBER_TEXT_BYTES> storage{};
    foundation::parsing::JsonWriter writer(std::span<uint8>(storage.GetData(), storage.GetSize()));
    writer.Number(value == 0.0 ? 0.0 : value);
    std::span<const uint8> output;
    if (writer.Finish(output) != foundation::parsing::ParseStatus::Ok || output.empty() == true)
    {
        AppendBiomeText(inoutText, "?");
        return;
    }
    // Finish appends one newline.
    AppendBiomeText(inoutText, std::string_view(reinterpret_cast<const char*>(output.data()), output.size() - 1));
}

BiomeStatus ValidateBiomeLibrary(BorrowedView<const BiomeDefinition> definitions,
                                 BiomeDiagnostics& outDiagnostics) noexcept
{
    if (definitions.IsValid() == false || definitions.GetSize() > MAX_BIOME_LIBRARY_DEFINITIONS)
    {
        return BiomeStatus::InvalidArgument;
    }
    BiomeDiagnostics working;
    DiagnosticSink sink(working);
    LibraryValidator validator(definitions, sink);
    validator.ValidateAll();
    return Finish(sink, working, outDiagnostics);
}

BiomeStatus ValidateBiomePalette(BorrowedView<const BiomeDefinition> definitions,
                                 const BiomePalette& palette,
                                 BorrowedView<const BiomeAssetRecord> inventory,
                                 BiomeDiagnostics& outDiagnostics) noexcept
{
    if (definitions.IsValid() == false || inventory.IsValid() == false ||
        definitions.GetSize() > MAX_BIOME_LIBRARY_DEFINITIONS || inventory.GetSize() > MAX_BIOME_INVENTORY_ASSETS ||
        palette.Bindings.GetSize() > MAX_BIOME_PALETTE_BINDINGS)
    {
        return BiomeStatus::InvalidArgument;
    }
    InventoryIndex index(inventory);
    if (index.TryBuild() == false)
    {
        return BiomeStatus::AllocationFailed;
    }
    BiomeDiagnostics working;
    DiagnosticSink sink(working);
    PaletteValidator validator(definitions, palette, index, sink);
    validator.ValidateAll();
    return Finish(sink, working, outDiagnostics);
}

BiomeStatus TryApplyBiomeDefinitionRepair(const BiomeDiagnostic& diagnostic,
                                          foundation::Array<BiomeDefinition>& inoutDefinitions) noexcept
{
    if (diagnostic.Repair.Kind == BiomeRepairKind::None || IsPaletteTarget(diagnostic.Target) == true ||
        diagnostic.Element >= inoutDefinitions.GetSize() ||
        inoutDefinitions[diagnostic.Element].Id.GetView() != diagnostic.Biome.GetView())
    {
        return BiomeStatus::InvalidArgument;
    }
    BiomeDefinition repaired = inoutDefinitions[diagnostic.Element];
    const BiomeStatus status = ApplyDefinitionRepair(diagnostic, repaired);
    if (status == BiomeStatus::Success)
    {
        inoutDefinitions[diagnostic.Element] = foundation::Move(repaired);
    }
    return status;
}

BiomeStatus TryApplyBiomePaletteRepair(const BiomeDiagnostic& diagnostic, BiomePalette& inoutPalette) noexcept
{
    if (diagnostic.Repair.Kind == BiomeRepairKind::None || IsPaletteTarget(diagnostic.Target) == false)
    {
        return BiomeStatus::InvalidArgument;
    }
    if (diagnostic.Element < inoutPalette.Bindings.GetSize() &&
        inoutPalette.Bindings[diagnostic.Element].Biome.GetView() != diagnostic.Biome.GetView())
    {
        return BiomeStatus::InvalidArgument;
    }
    BiomePalette repaired;
    repaired.Id = inoutPalette.Id;
    repaired.Revision = inoutPalette.Revision;
    if (repaired.Bindings.TryAddRange({inoutPalette.Bindings.GetData(), inoutPalette.Bindings.GetSize()}) == false)
    {
        return BiomeStatus::AllocationFailed;
    }
    const BiomeStatus status = ApplyPaletteRepair(diagnostic, repaired);
    if (status == BiomeStatus::Success)
    {
        inoutPalette.Bindings.Swap(repaired.Bindings);
        inoutPalette.Id = repaired.Id;
        inoutPalette.Revision = repaired.Revision;
    }
    return status;
}
} // namespace ludus::content::procedural
