#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_scripts.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace ludus::editor
{
/// @brief A ready-made callback body the script picker offers (RS5). Each is ordinary project source once added.
struct RenderScriptOperation final
{
    /// Stable identity for other pickers, such as the Events view.
    QString Id;
    QString Label;
    QString Description;
};

/// Operations that can bind candidate: value drivers for an input, summaries for a result.
[[nodiscard]] QVector<RenderScriptOperation> GetRenderScriptOperations(const RenderScriptCandidate& candidate);
/// Complete callback source of an operation, starting from the authored value. Empty for an unknown operation.
[[nodiscard]] QByteArray MakeRenderScriptSource(const QString& operation, const RenderScriptCandidate& candidate);
/// How a script's callback uses its one-based port, for a script that binds several endpoints.
[[nodiscard]] QString DescribeRenderScriptPortCall(const QJsonObject& port, foundation::int32 ordinal);
/// Typed native callback for a host that registers project C++ statically
/// (runtime/render_scripts/host.hpp, Program::NativeOrNull).
[[nodiscard]] QString MakeNativeRenderScriptStub(const QString& id, const RenderScriptCandidate& candidate);
/// Why the Editor cannot run a C++ callback itself, and what to do with the stub.
[[nodiscard]] QString DescribeNativeRenderScriptSetup();
} // namespace ludus::editor
