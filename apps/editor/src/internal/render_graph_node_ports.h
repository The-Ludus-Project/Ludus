#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace ludus::editor
{
class RenderGraphDocument;

/// Switch limits mirror the graph compiler. Input numbers and the selected field are one-based.
inline constexpr foundation::int32 MIN_SWITCH_INPUTS = 2;
inline constexpr foundation::int32 MAX_SWITCH_INPUTS = 8;

/// Bound the number of canvas ports even for an unvalidated draft.
[[nodiscard]] foundation::int32 GetSwitchInputCount(const QJsonObject& node);
/// Stable input port identity, independent of the connected source.
[[nodiscard]] QString GetSwitchInputName(foundation::int32 number);
/// Input selected for compilation and resource inspection.
[[nodiscard]] QString GetSelectedSwitchInput(const QJsonObject& node);

/// One typed node port, including graph-only RenderSize values and texture inputs.
struct RenderGraphPort final
{
    QString Id;
    QString Type;
};

/// Inputs (consumed) and outputs (produced) of one authored node or configuration interface.
struct RenderGraphNodePorts final
{
    QVector<RenderGraphPort> Inputs;
    QVector<RenderGraphPort> Outputs;
};

/// Read authored id/type pairs without changing declarations; storage is owned by the result.
[[nodiscard]] QVector<RenderGraphPort> ReadRenderGraphInterfacePorts(const QJsonArray& ports);

/// Ports of one node, mirroring ludus_tools.render_graph `node_ports`. A Subgraph's ports
/// are its referenced configuration's interface, resolved from the package draft.
/// @return False when a Subgraph's asset or configuration is not in the draft.
[[nodiscard]] bool
GetRenderGraphNodePorts(const RenderGraphDocument& document, const QJsonObject& node, RenderGraphNodePorts& outPorts);

} // namespace ludus::editor
