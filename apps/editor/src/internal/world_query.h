#pragma once

#include <ludus/content/identity_records/world_query.h>

#include <QString>

namespace ludus::editor
{
class WorldDocument;

/// Query the active, applied draft, including unsaved edits. Preserve the previous publication on failure.
[[nodiscard]] bool ResolveEditorWorldQuery(const WorldDocument& document,
                                           const content::identity_records::WorldQuery& query,
                                           content::identity_records::WorldQueryResult& outResult,
                                           QString& outError);
} // namespace ludus::editor
