// Rendering workspace RW4: the document well's bounded split tree, floating documents, pane focus and the rendering
// layout model (presets, suggestions, saved layouts, per-project sessions and text composition).
#include "internal/document_well.h"
#include "internal/rendering_layouts.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QCloseEvent>
#include <QFile>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QScreen>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSplitter>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
constexpr int32 WELL_WIDTH = 1200;
constexpr int32 WELL_HEIGHT = 800;
constexpr int32 TEXT_LINES = 400;
/// Somewhere no test display reaches.
constexpr int32 OFFSCREEN_COORDINATE = 30000;
const QSize WIDE_HOST(1920, 1080);

void Settle()
{
    QApplication::processEvents();
    QTest::qWait(10);
    QApplication::processEvents();
}

/// A well with graph, code and world views, all open in one group with world current.
struct ThreeViews final
{
    DocumentWell Well;
    QWidget* Graph = new QWidget;
    QPlainTextEdit* Code = new QPlainTextEdit;
    QWidget* World = new QWidget;

    ThreeViews()
    {
        Graph->setObjectName(QStringLiteral("graph"));
        Code->setObjectName(QStringLiteral("code"));
        World->setObjectName(QStringLiteral("world"));
        Well.AddDocument(Graph, QStringLiteral("Graph"));
        Well.AddDocument(Code, QStringLiteral("Code"));
        Well.AddDocument(World, QStringLiteral("World"));
        Well.resize(WELL_WIDTH, WELL_HEIGHT);
        Well.show();
        REQUIRE(Well.OpenDocument(Graph) == true);
        REQUIRE(Well.OpenDocument(Code) == true);
        REQUIRE(Well.OpenDocument(World) == true);
    }
};

RenderingLayoutViews Views()
{
    return { .Graph = QStringLiteral("graph"), .Code = QStringLiteral("code"), .World = QStringLiteral("world") };
}

QJsonObject PipelineState()
{
    QStringList notes;
    return MakeRenderingPresetLayout(RenderingPreset::PipelineDevelopment, Views(), WIDE_HOST, {}, notes).Documents;
}

QJsonObject Group(const QStringList& documents)
{
    return {{QStringLiteral("documents"), QJsonArray::fromStringList(documents)},
            {QStringLiteral("current"), documents.first()}};
}

QJsonObject Split(const QString& orientation, const QJsonArray& ratios, const QJsonArray& children)
{
    return {{QStringLiteral("orientation"), orientation},
            {QStringLiteral("ratios"), ratios},
            {QStringLiteral("children"), children}};
}

QJsonObject State(const QJsonArray& groups, const QJsonObject& split, const QJsonArray& floating = {})
{
    return {{QStringLiteral("version"), 2},
            {QStringLiteral("orientation"), split.value(QStringLiteral("orientation"))},
            {QStringLiteral("groups"), groups},
            {QStringLiteral("split"), split},
            {QStringLiteral("floating"), floating},
            {QStringLiteral("active"), 0}};
}
} // namespace

