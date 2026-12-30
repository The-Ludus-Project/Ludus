#pragma once

// Wardrobe and outfit assembly built on Ludus::ProceduralCore's staged executor
// and the shared socket contracts (Generation P3). Separates player-facing outfit
// choices from internal runtime slots, supports reusable parts across outfits and
// inherited-versus-overridden material bindings, tracks unique vertex/geometry/texture
// byte budgets, and isolates geometry cooking from material recolouring so changing
// a dye never creates or re-cooks a mesh.
// Contracts: docs/architecture/procedural-content-generation.md#characters-and-population
// and #p3-character-families-and-chassis-assembly.

// Thanks to Natalya Tatarchuk and Hao Wang, "Creating Content to Drive Destiny's
// Investment Game", SIGGRAPH 2014 Advances in Real-Time Rendering, slides 61-62,
// 81-84, 98, 114-115 and 144-147,
// https://advances.realtimerendering.com/destiny/siggraph2014/bungie_gear_production_siggraph_2014_web_ready.pdf#page=61.
// Their distinction between player choices and internal runtime slots, part reuse,
// arrangement cost accounting and resolved dye inspection inform the model here.

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/content/procedural/core/generation_executor.h>
#include <ludus/content/procedural/spatial/socket_assembly.h>

namespace ludus::content::procedural
{
/// Persistent operator ID for the wardrobe geometry stage (`WDGE`).
inline constexpr uint32 WARDROBE_GEOMETRY_OPERATOR = 0x57444745;
/// Persistent operator ID for the wardrobe material/binding resolution stage (`WDBD`).
inline constexpr uint32 WARDROBE_BINDING_OPERATOR = 0x57444244;
/// Version of both wardrobe operators' parameter and product encodings.
inline constexpr uint32 WARDROBE_ASSEMBLY_VERSION = 1;
/// Schema identifier of a cooked wardrobe geometry product.
inline constexpr uint32 WARDROBE_GEOMETRY_SCHEMA = 1;
/// Schema identifier of a cooked wardrobe binding product.
inline constexpr uint32 WARDROBE_BINDING_SCHEMA = 1;
/// Version tag of serialized resolved wardrobe records.
inline constexpr uint32 WARDROBE_BINARY_VERSION = 1;
/// Magic tag (`LWRD`) identifying a serialized resolved wardrobe record.
inline constexpr uint32 WARDROBE_BINARY_MAGIC = 0x4C575244;
/// Most internal slots selected by one outfit choice.
inline constexpr usize MAX_WARDROBE_SLOTS = 16;
/// Most reusable parts in one wardrobe catalog.
inline constexpr usize MAX_WARDROBE_PARTS = 64;
/// Most materials in one wardrobe catalog.
inline constexpr usize MAX_WARDROBE_MATERIALS = 64;
/// Most textures referenced by one wardrobe catalog.
inline constexpr usize MAX_WARDROBE_TEXTURES = 64;
/// Most texture references on one material.
inline constexpr usize MAX_WARDROBE_MATERIAL_TEXTURES = 4;
/// Most outfits in one wardrobe catalog.
inline constexpr usize MAX_WARDROBE_OUTFITS = 32;
/// Most compatible material repair options surfaced in one diagnostic.
inline constexpr usize MAX_WARDROBE_REPAIR_OPTIONS = 8;

/// Packed sRGB opaque white default preview tint (`0xRRGGBBAA`).
inline constexpr uint32 DEFAULT_WARDROBE_COLOR_RGBA = 0xFFFFFFFFU;

/// @brief Authored texture metadata for unique residency cost accounting.
struct WardrobeTexture final
{
    /// Nonzero persistent texture identity.
    uint32 TextureId = 0;
    /// Cooked encoded/resident byte size of this texture.
    uint64 ByteSize = 0;
    /// Texture width in pixels.
    uint32 Width = 0;
    /// Texture height in pixels.
    uint32 Height = 0;
};

/// @brief Authored material or dye choice bindable to compatible parts.
struct WardrobeMaterial final
{
    /// Nonzero persistent material identity.
    uint32 MaterialId = 0;
    /// Human-readable material label.
    ResourceId Name;
    /// Packed sRGB preview tint (`0xRRGGBBAA`) used by diagnostics and preview widgets.
    uint32 ColorRgba = DEFAULT_WARDROBE_COLOR_RGBA;
    /// Bitmask of compatible part material families; binding requires a nonzero intersection.
    uint64 CompatibilityMask = 0;
    /// Number of valid entries in TextureIds (at most MAX_WARDROBE_MATERIAL_TEXTURES).
    uint32 TextureCount = 0;
    /// Unique texture IDs sampled by this material.
    foundation::StaticArray<uint32, MAX_WARDROBE_MATERIAL_TEXTURES> TextureIds{};
};

/// @brief Reusable visual part attached to one socket and filling one internal slot.
struct WardrobePart final
{
    /// Nonzero persistent part identity.
    uint32 PartId = 0;
    /// Human-readable part label.
    ResourceId Name;
    /// Internal runtime slot this part occupies.
    uint32 SlotId = 0;
    /// Target socket identity on the compatible rig.
    uint32 SocketId = 0;
    /// Connector type expected on the target socket.
    uint32 SocketTypeId = 0;
    /// Persistent mesh identity; multiple parts or recolours share it when unchanged.
    uint32 MeshId = 0;
    /// Cooked vertex count for MeshId.
    uint32 VertexCount = 0;
    /// Cooked geometry byte size for MeshId.
    uint64 GeometryBytes = 0;
    /// Bitmask of compatible rig families.
    uint64 RigCompatibilityMask = 0;
    /// Bitmask of compatible material families.
    uint64 MaterialCompatibilityMask = 0;
    /// Part's default material when neither the outfit nor an override supplies one.
    uint32 DefaultMaterialId = 0;
    /// Clearance radius around the attached socket origin, in metres.
    foundation::float64 ClearanceRadiusMetres = 0;
    /// Local transform offset relative to the socket frame.
    SocketFrame LocalOffset;
};

/// @brief One internal slot selection owned by a player outfit choice.
struct OutfitSlotSelection final
{
    /// Internal runtime slot ID.
    uint32 SlotId = 0;
    /// Persistent part ID placed into SlotId.
    uint32 PartId = 0;
    /// Optional material override ID; zero inherits the outfit's shared material (or part default if none).
    uint32 OverrideMaterialId = 0;
};

/// @brief One player-facing outfit choice mapping to one or more internal runtime slots.
struct OutfitChoice final
{
    /// Nonzero persistent choice identity owned by the game.
    uint32 ChoiceId = 0;
    /// Human-readable outfit name.
    ResourceId Name;
    /// Shared material inherited by slots whose OverrideMaterialId is zero.
    uint32 SharedMaterialId = 0;
    /// Bitmask of compatible rig families required by this outfit.
    uint64 RequiredRigMask = 0;
    /// Internal slot selections belonging to this single player choice.
    foundation::Array<OutfitSlotSelection> Slots;
};

/// @brief Optional game-owned material override targeting one internal slot.
struct WardrobeOverride final
{
    /// Internal slot ID receiving the override.
    uint32 SlotId = 0;
    /// Replacement material ID; zero clears any override so the slot inherits the shared material.
    uint32 MaterialId = 0;
};

/// @brief Describes where a resolved slot's final material came from.
enum class MaterialSourceKind : uint8
{
    /// Inherited from the outfit's SharedMaterialId.
    InheritedShared,
    /// Fell back to the part's DefaultMaterialId because the outfit set no shared material.
    PartDefault,
    /// Overridden by the outfit slot selection or an explicit WardrobeOverride.
    ExplicitOverride,
};

/// @brief Resolved stable runtime binding for one internal slot.
struct ResolvedSlotBinding final
{
    /// Internal slot ID.
    uint32 SlotId = 0;
    /// Persistent part ID occupying the slot.
    uint32 PartId = 0;
    /// Resolved socket ID on the rig.
    uint32 SocketId = 0;
    /// Persistent mesh ID (unchanged across material recolouring).
    uint32 MeshId = 0;
    /// Resolved material ID.
    uint32 MaterialId = 0;
    /// Origin of MaterialId (inherited shared, part default, or override).
    MaterialSourceKind MaterialSource = MaterialSourceKind::InheritedShared;
    /// Whether PartId is referenced by more than one outfit in the catalog.
    bool IsSharedPart = false;
    /// Vertex count of MeshId.
    uint32 VertexCount = 0;
    /// Geometry bytes of MeshId.
    uint64 GeometryBytes = 0;
};

/// @brief Deduplicated vertex, geometry and texture cost summary for one outfit choice.
struct WardrobeCostSummary final
{
    /// Outfit choice summarized.
    uint32 ChoiceId = 0;
    /// Number of unique MeshIds referenced by this outfit.
    uint32 UniqueMeshCount = 0;
    /// Number of unique TextureIds referenced by this outfit's resolved materials.
    uint32 UniqueTextureCount = 0;
    /// Sum of vertex counts across all bound slots (including reused meshes).
    uint64 TotalVertexCount = 0;
    /// Sum of vertex counts across unique MeshIds only.
    uint64 UniqueVertexCount = 0;
    /// Sum of geometry bytes across unique MeshIds only.
    uint64 UniqueGeometryBytes = 0;
    /// Sum of texture bytes across unique TextureIds only.
    uint64 UniqueTextureBytes = 0;
    /// UniqueGeometryBytes + UniqueTextureBytes.
    uint64 TotalUniqueBytes = 0;
};

/// @brief Classification of a wardrobe resolution or compatibility failure.
enum class WardrobeIssueKind : uint8
{
    /// No issue detected.
    None,
    /// Requested ChoiceId is absent and no valid fallback choice was authored.
    MissingChoice,
    /// Catalog rig compatibility mask rejects the outfit or part.
    IncompatibleRig,
    /// Outfit references an empty or repeated slot.
    InvalidSlot,
    /// Referenced PartId is absent from the catalog.
    MissingPart,
    /// Part's socket or slot disagrees with the outfit or catalog layout.
    PartSocketMismatch,
    /// Target SocketId is absent from the rig's socket layout.
    MissingSocket,
    /// Referenced MaterialId is absent from the catalog.
    MissingMaterial,
    /// Material compatibility mask does not match the part's MaterialCompatibilityMask.
    IncompatibleMaterial,
    /// Duplicate ID detected in the catalog or overrides.
    DuplicateId,
    /// Input count exceeds a wardrobe policy limit.
    LimitExceeded,
    /// Socket transform or clearance validation failed.
    SocketClearance,
};

/// @brief Actionable diagnostic naming the affected slot, part, material and compatible repairs.
struct WardrobeDiagnostic final
{
    /// Failure classification.
    WardrobeIssueKind Kind = WardrobeIssueKind::None;
    /// Outfit choice being resolved.
    uint32 ChoiceId = 0;
    /// Affected internal slot ID, when applicable.
    uint32 SlotId = 0;
    /// Affected part ID, when applicable.
    uint32 PartId = 0;
    /// Affected socket ID, when applicable.
    uint32 SocketId = 0;
    /// Offending or missing material ID, when applicable.
    uint32 MaterialId = 0;
    /// Number of valid suggestions in CompatibleMaterials.
    uint32 CompatibleMaterialCount = 0;
    /// Compatible material IDs offered as repairs for the affected part.
    foundation::StaticArray<uint32, MAX_WARDROBE_REPAIR_OPTIONS> CompatibleMaterials{};
    /// Human-readable explanation naming the problem and concrete repair.
    MessageText Message;
};

/// @brief Versioned input catalog describing rig sockets, textures, materials, parts and outfits.
struct WardrobeCatalog final
{
    /// Rig compatibility bitmask of the target character family.
    uint64 RigCompatibilityMask = 0;
    /// Optional fallback choice ID used when a requested choice is missing; zero disables fallback.
    uint32 FallbackChoiceId = 0;
    /// Target rig sockets in any order.
    foundation::Array<SocketDescriptor> Sockets;
    /// Texture residency records in any order.
    foundation::Array<WardrobeTexture> Textures;
    /// Available materials/dyes in any order.
    foundation::Array<WardrobeMaterial> Materials;
    /// Reusable parts in any order.
    foundation::Array<WardrobePart> Parts;
    /// Authored player-facing outfits in any order.
    foundation::Array<OutfitChoice> Outfits;
};

/// @brief Stage cache-hit telemetry reported by TryResolveWardrobeChoice.
struct WardrobeCookStats final
{
    /// Whether the geometry stage executed (false on cache hit).
    bool DidExecuteGeometry = false;
    /// Whether the binding stage executed (false on cache hit).
    bool DidExecuteBindings = false;
};

/// @brief Cooked, immutable wardrobe resolution product for one outfit choice.
struct ResolvedWardrobe final
{
    /// Resolved outfit choice ID (equals FallbackChoiceId when UsedFallback is true).
    uint32 ChoiceId = 0;
    /// Original requested choice ID when UsedFallback is true; otherwise equals ChoiceId.
    uint32 RequestedChoiceId = 0;
    /// Whether a missing requested choice resolved through WardrobeCatalog::FallbackChoiceId.
    bool HasUsedFallback = false;
    /// Resolved bindings sorted in ascending SlotId order.
    foundation::Array<ResolvedSlotBinding> Bindings;
    /// Deduplicated cost summary for this resolved outfit.
    WardrobeCostSummary Cost;
    /// SHA-256 of the canonical geometry stage product (invariant under material recolouring and part reordering).
    GenerationDigest GeometryDigest;
    /// SHA-256 of the canonical binding stage product.
    GenerationDigest BindingDigest;
    /// Combined manifest digest over both stages.
    GenerationDigest ManifestDigest;
};

/// @brief Resolve one outfit choice through the staged generation executor.
///
/// The geometry stage depends solely on canonicalized selected parts and sockets, so
/// reordering catalog entries yields identical bindings and digests, and changing only
/// material overrides reuses the cached geometry stage without creating a new mesh.
/// @param catalog Source catalog; borrowed for the call.
/// @param choiceId Player-owned outfit choice ID.
/// @param overrides Optional per-slot material overrides; borrowed for the call.
/// @param inoutCache Stage cache store updated on misses.
/// @param outResolved Replaced only on Success.
/// @param outDiagnostic Populated with actionable details and compatible material repairs on failure; cleared on
///        Success.
/// @param statsOrNull Optional cook telemetry identifying which stages executed.
/// @return Success, InvalidInput (missing/incompatible choice, part, socket or material), ConstraintFailed
///         (clearance overlap), or allocation/executor failure.
[[nodiscard]] GenerationStatus TryResolveWardrobeChoice(const WardrobeCatalog& catalog,
                                                        uint32 choiceId,
                                                        foundation::BorrowedView<const WardrobeOverride> overrides,
                                                        GenerationCacheStore& inoutCache,
                                                        ResolvedWardrobe& outResolved,
                                                        WardrobeDiagnostic& outDiagnostic,
                                                        WardrobeCookStats* statsOrNull = nullptr) noexcept;

/// @brief Compute deduplicated cost summaries for every outfit choice in the catalog.
/// @param catalog Source catalog.
/// @param outCosts Replaced on Success with summaries sorted in ascending ChoiceId order.
/// @param outWorstChoiceId Receives the ChoiceId with the largest TotalUniqueBytes (lowest ID on ties).
/// @param outDiagnostic Populated on failure.
/// @return Success or the first validation failure encountered.
[[nodiscard]] GenerationStatus TryEvaluateAllOutfitCosts(const WardrobeCatalog& catalog,
                                                         foundation::Array<WardrobeCostSummary>& outCosts,
                                                         uint32& outWorstChoiceId,
                                                         WardrobeDiagnostic& outDiagnostic) noexcept;

/// @brief Serialize a resolved wardrobe product field-by-field in little-endian byte order.
[[nodiscard]] GenerationStatus TryWriteWardrobeBinary(const ResolvedWardrobe& resolved,
                                                      GenerationByteWriter& outWriter) noexcept;

/// @brief Deserialize and verify a serialized resolved wardrobe product.
/// @param bytes Borrowed serialized bytes.
/// @param outResolved Replaced only on Success.
[[nodiscard]] GenerationStatus TryReadWardrobeBinary(foundation::BorrowedView<const uint8> bytes,
                                                     ResolvedWardrobe& outResolved) noexcept;
} // namespace ludus::content::procedural
