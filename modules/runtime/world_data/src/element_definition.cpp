#include "internal/element_definition.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "internal/schema_text.hpp"

#include <string_view>

namespace ludus::runtime::world_data::internal
{
namespace
{
using content::identity_records::WorldQueryCardinality;

[[nodiscard]] bool IsFloatingPoint(HostType type) noexcept
{
    return type == HostType::Float32 || type == HostType::Float64;
}

[[nodiscard]] bool IsBefore(const SavedElement& left, const SavedElement& right) noexcept
{
    const std::string_view leftEntity = left.Entity.View();
    const std::string_view rightEntity = right.Entity.View();
    return leftEntity != rightEntity ? leftEntity < rightEntity : CompareDigests(left.Key, right.Key) < 0;
}

[[nodiscard]] const ElementField* FindFieldOrNull(const ElementDefinition& definition, std::string_view name) noexcept
{
    for (usize i = 0; i < definition.FieldCount; ++i)
    {
        if (definition.Fields[i].Name.View() == name)
        {
            return &definition.Fields[i];
        }
    }
    return nullptr;
}

[[nodiscard]] WorldDataStatus CompileField(const WorldElementField& field,
                                           WorldElementSpace space,
                                           ElementDefinition& inoutDefinition,
                                           WorldDataError& outError) noexcept
{
    const render_script_staging::WorldRecordInput& input = field.Input;
    ElementField& compiled = inoutDefinition.Fields[inoutDefinition.FieldCount];
    if (input.Name.IsValid() == false || input.Unit.IsValid() == false || input.Space.IsValid() == false ||
        compiled.Name.Set(GetText(input.Name)) == false || compiled.Unit.Set(GetText(input.Unit)) == false ||
        compiled.Space.Set(GetText(input.Space)) == false || compiled.Name.Length == 0 || input.Lanes == 0 ||
        input.Lanes > render_script_staging::MAX_VECTOR_LANES || input.Type > HostType::UInt32 ||
        field.Kind > WorldElementFieldKind::Direction ||
        FindFieldOrNull(inoutDefinition, compiled.Name.View()) != nullptr)
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    "Give each field of the element operation a unique name, a host type and 1 to 4 lanes");
    }
    if (field.Kind != WorldElementFieldKind::Value)
    {
        const std::string_view unit = field.Kind == WorldElementFieldKind::Point ? "m" : "";
        if (input.Lanes != SPATIAL_LANES || IsFloatingPoint(input.Type) == false || compiled.Unit.View() != unit ||
            compiled.Space.View() != "Local")
        {
            return Fail(outError,
                        WorldDataStatus::InvalidPlan,
                        "Declare a point or direction field of the element operation with three floating-point "
                        "lanes, space Local, and unit m for a point only");
        }
        if (space == WorldElementSpace::World)
        {
            (void)compiled.Space.Set("World");
            inoutDefinition.HasPose = true;
            inoutDefinition.HasDirection =
                inoutDefinition.HasDirection == true || field.Kind == WorldElementFieldKind::Direction;
        }
    }
    compiled.Type = input.Type;
    compiled.Lanes = input.Lanes;
    compiled.Kind = field.Kind;
    compiled.FirstLane = inoutDefinition.LaneCount;
    inoutDefinition.LaneCount += input.Lanes;
    ++inoutDefinition.FieldCount;
    return WorldDataStatus::Ready;
}

[[nodiscard]] WorldDataStatus CompileOperation(const WorldElementPlan& plan,
                                               const WorldElementOperation& operation,
                                               ElementDefinition& inoutDefinition,
                                               WorldDataError& outError) noexcept
{
    if (operation.InputDomain != plan.InputDomain || operation.ElementType != plan.ElementType)
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    "Choose the input domain and element type of the selected element operation");
    }
    const usize fieldCount = operation.Fields.GetSize();
    const usize componentCount = operation.Components.GetSize();
    if (operation.Fields.IsValid() == false || fieldCount == 0 || fieldCount > MAX_ELEMENT_FIELDS ||
        operation.Components.IsValid() == false || componentCount > MAX_ELEMENT_COMPONENTS ||
        operation.MaxElements == 0 || inoutDefinition.OperationId.Set(operation.Id) == false)
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    "Let the element operation declare 1 to 16 fields, up to 8 components and a positive bound");
    }
    for (const WorldElementField& field : operation.Fields)
    {
        const WorldDataStatus status = CompileField(field, plan.Space, inoutDefinition, outError);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    for (const std::string_view component : operation.Components)
    {
        if (component.empty() == true ||
            inoutDefinition.Components[inoutDefinition.ComponentCount++].Set(component) == false)
        {
            return Fail(outError,
                        WorldDataStatus::InvalidPlan,
                        "Give the components of the element operation valid component IDs");
        }
    }
    if (plan.Coverage == WorldElementCoverage::Complete && operation.CanProveCoverage == false)
    {
        return Fail(outError,
                    WorldDataStatus::Unsupported,
                    "Accept partial coverage, or choose an element operation that can prove complete coverage");
    }
    inoutDefinition.MaxPerSource = operation.MaxElements;
    return WorldDataStatus::Ready;
}

