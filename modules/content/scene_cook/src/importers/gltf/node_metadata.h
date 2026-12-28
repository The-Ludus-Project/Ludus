#pragma once

// Ludus properties of glTF node `extras`: which World components an artist declares on a node, and the node's
// identity across imports. Blender writes an object's custom properties there.
//
// Thanks to Linda Kruse (the Good Evil GmbH), "Perfecting Workflows: tool development to empower designers",
// GDC 2019, slides 65-71 and 85, for the workflow of configuring objects in the modelling tool and applying the
// setup on import. The talk reads naming conventions; Ludus reads explicit, versioned properties instead, and
// requires an identity that a later import can match. See docs/development/best-effort-scene-import.md.

#include "../import_diagnostics.h"
#include "../name_index.h"
#include "../scene_ir.h"

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <string_view>

namespace ludus::content::scene_cook::importers::gltf
{
/// Longest `ludus_id` in bytes.
inline constexpr usize MAX_NODE_IDENTITY_BYTES = 64;

/// Decides which mesh nodes keep their own object, and reads their components and identity.
/// Borrows every constructor argument.
class NodeMetadataReader final
{
public:
    /// @param root glTF root object.
    /// @param entryName Source file name recorded with diagnostics.
    /// @param parents Parent node of each node, or IR_NONE.
    /// @param isVisited Nonzero for each node of the imported scene.
    NodeMetadataReader(foundation::parsing::JsonValue root,
                       std::string_view entryName,
                       const Array<uint32>& parents,
                       const Array<foundation::core::uint8>& isVisited,
                       DiagnosticLog& inoutLog) noexcept;

    /// Read every imported node.
    /// @param separateNodeKeys See BestEffortOptions::SeparateNodeKeys.
    /// @param outSourceNodes Replaced with the nodes that keep their own object, in file order.
    /// @param outSourceNodeOfNode Replaced with an index into outSourceNodes per glTF node, or IR_NONE.
    /// @return Ok or OutOfMemory. Unusable metadata is a warning, never a failure.
    [[nodiscard]] Status Read(foundation::BorrowedView<const std::string_view> separateNodeKeys,
                              Array<IrSourceNode>& outSourceNodes,
                              Array<uint32>& outSourceNodeOfNode) noexcept;

private:
    using JsonValue = foundation::parsing::JsonValue;

    /// Metadata of one node before its key is known.
    struct Metadata final
    {
        bool HasProperties = false;
        std::string_view Identity;
        uint32 Components = 0;
        uint32 UnreadComponents = 0;
    };

    [[nodiscard]] bool warn(std::string_view code, std::initializer_list<std::string_view> parts) noexcept;
    [[nodiscard]] bool describeNode(usize node, String& outText) const noexcept;
    [[nodiscard]] bool warnMisplaced() noexcept;
    [[nodiscard]] bool readProperties(usize node, Metadata& outMetadata) noexcept;
    [[nodiscard]] bool countSiblings() noexcept;
    [[nodiscard]] bool makePathKey(usize node, String& outKey, bool& outIsStable) const noexcept;
    [[nodiscard]] bool
    addSourceNode(usize node, const Metadata& metadata, String& inoutPathKey, Array<IrSourceNode>& inoutNodes) noexcept;

    JsonValue mRoot;
    std::string_view mEntryName;
    const Array<uint32>& mParents;
    const Array<foundation::core::uint8>& mIsVisited;
    DiagnosticLog& mLog;
    Array<JsonValue> mNodes;
    /// One-based position of each node among the siblings that share its name.
    Array<uint32> mSiblingNumbers;
    /// Siblings that share each node's name, the node included.
    Array<uint32> mSiblingCounts;
    NameIndex mIdentities;
};
} // namespace ludus::content::scene_cook::importers::gltf
