#pragma once

#include "internal/render_graph_document.h"
#include "internal/render_graph_provider_binding.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// One implementation offered to one slot. Compatible rows come first in a list.
struct QueryProviderRow final
{
    /// Full implementation ID: Package.Name for an SDK provider, Package.Slot.Provider for a project one.
    QString Id;
    QString Package;
    QString Slot;
    QString Provider; ///< The declared ID, or the proposed ID when the slot does not declare it.
    bool IsCompatible = false;
    bool IsReadOnly = false;
    bool IsDeclared = false;
    bool IsDefault = false;
    bool IsBound = false; ///< The caller's effective provider.
    bool IsOperation = false;
    bool IsCollection = false;
    QJsonObject Implementation;
    QJsonObject Compatibility;
};

/// One authored pass that can bind a provider, with what it binds now.
struct QueryProviderCaller final
{
    RenderGraphNodeSelection Node;
    QString Label;
    QString Slot;
    QString Provider; ///< Effective provider; empty when the binding fails or uses another traversal.
    bool IsBindable = false;
    QString Message;  ///< Why the pass cannot bind a provider, with the repair.
    QStringList Uses; ///< Every pass the graph builds from this node, so what an edit of it changes.
    QString Failure;  ///< The unresolved binding's cause and dependency path.
};

/// Read `render-graph providers` output (ludus_tools.render_graph_provider_library). Every function is pure: it
/// reads no document, disk or tool, so its result describes only the draft the inventory was made from.
[[nodiscard]] QList<QueryProviderCaller> ListQueryProviderCallers(const QJsonObject& inventory);
/// Rows for caller, compatible first, then by ID. A null caller marks no row as bound.
[[nodiscard]] QList<QueryProviderRow> ListQueryProviderRows(const QJsonObject& inventory,
                                                            const QueryProviderCaller* callerOrNull);
/// What the row offers a caller, in plain text: identity, contract, target limits, source check, compiled
/// generations, measurements and callers; for a rejected row, the missing requirement and its dependency path.
[[nodiscard]] QString DescribeQueryProvider(const QueryProviderRow& row);
/// One-line summaries for the list. Compilation and measurement are separate statements.
[[nodiscard]] QString DescribeQueryProviderState(const QueryProviderRow& row);
[[nodiscard]] QString DescribeQueryProviderEvidence(const QueryProviderRow& row);
/// The binding row proposes, for RenderGraphDocument::BindQueryProvider.
[[nodiscard]] QueryProviderChoice MakeQueryProviderChoice(const QJsonObject& inventory, const QueryProviderRow& row);
/// A draft copy of row with names the package does not use. exampleText is the source of a project provider; an SDK
/// provider's text comes from the inventory.
[[nodiscard]] QueryProviderDraft MakeQueryProviderDraft(const QJsonObject& inventory,
                                                        const QueryProviderRow& row,
                                                        const QByteArray& exampleText,
                                                        const QStringList& packageFiles);
/// Passes that build row's provider, as "configuration: path" labels.
[[nodiscard]] QStringList ListQueryProviderUses(const QueryProviderRow& row);
/// Passes that take slot's default because they name no provider: a new default changes exactly these.
[[nodiscard]] QStringList ListQuerySlotDefaultUses(const QJsonObject& inventory, const QString& slot);
} // namespace ludus::editor