TEST_CASE("RW4 nested splits stack Graph and Code beside World and round trip", "[editor][layout][rw4]")
{
    ThreeViews views;
    DocumentWell& well = views.Well;
    QWidget* worldParent = views.World->parentWidget();
    REQUIRE(well.SplitActiveDocument(Qt::Horizontal) == true);
    CHECK(views.World->parentWidget() != nullptr);
    worldParent = views.World->parentWidget();
    REQUIRE(well.OpenDocument(views.Code) == true);
    // A split across the existing direction nests instead of being refused.
    REQUIRE(well.CanSplit(Qt::Vertical) == true);
    REQUIRE(well.SplitActiveDocument(Qt::Vertical) == true);
    Settle();
    CHECK(well.GetGroupCount() == 3);
    CHECK(well.GetSplitOrientation() == Qt::Horizontal);
    CHECK(well.GetGroupDepth(views.Code) == 2);
    CHECK(well.GetGroupDepth(views.Graph) == 2);
    CHECK(well.GetGroupDepth(views.World) == 1);
    CHECK(well.GetGroupOrientation(views.Code) == Qt::Vertical);
    CHECK(views.World->parentWidget() == worldParent);
    for (QWidget* document : {views.Graph, static_cast<QWidget*>(views.Code), views.World})
    {
        CHECK(well.IsDocumentCurrent(document) == true);
    }
    const QJsonObject saved = well.SaveState();
    CHECK(saved.value(QStringLiteral("version")).toInt() == 2);
    well.MergeGroups();
    CHECK(well.GetGroupCount() == 1);
    CHECK(well.GetGroupDepth(views.Code) == 1);
    REQUIRE(well.RestoreState(saved) == true);
    Settle();
    CHECK(well.GetGroupDepth(views.Code) == 2);
    CHECK(well.GetGroupOrientation(views.Code) == Qt::Vertical);
    CHECK(well.SaveState() == saved);

    // Nesting stops at the depth limit; the same direction still adds siblings until the group limit.
    QWidget* extra = new QWidget;
    extra->setObjectName(QStringLiteral("extra"));
    well.AddDocument(extra, QStringLiteral("Extra"));
    REQUIRE(well.OpenDocument(views.Code) == true);
    REQUIRE(well.OpenDocument(extra) == true);
    REQUIRE(well.SplitActiveDocument(Qt::Horizontal) == true);
    CHECK(well.GetGroupDepth(extra) == MAX_DOCUMENT_SPLIT_DEPTH);
    CHECK(well.GetGroupCount() == MAX_DOCUMENT_GROUPS);
    REQUIRE(well.OpenDocument(views.Graph) == true);
    CHECK(well.CanSplit(Qt::Horizontal) == false);
    CHECK(well.CanSplit(Qt::Vertical) == false);
}

TEST_CASE("RW4 a legacy flat split restores as one branch with its proportions", "[editor][layout][rw4]")
{
    ThreeViews views;
    const QJsonObject legacy{
        {QStringLiteral("version"), 1},
        {QStringLiteral("orientation"), QStringLiteral("horizontal")},
        {QStringLiteral("groups"),
         QJsonArray{Group({QStringLiteral("graph")}),
                    Group({QStringLiteral("code")}),
                    Group({QStringLiteral("world")})}},
        {QStringLiteral("sizes"), QJsonArray{200, 200, 400}},
        {QStringLiteral("active"), 2},
    };
    REQUIRE(views.Well.RestoreState(legacy) == true);
    Settle();
    CHECK(views.Well.GetGroupCount() == 3);
    CHECK(views.Well.GetGroupDepth(views.World) == 1);
    CHECK(views.Well.GetActiveDocumentOrNull() == views.World);
    const QJsonObject saved = views.Well.SaveState();
    CHECK(saved.value(QStringLiteral("version")).toInt() == 2);
    const QJsonArray ratios = saved.value(QStringLiteral("split")).toObject().value(QStringLiteral("ratios")).toArray();
    REQUIRE(ratios.size() == 3);
    CHECK(ratios.at(2).toDouble() > ratios.at(0).toDouble());
}

