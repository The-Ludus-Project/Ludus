#include "design_tokens.h"
#include "internal/render_graph_configuration_editor.h"
#include "internal/render_graph_scene_bundle.h"
#include "internal/render_graph_settings_editor.h"
#include "internal/render_graph_targets.h"
#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/static_array.hpp>

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/render_graph_worker.h"
#endif
#include "internal/code_document_controller.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_panel.h"
#include "internal/code_language_registry.h"
#include "internal/code_navigation.h"
#include "internal/device_demo_graph_state.h"
#include "internal/disclosure_button.h"
#include "internal/editor_icons.h"
#include "internal/error_list.h"
#include "internal/graph_bindings_document.h"
#include "internal/graph_properties_layout.h"
#include "internal/item_selection.h"
#include "internal/new_render_graph_dialog.h"
#include "internal/path_text.h"
#include "internal/project_files.h"
#include "internal/property_panel_fit.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_canvas_feedback.h"
#include "internal/render_graph_comments.h"
#include "internal/render_graph_diagnostics.h"
#include "internal/render_graph_execution_plan.h"
#include "internal/render_graph_history.h"
#include "internal/render_graph_new_input.h"
#include "internal/render_graph_node_ports.h"
#include "internal/render_graph_options.h"
#include "internal/render_graph_pass_bindings.h"
#include "internal/render_graph_pipeline.h"
#include "internal/render_graph_quick_add.h"
#include "internal/render_graph_quick_add_graphs.h"
#include "internal/render_graph_recovery.h"
#include "internal/render_graph_reroutes.h"
#include "internal/render_graph_resource_inspection.h"
#include "internal/render_graph_resource_repair.h"
#include "internal/render_graph_resources.h"
#include "internal/render_graph_scene_domains.h"
#include "internal/render_graph_scene_participation.h"
#include "internal/render_graph_scripts.h"
#include "internal/render_graph_shader_assistance.h"
#include "internal/render_graph_shader_creation.h"
#include "internal/render_graph_shader_edits.h"
#include "internal/render_graph_shader_entries.h"
#include "internal/render_graph_shader_interface.h"
#include "internal/render_graph_shader_language.h"
#include "internal/render_graph_shader_usages.h"
#include "internal/render_graph_stage_bar.h"
#include "internal/render_graph_template_registry.h"
#include "internal/render_graph_upscale_node.h"
#include "internal/render_logic_actions.h"
#include "internal/render_logic_panel.h"
#include "internal/render_script_actions.h"
#include "internal/render_script_controller.h"
#include "internal/render_script_panel.h"
#include "internal/renderer_workspace.h"
#include "internal/theme_colour.h"
#include "internal/window_teardown.h"

#include <ludus/foundation/base/core.h>

#include "internal/render_preview.h"
#include "internal/world_data_live_set.h"
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
#    include "internal/render_graph_device_profile.h"
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include <ludus/foundation/profiling/profiling.hpp>
#    include <ludus/graphics/rhi/device.h>

#    include "editor_default_graph.h"
#    include "editor_renderer_static.h"
#    include "internal/ray_path_inspection.h"
#    include "internal/render_graph_capture_profile.h"
#    include "internal/render_graph_preview.h"
#    include "internal/rendering_experiment.h"
#    include "internal/texture_viewer.h"
#    include "internal/viewport_debug_panel.h"
#    include "internal/viewport_graph_binding.h"
#    include "internal/viewport_render_recovery.h"
#    include "renderer_composite.h"
#endif

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPair>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBlock>
#include <QTextDocument>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 MAX_EXTENT = static_cast<int32>(content::render_graph_format::MAX_TARGET_EXTENT);
constexpr int32 MAX_COORDINATE = RenderGraphDocument::MAX_COORDINATE;
constexpr int32 MINIMUM_CANVAS_WIDTH = 360;
// The source tree stays wide enough for nested node names.
constexpr int32 MINIMUM_SOURCE_TREE_WIDTH = 200;
constexpr int32 STATUS_VISIBLE_LINES = 1;
constexpr int32 SOURCE_PAGE_MARGIN = design::SPACING_EXTRA_SMALL;
constexpr int32 SOURCE_PAGE_SPACING = design::SPACING_EXTRA_SMALL;
constexpr int32 STATUS_PADDING_PIXELS = 4;
// Shares of the status row on the Source view: the graph status (build results and where their problems are listed)
// keeps a whole line, while each source label clips to one line with its full text in the tooltip.
constexpr int32 SOURCE_STATUS_SHARE = 1;
constexpr int32 GRAPH_STATUS_SHARE = 3;
constexpr int32 SOURCE_VIEW_STATE_VERSION = 1;

// Initial share of the document's width: source tree, then the Canvas/Source/Plan/Textures views.
constexpr int32 SOURCE_TREE_SHARE = 1;
constexpr int32 VIEWS_SHARE = 4;
constexpr int32 SOURCE_TREE_COLUMN = 0;
constexpr int32 VIEWS_COLUMN = 1;
namespace renderer = graphics::renderer;
/// Columns of the World features table: feature, support, scene function and where to call it.
constexpr usize WORLD_FEATURE_COLUMN_COUNT = 4;
/// Support column, whose tooltip explains the support level instead of repeating the cell.
constexpr usize WORLD_FEATURE_SUPPORT_COLUMN = 1;
/// Scene function and callback columns: kept in the model, shown under the list for the current row.
constexpr int32 WORLD_FEATURE_FUNCTION_COLUMN = 2;
constexpr int32 WORLD_FEATURE_CALLBACK_COLUMN = 3;
/// Tabs of the document's view switcher, in order.
enum DocumentView : int32
{
    CANVAS_VIEW,
    SOURCE_VIEW,
    PLAN_VIEW,
    TEXTURES_VIEW,
};
const QString DEFAULT_CONFIGURATION = QStringLiteral("(asset default)");
const QString WORKER_SOCKET_KEY = QStringLiteral("renderGraph/workerSocket");
const QString SOURCES_VISIBLE_KEY = QStringLiteral("renderGraph/sourcesVisible");
const QString SPLITTER_STATE_KEY = QStringLiteral("renderGraph/splitterState");

void SetSourceStatus(QLabel& inoutLabel, const QString& status, const QString& problem = {})
{
    inoutLabel.setText(status);
    inoutLabel.setToolTip(
        QStringLiteral("<p>%1</p>%2")
            .arg(status.toHtmlEscaped(),
                 problem.isEmpty() == true ? QString() : QStringLiteral("<pre>%1</pre>").arg(problem.toHtmlEscaped())));
}

/// Smallest preview frame, in logical pixels; a frame letterboxes into whatever the dock gives beyond it.
constexpr int32 PREVIEW_MINIMUM_WIDTH = 160;
constexpr int32 PREVIEW_MINIMUM_HEIGHT = 120;

/// Paints the last presented preview frame, letterboxed to its aspect ratio. Until a frame arrives it is one quiet
/// caption line instead of an empty black box, so the dock's other contents keep the room; it stays shown (and
/// visible to the render loop's consumer check) so the first frame can arrive.
class PreviewImage final : public QWidget
{
public:
    explicit PreviewImage(QWidget* parentOrNull) : QWidget(parentOrNull)
    {
        setObjectName(QStringLiteral("renderGraphPreviewImage"));
        setAccessibleName(QStringLiteral("Render preview"));
        applyEmptyState();
    }
    void SetImage(const QImage& image)
    {
        const bool wasEmpty = mImage.isNull();
        mImage = image;
        if (wasEmpty != mImage.isNull())
        {
            applyEmptyState();
        }
        update();
    }
    [[nodiscard]] bool IsEmpty() const noexcept
    {
        return mImage.isNull();
    }
    /// What the empty preview says in place of a frame.
    [[nodiscard]] static QString GetEmptyText()
    {
        return QStringLiteral("No preview frame yet");
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        if (mImage.isNull() == true)
        {
            painter.setPen(GetThemeQColour(design::ThemeColour::TextTertiary));
            painter.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, GetEmptyText());
            return;
        }
        painter.fillRect(rect(), GetThemeQColour(design::ThemeColour::SurfaceViewport));
        const QSize size = mImage.size().scaled(this->size(), Qt::KeepAspectRatio);
        const QRect target(QPoint((width() - size.width()) / 2, (height() - size.height()) / 2), size);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, mImage);
    }

private:
    void applyEmptyState()
    {
        const bool isEmpty = mImage.isNull();
        setAttribute(Qt::WA_OpaquePaintEvent, isEmpty == false);
        if (isEmpty == true)
        {
            setMinimumSize(0, fontMetrics().height());
            setMaximumHeight(fontMetrics().height());
        }
        else
        {
            setMinimumSize(PREVIEW_MINIMUM_WIDTH, PREVIEW_MINIMUM_HEIGHT);
            setMaximumHeight(QWIDGETSIZE_MAX);
        }
        updateGeometry();
    }

    QImage mImage;
};

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
namespace default_graph = render_graph_packages::editor_default_graph;
namespace host_fixture = render_graph_packages::editor_renderer_static;

/// What the World features table and warning depend on in the drawing graph, for the warning's refresh identity.
QByteArray DescribeWorldFeatureIdentity(const RenderGraphPreview* previewOrNull)
{
    QByteArray identity;
    if (previewOrNull == nullptr)
    {
        return identity;
    }
    identity += previewOrNull->GetActiveSource().Configuration.toUtf8() + '\n';
    identity += QByteArray::number(previewOrNull->GetUnrenderedWorldFeatures());
    for (usize index = 0; index < renderer::WORLD_FEATURE_COUNT; ++index)
    {
        renderer::WorldFeatureSupport support = renderer::WorldFeatureSupport::NotRendered;
        const bool hasGraph =
            previewOrNull->GetWorldFeatureSupport(static_cast<renderer::WorldFeature>(index), support);
        identity += hasGraph == true ? static_cast<char>('0' + static_cast<int>(support)) : '-';
    }
    return identity;
}

constexpr bool AreHostInterfacesEqual()
{
    for (usize i = 0; i < default_graph::INTERFACE_IDENTITY.GetSize(); ++i)
    {
        if (default_graph::INTERFACE_IDENTITY[i] != host_fixture::INTERFACE_IDENTITY[i])
        {
            return false;
        }
    }
    return true;
}
// The engine default is the editor's host interface. The frozen RG2 fixture that the
// preview parity tests cook must keep the same CPU interface, so either can be previewed.
static_assert(AreHostInterfacesEqual() == true,
              "The default render graph and the editor host fixture must share one RendererStatic interface");

bool AreMatricesEqual(const math::Matrix4& left, const math::Matrix4& right)
{
    for (usize i = 0; i < 4; ++i)
    {
        const math::Vector4& a = left.Columns[i];
        const math::Vector4& b = right.Columns[i];
        if (a.X != b.X || a.Y != b.Y || a.Z != b.Z || a.W != b.W)
        {
            return false;
        }
    }
    return true;
}
#endif

QStringList GetChoices(const QString& field)
{
    if (field == QStringLiteral("algorithm"))
    {
        return GetUpscaleAlgorithms();
    }
    if (field == QStringLiteral("curve"))
    {
        // ToneMap display curves.
        return {QStringLiteral("Reinhard"), QStringLiteral("PbrNeutral")};
    }
    if (field == QStringLiteral("color_processing"))
    {
        return {QStringLiteral("Linear"), QStringLiteral("Perceptual")};
    }
    if (field == QStringLiteral("mode"))
    {
        return {QStringLiteral("ColorAndDepth"), QStringLiteral("DepthOnly")};
    }
    if (field == QStringLiteral("role"))
    {
        return {QStringLiteral("Presentation"), QStringLiteral("Offscreen")};
    }
    if (field == QStringLiteral("target_type") || field == QStringLiteral("type"))
    {
        return {QStringLiteral("ColorTexture"), QStringLiteral("DepthTexture")};
    }
    if (field == QStringLiteral("format"))
    {
        return {QStringLiteral("RGBA8Unorm"), QStringLiteral("RGBA16Float"), QStringLiteral("Depth32Float")};
    }
    if (field == QStringLiteral("vertex_layout"))
    {
        return {QStringLiteral("RendererStatic")};
    }
    if (field == QStringLiteral("material"))
    {
        return {QStringLiteral("DefaultOpaque")};
    }
    if (field.endsWith(QStringLiteral("_load")))
    {
        return {QStringLiteral("Clear"), QStringLiteral("Load"), QStringLiteral("Discard")};
    }
    if (field.endsWith(QStringLiteral("_store")))
    {
        return {QStringLiteral("Store"), QStringLiteral("Discard")};
    }
    return {};
}

/// Why this editor cannot run a Denoise node, or empty when it can. OIDN is an optional
/// native build feature; browser editors never have it.
QString GetDenoiseUnavailableMessage()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (graphics::renderer::IsDenoisingAvailable() == true)
    {
        return {};
    }
#endif
    return QStringLiteral(
        "This editor was set up without the optional OIDN denoiser, so the preview skips this node and "
        "shows unfiltered color. Games built with denoising still apply it. See \"Denoise ray output with "
        "OIDN\" in the render-graph authoring guide to add the denoiser.");
}

/// Choices for a Subgraph reference: every other draft graph for `asset`, and the
/// referenced graph's configurations for `configuration`. An authored value that is not a
/// current choice (a missing file or configuration) stays listed, so the inspector shows
/// it unchanged; the shared validator still owns legality, including cycles.
// File and field are distinct authored identities.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
QStringList GetNodeFieldChoices(const RenderGraphDocument& document,
                                const QString& file,
                                const QJsonObject& node,
                                const QString& field)
{
    if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Denoise") &&
        field == QStringLiteral("quality"))
    {
        return {QStringLiteral("Fast"), QStringLiteral("Balanced"), QStringLiteral("High")};
    }
    if (node.value(QStringLiteral("kind")).toString() != QStringLiteral("Subgraph"))
    {
        return {};
    }
    QStringList choices;
    if (field == QStringLiteral("asset"))
    {
        for (const QString& candidate : document.GetFiles())
        {
            QJsonObject graph;
            if (candidate != file && document.GetGraph(candidate, graph) == true)
            {
                choices.append(candidate);
            }
        }
    }
    else if (field == QStringLiteral("configuration"))
    {
        QJsonObject graph;
        if (document.GetGraph(node.value(QStringLiteral("asset")).toString(), graph) == true)
        {
            const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
            for (const QJsonValueConstRef configuration : configurations)
            {
                choices.append(configuration.toObject().value(QStringLiteral("id")).toString());
            }
        }
    }
    else
    {
        return {};
    }
    const QString current = node.value(field).toString();
    if (choices.contains(current) == false)
    {
        choices.prepend(current);
    }
    return choices;
}

struct SwitchChoices final
{
    QStringList Labels;
    int32 MinimumCount = MIN_SWITCH_INPUTS;
};

/// Both editing surfaces show the actual source and protect connected or selected ports from removal.
SwitchChoices DescribeSwitchInputs(const QJsonObject& node, const QJsonObject& configuration)
{
    SwitchChoices choices;
    const int32 count = GetSwitchInputCount(node);
    const QString prefix = node.value(QStringLiteral("id")).toString() + QLatin1Char('.');
    QHash<QString, QString> sources;
    const QJsonArray edges = configuration.value(QStringLiteral("edges")).toArray();
    for (const QJsonValueConstRef value : edges)
    {
        const QJsonObject edge = value.toObject();
        sources.insert(edge.value(QStringLiteral("to")).toString(), edge.value(QStringLiteral("from")).toString());
    }
    for (int32 number = 1; number <= count; ++number)
    {
        const QString input = GetSwitchInputName(number);
        const QString source = sources.value(prefix + input);
        if (source.isEmpty() == false || number == node.value(QStringLiteral("selected")).toInt())
        {
            choices.MinimumCount = qMax(choices.MinimumCount, number);
        }
        choices.Labels.append(
            QStringLiteral("%1 — %2").arg(input, source.isEmpty() == true ? QStringLiteral("unconnected") : source));
    }
    return choices;
}

/// Default authored record for a new node; the shared validator still owns legality.
QJsonObject MakeNode(const QString& kind, const QString& identity)
{
    if (IsPipelineNode(kind) == true)
    {
        return MakePipelineNode(kind, identity);
    }
    QJsonObject node{{QStringLiteral("id"), identity}, {QStringLiteral("kind"), kind}};
    if (kind == QStringLiteral("Camera"))
    {
        node.insert(QStringLiteral("active"), true);
        node.insert(QStringLiteral("role"), QStringLiteral("Offscreen"));
        node.insert(QStringLiteral("target_type"), QStringLiteral("ColorTexture"));
    }
    else if (kind == QStringLiteral("Switch"))
    {
        node.insert(QStringLiteral("input_count"), MIN_SWITCH_INPUTS);
        node.insert(QStringLiteral("selected"), 1);
    }
    else if (kind == QStringLiteral("Denoise"))
    {
        node.insert(QStringLiteral("quality"), QStringLiteral("Balanced"));
    }
    else if (kind == QStringLiteral("ToneMap"))
    {
        node.insert(QStringLiteral("exposure"), 1);
        node.insert(QStringLiteral("curve"), QStringLiteral("Reinhard"));
    }
    else if (kind == QStringLiteral("Antialias"))
    {
        node.insert(QStringLiteral("mode"), QStringLiteral("Fast"));
    }
    else if (kind == QStringLiteral("Accumulate"))
    {
        node.insert(QStringLiteral("samples"),
                    static_cast<int32>(content::render_graph_format::MAX_ACCUMULATION_SAMPLES));
    }
    else if (kind == QStringLiteral("Buffer"))
    {
        node.insert(QStringLiteral("bytes"), static_cast<int32>(content::render_graph_format::RAY_BUFFER_WORD_BYTES));
    }
    else if (kind == QStringLiteral("StructuredBuffer"))
    {
        constexpr int32 DEFAULT_STORAGE_STRIDE = 16;
        node.insert(QStringLiteral("stride"), DEFAULT_STORAGE_STRIDE);
        node.insert(QStringLiteral("count"), QStringLiteral("ColorTarget"));
    }
    else if (kind == QStringLiteral("Target"))
    {
        node.insert(QStringLiteral("type"), QStringLiteral("ColorTexture"));
        node.insert(QStringLiteral("format"), QStringLiteral("RGBA8Unorm"));
        node.insert(QStringLiteral("extent"), QJsonArray{DEFAULT_RENDER_WIDTH, DEFAULT_RENDER_HEIGHT});
        node.insert(QStringLiteral("samples"), 1);
        node.insert(QStringLiteral("imported"), false);
        node.insert(QStringLiteral("initialized"), false);
        node.insert(QStringLiteral("presentation"), false);
    }
    else if (kind == QStringLiteral("RenderSize"))
    {
        node.insert(QStringLiteral("extent"), QStringLiteral("OutputSize"));
        node.insert(QStringLiteral("scale"), QJsonArray{1, 1});
    }
    else if (kind == QStringLiteral("OutputSize"))
    {
        node.insert(QStringLiteral("extent"), QStringLiteral("Viewport"));
    }
    else if (kind == QStringLiteral("Subgraph"))
    {
        node.insert(QStringLiteral("asset"), QStringLiteral("rasterize.lurender.json"));
        node.insert(QStringLiteral("configuration"), QStringLiteral("ColorAndDepth"));
    }
    else if (kind == QStringLiteral("Export"))
    {
        node.insert(QStringLiteral("type"), QStringLiteral("ColorTexture"));
    }
    return node;
}

/// Build a node record for a catalog node template or an existing package graph reference.
QJsonObject MakeTemplateNode(const RenderGraphTemplate& entry, const QString& identity)
{
    if (entry.Kind == RenderGraphTemplateKind::Graph)
    {
        return {{QStringLiteral("id"), identity},
                {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                {QStringLiteral("asset"), entry.Identity},
                {QStringLiteral("configuration"), entry.DefaultConfiguration}};
    }
    return entry.Algorithm.isEmpty() == true ? MakeNode(entry.Identity, identity)
                                             : MakeUpscaleNode(entry.Algorithm, identity);
}

/// First free node identity for a template in a configuration record: the preset's algorithm or the
/// lowercase kind (subgraph for graph references), then the same with 2, 3, ... appended.
QString MakeNodeIdentity(const RenderGraphTemplate& entry, const QJsonObject& configuration)
{
    QStringList identities;
    const QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    for (const QJsonValueConstRef node : nodes)
    {
        identities.append(node.toObject().value(QStringLiteral("id")).toString());
    }
    const QString stem = entry.Kind == RenderGraphTemplateKind::Graph ? QStringLiteral("subgraph")
                         : entry.Algorithm.isEmpty() == false         ? entry.Algorithm
                                                                      : entry.Identity.toLower();
    QString identity = stem;
    for (qsizetype suffix = 2; identities.contains(identity) == true; ++suffix)
    {
        identity = stem + QString::number(suffix);
    }
    return identity;
}

bool IsNodeFieldControl(const QWidget& workspace, const QWidget& inspector, QWidget* controlOrNull)
{
    if (controlOrNull == nullptr)
    {
        return false;
    }
    if (inspector.isAncestorOf(controlOrNull) == true)
    {
        return true;
    }
    for (QWidget* ancestorOrNull = controlOrNull; ancestorOrNull != nullptr;
         ancestorOrNull = ancestorOrNull->parentWidget())
    {
        if (qobject_cast<RenderGraphPipelineEditor*>(ancestorOrNull) != nullptr)
        {
            // QWidget::isAncestorOf stops at a window boundary; the canvas dialog
            // is a separate window owned by this workspace.
            for (QWidget* ownerOrNull = ancestorOrNull; ownerOrNull != nullptr;
                 ownerOrNull = ownerOrNull->parentWidget())
            {
                if (ownerOrNull == &workspace)
                {
                    return true;
                }
            }
            return false;
        }
    }
    return false;
}

QString DescribeStatus(RenderGraphDocumentStatus status)
{
    switch (status)
    {
        case RenderGraphDocumentStatus::Ok:
            return {};
        case RenderGraphDocumentStatus::NotFound:
            return QStringLiteral("The source is not part of this render-graph package.");
        case RenderGraphDocumentStatus::Capacity:
            return DescribePackageCapacity();
        case RenderGraphDocumentStatus::Malformed:
            return QStringLiteral("The draft graph is not a JSON object; fix it in the Source tab first.");
        case RenderGraphDocumentStatus::InvalidEdit:
            return QStringLiteral("That edit does not apply to the current draft (unknown or duplicate identity).");
        case RenderGraphDocumentStatus::Conflict:
            return QStringLiteral("A saved source changed on disk since it was loaded. Nothing was written; "
                                  "reopen the graph to review the external change.");
        case RenderGraphDocumentStatus::Locked:
            return QStringLiteral("Another editor is saving this package. Nothing was written.");
        case RenderGraphDocumentStatus::WriteFailed:
            return QStringLiteral("A source could not be replaced; unsaved files remain marked as changed.");
    }
    return {};
}

QString DescribeLocation(const QJsonObject& location)
{
    QStringList parts;
    if (location.contains(QStringLiteral("source")) == true)
    {
        QString source = location.value(QStringLiteral("source")).toString();
        if (location.contains(QStringLiteral("line")) == true)
        {
            source += QLatin1Char(':') + QString::number(location.value(QStringLiteral("line")).toInt());
            if (location.contains(QStringLiteral("column")) == true)
            {
                source += QLatin1Char(':') + QString::number(location.value(QStringLiteral("column")).toInt());
            }
        }
        parts.append(source);
    }
    if (location.contains(QStringLiteral("generated")) == true)
    {
        parts.append(QStringLiteral("generated wrapper of program ") +
                     location.value(QStringLiteral("program")).toString());
    }
    if (location.contains(QStringLiteral("configuration")) == true)
    {
        parts.append(QLatin1Char('#') + location.value(QStringLiteral("configuration")).toString());
    }
    if (location.contains(QStringLiteral("node")) == true)
    {
        parts.append(QStringLiteral("node ") + location.value(QStringLiteral("node")).toString());
    }
    return parts.join(QLatin1Char(' '));
}

/// "1 error" or "2 errors, 1 warning": the Error List's rows for a failed job, so the count
/// matches what the list shows.
QString DescribeProblemCount(const RenderGraphJobResult& result)
{
    int32 errorCount = 0;
    int32 warningCount = 0;
    for (const ErrorListEntry& entry : MakeRenderGraphErrorEntries(result))
    {
        errorCount += entry.Severity == ErrorListSeverity::Error ? entry.SourceProvenance.Occurrences : 0;
        warningCount += entry.Severity == ErrorListSeverity::Warning ? entry.SourceProvenance.Occurrences : 0;
    }
    QString text = errorCount == 1 ? QStringLiteral("1 error") : QStringLiteral("%1 errors").arg(errorCount);
    if (warningCount > 0)
    {
        text += warningCount == 1 ? QStringLiteral(", 1 warning") : QStringLiteral(", %1 warnings").arg(warningCount);
    }
    return text;
}

QString DescribePackageOutsideProject()
{
    return QStringLiteral("The render graph's package lies outside the project folder, so it has no build tree there.");
}

QString DescribeSceneComputeConversion()
{
    return QStringLiteral("Make this ComputePipeline a scene compute pass that traces the World with native ray "
                          "queries: adds Scene and View inputs, automatic state and Match color target launch size "
                          "in one undoable edit. Save publishes the change.");
}
} // namespace

RendererWorkspace::RendererWorkspace(const ToolingPaths& tooling, QWidget* parentOrNull)
    : QWidget(parentOrNull), mTooling(tooling), mSourceDocument(mDocument),
      mPath(new PathLabel(QStringLiteral("No render graph is open."), this)), mContent(new QStackedWidget(this)),
      mEmptyMessage(new QLabel(this)), mCreateFirst(new QPushButton(QStringLiteral("Create Render Graph..."), this)),
      mConfiguration(new QComboBox(this)), mTree(new QTreeWidget(this)), mNavigation(new QWidget(this)),
      mStatusPanel(new QScrollArea(this)), mStatusRow(new QWidget(this)), mProblemChip(new QToolButton(this)),
      mSourcesToggle(new QPushButton(QStringLiteral("Outline"), this)), mViews(new QTabWidget(this)),
      mInspectorPanel(new QScrollArea(this)), mInspector(new QWidget(mInspectorPanel)), mFields(new QFormLayout),
      mLayoutX(new QSpinBox(mInspector)), mLayoutY(new QSpinBox(mInspector)), mNewKind(new QComboBox(mInspector)),
      mNodeCreationMessage(new QLabel(mInspector)), mEdges(new QTableWidget(mInspector)),
      mEdgeFrom(new QComboBox(mInspector)), mEdgeTo(new QComboBox(mInspector)), mGraphSummary(new QLabel(mInspector)),
      mNodeTools(new QWidget(mInspector)), mConnections(new QWidget(mInspector)),
      mConnectionsHeading(new QLabel(mConnections)), mSourceFile(new QComboBox(this)), mSource(new CodeEditor(this)),
      mSourceController(new CodeDocumentController(*mSource, this)),
      mSourceFormatting(new ShaderFormatting(*mSource, *mSourceController, mShaderFormatStyle, *this, nullptr, this)),
      mSourceInterface(new QPlainTextEdit(this)),
      mCustomize(new QAction(QStringLiteral("&Customize in Project"), this)), mStatus(new QLabel(this)),
      mCanvas(new RenderGraphCanvas(mDocument, this)),
      mQuickAdd(new RenderGraphQuickAdd(RenderGraphTemplateRegistry::GetBuiltIn(), this)),
      mPreviewPage(new QWidget(this)), mPreviewImage(new PreviewImage(mPreviewPage)),
      mPreviewStatus(new QLabel(mPreviewPage)),
      mPreviewButton(new QPushButton(QStringLiteral("&Preview Runtime"), mPreviewPage)),
      mWorldFeatures(new QTableWidget(mPreviewPage)), mWorldFeatureDetail(new QLabel(mPreviewPage)),
      mPreviewSources(new RenderGraphPreviewSources(*this, *this, mPreviewPage)),
      mSceneParticipation(new RenderGraphSceneParticipationView(mPreviewPage))
{
    setObjectName(QStringLiteral("rendererWorkspace"));
    // The rarely needed explicit copy of the engine default sits in the source tree's context
    // menu; editing the default does the same on Save. Neither is ever a prompt.
    mCustomize->setObjectName(QStringLiteral("renderGraphCustomize"));
    mCustomize->setToolTip(QStringLiteral("Copy the engine default renderer into graphs/Main/ in this project and "
                                          "edit it there. Editing the default does the same on Save."));
    // Like an editor's navigation bar: what is open and which configuration builds. The
    // commands that act on it are the shell's renderGraph.* menu and toolbar commands.
    mPath->setObjectName(QStringLiteral("renderGraphPath"));
    mPath->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    static_cast<PathLabel*>(mPath)->SetFolderBoundaryElision(true);
    mConfiguration->setObjectName(QStringLiteral("renderGraphConfiguration"));
    mConfiguration->setToolTip(QStringLiteral("Root configuration to validate and cook; choices are authored."));
    mConfiguration->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    // Two rows: what is open and which view shows it, then the configuration it builds and its commands.
    QVBoxLayout* navigation = new QVBoxLayout(mNavigation);
    navigation->setContentsMargins(0, 0, 0, 0);
    QHBoxLayout* header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    navigation->addLayout(header);
    QHBoxLayout* configurationRow = new QHBoxLayout;
    configurationRow->setContentsMargins(0, 0, 0, 0);
    navigation->addLayout(configurationRow);
    mSourcesToggle->setObjectName(QStringLiteral("renderGraphToggleSources"));
    mSourcesToggle->setCheckable(true);
    mSourcesToggle->setChecked(QSettings().value(SOURCES_VISIBLE_KEY, true).toBool());
    mSourcesToggle->setToolTip(
        QStringLiteral("Show or hide the graph outline: its files, configurations and nodes. The Source view hides it "
                       "to give the code room. View > Focus Viewport maximizes the graph."));
    header->addWidget(mSourcesToggle);
    // Which view of the graph is shown: a segmented control beside what is open, filled in once the views exist.
    QWidget* modes = new QWidget(this);
    modes->setObjectName(QStringLiteral("renderGraphModes"));
    QHBoxLayout* modesLayout = new QHBoxLayout(modes);
    modesLayout->setContentsMargins(0, 0, 0, 0);
    modesLayout->setSpacing(0);
    header->addWidget(modes);
    header->addWidget(mPath, 1);
    configurationRow->addWidget(new QLabel(QStringLiteral("Configuration"), this));
    configurationRow->addWidget(mConfiguration);
    // Recovery shares this row and appears only when there are unsaved edits or checkpoints to review.
    mRecovery = new RenderGraphRecovery(mDocument, this);
    configurationRow->addWidget(mRecovery, 1);
    QPushButton* editInterface = new QPushButton(QStringLiteral("Edit Inputs / Outputs..."), this);
    editInterface->setObjectName(QStringLiteral("renderGraphEditInterface"));
    configurationRow->addWidget(editInterface);
    connect(editInterface, &QPushButton::clicked, this, &RendererWorkspace::editConfigurationInterface);
    connect(this, &RendererWorkspace::CommandsChanged, editInterface, [this, editInterface]() {
        editInterface->setEnabled(CanCreateSubgraph());
    });
    QPushButton* createSubgraph = new QPushButton(QStringLiteral("Create Subgraph..."), this);
    createSubgraph->setObjectName(QStringLiteral("renderGraphCreateSubgraph"));
    configurationRow->addWidget(createSubgraph);
    connect(createSubgraph, &QPushButton::clicked, this, [this]() { static_cast<void>(PromptCreateSubgraph()); });
    connect(this, &RendererWorkspace::CommandsChanged, createSubgraph, [this, createSubgraph]() {
        createSubgraph->setEnabled(CanCreateSubgraph());
    });

    mTree->setObjectName(QStringLiteral("renderGraphTree"));
    ConfigureItemSelection(*mTree);
    mTree->setHeaderLabel(QStringLiteral("Outline"));
    mTree->setItemDelegate(new PathItemDelegate(mTree));
    mTree->setContextMenuPolicy(Qt::CustomContextMenu);

    // Inspector: fields of the selected node, its layout position, node creation and the
    // configuration's connections. The shell hosts it in the narrow Properties tool window,
    // so every row stays readable at a tool window's default width.
    mInspectorPanel->setObjectName(QStringLiteral("renderGraphProperties"));
    mInspectorPanel->setWidgetResizable(true);
    mInspectorPanel->setFrameShape(QFrame::NoFrame);
    mInspectorPanel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    QVBoxLayout* inspectorLayout = new QVBoxLayout(mInspector);
    mFields->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mFields->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    mFields->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    mFields->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    mFields->setContentsMargins(0, 0, 0, 0);
    mFields->setHorizontalSpacing(design::SPACING_MEDIUM);
    mFields->setVerticalSpacing(design::SPACING_SMALL);
    inspectorLayout->setContentsMargins(design::SPACING_MEDIUM,
                                        design::SPACING_MEDIUM,
                                        design::SPACING_MEDIUM,
                                        design::SPACING_MEDIUM);
    inspectorLayout->setSpacing(design::SPACING_SMALL);
    inspectorLayout->addLayout(mFields);
    mLayoutX->setObjectName(QStringLiteral("renderGraphLayoutX"));
    mLayoutY->setObjectName(QStringLiteral("renderGraphLayoutY"));
    mLayoutX->setRange(-MAX_COORDINATE, MAX_COORDINATE);
    mLayoutY->setRange(-MAX_COORDINATE, MAX_COORDINATE);
    // With nothing selected the panel describes the graph; node tools and its connections appear with a selection.
    mGraphSummary->setObjectName(QStringLiteral("renderGraphSummary"));
    mGraphSummary->setTextFormat(Qt::PlainText);
    mGraphSummary->setWordWrap(true);
    mGraphSummary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mGraphSummary->setForegroundRole(QPalette::PlaceholderText);
    QWidget* summarySeparator = &MakeGraphPropertiesSeparator(*mInspector);
    summarySeparator->setObjectName(QStringLiteral("renderGraphSummarySeparator"));
    inspectorLayout->addWidget(summarySeparator);
    inspectorLayout->addWidget(mGraphSummary);
    mNodeTools->setObjectName(QStringLiteral("renderGraphNodeTools"));
    QVBoxLayout* nodeToolsLayout = new QVBoxLayout(mNodeTools);
    nodeToolsLayout->setContentsMargins(0, 0, 0, 0);
    QHBoxLayout* layoutRow = new QHBoxLayout;
    layoutRow->addWidget(mLayoutX);
    layoutRow->addWidget(mLayoutY);
    QFormLayout* positionForm = new QFormLayout;
    positionForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    QLabel* positionLabel = new QLabel(QStringLiteral("Layout x/y"), mNodeTools);
    positionLabel->setObjectName(QStringLiteral("renderGraphLayoutLabel"));
    positionLabel->setToolTip(QStringLiteral("Canvas position; presentation only, never part of the build."));
    positionForm->addRow(positionLabel, layoutRow);
    nodeToolsLayout->addLayout(positionForm);
    QPushButton* remove = new QPushButton(QStringLiteral("Remove Node"), mNodeTools);
    remove->setObjectName(QStringLiteral("renderGraphRemoveNode"));
    nodeToolsLayout->addWidget(remove, 0, Qt::AlignLeft);
    inspectorLayout->addWidget(mNodeTools);
    mNewKind->setObjectName(QStringLiteral("renderGraphNewKind"));
    mNewKind->setMinimumContentsLength(1);
    mNewKind->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    for (const RenderGraphTemplate& entry :
         RenderGraphTemplateRegistry::GetBuiltIn().GetTemplates(RenderGraphTemplateKind::Node))
    {
        // Item data distinguishes Upscale presets, which carry their algorithm, from plain node kinds.
        if (entry.Algorithm.isEmpty() == true)
        {
            mNewKind->addItem(entry.Label);
        }
        else
        {
            mNewKind->addItem(entry.Label, entry.Algorithm);
        }
        // Graphs stay portable to OIDN builds, so Denoise remains authorable; this build says why it cannot
        // preview it.
        if (entry.Requirements.contains(QStringLiteral("denoiser")) == true)
        {
            mNewKind->setItemData(mNewKind->count() - 1, GetDenoiseUnavailableMessage(), Qt::ToolTipRole);
        }
    }
    mNewKind->setAccessibleName(QStringLiteral("New node type"));
    QPushButton* add = new QPushButton(QStringLiteral("Add Node"), mInspector);
    add->setObjectName(QStringLiteral("renderGraphAddNode"));
    QHBoxLayout* addRow = new QHBoxLayout;
    addRow->setContentsMargins(0, design::SPACING_EXTRA_SMALL, 0, 0);
    addRow->setSpacing(design::SPACING_SMALL);
    addRow->addWidget(mNewKind, 1);
    addRow->addWidget(add);
    inspectorLayout->addLayout(addRow);
    mNodeCreationMessage->setObjectName(QStringLiteral("renderGraphNodeCreationMessage"));
    mNodeCreationMessage->setTextFormat(Qt::PlainText);
    mNodeCreationMessage->setWordWrap(true);
    mNodeCreationMessage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mNodeCreationMessage->hide();
    inspectorLayout->addWidget(mNodeCreationMessage);
    add->setToolTip(QStringLiteral("Add this type to the configuration shown on the canvas, with a unique ID."));
    // Connections of the selected nodes, with pickers that offer only real ports: no endpoint is typed by hand.
    mConnections->setObjectName(QStringLiteral("renderGraphConnections"));
    QVBoxLayout* connectionsLayout = new QVBoxLayout(mConnections);
    connectionsLayout->setContentsMargins(0, 0, 0, 0);
    mConnectionsHeading->setObjectName(QStringLiteral("renderGraphConnectionsHeading"));
    mConnectionsHeading->setTextFormat(Qt::PlainText);
    mConnectionsHeading->setWordWrap(true);
    mConnectionsHeading->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    connectionsLayout->addWidget(mConnectionsHeading);
    mEdges->setParent(mConnections);
    mEdges->setObjectName(QStringLiteral("renderGraphEdges"));
    ConfigureItemSelection(*mEdges);
    mEdges->setColumnCount(2);
    mEdges->setHorizontalHeaderLabels({QStringLiteral("From"), QStringLiteral("To")});
    mEdges->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    mEdges->verticalHeader()->hide();
    mEdges->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mEdges->setSelectionBehavior(QAbstractItemView::SelectRows);
    mEdges->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    connectionsLayout->addWidget(mEdges, 1);
    QFormLayout* pickers = new QFormLayout;
    pickers->setRowWrapPolicy(QFormLayout::WrapLongRows);
    pickers->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    for (QComboBox* picker : {mEdgeFrom, mEdgeTo})
    {
        picker->setParent(mConnections);
        picker->setEditable(false);
        picker->setMinimumContentsLength(1);
        picker->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    }
    mEdgeFrom->setObjectName(QStringLiteral("renderGraphConnectFrom"));
    mEdgeTo->setObjectName(QStringLiteral("renderGraphConnectTo"));
    mEdgeFrom->setAccessibleName(QStringLiteral("Connect from output"));
    mEdgeTo->setAccessibleName(QStringLiteral("Connect to input"));
    mEdgeFrom->setToolTip(QStringLiteral("An output in this configuration; the selected nodes' outputs come first."));
    mEdgeTo->setToolTip(QStringLiteral("An input in this configuration; the selected nodes' inputs come first. "
                                       "Connecting to a connected input replaces its source."));
    pickers->addRow(QStringLiteral("From"), mEdgeFrom);
    pickers->addRow(QStringLiteral("To"), mEdgeTo);
    connectionsLayout->addLayout(pickers);
    QPushButton* connectButton = new QPushButton(QStringLiteral("Connect"), mConnections);
    connectButton->setObjectName(QStringLiteral("renderGraphConnect"));
    // A short label keeps both buttons within the narrowest docked Properties width.
    QPushButton* disconnectButton = new QPushButton(QStringLiteral("Disconnect"), mConnections);
    disconnectButton->setObjectName(QStringLiteral("renderGraphDisconnect"));
    disconnectButton->setToolTip(QStringLiteral("Remove the connection selected in the list above."));
    QHBoxLayout* edgeButtons = new QHBoxLayout;
    edgeButtons->addWidget(connectButton);
    edgeButtons->addWidget(disconnectButton);
    edgeButtons->addStretch();
    connectionsLayout->addLayout(edgeButtons);
    inspectorLayout->addWidget(mConnections, 1);
    inspectorLayout->addStretch();
    mInspectorPanel->setWidget(mInspector);
    // Hidden until the shell takes it; a standalone workspace has no Properties window.
    mInspectorPanel->hide();

    // Source: graph, build-manifest/schema and shader text share the same draft/undo/save.
    QWidget* sourcePage = new QWidget(this);
    QVBoxLayout* sourceLayout = new QVBoxLayout(sourcePage);
    // Compact: the code gets the height; every row above it is a single line.
    sourceLayout->setContentsMargins(0, SOURCE_PAGE_MARGIN, 0, 0);
    sourceLayout->setSpacing(SOURCE_PAGE_SPACING);
    mSourceFile->setObjectName(QStringLiteral("renderGraphSourceFile"));
    mSourceFile->setItemDelegate(new PathItemDelegate(mSourceFile));
    mSource->setObjectName(QStringLiteral("renderGraphSource"));
    mSource->setAccessibleName(QStringLiteral("Shader and render graph source"));
    mSourceFocusToggle = new QPushButton(QStringLiteral("Focus Source"), sourcePage);
    mSourceFocusToggle->setObjectName(QStringLiteral("renderGraphFocusSource"));
    mSourceFocusToggle->setToolTip(QStringLiteral("Hide surrounding panels; Shift+Alt+Return restores the layout."));
    connect(mSourceFocusToggle, &QPushButton::clicked, this, &RendererWorkspace::FocusViewRequested);
    mSourceInterfaceToggle = new QPushButton(QStringLiteral("Shader API"), sourcePage);
    mSourceInterfaceToggle->setObjectName(QStringLiteral("renderGraphShaderApiToggle"));
    mSourceInterfaceToggle->setCheckable(true);
    mSourceInterfaceToggle->setChecked(
        QSettings().value(QStringLiteral("renderGraph/shaderApiVisible"), false).toBool());
    mGraphSourceHeader = new QWidget(sourcePage);
    QHBoxLayout* sourceRow = new QHBoxLayout(mGraphSourceHeader);
    sourceRow->setContentsMargins(0, 0, 0, 0);
    mReturnToGraph = new QPushButton(QStringLiteral("Return to Graph"), mGraphSourceHeader);
    mReturnToGraph->setObjectName(QStringLiteral("renderGraphReturnFromCode"));
    mReturnToGraph->hide();
    connect(mReturnToGraph, &QPushButton::clicked, this, &RendererWorkspace::returnToGraph);
    sourceRow->addWidget(mReturnToGraph);
    sourceRow->addWidget(mSourceFile, 1);
    sourceRow->addWidget(mSourceInterfaceToggle);
    sourceRow->addWidget(mSourceFocusToggle);
    sourceLayout->addWidget(mGraphSourceHeader);
    QPushButton* openCodeEditor = new QPushButton(QStringLiteral("Open in Code Editor"), sourcePage);
    QPushButton* chooseCodeEditor = new QPushButton(QStringLiteral("Choose Code Editor..."), sourcePage);
    QPushButton* reloadSources = new QPushButton(QStringLiteral("Reload Sources"), sourcePage);
    openCodeEditor->setObjectName(QStringLiteral("renderGraphOpenCodeEditor"));
    chooseCodeEditor->setObjectName(QStringLiteral("renderGraphChooseCodeEditor"));
    reloadSources->setObjectName(QStringLiteral("renderGraphReloadSources"));
    QToolButton* sourceActions = new QToolButton(sourcePage);
    sourceActions->setText(QStringLiteral("Source"));
    sourceActions->setToolButtonStyle(Qt::ToolButtonTextOnly);
    sourceActions->setObjectName(QStringLiteral("renderGraphSourceActions"));
    sourceActions->setPopupMode(QToolButton::InstantPopup);
    QMenu* sourceMenu = new QMenu(sourceActions);
    QAction* codeViewport = sourceMenu->addAction(QStringLiteral("Code and Viewport"));
    connect(codeViewport, &QAction::triggered, this, &RendererWorkspace::CodeViewportRequested);
    sourceMenu->addSeparator();
    QAction* newSharedSource = sourceMenu->addAction(QStringLiteral("New shared shader file…"));
    newSharedSource->setObjectName(QStringLiteral("renderGraphNewSharedShaderFromSource"));
    connect(newSharedSource, &QAction::triggered, this, [this]() {
        openNewSharedShaderSource(*this, GetSourceFile());
    });
    QAction* moveSource = sourceMenu->addAction(QStringLiteral("Rename or Move File…"));
    moveSource->setObjectName(QStringLiteral("renderGraphMoveShaderFromSource"));
    moveSource->setToolTip(QStringLiteral("Rename this shader file or move it to a package folder."));
    connect(moveSource, &QAction::triggered, this, [this]() {
        const QString file = GetSourceFile();
        if (IsRenderGraphShaderSource(file) == false)
        {
            mSourceStatus->setText(QStringLiteral("Open a shader file (.lusl, .luslh or .slang) to rename or move it. "
                                                  "Manifests and graphs keep their paths."));
            return;
        }
        static_cast<void>(openMoveShaderSource(*this, file));
    });
    QAction* insertSharedInclude = sourceMenu->addAction(QStringLiteral("Insert Shared Include…"));
    insertSharedInclude->setObjectName(QStringLiteral("renderGraphInsertSharedInclude"));
    connect(insertSharedInclude, &QAction::triggered, this, [this]() {
        const QString message = insertSharedShaderInclude(*this, GetSourceFile());
        if (message.isEmpty() == false)
        {
            mSourceStatus->setText(message);
        }
    });
    for (QPushButton* button : {openCodeEditor, chooseCodeEditor, reloadSources})
    {
        button->hide();
        QAction* action = sourceMenu->addAction(button->text());
        connect(action, &QAction::triggered, button, &QPushButton::click);
#if defined(Q_OS_WASM)
        action->setEnabled(button == reloadSources);
#endif
    }
    sourceActions->setMenu(sourceMenu);
    sourceRow->addWidget(sourceActions);
    mSourceStatus = new QLabel(sourcePage);
    mSourceStatus->setObjectName(QStringLiteral("renderGraphSourceStatus"));
    mSourceStatus->setTextFormat(Qt::PlainText);
    // Status changes must not resize the editor: the line keeps to the status row's height, breaking at a word,
    // and the tooltip retains the full message.
    mSourceStatus->setWordWrap(true);
    mSourceStatus->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    mSourceStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mSourceStatus->setFixedHeight(mSourceStatus->fontMetrics().lineSpacing() * STATUS_VISIBLE_LINES);
#if defined(Q_OS_WASM)
    openCodeEditor->setEnabled(false);
    chooseCodeEditor->setEnabled(false);
    openCodeEditor->setToolTip(QStringLiteral("External code editors are available in the native Ludus editor."));
#endif
    mSourceAssistance = new RenderGraphShaderAssistance(mDocument, *mSource, *mSourceController, mTooling, sourcePage);
    // A rename across package files refreshes every view and restores the edited file's caret, as Undo does.
    connect(mSourceAssistance, &RenderGraphShaderAssistance::WorkspaceEditApplied, this, [this]() {
        restoreSourceHistory(true);
    });
    connect(mSource, &CodeEditor::AnalysisDiagnosticsChanged, this, &RendererWorkspace::AnalysisDiagnosticsChanged);
    sourceLayout->addWidget(mSourceAssistance);
    QWidget* interfacePage = CreateShaderInterfaceView(mSourceInterface, sourcePage);
    mPassBindings = new RenderGraphPassBindings(interfacePage);
    static_cast<QVBoxLayout*>(interfacePage->layout())->insertWidget(1, mPassBindings);
    mAddShaderBufferAccess = new QPushButton(QStringLiteral("Add Resource Access…"), interfacePage);
    mAddShaderBufferAccess->setObjectName(QStringLiteral("renderGraphAddShaderBufferAccess"));
    mAddShaderBufferAccess->setToolTip(
        QStringLiteral("Add the named resource interface to an existing scene callback."));
    static_cast<QVBoxLayout*>(interfacePage->layout())->insertWidget(1, mAddShaderBufferAccess);
    connect(mAddShaderBufferAccess, &QPushButton::clicked, this, &RendererWorkspace::addShaderBufferAccess);
    connect(mSourceAssistance,
            &RenderGraphShaderAssistance::ResourceApiChanged,
            this,
            &RendererWorkspace::updateSourceInterfaceContents);
    mSourceSplit = new QSplitter(Qt::Horizontal, sourcePage);
    mSourceSplit->setObjectName(QStringLiteral("renderGraphSourceSplitter"));
    mSourceSplit->addWidget(new CodeEditorPanel(mSource, mSourceController, mSourceSplit));
    mSourceSplit->addWidget(interfacePage);
    mSourceSplit->setCollapsible(0, false);
    mSourceSplit->setStretchFactor(0, 2);
    mSourceSplit->setStretchFactor(1, 1);
    static_cast<void>(
        mSourceSplit->restoreState(QSettings().value(QStringLiteral("renderGraph/sourceSplit")).toByteArray()));
    sourceLayout->addWidget(mSourceSplit, 1);
    connect(mSourceSplit, &QSplitter::splitterMoved, this, &RendererWorkspace::rememberSourceSplitter);
    connect(mSourceInterfaceToggle, &QPushButton::toggled, this, [this](bool isVisible) {
        QSettings().setValue(QStringLiteral("renderGraph/shaderApiVisible"), isVisible);
        updateSourceInterfaceVisibility();
    });

    QSettings settings;
    mBuildSettings.WorkerSocket =
        settings.value(WORKER_SOCKET_KEY, qEnvironmentVariable("LUDUS_SHADER_WORKER_SOCKET")).toString();

    // Preview: the cooked runtime generation on the World viewport device (RG3b). The shell
    // hosts it in the Render Preview tool window.
    mPreviewPage->setObjectName(QStringLiteral("renderGraphPreviewPanel"));
    QVBoxLayout* previewLayout = new QVBoxLayout(mPreviewPage);
    mPreviewButton->setObjectName(QStringLiteral("renderGraphPreview"));
    mPreviewButton->setToolTip(QStringLiteral("Stage the last cooked .lurgrt beside the drawing generation; it is "
                                              "shown only after it activates and renders the World extraction."));
    mPreviewStatus->setObjectName(QStringLiteral("renderGraphPreviewStatus"));
    mPreviewStatus->setWordWrap(true);
    previewLayout->addWidget(mPreviewButton, 0, Qt::AlignLeft);
    previewLayout->addWidget(mPreviewStatus);
    previewLayout->addWidget(mPreviewImage, 1);
    // World features: what the drawing graph renders of the World, and for each missing feature the engine scene
    // function and callback that draw it (graphics::renderer::DescribeWorldFeature owns every cell's text).
    QLabel* worldFeaturesHeading = new QLabel(QStringLiteral("World features"), mPreviewPage);
    worldFeaturesHeading->setObjectName(QStringLiteral("renderGraphWorldFeaturesHeading"));
    worldFeaturesHeading->setBuddy(mWorldFeatures);
    mWorldFeatures->setObjectName(QStringLiteral("renderGraphWorldFeatures"));
    mWorldFeatures->setAccessibleName(QStringLiteral("World features"));
    mWorldFeatures->setColumnCount(WORLD_FEATURE_COLUMN_COUNT);
    mWorldFeatures->setHorizontalHeaderLabels({QStringLiteral("Feature"),
                                               QStringLiteral("Support"),
                                               QStringLiteral("Scene function"),
                                               QStringLiteral("Where to call it")});
    mWorldFeatures->setRowCount(static_cast<int>(renderer::WORLD_FEATURE_COUNT));
    mWorldFeatures->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mWorldFeatures->setSelectionBehavior(QAbstractItemView::SelectRows);
    mWorldFeatures->setSelectionMode(QAbstractItemView::SingleSelection);
    // Read-only rows: arrow keys move between them, and Tab leaves the table instead of walking its cells (WCAG 2.1.2).
    mWorldFeatures->setTabKeyNavigation(false);
    // A compact two-column list that fits the dock: feature and support, one line each. The scene function and where
    // to call it are long sentences, so they stay in the table's model (and tooltips) but show below the list for the
    // current row, wrapped to the dock, instead of as squeezed columns.
    mWorldFeatures->setWordWrap(false);
    mWorldFeatures->setTextElideMode(Qt::ElideRight);
    mWorldFeatures->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mWorldFeatures->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mWorldFeatures->setShowGrid(false);
    mWorldFeatures->setColumnHidden(WORLD_FEATURE_FUNCTION_COLUMN, true);
    mWorldFeatures->setColumnHidden(WORLD_FEATURE_CALLBACK_COLUMN, true);
    mWorldFeatures->verticalHeader()->hide();
    mWorldFeatures->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    mWorldFeatures->verticalHeader()->setDefaultSectionSize(mWorldFeatures->fontMetrics().height() +
                                                            design::SPACING_SMALL);
    mWorldFeatures->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    mWorldFeatures->horizontalHeader()->setSectionResizeMode(static_cast<int>(WORLD_FEATURE_SUPPORT_COLUMN),
                                                             QHeaderView::ResizeToContents);
    mWorldFeatures->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    mWorldFeatures->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mWorldFeatureDetail->setObjectName(QStringLiteral("renderGraphWorldFeatureDetail"));
    mWorldFeatureDetail->setTextFormat(Qt::PlainText);
    mWorldFeatureDetail->setWordWrap(true);
    mWorldFeatureDetail->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mWorldFeatureDetail->setProperty("visualRole", QStringLiteral("secondary"));
    mWorldFeatureDetail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    connect(mWorldFeatures, &QTableWidget::currentCellChanged, this, &RendererWorkspace::refreshWorldFeatureDetail);
    previewLayout->addWidget(worldFeaturesHeading);
    previewLayout->addWidget(mWorldFeatures);
    previewLayout->addWidget(mWorldFeatureDetail);
    previewLayout->addWidget(mSceneParticipation);
    setupSceneParticipation();
    // Shader sources (code editor M7): the programs the presented preview runs, linked to their sources.
    previewLayout->addWidget(mPreviewSources);
    previewLayout->addStretch();
    mPreviewSourcesRefresh.setSingleShot(true);
    mPreviewSourcesRefresh.setInterval(0);
    connect(&mPreviewSourcesRefresh, &QTimer::timeout, mPreviewSources, &RenderGraphPreviewSources::Refresh);
    connect(this, &RendererWorkspace::DocumentChanged, this, &RendererWorkspace::schedulePreviewSourcesRefresh);
    refreshWorldFeatures();
    mPreviewPage->hide();

    // Canvas, Source and Plan are views of the one document, switched below the view like a
    // designer's Design and Source tabs.
    mViews->setObjectName(QStringLiteral("renderGraphViews"));
    mViews->setTabPosition(QTabWidget::South);
    mViews->setDocumentMode(true);
    mViews->insertTab(CANVAS_VIEW, mCanvas, QStringLiteral("Canvas"));
    mViews->insertTab(SOURCE_VIEW, sourcePage, QStringLiteral("Source"));
    mViews->insertTab(PLAN_VIEW, mCanvas->GetExecutionPlan().GetPage(), QStringLiteral("Plan"));
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // Textures: any target or attachment of the previewed generation (native GPU builds).
    mTextureViewerOrNull = new TextureViewer(this);
    mViews->insertTab(TEXTURES_VIEW, mTextureViewerOrNull, QStringLiteral("Textures"));
#endif
    createScriptPreview();
    setupScripts();
    mViews->addTab(mScriptPanelOrNull, QStringLiteral("Scripts"));
    setupLogic();
    // The views are chosen from the header's segmented control, not from a tab bar under the document.
    if (QTabBar* tabBarOrNull = mViews->findChild<QTabBar*>(QString(), Qt::FindDirectChildrenOnly))
    {
        tabBarOrNull->hide();
    }
    QButtonGroup* modeGroup = new QButtonGroup(modes);
    modeGroup->setExclusive(true);
    for (int index = 0; index < mViews->count(); ++index)
    {
        QPushButton* mode = new QPushButton(mViews->tabText(index), modes);
        mode->setObjectName(QStringLiteral("renderGraphMode%1").arg(mViews->tabText(index)));
        mode->setCheckable(true);
        mode->setChecked(index == mViews->currentIndex());
        mode->setProperty("visualRole", QStringLiteral("segment"));
        const bool isFirst = index == 0;
        const bool isLast = index == mViews->count() - 1;
        mode->setProperty("segmentPosition",
                          isFirst == true && isLast == true ? QStringLiteral("only")
                          : isFirst == true                 ? QStringLiteral("first")
                          : isLast == true                  ? QStringLiteral("last")
                                                            : QStringLiteral("middle"));
        mode->setToolTip(QStringLiteral("Show the %1 view").arg(mViews->tabText(index)));
        mode->setAccessibleDescription(QStringLiteral("View of the render graph"));
        modesLayout->addWidget(mode);
        modeGroup->addButton(mode, index);
    }
    // A native accessibility toggle changes the checked button without emitting clicked.
    connect(modeGroup, &QButtonGroup::idToggled, this, [this](int32 index, bool isChecked) {
        if (isChecked == true)
        {
            mViews->setCurrentIndex(index);
        }
    });
    // The shared Code workspace replaces the Source toggle with an ordinary action.
    connect(modeGroup, &QButtonGroup::idClicked, this, [this](int32 index) {
        if (index == SOURCE_VIEW && mShaderCodeArea.isNull() == false)
        {
            static_cast<void>(ShowSourceView());
        }
    });
    connect(mViews, &QTabWidget::currentChanged, modeGroup, [modeGroup](int index) {
        QAbstractButton* buttonOrNull = modeGroup->button(index);
        if (buttonOrNull != nullptr)
        {
            buttonOrNull->setChecked(true);
        }
    });

    // The Source view is for code: graph-structure commands step aside there and return with the other views.
    connect(mViews, &QTabWidget::currentChanged, this, [this](int index) {
        for (const QString& name :
             {QStringLiteral("renderGraphEditInterface"), QStringLiteral("renderGraphCreateSubgraph")})
        {
            QPushButton* buttonOrNull = findChild<QPushButton*>(name);
            if (buttonOrNull != nullptr)
            {
                buttonOrNull->setVisible(index != SOURCE_VIEW);
            }
        }
    });

    mStatus->setObjectName(QStringLiteral("renderGraphStatus"));
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mStatus->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    mStatus->setWordWrap(true);
    mStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    // Compiler messages may contain the entire multiline report. Keep it readable
    // without letting its height displace the graph/source editing area.
    mStatusPanel->setObjectName(QStringLiteral("renderGraphStatusPanel"));
    mStatusPanel->setFrameShape(QFrame::NoFrame);
    mStatusPanel->setWidgetResizable(true);
    mStatusPanel->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mStatusPanel->setFixedHeight(mStatus->fontMetrics().lineSpacing() * STATUS_VISIBLE_LINES + STATUS_PADDING_PIXELS);
    mStatusPanel->setWidget(mStatus);
    // A preview failure the Error List already shows is said once: here it is a compact link to that row.
    mProblemChip->setObjectName(QStringLiteral("renderGraphProblemChip"));
    mProblemChip->setIcon(GetEditorIcon(EditorIcon::Error));
    mProblemChip->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mProblemChip->setAutoRaise(true);
    mProblemChip->setText(QStringLiteral("Preview error · Show in Error List"));
    mProblemChip->setAccessibleName(QStringLiteral("Show the preview error in the Error List"));
    mProblemChip->hide();
    connect(mProblemChip, &QToolButton::clicked, this, &RendererWorkspace::RequestErrorList);
    mStatusRow->setObjectName(QStringLiteral("renderGraphStatusRow"));
    QHBoxLayout* statusRowLayout = new QHBoxLayout(mStatusRow);
    statusRowLayout->setContentsMargins(0, 0, 0, 0);
    statusRowLayout->addWidget(mProblemChip);
    // On the Source view the source's own state (draft, save and build, then shader assistance) leads the one
    // status row under the code, beside the graph status, instead of taking lines of its own; it changes often
    // and never moves the editor.
    statusRowLayout->addWidget(mSourceStatus, SOURCE_STATUS_SHARE, Qt::AlignTop);
    statusRowLayout->addWidget(mSourceAssistance->GetStatusLabel(), SOURCE_STATUS_SHARE, Qt::AlignTop);
    statusRowLayout->addWidget(mStatusPanel, GRAPH_STATUS_SHARE);
    connect(mSourceAssistance, &RenderGraphShaderAssistance::StatusTextChanged, this, [this]() {
        updateChromeVisibility();
    });
    QSplitter* horizontal = new QSplitter(Qt::Horizontal, this);
    horizontal->setObjectName(QStringLiteral("renderGraphSplitter"));
    horizontal->addWidget(mTree);
    horizontal->addWidget(mViews);
    mTree->setMinimumWidth(MINIMUM_SOURCE_TREE_WIDTH);
    mCanvas->setMinimumWidth(MINIMUM_CANVAS_WIDTH);
    horizontal->setCollapsible(VIEWS_COLUMN, false);
    // The views get most of the width, now and as the document grows; the tree keeps a
    // readable share for nested node names.
    horizontal->setStretchFactor(SOURCE_TREE_COLUMN, SOURCE_TREE_SHARE);
    horizontal->setStretchFactor(VIEWS_COLUMN, VIEWS_SHARE);
    horizontal->setSizes({SOURCE_TREE_SHARE, VIEWS_SHARE});
    static_cast<void>(horizontal->restoreState(QSettings().value(SPLITTER_STATE_KEY).toByteArray()));
    mTree->setVisible(mSourcesToggle->isChecked());
    connect(mSourcesToggle, &QPushButton::toggled, this, [this, horizontal](bool isVisible) {
        if (isVisible == false)
        {
            QSettings().setValue(SPLITTER_STATE_KEY, horizontal->saveState());
        }
        // Choosing in the Source view is the user's own answer, so leaving it changes nothing.
        mIsOutlineRestoredAfterSource = false;
        updateChromeVisibility();
        if (isVisible == true)
        {
            static_cast<void>(horizontal->restoreState(QSettings().value(SPLITTER_STATE_KEY).toByteArray()));
            if (horizontal->sizes().value(SOURCE_TREE_COLUMN) == 0)
            {
                horizontal->setSizes({MINIMUM_SOURCE_TREE_WIDTH, horizontal->width() - MINIMUM_SOURCE_TREE_WIDTH});
            }
        }
        QSettings().setValue(SOURCES_VISIBLE_KEY, isVisible);
    });
    connect(horizontal, &QSplitter::splitterMoved, this, [this, horizontal]() {
        const bool isVisible = horizontal->sizes().value(SOURCE_TREE_COLUMN) > 0;
        const QSignalBlocker blocker(mSourcesToggle);
        mSourcesToggle->setChecked(isVisible);
        QSettings().setValue(SOURCES_VISIBLE_KEY, isVisible);
        if (isVisible == true)
        {
            QSettings().setValue(SPLITTER_STATE_KEY, horizontal->saveState());
        }
    });
    // The Source view is for reading code: the outline steps aside there and returns with the next view.
    connect(mViews, &QTabWidget::currentChanged, this, [this](int index) {
        if (index == SOURCE_VIEW)
        {
            if (mSourcesToggle->isChecked() == true && mTree->isVisibleTo(this) == true)
            {
                mIsOutlineRestoredAfterSource = true;
                const QSignalBlocker blocker(mSourcesToggle);
                mSourcesToggle->setChecked(false);
                mTree->setVisible(false);
            }
        }
        else if (mIsOutlineRestoredAfterSource == true)
        {
            mIsOutlineRestoredAfterSource = false;
            const QSignalBlocker blocker(mSourcesToggle);
            mSourcesToggle->setChecked(true);
            mTree->setVisible(mIsChromeVisible);
        }
    });
    QWidget* emptyPage = new QWidget(this);
    QVBoxLayout* emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->addStretch();
    mEmptyMessage->setObjectName(QStringLiteral("renderGraphEmptyMessage"));
    mEmptyMessage->setAlignment(Qt::AlignCenter);
    mEmptyMessage->setWordWrap(true);
    emptyLayout->addWidget(mEmptyMessage);
    mCreateFirst->setObjectName(QStringLiteral("renderGraphCreateFirst"));
    mCreateFirst->setProperty("visualRole", QStringLiteral("primary"));
    emptyLayout->addWidget(mCreateFirst, 0, Qt::AlignHCenter);
    emptyLayout->addStretch();
    mContent->addWidget(emptyPage);
    mContent->addWidget(horizontal);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addWidget(mNavigation);
    connect(mRecovery, &RenderGraphRecovery::Restored, this, [this]() {
        documentEdited(RenderGraphDocumentStatus::Ok);
    });
    connect(this, &RendererWorkspace::DocumentChanged, mRecovery, &RenderGraphRecovery::Update);
    connect(this, &RendererWorkspace::CommandsChanged, mRecovery, [this]() {
        mRecovery->SetCanRestore(IsJobActive() == false);
    });
    layout->addWidget(mContent, 1);
    layout->addWidget(mStatusRow);

    connect(mCreateFirst, &QPushButton::clicked, this, [this]() { static_cast<void>(PromptNewGraph()); });
    connect(mConfiguration, &QComboBox::currentTextChanged, this, [this]() {
        scheduleLiveBuild();
        Q_EMIT DocumentChanged();
    });
    connect(mCustomize, &QAction::triggered, this, [this]() { static_cast<void>(CustomizeBuiltIn()); });
    connect(mTree, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        QTreeWidgetItem* itemOrNull = mTree->itemAt(position);
        bool isConfigurationContext = false;
        if (itemOrNull != nullptr)
        {
            isConfigurationContext = itemOrNull->data(0, CONFIGURATION_ROLE).toString().isEmpty() == false &&
                                     itemOrNull->data(0, NODE_ROLE).toString().isEmpty() == true;
            mTree->setCurrentItem(itemOrNull,
                                  0,
                                  itemOrNull->isSelected() == true ? QItemSelectionModel::NoUpdate
                                                                   : QItemSelectionModel::ClearAndSelect);
        }
        else
        {
            mSelectedNode.clear();
            mSelectedNodes.clear();
        }
        showNodeContextMenu(mTree->viewport()->mapToGlobal(position),
                            mSelectedNodes.isEmpty() == false,
                            isConfigurationContext);
    });
    connect(&mCreation, &RenderGraphCreation::Finished, this, [this]() {
        updateActions();
        Q_EMIT JobFinished();
    });
    connect(&mCreation, &RenderGraphCreation::Created, this, [this](const QString& rootGraph, uint64 epoch) {
        if (epoch == mEpoch)
        {
            if (OpenGraph(rootGraph) == true)
            {
                mStatus->setText(
                    (mIsWorldRenderingEnabled == true
                         ? QStringLiteral("Created %1. The World viewport now uses this graph.")
                         : QStringLiteral("Created %1. Open a World viewport, then choose Build & Preview."))
                        .arg(QDir(mProjectRoot).relativeFilePath(rootGraph)));
            }
            else
            {
                mStatus->setText(QStringLiteral("Graph sources were created at %1 but could not be opened. "
                                                "The previous draft is still open.")
                                     .arg(rootGraph));
            }
        }
    });
    connect(&mCreation, &RenderGraphCreation::Failed, this, [this](const QString& message) {
        renderStatus();
        mStatus->setText(message);
    });
    connect(&mLiveBuild, &RenderGraphLiveBuild::BuildRequested, this, [this]() {
        static_cast<void>(buildAndPreview(RenderGraphSource::Saved, PreviewTrigger::Automatic));
    });
    connect(&mLiveBuild, &RenderGraphLiveBuild::DraftBuildRequested, this, &RendererWorkspace::buildLiveDraft);
    connect(mTree, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* current, QTreeWidgetItem*) {
        if (current != nullptr)
        {
            // The outline opens the displayed configuration and closes its siblings, wherever the
            // selection came from.
            QTreeWidgetItem* configurationItem = current;
            while (configurationItem->parent() != nullptr && configurationItem->parent()->parent() != nullptr)
            {
                configurationItem = configurationItem->parent();
            }
            if (configurationItem->parent() != nullptr)
            {
                QTreeWidgetItem* fileItem = configurationItem->parent();
                fileItem->setExpanded(true);
                for (int index = 0; index < fileItem->childCount(); ++index)
                {
                    fileItem->child(index)->setExpanded(fileItem->child(index) == configurationItem);
                }
            }
        }
        if (mIsRendering == true || current == nullptr)
        {
            return;
        }
        mSelectedFile = current->data(0, FILE_ROLE).toString();
        mSelectedConfiguration = current->data(0, CONFIGURATION_ROLE).toString();
        mSelectedNode = current->data(0, NODE_ROLE).toString();
        syncTreeSelection();
    });
    connect(mTree, &QTreeWidget::itemDoubleClicked, this, &RendererWorkspace::activateSelectedNode);
    setupResourceInspection();
    connect(mCanvas, &RenderGraphCanvas::InterfaceEditRequested, this, &RendererWorkspace::editConfigurationInterface);
    connect(mCanvas, &RenderGraphCanvas::NodeDetailsRequested, this, [this](const QString& node) {
        static_cast<void>(SelectNode(mCanvas->GetFile(), mCanvas->GetConfiguration(), node));
        editNodeOnCanvas();
    });
    connect(mCanvas, &RenderGraphCanvas::NodeSelected, this, [this](const QString& node) {
        mSelectedFile = mCanvas->GetFile();
        mSelectedConfiguration = mCanvas->GetConfiguration();
        mSelectedNode = node;
        renderInspector();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        // A node that writes or publishes textures shows them in the texture viewer.
        QJsonObject graph;
        const QVector<RenderGraphHistoryLocation> path = mCanvas->GetHistory().GetPath();
        if (mTextureViewerOrNull != nullptr && mResourceInspectorOrNull->IsPinned() == false &&
            path.isEmpty() == false && path.first().File == mDocument.GetRootGraph() &&
            mDocument.GetGraph(path.first().File, graph) == true)
        {
            QString prefix = graph.value(QStringLiteral("id")).toString();
            for (const RenderGraphHistoryLocation& location : path)
            {
                if (location.Instance.isEmpty() == false)
                {
                    prefix += QLatin1Char('/') + location.Instance;
                }
            }
            static_cast<void>(mTextureViewerOrNull->SelectCanvasNode(prefix, node));
        }
#endif
    });
    // Quick Add lists the catalog's snippets and nodes; ports are computed once from default node records.
    QHash<QString, RenderGraphNodePorts> quickAddPorts;
    for (const RenderGraphTemplate& entry :
         RenderGraphTemplateRegistry::GetBuiltIn().GetTemplates(RenderGraphTemplateKind::Node))
    {
        const QJsonObject node = MakeTemplateNode(entry, QStringLiteral("quickadd"));
        RenderGraphNodePorts ports;
        if (GetRenderGraphNodePorts(mDocument, node, ports) == true)
        {
            quickAddPorts.insert(GetRenderGraphTemplateKey(entry), ports);
        }
    }
    mQuickAdd->SetNodePorts(quickAddPorts);
    const auto refreshRequirements = [this]() {
        mQuickAdd->SetUnavailableRequirements(
            GetUnavailableTemplateRequirements(mCanvas->GetDeviceProfile(), GetDenoiseUnavailableMessage()));
    };
    connect(mCanvas, &RenderGraphCanvas::DeviceProfileChanged, this, refreshRequirements);
    refreshRequirements();
    mQuickAdd->SetRecent(settings.value(QStringLiteral("renderGraph/quickAddRecent")).toStringList());
    mQuickAdd->SetPinned(settings.value(QStringLiteral("renderGraph/quickAddPinned")).toStringList());
    connect(mQuickAdd, &RenderGraphQuickAdd::HistoryChanged, this, [this]() {
        QSettings settings;
        settings.setValue(QStringLiteral("renderGraph/quickAddRecent"), mQuickAdd->GetRecent());
        settings.setValue(QStringLiteral("renderGraph/quickAddPinned"), mQuickAdd->GetPinned());
    });
    connect(mQuickAdd, &RenderGraphQuickAdd::InsertRequested, this, &RendererWorkspace::insertQuickAddTemplate);
    connect(mQuickAdd, &RenderGraphQuickAdd::NewGraphRequested, this, [this](const QString& templateIdentity) {
        static_cast<void>(PromptNewGraph(templateIdentity));
    });
    connect(mCanvas, &RenderGraphCanvas::QuickAddRequested, this, [this](QPointF scenePosition) {
        static_cast<void>(ShowQuickAdd(scenePosition));
    });
    connect(mCanvas,
            &RenderGraphCanvas::ConnectQuickAddRequested,
            this,
            [this](const QString& from, QPointF inputPosition) {
                static_cast<void>(ShowConnectQuickAdd(from, inputPosition));
            });
    connect(mCanvas,
            &RenderGraphCanvas::MoveRequested,
            this,
            [this](const QVector<RenderGraphNodePosition>& positions) {
                documentEdited(mDocument.MoveNodes(mCanvas->GetFile(), mCanvas->GetConfiguration(), positions));
            });
    connect(mCanvas, &RenderGraphCanvas::ConnectRequested, this, [this](const QString& from, const QString& to) {
        documentEdited(mDocument.Connect(mCanvas->GetFile(), mCanvas->GetConfiguration(), from, to));
    });
    connect(mCanvas,
            &RenderGraphCanvas::ReplaceConnectionRequested,
            this,
            [this](const QString& from, const QString& to) {
                documentEdited(mDocument.ReplaceConnection(mCanvas->GetFile(), mCanvas->GetConfiguration(), from, to));
            });
    connect(mCanvas,
            &RenderGraphCanvas::ConnectNewInputRequested,
            this,
            [this](const QString& from, const QString& node) {
                const QString file = mCanvas->GetFile();
                const QString configuration = mCanvas->GetConfiguration();
                const RenderGraphNewInputPlan plan =
                    PlanRenderGraphNewInput(mDocument, file, configuration, from, node);
                if (plan.IsLegal() == false)
                {
                    mStatus->setText(QStringLiteral("Link rejected - %1").arg(DescribeRenderGraphNewInput(plan, from)));
                    return;
                }
                QString error;
                const RenderGraphDocumentStatus status =
                    mDocument.ConnectToNewInput(file, configuration, from, node, plan.Port, plan.Type, error);
                documentEdited(status);
                if (status != RenderGraphDocumentStatus::Ok && error.isEmpty() == false)
                {
                    mStatus->setText(QStringLiteral("Link rejected - %1").arg(error));
                }
                else if (status == RenderGraphDocumentStatus::Ok)
                {
                    mStatus->setText(DescribeRenderGraphNewInput(plan, from) +
                                     QStringLiteral(". Undo removes the port and its connection."));
                }
            });
    connect(mCanvas, &RenderGraphCanvas::DisconnectRequested, this, [this](const QString& from, const QString& to) {
        documentEdited(mDocument.Disconnect(mCanvas->GetFile(), mCanvas->GetConfiguration(), from, to));
    });
    connect(mCanvas, &RenderGraphCanvas::RemoveRequested, this, [this](const QString& node) {
        if (node == mSelectedNode)
        {
            mSelectedNode.clear();
            mSelectedNodes.clear();
        }
        documentEdited(mDocument.RemoveNode(mCanvas->GetFile(), mCanvas->GetConfiguration(), node));
    });
    connect(mCanvas, &RenderGraphCanvas::LinkRejected, this, [this](const QString& reason) {
        // A released wire takes its hint with it, so the canvas keeps the reason where the author dropped it.
        const QString message = QStringLiteral("Link rejected - %1").arg(reason);
        mStatus->setText(message);
        mCanvas->ShowNavigationProblem(message);
    });
    connect(mCanvas, &RenderGraphCanvas::LayoutRejected, this, [this](const QString& reason) {
        mStatus->setText(QStringLiteral("Layout rejected - %1").arg(reason));
    });
    connect(&mCanvas->GetReroutes(), &RenderGraphReroutes::EditRequested, this, [this](const QJsonArray& routes) {
        const RenderGraphDocumentStatus status =
            mDocument.ReplaceWireRoutes(mCanvas->GetFile(), mCanvas->GetConfiguration(), routes);
        if (status != RenderGraphDocumentStatus::Ok)
        {
            mCanvas->Rebuild();
        }
        documentEdited(status);
    });
    connect(&mCanvas->GetReroutes(), &RenderGraphReroutes::Rejected, this, [this](const QString& reason) {
        mStatus->setText(QStringLiteral("Wire reroutes - %1").arg(reason));
    });
    connect(&mCanvas->GetComments(),
            &RenderGraphComments::EditRequested,
            this,
            [this](const QJsonArray& frames, const QVector<RenderGraphNodePosition>& positions) {
                const RenderGraphDocumentStatus status =
                    mDocument.ReplaceCommentFrames(mCanvas->GetFile(), mCanvas->GetConfiguration(), frames, positions);
                if (status != RenderGraphDocumentStatus::Ok)
                {
                    mCanvas->Rebuild();
                }
                documentEdited(status);
            });
    connect(&mCanvas->GetComments(), &RenderGraphComments::Rejected, this, [this](const QString& reason) {
        mStatus->setText(QStringLiteral("Comment frame - %1").arg(reason));
    });
    connect(&mCanvas->GetDiagnostics(),
            &RenderGraphDiagnostics::RefreshRequested,
            this,
            &RendererWorkspace::updateCanvasDiagnostics);
    connect(&mCanvas->GetDiagnostics(), &RenderGraphDiagnostics::DiagnosticRequested, this, [this](int32 row) {
        static_cast<void>(ActivateDiagnostic(row));
    });
    connect(mCanvas, &RenderGraphCanvas::SubgraphActivated, this, &RendererWorkspace::openSubgraph);
    setUpShaderNavigation();
    connect(&mCanvas->GetHistory(),
            &RenderGraphHistory::LocationRequested,
            this,
            [this](const QString& file, const QString& configuration, const QStringList& selection) {
                mSelectedFile = file;
                mSelectedConfiguration = configuration;
                mSelectedNodes = selection;
                mSelectedNode = selection.isEmpty() == true ? QString() : selection.first();
                renderTree();
                mSourceFile->setCurrentText(file);
                renderSource();
                mViews->setCurrentWidget(mCanvas);
            });
    connect(&mCanvas->GetHistory(), &RenderGraphHistory::NavigationFailed, mStatus, &QLabel::setText);
    connect(mCanvas,
            &RenderGraphCanvas::ContextMenuRequested,
            this,
            [this](const QString& node, const QPoint& globalPosition) {
                mSelectedFile = mCanvas->GetFile();
                mSelectedConfiguration = mCanvas->GetConfiguration();
                if (node.isEmpty() == false)
                {
                    mSelectedNode = node;
                }
                showNodeContextMenu(globalPosition, node.isEmpty() == false);
            });
    setupGraphSelection();
    refreshDeviceProfile();
    connect(mPreviewButton, &QPushButton::clicked, this, [this]() { static_cast<void>(PreviewRuntime()); });
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mPreviewOrNull = new RenderGraphPreview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        shaders::renderer_composite::Vertex(),
        shaders::renderer_composite::Fragment(),
        this);
    // World renderables supply per-draw values by name, so graphs with other uniform schemas activate.
    LUDUS_REQUIRE(mPreviewOrNull->AdmitNamedUniforms({default_graph::VERTEX_INTERFACE_IDENTITY.GetData(),
                                                      default_graph::VERTEX_INTERFACE_IDENTITY.GetSize()}) == true);
    mBindingOrNull = new ViewportGraphBinding(mTooling, *mPreviewOrNull, this);
    connect(mBindingOrNull, &ViewportGraphBinding::PrepareBuild, this, [this](QStringList& inoutArguments) {
        appendBuildToolArguments(inoutArguments);
        appendWorkerSocketArgument(inoutArguments);
    });
    connect(mBindingOrNull, &ViewportGraphBinding::Invalidated, this, [this]() {
        SetLivePreview(false);
        mLiveBuild.Reset();
        mActiveRequest = 0;
        mJob.Cancel();
        mHasPendingWorkerBuild = false;
        mPreviewSceneIdentity.clear();
#    if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        mPreviewWorldRevision = 0;
        mPreviewValidationRequest = 0;
#    endif
        mPreviewInputIdentity.clear();
        mArePreviewInputsDirty = true;
        mIsDefaultPreview = false;
        mBuildProblem.clear();
        mActivationProblem.clear();
        mExtractionProblem.clear();
        if (mPreviewSourceOrNull != nullptr)
        {
            // A replacement World can start before the queued diagnostic refresh runs.
            mPreviewSourceOrNull->SetProjectGraphProblem({});
        }
        if (mBindingOrNull->IsBound() == false)
        {
            prepareDefaultPreview();
            if (mIsWorldRenderingEnabled == true)
            {
                SetLivePreview(true);
            }
        }
        mPreviewPump.Wake();
    });
    connect(mBindingOrNull, &ViewportGraphBinding::Loaded, this, [this]() {
        mIsDefaultPreview = mBindingOrNull->GetGraph() == QStringLiteral("engine:raster");
        if (mIsWorldRenderingEnabled == true &&
            mBindingOrNull->Matches(mDocument, mBindingOrNull->GetConfiguration()) == true)
        {
            const QSignalBlocker blocker(mConfiguration);
            SetConfiguration(mBindingOrNull->GetConfiguration());
            mLiveBuild.MarkRequested(getBuildIdentity(RenderGraphSource::Saved));
            SetLivePreview(true);
        }
        mArePreviewInputsDirty = true;
        if (mPreviewSourceOrNull != nullptr && mPreviewSourceOrNull->HasDevice() == true)
        {
            mPreviewPump.Start();
        }
        ServicePreview();
    });
    connect(mBindingOrNull, &ViewportGraphBinding::Changed, this, [this]() {
        if (mBindingOrNull->IsBound() == true &&
            mBindingOrNull->Matches(mDocument, mBindingOrNull->GetConfiguration()) == true)
        {
            const QSignalBlocker blocker(mConfiguration);
            SetConfiguration(mBindingOrNull->GetConfiguration());
        }
        renderStatus();
        refreshScriptContext();
        Q_EMIT RenderProblemChanged();
        Q_EMIT CommandsChanged();
    });
    mDebugPanelOrNull = new ViewportDebugPanel(*this, *mPreviewOrNull);
    connect(mPreviewOrNull, &RenderGraphPreview::DebugChanged, this, [this]() { mPreviewPump.Wake(); });
    connect(mPreviewOrNull, &RenderGraphPreview::Changed, this, &RendererWorkspace::renderPreview);
    connect(mPreviewOrNull, &RenderGraphPreview::Changed, this, &RendererWorkspace::schedulePreviewSourcesRefresh);
    connect(mPreviewOrNull,
            &RenderGraphPreview::FramePresented,
            this,
            &RendererWorkspace::schedulePreviewSourcesRefresh);
    mPreviewRecoveryOrNull = new ViewportRenderRecoveryNotice(*this, this);
    mPreviewRecoveryOrNull->setObjectName(QStringLiteral("renderGraphPreviewRecovery"));
    layout->insertWidget(layout->indexOf(mStatusRow), mPreviewRecoveryOrNull);
    connect(mPreviewRecoveryOrNull,
            &ViewportRenderRecoveryNotice::ProblemVisibilityChanged,
            this,
            [this](bool hasProblem) {
                mProblemChip->setVisible(hasProblem == false && IsRenderProblemInErrorList() == true);
                mStatusPanel->setVisible(hasProblem == false && IsRenderProblemInErrorList() == false);
            });
    connect(mPreviewOrNull, &RenderGraphPreview::PreparingSubmission, this, [this]() {
        if (mPreviewSourceOrNull != nullptr)
        {
            mPreviewSourceOrNull->PrepareGpuProfileFrame();
        }
    });
    connect(mPreviewOrNull, &RenderGraphPreview::SubmissionRecorded, this, [this](const QByteArray& runtimeIdentity) {
        if (mPreviewSourceOrNull != nullptr)
        {
            QJsonArray merged;
            if (mPreviewSourceOrNull->IsRecordingGpu() == true &&
                mPreviewOrNull->GetExecution() == graphics::renderer::RenderGraphExecution::MergedOrderedGraph)
            {
                merged = GetMergedGpuScopes(mPreviewOrNull->GetExecutionReport());
            }
            mPreviewSourceOrNull->NotifyGpuProfileSubmission(runtimeIdentity,
                                                             mPreviewOrNull->GetTargetCatalogue().TimingPlan,
                                                             merged);
        }
    });
    connect(mPreviewOrNull, &RenderGraphPreview::FramePresented, this, [this]() {
        if (mPreviewSourceOrNull != nullptr)
        {
            mPreviewSourceOrNull->PollGpuProfiling();
        }
        renderPreview();
    });
    connectScriptPreview();
    mTextureViewerOrNull->SetPreview(mPreviewOrNull);
    connect(mPreviewOrNull, &RenderGraphPreview::TargetsChanged, this, &RendererWorkspace::updateResourceInspection);
    connect(mPreviewOrNull, &RenderGraphPreview::FramePresented, this, &RendererWorkspace::updateResourceInspection);
    connect(mPreviewOrNull, &RenderGraphPreview::Changed, this, &RendererWorkspace::updateResourceInspection);
    mRayPathsOrNull = new RayPathInspection(this);
    mRayPathsOrNull->SetPreview(mPreviewOrNull);
    connect(mRayPathsOrNull, &RayPathInspection::BuildRequested, this, &RendererWorkspace::startRayPathBuild);
    mCaptureProfileOrNull = new RenderGraphCaptureProfile(this);
    connect(mCaptureProfileOrNull,
            &RenderGraphCaptureProfile::BuildRequested,
            this,
            &RendererWorkspace::startCaptureProfileBuild);
    mLibraryCaptureOrNull = new RenderGraphLibraryCapture(this);
    connect(mLibraryCaptureOrNull,
            &RenderGraphLibraryCapture::BuildRequested,
            this,
            &RendererWorkspace::startLibraryCaptureBuild);
    connect(mPreviewOrNull, &RenderGraphPreview::RayPathCaptureChanged, &mPreviewPump, &ViewportFramePump::Wake);
    connect(&mPreviewPump, &ViewportFramePump::WorkRequested, this, &RendererWorkspace::ServicePreview);
    connect(mPreviewOrNull, &RenderGraphPreview::FramePresented, &mPreviewPump, &ViewportFramePump::Wake);
    connect(mPreviewOrNull, &RenderGraphPreview::Changed, &mPreviewPump, &ViewportFramePump::Wake);
    connect(&mPreviewOrNull->GetDisplayFrames(),
            &GraphDisplayFrames::CapacityAvailable,
            &mPreviewPump,
            &ViewportFramePump::Wake);
    connect(&mPreviewOrNull->GetDisplayFrames(),
            &GraphDisplayFrames::SelectionOutlineWorkRequested,
            &mPreviewPump,
            &ViewportFramePump::Wake);
#endif
    connect(mLayoutX, &QSpinBox::editingFinished, this, [this]() {
        // Focus loss finishes editing even when nothing was typed. Storing the shown position then would add a layout
        // entry to a node that has none, and mark the graph as changed.
        const QPoint position(mLayoutX->value(), mLayoutY->value());
        if (mSelectedNode.isEmpty() == true || position == getSelectedNodePosition())
        {
            return;
        }
        documentEdited(
            mDocument.MoveNode(mSelectedFile, mSelectedConfiguration, mSelectedNode, position.x(), position.y()));
    });
    connect(mLayoutY, &QSpinBox::editingFinished, mLayoutX, &QSpinBox::editingFinished);
    connect(remove, &QPushButton::clicked, this, &RendererWorkspace::RemoveSelectedNodes);
    connect(add, &QPushButton::clicked, this, &RendererWorkspace::addNode);
    connect(connectButton, &QPushButton::clicked, this, [this]() {
        if (mEdgeFrom->currentIndex() >= 0 && mEdgeTo->currentIndex() >= 0)
        {
            documentEdited(mDocument.Connect(mSelectedFile,
                                             mSelectedConfiguration,
                                             mEdgeFrom->currentText(),
                                             mEdgeTo->currentText()));
        }
    });
    connect(disconnectButton, &QPushButton::clicked, this, [this]() {
        const int32 row = mEdges->currentRow();
        if (row >= 0)
        {
            documentEdited(mDocument.Disconnect(mSelectedFile,
                                                mSelectedConfiguration,
                                                mEdges->item(row, 0)->text(),
                                                mEdges->item(row, 1)->text()));
        }
    });
    connect(mSourceFile, &QComboBox::currentTextChanged, this, [this]() {
        // In Code, syncing the picker here would reset Qt's selection before activated() reads it.
        if (mShaderCodeArea.isNull() == true)
        {
            mSourceController->BreakUndoGroup();
            renderSource();
        }
    });
    connect(&mSource->GetNavigation(), &CodeNavigation::FileRequested, this, [this](const QString& file) {
        if (mDocument.GetFiles().contains(file) == true && mSourceFile->findText(file) >= 0)
        {
            mSourceFile->setCurrentText(file);
        }
    });
    connect(mSource, &CodeEditor::UndoRequested, this, &RendererWorkspace::Undo);
    connect(mSource, &CodeEditor::RedoRequested, this, &RendererWorkspace::Redo);
    connect(mSourceController, &CodeDocumentController::Failed, mStatus, &QLabel::setText);
    connect(mSourceFormatting, &ShaderFormatting::MessageChanged, mStatus, &QLabel::setText);
    connect(openCodeEditor, &QPushButton::clicked, this, [this]() { static_cast<void>(OpenSourceInCodeEditor()); });
    connect(chooseCodeEditor, &QPushButton::clicked, this, [this]() {
        static_cast<void>(mCodeEditor.Configure(this));
    });
    connect(reloadSources, &QPushButton::clicked, this, [this]() { static_cast<void>(ReloadSourcesFromDisk()); });
    connect(&mJob, &RenderGraphJob::Finished, this, &RendererWorkspace::AcceptResult);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewOrNull != nullptr)
    {
        connect(mPreviewOrNull, &RenderGraphPreview::FramePresented, this, [this]() {
            if (mPreviewSourceOrNull != nullptr && mPreviewOrNull->GetPresentedRevision() == mPreviewRevision &&
                mPreviewSourceOrNull->Scene().Identity == mPreviewSceneIdentity &&
                mPreviewSourceOrNull->GetWorldRevision() == mPreviewWorldRevision &&
                mExtractedWorldRevision == mPreviewWorldRevision &&
                mPreviewSourceOrNull->GetDeviceSerial() == mPreviewDeviceSerial)
            {
                const PreviewFrameIdentity frame
                {
                    .ValidationRequest = mPreviewValidationRequest,
                    .WorldRevision = mPreviewWorldRevision,
                    .DeviceSerial = mPreviewDeviceSerial,
                    .SceneIdentity = mPreviewSceneIdentity,
                };
                mPreviewSourceOrNull->NotifyProjectFrame(frame);
            }
        });
    }
#endif
    constexpr int32 SOURCE_EDIT_DEBOUNCE_MILLISECONDS = 250;
    mSourceEditDebounce.setSingleShot(true);
    mSourceEditDebounce.setInterval(SOURCE_EDIT_DEBOUNCE_MILLISECONDS);
    connect(mSourceController, &CodeDocumentController::TextAccepted, this, [this]() {
        sourceTextEdited(mSourceFile->currentText(), mSource->IsAdjustingLiteral());
    });
    connect(&mSourceEditDebounce, &QTimer::timeout, this, &RendererWorkspace::applySourceEdit);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mWorkerOrNull = new RenderGraphWorker(this);
    connect(mWorkerOrNull, &RenderGraphWorker::Ready, this, [this]() {
        if (mHasPendingWorkerBuild == true)
        {
            mHasPendingWorkerBuild = false;
            EndViewportTrace(mWorkerStartupTrace);
            if (mShouldPreviewAfterWorker == true)
            {
                static_cast<void>(buildAndPreview(mSourceAfterWorker, PreviewTrigger::Explicit));
            }
            else
            {
                static_cast<void>(Build());
            }
        }
    });
    connect(mWorkerOrNull, &RenderGraphWorker::Failed, this, [this]() {
        mHasPendingWorkerBuild = false;
        EndViewportTrace(mWorkerStartupTrace, "shader worker startup failed");
        EndViewportTrace(mQueuedGraphEditStage, "shader worker startup failed");
        EndViewportTrace(mQueuedGraphEdit.Lifetime, "shader worker startup failed");
        mQueuedGraphEdit = {};
        mQueuedGraphEditInput.clear();
        mStatus->setText(mWorkerOrNull->GetError());
        setProblem(mBuildProblem, mStatus->text());
        Q_EMIT JobFinished();
    });
#endif
    connect(&mSourceWatch, &RenderGraphSourceWatch::SourcesChanged, this, [this]() {
        mHasPendingSourceChange = true;
        refreshWatchedSources();
    });
    connect(this, &RendererWorkspace::JobFinished, this, &RendererWorkspace::refreshWatchedSources);
    connect(this, &RendererWorkspace::DocumentChanged, this, [this]() {
        mSourceWatch.SetDocument(mDocument, mProjectRoot);
        updateCanvasDiagnostics();
    });
    // Save must be available while a table cell or property text editor still owns focus.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget* previousOrNull, QWidget* currentOrNull) {
        if (IsNodeFieldControl(*this, *mInspector, previousOrNull) == true ||
            IsNodeFieldControl(*this, *mInspector, currentOrNull) == true)
        {
            Q_EMIT DocumentChanged();
        }
    });
    connect(mViews, &QTabWidget::currentChanged, this, &RendererWorkspace::updateChromeVisibility);
    connect(&mCanvas->GetHistory(), &RenderGraphHistory::Changed, this, &RendererWorkspace::refreshScriptNotes);
    renderStatus();
    renderPreview();
    // The source status and shader assistance lines belong to the Source view. Until the first view change ran
    // updateChromeVisibility they stayed visible, so the Canvas view opened with a taller status row and the
    // outline and canvas ended higher than in the other views.
    updateChromeVisibility();
}

void RendererWorkspace::SetChromeVisible(bool isVisible)
{
    if (isVisible == mIsChromeVisible)
    {
        return;
    }
    mIsChromeVisible = isVisible;
    if (isVisible == false)
    {
        mFocusRestoreView = mViews->currentIndex();
        if (mFocusRestoreView != SOURCE_VIEW)
        {
            mViews->setCurrentWidget(mCanvas);
        }
    }
    else
    {
        mViews->setCurrentIndex(mFocusRestoreView);
    }
    mSourceFocusToggle->setText(isVisible == true ? QStringLiteral("Focus Source") : QStringLiteral("Restore Layout"));
    updateChromeVisibility();
}

void RendererWorkspace::SetRenderingWorkspaceVisible(bool isVisible)
{
    if (mIsRenderingWorkspaceVisible == isVisible)
    {
        return;
    }
    mIsRenderingWorkspaceVisible = isVisible;
    mReturnToGraph->setVisible(isVisible == false);
    mSourceFocusToggle->setVisible(isVisible == false);
    updateChromeVisibility();
    renderSourceStatus();
    Q_EMIT RenderingWorkspaceVisibilityChanged(isVisible);
}

void RendererWorkspace::updateChromeVisibility()
{
    const bool shouldShowNavigation = mIsChromeVisible == true && mIsRenderingWorkspaceVisible == false;
    updateSourceInterfaceVisibility();
    const bool isSourceView = mViews->currentIndex() == SOURCE_VIEW;
    mNavigation->setVisible(shouldShowNavigation);
    if (mShaderCodeArea.isNull() == true)
    {
        mSourceStatus->setVisible(isSourceView);
    }
    mSourceAssistance->GetStatusLabel()->setVisible(isSourceView == true &&
                                                    mSourceAssistance->GetStatusLabel()->text().isEmpty() == false);
    mStatusRow->setVisible(shouldShowNavigation == true || isSourceView == true);
    mTree->setVisible(shouldShowNavigation == true && mSourcesToggle->isChecked() == true);
}

void RendererWorkspace::FocusActiveView()
{
    if (mViews->currentIndex() == SOURCE_VIEW)
    {
        mSource->setFocus(Qt::ShortcutFocusReason);
    }
    else
    {
        mCanvas->setFocus(Qt::ShortcutFocusReason);
    }
}

bool RendererWorkspace::ShowSourceView()
{
    if (mDocument.IsLoaded() == false || mSourceFile->count() == 0)
    {
        return false;
    }
    if (mShaderCodeArea.isNull() == false)
    {
        const QStringList shaders = GetSelectedShaderSources();
        const QString file = shaders.isEmpty() == false         ? shaders.constFirst()
                             : mSelectedFile.isEmpty() == false ? mSelectedFile
                                                                : mDocument.GetRootGraph();
        return OpenGraphSource(file);
    }
    if (mViews->currentIndex() != SOURCE_VIEW)
    {
        const QStringList shaders = GetSelectedShaderSources();
        if (shaders.isEmpty() == false)
        {
            mSourceFile->setCurrentText(shaders.first());
        }
        else if (IsRenderGraphShaderSource(mSourceFile->currentText()) == false)
        {
            for (int32 index = 0; index < mSourceFile->count(); ++index)
            {
                if (IsRenderGraphShaderSource(mSourceFile->itemText(index)) == true)
                {
                    mSourceFile->setCurrentIndex(index);
                    break;
                }
            }
        }
    }
    mViews->setCurrentIndex(SOURCE_VIEW);
    FocusActiveView();
    return true;
}

QJsonObject RendererWorkspace::GetSourceViewState() const
{
    if (mProjectRoot.isEmpty() == true || mDocument.IsLoaded() == false)
    {
        return {};
    }
    const QString graph =
        QDir(mProjectRoot).relativeFilePath(QDir(mDocument.GetPackageRoot()).filePath(mDocument.GetRootGraph()));
    return {{QStringLiteral("version"), SOURCE_VIEW_STATE_VERSION},
            {QStringLiteral("graph"), graph},
            {QStringLiteral("builtIn"), mDocument.IsBuiltIn()},
            {QStringLiteral("source"), mSourceFile->currentText()},
            {QStringLiteral("view"),
             IsGraphCodeActive() == true && isGraphCodeVisible() == true ? SOURCE_VIEW : mViews->currentIndex()}};
}

bool RendererWorkspace::RestoreSourceViewState(const QJsonObject& state)
{
    const QString graph = state.value(QStringLiteral("graph")).toString();
    const int32 view = state.value(QStringLiteral("view")).toInt(-1);
    if (mProjectRoot.isEmpty() == true || state.value(QStringLiteral("version")).toInt() != SOURCE_VIEW_STATE_VERSION ||
        state.value(QStringLiteral("builtIn")).isBool() == false ||
        state.value(QStringLiteral("source")).isString() == false || graph.isEmpty() == true ||
        QDir::isAbsolutePath(graph) == true || QDir::cleanPath(graph) != graph || graph == QStringLiteral("..") ||
        graph.startsWith(QStringLiteral("../")) == true || view < 0 || view >= mViews->count())
    {
        return false;
    }
    const QJsonObject current = GetSourceViewState();
    if (current.value(QStringLiteral("graph")) != state.value(QStringLiteral("graph")) ||
        current.value(QStringLiteral("builtIn")) != state.value(QStringLiteral("builtIn")))
    {
        // Preferences cannot discard an accepted draft. OpenGraph validates the canonical
        // project boundary (including symlinks) and publishes a loaded candidate atomically.
        if (mDocument.IsDirty() == true || state.value(QStringLiteral("builtIn")).toBool() == true ||
            OpenGraph(QDir(mProjectRoot).filePath(graph)) == false)
        {
            return false;
        }
    }
    const int32 sourceIndex = mSourceFile->findText(state.value(QStringLiteral("source")).toString());
    if (sourceIndex >= 0)
    {
        mSourceFile->setCurrentIndex(sourceIndex);
    }
    if (view == SOURCE_VIEW && mShaderCodeArea.isNull() == false)
    {
        mViews->setCurrentIndex(CANVAS_VIEW);
        static_cast<void>(OpenGraphSource(mSourceFile->currentText()));
    }
    else
    {
        mViews->setCurrentIndex(view);
    }
    return true;
}

RendererWorkspace::~RendererWorkspace()
{
    // ~QWidget closes a workspace shown as its own window after the members are gone, and a focused field would then
    // commit into them. Hide it first, so that commit reaches a whole workspace.
    if (isWindow() == true)
    {
        hide();
    }
    // The panel and actions read the controller, which reads the document and preview.
    delete mLogicPanelOrNull;
    mLogicPanelOrNull = nullptr;
    delete mLogicActionsOrNull;
    mLogicActionsOrNull = nullptr;
    delete mScriptPanelOrNull;
    mScriptPanelOrNull = nullptr;
    delete mScriptActionsOrNull;
    mScriptActionsOrNull = nullptr;
    delete mScriptsOrNull;
    mScriptsOrNull = nullptr;
    resetShaderCodeTabs();
    EndViewportTrace(mQueuedGraphEditStage, "workspace closed");
    EndViewportTrace(mQueuedGraphEdit.Lifetime, "workspace closed");
    EndViewportTrace(mWorkerStartupTrace, "workspace closed");
    delete mResourceInspectorOrNull;
    mResourceInspectorOrNull = nullptr;
    delete mSourceAssistance;
    delete mSourceFormatting;
    delete mSourceController;
    mRecovery->Leave();
    delete mRecovery;
}

void RendererWorkspace::SetProject(const QString& root, uint64 epoch)
{
    // Package and project roots share one canonical identity, including symlinked projects.
    const QString canonicalRoot = root.isEmpty() == true ? QString() : QFileInfo(root).canonicalFilePath();
    if (canonicalRoot != mProjectRoot || epoch != mEpoch)
    {
        resetShaderCodeTabs();
        mRecovery->Leave();
        mCreation.Cancel();
        mSourceFormatting->Cancel();
    }
    const bool isSameRoot = canonicalRoot == mProjectRoot;
    const bool hasNewEpoch = epoch != mEpoch;
    mEpoch = epoch;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (isSameRoot == false || hasNewEpoch == true)
    {
        mBindingOrNull->SetProject(canonicalRoot);
    }
#endif
    if (isSameRoot == true)
    {
        if (hasNewEpoch == true)
        {
            CancelJob();
            mLiveBuild.Reset();
            renderSource();
            if (mIsWorldRenderingEnabled == true)
            {
                SetLivePreview(true);
            }
        }
        return;
    }
    mSourceEditDebounce.stop();
    mLiveBuild.Reset();
    CancelJob();
    mProjectRoot = canonicalRoot;
    // Tool overrides and resolved tools belong to one project's SDK; the worker socket is an
    // editor preference and stays.
    mBuildSettings.ShouldOverrideTools = false;
    mBuildSettings.Tools = {};
    mResolvedTools = {};
    mResolvedSdk.clear();
    mSourceDocument.ResetBinding();
    mResourceInspectorOrNull->Reset();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mTextureViewerOrNull != nullptr)
    {
        mTextureViewerOrNull->Reset();
    }
#endif
    // The canvas reads mDocument for its cards and selection, so empty it before the document it shows.
    mCanvas->ShowConfiguration({}, {});
    mCanvas->GetHistory().Reset();
    mDocument.Reset();
    mBuildProblem.clear();
    mSourceProblem.clear();
    mExtractionProblem.clear();
    mActivationProblem.clear();
    mUniformProblem.clear();
    mSelectedFile.clear();
    mSelectedConfiguration.clear();
    mSelectedNode.clear();
    mSelectedNodes.clear();
    mLastResult = {};
    mHasResult = false;
    mIsValidated = false;
    mCanvas->GetExecutionPlan().Reset();
    mPath->setText(QStringLiteral("No render graph is open."));
    renderTree();
    renderSource();
    renderStatus();
    prepareDefaultPreview();
    static_cast<void>(openProjectGraph());
    Q_EMIT DocumentChanged();
}

bool RendererWorkspace::openProjectGraph()
{
    if (mProjectRoot.isEmpty() == true)
    {
        return false;
    }
    // The project's own graph wins; otherwise the engine default stands in, so rendering
    // never asks for a graph. Neither path writes a file.
    const QString package = QDir(mProjectRoot).filePath(PROJECT_RENDER_GRAPH_DIRECTORY);
    const QString projectGraph = ResolveProjectRenderGraph(mProjectRoot);
    if (projectGraph.isEmpty() == false)
    {
        // Keep the authored graph and its diagnostics; the viewport labels its fallback separately.
        return OpenGraph(projectGraph);
    }
    RenderGraphDocument candidate;
    if (candidate.LoadBuiltIn(GetDefaultRenderGraphSource(), DEFAULT_RENDER_GRAPH_ROOT, package) !=
        RenderGraphDocumentStatus::Ok)
    {
        mStatus->setText(QStringLiteral("The engine default render graph is unavailable in this editor build."));
        return false;
    }
    showDocument(candidate);
    return true;
}

bool RendererWorkspace::CanCreateGraph() const
{
    return mProjectRoot.isEmpty() == false && IsJobActive() == false;
}

bool RendererWorkspace::PromptNewGraph(const QString& templateIdentity)
{
    if (CanCreateGraph() == false || ConfirmDiscard() == false)
    {
        return false;
    }
    const uint64 epoch = mEpoch;
    NewRenderGraphDialog dialog(mProjectRoot, this);
    dialog.SelectTemplate(templateIdentity);
    const auto refreshRequirements = [this, &dialog]() {
        dialog.SetUnavailableRequirements(
            GetUnavailableTemplateRequirements(mCanvas->GetDeviceProfile(), GetDenoiseUnavailableMessage()));
    };
    connect(mCanvas, &RenderGraphCanvas::DeviceProfileChanged, &dialog, refreshRequirements);
    refreshRequirements();
    return dialog.exec() == QDialog::Accepted && epoch == mEpoch &&
           CreateGraph(dialog.GetGraphName(), dialog.GetTemplateIdentity()) == true;
}

bool RendererWorkspace::CreateGraph(const QString& name, const QString& templateIdentity)
{
    if (IsJobActive() == true)
    {
        return false;
    }
    QString error;
    if (mCreation.Start(mTooling, mProjectRoot, name, mEpoch, error, templateIdentity) == false)
    {
        mStatus->setText(error);
        return false;
    }
    renderStatus();
    return true;
}

bool RendererWorkspace::PromptOpenGraph()
{
    if (CanCreateGraph() == false || ConfirmDiscard() == false)
    {
        return false;
    }
    const uint64 epoch = mEpoch;
    const QString path = QFileDialog::getOpenFileName(this,
                                                      QStringLiteral("Open Render Graph"),
                                                      mProjectRoot,
                                                      QStringLiteral("Render graphs (*.lurender.json)"));
    if (path.isEmpty() == true || epoch != mEpoch)
    {
        return false;
    }
    if (OpenGraph(path) == false)
    {
        mStatus->setText(QStringLiteral("Open a root .lurender.json inside the project folder."));
        return false;
    }
    return true;
}

bool RendererWorkspace::OpenGraph(const QString& path)
{
    const QFileInfo information(path);
    const QString canonical = information.canonicalFilePath();
    const QString project = QFileInfo(mProjectRoot).canonicalFilePath();
    if (canonical.isEmpty() == true || project.isEmpty() == true ||
        canonical.startsWith(project + QLatin1Char('/')) == false)
    {
        return false;
    }
    RenderGraphDocument candidate;
    const RenderGraphDocumentStatus status =
        candidate.Load(QFileInfo(canonical).absolutePath(), QFileInfo(canonical).fileName());
    if (status != RenderGraphDocumentStatus::Ok)
    {
        mStatus->setText(DescribeStatus(status));
        return false;
    }
    const QString selectedFile = candidate.GetRootGraph();
    QJsonObject selectedGraph;
    if (selectedFile != DEFAULT_RENDER_GRAPH_ROOT && candidate.GetGraph(selectedFile, selectedGraph) == true &&
        QFileInfo::exists(QDir(candidate.GetPackageRoot()).filePath(DEFAULT_RENDER_GRAPH_ROOT)) == true)
    {
        const QJsonArray configurations = selectedGraph.value(QStringLiteral("configurations")).toArray();
        bool hasRoot = false;
        for (const QJsonValueConstRef configuration : configurations)
        {
            hasRoot = hasRoot == true || configuration.toObject().value(QStringLiteral("inputs")).toArray().isEmpty();
        }
        if (hasRoot == false &&
            candidate.Load(candidate.GetPackageRoot(), DEFAULT_RENDER_GRAPH_ROOT) != RenderGraphDocumentStatus::Ok)
        {
            return false;
        }
    }
    showDocument(candidate);
    mSelectedFile = selectedFile;
    renderTree();
    Q_EMIT DocumentChanged();
    return true;
}

void RendererWorkspace::showDocument(const RenderGraphDocument& document)
{
    resetShaderCodeTabs();
    mSource->GetNavigation().Clear();
    mRecovery->Leave();
    cancelDocumentJob();
    mSourceEditDebounce.stop();
    mSourceDocument.ResetBinding();
    mCanvas->ShowConfiguration({}, {});
    mResourceInspectorOrNull->Reset();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mTextureViewerOrNull != nullptr)
    {
        mTextureViewerOrNull->Reset();
    }
#endif
    mDocument = document;
    const bool hasReadScripts = mDocument.SetScriptProject(mProjectRoot) == RenderGraphDocumentStatus::Ok;
    // Another document may repeat the previous one's revision.
    mHasUncheckedScripts = true;
    mBuildProblem.clear();
    mSourceProblem.clear();
    mExtractionProblem.clear();
    mActivationProblem.clear();
    mUniformProblem.clear();
    mPreviewSceneIdentity.clear();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mPreviewWorldRevision = 0;
    mPreviewValidationRequest = 0;
#endif
    mArePreviewInputsDirty = true;
    prepareDefaultPreview();
    mSelectedFile = mDocument.GetRootGraph();
    mSelectedConfiguration.clear();
    mSelectedNode.clear();
    mSelectedNodes.clear();
    mLastResult = {};
    mHasResult = false;
    mIsValidated = false;
    mCanvas->GetExecutionPlan().Reset();
    renderTree();
    renderSource();
    renderStatus();
    if (hasReadScripts == false)
    {
        mStatus->setText(QStringLiteral("%1 could not be read, so render scripts are off. Repair or restore the file, "
                                        "then open the graph again.")
                             .arg(GetRenderScriptsFileName()));
    }
    refreshScriptContext();
    if (mIsWorldRenderingEnabled == true)
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        if (mBindingOrNull->IsBound() == true)
        {
            if (mBindingOrNull->Matches(mDocument, mBindingOrNull->GetConfiguration()) == true)
            {
                SetConfiguration(mBindingOrNull->GetConfiguration());
                SetLivePreview(true);
            }
            return;
        }
#endif
        SetLivePreview(true);
    }
}

void RendererWorkspace::commitFocusedField()
{
    // Properties may be docked or float in its own window; the application's focus widget covers both.
    QWidget* focusedControlOrNull = QApplication::focusWidget();
    if (IsNodeFieldControl(*this, *mInspector, focusedControlOrNull) == true)
    {
        focusedControlOrNull->clearFocus();
    }
}

bool RendererWorkspace::ConfirmDiscard()
{
    // Closing a window does not move focus before asking, so a typed value may not be in the draft yet.
    commitFocusedField();
    if (IsDirty() == false)
    {
        return true;
    }
    const QMessageBox::StandardButton answer =
        QMessageBox::warning(this,
                             QStringLiteral("Unsaved render graph"),
                             QStringLiteral("Save the render-graph draft before continuing?"),
                             QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                             QMessageBox::Save);
    if (answer == QMessageBox::Save)
    {
        return Save();
    }
    if (answer == QMessageBox::Discard)
    {
        mRecovery->DiscardCurrent();
        mScriptsOrNull->GetSources().Discard();
        return true;
    }
    return false;
}

bool RendererWorkspace::IsDirty() const
{
    return mDocument.IsDirty() == true || mScriptsOrNull->GetSources().IsDirty() == true;
}

bool RendererWorkspace::CanSave() const
{
    return mDocument.IsLoaded() == true &&
           (IsDirty() == true || IsNodeFieldControl(*this, *mInspector, QApplication::focusWidget()) == true ||
            mSourceEditDebounce.isActive() == true);
}

bool RendererWorkspace::Save()
{
    // Keyboard Save does not move focus.
    commitFocusedField();
    mSourceController->BreakUndoGroup();
    if (isUneditedBuiltIn() == true)
    {
        // The unedited engine default is not project content; Save never copies it.
        return true;
    }
    return writeDocument();
}

bool RendererWorkspace::OpenSourceInCodeEditor()
{
    if (mDocument.IsLoaded() == false || IsJobActive() == true)
    {
        return false;
    }
    const QString file = mSourceFile->currentText();
    if (file.isEmpty() == true)
    {
        mSourceStatus->setText(QStringLiteral("Select an authored package source before opening it externally."));
        return false;
    }
    if (mDocument.IsBuiltIn() == true || mDocument.IsDirty() == true)
    {
        QMessageBox confirmation(
            QMessageBox::Question,
            QStringLiteral("Open in Code Editor"),
            mDocument.IsBuiltIn() == true
                ? QStringLiteral("Create an editable project copy before opening this source in your code editor?")
                : QStringLiteral("Save the graph and source changes before opening this file in your code editor?"),
            QMessageBox::Cancel,
            this);
        // A built-in graph is copied into the project, not saved, so the two cases name different actions.
        QPushButton* proceed = confirmation.addButton(
            mDocument.IsBuiltIn() == true ? QStringLiteral("Create Copy and Open") : QStringLiteral("Save and Open"),
            QMessageBox::AcceptRole);
        proceed->setObjectName(QStringLiteral("rendererOpenSourceConfirm"));
        confirmation.setDefaultButton(proceed);
        static_cast<void>(confirmation.exec());
        if (confirmation.clickedButton() != proceed)
        {
            return false;
        }
        if ((mDocument.IsBuiltIn() == true ? CustomizeBuiltIn() : Save()) == false)
        {
            return false;
        }
    }
    const QString path = QFileInfo(QDir(mDocument.GetPackageRoot()).filePath(file)).canonicalFilePath();
    if (path.isEmpty() == true || path.startsWith(mProjectRoot + QLatin1Char('/')) == false)
    {
        mStatus->setText(QStringLiteral("Code editing requires a saved source inside this project."));
        return false;
    }
    QString error;
    if (mCodeEditor.Open(this, path, error) == false)
    {
        mStatus->setText(error);
        return false;
    }
    mStatus->setText(QStringLiteral("Opening %1. Save in your code editor, then Build & Preview.").arg(file));
    return true;
}

bool RendererWorkspace::ReloadSourcesFromDisk()
{
    if (IsJobActive() == true)
    {
        mStatus->setText(QStringLiteral("Finish the current job before reloading sources."));
        return false;
    }
    bool hasChanged = false;
    const RenderGraphDocumentStatus status = mDocument.RefreshFromDisk(hasChanged);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        mStatus->setText(
            status == RenderGraphDocumentStatus::Conflict
                ? QStringLiteral("External sources changed while local edits exist. Undo local edits or reopen "
                                 "the graph to resolve them; the current draft is retained.")
                : DescribeStatus(status));
        setProblem(mSourceProblem, mStatus->text());
        return false;
    }
    setProblem(mSourceProblem, {});
    if (hasChanged == true)
    {
        queueGraphEditTrace(RenderGraphSource::Saved);
        documentEdited(RenderGraphDocumentStatus::Ok);
    }
    return true;
}

void RendererWorkspace::ReleaseSourceWatch()
{
    mSourceWatch.Clear();
}

void RendererWorkspace::RestoreSourceWatch()
{
    mSourceWatch.SetDocument(mDocument, mProjectRoot);
}

void RendererWorkspace::ReloadAfterGraphRemoval()
{
    // Results from a build of the removed sources must never attach to the replacement.
    mActiveRequest = 0;
    const QString graph = QDir(mDocument.GetPackageRoot()).filePath(mDocument.GetRootGraph());
    if (QFileInfo::exists(graph) == true && OpenGraph(graph) == true)
    {
        return;
    }
    if (openProjectGraph() == false)
    {
        // If replacement loading fails, release the deleted sources and keep the last preview.
        const QString problem = mStatus->text();
        showDocument(RenderGraphDocument{});
        mStatus->setText(problem);
        Q_EMIT DocumentChanged();
    }
    else if (mDocument.IsBuiltIn() == true)
    {
        Q_EMIT DocumentChanged();
    }
}

bool RendererWorkspace::IsBuiltIn() const
{
    return mDocument.IsBuiltIn();
}

bool RendererWorkspace::CustomizeBuiltIn()
{
    if (mDocument.IsBuiltIn() == false || mProjectRoot.isEmpty() == true)
    {
        return false;
    }
    mSourceController->BreakUndoGroup();
    return writeDocument();
}

bool RendererWorkspace::writeDocument()
{
    const bool wasBuiltIn = mDocument.IsBuiltIn();
    // Like New Graph, never write project graphs through a linked graphs folder.
    const QFileInfo graphs(QDir(mProjectRoot).filePath(QStringLiteral("graphs")));
    if (wasBuiltIn == true && (graphs.isSymLink() == true || (graphs.exists() == true && graphs.isDir() == false)))
    {
        mStatus->setText(QStringLiteral("The project's graphs folder must be a local directory, not a link or file. "
                                        "Nothing was written."));
        Q_EMIT DocumentChanged();
        return false;
    }
    QStringList saved;
    QString writeError;
    const QString formatWarning = prepareShaderSave();
    const RenderGraphDocumentStatus status = mDocument.Save(saved, &writeError);
    refreshShaderCodeTabs();
    if (status != RenderGraphDocumentStatus::Ok)
    {
        // A partial Save can update saved bytes without changing the draft revision.
        static_cast<void>(mRecovery->CheckpointNow(true));
        if (writeError.isEmpty() == false)
        {
            mStatus->setText(writeError);
            Q_EMIT DocumentChanged();
            return false;
        }
        mStatus->setText(wasBuiltIn == true && status == RenderGraphDocumentStatus::Conflict
                             ? QStringLiteral("%1/ already holds render-graph files; nothing was written. Open "
                                              "its graph with Open Graph... instead.")
                                   .arg(PROJECT_RENDER_GRAPH_DIRECTORY)
                             : DescribeStatus(status));
        Q_EMIT DocumentChanged();
        return false;
    }
    // The graph save created the files of new scripts; their edited text goes over it.
    QString scriptError;
    const bool hasSavedScripts = mScriptsOrNull->GetSources().Save(scriptError);
    renderTree();
    renderStatus();
    if (hasSavedScripts == false)
    {
        mStatus->setText(scriptError);
        mScriptPanelOrNull->ShowProblem(scriptError);
        Q_EMIT DocumentChanged();
        return false;
    }
    if (wasBuiltIn == true)
    {
        // Say where the copy went; from now on the project's graph replaces the default.
        mStatus->setText(QStringLiteral("Created %1 in the project from the engine default (%2 files). This project "
                                        "now uses it; edits save there.")
                             .arg(QDir(mProjectRoot).relativeFilePath(mDocument.GetPackageRoot()))
                             .arg(saved.size()));
    }
    if (formatWarning.isEmpty() == false)
    {
        mStatus->setText(wasBuiltIn == true ? mStatus->text() + QLatin1Char(' ') + formatWarning : formatWarning);
    }
    Q_EMIT DocumentChanged();
    scheduleLiveBuild();
    return true;
}

bool RendererWorkspace::CanUndo() const
{
    return mDocument.CanUndo();
}

bool RendererWorkspace::CanRedo() const
{
    return mDocument.CanRedo();
}

void RendererWorkspace::Undo()
{
    if (mDocument.Undo() == true)
    {
        restoreSourceHistory();
    }
}

void RendererWorkspace::Redo()
{
    if (mDocument.Redo() == true)
    {
        restoreSourceHistory();
    }
}

bool RendererWorkspace::JumpToHistory(foundation::int32 cursor)
{
    if (cursor < 0 || mDocument.JumpToHistory(static_cast<foundation::usize>(cursor)) == false)
    {
        return false;
    }
    restoreSourceHistory();
    return true;
}

void RendererWorkspace::restoreSourceHistory(bool shouldFocusSource)
{
    mSourceEditDebounce.stop();
    mSourceController->BreakUndoGroup();
    const RenderGraphNodeSelection selection = mDocument.GetHistoryNodeSelection();
    if (selection.File.isEmpty() == false)
    {
        mSelectedFile = selection.File;
        mSelectedConfiguration = selection.Configuration;
        mSelectedNode = selection.Node;
        mSelectedNodes = selection.Node.isEmpty() == true ? QStringList{} : QStringList{selection.Node};
    }
    const RenderGraphTextState state = mDocument.GetHistoryTextState();
    if (state.File.isEmpty() == false)
    {
        const QSignalBlocker blocker(mSourceFile);
        mSourceFile->setCurrentText(state.File);
    }
    documentEdited(RenderGraphDocumentStatus::Ok);
    if (IsRenderGraphShaderSource(state.File) == true)
    {
        // Undo and Redo of shader text update Live Preview like typing does.
        mLiveBuild.ScheduleDraft();
    }
    if (state.File.isEmpty() == false && mShaderCodeArea.isNull() == false)
    {
        if (shouldFocusSource == true)
        {
            restoreGraphCodeSelection(state);
        }
        return;
    }
    if (state.File.isEmpty() == false)
    {
        mSourceController->RestoreSelection(state.Selection);
        if (shouldFocusSource == true)
        {
            mViews->setCurrentIndex(SOURCE_VIEW);
            mSource->setFocus();
        }
    }
}

bool RendererWorkspace::startJob(const QString& action,
                                 const QStringList& arguments,
                                 bool shouldCaptureSnapshot,
                                 bool shouldPreview,
                                 RenderGraphSource source,
                                 const RenderGraphDocument* snapshotOrNull)
{
    if ((snapshotOrNull == nullptr && mDocument.IsLoaded() == false) || mProjectRoot.isEmpty() == true ||
        IsJobActive() == true)
    {
        return false;
    }
    if (shouldCaptureSnapshot == true && source == RenderGraphSource::Draft && ReloadSourcesFromDisk() == false)
    {
        return false;
    }
    RenderGraphJobRequest request;
    request.Request = ++mNextRequest;
    request.ProjectEpoch = mEpoch;
    request.Revision = mDocument.GetRevision(source);
    request.DraftRevision = mDocument.GetRevision();
    request.Action = action;
    request.ShouldPreview = shouldPreview;
    request.Source = source;
    request.InputIdentity = getBuildIdentity(source);
    if (shouldCaptureSnapshot == true)
    {
        // Jobs read an immutable source snapshot, never the live package or widgets.
        request.SnapshotDirectory =
            QDir(mProjectRoot)
                .filePath(QStringLiteral("out/render-graph/drafts/%1-%2").arg(mEpoch).arg(request.Request));
        QDir(request.SnapshotDirectory).removeRecursively();
        if (QDir().mkpath(request.SnapshotDirectory) == false ||
            (snapshotOrNull == nullptr ? mDocument : *snapshotOrNull)
                    .WriteSnapshot(request.SnapshotDirectory, source) != RenderGraphDocumentStatus::Ok)
        {
            QDir(request.SnapshotDirectory).removeRecursively();
            mStatus->setText(QStringLiteral("The source snapshot could not be written under out/render-graph."));
            return false;
        }
    }
    for (const QString& argument : arguments)
    {
        request.Arguments.append(QString(argument).replace(QStringLiteral("{snapshot}"), request.SnapshotDirectory));
    }
    if (shouldPreview == true)
    {
        if (mQueuedGraphEdit.CandidateId != 0 && request.InputIdentity == mQueuedGraphEditInput)
        {
            EndViewportTrace(mQueuedGraphEditStage);
            request.EditTrace = mQueuedGraphEdit;
            mQueuedGraphEdit = {};
            mQueuedGraphEditInput.clear();
        }
        else
        {
            request.EditTrace = BeginGraphEditTrace();
        }
    }
    if (mJob.Start(mTooling, request) == false)
    {
        QDir(request.SnapshotDirectory).removeRecursively();
        EndViewportTrace(request.EditTrace.Lifetime, "shader tool unavailable");
        mStatus->setText(QStringLiteral("The render-graph tool is unavailable from this editor's tooling root."));
        return false;
    }
    setProblem(mBuildProblem, {});
    mLiveBuild.SetBusy(true);
    mActiveRequest = request.Request;
    mStatus->setText(
        QStringLiteral("Running render-graph %1 on %2 revision %3...")
            .arg(action, source == RenderGraphSource::Saved ? QStringLiteral("saved") : QStringLiteral("draft"))
            .arg(request.Revision));
    renderStatus();
    return true;
}

bool RendererWorkspace::Validate()
{
    QStringList arguments{QStringLiteral("{snapshot}/") + mDocument.GetRootGraph(),
                          QStringLiteral("--root"),
                          QStringLiteral("{snapshot}")};
    if (mConfiguration->currentText() != DEFAULT_CONFIGURATION && mConfiguration->currentText().isEmpty() == false)
    {
        arguments += {QStringLiteral("--configuration"), mConfiguration->currentText()};
    }
    return startJob(QStringLiteral("dump"), arguments, true);
}

bool RendererWorkspace::Build()
{
    return startBuild(false);
}

bool RendererWorkspace::BuildAndPreview()
{
    return buildAndPreview(RenderGraphSource::Draft, PreviewTrigger::Explicit);
}

bool RendererWorkspace::canPreviewDocument()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mBindingOrNull->Refresh();
    if (mBindingOrNull->IsPending() == true || mBindingOrNull->Matches(mDocument, GetConfiguration()) == false)
    {
        mStatus->setText(
            QStringLiteral("Choose this graph and configuration in the World viewport first. "
                           "If unavailable, edit ludus.rendering.json. Source editing remains available."));
        return false;
    }
#endif
    return true;
}

bool RendererWorkspace::buildAndPreview(RenderGraphSource source, PreviewTrigger trigger)
{
    if (canPreviewDocument() == false)
    {
        return false;
    }
    prepareDefaultPreview();
    // The unedited default already has a generation built with the editor: no tools needed.
    if (mDocument.IsBuiltIn() == true && (source == RenderGraphSource::Saved || mDocument.IsDirty() == false) &&
        GetDefaultRenderGraphRuntime().isEmpty() == false && mPreviewOrNull != nullptr)
    {
        // Explicit draft previews also acknowledge the saved version, so the automatic
        // lane does not immediately replace them with an older saved build.
        mLiveBuild.MarkRequested(getBuildIdentity(RenderGraphSource::Saved));
        mLiveBuild.MarkDraftRequested(getBuildIdentity(RenderGraphSource::Draft));
        // Opening a World already loaded this generation. Loading it again would draw every shadow map once more.
        if (trigger == PreviewTrigger::Automatic && keepDefaultPreview(source) == true)
        {
            return true;
        }
        return PreviewRuntime(source);
    }
    if (startBuild(true, source) == false)
    {
        if (mHasPendingWorkerBuild == false)
        {
            setProblem(mBuildProblem, mSourceProblem.isEmpty() == true ? mStatus->text() : QString());
        }
        return false;
    }
    mLiveBuild.MarkRequested(getBuildIdentity(RenderGraphSource::Saved));
    if (source == RenderGraphSource::Draft)
    {
        // The draft lane skips these bytes until the next edit.
        mLiveBuild.MarkDraftRequested(getBuildIdentity(RenderGraphSource::Draft));
    }
    return true;
}

bool RendererWorkspace::keepDefaultPreview(RenderGraphSource source)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const QString runtime = GetDefaultRenderGraphRuntime();
    if (mPreviewOrNull->IsLoadingOrDrawing(runtime, runtime) == false)
    {
        return false;
    }
    mIsDefaultPreview = true;
    mPreviewInputIdentity = getBuildIdentity(source);
    mPreviewSourceVersion = source;
    setProblem(mBuildProblem, {});
    renderPreview();
    mBindingOrNull->ClearBuildProblem();
    return true;
#else
    static_cast<void>(source);
    return false;
#endif
}

bool RendererWorkspace::CanBuild() const
{
    return mDocument.IsLoaded() == true && IsJobActive() == false;
}

bool RendererWorkspace::IsRenderProblemInErrorList() const
{
    // MainWindow lists the activation failure as a RenderPreview error; other problems stay in the status line.
    return (mActivationProblem.isEmpty() == false && GetRenderProblem() == mActivationProblem) ||
           (mUniformProblem.isEmpty() == false && GetRenderProblem() == mUniformProblem);
}
QString RendererWorkspace::GetRenderProblem() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mBindingOrNull != nullptr && mBindingOrNull->GetProblem().isEmpty() == false)
    {
        return mBindingOrNull->GetProblem();
    }
#endif
    if (mSourceProblem.isEmpty() == false)
    {
        return mSourceProblem;
    }
    if (mActivationProblem.isEmpty() == false)
    {
        return mActivationProblem;
    }
    if (mUniformProblem.isEmpty() == false)
    {
        return mUniformProblem;
    }
    return mExtractionProblem.isEmpty() == false ? mExtractionProblem : mBuildProblem;
}
QString RendererWorkspace::GetScenePreparationProblem() const
{
    // A problem of the scene before the current one says nothing about the scene now being prepared.
    const bool hasCurrentExtractionProblem =
        mExtractionProblem.isEmpty() == false &&
        (mPreviewSourceOrNull == nullptr ||
         mPreviewSourceOrNull->GetWorldRevision() == mExtractionProblemWorldRevision);
    if (hasCurrentExtractionProblem == true)
    {
        return mExtractionProblem;
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsWorldRenderingEnabled == true && mPreviewOrNull != nullptr)
    {
        const graphics::renderer::RenderGraphActivationReport report = mPreviewOrNull->GetReport();
        if (report.ActiveGeneration != 0)
        {
            return {};
        }
        if (report.Candidate == graphics::renderer::RenderGraphCandidateState::Failed ||
            report.Candidate == graphics::renderer::RenderGraphCandidateState::RestartRequired)
        {
            return mPreviewOrNull->GetDisplayStatus();
        }
        // A decoded or staged runtime needs the World viewport's device before it can draw.
        // Diagnostics from newer source builds must not prevent that runtime from preparing.
        // Detaching the default keeps its package request; Attach reloads it on the next device.
        if (mPreviewOrNull->GetTargetSize().isEmpty() == false ||
            (mIsDefaultPreview == true && mPreviewOrNull->IsAttached() == false))
        {
            return {};
        }
    }
#endif
    // An extraction problem still set here belongs to an earlier scene; report the build problem behind it.
    const QString problem = GetRenderProblem();
    return mExtractionProblem.isEmpty() == false && problem == mExtractionProblem ? mBuildProblem : problem;
}
void RendererWorkspace::prepareDefaultPreview()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsWorldRenderingEnabled == false || mProjectRoot.isEmpty() == true || mPreviewOrNull == nullptr ||
        mBindingOrNull->IsBound() == true || mPreviewOrNull->GetTargetSize().isEmpty() == false)
    {
        return;
    }
    const QString runtime = GetDefaultRenderGraphRuntime();
    if (runtime.isEmpty() == true)
    {
        return;
    }
    // Bootstrap the producer without changing the authored document or invoking shader tools.
    // A failed project build leaves this generation rendering the latest World extraction.
    mIsDefaultPreview = true;
    mPreviewInputIdentity.clear();
    const RenderGraphPreviewLoad loaded = mPreviewOrNull->Load(runtime, GetDefaultRenderGraphRuntime());
    if (loaded != RenderGraphPreviewLoad::Waiting && loaded != RenderGraphPreviewLoad::Staged)
    {
        mIsDefaultPreview = false;
        setProblem(mBuildProblem, mPreviewOrNull->GetDisplayStatus());
    }
#endif
}
void RendererWorkspace::refreshRenderWarning(const RenderScene& scene)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // Cheap per-tick identity: the draft revision covers the root's default configuration and every placement source.
    const QByteArray identity =
        scene.Identity + '\n' + mDocument.GetPackageRoot().toUtf8() + '\n' + mDocument.GetRootGraph().toUtf8() + '\n' +
        mConfiguration->currentText().toUtf8() + '\n' + QByteArray::number(mDocument.GetRevision()) + '\n' +
        (mIsDefaultPreview == true ? '1' : '0') + '\n' + DescribeWorldFeatureIdentity(mPreviewOrNull);
    if (identity == mRenderWarningIdentity)
    {
        return;
    }
    mRenderWarningIdentity = identity;
    const QString configuration = mConfiguration->currentText() == DEFAULT_CONFIGURATION
                                      ? QJsonDocument::fromJson(mDocument.GetDraft(mDocument.GetRootGraph()))
                                            .object()
                                            .value(QStringLiteral("default"))
                                            .toString()
                                      : mConfiguration->currentText();
    QString warning;
    // The engine default renderer fallback does not run the project route.
    const bool isLuminaireRoute = scene.Identity.isEmpty() == false && mIsDefaultPreview == false &&
                                  IsRenderGraphLuminaireRoute(mDocument, configuration) == true;
    if (isLuminaireRoute == true)
    {
        // The camera only places a repair, which MakeRenderWarningRepair fits when the user asks for it.
        warning = DescribeRenderGraphLuminaireCoverage(
                      SummarizeRenderGraphLuminaireWorld(scene, scene.LuminaireBinding.isEmpty() == false, nullptr))
                      .Warning;
    }
    mIsLuminaireWarning = isLuminaireRoute == true && warning.isEmpty() == false;
    // The luminaire route ignores the World's lights, so only other routes report a World without light.
    mWorldLighting = isLuminaireRoute == true || scene.Identity.isEmpty() == true
                         ? WorldLightingCoverage{}
                         : DescribeWorldLighting(SummarizeWorldLighting(scene, scene.LightBinding.isEmpty() == false));
    if (isLuminaireRoute == false)
    {
        warning = mWorldLighting.Warning;
    }
    // The drawing graph reports the omission once it accepts the extraction, which the identity above follows.
    mUnrenderedWorldFeatures = mPreviewOrNull != nullptr ? mPreviewOrNull->GetUnrenderedWorldFeatures() : 0;
    refreshWorldFeatures();
    const QString omittedFeatureWarning =
        mPreviewOrNull != nullptr ? mPreviewOrNull->GetWorldFeatureWarning() : QString{};
    if (warning != mRenderWarning || omittedFeatureWarning != mOmittedFeatureWarning)
    {
        mRenderWarning = warning;
        mOmittedFeatureWarning = omittedFeatureWarning;
        mOmittedFeatureSummary = omittedFeatureWarning.isEmpty() == true
                                     ? QString()
                                     : SummarizeUnrenderedWorldFeatures(mUnrenderedWorldFeatures);
        Q_EMIT RenderProblemChanged();
    }
#else
    static_cast<void>(scene);
#endif
}
void RendererWorkspace::refreshWorldFeatures()
{
    for (usize index = 0; index < renderer::WORLD_FEATURE_COUNT; ++index)
    {
        const renderer::WorldFeature feature = static_cast<renderer::WorldFeature>(index);
        const renderer::WorldFeatureDescription description = renderer::DescribeWorldFeature(feature);
        renderer::WorldFeatureSupport support = renderer::WorldFeatureSupport::NotRendered;
        bool hasGraph = false;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        hasGraph = mPreviewOrNull != nullptr && mPreviewOrNull->GetWorldFeatureSupport(feature, support) == true;
#endif
        const bool isMissing = (mUnrenderedWorldFeatures & renderer::GetWorldFeatureBit(feature)) != 0;
        const QString supportText = hasGraph == true ? QString::fromUtf8(renderer::DescribeWorldFeatureSupport(support))
                                                     : QStringLiteral("No drawing graph");
        QString supportHelp = support == renderer::WorldFeatureSupport::Approximated
                                  ? QString::fromUtf8(description.Approximation)
                              : support == renderer::WorldFeatureSupport::NotRendered
                                  ? QString::fromUtf8(description.Omission)
                                  : QStringLiteral("The graph composes this feature like the engine's default "
                                                   "raster graph.");
        // A feature this World uses but the graph leaves out is marked with the warning icon, which the support
        // cell's tooltip and accessible text put into words.
        if (isMissing == true)
        {
            supportHelp = QStringLiteral("This World uses it. ") + supportHelp;
        }
        const StaticArray<QString, WORLD_FEATURE_COLUMN_COUNT> cells{{QString::fromUtf8(description.Name),
                                                                      supportText,
                                                                      QString::fromUtf8(description.Function),
                                                                      QString::fromUtf8(description.Callback)}};
        for (usize column = 0; column < cells.GetSize(); ++column)
        {
            QTableWidgetItem* itemOrNull = mWorldFeatures->item(static_cast<int>(index), static_cast<int>(column));
            if (itemOrNull == nullptr)
            {
                itemOrNull = new QTableWidgetItem;
                mWorldFeatures->setItem(static_cast<int>(index), static_cast<int>(column), itemOrNull);
            }
            itemOrNull->setText(cells[column]);
            itemOrNull->setToolTip(column == WORLD_FEATURE_SUPPORT_COLUMN ? supportHelp : cells[column]);
            if (column == WORLD_FEATURE_SUPPORT_COLUMN)
            {
                itemOrNull->setIcon(isMissing == true ? GetEditorIcon(EditorIcon::Warning) : QIcon());
                itemOrNull->setData(Qt::AccessibleTextRole,
                                    isMissing == true ? cells[column] + QStringLiteral(", this World uses it")
                                                      : cells[column]);
            }
        }
    }
    refreshWorldFeatureDetail();
}
void RendererWorkspace::refreshWorldFeatureDetail()
{
    const int row = std::max(mWorldFeatures->currentRow(), 0);
    const renderer::WorldFeatureDescription description =
        renderer::DescribeWorldFeature(static_cast<renderer::WorldFeature>(row));
    const QString name = QString::fromUtf8(description.Name);
    const QString help = QString::fromUtf8(description.Callback);
    mWorldFeatureDetail->setText(
        *description.Function == '\0'
            ? QStringLiteral("%1. %2").arg(name, help)
            : QStringLiteral("%1: call %2. %3").arg(name, QString::fromUtf8(description.Function), help));
}
void RendererWorkspace::RevealWorldFeatures()
{
    int row = 0;
    for (usize index = 0; index < renderer::WORLD_FEATURE_COUNT; ++index)
    {
        if ((mUnrenderedWorldFeatures & renderer::GetWorldFeatureBit(static_cast<renderer::WorldFeature>(index))) != 0)
        {
            row = static_cast<int>(index);
            break;
        }
    }
    mWorldFeatures->selectRow(row);
    mWorldFeatures->scrollToItem(mWorldFeatures->item(row, 0));
    mWorldFeatures->setFocus(Qt::OtherFocusReason);
}
WorldLightingCoverage RendererWorkspace::MakeWorldLightingRepair() const
{
    return mIsLuminaireWarning == true ? WorldLightingCoverage{} : mWorldLighting;
}
RenderGraphUniformRepair RendererWorkspace::MakeUniformRepair() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return mPreviewOrNull != nullptr ? mPreviewOrNull->GetUniformRepair() : RenderGraphUniformRepair{};
#else
    return {};
#endif
}
bool RendererWorkspace::RestageAfterUniformRepair(const RenderGraphUniformRepair& repair)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return repair.ShouldRestage == true && PreviewRuntime(mPreviewSourceVersion) == true;
#else
    static_cast<void>(repair);
    return false;
#endif
}
RenderGraphLuminaireCoverage RendererWorkspace::MakeRenderWarningRepair() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsLuminaireWarning == false || mPreviewSourceOrNull == nullptr)
    {
        return {};
    }
    const RenderScene& scene = mPreviewSourceOrNull->Scene();
    const gameplay::camera::CameraPose& pose = mPreviewSourceOrNull->GetVisibleCameraSample().Pose;
    RenderGraphLuminaireView view;
    view.EyeWorld = {static_cast<foundation::float32>(pose.Position.X),
                     static_cast<foundation::float32>(pose.Position.Y),
                     static_cast<foundation::float32>(pose.Position.Z)};
    view.ForwardWorld = foundation::math::Rotate(pose.Orientation, {0, 0, -1});
    return DescribeRenderGraphLuminaireCoverage(
        SummarizeRenderGraphLuminaireWorld(scene, scene.LuminaireBinding.isEmpty() == false, &view));
#else
    return {};
#endif
}
void RendererWorkspace::setProblem(QString& inoutProblem, const QString& text)
{
    if (inoutProblem != text)
    {
        inoutProblem = text;
        renderStatus();
        Q_EMIT RenderProblemChanged();
    }
}
void RendererWorkspace::setExtractionProblem(const QString& text)
{
    const uint64 worldRevision = mPreviewSourceOrNull != nullptr ? mPreviewSourceOrNull->GetWorldRevision() : 0;
    // The same text for another scene is a new failure: an operation waiting for that scene needs its signal.
    const bool isRepeatedForNewScene =
        text.isEmpty() == false && mExtractionProblem == text && mExtractionProblemWorldRevision != worldRevision;
    mExtractionProblemWorldRevision = worldRevision;
    setProblem(mExtractionProblem, text);
    if (isRepeatedForNewScene == true)
    {
        Q_EMIT RenderProblemChanged();
    }
}
void RendererWorkspace::queueGraphEditTrace(RenderGraphSource source)
{
    EndViewportTrace(mQueuedGraphEditStage, "superseded before build");
    EndViewportTrace(mQueuedGraphEdit.Lifetime, "superseded before build");
    mQueuedGraphEdit = BeginGraphEditTrace();
    mQueuedGraphEditInput = mQueuedGraphEdit.CandidateId != 0 ? getBuildIdentity(source) : QByteArray{};
    mQueuedGraphEditStage = BeginGraphEditStage(mQueuedGraphEdit, "Await preview build request");
}

void RendererWorkspace::sourceTextEdited(const QString& file, bool isAdjustingLiteral)
{
    if (IsRenderGraphShaderSource(file) == true)
    {
        queueGraphEditTrace(RenderGraphSource::Draft);
        // Live Preview builds the draft once typing pauses, and follows a scrub or color picker
        // while it runs (code editor M7).
        mLiveBuild.ScheduleDraft(isAdjustingLiteral == true ? RenderGraphDraftTiming::Gesture
                                                            : RenderGraphDraftTiming::Idle);
    }
    mSourceController->Synchronize();
    refreshShaderCodeTabs();
    // History is immediate. Expensive tree/interface/watch refresh stays coalesced.
    mSourceEditDebounce.start();
    if (mIsRenderingWorkspaceVisible == true)
    {
        SetSourceStatus(*mSourceStatus,
                        mIsLivePreviewEnabled == true && IsRenderGraphShaderSource(file) == true
                            ? QStringLiteral("Unsaved · Live Preview builds when you pause.")
                            : QStringLiteral("Unsaved · Use Build & Preview."));
    }
    else
    {
        SetSourceStatus(*mSourceStatus,
                        (mIsLivePreviewEnabled == true && IsRenderGraphShaderSource(file) == true
                             ? QStringLiteral("Draft r%1 · Unsaved · Live Preview builds it when you pause. Preview "
                                              "retained until the build is Ready.")
                             : QStringLiteral("Draft r%1 · Unsaved · Save publishes files. Preview retained."))
                            .arg(mDocument.GetRevision()));
    }
    Q_EMIT CommandsChanged();
}

void RendererWorkspace::buildLiveDraft()
{
    if (mIsLivePreviewEnabled == false || mDocument.IsLoaded() == false || mIsRendering == true)
    {
        return;
    }
    if (IsJobActive() == true)
    {
        // Graph creation is not a build; wait for it as for a build.
        mLiveBuild.ScheduleDraft();
        return;
    }
    // The latest Build & Preview or saved build of the same bytes already covers this draft. An
    // older one does not: after an Undo to them, the preview shows the edit that was undone.
    if (mLiveBuild.IsLatestRequest(getBuildIdentity(RenderGraphSource::Draft)) == true)
    {
        return;
    }
    static_cast<void>(buildAndPreview(RenderGraphSource::Draft, PreviewTrigger::Automatic));
}

bool RendererWorkspace::hasUnsavedShaderDraft() const
{
    for (const QString& file : mDocument.GetFiles())
    {
        if (IsRenderGraphShaderSource(file) == true && mDocument.GetDraft(file) != mDocument.GetSaved(file))
        {
            return true;
        }
    }
    return false;
}

void RendererWorkspace::applySourceEdit()
{
    mSourceEditDebounce.stop();
    documentEdited(RenderGraphDocumentStatus::Ok);
}
void RendererWorkspace::EnableWorldRendering()
{
    mIsWorldRenderingEnabled = true;
    prepareDefaultPreview();
    mSourceWatch.SetDocument(mDocument, mProjectRoot);
    SetLivePreview(true);
}
void RendererWorkspace::refreshWatchedSources()
{
    if (mHasPendingSourceChange == false || IsJobActive() == true)
    {
        return;
    }
    mHasPendingSourceChange = false;
    if (mSourceEditDebounce.isActive() == true)
    {
        // Flush only the coalesced presentation refresh; text already belongs to the draft.
        applySourceEdit();
    }
    if (mDocument.IsLoaded() == false || mDocument.IsBuiltIn() == true)
    {
        if (ResolveProjectRenderGraph(mProjectRoot).isEmpty() == false)
        {
            static_cast<void>(openProjectGraph());
        }
    }
    else
    {
        if (ReloadSourcesFromDisk() == true)
        {
            setProblem(mSourceProblem, {});
            scheduleLiveBuild(true);
        }
        else
        {
            setProblem(mSourceProblem, mStatus->text());
        }
    }
    mSourceWatch.SetDocument(mDocument, mProjectRoot);
}
QStringList RendererWorkspace::GetConfigurations() const
{
    QStringList configurations;
    for (int32 i = 0; i < mConfiguration->count(); ++i)
    {
        const QString configuration = mConfiguration->itemText(i);
        if (configuration != DEFAULT_CONFIGURATION)
        {
            configurations.append(configuration);
        }
    }
    return configurations;
}
QString RendererWorkspace::GetConfiguration() const
{
    if (mConfiguration->currentText() == DEFAULT_CONFIGURATION)
    {
        QJsonObject graph;
        if (mDocument.GetGraph(mDocument.GetRootGraph(), graph) == true)
        {
            return graph.value(QStringLiteral("default")).toString();
        }
    }
    return mConfiguration->currentText();
}
void RendererWorkspace::SetConfiguration(const QString& configuration)
{
    if (mConfiguration->findText(configuration) >= 0)
    {
        mConfiguration->setCurrentText(configuration);
    }
}
void RendererWorkspace::SetWorkerSocket(const QString& endpoint)
{
    mBuildSettings.WorkerSocket = endpoint;
}

bool RendererWorkspace::startBuild(bool shouldPreview, RenderGraphSource source)
{
    if (source == RenderGraphSource::Draft)
    {
        if (ReloadSourcesFromDisk() == false)
        {
            return false;
        }
        const foundation::uint64 revision = mDocument.GetRevision();
        QString error;
        if (mDocument.PrepareTechniques(error) != RenderGraphDocumentStatus::Ok)
        {
            mStatus->setText(error);
            return false;
        }
        if (mDocument.GetRevision() != revision)
        {
            documentEdited(RenderGraphDocumentStatus::Ok);
        }
    }
    if (mDocument.GetFiles(source).contains(manifestFile()) == false)
    {
        mStatus->setText(
            QStringLiteral("Create %1 with `ludus render-graph new-build` before building.").arg(manifestFile()));
        return false;
    }
    const QString build = buildDirectory();
    if (build.isEmpty() == true)
    {
        mStatus->setText(DescribePackageOutsideProject());
        return false;
    }
    const bool shouldOverride = mBuildSettings.ShouldOverrideTools;
    const RenderGraphBuildTools& tools = mBuildSettings.Tools;
    if (shouldOverride == true &&
        (tools.Helper.trimmed().isEmpty() == true || tools.Compiler.trimmed().isEmpty() == true))
    {
        mStatus->setText(QStringLiteral("Supply both advanced overrides in Tools > Options > Render Graph, or turn "
                                        "off Override detected shader tools to use the project's SDK automatically."));
        return false;
    }
    QStringList arguments{QStringLiteral("{snapshot}/") + manifestFile(),
                          build,
                          QStringLiteral("--root"),
                          QStringLiteral("{snapshot}")};
    appendBuildToolArguments(arguments);
    QString endpoint = mBuildSettings.WorkerSocket;
    if (endpoint.isEmpty() == true)
    {
        endpoint = qEnvironmentVariable("LUDUS_SHADER_WORKER_SOCKET");
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsWorldRenderingEnabled == true && shouldOverride == false && endpoint.isEmpty() == true)
    {
        endpoint = mWorkerOrNull->Prepare();
        if (endpoint.isEmpty() == true)
        {
            const QString error = mWorkerOrNull->GetError();
            mHasPendingWorkerBuild = mWorkerOrNull->GetState() == RenderGraphWorkerState::Starting;
            if (mHasPendingWorkerBuild == true && shouldPreview == true)
            {
                if (mQueuedGraphEdit.CandidateId == 0)
                {
                    queueGraphEditTrace(source);
                }
                EndViewportTrace(mWorkerStartupTrace, "superseded worker wait");
                mWorkerStartupTrace = BeginGraphEditStage(mQueuedGraphEdit, "Start shader worker");
            }
            mShouldPreviewAfterWorker = shouldPreview;
            mSourceAfterWorker = source;
            mStatus->setText(error.isEmpty() == true ? QStringLiteral("Starting shader compiler…") : error);
            if (error.isEmpty() == false)
            {
                Q_EMIT JobFinished();
            }
            return false;
        }
    }
#endif
    if (endpoint.isEmpty() == false)
    {
        arguments += {QStringLiteral("--worker-socket"), endpoint};
    }
    if (shouldPreview == true)
    {
        const QString configuration = GetConfiguration();
        arguments += {QStringLiteral("--runtime-package"),
                      GetRuntimePackagePath(),
                      QStringLiteral("--configuration"),
                      configuration};
    }
    return startJob(QStringLiteral("build"), arguments, true, shouldPreview, source);
}

void RendererWorkspace::appendShaderToolArguments(QStringList& inoutArguments) const
{
    const bool shouldOverride = mBuildSettings.ShouldOverrideTools;
    const RenderGraphBuildTools& tools = mBuildSettings.Tools;
    if (shouldOverride == true)
    {
        inoutArguments += {QStringLiteral("--helper"), tools.Helper, QStringLiteral("--compiler"), tools.Compiler};
    }
    else
    {
        inoutArguments +=
            {QStringLiteral("--project"), mProjectRoot, QStringLiteral("--tooling-root"), mTooling.ToolingRoot};
    }
}

void RendererWorkspace::appendBuildToolArguments(QStringList& inoutArguments) const
{
    appendShaderToolArguments(inoutArguments);
    const bool shouldOverride = mBuildSettings.ShouldOverrideTools;
    const RenderGraphBuildTools& tools = mBuildSettings.Tools;
    if (shouldOverride == true && tools.Validator.isEmpty() == false)
    {
        inoutArguments += {QStringLiteral("--validator"), tools.Validator};
    }
    if (shouldOverride == true && tools.SpirvCross.isEmpty() == false)
    {
        inoutArguments += {QStringLiteral("--spirv-cross"), tools.SpirvCross};
    }
}

bool RendererWorkspace::BeginRayPathCapture(const QString& node)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mRayPathsOrNull == nullptr || canPreviewDocument() == false || mPreviewOrNull->CanCaptureTarget() == false)
    {
        return false;
    }
    QJsonObject graph;
    static_cast<void>(mDocument.GetGraph(mCanvas->GetFile(), graph));
    const RayPathTarget target{graph.value(QStringLiteral("id")).toString(), node};
    if (mRayPathsOrNull->Begin(target) == false)
    {
        mStatus->setText(mRayPathsOrNull->GetStatus());
        return false;
    }
    mStatus->setText(mRayPathsOrNull->GetStatus());
    return true;
#else
    static_cast<void>(node);
    return false;
#endif
}

QString RendererWorkspace::captureBuildDirectory() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mBindingOrNull->IsBound() == true)
    {
        const QString runtime = mPreviewOrNull->GetActivePackagePath();
        if (mBindingOrNull->IsCurrent() == false || mPreviewOrNull->CanCaptureTarget() == false ||
            runtime == GetDefaultRenderGraphRuntime())
        {
            return {};
        }
        return QFileInfo(runtime).absoluteDir().filePath(QStringLiteral("build"));
    }
#endif
    return buildDirectory();
}

void RendererWorkspace::startRayPathBuild()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const RayPathFreeze& freeze = mPreviewOrNull->GetRayPathFreeze();
    const QString build = captureBuildDirectory();
    const QString generation = build.isEmpty() == true
                                   ? QString{}
                                   : QDir(build).filePath(QStringLiteral("generations/") +
                                                          QString::fromLatin1(freeze.GenerationIdentity.toHex()));
    // The capture variant is compiled from the drawing generation's own saved sources, never newer edits.
    if (generation.isEmpty() == true || QFileInfo(generation).isDir() == false)
    {
        mRayPathsOrNull->RejectBuild(QStringLiteral("The drawing generation has no build package in this project, as "
                                                    "for the prebuilt engine default. Build & Preview the project's "
                                                    "graph, then capture again."));
        return;
    }
    if (IsJobActive() == true)
    {
        mRayPathsOrNull->RejectBuild(QStringLiteral("Another render-graph job is running; capture again once it "
                                                    "finishes."));
        return;
    }
    QString name = mDocument.GetRootGraph();
    name.chop(static_cast<qsizetype>(QStringLiteral(".lurender.json").size()));
    mRayPathPackage = QDir::cleanPath(QDir(build).filePath(QStringLiteral("../") + name + QStringLiteral(".lurgrd")));
    const QString configuration =
        mBindingOrNull->IsBound() == true ? mBindingOrNull->GetConfiguration() : GetConfiguration();
    QStringList arguments{generation,
                          QDir::cleanPath(QDir(build).filePath(QStringLiteral("../ray-path-capture"))),
                          mRayPathPackage,
                          QStringLiteral("--configuration"),
                          configuration};
    appendBuildToolArguments(arguments);
    appendWorkerSocketArgument(arguments);
    if (startJob(QStringLiteral("ray-path-capture"), arguments, false) == false)
    {
        mRayPathsOrNull->RejectBuild(mStatus->text());
    }
#endif
}

void RendererWorkspace::appendWorkerSocketArgument(QStringList& inoutArguments)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    QString endpoint = mBuildSettings.WorkerSocket;
    if (endpoint.isEmpty() == true)
    {
        endpoint = qEnvironmentVariable("LUDUS_SHADER_WORKER_SOCKET");
    }
    if (endpoint.isEmpty() == true && mBuildSettings.ShouldOverrideTools == false &&
        mWorkerOrNull->GetState() == RenderGraphWorkerState::Ready)
    {
        endpoint = mWorkerOrNull->Prepare();
    }
    if (endpoint.isEmpty() == false)
    {
        inoutArguments += {QStringLiteral("--worker-socket"), endpoint};
    }
#else
    static_cast<void>(inoutArguments);
#endif
}

void RendererWorkspace::startCaptureProfileBuild(const QByteArray& generationIdentity)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const QString hexIdentity = QString::fromLatin1(generationIdentity.toHex());
    const QString build = captureBuildDirectory();
    const QString generation =
        build.isEmpty() == true ? QString{} : QDir(build).filePath(QStringLiteral("generations/") + hexIdentity);
    // Without saved sources, as for the prebuilt engine default, the runtime package is what can be captured.
    if (generationIdentity.isEmpty() == true || generation.isEmpty() == true || QFileInfo(generation).isDir() == false)
    {
        mCaptureProfileOrNull->AcceptBuild(generationIdentity, {});
        return;
    }
    // A generation's profile is deterministic, so one compiled for this generation is reused.
    const QString profiles = QDir::cleanPath(QDir(build).filePath(QStringLiteral("../capture-profiles")));
    const QString destination = QDir(profiles).filePath(hexIdentity + QStringLiteral(".lurgcp"));
    if (QFileInfo(destination).isFile() == true)
    {
        mCaptureProfileOrNull->AcceptBuild(generationIdentity, destination);
        return;
    }
    if (IsJobActive() == true)
    {
        mCaptureProfileOrNull->RejectBuild(generationIdentity,
                                           QStringLiteral("Another render-graph job is running; capture again once "
                                                          "it finishes to build the capture profile."));
        return;
    }
    if (QDir().mkpath(profiles) == false)
    {
        mCaptureProfileOrNull->RejectBuild(
            generationIdentity,
            QStringLiteral("The capture profile folder %1 cannot be created.").arg(QDir::toNativeSeparators(profiles)));
        return;
    }
    const QString configuration =
        mBindingOrNull->IsBound() == true ? mBindingOrNull->GetConfiguration() : GetConfiguration();
    QStringList arguments{generation,
                          QDir::cleanPath(QDir(build).filePath(QStringLiteral("../capture-profile"))),
                          destination,
                          QStringLiteral("--configuration"),
                          configuration};
    appendBuildToolArguments(arguments);
    appendWorkerSocketArgument(arguments);
    mCaptureProfileIdentity = generationIdentity;
    mCaptureProfilePackage = destination;
    if (startJob(QStringLiteral("capture-profile"), arguments, false) == false)
    {
        mCaptureProfileOrNull->RejectBuild(generationIdentity, mStatus->text());
    }
#else
    static_cast<void>(generationIdentity);
#endif
}

void RendererWorkspace::finishCaptureProfileBuild(const RenderGraphJobResult& result)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (result.IsSuccessful == false)
    {
        mCaptureProfileOrNull->RejectBuild(mCaptureProfileIdentity,
                                           result.IsCancelled == true
                                               ? QStringLiteral("The capture profile build was cancelled.")
                                               : QStringLiteral("%1: %2").arg(result.Code, result.Message));
        return;
    }
    // A null profile means the graph declares no larger capture budget: the runtime package captures it.
    if (result.Payload.value(QStringLiteral("capture_profile")).isNull() == true)
    {
        mCaptureProfileOrNull->AcceptBuild(mCaptureProfileIdentity, {});
        return;
    }
    // Profiles of earlier generations are never drawn again; keep only this one and its resource names.
    const QFileInfo profile(mCaptureProfilePackage);
    for (const QFileInfo& entry : profile.dir().entryInfoList(QDir::Files))
    {
        if (entry.fileName().startsWith(profile.completeBaseName()) == false)
        {
            QFile::remove(entry.filePath());
        }
    }
    mCaptureProfileOrNull->AcceptBuild(mCaptureProfileIdentity, mCaptureProfilePackage);
#else
    static_cast<void>(result);
#endif
}

QVector<RenderGraphCaptureTarget> RendererWorkspace::GetCaptureTargets() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mDocument.IsLoaded() == false)
    {
        return {};
    }
    if (mBindingOrNull->IsCurrent() == false || mBindingOrNull->Matches(mDocument, GetConfiguration()) == false ||
        mPreviewOrNull->CanCaptureTarget() == false)
    {
        return {};
    }
    // Library captures rebuild a generation's saved sources, so list the saved graphs, not drafts.
    RenderGraphSourceBytes graphs;
    for (const QString& file : mDocument.GetFiles(RenderGraphSource::Saved))
    {
        graphs.insert(file, mDocument.GetSaved(file));
    }
    return ListCaptureTargets(graphs, mDocument.GetRootGraph());
#else
    return {};
#endif
}

namespace
{
void AppendRootTargets(QVector<RenderGraphCaptureTarget>& inoutTargets,
                       const QString& folder,
                       const QString& root,
                       const QByteArray& bytes)
{
    const QJsonObject graph = QJsonDocument::fromJson(bytes).object();
    const QString graphId = graph.value(QStringLiteral("id")).toString();
    for (const QJsonValueConstRef value : graph.value(QStringLiteral("configurations")).toArray())
    {
        const QJsonObject configuration = value.toObject();
        const QString name = configuration.value(QStringLiteral("id")).toString();
        inoutTargets.append({root, name, {}, true, folder});
        for (const QJsonValueConstRef nodeValue : configuration.value(QStringLiteral("nodes")).toArray())
        {
            const QJsonObject node = nodeValue.toObject();
            if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Export") &&
                node.value(QStringLiteral("type")).toString() == QStringLiteral("ColorTexture"))
            {
                inoutTargets.append({root,
                                     name,
                                     graphId + QLatin1Char('/') + node.value(QStringLiteral("id")).toString(),
                                     true,
                                     folder});
            }
        }
    }
}

QByteArray
LoadSavedCapture(const QString& project, const RenderGraphCaptureTarget& target, RenderGraphDocument& outDocument)
{
    const QString folder = QDir(project).filePath(target.ProjectFolder);
    if (project.isEmpty() == true || target.IsRootConfiguration == false ||
        target.Library != DEFAULT_RENDER_GRAPH_ROOT || QDir::isRelativePath(target.ProjectFolder) == false ||
        QDir::cleanPath(target.ProjectFolder) != target.ProjectFolder ||
        ProjectFiles::IsProjectFile(project, QDir(folder).filePath(target.Library)) == false ||
        outDocument.Load(folder, target.Library) != RenderGraphDocumentStatus::Ok)
    {
        return {};
    }
    return ComputeRenderGraphBuildIdentity(outDocument, target.Configuration, RenderGraphSource::Saved);
}
} // namespace

QByteArray RendererWorkspace::GetSavedCaptureIdentity(const RenderGraphCaptureTarget& target) const
{
    RenderGraphDocument document;
    return LoadSavedCapture(mProjectRoot, target, document);
}

QVector<RenderGraphCaptureTarget> RendererWorkspace::GetComparisonTargets() const
{
    QVector<RenderGraphCaptureTarget> targets;
    const QString root = mDocument.GetRootGraph();
    QStringList folders;
    if (mProjectRoot.isEmpty() == false)
    {
        const QDir graphs(QDir(mProjectRoot).filePath(QStringLiteral("graphs")));
        for (const QString& name : graphs.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name))
        {
            folders.append(QStringLiteral("graphs/") + name);
        }
    }
    if (mGraphBindingsOrNull != nullptr && mGraphBindingsOrNull->GetProjectRoot() == mProjectRoot)
    {
        for (const GraphBindingRoot& binding : mGraphBindingsOrNull->GetSaved().Graphs)
        {
            const QString folder = QFileInfo(binding.Path).path();
            if (folders.contains(folder) == false)
            {
                folders.append(folder);
            }
        }
    }
    const QString current = QDir(mProjectRoot).relativeFilePath(mDocument.GetPackageRoot());
    if (GetProjectRootGraphPath().isEmpty() == false && folders.contains(current) == false)
    {
        folders.prepend(current);
    }
    if (mDocument.IsLoaded() == true && (root != DEFAULT_RENDER_GRAPH_ROOT || folders.contains(current) == false))
    {
        AppendRootTargets(targets, {}, root, mDocument.GetSaved(root));
    }
    for (const QString& folder : folders)
    {
        const QString path = QDir(mProjectRoot).filePath(folder + QLatin1Char('/') + DEFAULT_RENDER_GRAPH_ROOT);
        QByteArray bytes;
        QString error;
        if (ProjectFiles::Read(mProjectRoot, path, RenderGraphDocument::MAX_FILE_BYTES, bytes, error) == true)
        {
            AppendRootTargets(targets, folder, DEFAULT_RENDER_GRAPH_ROOT, bytes);
        }
    }
    targets.append(GetCaptureTargets());
    return targets;
}

void RendererWorkspace::startLibraryCaptureBuild(const QByteArray& generationIdentity,
                                                 const RenderGraphCaptureTarget& target)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const QString hexIdentity = QString::fromLatin1(generationIdentity.toHex());
    const bool isSaved = target.IsRootConfiguration == true && target.ProjectFolder.isEmpty() == false;
    RenderGraphDocument saved;
    const QString build = isSaved == true
                              ? QDir(mProjectRoot).filePath(QStringLiteral("out/render-graph/comparison/build"))
                              : captureBuildDirectory();
    QString generation;
    if (isSaved == true)
    {
        if (generationIdentity.isEmpty() == true || LoadSavedCapture(mProjectRoot, target, saved) != generationIdentity)
        {
            mLibraryCaptureOrNull->RejectBuild(
                generationIdentity,
                target,
                QStringLiteral("The saved graph changed or could not be read. Check %1 and restart the comparison.")
                    .arg(target.GetLabel()));
            return;
        }
        generation = QStringLiteral("{snapshot}/main.lushader.json");
    }
    else
    {
        generation =
            build.isEmpty() == true ? QString{} : QDir(build).filePath(QStringLiteral("generations/") + hexIdentity);
        // A library capture is compiled from the drawing generation's own saved sources, never newer edits.
        if (generationIdentity.isEmpty() == true || generation.isEmpty() == true ||
            QFileInfo(generation).isDir() == false)
        {
            mLibraryCaptureOrNull->RejectBuild(
                generationIdentity,
                target,
                QStringLiteral("The viewport's graph has no build in this project, as for "
                               "the prebuilt engine default. Choose Build & Preview in the "
                               "Render Graph document, then capture again."));
            return;
        }
    }
    // A library capture is deterministic per generation and target, so one compiled before is reused.
    const QString captures = QDir::cleanPath(QDir(build).filePath(QStringLiteral("../library-captures")));
    const QJsonArray route{target.Library, target.Configuration, target.Output, target.IsRootConfiguration};
    const QByteArray key =
        QCryptographicHash::hash(QJsonDocument(route).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256)
            .toHex();
    const QString name = hexIdentity + QLatin1Char('-') + QString::fromLatin1(key);
    const QString destination = QDir(captures).filePath(name + QStringLiteral(".lurgrt"));
    const QString profile = QDir(captures).filePath(name + QStringLiteral(".lurgcp"));
    if (QFileInfo(destination).isFile() == true)
    {
        mLibraryCaptureOrNull->AcceptBuild(generationIdentity,
                                           target,
                                           destination,
                                           QFileInfo(profile).isFile() == true ? profile : QString{});
        return;
    }
    if (IsJobActive() == true)
    {
        mLibraryCaptureOrNull->RejectBuild(generationIdentity,
                                           target,
                                           QStringLiteral("Another render-graph job is running; capture again once it "
                                                          "finishes to build %1.")
                                               .arg(target.GetLabel()));
        return;
    }
    if (QDir().mkpath(captures) == false)
    {
        mLibraryCaptureOrNull->RejectBuild(
            generationIdentity,
            target,
            QStringLiteral("The library capture folder %1 cannot be created.").arg(QDir::toNativeSeparators(captures)));
        return;
    }
    QStringList arguments{generation,
                          QDir::cleanPath(QDir(build).filePath(QStringLiteral("../library-capture"))),
                          destination,
                          QStringLiteral("--library"),
                          target.Library,
                          QStringLiteral("--library-configuration"),
                          target.Configuration,
                          QStringLiteral("--library-output"),
                          target.Output};
    if (target.IsRootConfiguration == true)
    {
        arguments.append(QStringLiteral("--root-configuration"));
    }
    if (isSaved == true)
    {
        arguments.append(QStringLiteral("--from-manifest"));
    }
    appendBuildToolArguments(arguments);
    appendWorkerSocketArgument(arguments);
    mLibraryCaptureIdentity = generationIdentity;
    mLibraryCaptureTarget = target;
    mLibraryCapturePackage = destination;
    if (startJob(QStringLiteral("capture-library"),
                 arguments,
                 isSaved,
                 false,
                 RenderGraphSource::Saved,
                 isSaved == true ? &saved : nullptr) == false)
    {
        mLibraryCaptureOrNull->RejectBuild(generationIdentity, target, mStatus->text());
    }
#else
    static_cast<void>(generationIdentity);
    static_cast<void>(target);
#endif
}

void RendererWorkspace::finishLibraryCaptureBuild(const RenderGraphJobResult& result)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (result.IsSuccessful == false)
    {
        mLibraryCaptureOrNull->RejectBuild(mLibraryCaptureIdentity,
                                           mLibraryCaptureTarget,
                                           result.IsCancelled == true
                                               ? QStringLiteral("The library capture build was cancelled.")
                                               : QStringLiteral("%1: %2").arg(result.Code, result.Message));
        return;
    }
    // Library captures of earlier generations are never captured again; keep only this generation's.
    const QFileInfo package(mLibraryCapturePackage);
    const QString generation = QString::fromLatin1(mLibraryCaptureIdentity.toHex());
    for (const QFileInfo& entry : package.dir().entryInfoList(QDir::Files))
    {
        if (entry.fileName().startsWith(generation) == false)
        {
            QFile::remove(entry.filePath());
        }
    }
    QString profile;
    if (result.Payload.value(QStringLiteral("capture_profile")).isNull() == false)
    {
        profile = package.dir().filePath(package.completeBaseName() + QStringLiteral(".lurgcp"));
    }
    mLibraryCaptureOrNull->AcceptBuild(mLibraryCaptureIdentity, mLibraryCaptureTarget, mLibraryCapturePackage, profile);
#else
    static_cast<void>(result);
#endif
}

bool RendererWorkspace::CookRuntime()
{
    const QString build = buildDirectory();
    if (build.isEmpty() == true)
    {
        mStatus->setText(DescribePackageOutsideProject());
        return false;
    }
    const QString configuration = mConfiguration->currentText() == DEFAULT_CONFIGURATION
                                      ? QStringLiteral("Default")
                                      : mConfiguration->currentText();
    return startJob(QStringLiteral("cook-runtime"),
                    {build, GetRuntimePackagePath(), QStringLiteral("--configuration"), configuration},
                    false);
}

void RendererWorkspace::CancelJob()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mBindingOrNull->Cancel();
#endif
    cancelDocumentJob();
}

void RendererWorkspace::cancelDocumentJob()
{
    mHasPendingWorkerBuild = false;
    EndViewportTrace(mQueuedGraphEditStage, "cancelled");
    EndViewportTrace(mQueuedGraphEdit.Lifetime, "cancelled");
    EndViewportTrace(mWorkerStartupTrace, "cancelled");
    mQueuedGraphEdit = {};
    mQueuedGraphEditInput.clear();
    const bool isCreating = mCreation.IsActive();
    SetLivePreview(false);
    mCreation.Cancel();
    mJob.Cancel();
    if (isCreating == true)
    {
        mStatus->setText(QStringLiteral("Graph creation cancelled. Choose New Graph to try again."));
    }
}

bool RendererWorkspace::IsBuildPending() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mBindingOrNull != nullptr && mBindingOrNull->IsPending() == true)
    {
        return true;
    }
#endif
    return mJob.IsActive() == true || mHasPendingWorkerBuild == true;
}

bool RendererWorkspace::IsJobActive() const
{
    return mJob.IsActive() == true || mCreation.IsActive() == true;
}

void RendererWorkspace::SetLivePreview(bool isEnabled)
{
    if (isEnabled == true && canPreviewDocument() == false)
    {
        return;
    }
    // Live builds need an open document; the shell's toggle reads the state back.
    if (isEnabled == mIsLivePreviewEnabled || (isEnabled == true && mDocument.IsLoaded() == false))
    {
        return;
    }
    mIsLivePreviewEnabled = isEnabled;
    mLiveBuild.SetEnabled(isEnabled);
    if (isEnabled == true)
    {
        scheduleLiveBuild();
        // Turning Live Preview on shows the shader drafts being edited, not only their saved files.
        if (hasUnsavedShaderDraft() == true)
        {
            mLiveBuild.ScheduleDraft();
        }
    }
    renderSourceStatus();
    Q_EMIT LivePreviewChanged(isEnabled);
}

bool RendererWorkspace::IsLivePreviewEnabled() const
{
    return mIsLivePreviewEnabled;
}

void RendererWorkspace::SetBuildTools(const QString& helper, const QString& compiler)
{
    RenderGraphBuildSettings settings = mBuildSettings;
    settings.ShouldOverrideTools = helper.isEmpty() == false || compiler.isEmpty() == false;
    settings.Tools.Helper = helper;
    settings.Tools.Compiler = compiler;
    SetBuildSettings(settings);
}

void RendererWorkspace::SetBuildSettings(const RenderGraphBuildSettings& settings)
{
    if (settings.WorkerSocket != mBuildSettings.WorkerSocket)
    {
        QSettings preferences;
        preferences.setValue(WORKER_SOCKET_KEY, settings.WorkerSocket);
    }
    mBuildSettings = settings;
    refreshWorldDataContext();
    refreshShaderCodeTabs();
    mSourceAssistance->Update(mProjectRoot, mEpoch, manifestFile(), mSourceFile->currentText(), mBuildSettings);
}

void RendererWorkspace::AcceptResult(const RenderGraphJobResult& result)
{
    if (result.Request.SnapshotDirectory.isEmpty() == false)
    {
        QDir(result.Request.SnapshotDirectory).removeRecursively();
    }
    // A late reply must not unblock a newer job or replace its diagnostics, even when a
    // shader compiler supplied no source sites. Saved builds still compare against saved inputs.
    mLiveBuild.SetBusy(mJob.IsActive());
    const bool isCurrentJob = result.Request.ProjectEpoch == mEpoch && result.Request.Request == mActiveRequest;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // An independent package's diagnostics must not replace those of the open document.
    if (isCurrentJob == true && result.Request.Action == QStringLiteral("capture-library") &&
        result.Request.SnapshotDirectory.isEmpty() == false && mLibraryCaptureOrNull != nullptr)
    {
        finishLibraryCaptureBuild(result);
        renderStatus();
        Q_EMIT JobFinished();
        return;
    }
#endif
    const bool isCurrentRequest = isCurrentJob == true && mDocument.IsLoaded() == true;
    const bool shouldCheckRevision = result.Request.Action == QStringLiteral("dump") || result.HasSourceSites() == true;
    const bool isSupersededRevision =
        isCurrentRequest == true &&
        ((shouldCheckRevision == true && isCurrentDiagnosticRevision(result.Request) == false) ||
         ((shouldCheckRevision == true || result.Request.ShouldPreview == true) &&
          result.Request.InputIdentity != getBuildIdentity(result.Request.Source)));
    if (isCurrentRequest == false || isSupersededRevision == true)
    {
        EndViewportTrace(result.Request.EditTrace.Lifetime, "superseded request");
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        if (result.Request.Action == QStringLiteral("ray-path-capture") && mRayPathsOrNull != nullptr)
        {
            mRayPathsOrNull->RejectBuild(QStringLiteral("The project or graph changed while the capture variant "
                                                        "compiled; capture again."));
        }
        if (result.Request.Action == QStringLiteral("capture-profile") && mCaptureProfileOrNull != nullptr)
        {
            mCaptureProfileOrNull->RejectBuild(mCaptureProfileIdentity,
                                               QStringLiteral("The project or graph changed while the capture "
                                                              "profile compiled; capture again."));
        }
        if (result.Request.Action == QStringLiteral("capture-library") && mLibraryCaptureOrNull != nullptr)
        {
            mLibraryCaptureOrNull->RejectBuild(mLibraryCaptureIdentity,
                                               mLibraryCaptureTarget,
                                               QStringLiteral("The project or graph changed while the library "
                                                              "capture compiled; capture again."));
        }
#endif
        if (isSupersededRevision == true)
        {
            mHasPendingSourceChange = true;
            refreshWatchedSources();
            renderStatus();
        }
        Q_EMIT JobFinished();
        return;
    }
    // The rows are the Error List's (MakeRenderGraphErrorEntries); ActivateDiagnostic maps
    // a row back to its authored location from this result.
    mCanvas->ClearDiagnostic();
    mLastResult = result;
    mHasResult = true;
    mCanvas->GetDiagnostics().SetResult(result);
    mCanvas->GetExecutionPlan().SetResult(result);
    updateCanvasDiagnostics();
    updateSourceDiagnostics(true);
    if (result.IsSuccessful == true)
    {
        const QJsonObject toolchain = result.Payload.value(QStringLiteral("toolchain")).toObject();
        if (toolchain.isEmpty() == false && mBuildSettings.ShouldOverrideTools == false)
        {
            mResolvedTools =
            {
                .Helper = toolchain.value(QStringLiteral("helper")).toString(),
                .Compiler = toolchain.value(QStringLiteral("compiler")).toString(),
                .Validator = toolchain.value(QStringLiteral("validator")).toString(),
                .SpirvCross = toolchain.value(QStringLiteral("spirv_cross")).toString(),
            };
            mResolvedSdk = toolchain.value(QStringLiteral("sdk")).toString();
        }
        if (result.Request.Action == QStringLiteral("dump"))
        {
            mIsValidated = true;
            mValidatedRevision = result.Request.Revision;
        }
    }
    else if (result.Request.Action == QStringLiteral("dump"))
    {
        mIsValidated = false;
    }
    if (result.Request.ShouldPreview == true)
    {
        // Files can change while the compiler runs, before the watch debounce expires.
        mHasPendingSourceChange = true;
    }
    refreshWatchedSources();
    if (mSourceProblem.isEmpty() == false)
    {
        mLiveBuild.Reset();
    }
    if (result.IsSuccessful == true && result.Request.ShouldPreview == true && mSourceProblem.isEmpty() == true &&
        result.Request.InputIdentity == getBuildIdentity(result.Request.Source))
    {
        if (PreviewRuntime(result.Request.Source) == false)
        {
            EndViewportTrace(result.Request.EditTrace.Lifetime, "runtime preview rejected");
        }
    }
    else if (result.Request.ShouldPreview == true)
    {
        EndViewportTrace(result.Request.EditTrace.Lifetime,
                         result.IsCancelled == true    ? "cancelled"
                         : result.IsSuccessful == true ? "superseded source snapshot"
                                                       : "shader build failed");
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (result.Request.Action == QStringLiteral("capture-profile") && mCaptureProfileOrNull != nullptr)
    {
        finishCaptureProfileBuild(result);
    }
    if (result.Request.Action == QStringLiteral("capture-library") && mLibraryCaptureOrNull != nullptr)
    {
        finishLibraryCaptureBuild(result);
    }
    if (result.Request.Action == QStringLiteral("ray-path-capture") && mRayPathsOrNull != nullptr)
    {
        if (result.IsSuccessful == true)
        {
            mRayPathsOrNull->AcceptBuild(mRayPathPackage);
        }
        else
        {
            mRayPathsOrNull->RejectBuild(result.IsCancelled == true
                                             ? QStringLiteral("The capture build was cancelled.")
                                             : QStringLiteral("%1: %2").arg(result.Code, result.Message));
        }
    }
#endif
    renderStatus();
    if (result.IsSuccessful == false)
    {
        // The Error List has the text of every problem; this line only says how many and where to look.
        mStatus->setText(QStringLiteral("%1 failed - %2: %3, listed in the Error List [%4]. Preview unchanged.")
                             .arg(result.Request.Action,
                                  result.Code,
                                  DescribeProblemCount(result),
                                  DescribeLocation(result.Location)));
        if (result.Request.ShouldPreview == true &&
            result.Request.InputIdentity == getBuildIdentity(result.Request.Source))
        {
            // The preview's own problem line keeps the compiler's words, since it replaces the picture.
            setProblem(mBuildProblem,
                       QStringLiteral("%1 failed - %2: %3 [%4]. Preview unchanged.")
                           .arg(result.Request.Action, result.Code, result.Message, DescribeLocation(result.Location)));
        }
    }
    Q_EMIT JobFinished();
}

QByteArray RendererWorkspace::getBuildIdentity(RenderGraphSource source) const
{
    return ComputeRenderGraphBuildIdentity(mDocument, mConfiguration->currentText(), source);
}

void RendererWorkspace::scheduleLiveBuild(bool hasDebouncedSource)
{
    if (mIsRendering == false && mDocument.IsLoaded() == true)
    {
        mLiveBuild.Schedule(getBuildIdentity(RenderGraphSource::Saved), hasDebouncedSource);
    }
}

void RendererWorkspace::documentEdited(RenderGraphDocumentStatus status,
                                       bool shouldRefreshInspector,
                                       QWidget* editOriginOrNull)
{
    if (status != RenderGraphDocumentStatus::Ok)
    {
        mStatus->setText(DescribeStatus(status));
        return;
    }
    // The document already holds the edit, and a window that is being destroyed deletes these views: skip the refresh.
    if (IsWindowBeingDestroyed(*this) == true)
    {
        return;
    }
    if (mDocument.GetFiles().contains(mSelectedFile) == false)
    {
        mSelectedFile = mDocument.GetRootGraph();
        QJsonObject graph;
        static_cast<void>(mDocument.GetGraph(mSelectedFile, graph));
        mSelectedConfiguration = graph.value(QStringLiteral("default")).toString();
        mSelectedNode.clear();
        mSelectedNodes.clear();
    }
    renderTree(shouldRefreshInspector, editOriginOrNull);
    renderSource();
    renderStatus();
    Q_EMIT DocumentChanged();
}

QJsonObject RendererWorkspace::selectedConfiguration() const
{
    QJsonObject graph;
    if (mDocument.GetGraph(mSelectedFile, graph) == false)
    {
        return {};
    }
    const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    for (const QJsonValueConstRef value : configurations)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == mSelectedConfiguration)
        {
            return value.toObject();
        }
    }
    return {};
}

QJsonObject RendererWorkspace::selectedNode() const
{
    const QJsonArray nodes = selectedConfiguration().value(QStringLiteral("nodes")).toArray();
    for (const QJsonValueConstRef value : nodes)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == mSelectedNode)
        {
            return value.toObject();
        }
    }
    return {};
}

void RendererWorkspace::renderTree(bool shouldRefreshInspector, QWidget* editOriginOrNull)
{
    if (mSelectedFile != mCanvas->GetFile() || mSelectedConfiguration != mCanvas->GetConfiguration())
    {
        mSelectedNodes = mSelectedNode.isEmpty() == true ? QStringList{} : QStringList{mSelectedNode};
    }
    QJsonObject selectedGraph;
    if (mDocument.GetGraph(mSelectedFile, selectedGraph) == true && selectedConfiguration().isEmpty() == true)
    {
        mSelectedConfiguration = selectedGraph.value(QStringLiteral("default")).toString();
        mSelectedNode.clear();
        mSelectedNodes.clear();
    }
    mIsRendering = true;
    mTree->clear();
    QTreeWidgetItem* currentOrNull = nullptr;
    QString selectedConfiguration = mConfiguration->currentText();
    QStringList previousConfigurations;
    for (int32 i = 1; i < mConfiguration->count(); ++i)
    {
        previousConfigurations.append(mConfiguration->itemText(i));
    }
    // Rebuild the list silently: a change signal from the half-built list would tell listeners, such as
    // the World viewport's Render mode menu, that the graph has no configurations. They hear once below.
    QSignalBlocker configurationBlocker(mConfiguration);
    mConfiguration->clear();
    mConfiguration->addItem(DEFAULT_CONFIGURATION);
    for (const QString& file : mDocument.GetFiles())
    {
        QJsonObject graph;
        if (mDocument.GetGraph(file, graph) == false)
        {
            continue;
        }
        QTreeWidgetItem* fileItem =
            new QTreeWidgetItem(mTree,
                                {file + (mDocument.IsFileDirty(file) == true ? QStringLiteral(" *") : QString())});
        fileItem->setData(0, FILE_ROLE, file);
        const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
        for (const QJsonValueConstRef configurationValue : configurations)
        {
            const QJsonObject configuration = configurationValue.toObject();
            const QString configurationId = configuration.value(QStringLiteral("id")).toString();
            if (file == mDocument.GetRootGraph())
            {
                mConfiguration->addItem(configurationId);
            }
            QTreeWidgetItem* configurationItem = new QTreeWidgetItem(fileItem, {QLatin1Char('#') + configurationId});
            configurationItem->setData(0, FILE_ROLE, file);
            configurationItem->setData(0, CONFIGURATION_ROLE, configurationId);
            // Greyed like the canvas: rows that cannot run on the preview device keep their cause in a tooltip.
            const RenderGraphConfigurationAvailability availability =
                InspectRenderGraphAvailability(mDocument, file, configurationId, mCanvas->GetDeviceProfile());
            const QColor unavailableText = mTree->palette().color(QPalette::Disabled, QPalette::Text);
            if (availability.UnavailableCount > 0)
            {
                configurationItem->setForeground(0, unavailableText);
                configurationItem->setToolTip(0, availability.Summary);
            }
            if (file == mSelectedFile && configurationId == mSelectedConfiguration && mSelectedNode.isEmpty() == true)
            {
                currentOrNull = configurationItem;
            }
            const QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
            for (const QJsonValueConstRef nodeValue : nodes)
            {
                const QJsonObject node = nodeValue.toObject();
                const QString nodeId = node.value(QStringLiteral("id")).toString();
                // The node name leads and its kind follows as a dimmed qualifier, which is elided before the
                // name, so a narrow outline still reads the name ("renderSize · RenderSize") instead of
                // cutting it in the middle.
                QTreeWidgetItem* nodeItem = new QTreeWidgetItem(configurationItem, {nodeId});
                const QString kind = node.value(QStringLiteral("kind")).toString();
                nodeItem->setData(0, DOCUMENT_QUALIFIER_ROLE, kind);
                const QString nodeDescription = nodeId + GetDocumentQualifierSeparator() + kind;
                nodeItem->setToolTip(0, nodeDescription);
                nodeItem->setData(0, FILE_ROLE, file);
                nodeItem->setData(0, CONFIGURATION_ROLE, configurationId);
                nodeItem->setData(0, NODE_ROLE, nodeId);
                const RenderGraphAvailabilityFeedback nodeAvailability = availability.Nodes.value(nodeId);
                if (nodeAvailability.Availability != RenderGraphAvailability::Available)
                {
                    nodeItem->setForeground(0, unavailableText);
                    nodeItem->setToolTip(0,
                                         nodeDescription + QStringLiteral("\n") + nodeAvailability.Label +
                                             QStringLiteral("\n") + nodeAvailability.Explanation);
                }
                nodeItem->setSelected(file == mSelectedFile && configurationId == mSelectedConfiguration &&
                                      mSelectedNodes.contains(nodeId) == true);
                if (file == mSelectedFile && configurationId == mSelectedConfiguration && nodeId == mSelectedNode)
                {
                    currentOrNull = nodeItem;
                }
            }
        }
    }
    // An outline, not a second file browser: files show their configurations, and only the displayed
    // configuration shows its nodes.
    mTree->expandToDepth(0);
    if (currentOrNull != nullptr)
    {
        // Outermost first: a row opened inside a closed parent is forgotten when the parent opens.
        QList<QTreeWidgetItem*> path;
        for (QTreeWidgetItem* ancestor = currentOrNull; ancestor != nullptr; ancestor = ancestor->parent())
        {
            path.prepend(ancestor);
        }
        for (QTreeWidgetItem* item : path)
        {
            mTree->expandItem(item);
        }
        mTree->scrollToItem(currentOrNull);
    }
    if (mConfiguration->findText(selectedConfiguration) < 0)
    {
        // A renamed root configuration (Rename Configuration, its undo/redo or a Source edit) replaces
        // exactly one name with one new name; keep building it rather than falling back to the default.
        QStringList added;
        for (int32 i = 1; i < mConfiguration->count(); ++i)
        {
            if (previousConfigurations.contains(mConfiguration->itemText(i)) == false)
            {
                added.append(mConfiguration->itemText(i));
            }
        }
        if (added.size() == 1 && mConfiguration->count() - 1 == previousConfigurations.size())
        {
            selectedConfiguration = added.first();
        }
    }
    const int32 configurationIndex = mConfiguration->findText(selectedConfiguration);
    mConfiguration->setCurrentIndex(configurationIndex >= 0 ? configurationIndex : 0);
    configurationBlocker.unblock();
    Q_EMIT DocumentChanged();
    if (currentOrNull != nullptr)
    {
        mTree->setCurrentItem(currentOrNull, 0, QItemSelectionModel::NoUpdate);
        if (mSelectedNodes.isEmpty() == true)
        {
            currentOrNull->setSelected(true);
        }
    }
    else
    {
        mSelectedNode.clear();
        mSelectedNodes.clear();
    }
    mIsRendering = false;
    const QString selectedSource = mSourceFile->currentText();
    mSourceFile->blockSignals(true);
    mSourceFile->clear();
    mSourceFile->addItems(mDocument.GetFiles());
    const int32 sourceIndex = mSourceFile->findText(selectedSource);
    mSourceFile->setCurrentIndex(sourceIndex >= 0 ? sourceIndex : mSourceFile->findText(mDocument.GetRootGraph()));
    mSourceFile->blockSignals(false);
    // The inspector lists the selection's connections itself; refresh them here only when it does not run.
    if (shouldRefreshInspector == true)
    {
        renderInspector();
    }
    else
    {
        renderEdges();
    }
    renderCanvas();
    Q_EMIT NodeFieldsChanged(editOriginOrNull);
}

void RendererWorkspace::renderInspector()
{
    // TakeInspectorPanel lets another window own the panel, and that window can be destroyed while a field has focus.
    if (IsWindowBeingDestroyed(*mInspector) == true)
    {
        return;
    }
    // A field's own commit (Return, focus loss, activation, Apply) re-renders the inspector
    // from inside that widget's event handler. Deleting the widget there is a use-after-free,
    // so detach and hide the old rows now and let the event loop delete them.
    while (mFields->rowCount() > 0)
    {
        const QFormLayout::TakeRowResult row = mFields->takeRow(0);
        for (QLayoutItem* itemOrNull : {row.labelItem, row.fieldItem})
        {
            if (itemOrNull == nullptr)
            {
                continue;
            }
            QWidget* widgetOrNull = itemOrNull->widget();
            if (widgetOrNull != nullptr)
            {
                // Focus loss during teardown must not submit another edit from obsolete controls.
                disconnect(widgetOrNull, nullptr, this, nullptr);
                for (QObject* control : widgetOrNull->findChildren<QObject*>())
                {
                    disconnect(control, nullptr, this, nullptr);
                }
                widgetOrNull->hide();
                widgetOrNull->setParent(nullptr);
                widgetOrNull->deleteLater();
            }
            delete itemOrNull;
        }
    }
    const QJsonObject node = mSelectedNodes.size() > 1 ? QJsonObject{} : selectedNode();
    QPushButton* remove = mInspector->findChild<QPushButton*>(QStringLiteral("renderGraphRemoveNode"));
    LUDUS_REQUIRE(remove != nullptr);
    remove->setText(mSelectedNodes.size() > 1 ? QStringLiteral("Remove Selected Nodes")
                                              : QStringLiteral("Remove Node"));
    mLayoutX->setEnabled(node.isEmpty() == false);
    mLayoutY->setEnabled(node.isEmpty() == false);
    // Position belongs to one node; Remove also serves a multi-selection; neither means anything without one.
    mNodeTools->setVisible(mSelectedNodes.isEmpty() == false);
    for (QWidget* control : {static_cast<QWidget*>(mLayoutX),
                             static_cast<QWidget*>(mLayoutY),
                             mNodeTools->findChild<QWidget*>(QStringLiteral("renderGraphLayoutLabel"))})
    {
        if (control != nullptr)
        {
            control->setVisible(node.isEmpty() == false);
        }
    }
    renderEdges();
    if (node.isEmpty() == true)
    {
        if (mSelectedNodes.size() > 1)
        {
            QLabel* hint = new QLabel(
                QStringLiteral("%1 nodes selected. Drag, copy, or remove the group.").arg(mSelectedNodes.size()),
                mInspector);
            hint->setWordWrap(true);
            mFields->addRow(hint);
        }
        populateGraphSettings(*mFields, *mInspector);
        populateLightTransport(*mFields, *mInspector);
        FitPropertiesToWidth(*mInspector);
        return;
    }
    populateNodeFields(*mFields, *mInspector);
    populateGraphSettings(*mFields, *mInspector);
    populateLightTransport(*mFields, *mInspector);
    FitPropertiesToWidth(*mInspector);
    const QPoint position = getSelectedNodePosition();
    mLayoutX->blockSignals(true);
    mLayoutY->blockSignals(true);
    mLayoutX->setValue(position.x());
    mLayoutY->setValue(position.y());
    mLayoutX->blockSignals(false);
    mLayoutY->blockSignals(false);
}

QPoint RendererWorkspace::getSelectedNodePosition() const
{
    const QJsonObject layout = selectedConfiguration().value(QStringLiteral("layout")).toObject();
    const QJsonArray entries = layout.value(QStringLiteral("positions")).toArray();
    QPoint position;
    for (const QJsonValueConstRef value : entries)
    {
        const QJsonObject entry = value.toObject();
        if (entry.value(QStringLiteral("node")).toString() == mSelectedNode)
        {
            position = QPoint(entry.value(QStringLiteral("x")).toInt(), entry.value(QStringLiteral("y")).toInt());
        }
    }
    return position;
}

void RendererWorkspace::populateNodeFields(QFormLayout& outFields, QWidget& inoutParent)
{
    QJsonObject node = selectedNode();
    const QString nodeKind = node.value(QLatin1StringView("kind")).toString();
    if (nodeKind == QLatin1StringView("ToneMap") && node.contains(QStringLiteral("curve")) == false)
    {
        node.insert(QStringLiteral("curve"), QStringLiteral("Reinhard"));
    }
    if (nodeKind == QLatin1StringView("Upscale") &&
        node.value(QStringLiteral("algorithm")) == QStringLiteral("metalfx-spatial") &&
        node.contains(QStringLiteral("color_processing")) == false)
    {
        node.insert(QStringLiteral("color_processing"), QStringLiteral("Linear"));
    }
    populateNodeNameFields(outFields, inoutParent);
    outFields.addRow(QStringLiteral("Kind"), new QLabel(nodeKind, &inoutParent));
    if (CanDisableRenderGraphNode(nodeKind) == true)
    {
        QCheckBox* enabled = new QCheckBox(&inoutParent);
        enabled->setObjectName(QStringLiteral("renderGraphField_enabled"));
        enabled->setChecked(IsRenderGraphNodeEnabled(node));
        enabled->setToolTip(DescribeDisabledNode(nodeKind));
        connect(enabled, &QCheckBox::toggled, this, &RendererWorkspace::setSelectedNodeEnabled);
        outFields.addRow(QStringLiteral("Enabled"), enabled);
        if (enabled->isChecked() == false)
        {
            const RenderGraphActivityFeedback feedback =
                InspectRenderGraphActivity(mDocument, mSelectedFile, mSelectedConfiguration).value(mSelectedNode);
            QLabel* explanation = new QLabel(feedback.Explanation, &inoutParent);
            explanation->setObjectName(QStringLiteral("renderGraphDisabledExplanation"));
            explanation->setWordWrap(true);
            outFields.addRow(explanation);
        }
    }
    if (nodeKind == QLatin1StringView("Switch"))
    {
        const SwitchChoices choices = DescribeSwitchInputs(node, selectedConfiguration());
        QComboBox* selected = new QComboBox(&inoutParent);
        selected->setObjectName(QStringLiteral("renderGraphField_selected"));
        selected->addItems(choices.Labels);
        const int32 number = node.value(QStringLiteral("selected")).toInt();
        selected->setCurrentIndex(number >= 1 && number <= choices.Labels.size() ? number - 1 : -1);
        connect(selected, &QComboBox::activated, this, [this](int32 index) {
            replaceSelectedField(QStringLiteral("selected"), index + 1);
        });
        outFields.addRow(QStringLiteral("Selected input"), selected);
        QSpinBox* count = new QSpinBox(&inoutParent);
        count->setObjectName(QStringLiteral("renderGraphField_input_count"));
        count->setRange(choices.MinimumCount, MAX_SWITCH_INPUTS);
        count->setValue(GetSwitchInputCount(node));
        count->setToolTip(
            QStringLiteral("To remove the last input, disconnect it and select a different input first."));
        connect(count, &QSpinBox::editingFinished, this, [this, count]() {
            replaceSelectedField(QStringLiteral("input_count"), count->value());
        });
        outFields.addRow(QStringLiteral("Input count"), count);
        const RenderGraphActivityFeedback feedback =
            InspectRenderGraphActivity(mDocument, mSelectedFile, mSelectedConfiguration).value(mSelectedNode);
        if (feedback.Activity == RenderGraphActivity::Unknown && feedback.Explanation.isEmpty() == false)
        {
            QLabel* problem = new QLabel(feedback.Explanation, &inoutParent);
            problem->setObjectName(QStringLiteral("renderGraphSwitchProblem"));
            problem->setWordWrap(true);
            outFields.addRow(problem);
        }
        return;
    }
    if (nodeKind == QLatin1StringView("Buffer") && node.contains(QStringLiteral("bytes_per_pixel")) == false)
    {
        populateBufferSizing(node, outFields, inoutParent);
    }
    if (nodeKind == QLatin1StringView("Upscale"))
    {
        QLabel* availability = new QLabel(GetUpscaleAvailabilityMessage(node), &inoutParent);
        availability->setObjectName(QStringLiteral("renderGraphUpscaleAvailability"));
        availability->setWordWrap(true);
        outFields.addRow(availability);
    }
    if (nodeKind == QLatin1StringView("Denoise") && GetDenoiseUnavailableMessage().isEmpty() == false)
    {
        QLabel* availability = new QLabel(GetDenoiseUnavailableMessage(), &inoutParent);
        availability->setObjectName(QStringLiteral("renderGraphDenoiseAvailability"));
        availability->setWordWrap(true);
        outFields.addRow(availability);
    }
    if (nodeKind == QLatin1StringView("Scene"))
    {
        populateSceneDomains(node, outFields, inoutParent);
    }
    if (HasSceneBundle(node) == true)
    {
        // A setting of this node's scene input, so it reads as one beside its label rather than as a full-width
        // command bar; the canvas context menu offers the same switch.
        QCheckBox* expand = new QCheckBox(QStringLiteral("Expand"), &inoutParent);
        expand->setObjectName(QStringLiteral("renderGraphExpandSceneBundle"));
        expand->setToolTip(QStringLiteral("Expand Scene Bundle: show the scene's members as separate ports on the "
                                          "canvas so each can be wired on its own."));
        expand->setChecked(mCanvas->IsSceneBundleExpanded(mSelectedNode));
        connect(expand, &QCheckBox::clicked, this, &RendererWorkspace::expandSceneBundle);
        outFields.addRow(QStringLiteral("Scene bundle"), expand);
    }
    const bool isPipeline = IsPipelineNode(nodeKind);
    if (isPipeline == true)
    {
        RenderGraphPipelineEditor* editor = new RenderGraphPipelineEditor(node, &inoutParent);
        if (UsesRayLaunch(node) == true)
        {
            RenderGraphSceneQueryBudgets budgets;
            if (mDocument.GetSceneQueryBudgets(budgets) == true)
            {
                editor->AddSceneQueryBudgets(budgets);
                connect(editor,
                        &RenderGraphPipelineEditor::SceneQueryBudgetsEdited,
                        this,
                        [this, editor](const RenderGraphSceneQueryBudgets& candidate) {
                            QString error;
                            const RenderGraphDocumentStatus status = mDocument.SetSceneQueryBudgets(candidate, error);
                            if (status != RenderGraphDocumentStatus::Ok)
                            {
                                mStatus->setText(error);
                                renderInspector();
                                Q_EMIT NodeFieldsChanged(nullptr);
                                Q_EMIT NodeOperationFailed(error);
                                return;
                            }
                            documentEdited(status, mInspector->isAncestorOf(editor) == false, editor);
                        });
            }
        }
        const auto refreshShaders = [this, editor]() {
            editor->SetShaderStages(
                ListRenderGraphNodeStages(mDocument, mSelectedFile, mSelectedConfiguration, mSelectedNode),
                getShaderFolders());
        };
        connect(editor,
                &RenderGraphPipelineEditor::Edited,
                this,
                [this, editor, refreshShaders](const QJsonObject& candidate,
                                               RenderGraphShaderLanguage newShaderLanguage,
                                               const QString& newShaderFolder) {
                    QString error;
                    const QJsonObject previous = selectedNode();
                    const QString invocation = QStringLiteral("invocation");
                    const bool hasChangedProfile =
                        IsSceneComputeNode(previous) != IsSceneComputeNode(candidate) ||
                        (candidate.value(QStringLiteral("kind")) == QStringLiteral("GraphicsPipeline") &&
                         (previous.value(invocation).toObject().value(QStringLiteral("coverage")) !=
                              candidate.value(invocation).toObject().value(QStringLiteral("coverage")) ||
                          previous.value(invocation).toObject().value(QStringLiteral("mode")) !=
                              candidate.value(invocation).toObject().value(QStringLiteral("mode"))));
                    ShaderResourceEdit repair;
                    const QString file = mSelectedFile;
                    const QString configuration = mSelectedConfiguration;
                    const bool canApply = ReviewPipelineResourceEdit(*editor,
                                                                     mDocument,
                                                                     file,
                                                                     configuration,
                                                                     previous,
                                                                     candidate,
                                                                     repair,
                                                                     error);
                    const RenderGraphDocumentStatus status =
                        canApply == true ? mDocument.ApplyPipeline(file,
                                                                   configuration,
                                                                   candidate,
                                                                   &error,
                                                                   newShaderLanguage,
                                                                   newShaderFolder,
                                                                   repair.File.isEmpty() == true ? nullptr : &repair)
                                         : RenderGraphDocumentStatus::InvalidEdit;
                    if (status != RenderGraphDocumentStatus::Ok)
                    {
                        mStatus->setText(error);
                        renderInspector();
                        Q_EMIT NodeFieldsChanged(nullptr);
                        Q_EMIT NodeOperationFailed(error);
                        return;
                    }
                    if (hasChangedProfile == true)
                    {
                        // A profile or selection edit changes related controls on both surfaces.
                        documentEdited(status);
                        return;
                    }
                    editor->SetShaderAssignments(selectedNode().value(QStringLiteral("shaders")).toArray());
                    refreshShaders();
                    // Refresh the other surface while retaining the controls that submitted this edit.
                    documentEdited(status, mInspector->isAncestorOf(editor) == false, editor);
                });
        connect(editor,
                &RenderGraphPipelineEditor::EntryChoicesRequested,
                this,
                [this, editor](const RenderGraphNodeStage& stage) {
                    editor->SetEntryChoices(ListShaderEntries(mDocument, stage));
                });
        connect(editor,
                &RenderGraphPipelineEditor::EntryEditRequested,
                this,
                [this, editor, refreshShaders](const ShaderEntryEdit& edit) {
                    QString error;
                    const RenderGraphDocumentStatus status =
                        mDocument.EditShaderEntry({mSelectedFile, mSelectedConfiguration, mSelectedNode}, edit, error);
                    if (status != RenderGraphDocumentStatus::Ok)
                    {
                        refreshShaders();
                        editor->ShowEntryError(error);
                        mStatus->setText(error);
                        Q_EMIT NodeOperationFailed(error);
                        return;
                    }
                    if (edit.Action == ShaderEntryAction::Unassign ||
                        (edit.Action == ShaderEntryAction::Delete && edit.Function == edit.Stage.Function))
                    {
                        documentEdited(status);
                        return;
                    }
                    editor->SetShaderAssignments(selectedNode().value(QStringLiteral("shaders")).toArray());
                    refreshShaders();
                    documentEdited(status, mInspector->isAncestorOf(editor) == false, editor);
                });
        connect(editor, &RenderGraphPipelineEditor::QueryProviderChoiceRequested, this, [this, editor]() {
            ChooseQueryProvider(editor);
        });
        connect(editor, &RenderGraphPipelineEditor::ShaderOpenRequested, this, [this, editor](const QString& shaderId) {
            openNodeShader(shaderId, editor);
        });
        refreshShaders();
        connect(editor,
                &RenderGraphPipelineEditor::ShaderSourceMoveRequested,
                this,
                [this, editor](const QString& file) { static_cast<void>(openMoveShaderSource(*editor, file)); });
        connect(editor, &RenderGraphPipelineEditor::SharedShaderFileRequested, this, [this, editor]() {
            const QString current = GetSourceFile();
            const QStringList sources = GetSelectedShaderSources();
            openNewSharedShaderSource(*editor, sources.contains(current) == true ? current : sources.value(0, current));
        });
        editor->AddOptionsEditor(createNodeOptionsEditor(inoutParent));
        // The parts row wraps, so the narrow Properties dock shows every part like the Details dialog.
        editor->ShowParts();
        outFields.addRow(editor);
    }
    if (nodeKind == QLatin1StringView("Subgraph"))
    {
        outFields.addRow(QStringLiteral("Public Options"), createNodeOptionsEditor(inoutParent));
    }
    if (nodeKind == QLatin1StringView("ComputePipeline") && IsSceneComputeNode(node) == false)
    {
        QPushButton* trace = new QPushButton(QStringLiteral("Add Scene and View Inputs"), &inoutParent);
        trace->setObjectName(QStringLiteral("renderGraphAddSceneInputs"));
        trace->setToolTip(DescribeSceneComputeConversion());
        connect(trace, &QPushButton::clicked, this, &RendererWorkspace::makeSceneCompute);
        outFields.addRow(trace);
    }
    if (nodeKind == QLatin1StringView("RayTracingPipeline") &&
        HasSceneRayInterface(QJsonDocument::fromJson(mDocument.GetDraft(manifestFile())).object()) == false)
    {
        QPushButton* enable = new QPushButton(QStringLiteral("Enable Scene Materials"), &inoutParent);
        enable->setObjectName(QStringLiteral("renderGraphEnableSceneMaterials"));
        enable->setToolTip(
            QStringLiteral("Upgrade the package's shared ray callbacks in one undoable edit. "
                           "Original shaders keep their behavior through adapters. Save publishes the change."));
        connect(enable, &QPushButton::clicked, this, &RendererWorkspace::enableSceneMaterials);
        outFields.addRow(enable);
    }
    if (nodeKind == QLatin1StringView("Raster"))
    {
        QPushButton* migrate = new QPushButton(QStringLiteral("Convert to Graphics Pipeline"), &inoutParent);
        migrate->setObjectName(QStringLiteral("renderGraphMigratePipeline"));
        connect(migrate, &QPushButton::clicked, this, [this]() {
            QJsonObject candidate;
            const QJsonObject manifest = QJsonDocument::fromJson(mDocument.GetDraft(manifestFile())).object();
            if (MigrateRasterNode(selectedNode(), manifest, candidate) == false)
            {
                mStatus->setText(QStringLiteral("Conversion requires one explicit technique and one complete recipe. "
                                                "The draft was preserved."));
                return;
            }
            documentEdited(mDocument.ReplaceNode(mSelectedFile, mSelectedConfiguration, candidate));
        });
        outFields.addRow(migrate);
    }
    for (QJsonObject::const_iterator field = node.constBegin(); field != node.constEnd(); ++field)
    {
        const QString name = field.key();
        if (name == QStringLiteral("id") || name == QStringLiteral("kind") || name == QStringLiteral("enabled") ||
            name == QStringLiteral("overrides") || name == QStringLiteral("options") ||
            name == QStringLiteral("shader_struct") ||
            (name == QLatin1String(RENDER_GRAPH_SCENE_DOMAINS_FIELD) && nodeKind == QLatin1StringView("Scene")) ||
            (name == QStringLiteral("scale") && nodeKind == QLatin1StringView("RenderSize")) || isPipeline == true)
        {
            continue;
        }
        const bool isAntialiasingMode = nodeKind == QLatin1StringView("Antialias") && name == QStringLiteral("mode");
        QStringList choices =
            isAntialiasingMode == true
                ? QStringList{QStringLiteral("Off"), QStringLiteral("Fast"), QStringLiteral("Balanced")}
                : GetChoices(name);
        if (choices.isEmpty() == true)
        {
            choices = GetNodeFieldChoices(mDocument, mSelectedFile, node, name);
        }
        if (choices.isEmpty() == false)
        {
            QComboBox* combo = new QComboBox(&inoutParent);
            combo->setObjectName(QStringLiteral("renderGraphField_") + name);
            combo->addItems(choices);
            combo->setCurrentText(field.value().toString());
            connect(combo, &QComboBox::activated, this, [this, name, combo]() {
                replaceSelectedField(name, combo->currentText());
            });
            if (isAntialiasingMode == true)
            {
                combo->setToolTip(QStringLiteral("FXAA of the finished display image. Fast uses a short edge search; "
                                                 "Balanced searches farther and blends more. Off shows the raster "
                                                 "image unfiltered and adds no pass."));
            }
            outFields.addRow(name == QStringLiteral("curve") ? QStringLiteral("Curve")
                             : isAntialiasingMode == true    ? QStringLiteral("Mode")
                                                             : name,
                             combo);
        }
        else if (nodeKind == QLatin1StringView("Accumulate") && name == QStringLiteral("samples"))
        {
            QSpinBox* samples = new QSpinBox(&inoutParent);
            samples->setObjectName(QStringLiteral("renderGraphField_samples"));
            samples->setRange(1, static_cast<int32>(content::render_graph_format::MAX_ACCUMULATION_SAMPLES));
            samples->setValue(field.value().toInt());
            samples->setToolTip(QStringLiteral("Compensated linear RGB mean before display conversion. "
                                               "Resets on camera, scene, size or shader replacement. "
                                               "Disable this node to display individual samples."));
            connect(samples, &QSpinBox::editingFinished, this, [this, samples]() {
                replaceSelectedField(QStringLiteral("samples"), samples->value());
            });
            outFields.addRow(QStringLiteral("Sample limit"), samples);
        }
        else if (nodeKind == QLatin1StringView("ToneMap") && name == QStringLiteral("exposure"))
        {
            QDoubleSpinBox* exposure = new QDoubleSpinBox(&inoutParent);
            exposure->setObjectName(QStringLiteral("renderGraphField_exposure"));
            exposure->setRange(static_cast<float64>(content::render_graph_format::MIN_TONE_MAPPING_EXPOSURE),
                               static_cast<float64>(content::render_graph_format::MAX_TONE_MAPPING_EXPOSURE));
            exposure->setValue(field.value().toDouble());
            exposure->setToolTip(
                QStringLiteral("Linear exposure multiplier, then the selected curve and sRGB encoding. "
                               "Connect after Accumulate or a clustered deferred raster pass; disable to "
                               "clamp raw linear RGB."));
            // The box rounds the authored value for display. Leaving it untouched must not author the rounded one;
            // every accepted or rejected edit rebuilds this box.
            const float64 shownExposure = exposure->value();
            connect(exposure, &QDoubleSpinBox::editingFinished, this, [this, exposure, shownExposure]() {
                if (exposure->value() != shownExposure)
                {
                    replaceSelectedField(QStringLiteral("exposure"), exposure->value());
                }
            });
            outFields.addRow(QStringLiteral("Exposure multiplier"), exposure);
        }
        else if (field.value().isBool() == true)
        {
            QCheckBox* check = new QCheckBox(&inoutParent);
            check->setObjectName(QStringLiteral("renderGraphField_") + name);
            check->setChecked(field.value().toBool());
            connect(check, &QCheckBox::toggled, this, [this, name](bool isChecked) {
                replaceSelectedField(name, isChecked);
            });
            outFields.addRow(name, check);
        }
        else if (nodeKind == QLatin1StringView("StructuredBuffer") && name == QStringLiteral("count"))
        {
            const QString value = field.value().isString() == true ? field.value().toString()
                                                                   : QString::number(field.value().toInteger());
            QLineEdit* line = new QLineEdit(value, &inoutParent);
            line->setObjectName(QStringLiteral("renderGraphField_count"));
            line->setToolTip(QStringLiteral(
                "ColorTarget gives one element per output pixel, or enter a positive fixed element count."));
            connect(line, &QLineEdit::editingFinished, this, [this, line]() {
                bool isNumber = false;
                const int32 count = line->text().toInt(&isNumber);
                replaceSelectedField(QStringLiteral("count"),
                                     isNumber == true ? QJsonValue(count) : QJsonValue(line->text()));
            });
            outFields.addRow(name, line);
        }
        else if (name == QStringLiteral("extent") && node.contains(QStringLiteral("bytes_per_pixel")) == true)
        {
            outFields.addRow(QStringLiteral("Sizing"),
                             new QLabel(QStringLiteral("From connected RenderSize"), &inoutParent));
        }
        else if (name == QStringLiteral("extent"))
        {
            QWidget* row = new QWidget(&inoutParent);
            QFormLayout* rowLayout = new QFormLayout(row);
            rowLayout->setRowWrapPolicy(QFormLayout::WrapLongRows);
            rowLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            QComboBox* mode = new QComboBox(row);
            mode->setObjectName(QStringLiteral("renderGraphExtentMode"));
            const bool isSizeNode = nodeKind == QLatin1StringView("RenderSize");
            const bool isOutputSize = nodeKind == QLatin1StringView("OutputSize");
            const QString source = isOutputSize == true ? QStringLiteral("Viewport")
                                   : isSizeNode == true ? QStringLiteral("Texture")
                                                        : QStringLiteral("RenderSize");
            mode->addItem(QStringLiteral("Fixed dimensions"));
            mode->addItem(isOutputSize == true ? QStringLiteral("Viewport pixels")
                          : isSizeNode == true ? QStringLiteral("Match texture")
                                               : QStringLiteral("From size input"));
            const bool isDerived = field.value().toString() == QStringLiteral("OutputSize");
            const QJsonArray scale = isDerived == true
                                         ? node.value(QStringLiteral("scale")).toArray()
                                         : field.value().toObject().value(QStringLiteral("scale")).toArray();
            constexpr int32 QUARTER_DENOMINATOR = 4;
            constexpr int32 FIRST_VIEW_MODE = 2;
            constexpr int32 VIEW_PRESET_COUNT = 3;
            constexpr int32 OUTPUT_SIZE_MODE = FIRST_VIEW_MODE + VIEW_PRESET_COUNT + 1;
            if (isSizeNode == true)
            {
                mode->addItems({QStringLiteral("Full view"),
                                QStringLiteral("Half view"),
                                QStringLiteral("Quarter view"),
                                QStringLiteral("Custom view scale"),
                                QStringLiteral("From OutputSize")});
            }
            const bool isFixed = field.value().isArray();
            int32 selectedMode = isFixed == true ? 0 : 1;
            if (field.value().isObject() == true)
            {
                selectedMode = FIRST_VIEW_MODE + VIEW_PRESET_COUNT;
                for (int32 preset = 0; preset < VIEW_PRESET_COUNT; ++preset)
                {
                    if (scale == QJsonArray{1, 1 << preset})
                    {
                        selectedMode = FIRST_VIEW_MODE + preset;
                    }
                }
            }
            if (isDerived == true)
            {
                selectedMode = OUTPUT_SIZE_MODE;
            }
            mode->setCurrentIndex(selectedMode);
            rowLayout->addRow(mode);
            QSpinBox* width = new QSpinBox(row);
            QSpinBox* height = new QSpinBox(row);
            width->setObjectName(QStringLiteral("renderGraphExtentWidth"));
            height->setObjectName(QStringLiteral("renderGraphExtentHeight"));
            for (QSpinBox* spin : {width, height})
            {
                spin->setRange(1, MAX_EXTENT);
                spin->setEnabled(isFixed);
                spin->setVisible(isFixed);
            }
            rowLayout->addRow(QStringLiteral("Width (pixels)"), width);
            rowLayout->addRow(QStringLiteral("Height (pixels)"), height);
            rowLayout->setRowVisible(width, isFixed);
            rowLayout->setRowVisible(height, isFixed);
            const QJsonArray extent =
                isFixed == true ? field.value().toArray() : QJsonArray{DEFAULT_RENDER_WIDTH, DEFAULT_RENDER_HEIGHT};
            width->setValue(extent.at(0).toInt());
            height->setValue(extent.at(1).toInt());
            QSpinBox* numerator = new QSpinBox(row);
            QSpinBox* denominator = new QSpinBox(row);
            numerator->setObjectName(QStringLiteral("renderGraphScaleNumerator"));
            denominator->setObjectName(QStringLiteral("renderGraphScaleDenominator"));
            numerator->setPrefix(QStringLiteral("× "));
            denominator->setPrefix(QStringLiteral("÷ "));
            numerator->setAccessibleName(QStringLiteral("Render scale numerator"));
            denominator->setAccessibleName(QStringLiteral("Render scale denominator"));
            const bool isCustom = isSizeNode == true && selectedMode >= FIRST_VIEW_MODE + VIEW_PRESET_COUNT;
            for (QSpinBox* spin : {numerator, denominator})
            {
                spin->setRange(1, MAX_EXTENT);
                spin->setVisible(isCustom);
                spin->setEnabled(isCustom);
            }
            rowLayout->addRow(QStringLiteral("Scale numerator"), numerator);
            rowLayout->addRow(QStringLiteral("Scale denominator"), denominator);
            rowLayout->setRowVisible(numerator, isCustom);
            rowLayout->setRowVisible(denominator, isCustom);
            numerator->setValue(scale.isEmpty() == true ? 1 : scale.at(0).toInt());
            denominator->setValue(scale.isEmpty() == true ? 1 : scale.at(1).toInt());
            const auto commitScale = [this, mode, numerator, denominator]() {
                if (mode->currentIndex() == OUTPUT_SIZE_MODE)
                {
                    replaceSelectedField(QStringLiteral("scale"), QJsonArray{numerator->value(), denominator->value()});
                    return;
                }
                replaceSelectedField(
                    QStringLiteral("extent"),
                    QJsonObject{{QStringLiteral("reference"), QStringLiteral("View")},
                                {QStringLiteral("scale"), QJsonArray{numerator->value(), denominator->value()}}});
            };
            connect(numerator, &QSpinBox::editingFinished, this, commitScale);
            connect(denominator, &QSpinBox::editingFinished, this, commitScale);
            connect(mode,
                    &QComboBox::activated,
                    this,
                    [this, source, width, height, numerator, denominator, rowLayout](int32 index) {
                        const bool isCustomScale = index >= FIRST_VIEW_MODE + VIEW_PRESET_COUNT;
                        // Selecting Custom may keep the same fraction as a preset, so there may
                        // be no document edit/rebuild. Reveal its controls in that case too.
                        numerator->setEnabled(isCustomScale);
                        denominator->setEnabled(isCustomScale);
                        rowLayout->setRowVisible(numerator, isCustomScale);
                        rowLayout->setRowVisible(denominator, isCustomScale);
                        QJsonValue extentValue = source;
                        if (index == 0)
                        {
                            extentValue = QJsonArray{width->value(), height->value()};
                        }
                        else if (index == OUTPUT_SIZE_MODE)
                        {
                            extentValue = QStringLiteral("OutputSize");
                        }
                        else if (index >= FIRST_VIEW_MODE)
                        {
                            const int32 divisor = index == FIRST_VIEW_MODE       ? 1
                                                  : index == FIRST_VIEW_MODE + 1 ? 2
                                                  : index == FIRST_VIEW_MODE + 2 ? QUARTER_DENOMINATOR
                                                                                 : denominator->value();
                            extentValue = QJsonObject{
                                {QStringLiteral("reference"), QStringLiteral("View")},
                                {QStringLiteral("scale"),
                                 QJsonArray{index < FIRST_VIEW_MODE + VIEW_PRESET_COUNT ? 1 : numerator->value(),
                                            divisor}}};
                        }
                        replaceSelectedField(QStringLiteral("extent"), extentValue);
                    });
            const auto commitExtent = [this, width, height]() {
                replaceSelectedField(QStringLiteral("extent"), QJsonArray{width->value(), height->value()});
            };
            connect(width, &QSpinBox::editingFinished, this, commitExtent);
            connect(height, &QSpinBox::editingFinished, this, commitExtent);
            outFields.addRow(isOutputSize == true ? QStringLiteral("Output resolution")
                             : isSizeNode == true ? QStringLiteral("Render resolution")
                                                  : name,
                             row);
        }
        else if (field.value().isDouble() == true)
        {
            QSpinBox* spin = new QSpinBox(&inoutParent);
            spin->setObjectName(QStringLiteral("renderGraphField_") + name);
            spin->setRange(1,
                           name == QStringLiteral("bytes") ? content::render_graph_format::MAX_RAY_BUFFER_BYTES
                                                           : MAX_EXTENT);
            if (name == QStringLiteral("bytes"))
            {
                spin->setSingleStep(content::render_graph_format::RAY_BUFFER_WORD_BYTES);
            }
            spin->setValue(field.value().toInt());
            connect(spin, &QSpinBox::editingFinished, this, [this, name, spin]() {
                replaceSelectedField(name, spin->value());
            });
            outFields.addRow(name, spin);
        }
        else
        {
            QLineEdit* line = new QLineEdit(field.value().toString(), &inoutParent);
            line->setObjectName(QStringLiteral("renderGraphField_") + name);
            connect(line, &QLineEdit::editingFinished, this, [this, name, line]() {
                replaceSelectedField(name, line->text());
            });
            outFields.addRow(name, line);
        }
    }
    populateScriptFields(mSelectedNode, outFields, inoutParent);
}

void RendererWorkspace::populateGraphSettings(QFormLayout& outFields, QWidget& inoutParent)
{
    const QJsonArray settings = QJsonDocument::fromJson(mDocument.GetDraft(manifestFile()))
                                    .object()
                                    .value(QStringLiteral("settings"))
                                    .toArray();
    if (settings.isEmpty() == true)
    {
        return;
    }
    RenderGraphSettingsEditor* editor = new RenderGraphSettingsEditor(settings, &inoutParent);
    editor->setEnabled(CanCreateSubgraph());
    connect(
        editor,
        &RenderGraphSettingsEditor::SettingEdited,
        this,
        [this, editor](const QString& identity, const QJsonValue& value) { setGraphSetting(identity, value, editor); });
    DisclosureButton& section = AddGraphDisclosureSection(outFields,
                                                          inoutParent,
                                                          QStringLiteral("Graph settings"),
                                                          *editor,
                                                          mIsGraphSettingsSectionExpanded);
    section.setObjectName(QStringLiteral("renderGraphToggleSettings"));
    connect(&section, &QToolButton::toggled, this, [this](bool isExpanded) {
        mIsGraphSettingsSectionExpanded = isExpanded;
    });
    QFormLayout* settingsFormOrNull = qobject_cast<QFormLayout*>(editor->layout());
    LUDUS_REQUIRE(settingsFormOrNull != nullptr);
    AddGraphPropertiesGrid(*settingsFormOrNull, inoutParent);
}

void RendererWorkspace::setGraphSetting(const QString& identity, const QJsonValue& value, QWidget* editOrigin)
{
    LUDUS_REQUIRE(editOrigin != nullptr);
    if (CanCreateSubgraph() == false)
    {
        return;
    }
    const QString file = manifestFile();
    QJsonObject manifest = QJsonDocument::fromJson(mDocument.GetDraft(file)).object();
    QJsonArray settings = manifest.value(QStringLiteral("settings")).toArray();
    for (qsizetype i = 0; i < settings.size(); ++i)
    {
        QJsonObject setting = settings[i].toObject();
        if (setting.value(QStringLiteral("id")).toString() != identity)
        {
            continue;
        }
        const QString type = setting.value(QStringLiteral("type")).toString();
        const bool isBoolean = type == QStringLiteral("Bool") && value.isBool() == true;
        const bool isNumber =
            (type == QStringLiteral("Float32") || type == QStringLiteral("UInt32")) && value.isDouble() == true &&
            value.toDouble() >= setting.value(QStringLiteral("minimum")).toDouble() &&
            value.toDouble() <= setting.value(QStringLiteral("maximum")).toDouble() &&
            (type != QStringLiteral("UInt32") || value.toDouble() == static_cast<float64>(value.toInteger()));
        if ((isBoolean == false && isNumber == false) || setting.value(QStringLiteral("value")) == value)
        {
            return;
        }
        setting.insert(QStringLiteral("value"), value);
        settings[i] = setting;
        manifest.insert(QStringLiteral("settings"), settings);
        documentEdited(mDocument.SetText(file, EncodeCanonicalJson(manifest)),
                       mInspector->isAncestorOf(editOrigin) == false,
                       editOrigin);
        return;
    }
}

void RendererWorkspace::editGraphSettingsOnCanvas()
{
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("renderGraphSettingsDialog"));
    dialog.setWindowTitle(QStringLiteral("Graph Settings"));
    QFormLayout* fields = new QFormLayout(&dialog);
    populateGraphSettings(*fields, dialog);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    fields->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    static_cast<void>(dialog.exec());
}

void RendererWorkspace::renderEdges()
{
    const QJsonObject configuration = selectedConfiguration();
    const QJsonArray edges = configuration.value(QStringLiteral("edges")).toArray();
    const QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    const QJsonArray outputs = configuration.value(QStringLiteral("outputs")).toArray();
    const QJsonArray inputs = configuration.value(QStringLiteral("inputs")).toArray();
    const bool hasSelection = mSelectedNodes.isEmpty() == false;
    const bool isSummaryVisible = hasSelection == false && configuration.isEmpty() == false;
    mGraphSummary->setVisible(isSummaryVisible);
    QWidget* summarySeparatorOrNull = mInspector->findChild<QWidget*>(QStringLiteral("renderGraphSummarySeparator"));
    if (summarySeparatorOrNull != nullptr)
    {
        summarySeparatorOrNull->setVisible(isSummaryVisible);
    }
    mConnections->setVisible(hasSelection == true && configuration.isEmpty() == false);
    QStringList outputNames;
    for (const QJsonValueConstRef output : outputs)
    {
        outputNames.append(output.toObject().value(QStringLiteral("id")).toString());
    }
    QStringList exportNames;
    for (const QJsonValueConstRef node : nodes)
    {
        if (node.toObject().value(QStringLiteral("kind")).toString() == QStringLiteral("Export"))
        {
            exportNames.append(node.toObject().value(QStringLiteral("id")).toString());
        }
    }
    // Plain counts first, then what the configuration produces, then the next step.
    QStringList summary{
        QStringLiteral("%1 · %2")
            .arg(nodes.size() == 1 ? QStringLiteral("1 node") : QStringLiteral("%1 nodes").arg(nodes.size()))
            .arg(edges.size() == 1 ? QStringLiteral("1 connection")
                                   : QStringLiteral("%1 connections").arg(edges.size()))};
    if (inputs.isEmpty() == false)
    {
        summary.append(QStringLiteral("Inputs: %1").arg(inputs.size()));
    }
    if (outputNames.isEmpty() == false)
    {
        summary.append(QStringLiteral("Outputs: ") + outputNames.join(QStringLiteral(", ")));
    }
    if (exportNames.isEmpty() == false)
    {
        summary.append(QStringLiteral("Exports: ") + exportNames.join(QStringLiteral(", ")));
    }
    summary.append(QString());
    summary.append(QStringLiteral("Select a node to edit its fields and connections, or right-click the canvas to "
                                  "add one."));
    mGraphSummary->setText(summary.join(QLatin1Char('\n')));
    if (hasSelection == false)
    {
        // Pickers and the filtered list are built only for a selection: no per-node port lookups at rest.
        mEdges->setRowCount(0);
        mEdgeFrom->clear();
        mEdgeTo->clear();
        return;
    }
    const QSet<QString> selected(mSelectedNodes.cbegin(), mSelectedNodes.cend());
    const auto getNode = [](const QString& endpoint) { return endpoint.section(QLatin1Char('.'), 0, 0); };
    QVector<QPair<QString, QString>> rows;
    for (const QJsonValueConstRef value : edges)
    {
        const QString from = value.toObject().value(QStringLiteral("from")).toString();
        const QString to = value.toObject().value(QStringLiteral("to")).toString();
        if (selected.contains(getNode(from)) == true || selected.contains(getNode(to)) == true)
        {
            rows.append({from, to});
        }
    }
    for (const QJsonValueConstRef value : outputs)
    {
        const QString source = value.toObject().value(QStringLiteral("source")).toString();
        if (source.isEmpty() == false && selected.contains(getNode(source)) == true)
        {
            rows.append(
                {source, QStringLiteral("#outputs.") + value.toObject().value(QStringLiteral("id")).toString()});
        }
    }
    mConnectionsHeading->setText(
        mSelectedNodes.size() == 1
            ? QStringLiteral("Connections of %1 (%2)").arg(mSelectedNodes.first()).arg(rows.size())
            : QStringLiteral("Connections of %1 selected nodes (%2)").arg(mSelectedNodes.size()).arg(rows.size()));
    mEdges->setRowCount(static_cast<int32>(rows.size()));
    for (qsizetype i = 0; i < rows.size(); ++i)
    {
        mEdges->setItem(static_cast<int32>(i), 0, new QTableWidgetItem(rows.at(i).first));
        mEdges->setItem(static_cast<int32>(i), 1, new QTableWidgetItem(rows.at(i).second));
    }
    // Real endpoints only, the selection's own ports first so the common edit is the first choice.
    QStringList selectedProducers;
    QStringList otherProducers;
    QStringList selectedConsumers;
    QStringList otherConsumers;
    for (const RenderGraphPort& port : ReadRenderGraphInterfacePorts(inputs))
    {
        otherProducers.append(QStringLiteral("input.") + port.Id);
    }
    for (const QJsonValueConstRef value : nodes)
    {
        const QJsonObject node = value.toObject();
        const QString identity = node.value(QStringLiteral("id")).toString();
        RenderGraphNodePorts ports;
        if (GetRenderGraphNodePorts(mDocument, node, ports) == false)
        {
            continue;
        }
        const bool isSelected = selected.contains(identity);
        for (const RenderGraphPort& port : std::as_const(ports.Outputs))
        {
            (isSelected == true ? selectedProducers : otherProducers).append(identity + QLatin1Char('.') + port.Id);
        }
        for (const RenderGraphPort& port : std::as_const(ports.Inputs))
        {
            (isSelected == true ? selectedConsumers : otherConsumers).append(identity + QLatin1Char('.') + port.Id);
        }
    }
    for (const QString& output : std::as_const(outputNames))
    {
        otherConsumers.append(QStringLiteral("#outputs.") + output);
    }
    const auto fill = [](QComboBox& outPicker, const QStringList& first, const QStringList& rest) {
        const QString previous = outPicker.currentText();
        const QSignalBlocker blocker(&outPicker);
        outPicker.clear();
        outPicker.addItems(first);
        if (first.isEmpty() == false && rest.isEmpty() == false)
        {
            outPicker.insertSeparator(outPicker.count());
        }
        outPicker.addItems(rest);
        // An empty previous choice would match the separator, which has no text.
        const int32 index = previous.isEmpty() == true ? -1 : outPicker.findText(previous);
        outPicker.setCurrentIndex(index >= 0 ? index : (outPicker.count() > 0 ? 0 : -1));
    };
    fill(*mEdgeFrom, selectedProducers, otherProducers);
    fill(*mEdgeTo, selectedConsumers, otherConsumers);
}

void RendererWorkspace::rememberSourceSplitter()
{
    if (mIsChromeVisible == true && mIsCodeFocused == false)
    {
        const bool isVisible = mSourceSplit->sizes().value(1) > 0;
        const QSignalBlocker blocker(mSourceInterfaceToggle);
        mSourceInterfaceToggle->setChecked(isVisible);
        QSettings().setValue(QStringLiteral("renderGraph/shaderApiVisible"), isVisible);
        if (isVisible == true)
        {
            QSettings().setValue(QStringLiteral("renderGraph/sourceSplit"), mSourceSplit->saveState());
        }
    }
}

void RendererWorkspace::updateSourceInterfaceVisibility()
{
    const QString file = shaderInterfaceFile();
    const bool isGraphCode = mShaderCodeArea.isNull() == false;
    const bool isShader = mDocument.GetFiles().contains(file) == true &&
                          (file.endsWith(QStringLiteral(".slang")) || file.endsWith(QStringLiteral(".lusl")));
    mSourceInterfaceToggle->setEnabled(isShader);
    QWidget* interfacePage = mSourceInterface->parentWidget();
    const bool shouldShow = isShader == true && mSourceInterfaceToggle->isChecked() == true &&
                            (isGraphCode == true ? mIsCodeFocused == false : mIsChromeVisible == true);
    if (shouldShow == false && interfacePage->isHidden() == false && mSourceSplit->sizes().value(1) > 0)
    {
        QSettings().setValue(QStringLiteral("renderGraph/sourceSplit"), mSourceSplit->saveState());
    }
    const QSignalBlocker splitterBlocker(mSourceSplit);
    interfacePage->setVisible(shouldShow);
    if (shouldShow == true)
    {
        if (RenderGraphShaderAssistance* assistanceOrNull = activeShaderAssistance();
            assistanceOrNull != nullptr && (isGraphCode == true || mViews->currentIndex() == SOURCE_VIEW))
        {
            assistanceOrNull->RequestResourceApi();
        }
        static_cast<void>(
            mSourceSplit->restoreState(QSettings().value(QStringLiteral("renderGraph/sourceSplit")).toByteArray()));
    }
}

void RendererWorkspace::updateSourceInterfaceContents()
{
    const QString file = shaderInterfaceFile();
    const QByteArray manifest = mDocument.GetDraft(manifestFile());
    RenderGraphShaderAssistance* assistanceOrNull = activeShaderAssistance();
    const QJsonArray resources = assistanceOrNull == nullptr ? QJsonArray{} : assistanceOrNull->GetResourceApi();
    const RenderGraphShaderTarget target = getBindingTarget();
    mPassBindings->Refresh(mDocument,
                           target,
                           resources,
                           assistanceOrNull != nullptr && assistanceOrNull->HasCurrentResourceApi() == true);
    const QByteArray source = mDocument.GetDraft(file);
    bool canAddBufferAccess = false;
    for (const QJsonValueConstRef entry : resources)
    {
        if (target.Program.isEmpty() == true || entry.toObject().value(QStringLiteral("program")) == target.Program)
        {
            canAddBufferAccess =
                canAddBufferAccess == true || entry.toObject().value(QStringLiteral("needs_upgrade")).toBool() == true;
        }
    }
    for (const QJsonValueConstRef entry : FindShaderBufferCallbacks(manifest, file))
    {
        if (canAddBufferAccess == true)
        {
            break;
        }
        const QJsonObject callback = entry.toObject();
        if (target.Program.isEmpty() == false && callback.value(QStringLiteral("id")) != target.Program)
        {
            continue;
        }
        QString ignored;
        const QByteArray updated = AddShaderBufferParameter(source,
                                                            callback.value(QStringLiteral("function")).toString(),
                                                            file.endsWith(QStringLiteral(".lusl")),
                                                            ignored);
        canAddBufferAccess = canAddBufferAccess || (updated.isNull() == false && updated != source) ||
                             callback.value(QStringLiteral("graph_resources")) == QJsonValue(false);
    }
    mAddShaderBufferAccess->setVisible(canAddBufferAccess == true && assistanceOrNull != nullptr);
    QMap<QString, QByteArray> sources;
    for (const QString& draftFile : mDocument.GetFiles())
    {
        if (IsRenderGraphShaderSource(draftFile) == true)
        {
            sources.insert(QDir::cleanPath(draftFile), mDocument.GetDraft(draftFile));
        }
    }
    UpdateShaderInterfaceView(*mSourceInterface,
                              file,
                              DescribeShaderInterface(manifest, file, sources, resources, target.Program));
}

void RendererWorkspace::renderSourceStatus()
{
    if (mDocument.IsLoaded() == false)
    {
        SetSourceStatus(*mSourceStatus, QStringLiteral("Open a render graph to edit its sources."));
        return;
    }
    QString state =
        mDocument.IsDirty() == true ? QStringLiteral("Unsaved · Save publishes files.") : QStringLiteral("Saved.");
    if (mDocument.IsBuiltIn() == true)
    {
        state = mDocument.IsDirty() == true ? QStringLiteral("Unsaved · Save creates a project copy.")
                                            : QStringLiteral("Engine default · edits start a project copy.");
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsRenderingWorkspaceVisible == true)
    {
        // The World consumer owns the frame and build caption in this layout.
        SetSourceStatus(*mSourceStatus, state, GetRenderProblem());
        return;
    }
#endif
    if (IsBuildPending() == true)
    {
        state += QStringLiteral(" Compiling / validating; preview retained.");
    }
    else if (mSourceProblem.isEmpty() == false)
    {
        state += QStringLiteral(" Source conflict; see Error List. Preview retained.");
    }
    else if (mHasResult == true && mLastResult.IsSuccessful == false && mLastResult.IsCancelled == false)
    {
        const bool isCurrent =
            (mLastResult.HasSourceSites() == false || isCurrentDiagnosticRevision(mLastResult.Request) == true) &&
            mLastResult.Request.InputIdentity.isEmpty() == false &&
            mLastResult.Request.InputIdentity == getBuildIdentity(RenderGraphSource::Draft);
        if (isCurrent == true && mLastResult.Code == QStringLiteral("RenderGraphBuildResourceContract"))
        {
            state += QStringLiteral(" Draft revision %1 rejected. See Error List for the binding and repair.")
                         .arg(mLastResult.Request.DraftRevision);
        }
        else
        {
            state += isCurrent == true ? QStringLiteral(" Build / validation failed; see Error List.")
                                       : QStringLiteral(" Earlier build / validation failed; validate current edits.");
        }
    }
    else if (GetRenderProblem().isEmpty() == false)
    {
        state += QStringLiteral(" Preview blocked; see Error List. Last drawable view retained.");
    }
    else
    {
        state += mIsLivePreviewEnabled == true
                     ? QStringLiteral(" Live Preview builds saved sources and paused shader drafts.")
                     : QStringLiteral(" Live Preview off · use Build & Preview.");
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewOrNull != nullptr)
    {
        const graphics::renderer::RenderGraphCandidateState candidate = mPreviewOrNull->GetReport().Candidate;
        if (candidate == graphics::renderer::RenderGraphCandidateState::Preparing ||
            candidate == graphics::renderer::RenderGraphCandidateState::NeedsUpdate)
        {
            state += QStringLiteral(" Preparing preview; last drawable view retained.");
        }
    }
    if (mPreviewOrNull != nullptr && mPreviewOrNull->GetPresentedGeneration() != 0)
    {
        state += QStringLiteral(" Showing generation %1.").arg(mPreviewOrNull->GetPresentedGeneration());
        if (mPreviewOrNull->HasPresentedCatalogue() == true)
        {
            const RenderGraphPreviewSource& source = mPreviewOrNull->GetActiveSource();
            if (source.InputIdentity.isEmpty() == false)
            {
                state += QStringLiteral(" Source revision %1%2.")
                             .arg(source.SourceRevision)
                             .arg(source.InputIdentity == getBuildIdentity(RenderGraphSource::Draft)
                                      ? QStringLiteral(" · current renderer inputs")
                                      : QStringLiteral(" · earlier renderer inputs"));
            }
        }
    }
    else
    {
        state += QStringLiteral(" No graph frame presented yet.");
    }
#else
    state += QStringLiteral(" GPU preview unavailable in this editor build.");
#endif
    SetSourceStatus(*mSourceStatus,
                    QStringLiteral("Draft r%1 · %2").arg(mDocument.GetRevision()).arg(state),
                    GetRenderProblem());
}

ShaderFormatContext RendererWorkspace::GetShaderFormatContext(const CodeDocumentTab* tabOrNull) const
{
    const QString file = tabOrNull == nullptr ? mSourceFile->currentText() : tabOrNull->GetPath();
    return ShaderFormatContext
    {
        .ProjectRoot = mProjectRoot,
        .SourcePath = QDir(mDocument.GetPackageRoot()).filePath(file),
        .ToolingRoot = mTooling.ToolingRoot,
        .PythonPath = mTooling.PythonPath,
    };
}

void RendererWorkspace::renderSource()
{
    if (mShaderCodeArea.isNull() == false)
    {
        refreshShaderCodeTabs();
        updateGraphCodeContext();
        return;
    }
    const QString file = mSourceFile->currentText();
    const QString navigationScope =
        mDocument.GetPackageRoot() + QChar::Null + mDocument.GetRootGraph() + QChar::Null + QString::number(mEpoch);
    mSource->GetNavigation().BeginSource(navigationScope, file, mDocument.GetFiles());
    mSourceAssistance->Update(mProjectRoot, mEpoch, manifestFile(), file, mBuildSettings);
    const QByteArray fileUtf8 = file.toUtf8();
    mSource->SetLanguage(CodeLanguageRegistry::Get().ClassifyFileName(
        foundation::BorrowedView<const char>(fileUtf8.constData(), static_cast<foundation::usize>(fileUtf8.size()))));
    mSourceDocument.Bind(file, mEpoch);
    mSourceController->Bind(file.isEmpty() == false && mDocument.IsLoaded() == true ? &mSourceDocument : nullptr);
    if (file.isEmpty() == true)
    {
        mSource->setPlainText({});
    }
    mSource->GetNavigation().EndSource();
    mSource->setEnabled(file.isEmpty() == false);
    mSourceFormatting->UpdateAvailability();
    updateSourceInterfaceVisibility();
    updateSourceInterfaceContents();
    updateSourceDiagnostics(false);
    refreshShaderCodeTabs();
}

void RendererWorkspace::updateSourceDiagnostics(bool isNewResult)
{
    if (mShaderCodeArea.isNull() == false)
    {
        if (isNewResult == true)
        {
            refreshGraphCodeDiagnostics();
        }
        return;
    }
    const QString file = mSourceFile->currentText();
    const uint64 request = mHasResult == true ? mLastResult.Request.Request : 0;
    if (isNewResult == false && request == mSourceDiagnosticsRequest && mEpoch == mSourceDiagnosticsEpoch &&
        file == mSourceDiagnosticsFile)
    {
        return;
    }
    mSourceDiagnosticsRequest = request;
    mSourceDiagnosticsEpoch = mEpoch;
    mSourceDiagnosticsFile = file;
    applySourceDiagnostics(*mSource, file);
}

void RendererWorkspace::applySourceDiagnostics(CodeEditor& inoutEditor, const QString& file)
{
    QList<CodeDiagnostic> diagnostics;
    // A successful build's warnings mark their lines too.
    const int32 count = mHasResult == true ? GetDiagnosticCount() : 0;
    // Without a structured batch, row 0 summarizes the compiler rows that follow it.
    const int32 first =
        mLastResult.Diagnostics.isEmpty() == false && count == mLastResult.Diagnostics.size() + 1 ? 1 : 0;
    for (int32 row = first; row < count && file.isEmpty() == false; ++row)
    {
        const QJsonObject diagnostic = mLastResult.GetDiagnostic(row);
        const QJsonObject location = diagnostic.value(QStringLiteral("location")).toObject();
        if (location.contains(QStringLiteral("generated")) == true ||
            QDir::cleanPath(location.value(QStringLiteral("source")).toString()) != QDir::cleanPath(file) ||
            location.value(QStringLiteral("line")).toInt() < 1)
        {
            continue;
        }
        const CodeDiagnostic entry =
        {
            .Line = location.value(QStringLiteral("line")).toInt(),
            .Column = location.value(QStringLiteral("column")).toInt(),
            .Length = location.value(QStringLiteral("length")).toInt(),
            .Severity = diagnostic.value(QStringLiteral("severity"))
                                    .toString()
                                    .compare(QLatin1StringView("warning"), Qt::CaseInsensitive) == 0
                            ? CodeDiagnosticSeverity::Warning
                            : CodeDiagnosticSeverity::Error,
            .Message = DescribeRenderGraphDiagnostic(diagnostic),
        };
        // Several programs and targets can compile one file and repeat the same message.
        bool isDuplicate = false;
        for (const CodeDiagnostic& existing : diagnostics)
        {
            isDuplicate = isDuplicate || (existing.Line == entry.Line && existing.Column == entry.Column &&
                                          existing.Length == entry.Length && existing.Severity == entry.Severity &&
                                          existing.Message == entry.Message);
        }
        if (isDuplicate == false)
        {
            diagnostics.append(entry);
        }
    }
    // The report matches this text only if its sources are unchanged and it compiled what the
    // view shows: a saved-source build does not describe unsaved edits.
    const bool isCurrent = (mLastResult.Request.InputIdentity.isEmpty() == true ||
                            mLastResult.Request.InputIdentity == getBuildIdentity(mLastResult.Request.Source)) &&
                           (mLastResult.Request.Source == RenderGraphSource::Draft ||
                            mDocument.GetDraft(file) == mDocument.GetSaved(file));
    inoutEditor.SetDiagnostics(diagnostics, isCurrent);
}

void RendererWorkspace::updateCanvasDiagnostics()
{
    RenderGraphDiagnostics& diagnostics = mCanvas->GetDiagnostics();
    if (mHasResult == false)
    {
        diagnostics.Reset();
        return;
    }
    const QByteArray captured = mLastResult.Request.InputIdentity;
    RenderGraphDiagnosticFreshness freshness = RenderGraphDiagnosticFreshness::Unverified;
    if (captured.isEmpty() == false)
    {
        const bool isCurrent =
            (mLastResult.HasSourceSites() == false || isCurrentDiagnosticRevision(mLastResult.Request) == true) &&
            captured == getBuildIdentity(mLastResult.Request.Source) &&
            captured == getBuildIdentity(RenderGraphSource::Draft);
        freshness = isCurrent == true ? RenderGraphDiagnosticFreshness::Current : RenderGraphDiagnosticFreshness::Stale;
    }
    diagnostics.Refresh(freshness);
}

void RendererWorkspace::renderStatus()
{
    updateResourceInspection();
    updateCanvasDiagnostics();
    mCanvas->GetExecutionPlan().Refresh(mConfiguration->currentText());
    renderSourceStatus();
    if (mCreation.IsActive() == true)
    {
        mStatus->setText(QStringLiteral("Creating the graph and shader sources in your project..."));
    }
    else if (mJob.IsActive() == true)
    {
        mStatus->setText(QStringLiteral("Updating render graph; keeping the last working preview..."));
    }
    else if (mDocument.IsLoaded() == false)
    {
        mPath->setText(QStringLiteral("No render graph is open."));
        mPath->setToolTip({});
        mStatus->setText(QStringLiteral("Choose New Graph to create a graph in this project, or Open Graph "
                                        "to edit an existing one."));
    }
    else if (isUneditedBuiltIn() == true)
    {
        const QString destination = QDir(mProjectRoot).relativeFilePath(mDocument.GetPackageRoot());
        mPath->setText(QStringLiteral("Engine default renderer"));
        mPath->setToolTip(QStringLiteral("Read-only and versioned with the engine. Editing it starts a project copy "
                                         "that Save creates in %1/.")
                              .arg(destination));
        mStatus->setText(QStringLiteral("Engine default renderer (read-only). This project has no render graph of "
                                        "its own; edits start one in %1/.")
                             .arg(destination));
    }
    else if (mDocument.IsBuiltIn() == true)
    {
        // Customized but unsaved: the draft belongs to the project, the files do not exist yet.
        const QString destination = QDir(mProjectRoot).relativeFilePath(mDocument.GetPackageRoot());
        mPath->setText(QStringLiteral("%1/%2 (new, unsaved)").arg(destination, mDocument.GetRootGraph()));
        mPath->setToolTip(QStringLiteral("Customized from the engine default. Save creates the package in %1/; "
                                         "undoing every edit returns to the default.")
                              .arg(destination));
        mStatus->setText(QStringLiteral("Customizing the engine default - draft revision %1. Save creates %2/ in the "
                                        "project; Undo returns to the default.")
                             .arg(mDocument.GetRevision())
                             .arg(destination));
    }
    else
    {
        mPath->setText(
            QDir(mProjectRoot).relativeFilePath(QDir(mDocument.GetPackageRoot()).filePath(mDocument.GetRootGraph())));
        mPath->setToolTip({});
        QString text = QStringLiteral("%1 - draft revision %2, %3.")
                           .arg(mDocument.GetRootGraph())
                           .arg(mDocument.GetRevision())
                           .arg(mDocument.IsDirty() == true ? QStringLiteral("unsaved changes; Save publishes files")
                                                            : QStringLiteral("matches saved sources"));
        if (mIsValidated == true)
        {
            text += mValidatedRevision == mDocument.GetRevision()
                        ? QStringLiteral(" Validated.")
                        : QStringLiteral(" Last validation describes revision %1.").arg(mValidatedRevision);
        }
        mStatus->setText(text);
    }
    if (GetRenderProblem().isEmpty() == false)
    {
        mStatus->setText(GetRenderProblem());
    }
    const bool isListed = IsRenderProblemInErrorList();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const bool hasRecovery = mPreviewRecoveryOrNull != nullptr && mPreviewRecoveryOrNull->HasProblem() == true;
#else
    constexpr bool hasRecovery = false;
#endif
    mProblemChip->setVisible(isListed == true && hasRecovery == false);
    mStatusPanel->setVisible(isListed == false && hasRecovery == false);
    mProblemChip->setToolTip(
        isListed == true ? GetRenderProblem() + QStringLiteral("\n\nClick to show it in the Error List.") : QString());
    updateActions();
}

bool RendererWorkspace::isUneditedBuiltIn() const
{
    return mDocument.IsBuiltIn() == true && mDocument.IsDirty() == false;
}

void RendererWorkspace::updateActions()
{
    const bool isOpen = mDocument.IsLoaded();
    const bool canCreate = CanCreateGraph();
    mCreateFirst->setEnabled(canCreate);
    mContent->setCurrentIndex(isOpen == true ? 1 : 0);
    mEmptyMessage->setText(
        mProjectRoot.isEmpty() == true
            ? QStringLiteral("Open a game project to create or edit its render graphs.")
            : QStringLiteral("Create your first render graph\n\n"
                             "Graphs and shader sources are saved in this project's graphs folder.\n"
                             "Create a graph, then use Build & Preview with an open World viewport."));
    mConfiguration->setEnabled(CanBuild());
    mPreviewButton->setEnabled(CanBuild() == true && mPreviewOrNull != nullptr);
    mCustomize->setVisible(mDocument.IsBuiltIn() == true);
    mCustomize->setEnabled(mDocument.IsBuiltIn() == true && canCreate == true);
    Q_EMIT CommandsChanged();
}

void RendererWorkspace::replaceSelectedField(const QString& field, const QJsonValue& value)
{
    QJsonObject node = selectedNode();
    if (node.isEmpty() == true || node.value(field) == value)
    {
        return;
    }
    node.insert(field, value);
    if (field == QStringLiteral("extent") &&
        node.value(QStringLiteral("kind")).toString() == QStringLiteral("RenderSize"))
    {
        if (value.toString() == QStringLiteral("OutputSize"))
        {
            node.insert(QStringLiteral("scale"), QJsonArray{1, 1});
        }
        else
        {
            node.remove(QStringLiteral("scale"));
        }
    }
    // Authored raster modes and texture-type choices carry their dependent fields explicitly.
    if (field == QStringLiteral("mode") && node.value(QStringLiteral("kind")) != QStringLiteral("Antialias"))
    {
        if (value.toString() == QStringLiteral("DepthOnly"))
        {
            node.remove(QStringLiteral("color_load"));
            node.remove(QStringLiteral("color_store"));
        }
        else
        {
            node.insert(QStringLiteral("color_load"), QStringLiteral("Clear"));
            node.insert(QStringLiteral("color_store"), QStringLiteral("Store"));
        }
    }
    if (field == QStringLiteral("type") && node.contains(QStringLiteral("format")) == true)
    {
        node.insert(QStringLiteral("format"),
                    value.toString() == QStringLiteral("DepthTexture") ? QStringLiteral("Depth32Float")
                                                                       : QStringLiteral("RGBA8Unorm"));
    }
    // A new Subgraph asset keeps its configuration only when that asset defines it;
    // otherwise it follows the asset's authored default, or its first configuration.
    QJsonObject graph;
    if (field == QStringLiteral("asset") &&
        node.value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph") &&
        mDocument.GetGraph(value.toString(), graph) == true)
    {
        QStringList configurations;
        const QJsonArray records = graph.value(QStringLiteral("configurations")).toArray();
        for (const QJsonValueConstRef record : records)
        {
            configurations.append(record.toObject().value(QStringLiteral("id")).toString());
        }
        const QString authoredDefault = graph.value(QStringLiteral("default")).toString();
        if (configurations.contains(node.value(QStringLiteral("configuration")).toString()) == false &&
            configurations.isEmpty() == false)
        {
            node.insert(QStringLiteral("configuration"),
                        configurations.contains(authoredDefault) == true ? authoredDefault : configurations.first());
        }
    }
    replaceSelectedNode(node);
}

void RendererWorkspace::setSelectedNodeEnabled(bool isEnabled)
{
    const QJsonObject node = selectedNode();
    if (CanDisableRenderGraphNode(node.value(QStringLiteral("kind")).toString()) == false ||
        IsRenderGraphNodeEnabled(node) == isEnabled)
    {
        return;
    }
    const RenderGraphDocumentStatus status =
        mDocument.ToggleNodeEnabled(mSelectedFile, mSelectedConfiguration, mSelectedNode);
    documentEdited(status);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        renderInspector();
        Q_EMIT NodeFieldsChanged(nullptr);
        Q_EMIT NodeOperationFailed(mStatus->text());
    }
}

void RendererWorkspace::replaceSelectedNode(const QJsonObject& node)
{
    QString error;
    const RenderGraphDocumentStatus status = mDocument.ReplaceNode(mSelectedFile, mSelectedConfiguration, node, &error);
    documentEdited(status);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        renderInspector();
        Q_EMIT NodeFieldsChanged(nullptr);
        if (error.isEmpty() == false)
        {
            mStatus->setText(error);
        }
        Q_EMIT NodeOperationFailed(mStatus->text());
    }
}

bool RendererWorkspace::CanRemoveUnusedShaders() const
{
    return mDocument.IsLoaded() == true && IsJobActive() == false && mSourceProblem.isEmpty() == true;
}

bool RendererWorkspace::RemoveUnusedShaders()
{
    if (CanRemoveUnusedShaders() == false || ReloadSourcesFromDisk() == false)
    {
        return false;
    }
    commitFocusedField();
    mSourceEditDebounce.stop();
    mSourceController->BreakUndoGroup();
    QStringList programs;
    QStringList sources;
    QString error;
    const RenderGraphDocumentStatus status = mDocument.RemoveUnusedShaders(programs, sources, error);
    documentEdited(status);
    mStatus->setText(status == RenderGraphDocumentStatus::Ok
                         ? QStringLiteral("Removed %1 unused shader programs and %2 source files from the draft. "
                                          "Shared or included sources were retained. Save to publish; Undo to restore.")
                               .arg(programs.size())
                               .arg(sources.size())
                         : error);
    if (status == RenderGraphDocumentStatus::Ok && programs.isEmpty() == true)
    {
        mStatus->setText(QStringLiteral("No unused shader programs found in the loaded package."));
    }
    return status == RenderGraphDocumentStatus::Ok;
}

bool RendererWorkspace::RemoveSelectedSubgraphLibrary()
{
    if (CanRemoveUnusedShaders() == false || ReloadSourcesFromDisk() == false)
    {
        mStatus->setText(QStringLiteral("Wait for the running job and resolve external source conflicts before "
                                        "deleting a Subgraph and its library."));
        return false;
    }
    const QString node = mSelectedNode;
    if (mSelectedNodes.size() > 1 ||
        selectedNode().value(QStringLiteral("kind")).toString() != QStringLiteral("Subgraph"))
    {
        mStatus->setText(QStringLiteral("Select one Subgraph node on the canvas to delete it with its library."));
        return false;
    }
    mSourceEditDebounce.stop();
    mSourceController->BreakUndoGroup();
    RenderGraphLibraryRemoval removal;
    QString error;
    const RenderGraphDocumentStatus status =
        mDocument.RemoveSubgraphLibrary(mSelectedFile, mCanvas->GetConfiguration(), node, removal, error);
    if (status == RenderGraphDocumentStatus::Ok)
    {
        mSelectedNode.clear();
        mSelectedNodes.clear();
    }
    documentEdited(status);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        mStatus->setText(error);
    }
    else if (removal.Graphs.isEmpty() == true)
    {
        mStatus->setText(
            QStringLiteral("Deleted Subgraph %1. Its library is still used by %2, so the library and its "
                           "shaders were kept. Save to publish; Undo to restore.")
                .arg(node, removal.RetainedBy.isEmpty() == true ? QStringLiteral("the package") : removal.RetainedBy));
    }
    else
    {
        mStatus->setText(QStringLiteral("Deleted Subgraph %1 with %2, %3 shader programs and %4 source files from the "
                                        "draft. Sources other shaders include were kept. Save to publish; Undo to "
                                        "restore.")
                             .arg(node, removal.Graphs.join(QStringLiteral(", ")))
                             .arg(removal.Programs.size())
                             .arg(removal.Sources.size()));
    }
    return status == RenderGraphDocumentStatus::Ok;
}

bool RendererWorkspace::CanCreateSubgraph() const
{
    return mDocument.IsLoaded() == true && mCanvas->GetConfiguration().isEmpty() == false && IsJobActive() == false &&
           mSourceProblem.isEmpty() == true;
}

bool RendererWorkspace::PromptCreateSubgraph()
{
    if (CanCreateSubgraph() == false)
    {
        return false;
    }
    bool isAccepted = false;
    const QString suggested = selectedNode().value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph")
                                  ? mSelectedNode
                                  : QString();
    const QString prompt = suggested.isEmpty() == true ? QStringLiteral("Name (creates <name>.lurender.json):")
                                                       : QStringLiteral("Create a new source for Subgraph '%1'.\n"
                                                                        "Name (creates <name>.lurender.json):")
                                                             .arg(suggested);
    const QString name = QInputDialog::getText(this,
                                               QStringLiteral("Create Subgraph"),
                                               prompt,
                                               QLineEdit::Normal,
                                               suggested,
                                               &isAccepted)
                             .trimmed();
    return isAccepted == true && CreateSubgraph(name) == true;
}

bool RendererWorkspace::CreateSubgraph(const QString& name)
{
    if (CanCreateSubgraph() == false)
    {
        return false;
    }
    const QString node =
        selectedNode().value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph") ? mSelectedNode : name;
    const RenderGraphDocumentStatus status =
        mDocument.CreateSubgraph(mCanvas->GetFile(), mCanvas->GetConfiguration(), node, name);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        mStatus->setText(QStringLiteral("Cannot create subgraph. Use a unique name beginning with an ASCII letter, "
                                        "followed by letters, digits, '_' or '-' (up to 63 characters). "
                                        "Existing files and non-Subgraph nodes are never replaced. %1")
                             .arg(DescribeStatus(status)));
        return false;
    }
    const QString asset = name + QStringLiteral(".lurender.json");
    static_cast<void>(mCanvas->GetHistory().PrepareSubgraph(node, asset, QStringLiteral("Default")));
    mSelectedFile = asset;
    mSelectedConfiguration = QStringLiteral("Default");
    mSelectedNode.clear();
    mSelectedNodes.clear();
    documentEdited(status);
    mSourceFile->setCurrentText(asset);
    mViews->setCurrentIndex(CANVAS_VIEW);
    mStatus->setText(
        QStringLiteral("Created %1 as an empty draft. Add nodes on the canvas; choose Edit Inputs / Outputs "
                       "to define its interface. Save publishes the file.")
            .arg(asset));
    return true;
}

QStringList RendererWorkspace::GetSelectedShaderSources() const
{
    const QJsonObject node = selectedNode();
    if (IsPipelineNode(node.value(QStringLiteral("kind")).toString()) == true)
    {
        QStringList sources;
        const QJsonObject manifest = QJsonDocument::fromJson(mDocument.GetDraft(manifestFile())).object();
        const QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
        QJsonObject effective;
        QString optionError;
        if (ResolveRenderGraphPipelineOptions(node, effective, optionError) == false)
        {
            return {};
        }
        const QJsonArray shaders = effective.value(QStringLiteral("shaders")).toArray();
        for (const QJsonValueConstRef shader : shaders)
        {
            for (const QJsonValueConstRef program : programs)
            {
                const QJsonObject record = program.toObject();
                const QString source = record.value(QStringLiteral("source")).toString();
                if (record.value(QStringLiteral("id")) == shader.toObject().value(QStringLiteral("program")) &&
                    mDocument.GetFiles().contains(source) == true && sources.contains(source) == false)
                {
                    sources.append(source);
                }
            }
        }
        return sources;
    }
    if (node.value(QStringLiteral("kind")).toString() != QStringLiteral("Raster"))
    {
        return {};
    }
    const QString material = node.value(QStringLiteral("material")).toString();
    const QString mode = node.value(QStringLiteral("mode")).toString();
    if ((material != QStringLiteral("DefaultOpaque") && material != QStringLiteral("DefaultMasked")) ||
        (mode != QStringLiteral("ColorAndDepth") && mode != QStringLiteral("DepthOnly")))
    {
        return {};
    }
    const QString techniqueId = (material == QStringLiteral("DefaultMasked") ? QStringLiteral("DefaultStaticMasked.")
                                                                             : QStringLiteral("DefaultStaticOpaque.")) +
                                node.value(QStringLiteral("mode")).toString();
    const QJsonObject manifest = QJsonDocument::fromJson(mDocument.GetDraft(manifestFile())).object();
    QStringList programIds;
    const QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    for (const QJsonValueConstRef value : techniques)
    {
        const QJsonObject technique = value.toObject();
        if (technique.value(QStringLiteral("id")).toString() == techniqueId)
        {
            programIds = {technique.value(QStringLiteral("vertex")).toString(),
                          technique.value(QStringLiteral("fragment")).toString()};
        }
    }
    QStringList sources;
    const QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    for (const QJsonValueConstRef value : programs)
    {
        const QJsonObject program = value.toObject();
        const QString source = program.value(QStringLiteral("source")).toString();
        if (programIds.contains(program.value(QStringLiteral("id")).toString()) == true &&
            mDocument.GetFiles().contains(source) == true && sources.contains(source) == false)
        {
            sources.append(source);
        }
    }
    return sources;
}

void RendererWorkspace::activateSelectedNode()
{
    const QJsonObject node = selectedNode();
    if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph"))
    {
        openSubgraph(node.value(QStringLiteral("asset")).toString(),
                     node.value(QStringLiteral("configuration")).toString(),
                     mSelectedNode);
        return;
    }
    editNodeOnCanvas();
}

void RendererWorkspace::expandSceneBundle(bool isExpanded)
{
    if (isExpanded == true)
    {
        const RenderGraphDocumentStatus status =
            mDocument.ExpandSceneBundle(mSelectedFile, mSelectedConfiguration, mSelectedNode);
        if (status != RenderGraphDocumentStatus::Ok)
        {
            documentEdited(status);
            return;
        }
    }
    mCanvas->SetSceneBundleExpanded(mSelectedNode, isExpanded);
    documentEdited(RenderGraphDocumentStatus::Ok);
}

void RendererWorkspace::enableSceneMaterials()
{
    QString error;
    const RenderGraphDocumentStatus status = mDocument.EnableSceneMaterials(error);
    documentEdited(status);
    mStatus->setText(
        status == RenderGraphDocumentStatus::Ok
            ? QStringLiteral("Scene materials enabled. Open the new closest-hit shader from View Shaders "
                             "to use EvaluateMaterial(scene, hit). Original callbacks are preserved. Save to publish.")
            : error);
}

void RendererWorkspace::makeSceneCompute()
{
    QJsonObject candidate;
    if (MakeSceneComputeNode(selectedNode(), candidate) == false)
    {
        mStatus->setText(QStringLiteral("Select a ComputePipeline without a Scene input. The draft was preserved."));
        return;
    }
    QString error;
    const RenderGraphDocumentStatus status =
        mDocument.ReplaceNode(mSelectedFile, mSelectedConfiguration, candidate, &error);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        mStatus->setText(error.isEmpty() == true ? DescribeStatus(status) : error);
        return;
    }
    documentEdited(status);
    mStatus->setText(QStringLiteral("%1 is a scene compute pass. Connect a Scene and a camera View, then add a "
                                    "compute shader for the scene-aware stub. Save to publish.")
                         .arg(mSelectedNode));
}

void RendererWorkspace::showNodeContextMenu(const QPoint& globalPosition,
                                            bool isNodeContext,
                                            bool isConfigurationContext)
{
    QMenu menu(this);
    menu.setObjectName(isNodeContext == true ? QStringLiteral("renderGraphNodeMenu")
                                             : QStringLiteral("renderGraphBackgroundMenu"));
    if (isNodeContext == false)
    {
        const QPoint quickAddPoint = mCanvas->viewport()->mapFromGlobal(globalPosition);
        const QPointF quickAddPosition = mCanvas->mapToScene(mCanvas->viewport()->rect().contains(quickAddPoint) == true
                                                                 ? quickAddPoint
                                                                 : mCanvas->viewport()->rect().center());
        QAction* quickAdd = menu.addAction(QStringLiteral("Quick Add..."));
        quickAdd->setObjectName(QStringLiteral("renderGraphQuickAddAction"));
        quickAdd->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_A));
        quickAdd->setShortcutVisibleInContextMenu(true);
        quickAdd->setEnabled(CanCreateSubgraph());
        connect(quickAdd, &QAction::triggered, this, [this, quickAddPosition]() {
            static_cast<void>(ShowQuickAdd(quickAddPosition));
        });
        QAction* options = menu.addAction(QStringLiteral("Edit Exposed Options..."));
        options->setObjectName(QStringLiteral("renderGraphExposedOptionsAction"));
        options->setEnabled(CanCreateSubgraph());
        connect(options, &QAction::triggered, this, &RendererWorkspace::editExposedOptionsOnCanvas);
        // WB2: choose which Worlds and scenes can select this root, from the graph itself.
        const QString rootPath = GetProjectRootGraphPath();
        QAction* bind = menu.addAction(QStringLiteral("Bind to World or Scene..."));
        bind->setObjectName(QStringLiteral("renderGraphBindToTargets"));
        bind->setEnabled(rootPath.isEmpty() == false && mGraphBindingsOrNull != nullptr);
        bind->setToolTip(rootPath.isEmpty() == true
                             ? QStringLiteral("Open a project package's main.lurender.json to bind it to Worlds and "
                                              "scenes.")
                             : QStringLiteral("Choose the Worlds and scenes that can select this graph, and what they "
                                              "start with. Changes join the Project Settings draft."));
        connect(bind, &QAction::triggered, this, [this, rootPath]() {
            Q_EMIT BindToTargetsRequested(rootPath, mCanvas->GetConfiguration());
        });
        menu.addSeparator();
        if (QJsonDocument::fromJson(mDocument.GetDraft(manifestFile()))
                .object()
                .value(QStringLiteral("settings"))
                .toArray()
                .isEmpty() == false)
        {
            QAction* settings = menu.addAction(QStringLiteral("Edit Graph Settings..."));
            settings->setObjectName(QStringLiteral("renderGraphEditSettingsAction"));
            settings->setEnabled(CanCreateSubgraph());
            connect(settings, &QAction::triggered, this, &RendererWorkspace::editGraphSettingsOnCanvas);
        }
        QAction* paste = menu.addAction(QStringLiteral("Paste Nodes"));
        paste->setObjectName(QStringLiteral("renderGraphPasteNodes"));
        paste->setEnabled(CanCreateSubgraph());
        const QPoint localPosition = mCanvas->viewport()->mapFromGlobal(globalPosition);
        const QPointF pastePosition = mCanvas->mapToScene(mCanvas->viewport()->rect().contains(localPosition) == true
                                                              ? localPosition
                                                              : mCanvas->viewport()->rect().center());
        connect(paste, &QAction::triggered, this, [this, pastePosition]() {
            static_cast<void>(PasteNodes(pastePosition));
        });
        QMenu* configurations = menu.addMenu(QStringLiteral("Configurations"));
        configurations->setObjectName(QStringLiteral("renderGraphConfigurationsMenu"));
        QAction* createConfiguration = configurations->addAction(QStringLiteral("Add Configuration..."));
        createConfiguration->setObjectName(QStringLiteral("renderGraphAddConfiguration"));
        createConfiguration->setEnabled(mDocument.IsLoaded() == true);
        connect(createConfiguration, &QAction::triggered, this, &RendererWorkspace::promptCreateConfiguration);
        QAction* duplicateConfiguration = configurations->addAction(QStringLiteral("Duplicate Configuration..."));
        duplicateConfiguration->setObjectName(QStringLiteral("renderGraphDuplicateConfiguration"));
        duplicateConfiguration->setEnabled(CanCreateSubgraph() == true && selectedConfiguration().isEmpty() == false);
        connect(duplicateConfiguration, &QAction::triggered, this, &RendererWorkspace::promptDuplicateConfiguration);
        QAction* renameConfiguration = configurations->addAction(QStringLiteral("Rename Configuration..."));
        renameConfiguration->setObjectName(QStringLiteral("renderGraphRenameConfiguration"));
        renameConfiguration->setToolTip(QStringLiteral("Rename the displayed configuration. Its file's default, "
                                                       "render modes and Subgraph callers follow."));
        renameConfiguration->setEnabled(CanCreateSubgraph() == true && selectedConfiguration().isEmpty() == false);
        connect(renameConfiguration, &QAction::triggered, this, &RendererWorkspace::promptRenameConfiguration);
        QAction* configurationTemplate = configurations->addAction(QStringLiteral("Apply Configuration Template..."));
        configurationTemplate->setObjectName(QStringLiteral("renderGraphApplyConfigurationTemplate"));
        configurationTemplate->setEnabled(CanCreateSubgraph());
        connect(configurationTemplate, &QAction::triggered, this, [this]() { promptConfigurationTemplate(); });
        QAction* removeConfiguration = configurations->addAction(QStringLiteral("Delete Configuration"));
        removeConfiguration->setObjectName(QStringLiteral("renderGraphDeleteConfiguration"));
        removeConfiguration->setEnabled(CanCreateSubgraph() == true && selectedConfiguration().isEmpty() == false);
        connect(removeConfiguration, &QAction::triggered, this, [this]() {
            static_cast<void>(RemoveSelectedConfiguration());
        });
        addLightTransportActions(*configurations);
        if (isConfigurationContext == true)
        {
            // A configuration row in the graph tree duplicates that configuration; the file row keeps the
            // whole-graph copy.
            QAction* duplicateSelected = menu.addAction(QStringLiteral("Duplicate Configuration..."));
            duplicateSelected->setObjectName(QStringLiteral("renderGraphDuplicateSelectedConfiguration"));
            duplicateSelected->setToolTip(QStringLiteral("Copy this configuration as a new configuration in the same "
                                                         "graph file."));
            duplicateSelected->setEnabled(CanCreateSubgraph() == true && selectedConfiguration().isEmpty() == false);
            connect(duplicateSelected, &QAction::triggered, this, &RendererWorkspace::promptDuplicateConfiguration);
            QAction* renameSelected = menu.addAction(QStringLiteral("Rename Configuration..."));
            renameSelected->setObjectName(QStringLiteral("renderGraphRenameSelectedConfiguration"));
            renameSelected->setToolTip(QStringLiteral("Rename this configuration. Its file's default, render modes "
                                                      "and Subgraph callers follow."));
            renameSelected->setEnabled(CanCreateSubgraph() == true && selectedConfiguration().isEmpty() == false);
            connect(renameSelected, &QAction::triggered, this, &RendererWorkspace::promptRenameConfiguration);
        }
        else
        {
            QJsonObject selectedGraph;
            QAction* duplicateGraph = menu.addAction(QStringLiteral("Duplicate Graph..."));
            duplicateGraph->setObjectName(QStringLiteral("renderGraphDuplicateGraph"));
            duplicateGraph->setToolTip(QStringLiteral("Copy this graph file and all its configurations as a new graph "
                                                      "in the package."));
            duplicateGraph->setEnabled(CanCreateSubgraph() == true &&
                                       mDocument.GetGraph(mSelectedFile, selectedGraph) == true);
            connect(duplicateGraph, &QAction::triggered, this, &RendererWorkspace::promptDuplicateGraph);
        }
        menu.addSeparator();
    }
    if (isNodeContext == true)
    {
        QAction* copy = menu.addAction(QStringLiteral("Copy Selected Nodes"));
        copy->setObjectName(QStringLiteral("renderGraphCopyNodes"));
        copy->setEnabled(mSelectedNodes.isEmpty() == false);
        connect(copy, &QAction::triggered, this, [this]() { static_cast<void>(CopySelectedNodes()); });
    }
    QAction* selectAll = menu.addAction(QStringLiteral("Select All Nodes"));
    selectAll->setObjectName(QStringLiteral("renderGraphSelectAllNodes"));
    selectAll->setShortcut(QKeySequence(QKeySequence::SelectAll));
    selectAll->setShortcutVisibleInContextMenu(true);
    selectAll->setEnabled(mCanvas->GetAuthoredNodeBounds().isEmpty() == false);
    connect(selectAll, &QAction::triggered, mCanvas, &RenderGraphCanvas::SelectAllNodes);
    QAction* comment = menu.addAction(QStringLiteral("Add Comment Frame…"));
    comment->setObjectName(QStringLiteral("renderGraphAddComment"));
    comment->setEnabled(CanCreateSubgraph());
    const QPoint commentPoint = mCanvas->viewport()->mapFromGlobal(globalPosition);
    const QPointF commentPosition = mCanvas->mapToScene(commentPoint);
    const QString commentFile = mCanvas->GetFile();
    const QString commentConfiguration = mCanvas->GetConfiguration();
    const uint64 commentRevision = mDocument.GetRevision();
    connect(comment,
            &QAction::triggered,
            this,
            [this, commentPosition, commentFile, commentConfiguration, commentRevision]() {
                if (commentFile == mCanvas->GetFile() && commentConfiguration == mCanvas->GetConfiguration() &&
                    commentRevision == mDocument.GetRevision())
                {
                    mCanvas->GetComments().CreateFrame(commentPosition);
                }
            });
    mCanvas->AddLayoutMenu(menu);
    const QJsonObject node = isNodeContext == false || mSelectedNodes.size() > 1 ? QJsonObject{} : selectedNode();
    if (node.isEmpty() == false && mSelectedFile == mCanvas->GetFile() &&
        mSelectedConfiguration == mCanvas->GetConfiguration())
    {
        addAvailabilityActions(menu, node);
        addSceneDomainActions(menu, node);
        addScriptActions(menu, node.value(QStringLiteral("id")).toString());
        addProviderActions(menu, node);
        addWorldDataActions(menu, node);
    }
    else if (isNodeContext == false)
    {
        addScriptActions(menu, {});
        addWorldDataActions(menu, {});
    }
    if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph"))
    {
        const QString asset = node.value(QStringLiteral("asset")).toString();
        const QString configuration = node.value(QStringLiteral("configuration")).toString();
        QAction* open = menu.addAction(QStringLiteral("Open Subgraph"));
        open->setObjectName(QStringLiteral("renderGraphOpenSubgraph"));
        RenderGraphNodePorts ports;
        open->setEnabled(GetRenderGraphNodePorts(mDocument, node, ports) == true);
        const QString instance = node.value(QStringLiteral("id")).toString();
        connect(open, &QAction::triggered, this, [this, asset, configuration, instance]() {
            openSubgraph(asset, configuration, instance);
        });
    }
    else if (node.isEmpty() == false)
    {
        QMenu* shaders = menu.addMenu(QStringLiteral("View Shaders"));
        shaders->setObjectName(QStringLiteral("renderGraphViewShaders"));
        const QStringList sources = GetSelectedShaderSources();
        const QString nodeIdentity = node.value(QStringLiteral("id")).toString();
        // RW2: one entry per stage, opening its source at the entry in the stage's program context.
        const QList<RenderGraphNodeStage> stages =
            ListRenderGraphNodeStages(mDocument, mSelectedFile, mSelectedConfiguration, nodeIdentity);
        shaders->menuAction()->setVisible(sources.isEmpty() == false || stages.isEmpty() == false);
        shaders->setToolTip(QStringLiteral("Shader stages of this pass, opened at their entry functions; scene and "
                                           "resource nodes have no shaders."));
        for (const RenderGraphNodeStage& stage : stages)
        {
            QAction* open =
                shaders->addAction(QStringLiteral("%1 — %2 › %3").arg(stage.Label, stage.Source, stage.Function));
            open->setObjectName(QStringLiteral("renderGraphViewShaderStage:") + stage.Slot);
            open->setToolTip(DescribeRenderGraphStageAction(stage));
            open->setEnabled(stage.Problem.isEmpty() == true);
            const QString file = mSelectedFile;
            const QString configuration = mSelectedConfiguration;
            const QString slot = stage.Slot;
            connect(open, &QAction::triggered, this, [this, file, configuration, nodeIdentity, slot]() {
                QString reason;
                if (OpenShaderStage(file, configuration, nodeIdentity, slot, reason) == false)
                {
                    mStatus->setText(reason);
                    mCanvas->ShowNavigationProblem(reason);
                }
            });
        }
        for (const QString& source : stages.isEmpty() == true ? sources : QStringList{})
        {
            QAction* open = shaders->addAction(source);
            connect(open, &QAction::triggered, this, [this, source]() { openSourceLine(source, 1); });
        }
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mDebugPanelOrNull->AddActions(menu);
    // Canvas parity: capture is reachable here as well as from the Ray Paths panel.
    const QString kind = node.value(QStringLiteral("kind")).toString();
    const bool isRayNode = kind == QStringLiteral("RayTracingPipeline") ||
                           (kind == QStringLiteral("ComputePipeline") && IsSceneComputeNode(node) == true);
    if (mRayPathsOrNull != nullptr && (isNodeContext == false || isRayNode == true))
    {
        const QString captured = isNodeContext == true ? node.value(QStringLiteral("id")).toString() : QString{};
        QAction* capture = menu.addAction(isNodeContext == true ? QStringLiteral("Capture Ray Paths")
                                                                : QStringLiteral("Capture Ray Paths (All Ray Passes)"));
        capture->setObjectName(isNodeContext == true ? QStringLiteral("renderGraphCaptureRayPathsAction")
                                                     : QStringLiteral("renderGraphCaptureAllRayPathsAction"));
        const QString problem = mPreviewOrNull->DescribeRayPathCaptureProblem();
        capture->setToolTip(problem.isEmpty() == false
                                ? problem
                                : QStringLiteral("Click a pixel of the World viewport's graph output, then explore "
                                                 "the rays it traced with the free camera."));
        connect(capture, &QAction::triggered, this, [this, captured]() {
            static_cast<void>(BeginRayPathCapture(captured));
        });
    }
#endif
    if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("RayTracingPipeline"))
    {
        QAction* enable = menu.addAction(QStringLiteral("Enable Scene Materials"));
        enable->setObjectName(QStringLiteral("renderGraphEnableSceneMaterialsAction"));
        const bool hasSceneMaterials =
            HasSceneRayInterface(QJsonDocument::fromJson(mDocument.GetDraft(manifestFile())).object());
        enable->setEnabled(hasSceneMaterials == false);
        enable->setToolTip(
            QStringLiteral("Upgrade the package's shared ray callbacks, preserving original shader behavior. "
                           "Undo restores the previous interface; Save publishes the change."));
        connect(enable, &QAction::triggered, this, &RendererWorkspace::enableSceneMaterials);
    }
    if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("ComputePipeline"))
    {
        QAction* trace = menu.addAction(QStringLiteral("Add Scene and View Inputs"));
        trace->setObjectName(QStringLiteral("renderGraphAddSceneInputsAction"));
        trace->setEnabled(IsSceneComputeNode(node) == false && CanCreateSubgraph() == true);
        trace->setToolTip(DescribeSceneComputeConversion());
        connect(trace, &QAction::triggered, this, &RendererWorkspace::makeSceneCompute);
    }
    if (HasSceneBundle(node) == true)
    {
        QAction* expand = menu.addAction(QStringLiteral("Expand Scene Bundle"));
        expand->setObjectName(QStringLiteral("renderGraphExpandSceneBundleAction"));
        expand->setCheckable(true);
        expand->setChecked(mCanvas->IsSceneBundleExpanded(mSelectedNode));
        connect(expand, &QAction::triggered, this, &RendererWorkspace::expandSceneBundle);
    }
    if (node.isEmpty() == false)
    {
        QAction* edit = menu.addAction(QStringLiteral("Show Details / Edit Node..."));
        edit->setObjectName(QStringLiteral("renderGraphEditNodeAction"));
        connect(edit, &QAction::triggered, this, [this]() { editNodeOnCanvas(); });
        QAction* rename = menu.addAction(QStringLiteral("Rename Node..."));
        rename->setObjectName(QStringLiteral("renderGraphRenameNodeAction"));
        rename->setEnabled(CanCreateSubgraph());
        connect(rename, &QAction::triggered, this, &RendererWorkspace::promptRenameNode);
    }
    if (node.value(QStringLiteral("kind")) == QStringLiteral("Switch"))
    {
        QMenu* select = menu.addMenu(QStringLiteral("Select Input"));
        select->setEnabled(CanCreateSubgraph());
        const SwitchChoices choices = DescribeSwitchInputs(node, selectedConfiguration());
        for (int32 number = 1; number <= choices.Labels.size(); ++number)
        {
            QAction* choice = select->addAction(choices.Labels.at(number - 1));
            choice->setObjectName(QStringLiteral("renderGraphSwitchInput%1").arg(number));
            choice->setCheckable(true);
            choice->setChecked(number == node.value(QStringLiteral("selected")).toInt());
            connect(choice, &QAction::triggered, this, [this, number]() {
                replaceSelectedField(QStringLiteral("selected"), number);
            });
        }
    }
    if (CanDisableRenderGraphNode(node.value(QStringLiteral("kind")).toString()) == true)
    {
        QAction* disable = menu.addAction(QStringLiteral("Disable Node"));
        disable->setObjectName(QStringLiteral("renderGraphDisableNodeAction"));
        disable->setCheckable(true);
        disable->setChecked(IsRenderGraphNodeEnabled(node) == false);
        disable->setEnabled(CanCreateSubgraph());
        disable->setToolTip(DescribeDisabledNode(node.value(QStringLiteral("kind")).toString()) +
                            QStringLiteral(" One undoable edit, rebuilt like any other node edit."));
        connect(disable, &QAction::triggered, this, [this](bool isDisabled) {
            setSelectedNodeEnabled(isDisabled == false);
        });
    }
    if (isNodeContext == false)
    {
        QAction* editInterface = menu.addAction(QStringLiteral("Edit Inputs / Outputs..."));
        editInterface->setObjectName(QStringLiteral("renderGraphEditInterfaceAction"));
        editInterface->setEnabled(CanCreateSubgraph());
        connect(editInterface, &QAction::triggered, this, &RendererWorkspace::editConfigurationInterface);
        QAction* cleanup = menu.addAction(QStringLiteral("Remove Unused Shaders"));
        cleanup->setObjectName(QStringLiteral("renderGraphRemoveUnusedShadersAction"));
        cleanup->setEnabled(CanRemoveUnusedShaders());
        connect(cleanup, &QAction::triggered, this, [this]() { static_cast<void>(RemoveUnusedShaders()); });
        QMenu* createNodes = menu.addMenu(QStringLiteral("Create Node"));
        createNodes->setObjectName(QStringLiteral("renderGraphCreateNodeMenu"));
        createNodes->setEnabled(CanCreateSubgraph());
        const QVector<RenderGraphTemplate> entries =
            RenderGraphTemplateRegistry::GetBuiltIn().GetTemplates(RenderGraphTemplateKind::Node);
        for (const QString& category : GetRenderGraphTemplateCategories(RenderGraphTemplateKind::Node))
        {
            QMenu* group = createNodes->addMenu(GetRenderGraphTemplateCategoryLabel(category));
            for (int32 index = 0; index < entries.size(); ++index)
            {
                const RenderGraphTemplate& entry = entries.at(index);
                if (entry.Category != category)
                {
                    continue;
                }
                QAction* createNode = group->addAction(
                    entry.Identity == QStringLiteral("Subgraph") ? QStringLiteral("Subgraph Reference") : entry.Label);
                createNode->setData(mNewKind->itemText(index));
                createNode->setToolTip(entry.Description + QLatin1Char('\n') +
                                       mNewKind->itemData(index, Qt::ToolTipRole).toString());
                connect(createNode, &QAction::triggered, this, [this, index]() {
                    mNewKind->setCurrentIndex(index);
                    addNode();
                });
            }
        }
        QAction* create = menu.addAction(QStringLiteral("Create Subgraph..."));
        create->setObjectName(QStringLiteral("renderGraphCreateSubgraphAction"));
        create->setEnabled(CanCreateSubgraph());
        connect(create, &QAction::triggered, this, [this]() { static_cast<void>(PromptCreateSubgraph()); });
    }
    if (isNodeContext == true && mSelectedNodes.isEmpty() == false)
    {
        menu.addSeparator();
        QAction* remove = menu.addAction(mSelectedNodes.size() > 1 ? QStringLiteral("Remove Selected Nodes")
                                                                   : QStringLiteral("Remove Node"));
        remove->setObjectName(QStringLiteral("renderGraphRemoveNodeAction"));
        remove->setEnabled(true);
        connect(remove, &QAction::triggered, this, &RendererWorkspace::RemoveSelectedNodes);
        if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph"))
        {
            QAction* removeLibrary = menu.addAction(QStringLiteral("Delete Subgraph and Library"));
            removeLibrary->setObjectName(QStringLiteral("renderGraphRemoveSubgraphLibraryAction"));
            removeLibrary->setEnabled(CanRemoveUnusedShaders());
            removeLibrary->setToolTip(
                QStringLiteral("Delete this node, its library graph unless another graph uses it, and the shader "
                               "programs and sources only that library uses, such as an applied template's files. "
                               "One undoable edit; Save publishes the deletions."));
            connect(removeLibrary, &QAction::triggered, this, [this]() {
                static_cast<void>(RemoveSelectedSubgraphLibrary());
            });
        }
    }
    if (isNodeContext == false && mCustomize->isVisible() == true)
    {
        menu.addAction(mCustomize);
    }
    menu.exec(globalPosition);
}

void RendererWorkspace::editConfigurationInterface()
{
    if (CanCreateSubgraph() == false)
    {
        mStatus->setText(
            QStringLiteral("Select a configuration and resolve external source conflicts before editing ports."));
        return;
    }
    const QString file = mCanvas->GetFile();
    const QString configuration = mCanvas->GetConfiguration();
    QJsonObject graph;
    if (mDocument.GetGraph(file, graph) == false)
    {
        return;
    }
    const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    for (const QJsonValueConstRef value : configurations)
    {
        const QJsonObject record = value.toObject();
        if (record.value(QStringLiteral("id")).toString() != configuration)
        {
            continue;
        }
        const uint64 revision = mDocument.GetRevision();
        const uint64 epoch = mEpoch;
        const QString packageRoot = mDocument.GetPackageRoot();
        RenderGraphConfigurationEditor editor(mDocument, file, record, this);
        connect(&editor,
                &RenderGraphConfigurationEditor::ApplyRequested,
                this,
                [this, &editor, file, configuration, revision, epoch, packageRoot]() {
                    if (mDocument.GetRevision() != revision || mEpoch != epoch ||
                        mDocument.GetPackageRoot() != packageRoot)
                    {
                        editor.ShowError(QStringLiteral("The graph changed while this dialog was open. Cancel and "
                                                        "reopen it to edit the current interface."));
                        return;
                    }
                    QString error;
                    const RenderGraphDocumentStatus status =
                        mDocument.ReplaceConfigurationInterface(file,
                                                                configuration,
                                                                editor.GetInputs(),
                                                                editor.GetOutputs(),
                                                                error,
                                                                editor.GetInputRenames(),
                                                                editor.GetOutputRenames());
                    if (status != RenderGraphDocumentStatus::Ok)
                    {
                        editor.ShowError(error.isEmpty() == true ? DescribeStatus(status) : error);
                        return;
                    }
                    editor.accept();
                });
        if (editor.exec() == QDialog::Accepted && mDocument.GetRevision() != revision)
        {
            documentEdited(RenderGraphDocumentStatus::Ok);
        }
        return;
    }
}

void RendererWorkspace::addNode()
{
    const QVector<RenderGraphTemplate> nodes =
        RenderGraphTemplateRegistry::GetBuiltIn().GetTemplates(RenderGraphTemplateKind::Node);
    const int32 index = mNewKind->currentIndex();
    if (index < 0 || index >= nodes.size())
    {
        return;
    }
    addNodeTemplate(nodes.at(index), nullptr);
}

void RendererWorkspace::addNodeTemplate(const RenderGraphTemplate& entry,
                                        const QPoint* positionOrNull,
                                        const QString& from,
                                        const QString& input)
{
    const auto report = [this](const QString& message) {
        mNodeCreationMessage->setText(message);
        mNodeCreationMessage->show();
        mStatus->setText(message);
    };
    if (mDocument.IsLoaded() == false)
    {
        report(QStringLiteral("Cannot add a node: open or create a render graph first."));
        return;
    }
    // The displayed canvas owns the authoring context, including a selected file's default.
    const QString file = mCanvas->GetFile();
    const QString configuration = mCanvas->GetConfiguration();
    QJsonObject graph;
    if (mDocument.GetGraph(file, graph) == false)
    {
        report(QStringLiteral("Cannot add a node: %1 is not a valid graph JSON object. Fix it in Source.").arg(file));
        return;
    }
    QJsonObject record;
    const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    for (const QJsonValueConstRef value : configurations)
    {
        if (configuration.isEmpty() == false &&
            value.toObject().value(QStringLiteral("id")).toString() == configuration)
        {
            record = value.toObject();
            break;
        }
    }
    if (record.isEmpty() == true)
    {
        report(QStringLiteral("Cannot add a node: %1 has no valid configuration to display. "
                              "Fix its default or configurations in Source.")
                   .arg(file));
        return;
    }
    if (record.value(QStringLiteral("nodes")).isArray() == false)
    {
        report(QStringLiteral("Cannot add a node: %1#%2 must contain a nodes array. Fix it in Source.")
                   .arg(file, configuration));
        return;
    }
    const QString algorithm = entry.Algorithm;
    const bool isUpscalePreset = algorithm.isEmpty() == false;
    if (entry.Kind == RenderGraphTemplateKind::Graph)
    {
        const QString reason = CheckRenderGraphQuickAddGraph(mDocument, file, configuration, entry);
        if (reason.isEmpty() == false)
        {
            report(reason);
            return;
        }
    }
    const QString kind = entry.Kind == RenderGraphTemplateKind::Graph ? QStringLiteral("Subgraph") : entry.Identity;
    const QString identity = MakeNodeIdentity(entry, record);
    const QJsonObject node = MakeTemplateNode(entry, identity);
    const bool isConnected = from.isEmpty() == false && input.isEmpty() == false;
    const RenderGraphNodeConnection connection{from, identity + QLatin1Char('.') + input};
    QPoint position = positionOrNull == nullptr ? QPoint() : *positionOrNull;
    if (isConnected == true)
    {
        // Check the exact record being added with the same pre-check that offered this input.
        const RenderGraphLinkCheck check =
            CheckRenderGraphLinkToNewNode(mDocument, file, configuration, node, from, connection.To);
        if (check.IsLegal() == false)
        {
            report(QStringLiteral("Cannot connect %1 to a new %2: %3: %4").arg(from, kind, check.Code, check.Reason));
            return;
        }
        if (positionOrNull != nullptr)
        {
            position = mCanvas->GetNewNodePosition(node, from, input, QPointF(position)).toPoint();
        }
    }
    const QPoint* placementOrNull = positionOrNull == nullptr ? nullptr : &position;
    const RenderGraphNodeConnection* connectionOrNull = isConnected == true ? &connection : nullptr;
    const RenderGraphDocumentStatus status =
        isUpscalePreset == true
            ? mDocument.AddUpscalePreset(file, configuration, algorithm, identity, placementOrNull, connectionOrNull)
            : mDocument.AddNode(file, configuration, node, placementOrNull, connectionOrNull);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        report(QStringLiteral("Cannot add %1 to %2#%3: %4").arg(kind, file, configuration, DescribeStatus(status)));
        return;
    }
    mSelectedFile = file;
    mSelectedConfiguration = configuration;
    mSelectedNode = identity;
    mSelectedNodes = {identity};
    documentEdited(status);
    mViews->setCurrentIndex(CANVAS_VIEW);
    mCanvas->RevealNode(identity);
    report(isConnected == true
               ? QStringLiteral("Added %1 to %2#%3, connected from %4.").arg(identity, file, configuration, from)
               : QStringLiteral("Added %1 to %2#%3.").arg(identity, file, configuration));
}

bool RendererWorkspace::ShowQuickAdd(QPointF scenePosition)
{
    if (mDocument.IsLoaded() == false || mCanvas->GetConfiguration().isEmpty() == true)
    {
        mStatus->setText(QStringLiteral("Open a render graph before using Quick Add."));
        return false;
    }
    mQuickAdd->SetGraphs(BuildRenderGraphQuickAddGraphs(mDocument, mCanvas->GetFile(), mCanvas->GetConfiguration()));
    mQuickAddPosition = scenePosition;
    mQuickAddSource.clear();
    mQuickAdd->Open(mCanvas->viewport()->mapToGlobal(mCanvas->mapFromScene(scenePosition)));
    return true;
}

bool RendererWorkspace::ShowConnectQuickAdd(const QString& from, QPointF inputPosition)
{
    if (mDocument.IsLoaded() == false || mCanvas->GetConfiguration().isEmpty() == true)
    {
        mStatus->setText(QStringLiteral("Open a render graph before using Quick Add."));
        return false;
    }
    const QString file = mCanvas->GetFile();
    const QString configuration = mCanvas->GetConfiguration();
    RenderGraphQuickAddPortFilter filter{from, mCanvas->GetPortType(from, true), {}};
    QJsonObject graph;
    QJsonObject record;
    if (filter.Type.isEmpty() == false && mDocument.GetGraph(file, graph) == true)
    {
        const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
        for (const QJsonValueConstRef value : configurations)
        {
            if (value.toObject().value(QStringLiteral("id")).toString() == configuration)
            {
                record = value.toObject();
                break;
            }
        }
    }
    if (record.isEmpty() == true)
    {
        mStatus->setText(QStringLiteral("Cannot connect from %1: it is not an output on this canvas.").arg(from));
        return false;
    }
    const QVector<RenderGraphQuickAddGraph> graphs = BuildRenderGraphQuickAddGraphs(mDocument, file, configuration);
    mQuickAdd->SetGraphs(graphs);
    QVector<RenderGraphTemplate> candidates =
        RenderGraphTemplateRegistry::GetBuiltIn().GetTemplates(RenderGraphTemplateKind::Node);
    for (const RenderGraphQuickAddGraph& graphEntry : graphs)
    {
        if (graphEntry.UnavailableReason.isEmpty() == true)
        {
            candidates.append(graphEntry.Template);
        }
    }
    // Offer the first input accepted by the shared link pre-check, for nodes and graph references.
    for (const RenderGraphTemplate& entry : candidates)
    {
        const QString identity = MakeNodeIdentity(entry, record);
        const QJsonObject node = MakeTemplateNode(entry, identity);
        RenderGraphNodePorts ports;
        if (node.isEmpty() == true || GetRenderGraphNodePorts(mDocument, node, ports) == false)
        {
            continue;
        }
        for (const RenderGraphPort& port : ports.Inputs)
        {
            const QString to = identity + QLatin1Char('.') + port.Id;
            if (CheckRenderGraphLinkToNewNode(mDocument, file, configuration, node, from, to).IsLegal() == true)
            {
                filter.Inputs.insert(GetRenderGraphTemplateKey(entry), port.Id);
                break;
            }
        }
    }
    mQuickAddPosition = inputPosition;
    mQuickAddSource = from;
    mQuickAdd->Open(mCanvas->viewport()->mapToGlobal(mCanvas->mapFromScene(inputPosition)), filter);
    return true;
}

void RendererWorkspace::insertQuickAddTemplate(const RenderGraphTemplate& entry, const QString& input)
{
    if (entry.Kind == RenderGraphTemplateKind::Snippet)
    {
        // Snippets keep the Apply dialog's naming, budget confirmation and Subgraph insertion.
        promptConfigurationTemplate(entry.Identity);
        return;
    }
    const QPoint position = mQuickAddPosition.toPoint();
    addNodeTemplate(entry, &position, input.isEmpty() == true ? QString{} : mQuickAddSource, input);
}

bool RendererWorkspace::SelectNode(const QString& file, const QString& configuration, const QString& node)
{
    mSelectedFile = file;
    mSelectedConfiguration = configuration;
    mSelectedNode = node;
    mSelectedNodes = node.isEmpty() == true ? QStringList{} : QStringList{node};
    renderTree();
    return mSelectedNode == node && selectedConfiguration().isEmpty() == false;
}

QString RendererWorkspace::GetSelection() const
{
    if (mSelectedConfiguration.isEmpty() == true)
    {
        return {};
    }
    return mSelectedFile + QLatin1Char('#') + mSelectedConfiguration +
           (mSelectedNode.isEmpty() == true ? QString() : QLatin1Char('/') + mSelectedNode);
}

int32 RendererWorkspace::GetDiagnosticCount() const
{
    if (mHasResult == false)
    {
        return 0;
    }
    return mLastResult.GetDiagnosticCount();
}

QJsonObject RendererWorkspace::getDiagnosticLocation(int32 row) const
{
    return mLastResult.GetDiagnostic(row).value(QStringLiteral("location")).toObject();
}

QList<ErrorListEntry> RendererWorkspace::GetAnalysisEntries() const
{
    QList<ErrorListEntry> entries;
    for (const QString& file : getAnalysisFiles())
    {
        const CodeEditor* editorOrNull = findAnalysisEditorOrNull(file);
        if (editorOrNull == nullptr)
        {
            continue;
        }
        for (int32 index = 0; index < editorOrNull->GetAnalysisDiagnosticCount(); ++index)
        {
            const CodeAnalysisDiagnostic diagnostic = editorOrNull->GetAnalysisDiagnostic(index);
            const QTextBlock block = editorOrNull->document()->findBlock(diagnostic.Start);
            ErrorListEntry entry;
            entry.Severity = diagnostic.Severity == CodeDiagnosticSeverity::Error ? ErrorListSeverity::Error
                                                                                  : ErrorListSeverity::Warning;
            entry.Producer = ErrorListProducer::Analysis;
            entry.Description = diagnostic.Message;
            entry.File = file;
            entry.Location =
                QStringLiteral("%1:%2").arg(block.blockNumber() + 1).arg(diagnostic.Start - block.position() + 1);
            entry.Origin = QStringLiteral("Analysis (%1)").arg(editorOrNull->GetAnalysisSource());
            entry.SourceIndex = index;
            entries.append(entry);
        }
    }
    return entries;
}

bool RendererWorkspace::ActivateAnalysisDiagnostic(const QString& file, int32 index)
{
    CodeEditor* editorOrNull = findAnalysisEditorOrNull(file);
    if (editorOrNull == nullptr || index < 0 || index >= editorOrNull->GetAnalysisDiagnosticCount())
    {
        return false;
    }
    if (mShaderCodeArea.isNull() == false)
    {
        // Brings the Code workspace and this file's tab forward without rebinding it.
        const CodeAnalysisDiagnostic diagnostic = editorOrNull->GetAnalysisDiagnostic(index);
        const QTextBlock block = editorOrNull->document()->findBlock(diagnostic.Start);
        openGraphCodeLine(file, block.blockNumber() + 1, diagnostic.Start - block.position() + 1);
    }
    else
    {
        mViews->setCurrentIndex(SOURCE_VIEW);
    }
    editorOrNull->setFocus();
    return editorOrNull->RevealAnalysisDiagnostic(index);
}

void RendererWorkspace::openSourceLine(const QString& file, int32 line, int32 column)
{
    if (mShaderCodeArea.isNull() == false)
    {
        openGraphCodeLine(file, line, column);
        return;
    }
    mViews->setCurrentIndex(SOURCE_VIEW);
    mSourceFile->setCurrentText(file);
    renderSource();
    mSource->GoToLine(line, column);
}

bool RendererWorkspace::isCurrentDiagnosticRevision(const RenderGraphJobRequest& request) const
{
    return request.ProjectEpoch == mEpoch && request.Revision == mDocument.GetRevision(request.Source) &&
           (request.Source == RenderGraphSource::Draft || request.DraftRevision == mDocument.GetRevision());
}

bool RendererWorkspace::ActivateDiagnosticSite(uint64 request, int32 row, int32 index)
{
    if (mHasResult == false || request != mLastResult.Request.Request ||
        isCurrentDiagnosticRevision(mLastResult.Request) == false ||
        mLastResult.Request.InputIdentity != getBuildIdentity(mLastResult.Request.Source))
    {
        return false;
    }
    const QJsonArray sites = mLastResult.GetDiagnostic(row).value(QStringLiteral("sites")).toArray();
    if (index < 0 || index >= sites.size())
    {
        return false;
    }
    const QJsonObject site = sites.at(index).toObject();
    const QString file = site.value(QStringLiteral("source")).toString();
    const int32 line = site.value(QStringLiteral("line")).toInt();
    const int32 column = site.value(QStringLiteral("column")).toInt();
    if (line < 1 || column < 1 || mDocument.GetFiles().contains(file) == false ||
        QCryptographicHash::hash(mDocument.GetDraft(file), QCryptographicHash::Sha256).toHex() !=
            site.value(QStringLiteral("sha256")).toString().toLatin1())
    {
        return false;
    }
    openSourceLine(file, line, column);
    return true;
}

bool RendererWorkspace::ActivateDiagnostic(int32 row)
{
    if (row < 0 || row >= GetDiagnosticCount())
    {
        return false;
    }
    updateCanvasDiagnostics();
    const QJsonObject diagnostic = mLastResult.GetDiagnostic(row);
    if (diagnostic.contains(QStringLiteral("sites")) == true &&
        mCanvas->GetDiagnostics().GetFreshness() != RenderGraphDiagnosticFreshness::Current)
    {
        mStatus->setText(QStringLiteral("The source has changed. Validate again to locate this diagnostic."));
        return false;
    }
    const QJsonObject location = getDiagnosticLocation(row);
    const QString source = location.value(QStringLiteral("source")).toString();
    if (location.contains(QStringLiteral("generated")) == true)
    {
        // Generated wrappers are read-only products; their owner is the program's manifest record.
        const QString manifest = manifestFile();
        const QStringList lines = QString::fromUtf8(mDocument.GetDraft(manifest)).split(QLatin1Char('\n'));
        const QString needle =
            QStringLiteral("\"id\": \"%1\"").arg(location.value(QStringLiteral("program")).toString());
        for (qsizetype i = 0; i < lines.size(); ++i)
        {
            if (lines.at(i).contains(needle) == true)
            {
                openSourceLine(manifest, static_cast<int32>(i + 1));
                return true;
            }
        }
        openSourceLine(manifest, 1);
        return true;
    }
    if (source.isEmpty() == true || mDocument.GetFiles().contains(source) == false)
    {
        return false;
    }
    if (location.contains(QStringLiteral("line")) == true)
    {
        mCanvas->GetDiagnostics().SetCurrentRow(row);
        if (location.value(QStringLiteral("repair")).toString() == QStringLiteral("add_buffer_access"))
        {
            mSourceInterfaceToggle->setChecked(true);
        }
        openSourceLine(source,
                       location.value(QStringLiteral("line")).toInt(),
                       location.value(QStringLiteral("column")).toInt());
        // RW2: a diagnostic of one program opens in that program's shader context.
        const QString program =
            location.value(QStringLiteral("program")).toString(diagnostic.value(QStringLiteral("program")).toString());
        preferShaderContext(source, program);
        return true;
    }
    const QJsonObject target = ResolveRenderGraphDiagnosticTarget(mDocument, location);
    if (target.isEmpty() == true)
    {
        mStatus->setText(QStringLiteral(
            "This diagnostic's canvas target is no longer available. See Error List or validate again."));
        return false;
    }
    mCanvas->GetDiagnostics().SetCurrentRow(row);
    mCanvas->GetHistory().PrepareDiagnosticVisit();
    mViews->setCurrentIndex(CANVAS_VIEW);
    if (mShaderCodeArea.isNull() == false)
    {
        Q_EMIT GraphWorkspaceRequested();
    }
    const QString node = target.value(QStringLiteral("node")).toString();
    const bool isInterface = node == QStringLiteral("input") || node == QStringLiteral("#outputs");
    const bool isSelected = SelectNode(target.value(QStringLiteral("source")).toString(),
                                       target.value(QStringLiteral("configuration")).toString(),
                                       isInterface == true ? QString() : node);
    const bool isWarning = diagnostic.value(QStringLiteral("severity"))
                               .toString()
                               .compare(QLatin1StringView("warning"), Qt::CaseInsensitive) == 0;
    QString description = (isWarning == true ? QStringLiteral("Warning: ") : QStringLiteral("Error: ")) +
                          DescribeRenderGraphDiagnostic(diagnostic);
    const RenderGraphDiagnosticFreshness freshness = mCanvas->GetDiagnostics().GetFreshness();
    if (freshness == RenderGraphDiagnosticFreshness::Stale)
    {
        description.prepend(
            QStringLiteral("This report describes an earlier source version. Validate again after edits.\n"));
    }
    else if (freshness == RenderGraphDiagnosticFreshness::Unverified)
    {
        description.prepend(
            QStringLiteral("This report has no captured source identity; its freshness is unverified.\n"));
    }
    const QJsonObject contract = diagnostic.value(QStringLiteral("resource_contract")).toObject();
    if (contract.isEmpty() == false)
    {
        description += QStringLiteral("\nDraft revision %1 rejected.").arg(mLastResult.Request.DraftRevision);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        if (mPreviewOrNull != nullptr && mPreviewOrNull->GetPresentedGeneration() != 0)
        {
            description += QStringLiteral(" Showing generation %1.").arg(mPreviewOrNull->GetPresentedGeneration());
        }
#endif
    }
    mStatus->setText(description);
    if (isSelected == true)
    {
        QString comparison;
        if (contract.isEmpty() == false)
        {
            const QJsonObject expected = contract.value(QStringLiteral("expected")).toObject();
            const QJsonObject actual = contract.value(QStringLiteral("actual")).toObject();
            comparison = QStringLiteral("Graph input  %1 (%2)\nShader reflection  %3 (%4)")
                             .arg(expected.value(QStringLiteral("kind")).toString(),
                                  expected.value(QStringLiteral("access")).toString(),
                                  actual.value(QStringLiteral("kind")).toString(),
                                  actual.value(QStringLiteral("access")).toString());
        }
        static_cast<void>(mCanvas->ShowDiagnostic(target, description, isWarning, comparison));
        const QString field = location.value(QStringLiteral("field")).toString();
        if (field.isEmpty() == false && selectedNode().isEmpty() == false)
        {
            editNodeOnCanvas(field);
        }
    }
    return isSelected;
}

QString RendererWorkspace::GetSourceFile() const
{
    return mSourceFile->currentText();
}

int32 RendererWorkspace::GetSourceLine() const
{
    return activeGraphSourceEditor().textCursor().blockNumber() + 1;
}

int32 RendererWorkspace::GetSourceColumn() const
{
    const QTextCursor cursor = activeGraphSourceEditor().textCursor();
    const QString prefix = cursor.block().text().left(cursor.positionInBlock());
    return static_cast<int32>(prefix.toUcs4().size()) + 1;
}

QString RendererWorkspace::manifestFile() const
{
    QString file = mDocument.GetRootGraph();
    file.chop(static_cast<qsizetype>(QStringLiteral(".lurender.json").size()));
    return file + QStringLiteral(".lushader.json");
}

QString RendererWorkspace::buildDirectory() const
{
    if (mProjectRoot.isEmpty() == true || mDocument.IsLoaded() == false)
    {
        return {};
    }
    QString name = mDocument.GetRootGraph();
    name.chop(static_cast<qsizetype>(QStringLiteral(".lurender.json").size()));
    // Both roots are canonical, so a package outside the project shows as an escaping path.
    const QString package = QDir(mProjectRoot).relativeFilePath(mDocument.GetPackageRoot());
    if (package == QStringLiteral("..") || package.startsWith(QStringLiteral("../")) == true ||
        QDir::isAbsolutePath(package) == true)
    {
        return {};
    }
    const QString owner = package == QStringLiteral(".") ? name : package + QLatin1Char('/') + name;
    return QDir(mProjectRoot).filePath(QStringLiteral("out/render-graph/") + owner + QStringLiteral("/build"));
}

QString RendererWorkspace::GetRuntimePackagePath() const
{
    const QString build = buildDirectory();
    if (build.isEmpty() == true)
    {
        return {};
    }
    QString name = mDocument.GetRootGraph();
    name.chop(static_cast<qsizetype>(QStringLiteral(".lurender.json").size()));
    return QDir::cleanPath(QDir(build).filePath(QStringLiteral("../") + name + QStringLiteral(".lurgrt")));
}

QString RendererWorkspace::GetPreviewPackagePath() const
{
    const QString prebuilt = GetDefaultRenderGraphRuntime();
    return isUneditedBuiltIn() == true && prebuilt.isEmpty() == false ? prebuilt : GetRuntimePackagePath();
}

QString RendererWorkspace::GetStatusText() const
{
    return mStatus->text();
}

void RendererWorkspace::ShowStatus(const QString& message)
{
    mStatus->setText(message);
}

void RendererWorkspace::SetGraphBindings(const GraphBindingsDocument* bindingsOrNull)
{
    mGraphBindingsOrNull = bindingsOrNull;
    mScriptActionsOrNull->SetGraphBindings(bindingsOrNull);
    if (bindingsOrNull != nullptr)
    {
        connect(bindingsOrNull, &GraphBindingsDocument::Changed, this, &RendererWorkspace::refreshScriptContext);
    }
    refreshScriptContext();
}

QString RendererWorkspace::GetProjectRootGraphPath() const
{
    if (mDocument.IsLoaded() == false || mDocument.IsBuiltIn() == true || mProjectRoot.isEmpty() == true ||
        QFileInfo(mDocument.GetRootGraph()).fileName() != QStringLiteral("main.lurender.json"))
    {
        return {};
    }
    const QString canonical =
        QFileInfo(QDir(mDocument.GetPackageRoot()).filePath(mDocument.GetRootGraph())).canonicalFilePath();
    QString relative = canonical.isEmpty() == true ? QString() : QDir(mProjectRoot).relativeFilePath(canonical);
    if (relative.isEmpty() == true || relative.startsWith(QStringLiteral("../")) == true ||
        QDir::isAbsolutePath(relative) == true)
    {
        return {};
    }
    return relative;
}

DeviceDemoGraphState RendererWorkspace::GetDeviceDemoGraphState() const
{
    DeviceDemoGraphState state;
    state.IsLoaded = mDocument.IsLoaded();
    state.IsBuiltIn = mDocument.IsBuiltIn();
    state.IsDirty = IsDirty();
    state.IsJobActive = IsJobActive();
    state.IsBuildPending = IsBuildPending();
    state.Configuration = GetConfiguration();
    state.BuildProblem = GetRenderProblem();
    state.BuildSettings = mBuildSettings;
    if (state.IsLoaded == false || state.IsBuiltIn == true || mProjectRoot.isEmpty() == true)
    {
        return state;
    }
    const QString rootAbsolute =
        QFileInfo(QDir(mDocument.GetPackageRoot()).filePath(mDocument.GetRootGraph())).canonicalFilePath();
    if (rootAbsolute.isEmpty() == false)
    {
        const QString relativeRoot = QDir(mProjectRoot).relativeFilePath(rootAbsolute);
        if (relativeRoot.isEmpty() == false && relativeRoot.startsWith(QStringLiteral("../")) == false &&
            QDir::isAbsolutePath(relativeRoot) == false)
        {
            state.RootGraphPath = relativeRoot;
        }
    }
    const QString manifestRelativeName = manifestFile();
    const QString manifestAbsolute =
        QFileInfo(QDir(mDocument.GetPackageRoot()).filePath(manifestRelativeName)).canonicalFilePath();
    if (manifestAbsolute.isEmpty() == false)
    {
        const QString relativeManifest = QDir(mProjectRoot).relativeFilePath(manifestAbsolute);
        if (relativeManifest.isEmpty() == false && relativeManifest.startsWith(QStringLiteral("../")) == false &&
            QDir::isAbsolutePath(relativeManifest) == false)
        {
            state.GraphManifestPath = relativeManifest;
        }
        QFile manifestFileHandle(manifestAbsolute);
        if (manifestFileHandle.open(QIODevice::ReadOnly) == true)
        {
            const QJsonObject manifestObject =
                QJsonDocument::fromJson(manifestFileHandle.read(MAX_DEVICE_DEMO_MANIFEST_BYTES)).object();
            const QJsonArray settingsArray = manifestObject.value(QStringLiteral("settings")).toArray();
            QStringList settingParts;
            for (const QJsonValue entry : settingsArray)
            {
                const QJsonObject setting = entry.toObject();
                const QString id = setting.value(QStringLiteral("id")).toString();
                if (id.isEmpty() == true)
                {
                    continue;
                }
                const QJsonValue value = setting.value(QStringLiteral("value"));
                const QString text =
                    value.isBool() == true
                        ? (value.toBool() == true ? QStringLiteral("true") : QStringLiteral("false"))
                        : (value.isDouble() == true ? QString::number(value.toDouble()) : value.toString());
                settingParts.append(QStringLiteral("%1=%2").arg(id, text));
            }
            state.SettingsSummary = settingParts.join(QStringLiteral(", "));
        }
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewOrNull != nullptr && mPreviewOrNull->GetPresentedGeneration() != 0 &&
        mPreviewOrNull->HasPresentedCatalogue() == true)
    {
        const RenderGraphPreviewSource& source = mPreviewOrNull->GetActiveSource();
        const QString expectedRuntime = GetRuntimePackagePath();
        const QString activeRuntime = mPreviewOrNull->GetActivePackagePath();
        state.IsPreviewPresented = true;
        state.PresentedGeneration = mPreviewOrNull->GetPresentedGeneration();
        state.PresentedSourceRevision = source.SourceRevision;
        state.PresentedInputIdentity = source.InputIdentity;
        state.IsPreviewFallback =
            expectedRuntime.isEmpty() == false && activeRuntime.isEmpty() == false &&
            QFileInfo(activeRuntime).canonicalFilePath() != QFileInfo(expectedRuntime).canonicalFilePath();
        const QByteArray draftIdentity =
            ComputeRenderGraphBuildIdentity(mDocument, state.Configuration, RenderGraphSource::Draft);
        state.IsPreviewCurrent = source.InputIdentity.isEmpty() == false && source.InputIdentity == draftIdentity &&
                                 state.IsPreviewFallback == false;
        if (state.IsPreviewFallback == false && expectedRuntime.isEmpty() == false)
        {
            state.PresentedBuildTreePath = buildDirectory();
        }
    }
#endif
    return state;
}

void RendererWorkspace::renderCanvas()
{
    mNodeCreationMessage->clear();
    mNodeCreationMessage->hide();
    QString configuration = mSelectedConfiguration;
    QJsonObject graph;
    if (configuration.isEmpty() == true && mDocument.GetGraph(mSelectedFile, graph) == true)
    {
        // A selected file shows its authored default configuration.
        configuration = graph.value(QStringLiteral("default")).toString();
    }
    mCanvas->ShowConfiguration(mDocument.IsLoaded() == true ? mSelectedFile : QString(), configuration);
    mCanvas->SelectNodes(mSelectedNodes);
    mSelectedNodes = mCanvas->GetSelectedNodes();
}

QWidget* RendererWorkspace::TakeInspectorPanel(QWidget* newParent)
{
    LUDUS_REQUIRE(newParent != nullptr && mInspectorPanel->parentWidget() == this);
    mInspectorPanel->setParent(newParent);
    // Undo the standalone hide, so the host's layout or stack shows the panel.
    mInspectorPanel->show();
    return mInspectorPanel;
}

RenderGraphPreviewIdentity RendererWorkspace::GetPresentedPreview() const
{
    RenderGraphPreviewIdentity preview;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // The active provenance describes the presented frame only once that generation has presented.
    if (mPreviewOrNull != nullptr && mPreviewOrNull->GetPresentedGeneration() != 0 &&
        mPreviewOrNull->HasPresentedCatalogue() == true)
    {
        const RenderGraphPreviewSource& source = mPreviewOrNull->GetActiveSource();
        preview.Generation = mPreviewOrNull->GetPresentedGeneration();
        preview.InputIdentity = source.InputIdentity;
        preview.RootFile = source.RootFile;
        preview.Configuration = source.Configuration;
        preview.SourceRevision = source.SourceRevision;
    }
#endif
    return preview;
}

void RendererWorkspace::schedulePreviewSourcesRefresh()
{
    mPreviewSourcesRefresh.start();
}

QWidget* RendererWorkspace::TakePreviewPanel(QWidget* newParent)
{
    LUDUS_REQUIRE(newParent != nullptr && mPreviewPage->parentWidget() == this);
    mPreviewPage->setParent(newParent);
    mPreviewPage->show();
    return mPreviewPage;
}

void RendererWorkspace::openSubgraph(const QString& asset, const QString& configuration, const QString& instance)
{
    if (mDocument.GetFiles().contains(asset) == false)
    {
        mStatus->setText(QStringLiteral("Subgraph source %1 is not part of this package.").arg(asset));
        return;
    }
    if (mCanvas->GetHistory().PrepareSubgraph(instance, asset, configuration) == false)
    {
        return;
    }
    // Navigate canvas, tree and Source tab to the referenced asset's configuration.
    mSelectedFile = asset;
    mSelectedConfiguration = configuration;
    mSelectedNode.clear();
    mSelectedNodes.clear();
    mSourceFile->setCurrentText(asset);
    renderTree();
    renderSource();
    mViews->setCurrentIndex(CANVAS_VIEW);
    mStatus->setText(QStringLiteral("Showing subgraph %1#%2.").arg(asset, configuration));
}

void RendererWorkspace::refreshDeviceProfile()
{
    RenderGraphDeviceProfile profile;
    uint64 serial = 0;
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    profile.Kind = RenderGraphDeviceKind::Browser;
#endif
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    if (mPreviewSourceOrNull != nullptr && mPreviewSourceOrNull->HasDevice() == true)
    {
        serial = mPreviewSourceOrNull->GetDeviceSerial();
        if (serial == mProfiledDeviceSerial)
        {
            return;
        }
        const RenderGraphDeviceProfile probed = ProbeRenderGraphDeviceProfile(mPreviewSourceOrNull->GetDevice());
        if (probed.Kind != RenderGraphDeviceKind::Unknown)
        {
            profile = probed;
        }
        // A device still starting reports Unknown; probe again on its next change.
        serial = probed.Kind == RenderGraphDeviceKind::Unknown ? 0 : serial;
    }
#endif
    if (serial == mProfiledDeviceSerial && profile.Kind == mCanvas->GetDeviceProfile().Kind)
    {
        return;
    }
    mProfiledDeviceSerial = serial;
    mCanvas->SetDeviceProfile(profile);
    if (mDocument.IsLoaded() == true)
    {
        renderTree(false);
    }
}

void RendererWorkspace::SetPreviewSource(RenderPreview* sourceOrNull)
{
    if (sourceOrNull == mPreviewSourceOrNull)
    {
        return;
    }
    mPreviewPump.Stop();
    if (mPreviewSourceOrNull != nullptr)
    {
        disconnect(mPreviewSourceOrNull, nullptr, this, nullptr);
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewOrNull != nullptr)
    {
        // Release generations on the previous viewport's device; the new source's device (once
        // it has one) is attached by ServicePreview, which also restages the requested generation.
        mPreviewOrNull->Detach();
    }
#endif
    mPreviewSourceOrNull = sourceOrNull;
    mCanvas->SetReferenceSize({});
    mProfiledDeviceSerial = 0;
    refreshDeviceProfile();
    mPreviewDeviceSerial = 0;
    mPreviewSceneIdentity.clear();
    mExtractionProblemWorldRevision = 0;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mPreviewWorldRevision = 0;
    mExtractedWorldRevision = 0;
    mPreviewValidationRequest = 0;
#endif
    mArePreviewInputsDirty = true;
    Q_EMIT PreviewWorldChanged();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewSourceOrNull != nullptr && mPreviewOrNull != nullptr)
    {
        connect(mPreviewSourceOrNull,
                &RenderPreview::SourceWorldChanged,
                this,
                &RendererWorkspace::PreviewWorldChanged);
        mPreviewOrNull->SetForceRaster(mPreviewSourceOrNull->ShouldForceRaster());
        connect(mPreviewSourceOrNull, &RenderPreview::RendererPreferenceChanged, this, [this](bool shouldForceRaster) {
            mPreviewOrNull->SetForceRaster(shouldForceRaster);
            if (mPreviewSourceOrNull->HasDevice() == true)
            {
                mPreviewPump.Start();
            }
        });
        mPreviewOrNull->SetExecution(mPreviewSourceOrNull->GetGraphExecution());
        connect(mPreviewSourceOrNull,
                &RenderPreview::GraphExecutionChanged,
                this,
                [this](graphics::renderer::RenderGraphExecution execution) {
                    mPreviewOrNull->SetExecution(execution);
                    if (mPreviewSourceOrNull->HasDevice() == true)
                    {
                        mPreviewPump.Start();
                    }
                });
        // Release generations before RenderPreview destroys the shared device.
        connect(mPreviewSourceOrNull, &RenderPreview::DeviceStopping, this, [this]() {
            mPreviewPump.Stop();
            mPreviewOrNull->Detach();
            mPreviewDeviceSerial = 0;
            mProfiledDeviceSerial = 0;
            mCanvas->SetDeviceProfile({});
            if (mIsDefaultPreview == true)
            {
                prepareDefaultPreview();
            }
        });
    }
#endif
    if (mPreviewSourceOrNull != nullptr)
    {
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
        mCanvas->SetReferenceSize(mPreviewSourceOrNull->GetDrawableSize());
        connect(mPreviewSourceOrNull, &RenderPreview::DrawableSizeChanged, this, [this](const QSize& size) {
            mCanvas->SetReferenceSize(size);
            mArePreviewInputsDirty = true;
        });
#endif
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
        connect(mPreviewSourceOrNull, &RenderPreview::FrameReady, this, &RendererWorkspace::refreshDeviceProfile);
        connect(mPreviewSourceOrNull, &RenderPreview::Stopped, this, &RendererWorkspace::refreshDeviceProfile);
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        connect(mPreviewSourceOrNull, &RenderPreview::RenderAdmissionChanged, this, [this]() {
            if (mPreviewSourceOrNull->HasDevice() == true)
            {
                mPreviewPump.Start();
                mPreviewPump.Wake();
            }
        });
        const auto refreshView = [this]() {
            mArePreviewInputsDirty = true;
            mPreviewPump.Wake();
        };
        connect(mPreviewSourceOrNull, &RenderPreview::NavigationChanged, this, refreshView);
        connect(mPreviewSourceOrNull, &RenderPreview::SequencePreviewChanged, this, refreshView);
        connect(mPreviewSourceOrNull, &RenderPreview::RasterExposureChanged, this, refreshView);
        connect(mPreviewSourceOrNull, &RenderPreview::LightingViewChanged, this, refreshView);
        connect(mPreviewSourceOrNull, &RenderPreview::Changed, this, [this]() {
            mArePreviewInputsDirty = true;
            refreshDeviceProfile();
            if (mPreviewSourceOrNull->HasDevice() == true)
            {
                mPreviewPump.Start();
                mPreviewPump.Wake();
            }
        });
        if (mPreviewSourceOrNull->HasDevice() == true)
        {
            mPreviewPump.Start();
        }
#endif
        connect(mPreviewSourceOrNull, &QObject::destroyed, this, [this]() {
            mPreviewPump.Stop();
            mPreviewSourceOrNull = nullptr;
            mCanvas->SetReferenceSize({});
            mPreviewDeviceSerial = 0;
            Q_EMIT CommandsChanged();
        });
    }
    renderPreview();
    Q_EMIT CommandsChanged();
}

bool RendererWorkspace::PreviewRuntime(RenderGraphSource source)
{
    if (mPreviewOrNull == nullptr)
    {
        mStatus->setText(QStringLiteral("The render-graph preview needs the native editor built with "
                                        "LUDUS_EDITOR_RENDER_PREVIEW."));
        renderPreview();
        return false;
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (canPreviewDocument() == false)
    {
        return false;
    }
    // The unedited engine default previews the editor's prebuilt generation; anything else
    // previews its canonical project build output, which is empty outside the project.
    const QString runtime = source == RenderGraphSource::Saved && mDocument.IsBuiltIn() == true
                                ? GetDefaultRenderGraphRuntime()
                                : GetPreviewPackagePath();
    if (runtime.isEmpty() == true)
    {
        return false;
    }
    const bool isPreviousPreviewDefault = mIsDefaultPreview;
    mIsDefaultPreview = runtime == GetDefaultRenderGraphRuntime();
    RenderGraphPreviewSource provenance;
    provenance.ModelDirectory = mDocument.GetPackageRoot();
    if (mHasResult == true && mLastResult.IsSuccessful == true &&
        (mLastResult.Request.Action == QStringLiteral("build") ||
         mLastResult.Request.Action == QStringLiteral("cook-runtime")) &&
        mLastResult.Request.InputIdentity.isEmpty() == false &&
        mLastResult.Request.InputIdentity == getBuildIdentity(source) && mLastResult.Request.Source == source)
    {
        provenance.SourceRevision = mLastResult.Request.Revision;
        provenance.EditTrace = mLastResult.Request.EditTrace;
        const QByteArray rootBytes = source == RenderGraphSource::Saved ? mDocument.GetSaved(mDocument.GetRootGraph())
                                                                        : mDocument.GetDraft(mDocument.GetRootGraph());
        const QJsonObject root = QJsonDocument::fromJson(rootBytes).object();
        provenance.Configuration = mConfiguration->currentText() == DEFAULT_CONFIGURATION
                                       ? root.value(QStringLiteral("default")).toString()
                                       : mConfiguration->currentText();
        provenance.InputIdentity = ComputeRenderGraphBuildIdentity(mDocument, provenance.Configuration, source);
        provenance.RootFile = mDocument.GetRootGraph();
        provenance.ProjectGraphPath = GetProjectRootGraphPath();
        const QJsonObject runtimeResult = mLastResult.Payload.value(QStringLiteral("runtime")).toObject();
        if (QDir::cleanPath(runtimeResult.value(QStringLiteral("runtime_package")).toString()) ==
                QDir::cleanPath(runtime) &&
            runtimeResult.value(QStringLiteral("configuration")).toString() == provenance.Configuration)
        {
            provenance.Generation = runtimeResult.value(QStringLiteral("generation")).toString().toLatin1();
            provenance.RuntimeIdentity = runtimeResult.value(QStringLiteral("sha256")).toString().toLatin1();
        }
    }
    QPointer<RenderPreview> restartSourceOrNull;
    if (mPreviewSourceOrNull != nullptr && mPreviewSourceOrNull->HasDevice() == true)
    {
        graphics::rhi::DeviceInfo information;
        const graphics::rhi::DeviceStatus status =
            graphics::rhi::GetDeviceInfo(mPreviewSourceOrNull->GetDevice(), information);
        if (status == graphics::rhi::DeviceStatus::Failed || status == graphics::rhi::DeviceStatus::DeviceLost)
        {
            // Stage the requested runtime while detached so startup opens the new package on the fresh device.
            restartSourceOrNull = mPreviewSourceOrNull;
            restartSourceOrNull->Stop();
        }
    }
    const uint64 previousCandidate = mPreviewOrNull->GetReport().CandidateGeneration;
    mPreviewInputIdentity = getBuildIdentity(source);
    mPreviewSourceVersion = source;
    const RenderGraphPreviewLoad loaded = mPreviewOrNull->Load(runtime, GetDefaultRenderGraphRuntime(), provenance);
    const bool hasPublishedStatus = mPreviewOrNull->GetLoadProblem().isEmpty() == false ||
                                    mPreviewOrNull->GetReport().CandidateGeneration != previousCandidate;
    const bool isAccepted = loaded == RenderGraphPreviewLoad::Staged || loaded == RenderGraphPreviewLoad::Waiting;
    if (isAccepted == false)
    {
        mIsDefaultPreview = isPreviousPreviewDefault;
    }
    setProblem(mBuildProblem,
               isAccepted == true || hasPublishedStatus == true ? QString() : mPreviewOrNull->GetDisplayStatus());
    renderPreview();
    if (isAccepted == true)
    {
        mBindingOrNull->ClearBuildProblem();
    }
    if (isAccepted == true && restartSourceOrNull.isNull() == false &&
        restartSourceOrNull.data() == mPreviewSourceOrNull)
    {
        restartSourceOrNull->SetProjectGraphProblem({});
        if (restartSourceOrNull->Start() == false)
        {
            return false;
        }
    }
    if (mPreviewSourceOrNull != nullptr && mPreviewSourceOrNull->HasDevice() == true)
    {
        mPreviewPump.Start();
    }
    ServicePreview();
    return isAccepted;
#else
    static_cast<void>(source);
    return false;
#endif
}

bool RendererWorkspace::isDrawingShownGraph() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return mPreviewOrNull != nullptr && mIsWorldRenderingEnabled == true && mDocument.IsBuiltIn() == false &&
           mBindingOrNull->Matches(mDocument, GetConfiguration()) == true;
#else
    return false;
#endif
}

/// Script values and results over the workspace's one live graph. Two viewports show the same rendered graph, so a
/// script runs once per render however many of them present it.
class RendererWorkspace::ScriptPreview final : public RenderScriptPreview
{
public:
    explicit ScriptPreview(RendererWorkspace& inoutWorkspace) : mWorkspace(inoutWorkspace) {}

    [[nodiscard]] uint64 RenderPassValues(const QVector<RenderScriptValue>& values) override
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        if (mWorkspace.mPreviewOrNull == nullptr)
        {
            return 0;
        }
        QVector<RenderGraphPassValue> passes;
        for (const RenderScriptValue& value : values)
        {
            RenderGraphPassValue pass;
            pass.Pass = value.Pass;
            qsizetype index = passes.size();
            for (qsizetype candidate = 0; candidate < passes.size(); ++candidate)
            {
                index = passes.at(candidate).Pass == value.Pass ? candidate : index;
            }
            if (index == passes.size())
            {
                passes.append(pass);
            }
            if (value.Port == QStringLiteral("exposure"))
            {
                passes[index].Inputs.ToneMappingExposure = static_cast<float32>(value.Value);
            }
            else
            {
                passes[index].Inputs.AccumulationSamples = static_cast<uint32>(value.Value);
            }
        }
        mWorkspace.mPreviewOrNull->SetPassValues(passes);
        if (mWorkspace.mPreviewRevision == 0 || mWorkspace.mPreviewSceneIdentity.isEmpty() == true)
        {
            return 0;
        }
        mWorkspace.mPreviewOrNull->SetCamera(mWorkspace.mScriptView, ++mWorkspace.mPreviewRevision);
        mWorkspace.mPreviewPump.Wake();
        return mWorkspace.mPreviewRevision;
#else
        static_cast<void>(values);
        return 0;
#endif
    }

    [[nodiscard]] bool RequestResults(uint64 request, const QJsonArray& ports, QString& outProblem) override
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        return mWorkspace.mPreviewOrNull != nullptr &&
               mWorkspace.mPreviewOrNull->RequestResults(request, ports, outProblem) == true;
#else
        static_cast<void>(request);
        static_cast<void>(ports);
        outProblem = QStringLiteral("This Editor has no live graph preview. Read results in a desktop Editor.");
        return false;
#endif
    }

    void CancelResults(uint64 request) override
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        if (mWorkspace.mPreviewOrNull != nullptr)
        {
            mWorkspace.mPreviewOrNull->CancelResults(request);
        }
#else
        static_cast<void>(request);
#endif
    }

    void Wake() override
    {
        mWorkspace.mPreviewPump.Wake();
    }

    [[nodiscard]] RenderResultSource DescribeResult() const override
    {
        RenderResultSource result;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        const RenderPreview* sourceOrNull = mWorkspace.mPreviewSourceOrNull;
        if (sourceOrNull == nullptr || mWorkspace.isDrawingShownGraph() == false || mWorkspace.mPreviewRevision == 0 ||
            mWorkspace.mPreviewSceneIdentity.isEmpty() == true)
        {
            result.Problem = QStringLiteral("The viewport has not drawn this graph yet. Show the viewport, select this "
                                            "graph there and wait for its first render.");
            return result;
        }
        if (mWorkspace.mExtractionProblem.isEmpty() == false)
        {
            result.Problem = mWorkspace.mExtractionProblem;
            return result;
        }
        const RenderGraphPreviewSource& drawn = mWorkspace.mPreviewOrNull->GetActiveSource();
        if (mWorkspace.IsBuildPending() == true || mWorkspace.mBindingOrNull->IsPending() == true ||
            drawn.InputIdentity !=
                ComputeRenderGraphBuildIdentity(mWorkspace.mDocument, drawn.Configuration, RenderGraphSource::Draft))
        {
            result.Problem = QStringLiteral("The viewport still draws an earlier version of this graph. Choose Build & "
                                            "Preview, or save the graph, and wait for the new image.");
            return result;
        }
        if (mWorkspace.mArePreviewInputsDirty == true)
        {
            result.Problem = QStringLiteral("The World or the camera changed after the last render. Show the viewport "
                                            "and wait for the new image.");
            return result;
        }
        QJsonArray matrix;
        for (const foundation::math::Vector4& column : mWorkspace.mScriptView.WorldToClip.Columns)
        {
            matrix.append(static_cast<float64>(column.X));
            matrix.append(static_cast<float64>(column.Y));
            matrix.append(static_cast<float64>(column.Z));
            matrix.append(static_cast<float64>(column.W));
        }
        result.View = {{QStringLiteral("width"), static_cast<qint64>(mWorkspace.mScriptView.LodWidth)},
                       {QStringLiteral("height"), static_cast<qint64>(mWorkspace.mScriptView.LodHeight)},
                       { QStringLiteral("world_to_clip"),
                         matrix }};
        result.Assets = QString::fromLatin1(sourceOrNull->Scene().AssetsIdentity.toHex());
        result.Environment = CaptureExperimentEnvironmentProvenance(sourceOrNull->GetDevice());
#else
        result.Problem = QStringLiteral("This Editor has no live graph preview. Save a baseline in a desktop Editor.");
#endif
        return result;
    }

private:
    RendererWorkspace& mWorkspace;
};

void RendererWorkspace::createScriptPreview()
{
    mScriptPreview.reset(new ScriptPreview(*this));
}

void RendererWorkspace::connectScriptPreview()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    connect(mPreviewOrNull, &RenderGraphPreview::GenerationActivated, this, [this](quint64 generation) {
        mScriptGeneration = generation;
        mScriptsOrNull->AcceptGeneration(generation);
    });
    connect(mPreviewOrNull,
            &RenderGraphPreview::ResultsReadable,
            mScriptsOrNull,
            &RenderScriptController::OfferResults);
    connect(mPreviewOrNull, &RenderGraphPreview::ResultsRead, mScriptsOrNull, &RenderScriptController::AcceptResults);
    connect(mPreviewOrNull, &RenderGraphPreview::ResultsDropped, mScriptsOrNull, &RenderScriptController::DropResults);
#endif
}

void RendererWorkspace::ServicePreview()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewOrNull == nullptr)
    {
        return;
    }
    LUDUS_PROFILE_SCOPE(EditorGraphService);
    RenderGraphPreview& preview = *mPreviewOrNull;
    const ScopedViewportService traceService(
        preview.GetFrameTrace(),
        mPreviewSourceOrNull != nullptr ? mPreviewSourceOrNull->GetNextProfileFrameId() : 0,
        mPreviewSourceOrNull != nullptr ? mPreviewSourceOrNull->GetDeviceSerial() : 0);
    QElapsedTimer preparationTimer;
    preparationTimer.start();
    if (mPreviewSourceOrNull != nullptr && mPreviewSourceOrNull->HasDevice() == true &&
        (preview.IsAttached() == false || mPreviewSourceOrNull->GetDeviceSerial() != mPreviewDeviceSerial))
    {
        preview.Detach();
        if (preview.Attach(mPreviewSourceOrNull->GetDevice(), mPreviewSourceOrNull->GetSurface()) == true)
        {
            mPreviewDeviceSerial = mPreviewSourceOrNull->GetDeviceSerial();
            mPreviewSceneIdentity.clear();
            mPreviewWorldRevision = 0;
            mPreviewValidationRequest = 0;
            mArePreviewInputsDirty = true;
            refreshDeviceProfile();
        }
    }
    if (mWorldDataLiveOrNull != nullptr)
    {
        // An edit of this event-loop pass changes the records together with the scene.
        mWorldDataLiveOrNull->Flush();
    }
    if (mPreviewSourceOrNull != nullptr)
    {
        preview.SetViewportSize(mPreviewSourceOrNull->GetDrawableSize());
    }
    const QSize target = preview.GetTargetSize();
    const bool shouldUseDynamicGi = preview.IsDynamicGiEnabled() == true && preview.CanShowWorkLight() == true;
    const QSharedPointer<const WorldSurfaceBake> surfaceBake =
        mPreviewSourceOrNull != nullptr && shouldUseDynamicGi == false ? mPreviewSourceOrNull->GetSurfaceBake()
                                                                       : QSharedPointer<const WorldSurfaceBake>{};
    const bool shouldShowWorkLight = preview.ShouldShowWorkLight();
    constexpr float32 TRIAL_GLASS_THICKNESS_METRES = 0.01F;
    const renderer::DeferredLightingView lightingView = mPreviewSourceOrNull != nullptr
                                                            ? mPreviewSourceOrNull->GetLightingView()
                                                            : renderer::DeferredLightingView::Final;
    const float32 glassThicknessMetres = preview.IsClearGlassEnabled() == true && mPreviewSourceOrNull != nullptr &&
                                                 (lightingView == renderer::DeferredLightingView::Final ||
                                                  lightingView == renderer::DeferredLightingView::IndirectDiffuse)
                                             ? TRIAL_GLASS_THICKNESS_METRES
                                             : 0;
    const renderer::ScreenSpaceDiffuse diffuseBounce =
        shouldUseDynamicGi == true ? renderer::ScreenSpaceDiffuse::DynamicProbes
        : preview.IsScreenSpaceGiEnabled() == true && preview.CanShowWorkLight() == true
            ? renderer::ScreenSpaceDiffuse::Half
            : renderer::ScreenSpaceDiffuse::Off;
    const uint64 validationRequest =
        mPreviewSourceOrNull != nullptr ? mPreviewSourceOrNull->GetActiveValidationRequest() : 0;
    const bool hasNewValidationRequest = validationRequest != 0 && validationRequest != mPreviewValidationRequest;
    mArePreviewInputsDirty = mArePreviewInputsDirty == true || hasNewValidationRequest == true ||
                             target != mPreviewTargetSize || diffuseBounce != mPreviewDiffuseBounce ||
                             surfaceBake != mPreviewSurfaceBake || shouldShowWorkLight != mShouldShowPreviewWorkLight ||
                             glassThicknessMetres != mPreviewGlassThicknessMetres;
    mPreviewTargetSize = target;
    if (mPreviewSourceOrNull != nullptr && preview.IsAttached() == true && target.isEmpty() == false &&
        mArePreviewInputsDirty == true)
    {
        // The World viewport's current camera or orbit, at the graph's exported extent. The
        // runtime profile admits only finite projections, so request a finite reverse-Z
        // projection of the same camera; the graph converts it only for passes that need
        // conventional depth.
        graphics::renderer::ViewDescription view;
        QString error;
        const RenderScene& scene = mPreviewSourceOrNull->Scene();
        const uint64 worldRevision = mPreviewSourceOrNull->GetWorldRevision();
        const uint64 sequenceRevision = mPreviewSourceOrNull->GetSequencePreviewRevision();
        const bool hasChangedScene = scene.Identity != mPreviewSceneIdentity ||
                                     worldRevision != mPreviewWorldRevision ||
                                     sequenceRevision != mSequencePreviewRevision || surfaceBake != mPreviewSurfaceBake;
        if (hasChangedScene == true && mIsWorldDataShown == false && mWorldDataLiveOrNull != nullptr)
        {
            // World Data already reads a later edit. This scene needs the records of its own World state.
            Q_EMIT PreviewWorldChanged();
            mWorldDataLiveOrNull->Flush();
        }
        if (mIsWorldDataShown == true && (hasChangedScene == false || scene.ShouldUseEmptyWorldView() == true))
        {
            sendWorldData();
        }
        if (scene.ShouldUseEmptyWorldView() == true)
        {
            // Nothing to extract, and no geometry to bound a finite projection. This is not a
            // problem: the World viewport draws the empty World with its built-in view meanwhile.
            if (scene.Identity != mPreviewSceneIdentity || worldRevision != mPreviewWorldRevision)
            {
                setExtractionProblem({});
                mPreviewStatus->setText(
                    QStringLiteral("The World has no objects yet; the graph renders once it has some."));
                mPreviewSceneIdentity = scene.Identity;
                mPreviewWorldRevision = worldRevision;
                mPreviewValidationRequest = validationRequest;
            }
        }
        else
        {
            const bool hasView = mPreviewSourceOrNull->DescribeGraphView(static_cast<uint32>(target.width()),
                                                                         static_cast<uint32>(target.height()),
                                                                         view,
                                                                         error);
            if (hasView == false && scene.Identity.isEmpty() == false &&
                (scene.Identity != mPreviewSceneIdentity || worldRevision != mPreviewWorldRevision))
            {
                mPreviewStatus->setText(error);
                setExtractionProblem(error);
            }
            view.RasterExposureStops = mPreviewSourceOrNull->GetRasterExposureStops();
            const ViewportExposure exposure = mPreviewSourceOrNull->ResolveExposure();
            view.Exposure = exposure.Mode;
            view.ExposureValue100 = exposure.ExposureValue100;
            view.ShouldShowWorkLight = shouldShowWorkLight;
            view.RasterClearGlassThicknessMetres = glassThicknessMetres;
            view.DiffuseBounce = diffuseBounce;
            view.LightingView = lightingView;
            view.LightingViewSourceId = mPreviewSourceOrNull->GetLightingViewSourceId();
            if (hasView == true &&
                (hasChangedScene == true || hasNewValidationRequest == true || mHasNewWorldData == true ||
                 AreMatricesEqual(view.WorldToClip, mPreviewWorldToClip) == false ||
                 view.LodWidth != mScriptView.LodWidth || view.LodHeight != mScriptView.LodHeight ||
                 view.RasterExposureStops != mPreviewExposureStops || view.Exposure != mPreviewExposureMode ||
                 view.ExposureValue100 != mPreviewExposureValue100 || view.LightingView != mPreviewLightingView ||
                 view.ShouldShowWorkLight != mShouldShowPreviewWorkLight ||
                 view.RasterClearGlassThicknessMetres != mPreviewGlassThicknessMetres ||
                 view.DiffuseBounce != mPreviewDiffuseBounce ||
                 view.LightingViewSourceId != mPreviewLightingViewSourceId))
            {
                LUDUS_PROFILE_SCOPE(EditorGraphWorldExtraction);
                bool hasUpdatedInputs = false;
                if (hasChangedScene == false &&
                    (mPreviewDiffuseBounce == renderer::ScreenSpaceDiffuse::DynamicProbes) == shouldUseDynamicGi)
                {
                    preview.SetCamera(view, ++mPreviewRevision);
                    hasUpdatedInputs = true;
                }
                else
                {
                    RenderGraphExtraction extraction;
                    renderer::WorldFeatureSupport voxelSupport = renderer::WorldFeatureSupport::NotRendered;
                    const bool shouldOmitVoxelChunkMeshes =
                        preview.GetWorldFeatureSupport(renderer::WorldFeature::VoxelGrids, voxelSupport) == true &&
                        voxelSupport != renderer::WorldFeatureSupport::NotRendered;
                    if (MakeRenderGraphExtraction(mPreviewSourceOrNull->MakeSequencePreviewScene(),
                                                  view,
                                                  ++mPreviewRevision,
                                                  extraction,
                                                  error,
                                                  surfaceBake,
                                                  RenderGraphMaterialSource::Preview,
                                                  shouldOmitVoxelChunkMeshes) == true)
                    {
                        setExtractionProblem({});
                        extraction.ContentRevision = mPreviewRevision;
                        extraction.SequenceRevision = sequenceRevision;
                        syncWorldDataPoses(extraction.Scene);
                        sendWorldData();
                        preview.SetExtraction(extraction);
                        hasUpdatedInputs = true;
                    }
                    else
                    {
                        setExtractionProblem(error);
                        mPreviewStatus->setText(error);
                    }
                }
                if (hasUpdatedInputs == true)
                {
                    const bool hasMovedCamera = AreMatricesEqual(view.WorldToClip, mPreviewWorldToClip) == false;
                    mScriptView = view;
                    mScriptsOrNull->PrepareRender(mPreviewRevision,
                                                  mScriptGeneration,
                                                  hasChangedScene == true    ? QStringLiteral("World changed")
                                                  : hasMovedCamera == true   ? QStringLiteral("Camera moved")
                                                  : mHasNewWorldData == true ? QStringLiteral("World Data changed")
                                                                             : QStringLiteral("View settings changed"),
                                                  hasMovedCamera);
                    mHasNewWorldData = false;
                    mPreviewSceneIdentity = scene.Identity;
                    mPreviewWorldRevision = worldRevision;
                    mExtractedWorldRevision = worldRevision;
                    mPreviewValidationRequest = validationRequest;
                    mPreviewSurfaceBake = surfaceBake;
                    mSequencePreviewRevision = sequenceRevision;
                    mPreviewWorldToClip = view.WorldToClip;
                    mPreviewExposureStops = view.RasterExposureStops;
                    mPreviewExposureMode = view.Exposure;
                    mPreviewExposureValue100 = view.ExposureValue100;
                    mShouldShowPreviewWorkLight = view.ShouldShowWorkLight;
                    mPreviewGlassThicknessMetres = view.RasterClearGlassThicknessMetres;
                    mPreviewDiffuseBounce = view.DiffuseBounce;
                    mPreviewLightingView = view.LightingView;
                    mPreviewLightingViewSourceId = view.LightingViewSourceId;
                }
            }
        }
        mArePreviewInputsDirty = false;
    }
    if (mPreviewSourceOrNull != nullptr)
    {
        refreshRenderWarning(mPreviewSourceOrNull->Scene());
    }
    constexpr foundation::float64 NANOSECONDS_PER_MILLISECOND = 1'000'000.0;
    const bool hasVisibleConsumer =
        mPreviewSourceOrNull == nullptr || mPreviewSourceOrNull->ShouldRenderPresentation() == true ||
        mPreviewImage->visibleRegion().isEmpty() == false || mTextureViewerOrNull->visibleRegion().isEmpty() == false;
    // A capture owns the viewport device, or the author's game plays: finish what was submitted, prepare nothing.
    const bool hasActiveCapture =
        mPreviewSourceOrNull != nullptr &&
        (mPreviewSourceOrNull->HasActiveGpuCapture() == true || mPreviewSourceOrNull->IsPausedForPlay() == true);
    const RenderGraphPreviewWork work = hasActiveCapture == true     ? RenderGraphPreviewWork::FinishPending
                                        : hasVisibleConsumer == true ? RenderGraphPreviewWork::Render
                                                                     : RenderGraphPreviewWork::Prepare;
    preview.Tick(static_cast<foundation::float64>(preparationTimer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND, work);
    if (mPreviewPage->isVisible() == true)
    {
        refreshSceneParticipation();
    }
    mPreviewPump.SetProducerPending(preview.HasPendingWork());
    if (mPreviewSourceOrNull == nullptr || mPreviewSourceOrNull->HasDevice() == false ||
        (preview.GetTargetSize().isEmpty() == true && preview.HasPendingWork() == false))
    {
        mPreviewPump.Stop();
    }
#endif
}

void RendererWorkspace::renderPreview()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewOrNull != nullptr)
    {
        using graphics::renderer::RenderGraphCandidateState;
        const RenderGraphCandidateState candidate = mPreviewOrNull->GetReport().Candidate;
        const bool hasFailed = mPreviewOrNull->GetLoadProblem().isEmpty() == false ||
                               candidate == RenderGraphCandidateState::Failed ||
                               candidate == RenderGraphCandidateState::RestartRequired;
        const bool hasDeviceFailure = mPreviewOrNull->HasFailedDevice();
        if (hasDeviceFailure == true)
        {
            setProblem(
                mActivationProblem,
                QStringLiteral(
                    "The graphics processor stopped drawing the preview. Choose Restore preview to reconnect it."));
        }
        else if (hasFailed == true && (mBindingOrNull->IsBound() == true ||
                                       mPreviewInputIdentity == getBuildIdentity(mPreviewSourceVersion) ||
                                       (mIsDefaultPreview == true && mPreviewInputIdentity.isEmpty() == true)))
        {
            setProblem(mActivationProblem, mPreviewOrNull->GetDisplayStatus());
        }
        else
        {
            setProblem(mActivationProblem, {});
        }
        const RenderGraphUniformRepair uniformRepair = mPreviewOrNull->GetUniformRepair();
        setProblem(mUniformProblem, uniformRepair.Problem);
        static_cast<PreviewImage*>(mPreviewImage)->SetImage(mPreviewOrNull->GetImage());
        QString previewStatus = hasDeviceFailure == true ? mActivationProblem : mPreviewOrNull->GetStatus();
        if (mPreviewSourceOrNull != nullptr && mPreviewSourceOrNull->Scene().AlwaysOnLightIds.isEmpty() == false)
        {
            const usize chartDraws = mPreviewOrNull->GetSurfaceChartDrawCount();
            const usize probeDraws = mPreviewOrNull->GetProbeReceiverDrawCount();
            const QString failure = mPreviewSourceOrNull->GetSurfaceBakeFailure();
            if (chartDraws != 0 || probeDraws != 0)
            {
                if (chartDraws != 0)
                {
                    previewStatus += QStringLiteral("\nSurface charts in use on %1 draws.").arg(chartDraws);
                }
                if (probeDraws != 0)
                {
                    previewStatus += QStringLiteral("\nProbe GI in use on %1 receiver draws.").arg(probeDraws);
                }
            }
            else if (failure.isEmpty() == false)
            {
                previewStatus += QLatin1Char('\n') + failure;
            }
            else if (mPreviewSourceOrNull->GetSurfaceBake().isNull() == false)
            {
                previewStatus += QStringLiteral("\nSurface bake ready. The active graph uses realtime lighting.");
            }
            else
            {
                previewStatus += QStringLiteral("\nSurface bake pending. Using realtime lighting.");
            }
        }
        if (mPreviewStatus->text() != previewStatus)
        {
            mPreviewStatus->setText(previewStatus);
        }
        const bool hasPresentedCatalogue = mPreviewOrNull->HasPresentedCatalogue();
        const bool isPreparing = candidate == graphics::renderer::RenderGraphCandidateState::Preparing ||
                                 candidate == graphics::renderer::RenderGraphCandidateState::NeedsUpdate;
        // Camera revisions change the preview's detailed status every frame. Source currency
        // depends on publication, not navigation; avoid hashing the source package for each frame.
        if (mSourcePresentedGeneration != mPreviewOrNull->GetPresentedGeneration() ||
            mHasSourcePresentedCatalogue != hasPresentedCatalogue || mIsSourcePreviewPreparing != isPreparing)
        {
            mSourcePresentedGeneration = mPreviewOrNull->GetPresentedGeneration();
            mHasSourcePresentedCatalogue = hasPresentedCatalogue;
            mIsSourcePreviewPreparing = isPreparing;
            renderSourceStatus();
        }
        mPreviewButton->setEnabled(mDocument.IsLoaded());
        return;
    }
#endif
    mPreviewButton->setEnabled(false);
    mPreviewStatus->setText(QStringLiteral("The render-graph preview needs the native editor built with "
                                           "LUDUS_EDITOR_RENDER_PREVIEW and pinned shader tools."));
}
} // namespace ludus::editor
