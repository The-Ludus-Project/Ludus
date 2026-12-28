#pragma once

// Packs every applied World Data declaration of the open graph for the graph preview (WD6). Edits, World changes and
// layout changes coalesce into one refresh; a failure keeps the last complete version of its input.

#include "internal/world_data_host.h"
#include "internal/world_data_preview.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <QObject>
#include <QSharedPointer>
#include <QString>
#include <QTimer>

namespace ludus::editor
{
class WorldDataDocument;

/// One input and its newest complete version.
struct WorldDataPublication final
{
    QString Entry;
    QString Input;
    QSharedPointer<WorldDataPreview> Preview;
};

/// GUI thread only. Borrows the document and host, which outlive it.
class WorldDataLiveSet final : public QObject
{
    Q_OBJECT
public:
    WorldDataLiveSet(WorldDataDocument& inoutDocument, WorldDataHost& inoutHost, QObject* parentOrNull = nullptr);
    ~WorldDataLiveSet() override;

    /// Declarations of the open graph, in document order.
    [[nodiscard]] const QList<WorldDataPublication>& GetPublications() const noexcept
    {
        return mPublications;
    }
    /// Snapshot of a declaration, or null when it is not bound to the open graph.
    [[nodiscard]] const WorldDataSnapshot* FindSnapshotOrNull(const QString& entry) const;
    /// Pack pending changes now instead of at the next event-loop pass.
    void Flush();

Q_SIGNALS:
    /// A version or problem changed.
    void Changed();

private:
    void schedule();
    void refresh();

    WorldDataDocument& mDocument;
    WorldDataHost& mHost;
    QList<WorldDataPublication> mPublications;
    QTimer mTimer;
    QString mGraph;
};
} // namespace ludus::editor