/// Check the temporary storage that the bound allows, including the keys and both copies of the lanes.
[[nodiscard]] WorldDataStatus CheckStorage(const ElementDefinition& definition, WorldDataError& outError) noexcept
{
    const usize elementBytes =
        2 * definition.LaneCount * sizeof(HostValue) + sizeof(Digest) + sizeof(uint32) + sizeof(uint8);
    const usize allowed = MAX_ELEMENT_STORAGE_BYTES / elementBytes;
    if (definition.MaxElements == 0)
    {
        return Fail(outError, WorldDataStatus::InvalidPlan, "Set a positive bound on the extracted elements");
    }
    return definition.MaxElements <= allowed
               ? WorldDataStatus::Ready
               : FailBound(outError,
                           WorldDataStatus::InvalidPlan,
                           {
                               .Required = definition.MaxElements,
                               .What = "declared elements",
                               .Allowed = allowed,
                               .Repair = "Lower the element bound to fit the 64 MiB of temporary storage",
                           });
}

[[nodiscard]] WorldDataStatus
CompileFilter(const WorldElementFilter& filter, ElementDefinition& inoutDefinition, WorldDataError& outError) noexcept
{
    if (filter.Predicates.IsValid() == false || filter.Predicates.GetSize() > MAX_ELEMENT_PREDICATES)
    {
        return Fail(outError, WorldDataStatus::InvalidPlan, "Declare up to 8 element predicates");
    }
    for (const WorldElementPredicate& predicate : filter.Predicates)
    {
        const ElementField* fieldOrNull = FindFieldOrNull(inoutDefinition, predicate.Field);
        if (fieldOrNull == nullptr || predicate.Lane >= fieldOrNull->Lanes ||
            predicate.Comparison > WorldElementComparison::GreaterEqual ||
            foundation::math::IsFinite(predicate.Value) == false)
        {
            return Fail(outError,
                        WorldDataStatus::InvalidPlan,
                        "Compare an existing lane of an element field with a finite value");
        }
        inoutDefinition.Predicates[inoutDefinition.PredicateCount++] =
        {
            .Lane = fieldOrNull->FirstLane + predicate.Lane,
            .Comparison = predicate.Comparison,
            .Value = predicate.Value,
        };
    }
    inoutDefinition.HasSubset = filter.HasSubset;
    if (filter.Subset.IsValid() == false || (filter.HasSubset == false && filter.Subset.IsEmpty() == false) ||
        filter.Subset.GetSize() > inoutDefinition.MaxElements)
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    "Enable the saved element subset and keep it within the element bound");
    }
    Array<SavedElement> saved;
    if (saved.TryResize(filter.Subset.GetSize()) == false ||
        inoutDefinition.Subset.TryEnsureCapacity(filter.Subset.GetSize()) == false)
    {
        return FailMemory(outError);
    }
    for (usize i = 0; i < saved.GetSize(); ++i)
    {
        saved[i].Key = filter.Subset[i].Key;
        if (filter.Subset[i].Entity.empty() == true || saved[i].Entity.Set(filter.Subset[i].Entity) == false)
        {
            return Fail(outError, WorldDataStatus::InvalidPlan, "Give each saved element a valid entity key");
        }
    }
    foundation::Sort(saved.GetData(), saved.GetSize(), IsBefore);
    for (usize i = 0; i < saved.GetSize(); ++i)
    {
        if ((i == 0 || IsBefore(saved[i - 1], saved[i]) == true) && inoutDefinition.Subset.TryAdd(saved[i]) == false)
        {
            return FailMemory(outError);
        }
    }
    return WorldDataStatus::Ready;
}

[[nodiscard]] bool Compare(float64 number, const ElementPredicate& predicate) noexcept
{
    switch (predicate.Comparison)
    {
        case WorldElementComparison::Equal:
            return number == predicate.Value;
        case WorldElementComparison::NotEqual:
            return number != predicate.Value;
        case WorldElementComparison::Less:
            return number < predicate.Value;
        case WorldElementComparison::LessEqual:
            return number <= predicate.Value;
        case WorldElementComparison::Greater:
            return number > predicate.Value;
        default:
            return number >= predicate.Value;
    }
}

