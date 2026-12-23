#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/runtime/behavior/behavior.h>

#include <span>
#include <string_view>

namespace ludus::runtime::behavior
{
/// Most catalog assets one cooked package names.
inline constexpr usize MAX_ASSET_REFERENCES = 64;
/// Most World entities one cooked package names.
inline constexpr usize MAX_WORLD_ENTITY_REFERENCES = 64;

/// Catalog asset named by a cooked package. The views borrow the package bytes.
struct AssetReference
{
    std::string_view Id;           ///< Content catalog resource ID, checked when the package was cooked.
    std::string_view ResourceKind; ///< Catalog kind, such as "material".
};
/// World entity named by a cooked package, with the place that first names it. The views borrow the package bytes.
struct WorldEntityReference
{
    std::string_view Id;     ///< Authored World entity ID.
    std::string_view Source; ///< Project-relative script, or "config.<Field>" for a contract default.
    uint64 Asset = 0;        ///< Program asset identity; zero for a contract default.
    uint32 Line = 0;         ///< One-based authored line; zero for a contract default.
    uint32 Column = 0;       ///< One-based authored column; zero for a contract default or a visual sequence.
};
/// Finds entities of the loaded World by authored ID.
struct WorldEntityResolver
{
    void* UserOrNull = nullptr; ///< Borrowed resolver context.
    /// Writes the live entity named by the ID and returns true, or returns false when the World has none.
    bool (*FindEntity)(void* user, std::string_view id, EntityRef& outEntity) noexcept = nullptr;
};

/// @brief Assets and World entities that one cooked package names, resolved for one loaded World.
///
/// The cook checks every AssetRef against the content catalog and records each WorldEntityRef with its location.
/// Bind resolves the entities when the World loads; pass the result through Services::ReferencesOrNull.
/// @note Owner-thread only. Package storage must outlive the bindings, and the bindings every call that borrows them.
class ReferenceBindings final
{
public:
    /// @brief Resolves every World entity that the package names.
    /// @param contract Generated contract of the package.
    /// @param trustedPackage Paired-cooker bytes, the same ones passed to LuauProvider::Load.
    /// @param resolver Used only during the call. Required when the package names a World entity.
    /// @param outDiagnostic On UnresolvedReference, Message names the entity, where the script names it and the repair.
    /// @return Completed, InvalidContract, InvalidPackage, or UnresolvedReference when the World has no such entity.
    /// @note A failure leaves the bindings empty: entities of an earlier World must not outlive it.
    [[nodiscard]] Status Bind(const Contract& contract,
                              std::span<const uint8> trustedPackage,
                              WorldEntityResolver resolver,
                              Diagnostic& outDiagnostic) noexcept;
    /// Forgets the package and World.
    void Clear() noexcept;

    /// Number of assets the bound package names.
    [[nodiscard]] uint32 GetAssetCount() const noexcept;
    /// Number of World entities the bound package names.
    [[nodiscard]] uint32 GetWorldEntityCount() const noexcept;
    /// Asset behind a reference, or null for an empty or foreign reference.
    [[nodiscard]] const AssetReference* GetAssetOrNull(AssetRef reference) const noexcept;
    /// Reference to a named asset, or an empty reference when the package does not name it.
    [[nodiscard]] AssetRef FindAsset(std::string_view id) const noexcept;
    /// Resolved entity at a one-based package index, or an empty entity. Generated MakeDefaultConfig uses it.
    [[nodiscard]] EntityRef GetWorldEntity(uint32 oneBasedIndex) const noexcept;
    /// Resolved entity by authored ID, or an empty entity when the package does not name it.
    [[nodiscard]] EntityRef FindWorldEntity(std::string_view id) const noexcept;
    /// Authored reference that resolved to an entity, or null when the package does not name that entity.
    [[nodiscard]] const WorldEntityReference* FindWorldEntityReferenceOrNull(EntityRef entity) const noexcept;

private:
    friend class LuauProvider;
    static constexpr usize KEY_BYTES = 32;
    [[nodiscard]] bool isBoundTo(const uint8* key) const noexcept;

    StaticArray<AssetReference, MAX_ASSET_REFERENCES> mAssets{};
    StaticArray<WorldEntityReference, MAX_WORLD_ENTITY_REFERENCES> mWorldEntityReferences{};
    StaticArray<EntityRef, MAX_WORLD_ENTITY_REFERENCES> mWorldEntities{};
    StaticArray<uint8, KEY_BYTES> mPackageKey{};
    uint32 mAssetCount = 0;
    uint32 mWorldEntityCount = 0;
    bool mIsBound = false;
};
} // namespace ludus::runtime::behavior
