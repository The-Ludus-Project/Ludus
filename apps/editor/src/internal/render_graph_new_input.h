#pragma once

#include <ludus/foundation/base/compiler.h>

#include <QString>

namespace ludus::editor
{
class RenderGraphDocument;

/// How a wire from one output can end on a node's body by giving the node a new matching input.
/// See PlanRenderGraphNewInput and docs/development/render-graph-authoring.md#node-canvas-and-preview-rg3b.
struct RenderGraphNewInputPlan final
{
    /// Empty when the new input is admitted; otherwise a reason code: the shared validator's link codes
    /// (Port, TypeMismatch, Cycle, AttachmentMismatch), Capacity, SharedProgram or SharedConfiguration.
    QString Code;
    /// Why the input cannot be added and what to do instead; empty when admitted.
    QString Reason;
    /// Name of the new port: the source port's name, numbered when the target already uses it.
    QString Port;
    /// Type of the new port: the type of the output the wire starts at.
    QString Type;
    /// Endpoint the new connection ends at: `node.port`, or `#outputs.port` for a new configuration output.
    QString To;
    [[nodiscard]] LUDUS_INLINE bool IsLegal() const noexcept
    {
        return Code.isEmpty();
    }
};

/// Plan a new input on node for a wire from the output `from` in one configuration of the draft.
/// node is a pipeline node (a new Read Input), a Subgraph node (a new input of its referenced configuration)
/// or `#outputs` (a new configuration output whose source is `from`). Other kinds have fixed inputs.
/// Rejects a type the target cannot declare, a full port list, a pipeline whose shader program another node also
/// runs (the builder requires one resource interface per shared function), a Subgraph whose configuration other
/// Subgraph nodes also use (each caller must connect every input), and every edge CheckRenderGraphLinkToNewInput
/// rejects. Reads the draft only; GUI thread.
[[nodiscard]] RenderGraphNewInputPlan PlanRenderGraphNewInput(const RenderGraphDocument& document,
                                                              const QString& file,
                                                              const QString& configuration,
                                                              const QString& from,
                                                              const QString& node);

/// One-line description of an admitted plan for the canvas drag hint and status line, naming the new port,
/// its type and its owner; for a rejected plan, the reason code and reason.
[[nodiscard]] QString DescribeRenderGraphNewInput(const RenderGraphNewInputPlan& plan, const QString& from);

} // namespace ludus::editor