TEST_CASE("RW4 arrangements are validated before anything moves", "[editor][layout][rw4]")
{
    ThreeViews views;
    DocumentWell& well = views.Well;
    REQUIRE(well.RestoreState(PipelineState()) == true);
    Settle();
    const QJsonObject accepted = well.SaveState();
    const QJsonArray three{Group({QStringLiteral("graph")}),
                           Group({QStringLiteral("code")}),
                           Group({QStringLiteral("world")})};
    const QJsonObject tooDeep = Split(
        QStringLiteral("horizontal"),
        {0.5, 0.5},
        {Split(
             QStringLiteral("vertical"),
             {0.5, 0.5},
             {Split(QStringLiteral("horizontal"), {0.5, 0.5}, {Split(QStringLiteral("vertical"), {1.0}, {0}), 1}), 2}),
         QJsonObject{}});
    const QList<QJsonObject> malformed{
        State(three, Split(QStringLiteral("horizontal"), {0.5, 0.5}, {0, 1})),           // a group is never placed
        State(three, Split(QStringLiteral("horizontal"), {0.4, 0.3, 0.3}, {0, 1, 1})),   // a group placed twice
        State(three, Split(QStringLiteral("horizontal"), {0.4, 0.3, 0.3}, {0, 1, 3})),   // no such group
        State(three, Split(QStringLiteral("horizontal"), {0.4, 0.3, 0.0}, {0, 1, 2})),   // empty ratio
        State(three, Split(QStringLiteral("horizontal"), {0.4, 0.3, 1.5}, {0, 1, 2})),   // ratio above one
        State(three, Split(QStringLiteral("horizontal"), {0.4, 0.3, -0.3}, {0, 1, 2})),  // negative ratio
        State(three, Split(QStringLiteral("horizontal"), {0.4, 0.6}, {0, 1, 2})),        // ratios do not match
        State(three, Split(QStringLiteral("horizontal"), {0.4, 0.3, 0.3}, {0, 1, 2.5})), // fractional index
        State(three, Split(QStringLiteral("diagonal"), {0.4, 0.3, 0.3}, {0, 1, 2})),     // unknown orientation
        State(three, Split(QStringLiteral("horizontal"), {}, {})),                       // no children
        State(three, tooDeep),                                                           // deeper than the limit
        State({Group({QStringLiteral("graph"), QStringLiteral("graph")})},
              Split(QStringLiteral("horizontal"), {1.0}, {0})), // a view named twice
        State({Group({QStringLiteral("graph")}),
               Group({QStringLiteral("code")}),
               Group({QStringLiteral("world")}),
               Group({QStringLiteral("a")}),
               Group({QStringLiteral("b")})},
              Split(QStringLiteral("horizontal"), {0.2, 0.2, 0.2, 0.2, 0.2}, {0, 1, 2, 3, 4})), // too many groups
        State(three,
              Split(QStringLiteral("horizontal"), {0.5, 0.5}, {0, 1}),
              {QJsonObject{{QStringLiteral("group"), 2}, {QStringLiteral("geometry"), QJsonArray{1, 2, 3}}}}),
        State(three,
              Split(QStringLiteral("horizontal"), {0.5, 0.5}, {0, 1}),
              {QJsonObject{{QStringLiteral("group"), 2},
                           {QStringLiteral("geometry"), QJsonArray{1 << 20, 0, 400, 300}}}}),
    };
    for (const QJsonObject& state : malformed)
    {
        INFO(QJsonDocument(state).toJson(QJsonDocument::Compact).toStdString());
        CHECK(well.RestoreState(state) == false);
        CHECK(well.SaveState() == accepted);
    }
}

TEST_CASE("RW4 missing views are skipped with a reason and their groups pruned", "[editor][layout][rw4]")
{
    ThreeViews views;
    DocumentWell& well = views.Well;
    well.SetDocumentAvailable(views.Graph, false);
    const QJsonObject state = State({Group({QStringLiteral("graph")}),
                                     Group({QStringLiteral("plugin")}),
                                     Group({QStringLiteral("code")}),
                                     Group({QStringLiteral("world")})},
                                    Split(QStringLiteral("horizontal"),
                                          {0.5, 0.5},
                                          {Split(QStringLiteral("vertical"), {0.3, 0.3, 0.4}, {0, 1, 2}), 3}));
    QStringList skipped;
    REQUIRE(well.RestoreState(state, &skipped) == true);
    Settle();
    CHECK(skipped.size() == 2);
    CHECK(skipped.join(QLatin1Char(' ')).contains(QStringLiteral("Graph is not available now")) == true);
    CHECK(skipped.join(QLatin1Char(' ')).contains(QStringLiteral("plugin")) == true);
    // The left column lost two of its three groups, so the remaining one joins the well's own splitter.
    CHECK(well.GetGroupCount() == 2);
    CHECK(well.GetGroupDepth(views.Code) == 1);
    CHECK(well.IsDocumentOpen(views.Graph) == false);
    CHECK(well.IsDocumentCurrent(views.World) == true);
}