[[nodiscard]] bool IsSaved(const ElementDefinition& definition, std::string_view entity, const Digest& key) noexcept
{
    usize first = 0;
    usize last = definition.Subset.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        const SavedElement& saved = definition.Subset[middle];
        const std::string_view savedEntity = saved.Entity.View();
        if (savedEntity == entity && saved.Key == key)
        {
            return true;
        }
        if (savedEntity < entity || (savedEntity == entity && CompareDigests(saved.Key, key) < 0))
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return false;
}
} // namespace

int32 CompareDigests(const Digest& left, const Digest& right) noexcept
{
    for (usize i = 0; i < sizeof(left.Data); ++i)
    {
        if (left.Data[i] != right.Data[i])
        {
            return left.Data[i] < right.Data[i] ? -1 : 1;
        }
    }
    return 0;
}

bool ElementDefinition::UsesComponent(std::string_view component) const noexcept
{
    for (usize i = 0; i < ComponentCount; ++i)
    {
        if (Components[i].View() == component)
        {
            return true;
        }
    }
    return false;
}

bool ElementDefinition::HasSameExtraction(const ElementDefinition& other) const noexcept
{
    return ProviderOrNull == other.ProviderOrNull && OperationId.View() == other.OperationId.View() &&
           HasPose == other.HasPose && LaneCount == other.LaneCount;
}

bool ElementDefinition::Keeps(std::string_view entity, const Digest& key, const HostValue* lanes) const noexcept
{
    if (HasSubset == true && IsSaved(*this, entity, key) == false)
    {
        return false;
    }
    for (usize i = 0; i < PredicateCount; ++i)
    {
        if (Compare(lanes[Predicates[i].Lane].Number, Predicates[i]) == false)
        {
            return false;
        }
    }
    return true;
}

WorldDataStatus
CompileElements(const WorldElementPlan& plan, ElementDefinition& outDefinition, WorldDataError& outError) noexcept
{
    outDefinition = {};
    if (plan.ProviderOrNull == nullptr)
    {
        return plan.Operation.empty() == true ? WorldDataStatus::Ready
                                              : Fail(outError,
                                                     WorldDataStatus::Unsupported,
                                                     "Connect a provider that supports the selected element operation");
    }
    if (plan.Space > WorldElementSpace::World || plan.Coverage > WorldElementCoverage::Partial ||
        plan.Cardinality > WorldQueryCardinality::ExactlyOne)
    {
        return Fail(outError, WorldDataStatus::InvalidPlan, "Choose a listed element space, coverage and cardinality");
    }
    const BorrowedView<const WorldElementOperation> operations = plan.ProviderOrNull->GetOperations();
    usize index = 0;
    while (index < operations.GetSize() && operations[index].Id != plan.Operation)
    {
        ++index;
    }
    if (plan.Operation.empty() == true || index == operations.GetSize())
    {
        return Fail(outError,
                    WorldDataStatus::Unsupported,
                    "Choose an element operation that the connected provider lists");
    }
    outDefinition.ProviderOrNull = plan.ProviderOrNull;
    outDefinition.Operation = index;
    outDefinition.MaxElements = plan.MaxElements;
    outDefinition.IsExactlyOne = plan.Cardinality == WorldQueryCardinality::ExactlyOne;
    outDefinition.ShouldRejectOmissions = plan.Coverage == WorldElementCoverage::Complete;
    WorldDataStatus status = CompileOperation(plan, operations[index], outDefinition, outError);
    if (status == WorldDataStatus::Ready)
    {
        status = CheckStorage(outDefinition, outError);
    }
    return status == WorldDataStatus::Ready ? CompileFilter(plan.Filter, outDefinition, outError) : status;
}

WorldDataStatus CompileElementColumn(const WorldDataColumn& column,
                                     const ElementDefinition& definition,
                                     usize& outFirstLane,
                                     WorldDataError& outError) noexcept
{
    const ElementField* fieldOrNull = FindFieldOrNull(definition, column.Property);
    if (fieldOrNull == nullptr || column.Component.empty() == false || column.Entity.empty() == false)
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    definition.IsActive() == true
                        ? "Name a field of the selected element operation in the Element column"
                        : "Select an element operation before mapping an Element column");
    }
    const render_script_staging::WorldRecordInput& input = column.Input;
    if (input.Unit.IsValid() == false || input.Space.IsValid() == false || input.Type != fieldOrNull->Type ||
        input.Lanes != fieldOrNull->Lanes || GetText(input.Unit) != fieldOrNull->Unit.View() ||
        GetText(input.Space) != fieldOrNull->Space.View())
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    "Declare the Element column with the type, lanes and unit of its field, and the space chosen "
                    "for the elements");
    }
    outFirstLane = fieldOrNull->FirstLane;
    return WorldDataStatus::Ready;
}
} // namespace ludus::runtime::world_data::internal
