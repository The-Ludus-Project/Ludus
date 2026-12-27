#pragma once

// Editor model of the render-script attachments in ludus.render-scripts.json (RS5).
// docs/architecture/render-graph-authoring.md#project-render-scripts-and-debug-text owns the design and
// docs/development/render-graph-authoring.md the workflow. The project tools own validation
// (scripts/python/ludus_tools/render_graph_script_session.py); these edits keep one draft coherent across the
// graph's endpoints and the sidecar and name what they change.

#include <ludus/foundation/base/types.h>

#include "internal/graph_bindings.h"
#include "internal/render_graph_document.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
/// Saved file name beside ludus.project.json.
[[nodiscard]] QString GetRenderScriptsFileName();
/// Extension of a project callback, including its dot.
[[nodiscard]] QString GetRenderScriptSuffix();

/// @brief One graph endpoint a script could bind, from the project tools' describe-scripts.
struct RenderScriptCandidate final
{
    QString Kind; ///< Input, Buffer or Export.
    QString Producer;
    QString Port;
    QString Resource;
    QJsonValue Layout;
    /// Authored value of an input, shown as the default a bypassed script leaves in place.
    QJsonValue Authored;
    QStringList Cadences;
    /// Plan pass that consumes an input; empty for a result.
    QString Pass;
    /// Why no project may bind it, with the repair; empty when it can be bound.
    QString UnsupportedReason;
    /// Why the live preview cannot exchange it yet, with an alternative; empty when it can.
    QString PreviewReason;
    foundation::int64 Bytes = 0;
    foundation::uint32 Version = 0;
    bool IsWrite = false;

    /// Readable "Main/map.exposure".
    [[nodiscard]] QString GetName() const;
    [[nodiscard]] bool operator==(const RenderScriptCandidate& other) const = default;
};

/// @brief One attachment row. Stable IDs name it, its endpoints (the ports' `id`) and its trigger.
struct RenderScriptAttachment final
{
    QString Id;
    QString Source;
    /// Declared binding key, or the root path of a project without bindings.
    QString Graph;
    QString Root;
    QString Configuration;
    /// Null Targets with IsForAllTargets runs for every eligible World and scene.
    bool IsForAllTargets = false;
    QVector<GraphBindingScope> Targets;
    /// Requested endpoints in declaration order; a callback names them by one-based position.
    QJsonArray Ports;
    /// Trigger of an event without endpoints, which otherwise set it. Edited through render_graph_variables.h.
    QString Cadence;
    /// Reads or writes render variables; the Variables view lists it as an event.
    bool HasVariableBindings = false;
    /// Runs in the Editor and development builds only. A shipping cook removes it with the exports only it reads (RS6).
    bool IsDevelopment = false;

    /// True when the attachment runs for this outermost target.
    [[nodiscard]] bool IsEligible(const GraphBindingScope& target) const;
    /// True for an attachment that reads completed results rather than supplying inputs.
    [[nodiscard]] bool IsReader() const;
    [[nodiscard]] bool operator==(const RenderScriptAttachment& other) const = default;
};

/// @brief Stable identities of one attachment for other views, such as Variables and Events.
struct RenderScriptIdentity final
{
    QString Attachment;
    QStringList Endpoints;
    /// `<attachment>/<cadence>`, unchanged by label, source or target edits.
    QString Trigger;
};

/// Decode the sidecar. An absent file is an empty version 1 document. False with an explanation for bytes this Editor
/// cannot edit, which stay untouched.
[[nodiscard]] bool
ReadRenderScriptDocument(const RenderGraphScriptFiles& files, QJsonObject& outDocument, QString& outError);
/// Encode document as the project tools do. False when it exceeds the sidecar limit; outFiles is then unchanged.
[[nodiscard]] bool
WriteRenderScriptDocument(RenderGraphScriptFiles& outFiles, const QJsonObject& document, QString& outError);
/// Encode attachment over its stored row, which keeps members this Editor edits elsewhere.
[[nodiscard]] QJsonObject WriteRenderScriptAttachment(const RenderScriptAttachment& attachment,
                                                      const QJsonObject& original);
