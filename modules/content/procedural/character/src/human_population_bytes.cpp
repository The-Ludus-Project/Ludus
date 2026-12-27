#include "internal/human_population.h"

#include "internal/human_mesh.h"

#include <ludus/content/procedural/core/generation_bytes.h>

namespace ludus::content::procedural
{
namespace
{
using foundation::BorrowedView;
constexpr uint32 POPULATION_TAG = 0x37504F50; // POP7
constexpr uint32 POPULATION_VERSION = 1;

bool TryReadRecipe(GenerationByteReader& inoutReader, HumanPersonRecipe& outRecipe) noexcept
{
    outRecipe.Id = inoutReader.ReadUInt64();
    outRecipe.Body = inoutReader.ReadUInt32();
    outRecipe.LockedFace = inoutReader.ReadUInt32();
    outRecipe.LockedStyle = inoutReader.ReadUInt32();
    outRecipe.CosmeticReroll = inoutReader.ReadUInt32();
    const uint32 length = inoutReader.ReadUInt32();
    if (length > MAX_RESOURCE_ID_BYTES)
    {
        return false;
    }
    for (uint32 i = 0; i < length; ++i)
    {
        outRecipe.Stage.Data[i] = static_cast<char>(inoutReader.ReadUInt8());
    }
    outRecipe.Stage.Length = length;
    return inoutReader.HasFailed() == false && (length == 0 || ValidId(outRecipe.Stage.View()) == true);
}
} // namespace

GenerationStatus human::TryEncodePopulation(const HumanPopulationPlan& plan, HumanPopulation& inoutCandidate) noexcept
{
    GenerationByteWriter writer;
    writer.WriteUInt32(POPULATION_TAG);
    writer.WriteUInt32(POPULATION_VERSION);
    writer.WriteUInt64(plan.Seed);
    writer.WriteUInt64(plan.Revision);
    writer.WriteUInt32(static_cast<uint32>(inoutCandidate.People.GetSize()));
    GenerationByteWriter resolved;
    for (const HumanResident& person : inoutCandidate.People)
    {
        const HumanPersonRecipe& recipe = person.Recipe;
        writer.WriteUInt64(recipe.Id);
        writer.WriteUInt32(recipe.Body);
        writer.WriteUInt32(recipe.LockedFace);
        writer.WriteUInt32(recipe.LockedStyle);
        writer.WriteUInt32(recipe.CosmeticReroll);
        WriteText(recipe.Stage.View(), writer);
        resolved.WriteUInt32(person.Body);
        resolved.WriteUInt32(person.Face);
        resolved.WriteUInt32(person.Style);
        resolved.WriteUInt32(person.Cosmetic);
        resolved.WriteDigest(person.Build);
        resolved.WriteDigest(person.Identity);
        resolved.WriteDigest(person.Appearance);
    }
    writer.WriteDigest(resolved.ComputeDigest());
    writer.WriteDigest(writer.ComputeDigest());
    if (writer.HasFailed() == true || resolved.HasFailed() == true ||
        inoutCandidate.Snapshot.TryAddRange(writer.GetBytes()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    return GenerationStatus::Success;
}

GenerationStatus TryLoadHumanPopulation(const HumanPopulationPlan& plan,
                                        BorrowedView<const uint8> snapshot,
                                        GenerationCacheStore& inoutCache,
                                        GenerationTrace& inoutTrace,
                                        HumanPopulation& inoutPopulation,
                                        HumanPopulationReport& outReport) noexcept
{
    outReport = {};
    if (snapshot.IsValid() == false)
    {
        return GenerationStatus::InvalidInput;
    }
    GenerationByteReader reader{snapshot};
    if (reader.ReadUInt32() != POPULATION_TAG || reader.ReadUInt32() != POPULATION_VERSION ||
        reader.ReadUInt64() != plan.Seed || reader.ReadUInt64() != plan.Revision)
    {
        return GenerationStatus::InvalidInput;
    }
    const uint32 count = reader.ReadUInt32();
    if (count == 0 || count > MAX_HUMAN_PEOPLE)
    {
        return GenerationStatus::InvalidInput;
    }
    foundation::StaticArray<HumanPersonRecipe, MAX_HUMAN_PEOPLE> people{};
    for (usize i = 0; i < count; ++i)
    {
        if (TryReadRecipe(reader, people[i]) == false || (i > 0 && people[i - 1].Id >= people[i].Id))
        {
            return GenerationStatus::InvalidInput;
        }
    }
    (void)reader.ReadDigest();
    const GenerationDigest checksum = reader.ReadDigest();
    if (reader.IsAtEnd() == false ||
        checksum != ComputeGenerationDigest({snapshot.GetDataOrNull(), snapshot.GetSize() - GENERATION_DIGEST_BYTES}))
    {
        return GenerationStatus::InvalidInput;
    }
    HumanPopulation candidate;
    const GenerationStatus status =
        TryCookHumanPopulation(plan, {people.GetData(), count}, inoutCache, inoutTrace, candidate, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    // Same canonical inputs and resolved products must reproduce the entire record.
    if (candidate.Snapshot.GetSize() != snapshot.GetSize())
    {
        return GenerationStatus::InvalidInput;
    }
    for (usize i = 0; i < snapshot.GetSize(); ++i)
    {
        if (candidate.Snapshot[i] != snapshot[i])
        {
            return GenerationStatus::InvalidInput;
        }
    }
    inoutPopulation = foundation::Move(candidate);
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural
