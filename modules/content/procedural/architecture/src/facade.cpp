#include "internal/facade.h"

#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/core/generation_executor.h>
#include <ludus/foundation/containers/array.hpp>

namespace ludus::content::procedural::internal
{
namespace
{
// Thanks to Pascal Müller, Peter Wonka, Simon Haegler, Andreas Ulmer and Luc Van Gool,
// "Procedural Modeling of Buildings", SIGGRAPH 2006, pp. 614–623, https://doi.org/10.1145/1179352.1141931.
// Repeat on either side of an authored opening, absorbing residual cells into the final bay.
constexpr uint32 FACADE_OPERATOR = 0x46414344; // FACD
constexpr uint32 FACADE_VERSION = 1;
constexpr uint16 SIDES = 2;
constexpr uint16 FLOORS = 2;
constexpr uint16 BRANCHES = SIDES * FLOORS;
constexpr uint16 MAX_BAYS = MAX_BUILDING_AXIS;

bool IsCovered(const BuildingInput& input, uint16 x, uint16 z) noexcept
{
    for (const PlanArea& area : input.Context)
    {
        if (x >= area.Start.X && z >= area.Start.Z && x < area.Start.X + area.Width && z < area.Start.Z + area.Depth)
        {
            return true;
        }
    }
    return false;
}

// Each branch has its own dependency key. The snapshot covers only the cells of that branch.
class SplitKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts,
                                GenerationByteWriter& outProduct) noexcept override
    {
        GenerationByteReader reader(stage.Parameters.AsView());
        const uint16 length = reader.ReadUInt16();
        const uint16 minimum = reader.ReadUInt16();
        const uint16 window = reader.ReadUInt16();
        const uint16 screen = reader.ReadUInt16();
        const uint16 wall = reader.ReadUInt16();
        const uint32 selected = reader.ReadUInt32();
        const uint16 sill = reader.ReadUInt16();
        if (minimum == 0 || length < minimum || length > MAX_BAYS)
        {
            return GenerationStatus::ConstraintFailed;
        }
        const uint16 bays = length / minimum;
        for (uint16 bay = 0; bay < bays; ++bay)
        {
            const uint16 width = bay + 1 == bays ? static_cast<uint16>(minimum + length % minimum) : minimum;
            uint16 covered = 0;
            for (uint16 i = 0; i < width; ++i)
            {
                covered += reader.ReadUInt8();
            }
            outProduct.WriteUInt16(width);
            outProduct.WriteUInt16(covered == 0 ? window : (covered == width ? wall : screen));
            outProduct.WriteUInt16(covered == 0 && ((selected >> bay) & 1U) != 0 ? sill : 0);
        }
        if (reader.IsAtEnd() == false)
        {
            return GenerationStatus::InvalidInput;
        }
        return outProduct.HasFailed() == true ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
    }

    bool IsValidProduct(const GenerationStage& stage,
                        GenerationInputProducts inputs,
                        foundation::BorrowedView<const uint8> product) noexcept override
    {
        GenerationByteWriter expected;
        if (TryExecute(stage, inputs, expected) != GenerationStatus::Success ||
            expected.GetBytes().GetSize() != product.GetSize())
        {
            return false;
        }
        for (usize i = 0; i < product.GetSize(); ++i)
        {
            if (expected.GetBytes()[i] != product[i])
            {
                return false;
            }
        }
        return true;
    }
};

const PlanDoor* FindEntrance(const BuildingInput& input) noexcept
{
    for (const PlanDoor& door : input.Doors)
    {
        if (door.Id == input.Facade.Entrance && door.To.Z == door.From.Z + 1)
        {
            return &door;
        }
    }
    return nullptr;
}
} // namespace