TEST_CASE("RW4 switching arrangements keeps the live view in its host group", "[editor][layout][rw4]")
{
    ThreeViews views;
    DocumentWell& well = views.Well;
    QWidget* host = views.World->parentWidget();
    REQUIRE(host != nullptr);
    QStringList notes;
    for (const RenderingPreset preset : GetRenderingPresets())
    {
        INFO(GetRenderingPresetInfo(preset).Id.data());
        const RenderingLayout layout = MakeRenderingPresetLayout(preset, Views(), WIDE_HOST, {}, notes);
        REQUIRE(well.RestoreState(layout.Documents) == true);
        Settle();
        CHECK(well.IsDocumentCurrent(views.World) == true);
        CHECK(views.World->parentWidget() == host);
    }
    // Preparing the views can leave Graph current in the World's group; the World cannot float, so it keeps it.
    ThreeViews prepared;
    prepared.Well.SetDocumentFloatable(prepared.World, false);
    REQUIRE(prepared.Well.OpenDocument(prepared.Graph) == true);
    QWidget* preparedHost = prepared.World->parentWidget();
    REQUIRE(prepared.Well.RestoreState(PipelineState()) == true);
    Settle();
    CHECK(prepared.World->parentWidget() == preparedHost);
    CHECK(prepared.Well.GetGroupCount() == 3);
    // Moving the World from the right column to the left keeps its group, which moves instead.
    const QJsonObject left = State({Group({QStringLiteral("world")}), Group({QStringLiteral("graph")})},
                                   Split(QStringLiteral("horizontal"), {0.5, 0.5}, {0, 1}));
    REQUIRE(well.RestoreState(left) == true);
    Settle();
    CHECK(views.World->parentWidget() == host);
    CHECK(well.GetGroupIndex(views.World) == 0);
}

TEST_CASE("RW4 floating documents dock back on close and return from a lost display", "[editor][layout][rw4]")
{
    ThreeViews views;
    DocumentWell& well = views.Well;
    REQUIRE(well.RestoreState(PipelineState()) == true);
    Settle();
    QSignalSpy created(&well, &DocumentWell::FloatingWindowCreated);
    well.SetDocumentFloatable(views.World, false);
    REQUIRE(well.OpenDocument(views.World) == true);
    CHECK(well.CanFloatActiveDocument() == false);
    REQUIRE(well.OpenDocument(views.Code) == true);
    REQUIRE(well.CanFloatActiveDocument() == true);
    REQUIRE(well.FloatActiveDocument() == true);
    Settle();
    CHECK(created.size() == 1);
    CHECK(well.IsDocumentFloating(views.Code) == true);
    QWidget* floatingWindow = well.GetFloatingWindowOrNull(views.Code);
    REQUIRE(floatingWindow != nullptr);
    CHECK(floatingWindow->isWindow() == true);
    CHECK(floatingWindow->windowTitle() == QStringLiteral("Code"));
    CHECK(well.GetActiveDocumentOrNull() == views.Code);
    CHECK(well.GetGroupCount() == 3);
    CHECK(well.IsDocumentCurrent(views.World) == true);

    // A saved floating window comes back where it was; one saved on a display that is gone opens on a screen.
    const QJsonObject saved = well.SaveState();
    REQUIRE(saved.value(QStringLiteral("floating")).toArray().size() == 1);
    floatingWindow->move(OFFSCREEN_COORDINATE, OFFSCREEN_COORDINATE);
    Settle();
    CHECK(well.RecoverOffscreenWindows() == 1);
    CHECK(QGuiApplication::primaryScreen()->availableGeometry().intersects(floatingWindow->frameGeometry()) == true);
    CHECK(well.RecoverOffscreenWindows() == 0);

    // Closing the window docks its document; nothing is closed.
    floatingWindow->close();
    Settle();
    CHECK(well.IsDocumentFloating(views.Code) == false);
    CHECK(well.IsDocumentOpen(views.Code) == true);
    CHECK(well.GetActiveDocumentOrNull() == views.Code);

    QJsonObject offscreen = saved;
    QJsonArray floating = offscreen.value(QStringLiteral("floating")).toArray();
    QJsonObject entry = floating.at(0).toObject();
    entry.insert(QStringLiteral("geometry"), QJsonArray{OFFSCREEN_COORDINATE, OFFSCREEN_COORDINATE, 600, 400});
    floating.replace(0, entry);
    offscreen.insert(QStringLiteral("floating"), floating);
    REQUIRE(well.RestoreState(offscreen) == true);
    Settle();
    REQUIRE(well.GetFloatingWindowOrNull(views.Code) != nullptr);
    CHECK(QGuiApplication::primaryScreen()->availableGeometry().intersects(
              well.GetFloatingWindowOrNull(views.Code)->frameGeometry()) == true);

    // Without floating windows (a browser host) the same state docks the group and says so.
    well.SetFloatingAvailable(false);
    CHECK(well.IsDocumentFloating(views.Code) == false);
    QStringList skipped;
    REQUIRE(well.RestoreState(saved, &skipped) == true);
    CHECK(well.IsDocumentFloating(views.Code) == false);
    CHECK(well.IsDocumentOpen(views.Code) == true);
    CHECK(skipped.join(QLatin1Char(' ')).contains(QStringLiteral("no floating windows")) == true);
    REQUIRE(well.OpenDocument(views.Code) == true);
    CHECK(well.CanFloatActiveDocument() == false);
    CHECK(well.FloatActiveDocument() == false);
}

