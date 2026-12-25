#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/world_cell_cook/world_cell_cook.h>

namespace ludus::content::world_cell_cook::tests
{
/// Object under construction. String views must have static storage.
struct TestObject final
{
    WorldCellObjectInput Input{};
    foundation::Array<WorldCellReferenceInput> References;
    foundation::Array<WorldCellDependencyInput> Dependencies;
};

/// Editable World whose source order can be reversed.
class TestWorld final
{
public:
    /// Adds a cube of the given half extent.
    TestObject& AddBox(std::string_view id, float64 x, float64 z, float64 halfExtent = 1.0);
    /// Adds an object without a bounded location.
    TestObject& AddWorldWide(std::string_view id);
    /// Adds an artifact whose key derives from its ID and revision.
    void AddAsset(std::string_view id, std::string_view kind, uint64 bytes, uint8 revision = 0);
    [[nodiscard]] TestObject& Get(std::string_view id);
    void Move(std::string_view id, float64 x, float64 z);
    void Require(std::string_view id, std::string_view relation, std::string_view target);
    void Refer(std::string_view id,
               std::string_view relation,
               std::string_view target,
               world_cells::WorldCellReferenceKind kind);
    void Use(std::string_view id, std::string_view asset, world_cells::WorldCellDependencyLevel level);
    void Remove(std::string_view id);
    /// Reverses objects, references, dependencies and assets.
    void Reverse();
    /// Input index of an object.
    [[nodiscard]] usize GetIndex(std::string_view id) const;
    /// Borrowed input, valid until the next edit.
    [[nodiscard]] WorldCellCookInput MakeInput();

    /// Cooks with the partition; the report describes a failure.
    [[nodiscard]] WorldCellCookStatus Cook(const WorldCellPartition& partition,
                                           const WorldCellCookSettings& settings,
                                           foundation::Array<uint8>& outManifest,
                                           WorldCellCookReport& outReport);
    /// Cooks with default settings and fails the test unless that succeeds.
    [[nodiscard]] foundation::Array<uint8> Cook();

private:
    foundation::Array<TestObject> mObjects;
    foundation::Array<WorldCellObjectInput> mInputs;
    foundation::Array<WorldCellAssetInput> mAssets;
};

/// Validates a manifest and fails the test when that fails.
[[nodiscard]] world_cells::WorldCellManifestView OpenManifest(const foundation::Array<uint8>& bytes);
[[nodiscard]] bool AreBytesEqual(const foundation::Array<uint8>& left, const foundation::Array<uint8>& right);
/// Entry flags of an object in a cell; zero when the cell or the entry is absent.
[[nodiscard]] uint32 GetEntryFlags(const world_cells::WorldCellManifestView& view,
                                   const world_cells::WorldCellAddress& address,
                                   std::string_view id);
/// Decodes an object that must exist.
[[nodiscard]] world_cells::WorldCellObject FindObject(const world_cells::WorldCellManifestView& view,
                                                      std::string_view id);
/// Decodes a cell that must exist.
[[nodiscard]] world_cells::WorldCell FindCell(const world_cells::WorldCellManifestView& view,
                                              const world_cells::WorldCellAddress& address);
/// Address of an object's owner cell; the object must belong to cells.
[[nodiscard]] world_cells::WorldCellAddress GetOwner(const world_cells::WorldCellManifestView& view,
                                                     std::string_view id);
} // namespace ludus::content::world_cell_cook::tests