GenerationStatus
TrySplitFacade(const BuildingInput& input, GenerationCacheStore& inoutCache, BuildingPlan& inoutPlan) noexcept
{
    const FacadeRule& rule = input.Facade;
    if (rule.Id == 0)
    {
        return GenerationStatus::Success;
    }
    inoutPlan.Failure = PlanFailure::Facade;
    inoutPlan.Subject = rule.Id;
    const PlanDoor* entranceOrNull = FindEntrance(input);
    if (entranceOrNull == nullptr || rule.LeftWidth == 0 || rule.RightWidth == 0 || rule.SharedWindow == 0 ||
        rule.UpperWindow == 0 || rule.Screen == 0 || rule.Wall == 0)
    {
        return GenerationStatus::InvalidInput;
    }
    const PlanArea gap = entranceOrNull->Clearance;
    const uint16 right = static_cast<uint16>(gap.Start.X + gap.Width);
    const uint16 row = entranceOrNull->To.Z;
    for (uint16 x = 0; x < input.Width; ++x)
    {
        const PlanCell& cell = *inoutPlan.Find({x, row});
        if (cell.Room == 0 || (cell.IsReserved == true && (x < gap.Start.X || x >= right)))
        {
            inoutPlan.Conflict = {x, row};
            return GenerationStatus::ConstraintFailed;
        }
    }
    foundation::Array<GenerationStage> stages;
    SplitKernel kernel;
    for (uint16 branch = 0; branch < BRANCHES; ++branch)
    {
        const bool isRight = branch % SIDES != 0;
        const bool isUpper = branch >= SIDES;
        const uint16 start = isRight == true ? right : 0;
        const uint16 end = isRight == true ? input.Width : gap.Start.X;
        if (start == end)
        {
            continue;
        }
        const uint16 firstBay = isRight == true ? static_cast<uint16>(gap.Start.X / rule.LeftWidth) : 0;
        GenerationByteWriter writer;
        writer.WriteUInt16(static_cast<uint16>(end - start));
        writer.WriteUInt16(isRight == true ? rule.RightWidth : rule.LeftWidth);
        writer.WriteUInt16(isUpper == true ? rule.UpperWindow : rule.SharedWindow);
        writer.WriteUInt16(rule.Screen);
        writer.WriteUInt16(rule.Wall);
        writer.WriteUInt32(isUpper == true ? rule.UpperBays >> firstBay : 0);
        writer.WriteUInt16(isUpper == true ? rule.Sill : 0);
        for (uint16 x = start; x < end; ++x)
        {
            writer.WriteUInt8(IsCovered(input, x, row) == true ? 1 : 0);
        }
        GenerationStage stage;
        stage.Scope = input.Building;
        stage.Stage = rule.Id * static_cast<uint32>(BRANCHES) + branch;
        stage.Operator = FACADE_OPERATOR;
        stage.OperatorVersion = FACADE_VERSION;
        stage.Schema = FACADE_VERSION;
        stage.KernelOrNull = &kernel;
        if (writer.HasFailed() == true || stage.Parameters.TryAddRange(writer.GetBytes()) == false ||
            stages.TryAdd(foundation::Move(stage)) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    GenerationCoordinator coordinator(inoutCache);
    GenerationCandidate candidate;
    GenerationTrace trace(BRANCHES);
    GenerationStatus status = coordinator.TryBeginCandidate(stages.AsView(), candidate);
    if (status == GenerationStatus::Success)
    {
        status = coordinator.TryRequestAll(stages.AsView(), trace, candidate);
    }
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    for (const GenerationStageRecord& record : trace.GetRecords())
    {
        if (record.Outcome == GenerationStageOutcome::CacheHit)
        {
            ++inoutPlan.Reused;
        }
    }
    for (const GenerationProduct& product : candidate.Products)
    {
        const uint16 branch = static_cast<uint16>(product.Stage % BRANCHES);
        uint16 x = branch % SIDES == 0 ? 0 : right;
        uint16 ordinal = static_cast<uint16>(branch * MAX_BAYS);
        GenerationByteReader reader(product.Bytes.AsView());
        while (reader.GetRemainingSize() != 0)
        {
            const FacadeSlot slot{{input.Building, rule.Id, ordinal++},
                                  {x, row},
                                  reader.ReadUInt16(),
                                  static_cast<uint16>(branch / SIDES),
                                  reader.ReadUInt16(),
                                  reader.ReadUInt16()};
            if (inoutPlan.Slots.TryAdd(slot) == false)
            {
                return GenerationStatus::OutOfMemory;
            }
            x += slot.Width;
        }
    }
    inoutPlan.Failure = PlanFailure::None;
    inoutPlan.Subject = 0;
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural::internal
