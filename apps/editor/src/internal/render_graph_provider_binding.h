#pragma once

#include "internal/render_graph_document.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// The provider one pass should bind, as the provider inventory proposes it (render_graph_provider_library.py).
struct QueryProviderChoice final
{
    /// Declared slot, or the ID of Slot when the manifest does not declare it yet.
    QString SlotId;
    /// Complete slot declaration with an empty provider list. Added only when SlotId is not declared.
    QJsonObject Slot;
    /// Provider already declared by the slot; empty to append Declaration.
    QString Provider;
    /// Complete provider declaration to append, with an ID the slot does not use.
    QJsonObject Declaration;
    /// The author confirmed removing what ListProviderBindingRemovals names.
    bool ShouldRemoveOptions = false;
    /// Compiler-proposed program binding, empty for traversal slots.
    QJsonObject Operation{};
};

/// A project-owned provider copied from an inspected example.
struct QueryProviderDraft final
{
    QString SlotId;
    QJsonObject Slot;
    /// Provider ID and struct type of the copy. The slot must use neither.
    QString Provider;
    QString Type;
    /// New package-relative .luslh header.
    QString Source;
    /// Example header text and the struct type it declares; the example itself is never written.
    QByteArray ExampleText;
    QString ExampleType;
    /// Full implementation ID and source revision recorded in the copy's opening comment.
    QString ExampleId;
    QString ExampleRevision;
    QJsonObject ExampleDeclaration;   ///< resources, requires and profiles the copy keeps.
    bool ShouldRemoveOptions = false; ///< As QueryProviderChoice::ShouldRemoveOptions, when a caller is bound.
};

/// The authored records binding caller to choice removes: public options that select a traversal, slot or invocation
/// the binding cannot keep, the configuration options that forward them and every use that sets one. Empty when the
/// binding removes nothing. Confirm these with the author before setting ShouldRemoveOptions.
[[nodiscard]] QStringList ListProviderBindingRemovals(const RenderGraphSnapshot& snapshot,
                                                      const RenderGraphNodeSelection& caller,
                                                      const QueryProviderChoice& choice);

/// Bind caller's compute ray node to choice in a caller-owned candidate: declare a missing slot or provider in
/// manifest, then set the node's Provider traversal, slot and explicit provider. Other passes keep the provider
/// they had: a slot whose only provider was implied gets it as its default first. When a public option exposes a
/// field, this use's override changes and the option may gain the provider as a value. Options that conflict with the
/// binding are removed with their uses when choice.ShouldRemoveOptions is set, and refuse the binding otherwise.
/// Rejects Hardware RT nodes. Failure leaves inoutSnapshot unchanged and outError names the repair. No disk access.
[[nodiscard]] RenderGraphDocumentStatus BindQueryProvider(RenderGraphSnapshot& inoutSnapshot,
                                                          const QString& manifest,
                                                          const RenderGraphNodeSelection& caller,
                                                          const QueryProviderChoice& choice,
                                                          QString& outError);

/// Copy an example into draft.Source under draft.Type and declare it in the slot. With a nonempty caller.Node,
/// bind that node as BindQueryProvider does. The destination path must already be admitted
/// (CheckRenderGraphShaderPath). Failure leaves inoutSnapshot unchanged and outError names the repair.
[[nodiscard]] RenderGraphDocumentStatus CreateQueryProviderDraft(RenderGraphSnapshot& inoutSnapshot,
                                                                 const QString& manifest,
                                                                 const QueryProviderDraft& draft,
                                                                 const RenderGraphNodeSelection& caller,
                                                                 QString& outError);

/// Make provider the default of a declared slot. Every pass that names the slot without a provider then binds it,
/// so callers confirm the affected passes first. Failure leaves inoutSnapshot unchanged; outError names the repair.
[[nodiscard]] RenderGraphDocumentStatus SetQuerySlotDefault(RenderGraphSnapshot& inoutSnapshot,
                                                            const QString& manifest,
                                                            const QString& slot,
                                                            const QString& provider,
                                                            QString& outError);
} // namespace ludus::editor