TEST_CASE("RW4 Focus Pane enlarges one pane and restores splits, scroll and focus", "[editor][layout][rw4]")
{
    ThreeViews views;
    DocumentWell& well = views.Well;
    QStringList lines;
    for (int32 line = 0; line < TEXT_LINES; ++line)
    {
        lines.append(QStringLiteral("line %1").arg(line));
    }
    views.Code->setPlainText(lines.join(QLatin1Char('\n')));
    REQUIRE(well.RestoreState(PipelineState()) == true);
    Settle();
    QScrollBar* scroll = views.Code->verticalScrollBar();
    scroll->setValue(scroll->maximum() / 2);
    const int32 position = scroll->value();
    REQUIRE(position > 0);
    views.Code->setFocus();
    Settle();
    const QJsonObject before = well.SaveState();
    REQUIRE(well.OpenDocument(views.Code) == true);
    REQUIRE(well.SetPaneFocused(true) == true);
    Settle();
    CHECK(well.IsPaneFocused() == true);
    CHECK(views.World->isVisible() == false);
    CHECK(views.Graph->isVisible() == false);
    CHECK(views.Code->isVisible() == true);
    // The enlarged pane is temporary: saving records the split it returns to.
    CHECK(well.SaveState() == before);
    REQUIRE(well.SetPaneFocused(false) == true);
    Settle();
    CHECK(well.IsPaneFocused() == false);
    CHECK(views.World->isVisible() == true);
    CHECK(views.Graph->isVisible() == true);
    CHECK(well.SaveState() == before);
    CHECK(scroll->value() == position);
    CHECK(views.Code->hasFocus() == true);

    // Opening a hidden pane's document ends the focus instead of leaving it behind the enlarged one.
    REQUIRE(well.SetPaneFocused(true) == true);
    REQUIRE(well.OpenDocument(views.World) == true);
    CHECK(well.IsPaneFocused() == false);
    CHECK(views.World->isVisible() == true);
    well.MergeGroups();
    CHECK(well.SetPaneFocused(true) == false);
}

