#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/controller.h"
#include "internal/render_graph_source.h"
#include "internal/viewport_trace.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>

QT_BEGIN_NAMESPACE
class QProcess;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Identity captured when a render-graph job starts; results publish only if it still matches.
struct RenderGraphJobRequest final
{
    foundation::uint64 Request = 0;
    foundation::uint64 ProjectEpoch = 0;
    foundation::uint64 Revision = 0;
    foundation::uint64 DraftRevision = 0; ///< Text revision visible when the source snapshot was captured.
    QString Action;
    QByteArray InputIdentity;   ///< Semantic identity of the captured source version and configuration.
    bool ShouldPreview = false; ///< Publish only success matching that source version's current identity.
    RenderGraphSource Source =
        RenderGraphSource::Draft; ///< Automatic previews capture Saved; explicit builds use Draft.
    QStringList Arguments;
    QString SnapshotDirectory;
    /// Immutable stdin bytes, bounded by the producing operation's wire policy.
    /// Empty closes stdin too. The job never interprets or logs this payload.
    QByteArray StandardInput;
    GraphEditTrace EditTrace{};
};

/// The outermost authoring target. Imported scenes always use their host World.
enum class GraphBindingTarget : foundation::uint8
{
    World,
    Scene,
};

/// Prepare describe-bindings for Start: the saved bindings or their first validation error, root configurations,
/// project Worlds and scene sources and a first-setup proposal, in Payload.bindings. Never writes files.
[[nodiscard]] RenderGraphJobRequest MakeGraphBindingDescriptionRequest(const QString& projectRoot);
/// Prepare save-bindings for Start: the tools validate document and replace ludus.rendering.json atomically.
[[nodiscard]] RenderGraphJobRequest MakeGraphBindingSaveRequest(const QString& projectRoot, const QByteArray& document);

/// ScriptGrants also links the selected graph's declared script ports without reading or running script code.
enum class GraphBindingQuery : foundation::uint8
{
    Choices,
    ScriptGrants,
};

/// Prepare a read-only project binding lookup for Start. Supply a project-relative
/// target path. Null graph and configuration names request the authored defaults.
/// The job returns the selected root, configuration and eligible keys in Payload.bindings.
[[nodiscard]] RenderGraphJobRequest MakeGraphBindingRequest(const QString& projectRoot,
                                                            GraphBindingTarget kind,
                                                            const QString& relativePath,
                                                            const QString& graph = {},
                                                            const QString& configuration = {},
                                                            GraphBindingQuery query = GraphBindingQuery::Choices);

/// Prepare cook-bindings for Start (WB4): resolve the saved ludus.rendering.json for the named project-relative Worlds
/// and direct scenes (all saved Worlds and bound scenes when both lists are empty) and publish their admitted graph
/// choices as a verified table under outputDirectory, which the job owns. A non-null graph or configuration asks for
/// that single choice of the one named target. Payload.bound_graphs reports the identity, scope and the targets whose
/// choices changed. A rejected request keeps the previous package. Never writes project files.
[[nodiscard]] RenderGraphJobRequest MakeGraphBindingCookRequest(const QString& projectRoot,
                                                                const QString& outputDirectory,
                                                                const QStringList& worlds,
                                                                const QStringList& scenes,
                                                                const QString& graph = {},
                                                                const QString& configuration = {});

/// Copied CLI result. Payload holds the versioned success object; failures keep the
/// stable error code, message and the authored-source location/diagnostics.
struct RenderGraphJobResult final
{
    RenderGraphJobRequest Request;
    bool IsSuccessful = false;
    bool IsCancelled = false;
    QJsonObject Payload;
    QString Code;
    QString Message;
    QJsonObject Location;
    QJsonArray Diagnostics;
    /// A successful build's warnings (build.diagnostics), such as RenderGraphBuildReasonlessFailure; they do not
    /// reject it. Ignored for a failed result, whose rows are Diagnostics.
    QJsonArray Warnings;
    /// Number of Error List rows. Structured graph batches replace the legacy summary;
    /// shader diagnostics retain their build summary. Success has one informational row, then its warnings.
    [[nodiscard]] foundation::int32 GetDiagnosticCount() const;
    /// True when any validator row carries revision-bound authored JSON locations.
    [[nodiscard]] bool HasSourceSites() const;
    /// Copied row record, or empty for an out-of-range row or a success's informational row 0. Never mutates the
    /// result.
    [[nodiscard]] QJsonObject GetDiagnostic(foundation::int32 row) const;
};

/// Plain-text message with bounded tool-provided expected/actual values and repair guidance.
[[nodiscard]] QString DescribeRenderGraphDiagnostic(const QJsonObject& diagnostic);

// Runs `python -m ludus_tools --json render-graph ...` from the tooling checkout, so
// the editor and CLI share one backend and produce identical results for the same
// draft snapshot. One job at a time; bounded output; Cancel kills the process.
// The GUI thread never waits for it. Results carry the captured request identity.
class RenderGraphJob final : public QObject
{
    Q_OBJECT
public:
    static constexpr qsizetype MAX_OUTPUT_BYTES = qsizetype{2} * 1024 * 1024;

    explicit RenderGraphJob(QObject* parentOrNull = nullptr);
    ~RenderGraphJob() override;
    RenderGraphJob(const RenderGraphJob&) = delete;
    RenderGraphJob& operator=(const RenderGraphJob&) = delete;
    /// Start one job; false when another job is active or the tooling root is missing.
    [[nodiscard]] bool Start(const ToolingPaths& tooling, const RenderGraphJobRequest& request);
    void Cancel();
    [[nodiscard]] bool IsActive() const noexcept;
    /// Block the calling (GUI) thread until the active job finishes or milliseconds pass, emitting Finished
    /// before returning. For short explicit operations whose caller must know the outcome now. True when no job
    /// remains active.
    [[nodiscard]] bool WaitForFinished(foundation::int32 milliseconds);
    /// Parse one CLI JSON document into a result; shared with tests for CLI equivalence.
    [[nodiscard]] static RenderGraphJobResult
    ParseOutput(const RenderGraphJobRequest& request, const QByteArray& output, foundation::int32 exitCode);

Q_SIGNALS:
    void Finished(const ludus::editor::RenderGraphJobResult& result);

private:
    void finish(foundation::int32 exitCode, bool isCrashed);
    QProcess* mProcessOrNull = nullptr;
    RenderGraphJobRequest mRequest;
    QByteArray mOutput;
    bool mIsCancelled = false;
    foundation::uint64 mProcessRequestedTicks = 0;
    ViewportTraceToken mProcessStartTrace;
    ViewportTraceToken mProcessTrace;
};
} // namespace ludus::editor
