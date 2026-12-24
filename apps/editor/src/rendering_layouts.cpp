#include "internal/rendering_layouts.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSaveFile>
#include <QWidget>

// The six presets and their entry suggestions follow the rendering workspace design ("Start from the work" in
// docs/architecture/editor-interaction-design.md#rendering-workspace). Only existing documents and tool windows are
// arranged; richer controls join a preset as their owning features land.

namespace ludus::editor
{
namespace
{
constexpr foundation::int32 LIBRARY_VERSION = 1;
constexpr foundation::int32 SESSION_VERSION = 1;
constexpr foundation::int32 WELL_STATE_VERSION = 2;
constexpr QLatin1StringView VERSION_KEY{"version"};
constexpr QLatin1StringView LAYOUTS_KEY{"layouts"};
constexpr QLatin1StringView NAME_KEY{"name"};
constexpr QLatin1StringView PRESET_KEY{"preset"};
constexpr QLatin1StringView DOCUMENTS_KEY{"documents"};
constexpr QLatin1StringView SHOWN_TOOLS_KEY{"shownTools"};
constexpr QLatin1StringView HIDDEN_TOOLS_KEY{"hiddenTools"};
constexpr QLatin1StringView CHOICE_KEY{"choice"};
constexpr QLatin1StringView ARRANGEMENTS_KEY{"arrangements"};
constexpr QLatin1StringView PRESET_PREFIX{"preset:"};
constexpr QLatin1StringView SAVED_PREFIX{"saved:"};
/// Tool windows one layout may name; there are fewer docks than this.
constexpr qsizetype MAX_LAYOUT_TOOLS = 32;
constexpr qsizetype MAX_TOOL_ID_LENGTH = 64;
/// A session remembers one arrangement per preset and per saved layout.
constexpr qsizetype MAX_SESSION_ARRANGEMENTS =
    static_cast<qsizetype>(RENDERING_PRESET_COUNT) + MAX_SAVED_RENDERING_LAYOUTS;
/// Share of the width the left column takes in two-column presets, and of the left column the graph takes.
constexpr foundation::float64 PRIMARY_COLUMN_RATIO = 0.55;
constexpr foundation::float64 GRAPH_ROW_RATIO = 0.45;
/// Graph Composition gives the canvas most of the width.
constexpr foundation::float64 COMPOSITION_CANVAS_RATIO = 0.65;

constexpr foundation::StaticArray<RenderingPresetInfo, RENDERING_PRESET_COUNT> PRESETS{{
    {
        .Preset = RenderingPreset::MaterialAuthoring,
        .Id = QLatin1StringView("materialAuthoring"),
        .Title = QLatin1StringView("Material Authoring"),
        .Help = QLatin1StringView("World with Properties and the World Lists: material controls, affected slots and "
                                  "the actual object."),
    },
    {
        .Preset = RenderingPreset::ShaderDevelopment,
        .Id = QLatin1StringView("shaderDevelopment"),
        .Title = QLatin1StringView("Shader Development"),
        .Help = QLatin1StringView("Code beside World. Shader Explorer and Used By open on demand."),
    },
    {
        .Preset = RenderingPreset::PipelineDevelopment,
        .Id = QLatin1StringView("pipelineDevelopment"),
        .Title = QLatin1StringView("Pipeline Development"),
        .Help = QLatin1StringView("Graph above Code, beside World."),
    },
    {
        .Preset = RenderingPreset::GraphComposition,
        .Id = QLatin1StringView("graphComposition"),
        .Title = QLatin1StringView("Graph Composition"),
        .Help = QLatin1StringView("A large canvas beside World."),
    },
    {
        .Preset = RenderingPreset::GraphicsDebugging,
        .Id = QLatin1StringView("graphicsDebugging"),
        .Title = QLatin1StringView("Graphics Debugging"),
        .Help = QLatin1StringView("Graph and World with Render Preview for passes, resources and outputs."),
    },
    {
        .Preset = RenderingPreset::PerformanceAnalysis,
        .Id = QLatin1StringView("performanceAnalysis"),
        .Title = QLatin1StringView("Performance Analysis"),
        .Help = QLatin1StringView("Graph and World with Profiling and Timing."),
    },
}};

QJsonObject MakeGroup(const QStringList& documents, const QString& current)
{
    return {
        {QStringLiteral("documents"), QJsonArray::fromStringList(documents)},
        {QStringLiteral("current"), current},
    };
}

QJsonObject MakeSplit(Qt::Orientation orientation, const QList<foundation::float64>& ratios, const QJsonArray& children)
{
    QJsonArray values;
    for (const foundation::float64 ratio : ratios)
    {
        values.append(ratio);
    }
    return {
        {QStringLiteral("orientation"),
         orientation == Qt::Horizontal ? QStringLiteral("horizontal") : QStringLiteral("vertical")},
        {QStringLiteral("ratios"), values},
        {QStringLiteral("children"), children},
    };
}

QJsonObject MakeWellState(const QJsonArray& groups, const QJsonObject& split, foundation::int32 active)
{
    return {
        {QStringLiteral("version"), WELL_STATE_VERSION},
        {QStringLiteral("orientation"), split.value(QStringLiteral("orientation"))},
        {QStringLiteral("groups"), groups},
        {QStringLiteral("split"), split},
        {QStringLiteral("floating"), QJsonArray{}},
        {QStringLiteral("active"), active},
    };
}

/// primary beside secondary, below it in a narrow host, or both as tabs of one group in a small one.
QJsonObject MakePair(const QString& primary,
                     const QString& secondary,
                     foundation::float64 primaryRatio,
                     const QSize& host,
                     QStringList& outNotes)
{
    const bool hasColumns = host.width() >= 2 * MIN_RENDERING_PANE_WIDTH_PIXELS;
    const bool hasRows = host.height() >= 2 * MIN_RENDERING_PANE_HEIGHT_PIXELS;
    if (hasColumns == false && hasRows == false)
    {
        outNotes.append(QStringLiteral("The window is too small for two panes, so they share one tab group."));
        return MakeWellState({MakeGroup({primary, secondary}, primary)}, MakeSplit(Qt::Horizontal, {1.0}, {0}), 0);
    }
    if (hasColumns == false)
    {
        outNotes.append(QStringLiteral("The window is narrow, so the panes are stacked."));
    }
    return MakeWellState(
        {MakeGroup({primary}, primary), MakeGroup({secondary}, secondary)},
        MakeSplit(hasColumns == true ? Qt::Horizontal : Qt::Vertical, {primaryRatio, 1.0 - primaryRatio}, {0, 1}),
        0);
}

QJsonObject MakePipeline(const RenderingLayoutViews& views, const QSize& host, QStringList& outNotes)
{
    const bool hasColumns = host.width() >= 2 * MIN_RENDERING_PANE_WIDTH_PIXELS;
    const bool hasRows = host.height() >= 2 * MIN_RENDERING_PANE_HEIGHT_PIXELS;
    if (hasColumns == true && hasRows == true)
    {
        // Graph above Code in the left column, World on the right.
        return MakeWellState({MakeGroup({views.Graph}, views.Graph),
                              MakeGroup({views.Code}, views.Code),
                              MakeGroup({views.World}, views.World)},
                             MakeSplit(Qt::Horizontal,
                                       {PRIMARY_COLUMN_RATIO, 1.0 - PRIMARY_COLUMN_RATIO},
                                       {MakeSplit(Qt::Vertical, {GRAPH_ROW_RATIO, 1.0 - GRAPH_ROW_RATIO}, {0, 1}), 2}),
                             1);
    }
    if (hasColumns == false && hasRows == false)
    {
        outNotes.append(QStringLiteral("The window is too small for side-by-side panes, so Graph, Code and World "
                                       "share one tab group."));
        return MakeWellState({MakeGroup({views.Graph, views.Code, views.World}, views.Code)},
                             MakeSplit(Qt::Horizontal, {1.0}, {0}),
                             0);
    }
    outNotes.append(hasColumns == true
                        ? QStringLiteral("The window is short, so Graph and Code are tabs beside World.")
                        : QStringLiteral("The window is narrow, so Graph and Code are tabs above World."));
    return MakeWellState({MakeGroup({views.Graph, views.Code}, views.Code), MakeGroup({views.World}, views.World)},
                         MakeSplit(hasColumns == true ? Qt::Horizontal : Qt::Vertical,
                                   {PRIMARY_COLUMN_RATIO, 1.0 - PRIMARY_COLUMN_RATIO},
                                   {0, 1}),
                         0);
}

bool ReadToolList(const QJsonValue& value, QStringList& outTools)
{
    if (value.isUndefined() == true)
    {
        outTools.clear();
        return true;
    }
    const QJsonArray tools = value.toArray();
    if (value.isArray() == false || tools.size() > MAX_LAYOUT_TOOLS)
    {
        return false;
    }
    QStringList parsed;
    for (const QJsonValueConstRef tool : tools)
    {
        const QString id = tool.toString();
        if (tool.isString() == false || id.isEmpty() == true || id.size() > MAX_TOOL_ID_LENGTH ||
            parsed.contains(id) == true)
        {
            return false;
        }
        parsed.append(id);
    }
    outTools = parsed;
    return true;
}

bool IsValidName(const QString& name)
{
    return name.trimmed().isEmpty() == false && name.size() <= MAX_RENDERING_LAYOUT_NAME_LENGTH &&
           name.trimmed() == name;
}
} // namespace

const RenderingPresetInfo& GetRenderingPresetInfo(RenderingPreset preset)
{
    const foundation::usize index = static_cast<foundation::usize>(preset);
    LUDUS_REQUIRE(index < RENDERING_PRESET_COUNT);
    return PRESETS[index];
}

QList<RenderingPreset> GetRenderingPresets()
{
    QList<RenderingPreset> presets;
    for (const RenderingPresetInfo& info : PRESETS)
    {
        presets.append(info.Preset);
    }
    return presets;
}

bool TryParseRenderingPreset(QStringView id, RenderingPreset& outPreset)
{
    for (const RenderingPresetInfo& info : PRESETS)
    {
        if (id == info.Id)
        {
            outPreset = info.Preset;
            return true;
        }
    }
    return false;
}

RenderingLayout MakeRenderingPresetLayout(RenderingPreset preset,
                                          const RenderingLayoutViews& views,
                                          const QSize& hostSize,
                                          const RenderingLayoutCapabilities& capabilities,
                                          QStringList& outNotes)
{
    RenderingLayout layout;
    layout.Name = GetRenderingPresetInfo(preset).Title;
    layout.Preset = preset;
    const bool isNarrow = hostSize.width() < NARROW_RENDERING_HOST_WIDTH_PIXELS;
    // The inspector column and lower tools give way first on a laptop; a preset's essential tools stay.
    QStringList optional{QString(LIVE_INSPECTOR_TOOL),
                         QString(PROJECT_EXPLORER_TOOL),
                         QString(CONTENT_TOOL),
                         QString(SHADER_EXPLORER_TOOL),
                         QString(ALGORITHM_LIBRARY_TOOL),
                         QString(SHADER_USAGES_TOOL)};
    switch (preset)
    {
        case RenderingPreset::MaterialAuthoring:
            layout.Documents =
                MakeWellState({MakeGroup({views.World}, views.World)}, MakeSplit(Qt::Horizontal, {1.0}, {0}), 0);
            layout.ShownTools = {QString(PROPERTIES_TOOL), QString(WORLD_LISTS_TOOL)};
            layout.HiddenTools = {QString(RENDER_PREVIEW_TOOL), QString(PROFILING_TOOL)};
            break;
        case RenderingPreset::ShaderDevelopment:
            layout.Documents = MakePair(views.Code, views.World, PRIMARY_COLUMN_RATIO, hostSize, outNotes);
            layout.HiddenTools = {QString(PROPERTIES_TOOL), QString(LIVE_INSPECTOR_TOOL), QString(WORLD_LISTS_TOOL)};
            break;
        case RenderingPreset::PipelineDevelopment:
            layout.Documents = MakePipeline(views, hostSize, outNotes);
            layout.HiddenTools = {QString(PROPERTIES_TOOL), QString(LIVE_INSPECTOR_TOOL), QString(WORLD_LISTS_TOOL)};
            break;
        case RenderingPreset::GraphComposition:
            layout.Documents = MakePair(views.Graph, views.World, COMPOSITION_CANVAS_RATIO, hostSize, outNotes);
            layout.HiddenTools = {QString(PROPERTIES_TOOL), QString(LIVE_INSPECTOR_TOOL), QString(WORLD_LISTS_TOOL)};
            break;
        case RenderingPreset::GraphicsDebugging:
            layout.Documents = MakePair(views.Graph, views.World, 0.5, hostSize, outNotes);
            layout.ShownTools = {QString(RENDER_PREVIEW_TOOL)};
            layout.HiddenTools = {QString(PROPERTIES_TOOL), QString(LIVE_INSPECTOR_TOOL), QString(WORLD_LISTS_TOOL)};
            break;
        case RenderingPreset::PerformanceAnalysis:
            layout.Documents = MakePair(views.Graph, views.World, 0.5, hostSize, outNotes);
            layout.ShownTools = {QString(PROFILING_TOOL), QString(TIMING_TOOL)};
            layout.HiddenTools = {QString(PROPERTIES_TOOL), QString(LIVE_INSPECTOR_TOOL), QString(WORLD_LISTS_TOOL)};
            break;
    }
    if (isNarrow == true)
    {
        for (const QString& tool : optional)
        {
            if (layout.ShownTools.contains(tool) == false && layout.HiddenTools.contains(tool) == false)
            {
                layout.HiddenTools.append(tool);
            }
        }
    }
    const bool isGraphPreset = preset != RenderingPreset::MaterialAuthoring;
    if (capabilities.CanBuildPreview == false && isGraphPreset == true)
    {
        outNotes.append(QStringLiteral("This editor cannot build previews, so graph and shader edits stay in the "
                                       "draft until you open the project in the native editor."));
    }
    if (capabilities.CanCaptureGpu == false &&
        (preset == RenderingPreset::GraphicsDebugging || preset == RenderingPreset::PerformanceAnalysis))
    {
        outNotes.append(QStringLiteral("GPU capture is unavailable in this editor; use the native editor to record "
                                       "a frame."));
    }
    return layout;
}

RenderingPreset SuggestRenderingPreset(const RenderingEntry& entry)
{
    if (entry.IsProfiling == true)
    {
        return RenderingPreset::PerformanceAnalysis;
    }
    if (entry.IsInspectingResource == true)
    {
        return RenderingPreset::GraphicsDebugging;
    }
    if (entry.IsCodeActive == true)
    {
        return RenderingPreset::ShaderDevelopment;
    }
    if (entry.IsEditingMaterial == true)
    {
        return RenderingPreset::MaterialAuthoring;
    }
    // An open graph, or an explicit entry without other context: canvas, source and World together.
    return RenderingPreset::PipelineDevelopment;
}

QString MakePresetChoice(RenderingPreset preset)
{
    return QString(PRESET_PREFIX) + GetRenderingPresetInfo(preset).Id;
}

QString MakeSavedChoice(const QString& name)
{
    return QString(SAVED_PREFIX) + name;
}

bool TryGetChoicePreset(const QString& choice, RenderingPreset& outPreset)
{
    return choice.startsWith(PRESET_PREFIX) == true &&
           TryParseRenderingPreset(QStringView(choice).mid(PRESET_PREFIX.size()), outPreset) == true;
}

bool TryGetChoiceSavedName(const QString& choice, QString& outName)
{
    if (choice.startsWith(SAVED_PREFIX) == false || IsValidName(choice.mid(SAVED_PREFIX.size())) == false)
    {
        return false;
    }
    outName = choice.mid(SAVED_PREFIX.size());
    return true;
}

bool TryReadRenderingLayout(const QJsonObject& object, RenderingLayout& outLayout)
{
    RenderingLayout layout;
    layout.Name = object.value(NAME_KEY).toString();
    const QJsonValue documents = object.value(DOCUMENTS_KEY);
    if (IsValidName(layout.Name) == false || documents.isObject() == false ||
        TryParseRenderingPreset(object.value(PRESET_KEY).toString(), layout.Preset) == false ||
        ReadToolList(object.value(SHOWN_TOOLS_KEY), layout.ShownTools) == false ||
        ReadToolList(object.value(HIDDEN_TOOLS_KEY), layout.HiddenTools) == false)
    {
        return false;
    }
    for (const QString& tool : layout.ShownTools)
    {
        if (layout.HiddenTools.contains(tool) == true)
        {
            return false;
        }
    }
    // The arrangement itself is validated by DocumentWell::RestoreState when it is applied.
    layout.Documents = documents.toObject();
    outLayout = foundation::Move(layout);
    return true;
}

QJsonObject WriteRenderingLayout(const RenderingLayout& layout)
{
    return {
        {QString(NAME_KEY), layout.Name},
        {QString(PRESET_KEY), QString(GetRenderingPresetInfo(layout.Preset).Id)},
        {QString(DOCUMENTS_KEY), layout.Documents},
        {QString(SHOWN_TOOLS_KEY), QJsonArray::fromStringList(layout.ShownTools)},
        {QString(HIDDEN_TOOLS_KEY), QJsonArray::fromStringList(layout.HiddenTools)},
    };
}

bool RenderingLayoutLibrary::Load(const QString& path, QString& outProblem)
{
    mLayouts.clear();
    QFile file(path);
    if (path.isEmpty() == true || file.exists() == false)
    {
        return true;
    }
    if (file.open(QIODevice::ReadOnly) == false || file.size() > MAX_RENDERING_LAYOUT_FILE_BYTES)
    {
        outProblem = QStringLiteral("Saved rendering layouts could not be read; the presets are still available.");
        return false;
    }
    const QByteArray bytes = file.read(MAX_RENDERING_LAYOUT_FILE_BYTES + 1);
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
    const QJsonObject object = document.object();
    const QJsonArray layouts = object.value(LAYOUTS_KEY).toArray();
    if (error.error != QJsonParseError::NoError || document.isObject() == false ||
        bytes.size() > MAX_RENDERING_LAYOUT_FILE_BYTES || object.value(VERSION_KEY).toInt() != LIBRARY_VERSION ||
        object.value(LAYOUTS_KEY).isArray() == false || layouts.size() > MAX_SAVED_RENDERING_LAYOUTS)
    {
        outProblem =
            QStringLiteral("Saved rendering layouts were unreadable or from a newer editor, so only the presets "
                           "are offered. Save Layout As replaces the file.");
        return false;
    }
    QList<RenderingLayout> parsed;
    for (const QJsonValueConstRef value : layouts)
    {
        RenderingLayout layout;
        bool isDuplicate = false;
        if (value.isObject() == true && TryReadRenderingLayout(value.toObject(), layout) == true)
        {
            for (const RenderingLayout& existing : parsed)
            {
                isDuplicate = isDuplicate == true || existing.Name == layout.Name;
            }
        }
        if (value.isObject() == false || layout.Name.isEmpty() == true || isDuplicate == true)
        {
            outProblem = QStringLiteral("A saved rendering layout was malformed, so only the presets are offered. Save "
                                        "Layout As replaces the file.");
            return false;
        }
        parsed.append(layout);
    }
    mLayouts = foundation::Move(parsed);
    return true;
}

bool RenderingLayoutLibrary::Save(const QString& path, QString& outProblem) const
{
    QJsonArray layouts;
    for (const RenderingLayout& layout : mLayouts)
    {
        layouts.append(WriteRenderingLayout(layout));
    }
    const QByteArray bytes =
        QJsonDocument(QJsonObject{{QString(VERSION_KEY), LIBRARY_VERSION}, {QString(LAYOUTS_KEY), layouts}})
            .toJson(QJsonDocument::Compact);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (path.isEmpty() == true || bytes.size() > MAX_RENDERING_LAYOUT_FILE_BYTES ||
        QDir().mkpath(QFileInfo(path).absolutePath()) == false || file.open(QIODevice::WriteOnly) == false ||
        file.write(bytes) != bytes.size() || file.commit() == false)
    {
        outProblem = QStringLiteral("The layout could not be saved to %1. Check that the folder is writable.")
                         .arg(QDir::toNativeSeparators(path));
        return false;
    }
    return true;
}

const QList<RenderingLayout>& RenderingLayoutLibrary::GetLayouts() const
{
    return mLayouts;
}

const RenderingLayout* RenderingLayoutLibrary::FindOrNull(const QString& name) const
{
    for (const RenderingLayout& layout : mLayouts)
    {
        if (layout.Name == name)
        {
            return &layout;
        }
    }
    return nullptr;
}

RenderingLayoutLibrary::PutResult RenderingLayoutLibrary::Put(const RenderingLayout& layout)
{
    if (IsValidName(layout.Name) == false)
    {
        return PutResult::InvalidName;
    }
    for (RenderingLayout& existing : mLayouts)
    {
        if (existing.Name == layout.Name)
        {
            existing = layout;
            return PutResult::Replaced;
        }
    }
    if (mLayouts.size() >= MAX_SAVED_RENDERING_LAYOUTS)
    {
        return PutResult::Full;
    }
    mLayouts.append(layout);
    return PutResult::Added;
}

bool RenderingLayoutLibrary::Remove(const QString& name)
{
    for (qsizetype i = 0; i < mLayouts.size(); ++i)
    {
        if (mLayouts.at(i).Name == name)
        {
            mLayouts.removeAt(i);
            return true;
        }
    }
    return false;
}

const QString& RenderingLayoutSession::GetChoice() const
{
    return mChoice;
}

void RenderingLayoutSession::SetChoice(const QString& choice)
{
    mChoice = choice;
}

const RenderingLayout* RenderingLayoutSession::FindArrangementOrNull(const QString& choice) const
{
    for (const QPair<QString, RenderingLayout>& arrangement : mArrangements)
    {
        if (arrangement.first == choice)
        {
            return &arrangement.second;
        }
    }
    return nullptr;
}

void RenderingLayoutSession::SetArrangement(const QString& choice, const RenderingLayout& layout)
{
    ForgetArrangement(choice);
    if (mArrangements.size() >= MAX_SESSION_ARRANGEMENTS)
    {
        mArrangements.removeFirst();
    }
    mArrangements.append({choice, layout});
}

void RenderingLayoutSession::ForgetArrangement(const QString& choice)
{
    for (qsizetype i = 0; i < mArrangements.size(); ++i)
    {
        if (mArrangements.at(i).first == choice)
        {
            mArrangements.removeAt(i);
            return;
        }
    }
}

void RenderingLayoutSession::Clear()
{
    mChoice.clear();
    mArrangements.clear();
}

QJsonObject RenderingLayoutSession::Save() const
{
    QJsonArray arrangements;
    for (const QPair<QString, RenderingLayout>& arrangement : mArrangements)
    {
        QJsonObject object = WriteRenderingLayout(arrangement.second);
        object.insert(CHOICE_KEY, arrangement.first);
        arrangements.append(object);
    }
    return {
        {QString(VERSION_KEY), SESSION_VERSION},
        {QString(CHOICE_KEY), mChoice},
        {QString(ARRANGEMENTS_KEY), arrangements},
    };
}

bool RenderingLayoutSession::Restore(const QJsonObject& value)
{
    Clear();
    if (value.isEmpty() == true)
    {
        return true;
    }
    const QJsonArray arrangements = value.value(ARRANGEMENTS_KEY).toArray();
    const QString choice = value.value(CHOICE_KEY).toString();
    RenderingPreset preset = RenderingPreset::PipelineDevelopment;
    QString name;
    if (value.value(VERSION_KEY).toInt() != SESSION_VERSION || arrangements.size() > MAX_SESSION_ARRANGEMENTS ||
        (choice.isEmpty() == false && TryGetChoicePreset(choice, preset) == false &&
         TryGetChoiceSavedName(choice, name) == false))
    {
        return false;
    }
    mChoice = choice;
    for (const QJsonValueConstRef arrangement : arrangements)
    {
        RenderingLayout layout;
        const QString owner = arrangement.toObject().value(CHOICE_KEY).toString();
        if (arrangement.isObject() == true && TryReadRenderingLayout(arrangement.toObject(), layout) == true &&
            (TryGetChoicePreset(owner, preset) == true || TryGetChoiceSavedName(owner, name) == true) &&
            FindArrangementOrNull(owner) == nullptr)
        {
            mArrangements.append({owner, layout});
        }
    }
    return true;
}

TextCompositionWatch::TextCompositionWatch(QObject* parentOrNull) : QObject(parentOrNull)
{
    qApp->installEventFilter(this);
}

TextCompositionWatch::~TextCompositionWatch()
{
    if (qApp != nullptr)
    {
        qApp->removeEventFilter(this);
    }
}

bool TextCompositionWatch::IsComposing() const
{
    return mComposingWidgetOrNull.isNull() == false && mComposingWidgetOrNull->hasFocus() == true;
}

bool TextCompositionWatch::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::InputMethod)
    {
        QWidget* widgetOrNull = qobject_cast<QWidget*>(watched);
        const bool hasPreedit = static_cast<const QInputMethodEvent*>(event)->preeditString().isEmpty() == false;
        if (widgetOrNull != nullptr && hasPreedit == true)
        {
            mComposingWidgetOrNull = widgetOrNull;
        }
        else if (widgetOrNull != nullptr && widgetOrNull == mComposingWidgetOrNull)
        {
            mComposingWidgetOrNull.clear();
            Q_EMIT CompositionFinished();
        }
    }
    else if (event->type() == QEvent::FocusOut && watched == mComposingWidgetOrNull)
    {
        // The host commits or cancels the preedit when focus leaves.
        mComposingWidgetOrNull.clear();
        Q_EMIT CompositionFinished();
    }
    return QObject::eventFilter(watched, event);
}
} // namespace ludus::editor