TEST_CASE("RW4 presets keep three surfaces while they fit and stack them on smaller hosts", "[editor][layout][rw4]")
{
    struct Host final
    {
        QSize Size;
        int32 Groups;
        bool IsNested;
    };
    const QList<Host> hosts{
        { .Size = QSize(1920, 1080), .Groups = 3, .IsNested = true },
        { .Size = QSize(1440, 400), .Groups = 2, .IsNested = false },
        { .Size = QSize(600, 1000), .Groups = 2, .IsNested = false },
        { .Size = QSize(500, 400), .Groups = 1, .IsNested = false },
    };
    for (const Host& host : hosts)
    {
        INFO(host.Size.width() << "x" << host.Size.height());
        ThreeViews views;
        QStringList notes;
        const RenderingLayout layout =
            MakeRenderingPresetLayout(RenderingPreset::PipelineDevelopment, Views(), host.Size, {}, notes);
        CHECK(notes.isEmpty() == (host.IsNested == true));
        REQUIRE(views.Well.RestoreState(layout.Documents) == true);
        Settle();
        CHECK(views.Well.GetGroupCount() == host.Groups);
        CHECK((views.Well.GetGroupDepth(views.Code) == 2) == host.IsNested);
        // Both visits stay open, as tabs where they share a group.
        CHECK(views.Well.IsDocumentOpen(views.Graph) == true);
        CHECK(views.Well.IsDocumentOpen(views.Code) == true);
        CHECK(views.Well.IsDocumentOpen(views.World) == true);
    }
    QStringList notes;
    const RenderingLayout narrow =
        MakeRenderingPresetLayout(RenderingPreset::MaterialAuthoring, Views(), QSize(1000, 700), {}, notes);
    CHECK(narrow.ShownTools.contains(QString(PROPERTIES_TOOL)) == true);
    CHECK(narrow.HiddenTools.contains(QString(PROJECT_EXPLORER_TOOL)) == true);
    CHECK(narrow.HiddenTools.contains(QString(LIVE_INSPECTOR_TOOL)) == true);
    const RenderingLayout wide =
        MakeRenderingPresetLayout(RenderingPreset::MaterialAuthoring, Views(), WIDE_HOST, {}, notes);
    CHECK(wide.HiddenTools.contains(QString(PROJECT_EXPLORER_TOOL)) == false);

    const RenderingLayoutCapabilities browser
    {
        .CanFloatWindows = false,
        .CanBuildPreview = false,
        .CanCaptureGpu = false,
    };
    QStringList limits;
    const RenderingLayout profiling =
        MakeRenderingPresetLayout(RenderingPreset::PerformanceAnalysis, Views(), WIDE_HOST, browser, limits);
    CHECK(profiling.ShownTools.contains(QString(PROFILING_TOOL)) == true);
    CHECK(limits.join(QLatin1Char(' ')).contains(QStringLiteral("GPU capture is unavailable")) == true);
    CHECK(limits.join(QLatin1Char(' ')).contains(QStringLiteral("cannot build previews")) == true);
    QStringList materialLimits;
    static_cast<void>(
        MakeRenderingPresetLayout(RenderingPreset::MaterialAuthoring, Views(), WIDE_HOST, browser, materialLimits));
    CHECK(materialLimits.isEmpty() == true);
}

