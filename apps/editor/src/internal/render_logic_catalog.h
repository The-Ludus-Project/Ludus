#pragma once

// Ready-made events of the Variables view (RV3): reduce, combine, compare, supply, watch and log without writing code.
// Each generates ordinary project Luau, which an author can open and change.

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_variables.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
/// What an operation takes and gives.
enum class RenderLogicShape : foundation::uint8
{
    Reduce,  ///< Any number of variables, or the values of one completed result, into one variable.
    Pair,    ///< Two variables in a fixed order into one variable.
    Supply,  ///< One variable into one graph input.
    Observe, ///< Any number of variables, or one completed result, reported and never written.
    Custom,  ///< An authored callback with any connections.
};

struct RenderLogicOperation final
{
    /// Stable name, also written in the generated source.
    QString Id;
    QString Label;
    QString Description;
    /// Names of the fixed operands of a Pair.
    QString First;
    QString Second;
    RenderLogicShape Shape = RenderLogicShape::Reduce;
};

[[nodiscard]] const QVector<RenderLogicOperation>& GetRenderLogicOperations();
/// Null for an unknown name.
[[nodiscard]] const RenderLogicOperation* FindRenderLogicOperationOrNull(const QString& id);
/// Complete callback source.
/// @param event Event with its bindings and ports, which number the inputs and outputs.
/// @param operands First and second variable of a Pair; ignored by the others.
/// @param outputTypes Scalar type of each output in script order: graph inputs, then written variables by ID.
/// @return Empty for an unknown operation or an operand that the event does not read.
[[nodiscard]] QByteArray MakeRenderLogicSource(const QString& operation,
                                               const RenderEvent& event,
                                               const QStringList& operands,
                                               const QStringList& outputTypes);
/// Operation that generated source, or empty for project code. An edited body is project code.
[[nodiscard]] QString ReadRenderLogicOperation(const QByteArray& source);
/// Why an event with this source cannot take another connection, with the alternative. Empty when it can.
[[nodiscard]] QString
DescribeRenderLogicConnection(const QByteArray& source, const RenderEvent& event, RenderVariableAccess access);
/// Follow a changed connection in a callback, which numbers its inputs and outputs in ID order.
/// @param inputsBefore Variables of `event.Inputs` that source was written for; inputsAfter those it receives now.
/// @param outputsBefore Outputs that source was written for, with graph inputs as empty names.
/// @return source with every literal `event.Inputs[N]` and `api.Write…(N,` renumbered. A use of an input that is gone
/// becomes an error that names it, so it can never read another variable unnoticed.
[[nodiscard]] QByteArray RenumberRenderLogicSource(const QByteArray& source,
                                                   const QStringList& inputsBefore,
                                                   const QStringList& inputsAfter,
                                                   const QStringList& outputsBefore,
                                                   const QStringList& outputsAfter);
/// Read when the writer finishes before an event with this trigger starts, else Previous.
[[nodiscard]] RenderVariableAccess
GetRenderLogicAccess(const RenderVariable& variable, const QString& trigger, const QVector<RenderEvent>& events);
/// Trigger that lets an event read these variables: the writer's completion trigger, or When inputs change.
[[nodiscard]] QString GetRenderLogicTrigger(const QStringList& reads,
                                            const QVector<RenderVariable>& variables,
                                            const QVector<RenderEvent>& events);
} // namespace ludus::editor
