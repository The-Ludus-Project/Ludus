#pragma once

#include <ludus/foundation/base/compiler.h>

#include <QByteArray>
#include <QMap>
#include <QString>

namespace ludus::editor
{
/// @brief The project's render-script sidecar as one member of a render-graph package's history.
///
/// ludus.render-scripts.json lives beside ludus.project.json, but an attachment is meaningful only with the graph
/// endpoints it requests. Keeping both in one snapshot makes every script edit one undoable and one saved step.
struct RenderGraphScriptFiles final
{
    /// False for a project without the optional sidecar.
    bool IsPresent = false;
    /// Exact sidecar bytes. Variables, sources and attachments of other graphs stay as their owner wrote them.
    QByteArray Metadata;
    /// Callback files this history created, by project-relative path. Save creates them and never replaces an
    /// existing file. They are not authored equality: an edit that adds one always changes Metadata too.
    QMap<QString, QByteArray> NewSources;

    /// Compare the sidecar only.
    [[nodiscard]] LUDUS_INLINE bool operator==(const RenderGraphScriptFiles& other) const
    {
        return IsPresent == other.IsPresent && Metadata == other.Metadata;
    }
};
} // namespace ludus::editor
