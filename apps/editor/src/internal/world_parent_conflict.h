#pragma once

class QByteArray;
class QString;

namespace ludus::editor
{
class WorldDocument;

// Read-only comparison of scene placement parent edits on the same saved World.
// Returns an empty summary when there are no comparable changed parent edges.
[[nodiscard]] QString DescribeWorldParentConflict(const WorldDocument& draft, const QByteArray& diskBytes);
} // namespace ludus::editor