/// Read every attachment. An absent sidecar has none. False with an explanation for a shape this model cannot show;
/// the bytes stay untouched and the project tools remain the authority.
[[nodiscard]] bool
ParseRenderScripts(const RenderGraphScriptFiles& files, QVector<RenderScriptAttachment>& outScripts, QString& outError);
/// The identities that Variables and Events reference (RV3).
[[nodiscard]] RenderScriptIdentity GetRenderScriptIdentity(const RenderScriptAttachment& attachment);
/// Stable key of a port's cadence: its name, or "every:N".
[[nodiscard]] QString GetRenderScriptTrigger(const QJsonValue& cadence);
/// Inverse of GetRenderScriptTrigger.
[[nodiscard]] QJsonValue MakeRenderScriptCadence(const QString& trigger);
/// Readable trigger, such as "Before each render" or "Every 16 renders".
[[nodiscard]] QString DescribeRenderScriptTrigger(const QString& trigger);
/// Readable builds that run an attachment.
[[nodiscard]] QString DescribeRenderScriptBuilds(bool isDevelopment);
/// Transfer size of one port request.
[[nodiscard]] foundation::int64 GetRenderScriptPortBytes(const QJsonObject& port);
/// Readable "exposure ← gain" or "power → result" line of a port.
[[nodiscard]] QString DescribeRenderScriptPort(const QJsonObject& port);
/// Read describe-scripts' candidate rows.
[[nodiscard]] QVector<RenderScriptCandidate> ParseRenderScriptCandidates(const QJsonArray& rows);
/// A port requesting candidate. A Buffer port reads its first count records of one 32-bit field.
[[nodiscard]] QJsonObject MakeRenderScriptPort(const RenderScriptCandidate& candidate,
                                               const QString& id,
                                               const QString& trigger,
                                               const QString& fieldType = QStringLiteral("Float32"),
                                               foundation::int32 count = 1);
/// proposed as a valid identifier, with a numeric suffix when taken already holds it in any case.
[[nodiscard]] QString GetAvailableRenderScriptId(const QString& proposed, const QStringList& taken);
/// Endpoints the root configuration declares, in order; empty when it declares none.
[[nodiscard]] QJsonArray
GetRenderScriptEndpoints(const RenderGraphSnapshot& snapshot, const QString& rootGraph, const QString& configuration);

/// Add an attachment and the endpoints it needs, and stage newSource at its path unless null. Equal existing endpoints
/// are shared. A rejected edit leaves inoutSnapshot unchanged.
[[nodiscard]] bool AddRenderScript(RenderGraphSnapshot& inoutSnapshot,
                                   const QString& rootGraph,
                                   const RenderScriptAttachment& attachment,
                                   const QByteArray& newSource,
                                   QString& outError);
/// Replace the attachment id with attachment (targets, source, trigger or ports) and drop endpoints nobody else uses.
[[nodiscard]] bool ReplaceRenderScript(RenderGraphSnapshot& inoutSnapshot,
                                       const QString& rootGraph,
                                       const QString& id,
                                       const RenderScriptAttachment& attachment,
                                       QString& outError);
/// Point endpoint id of one root configuration at another producer, in the graph and in every attachment requesting it.
[[nodiscard]] bool RebindRenderScriptEndpoint(RenderGraphSnapshot& inoutSnapshot,
                                              const QString& rootGraph,
                                              const RenderScriptAttachment& attachment,
                                              const QJsonObject& port,
                                              QString& outError);
/// Remove an attachment and the endpoints only it used. The callback file stays in the project.
[[nodiscard]] bool
RemoveRenderScript(RenderGraphSnapshot& inoutSnapshot, const QString& rootGraph, const QString& id, QString& outError);
/// What removing the attachment changes, for its confirmation.
[[nodiscard]] QString DescribeRenderScriptRemoval(const RenderGraphSnapshot& snapshot,
                                                  const QString& rootGraph,
                                                  const RenderScriptAttachment& attachment);

/// Keep endpoints and attachments on a node that the canvas renames, wherever the root graph instantiates it.
void FollowRenamedRenderScriptNode(RenderGraphSnapshot& inoutSnapshot,
                                   const QString& rootGraph,
                                   const QString& rootPath,
                                   const RenderGraphNodeSelection& renamed,
                                   const QString& name);
/// Keep attachments on a root configuration that the canvas renames.
void FollowRenamedRenderScriptConfiguration(RenderGraphSnapshot& inoutSnapshot,
                                            const QString& rootPath,
                                            const QString& configuration,
                                            const QString& name);
} // namespace ludus::editor