TEST_CASE("RW4 first entry suggests a preset from the work at hand", "[editor][layout][rw4]")
{
    CHECK(SuggestRenderingPreset({}) == RenderingPreset::PipelineDevelopment);
    CHECK(SuggestRenderingPreset({ .IsGraphActive = true }) == RenderingPreset::PipelineDevelopment);
    CHECK(SuggestRenderingPreset({ .IsCodeActive = true }) == RenderingPreset::ShaderDevelopment);
    CHECK(SuggestRenderingPreset({ .IsWorldActive = true }) == RenderingPreset::PipelineDevelopment);
    CHECK(SuggestRenderingPreset({ .IsWorldActive = true, .IsEditingMaterial = true }) ==
          RenderingPreset::MaterialAuthoring);
    CHECK(SuggestRenderingPreset({ .IsEditingMaterial = true }) == RenderingPreset::MaterialAuthoring);
    CHECK(SuggestRenderingPreset({ .IsWorldActive = true, .IsInspectingResource = true }) ==
          RenderingPreset::GraphicsDebugging);
    CHECK(SuggestRenderingPreset(
    {
        .IsCodeActive = true,
        .IsProfiling = true,
    }) == RenderingPreset::PerformanceAnalysis);
    for (const RenderingPreset preset : GetRenderingPresets())
    {
        RenderingPreset parsed = RenderingPreset::MaterialAuthoring;
        CHECK(TryGetChoicePreset(MakePresetChoice(preset), parsed) == true);
        CHECK(parsed == preset);
    }
    QString name;
    CHECK(TryGetChoiceSavedName(MakeSavedChoice(QStringLiteral("Mine")), name) == true);
    CHECK(name == QStringLiteral("Mine"));
    RenderingPreset ignored = RenderingPreset::MaterialAuthoring;
    CHECK(TryGetChoicePreset(QStringLiteral("preset:unknown"), ignored) == false);
    CHECK(TryGetChoiceSavedName(QStringLiteral("saved: padded "), name) == false);
}

TEST_CASE("RW4 saved layouts round trip and corrupt preferences fall back to presets", "[editor][layout][rw4]")
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("rendering-layouts.json"));
    RenderingLayoutLibrary library;
    QString problem;
    REQUIRE(library.Load(path, problem) == true);
    CHECK(library.GetLayouts().isEmpty() == true);
    RenderingLayout layout
    {
        .Name = QStringLiteral("Wide pipeline"),
        .Preset = RenderingPreset::PipelineDevelopment,
        .Documents = PipelineState(),
        .ShownTools = {QString(RENDER_PREVIEW_TOOL)},
        .HiddenTools = {QString(PROPERTIES_TOOL)},
    };
    CHECK(library.Put(layout) == RenderingLayoutLibrary::PutResult::Added);
    CHECK(library.Put(layout) == RenderingLayoutLibrary::PutResult::Replaced);
    for (const QString& name : {QString(),
                                QStringLiteral("   "),
                                QStringLiteral(" padded"),
                                QString(MAX_RENDERING_LAYOUT_NAME_LENGTH + 1, QLatin1Char('x'))})
    {
        RenderingLayout invalid = layout;
        invalid.Name = name;
        CHECK(library.Put(invalid) == RenderingLayoutLibrary::PutResult::InvalidName);
    }
    for (qsizetype i = 1; i < MAX_SAVED_RENDERING_LAYOUTS; ++i)
    {
        RenderingLayout extra = layout;
        extra.Name = QStringLiteral("Layout %1").arg(i);
        CHECK(library.Put(extra) == RenderingLayoutLibrary::PutResult::Added);
    }
    RenderingLayout overflow = layout;
    overflow.Name = QStringLiteral("One too many");
    CHECK(library.Put(overflow) == RenderingLayoutLibrary::PutResult::Full);
    REQUIRE(library.Save(path, problem) == true);
    RenderingLayoutLibrary loaded;
    REQUIRE(loaded.Load(path, problem) == true);
    REQUIRE(loaded.GetLayouts().size() == MAX_SAVED_RENDERING_LAYOUTS);
    REQUIRE(loaded.FindOrNull(QStringLiteral("Wide pipeline")) != nullptr);
    CHECK(loaded.FindOrNull(QStringLiteral("Wide pipeline"))->Documents == layout.Documents);
    CHECK(loaded.FindOrNull(QStringLiteral("Wide pipeline"))->ShownTools == layout.ShownTools);
    CHECK(loaded.Remove(QStringLiteral("Wide pipeline")) == true);
    CHECK(loaded.Remove(QStringLiteral("Wide pipeline")) == false);

    const QList<QByteArray> corrupt{
        QByteArrayLiteral("{not json"),
        QByteArrayLiteral(R"({"version":2,"layouts":[]})"),
        QByteArrayLiteral(R"({"version":1,"layouts":[{"name":"x","preset":"unknown","documents":{}}]})"),
        QByteArrayLiteral(R"({"version":1,"layouts":[{"name":"x","preset":"graphComposition","documents":{},)"
                          R"("shownTools":["a"],"hiddenTools":["a"]}]})"),
        QByteArray(MAX_RENDERING_LAYOUT_FILE_BYTES + 1, ' '),
    };
    for (const QByteArray& bytes : corrupt)
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        REQUIRE(file.write(bytes) == bytes.size());
        file.close();
        RenderingLayoutLibrary fallback;
        QString reason;
        CHECK(fallback.Load(path, reason) == false);
        CHECK(reason.isEmpty() == false);
        CHECK(fallback.GetLayouts().isEmpty() == true);
        // The unreadable file is left for the user; only Save Layout As replaces it.
        QFile unchanged(path);
        REQUIRE(unchanged.open(QIODevice::ReadOnly) == true);
        CHECK(unchanged.readAll() == bytes);
    }
}

