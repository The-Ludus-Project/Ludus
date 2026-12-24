#include "internal/world_cell_resolution.h"

#include <ludus/foundation/containers/sort.hpp>

namespace ludus::content::world_cell_cook
{
namespace format = world_cell_format;

using world_cells::WorldCellDependencyLevel;
using world_cells::WorldCellReferenceKind;

namespace
{
bool IsTextValid(std::string_view text) noexcept
{
    return text.empty() == false && text.size() <= format::MAX_STRING_BYTES;
}

bool AreBoundsValid(const WorldCellObjectInput& object) noexcept
{
    return math::IsFinite(object.Pivot) == true && math::IsFinite(object.Minimum) == true &&
           math::IsFinite(object.Maximum) == true && object.Minimum.X <= object.Maximum.X &&
           object.Minimum.Y <= object.Maximum.Y && object.Minimum.Z <= object.Maximum.Z;
}

/// Input indices ordered by ID. Equal IDs keep input order, so a duplicate names the later record.
template <typename InputType>
bool TryOrderById(foundation::BorrowedView<const InputType> inputs, foundation::Array<uint32>& outOrder) noexcept
{
    if (outOrder.TryResize(inputs.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < inputs.GetSize(); ++i)
    {
        outOrder[i] = static_cast<uint32>(i);
    }
    foundation::Sort(outOrder.GetData(), outOrder.GetSize(), [inputs](uint32 left, uint32 right) noexcept {
        const std::string_view leftId = inputs[left].Id;
        const std::string_view rightId = inputs[right].Id;
        return leftId == rightId ? left < right : leftId < rightId;
    });
    return true;
}

/// Rank of an ID in an order made by TryOrderById, or NO_INDEX.
template <typename InputType>
uint32 FindRank(foundation::BorrowedView<const InputType> inputs,
                foundation::BorrowedView<const uint32> order,
                std::string_view id) noexcept
{
    usize low = 0;
    usize high = order.GetSize();
    while (low < high)
    {
        const usize middle = low + (high - low) / 2;
        if (inputs[order[middle]].Id < id)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    return low < order.GetSize() && inputs[order[low]].Id == id ? static_cast<uint32>(low) : format::NO_INDEX;
}

/// Resolves links of one input object into the world's tables.
class LinkResolver final
{
public:
    // NOLINTBEGIN(bugprone-easily-swappable-parameters): objects, then assets, as in the input.
    LinkResolver(const WorldCellCookInput& input,
                 const foundation::Array<uint32>& objectOrder,
                 const foundation::Array<uint32>& assetOrder,
                 WorldCellCookReport& inoutReport) noexcept
        : mInput(input), mObjectOrder(objectOrder), mAssetOrder(assetOrder), mReport(inoutReport)
    {
    }
    // NOLINTEND(bugprone-easily-swappable-parameters)

    /// Appends the object's canonical references. Exact repeats collapse into one.
    [[nodiscard]] bool TryResolveReferences(uint32 inputIndex,
                                            RecordRun& outRun,
                                            foundation::Array<ResolvedReference>& inoutReferences) noexcept
    {
        const foundation::BorrowedView<const WorldCellReferenceInput> references =
            mInput.Objects[inputIndex].References;
        const usize first = inoutReferences.GetSize();
        for (usize i = 0; i < references.GetSize(); ++i)
        {
            const WorldCellReferenceInput& reference = references[i];
            WorldCellProblem problem = { .Object = inputIndex, .Item = i };
            if (IsTextValid(reference.Relation) == false || IsTextValid(reference.Target) == false)
            {
                problem.Kind = WorldCellProblemKind::ReferenceText;
                if (TryReportProblem(problem, mReport) == false)
                {
                    return false;
                }
                continue;
            }
            ResolvedReference resolved =
            {
                .Relation = reference.Relation,
                .Target = reference.Target,
                .Kind = reference.Kind,
            };
            if (reference.Kind != WorldCellReferenceKind::External)
            {
                resolved.Object = FindRank(mInput.Objects, mObjectOrder.AsView(), reference.Target);
                if (resolved.Object == format::NO_INDEX)
                {
                    problem.Kind = WorldCellProblemKind::MissingTarget;
                    if (TryReportProblem(problem, mReport) == false)
                    {
                        return false;
                    }
                    continue;
                }
            }
            if (inoutReferences.TryAdd(resolved) == false)
            {
                return false;
            }
        }
        ResolvedReference* run = inoutReferences.GetData() + first;
        const usize count = inoutReferences.GetSize() - first;
        foundation::Sort(run, count, isReferenceBefore);
        const usize kept = compactRun(run, count, [](const ResolvedReference& left, const ResolvedReference& right) {
            return isReferenceBefore(left, right) == false;
        });
        inoutReferences.RemoveRange(first + kept, first + count);
        outRun = { .First = first, .Count = kept };
        return true;
    }

    /// Appends the object's uses, one per asset at its strongest level.
    [[nodiscard]] bool
    TryResolveUses(uint32 inputIndex, RecordRun& outRun, foundation::Array<ResolvedUse>& inoutUses) noexcept
    {
        const foundation::BorrowedView<const WorldCellDependencyInput> dependencies =
            mInput.Objects[inputIndex].Dependencies;
        const usize first = inoutUses.GetSize();
        for (usize i = 0; i < dependencies.GetSize(); ++i)
        {
            const uint32 rank = FindRank(mInput.Assets, mAssetOrder.AsView(), dependencies[i].Asset);
            if (rank == format::NO_INDEX)
            {
                const WorldCellProblem problem =
                {
                    .Kind = WorldCellProblemKind::MissingDependency,
                    .Object = inputIndex,
                    .Item = i,
                };
                if (TryReportProblem(problem, mReport) == false)
                {
                    return false;
                }
                continue;
            }
            // The rank orders the run by asset ID; it becomes the input index below.
            if (inoutUses.TryAdd(ResolvedUse{ .Asset = rank, .Level = dependencies[i].Level }) == false)
            {
                return false;
            }
        }
        ResolvedUse* run = inoutUses.GetData() + first;
        const usize count = inoutUses.GetSize() - first;
        // Required sorts before Optional, so the first use of an asset is its strongest.
        foundation::Sort(run, count, [](const ResolvedUse& left, const ResolvedUse& right) noexcept {
            return left.Asset != right.Asset ? left.Asset < right.Asset : left.Level < right.Level;
        });
        const usize kept = compactRun(run, count, [](const ResolvedUse& left, const ResolvedUse& right) {
            return left.Asset == right.Asset;
        });
        for (usize i = 0; i < kept; ++i)
        {
            run[i].Asset = mAssetOrder[run[i].Asset];
        }
        inoutUses.RemoveRange(first + kept, first + count);
        outRun = { .First = first, .Count = kept };
        return true;
    }

private:
    [[nodiscard]] static bool isReferenceBefore(const ResolvedReference& left, const ResolvedReference& right) noexcept
    {
        if (left.Relation != right.Relation)
        {
            return left.Relation < right.Relation;
        }
        return left.Target != right.Target ? left.Target < right.Target : left.Kind < right.Kind;
    }

    /// Keeps the first of each group of equal neighbours. @return The number kept.
    template <typename RecordType, typename AreEqual>
    [[nodiscard]] static usize compactRun(RecordType* run, usize count, const AreEqual& areEqual) noexcept
    {
        usize kept = 0;
        for (usize i = 0; i < count; ++i)
        {
            if (kept == 0 || areEqual(run[kept - 1], run[i]) == false)
            {
                run[kept] = run[i];
                ++kept;
            }
        }
        return kept;
    }

    const WorldCellCookInput& mInput;
    const foundation::Array<uint32>& mObjectOrder;
    const foundation::Array<uint32>& mAssetOrder;
    WorldCellCookReport& mReport;
};

/// Checks the records themselves, before links are followed.
bool TryCheckRecords(const WorldCellCookInput& input,
                     const foundation::Array<uint32>& objectOrder,
                     const foundation::Array<uint32>& assetOrder,
                     WorldCellCookReport& inoutReport) noexcept
{
    bool isOk = true;
    const auto report = [&isOk, &inoutReport](WorldCellProblemKind kind, usize index) noexcept {
        isOk = isOk == true && TryReportProblem({ .Kind = kind, .Object = index }, inoutReport) == true;
    };
    for (usize i = 0; i < objectOrder.GetSize() && isOk == true; ++i)
    {
        const uint32 index = objectOrder[i];
        const WorldCellObjectInput& object = input.Objects[index];
        if (IsTextValid(object.Id) == false)
        {
            report(WorldCellProblemKind::ObjectId, index);
        }
        else if (i > 0 && input.Objects[objectOrder[i - 1]].Id == object.Id)
        {
            report(WorldCellProblemKind::DuplicateObject, index);
        }
        if (AreBoundsValid(object) == false)
        {
            report(WorldCellProblemKind::ObjectBounds, index);
        }
    }
    for (usize i = 0; i < assetOrder.GetSize() && isOk == true; ++i)
    {
        const uint32 index = assetOrder[i];
        const WorldCellAssetInput& asset = input.Assets[index];
        if (IsTextValid(asset.Id) == false || IsTextValid(asset.Kind) == false)
        {
            report(WorldCellProblemKind::AssetText, index);
        }
        else if (i > 0 && input.Assets[assetOrder[i - 1]].Id == asset.Id)
        {
            report(WorldCellProblemKind::DuplicateAsset, index);
        }
    }
    return isOk;
}
} // namespace

bool TryReportProblem(const WorldCellProblem& problem, WorldCellCookReport& inoutReport) noexcept
{
    ++inoutReport.ProblemCount;
    return inoutReport.Problems.GetSize() >= MAX_REPORTED_PROBLEMS || inoutReport.Problems.TryAdd(problem) == true;
}

WorldCellCookStatus
ResolveWorld(const WorldCellCookInput& input, ResolvedWorld& outWorld, WorldCellCookReport& inoutReport) noexcept
{
    if (input.Objects.GetSize() > format::MAX_OBJECTS || input.Assets.GetSize() > format::MAX_DEPENDENCIES)
    {
        inoutReport.Diagnostic =
        {
            .Status = world_cells::WorldCellStatus::LimitExceeded,
            .Issue = world_cells::WorldCellIssue::Count,
        };
        return WorldCellCookStatus::LimitExceeded;
    }
    foundation::Array<uint32> objectOrder;
    foundation::Array<uint32> assetOrder;
    ResolvedWorld world;
    if (TryOrderById(input.Objects, objectOrder) == false || TryOrderById(input.Assets, assetOrder) == false ||
        world.Objects.TryResize(objectOrder.GetSize()) == false ||
        TryCheckRecords(input, objectOrder, assetOrder, inoutReport) == false)
    {
        return WorldCellCookStatus::OutOfMemory;
    }
    LinkResolver resolver(input, objectOrder, assetOrder, inoutReport);
    for (usize i = 0; i < objectOrder.GetSize(); ++i)
    {
        ResolvedObject& object = world.Objects[i];
        object.Input = objectOrder[i];
        if (resolver.TryResolveReferences(object.Input, object.References, world.References) == false ||
            resolver.TryResolveUses(object.Input, object.Uses, world.Uses) == false)
        {
            return WorldCellCookStatus::OutOfMemory;
        }
    }
    if (inoutReport.ProblemCount > 0)
    {
        return WorldCellCookStatus::InvalidWorld;
    }
    outWorld = Move(world);
    return WorldCellCookStatus::Ok;
}
} // namespace ludus::content::world_cell_cook
