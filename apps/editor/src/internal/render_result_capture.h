#pragma once

// Freezes the live values of the shown graph and hands them to the project tools, which own the baseline format and the
// comparison (RV5, scripts/python/ludus_tools/render_results.py). The headless command reads the same files.
// See docs/architecture/render-graph-authoring.md#save-an-accepted-reference.

#include <ludus/foundation/base/types.h>

#include "internal/controller.h"
#include "internal/render_graph_job.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTemporaryDir>
#include <QVector>

namespace ludus::editor
{
/// What the live preview draws now, copied. It holds descriptions only, never a device, a context or a handle.
struct RenderResultSource final
{
    /// Why the drawn image is not the current draft yet, with the next step; empty when it is.
    QString Problem;
    /// Viewport size in pixels and the world-to-clip matrix; empty before the first render.
    QJsonObject View;
    /// Hex digest of the drawn scene's asset files; empty without one.
    QString Assets;
    /// Adapter and tool versions, as capture comparison records keep them.
    QJsonObject Environment;
};

/// One frozen live result with the graph package that drew it. Later renders and edits do not change it.
struct RenderResultCapture final
{
    QString ProjectRoot;
    /// The staged root graph and its configuration.
    QString RootGraph;
    QString Configuration;
    /// The `save-result` request without the author's choices.
    QJsonObject Request;
    QTemporaryDir Package;
};

/// How far a value may be from the truth. The kind uses the names of the record format.
struct RenderResultUncertainty final
{
    /// Unknown, Exact, Entered or Variable.
    QString Kind = QStringLiteral("Unknown");
    /// One standard deviation in the value's unit, for Entered.
    foundation::float64 Value = 0;
    /// Variable that estimates it, for Variable.
    QString Variable;
};

/// One value to keep.
struct RenderResultField final
{
    QString Id;
    RenderResultUncertainty Uncertainty;
    /// Allowed difference in the value's unit, and as a fraction of the baseline. The larger one applies.
    foundation::float64 Absolute = 0;
    foundation::float64 Relative = 0;
};

/// What the author chose in Save as Baseline.
struct RenderResultChoice final
{
    QString Name;
    QVector<RenderResultField> Fields;
    /// Graph settings and input variables that define the problem, by ID.
    QStringList FixedSettings;
    QStringList FixedVariables;
    /// Whether a comparison requires the same camera and viewport size.
    bool IsViewFixed = true;
    /// Project-relative comparison.json of a capture, or empty.
    QString Comparison;
};

/// Runs one project-tool request at a time. GUI thread only.
class RenderResultTool final : public QObject
{
    Q_OBJECT
public:
    explicit RenderResultTool(const ToolingPaths& tooling, QObject* parentOrNull = nullptr);

    /// List the project's baselines: Payload.results.baselines.
    void List(const QString& projectRoot);
    /// Save a frozen result: Payload.result.
    /// @param replacedDigest Digest of the file the author agreed to replace, or empty for a new one. An existing file
    /// without it fails with RenderResultExists, whose Location holds its path and sha256.
    void Save(const RenderResultCapture& capture, const RenderResultChoice& choice, const QString& replacedDigest);
    /// Compare a frozen result with one baseline: Payload.comparison. Writes nothing.
    void Compare(const RenderResultCapture& capture, const QString& baseline, bool shouldAllowMethodChange);
    [[nodiscard]] bool IsRunning() const noexcept
    {
        return mJob.IsActive();
    }

Q_SIGNALS:
    /// Always follows a request, also when the tools could not start. Superseded requests report nothing.
    void Finished(const ludus::editor::RenderGraphJobResult& result);

private:
    void start(const RenderGraphJobRequest& request);
    void run();

    ToolingPaths mTooling;
    RenderGraphJob mJob;
    RenderGraphJobRequest mNext;
    foundation::uint64 mSerial = 0;
    bool mHasNext = false;
};
} // namespace ludus::editor