TEST_CASE("RW4 a project session remembers its choice and bounded arrangements", "[editor][layout][rw4]")
{
    RenderingLayoutSession session;
    const QString debugging = MakePresetChoice(RenderingPreset::GraphicsDebugging);
    session.SetChoice(debugging);
    QStringList notes;
    const RenderingLayout layout =
        MakeRenderingPresetLayout(RenderingPreset::GraphicsDebugging, Views(), WIDE_HOST, {}, notes);
    session.SetArrangement(debugging, layout);
    RenderingLayoutSession restored;
    REQUIRE(restored.Restore(session.Save()) == true);
    CHECK(restored.GetChoice() == debugging);
    REQUIRE(restored.FindArrangementOrNull(debugging) != nullptr);
    CHECK(restored.FindArrangementOrNull(debugging)->Documents == layout.Documents);
    restored.ForgetArrangement(debugging);
    CHECK(restored.FindArrangementOrNull(debugging) == nullptr);
    CHECK(restored.Restore({}) == true);
    CHECK(restored.GetChoice().isEmpty() == true);
    CHECK(restored.Restore({{QStringLiteral("version"), 1}, {QStringLiteral("choice"), QStringLiteral("preset:x")}}) ==
          false);
    CHECK(restored.GetChoice().isEmpty() == true);
    CHECK(restored.Restore({{QStringLiteral("version"), 9}}) == false);
    for (int32 i = 0; i < static_cast<int32>(RENDERING_PRESET_COUNT) + MAX_SAVED_RENDERING_LAYOUTS + 2; ++i)
    {
        RenderingLayout saved = layout;
        saved.Name = QStringLiteral("Saved %1").arg(i);
        session.SetArrangement(MakeSavedChoice(saved.Name), saved);
    }
    CHECK(session.FindArrangementOrNull(debugging) == nullptr);
    CHECK(session.FindArrangementOrNull(MakeSavedChoice(QStringLiteral("Saved 0"))) == nullptr);
    REQUIRE(restored.Restore(session.Save()) == true);
}

TEST_CASE("RW4 text composition holds a layout change until preedit ends", "[editor][layout][rw4]")
{
    QWidget window;
    QLineEdit* field = new QLineEdit(&window);
    window.show();
    window.activateWindow();
    field->setFocus();
    Settle();
    REQUIRE(field->hasFocus() == true);
    TextCompositionWatch watch;
    QSignalSpy finished(&watch, &TextCompositionWatch::CompositionFinished);
    CHECK(watch.IsComposing() == false);
    QInputMethodEvent preedit(QStringLiteral("ka"), {});
    QApplication::sendEvent(field, &preedit);
    CHECK(watch.IsComposing() == true);
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("\u304b"));
    QApplication::sendEvent(field, &commit);
    CHECK(watch.IsComposing() == false);
    CHECK(finished.size() == 1);
    CHECK(field->text() == QStringLiteral("\u304b"));
}
