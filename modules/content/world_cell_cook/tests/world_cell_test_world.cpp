#include "world_cell_test_world.h"

#include <catch2/catch_test_macros.hpp>

namespace ludus::content::world_cell_cook::tests
{
using world_cells::WorldCell;
using world_cells::WorldCellAddress;
using world_cells::WorldCellDiagnostic;
using world_cells::WorldCellEntry;
using world_cells::WorldCellManifestView;
using world_cells::WorldCellObject;
using world_cells::WorldCellStatus;

namespace
{
Digest HashText(std::string_view text, uint8 revision) noexcept
{
    Digest digest = Hash({reinterpret_cast<const uint8*>(text.data()), text.size()});
    digest.Data[0] = static_cast<uint8>(digest.Data[0] ^ revision);
    return digest;
}

template <typename ElementType>
void ReverseElements(foundation::Array<ElementType>& inoutElements)
{
    for (usize i = 0; i < inoutElements.GetSize() / 2; ++i)
    {
        ElementType& left = inoutElements[i];
        ElementType& right = inoutElements[inoutElements.GetSize() - 1 - i];
        ElementType saved = foundation::Move(left);
        left = foundation::Move(right);
        right = foundation::Move(saved);
    }
}
} // namespace

TestObject& TestWorld::AddBox(std::string_view id, float64 x, float64 z, float64 halfExtent)
{
    TestObject& object = mObjects.AddInPlace();
    object.Input.Id = id;
    object.Input.SourceDigest = HashText(id, 0);
    object.Input.Pivot = math::Vector3d{x, 0.0, z};
    object.Input.Minimum = math::Vector3d{x - halfExtent, -halfExtent, z - halfExtent};
    object.Input.Maximum = math::Vector3d{x + halfExtent, halfExtent, z + halfExtent};
    return object;
}

TestObject& TestWorld::AddWorldWide(std::string_view id)
{
    TestObject& object = mObjects.AddInPlace();
    object.Input.Id = id;
    object.Input.SourceDigest = HashText(id, 0);
    object.Input.Scope = WorldCellObjectScope::WorldWide;
    return object;
}

void TestWorld::AddAsset(std::string_view id, std::string_view kind, uint64 bytes, uint8 revision)
{
    mAssets.Add({ .Id = id, .Kind = kind, .Key = HashText(id, revision), .Bytes = bytes });
}

usize TestWorld::GetIndex(std::string_view id) const
{
    usize index = 0;
    while (index < mObjects.GetSize() && mObjects[index].Input.Id != id)
    {
        ++index;
    }
    REQUIRE(index < mObjects.GetSize());
    return index;
}

TestObject& TestWorld::Get(std::string_view id)
{
    return mObjects[GetIndex(id)];
}

void TestWorld::Move(std::string_view id, float64 x, float64 z)
{
    WorldCellObjectInput& input = Get(id).Input;
    const float64 halfExtent = (input.Maximum.X - input.Minimum.X) / 2.0;
    input.Pivot = math::Vector3d{x, 0.0, z};
    input.Minimum = math::Vector3d{x - halfExtent, -halfExtent, z - halfExtent};
    input.Maximum = math::Vector3d{x + halfExtent, halfExtent, z + halfExtent};
}

void TestWorld::Require(std::string_view id, std::string_view relation, std::string_view target)
{
    Refer(id, relation, target, world_cells::WorldCellReferenceKind::Required);
}

void TestWorld::Refer(std::string_view id,
                      std::string_view relation,
                      std::string_view target,
                      world_cells::WorldCellReferenceKind kind)
{
    Get(id).References.Add({ .Relation = relation, .Target = target, .Kind = kind });
}

void TestWorld::Use(std::string_view id, std::string_view asset, world_cells::WorldCellDependencyLevel level)
{
    Get(id).Dependencies.Add({ .Asset = asset, .Level = level });
}

void TestWorld::Remove(std::string_view id)
{
    mObjects.RemoveAt(GetIndex(id));
}

void TestWorld::Reverse()
{
    ReverseElements(mObjects);
    ReverseElements(mAssets);
    for (TestObject& object : mObjects)
    {
        ReverseElements(object.References);
        ReverseElements(object.Dependencies);
    }
}

WorldCellCookInput TestWorld::MakeInput()
{
    mInputs.Clear();
    for (const TestObject& object : mObjects)
    {
        WorldCellObjectInput input = object.Input;
        input.References = object.References.AsView();
        input.Dependencies = object.Dependencies.AsView();
        mInputs.Add(input);
    }
    WorldCellCookInput input;
    input.WorldId = "worlds/test";
    input.Objects = mInputs.AsView();
    input.Assets = mAssets.AsView();
    return input;
}

WorldCellCookStatus TestWorld::Cook(const WorldCellPartition& partition,
                                    const WorldCellCookSettings& settings,
                                    foundation::Array<uint8>& outManifest,
                                    WorldCellCookReport& outReport)
{
    return CookWorldCells(MakeInput(), partition, settings, outManifest, outReport);
}

foundation::Array<uint8> TestWorld::Cook()
{
    foundation::Array<uint8> manifest;
    WorldCellCookReport report;
    REQUIRE(Cook(RegularGridPartition{}, {}, manifest, report) == WorldCellCookStatus::Ok);
    return manifest;
}

WorldCellManifestView OpenManifest(const foundation::Array<uint8>& bytes)
{
    WorldCellManifestView view;
    WorldCellDiagnostic diagnostic;
    REQUIRE(
        world_cells::ReadWorldCellManifest(bytes.AsView(), world_cell_format::MAX_MANIFEST_BYTES, view, diagnostic) ==
        WorldCellStatus::Ok);
    return view;
}

bool AreBytesEqual(const foundation::Array<uint8>& left, const foundation::Array<uint8>& right)
{
    if (left.GetSize() != right.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < left.GetSize(); ++i)
    {
        if (left[i] != right[i])
        {
            return false;
        }
    }
    return true;
}

uint32 GetEntryFlags(const WorldCellManifestView& view, const WorldCellAddress& address, std::string_view id)
{
    usize cellIndex = 0;
    usize objectIndex = 0;
    REQUIRE(view.TryFindObject(id, objectIndex) == WorldCellStatus::Ok);
    if (view.TryFindCell(address, cellIndex) != WorldCellStatus::Ok)
    {
        return 0;
    }
    WorldCell cell;
    REQUIRE(view.TryGetCell(cellIndex, cell) == WorldCellStatus::Ok);
    for (usize i = 0; i < cell.EntryCount; ++i)
    {
        WorldCellEntry entry;
        REQUIRE(view.TryGetEntry(cell.FirstEntry + i, entry) == WorldCellStatus::Ok);
        if (entry.Object == objectIndex)
        {
            return entry.Flags;
        }
    }
    return 0;
}

WorldCellObject FindObject(const WorldCellManifestView& view, std::string_view id)
{
    usize index = 0;
    WorldCellObject object;
    REQUIRE(view.TryFindObject(id, index) == WorldCellStatus::Ok);
    REQUIRE(view.TryGetObject(index, object) == WorldCellStatus::Ok);
    return object;
}

WorldCell FindCell(const WorldCellManifestView& view, const WorldCellAddress& address)
{
    usize index = 0;
    WorldCell cell;
    REQUIRE(view.TryFindCell(address, index) == WorldCellStatus::Ok);
    REQUIRE(view.TryGetCell(index, cell) == WorldCellStatus::Ok);
    return cell;
}

WorldCellAddress GetOwner(const WorldCellManifestView& view, std::string_view id)
{
    WorldCell cell;
    REQUIRE(view.TryGetCell(FindObject(view, id).OwnerCell, cell) == WorldCellStatus::Ok);
    return cell.Address;
}
} // namespace ludus::content::world_cell_cook::tests
