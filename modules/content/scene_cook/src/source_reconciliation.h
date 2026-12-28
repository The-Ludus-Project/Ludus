#pragma once

// Matches the objects of a glTF import to the World entities of an earlier import of the same source, so that a
// reimport updates those entities instead of adding copies. The preview and the import share this plan.
// Rules: docs/development/best-effort-scene-import.md#match-nodes-on-reimport.

#include "asset_store.h"
#include "python_json.h"
#include "uuid.h"

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/foundation/base/borrowed_view.hpp>

#include <string_view>

namespace ludus::content::scene_cook::detail
{
/// Level object member that records an object's source identity.
inline constexpr std::string_view SOURCE_NODE_KEY = "source_node";

/// What a reimport does with one entity.
enum class SourceAction : uint8
{
    /// The source object matches no entity: add one.
    Add,
    /// The source object matches an entity: refresh its mesh, material and source record only.
    Update,
    /// The entity's source object is gone: keep the entity as it is.
    Missing,
};

/// One line of an import plan.
struct SourcePlanEntry final
{
    SourceAction Action = SourceAction::Add;
    /// Index into the import's objects; unused for Missing.
    usize Object = 0;
    /// Level object of the entity, or NO_JSON_NODE for Add.
    JsonIndex Entity = NO_JSON_NODE;
    /// The entity is in the hidden object list instead of the level.
    bool IsHidden = false;
};

/// Resource IDs of one imported object.
struct SourceResources final
{
    String Mesh;
    String Material;
};

/// The entities a reimport can match. Both documents are borrowed.
struct SourceEntities final
{
    /// Validated level.
    const Document& Level;
    /// Array of level objects that the caller left out of Level, or nullptr.
    const Document* HiddenOrNull = nullptr;
};

/// Resource ID of a named or inline source material: stable while the material keeps its name.
/// @param emitter Emitter identity of the material record, or zero.
[[nodiscard]] bool MakeSourceMaterialId(const Uuid& space,
                                        std::string_view name,
                                        uint32 identity,
                                        uint64 emitter,
                                        String& outIdentity) noexcept;
/// Resource ID of the mesh of the object with ImportedObject::Key key.
[[nodiscard]] bool MakeSourceMeshId(const Uuid& space, std::string_view key, String& outIdentity) noexcept;

/// Whether an optional `source_node` member of a level object is well formed. NO_JSON_NODE is valid.
[[nodiscard]] bool IsSourceNodeValid(const JsonTree& tree, JsonIndex sourceNode) noexcept;

/// Parse and check hidden level objects: an array whose items carry the ID, name, material and source record.
[[nodiscard]] bool
ReadHiddenObjects(foundation::BorrowedView<const uint8> bytes, Document& outDocument, Failure& inoutFailure) noexcept;

/// ImportedObject::Key values recorded for scene import importId, borrowed from the documents.
[[nodiscard]] bool CollectSourceKeys(const SourceEntities& entities,
                                     std::string_view importId,
                                     Array<std::string_view>& outKeys,
                                     Failure& inoutFailure) noexcept;

/// Decide what the import does with each source object and each entity of the same import.
/// @param importId Scene resource ID of the import; no entity matches a new one.
/// @param objects Imported objects.
/// @param resources Resource IDs parallel to objects.
/// @param outEntries Replaced: additions and updates in object order, then missing entities.
[[nodiscard]] bool PlanSourceEntities(const SourceEntities& entities,
                                      std::string_view importId,
                                      const Array<ImportedObject>& objects,
                                      const Array<SourceResources>& resources,
                                      Array<SourcePlanEntry>& outEntries,
                                      Failure& inoutFailure) noexcept;

/// Write entity's new source record for object: the import, the key and the components the source declares.
/// A component whose property could not be read keeps its earlier membership.
/// @param previous Earlier record in source, or NO_JSON_NODE.
[[nodiscard]] JsonIndex AddSourceNode(JsonTree& inoutTree,
                                      std::string_view importId,
                                      const ImportedObject& object,
                                      const JsonTree& source,
                                      JsonIndex previous) noexcept;

/// Name of a new entity for object: its source name when that fits the name field, else its one-based place.
[[nodiscard]] bool MakeSourceEntityName(const ImportedObject& object, usize place, String& outName) noexcept;

/// The plan as JSON for the Editor; see EditorSceneResult::Response.
/// @param entityIds ID of the entity of each entry, or empty for a preview, whose additions have no ID yet.
[[nodiscard]] bool WriteSourcePlan(const SourceEntities& entities,
                                   std::string_view importId,
                                   const Array<ImportedObject>& objects,
                                   const Array<SourceResources>& resources,
                                   const Array<SourcePlanEntry>& entries,
                                   const Array<String>& entityIds,
                                   JsonTree& inoutTree,
                                   JsonIndex& outPlan,
                                   Failure& inoutFailure) noexcept;
} // namespace ludus::content::scene_cook::detail
