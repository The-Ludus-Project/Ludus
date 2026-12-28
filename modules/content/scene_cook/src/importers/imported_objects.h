#pragma once

// Source identities of the cooked objects of one import. Reimport matching (source_reconciliation.h)
// compares them with the identities recorded on World entities.

#include "budget_planner.h"
#include "scene_ir.h"

#include <ludus/content/scene_cook/best_effort_import.h>

#include <string_view>

namespace ludus::content::scene_cook::importers
{
/// Append text to inoutKey with the key syntax's separators escaped: `~` as `~0`, `/` as `~1`, `#` as `~2`.
/// @return false when memory is exhausted.
[[nodiscard]] bool AppendEscapedKeyText(std::string_view text, String& inoutKey) noexcept;

/// Replace a key that leaves no room for an ordinal suffix within MAX_SOURCE_KEY_BYTES with
/// `<kind>-sha256:<digest>`.
/// @param kind Key kind without its colon, for example `node`.
/// @return false when memory is exhausted.
[[nodiscard]] bool BoundSourceKey(std::string_view kind, String& inoutKey) noexcept;

/// Source name of a slot's representative material, or empty when it has none the editor can use as an object
/// name: unnamed, too long for the name field, or shared with another slot (a name must pick out one object).
[[nodiscard]] std::string_view GetUniqueSourceName(const SceneIr& scene, const CookPlan& plan, usize slot) noexcept;

/// Describe every planned object of a glTF import in bundle order.
/// @param outObjects Replaced on success and unchanged on failure.
/// @return Ok or OutOfMemory.
[[nodiscard]] Status
MakeImportedObjects(const SceneIr& scene, const CookPlan& plan, Array<ImportedObject>& outObjects) noexcept;
} // namespace ludus::content::scene_cook::importers
