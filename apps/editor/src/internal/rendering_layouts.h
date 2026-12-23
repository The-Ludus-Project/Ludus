#pragma once

// Rendering layouts: task presets, saved layouts and the per-project choice that arrange the existing Graph, Code
// and World documents and tool windows (private editor header, not installed).
//
// A layout changes only the space given to each view. It names registered view and tool-window IDs and ratios; it
// never holds a path, source text, a live handle, a pin or a compiled result, and applying one never saves, builds or
// changes the current graph. See docs/architecture/editor-gui-systems.md#rendering-workspace-composition and
// docs/development/editor-workspace.md#rendering-layouts.

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QLatin1StringView>
#include <QList>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QStringView>

QT_BEGIN_NAMESPACE
class QWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// The six task arrangements of the rendering workspace, in menu order.
enum class RenderingPreset : foundation::uint8
{
    MaterialAuthoring,
    ShaderDevelopment,
    PipelineDevelopment,
    GraphComposition,
    GraphicsDebugging,
    PerformanceAnalysis,
};
/// Number of RenderingPreset values.
inline constexpr foundation::usize RENDERING_PRESET_COUNT = 6;

/// Most layouts a user can save with Save Layout As.
inline constexpr qsizetype MAX_SAVED_RENDERING_LAYOUTS = 16;
/// Most characters in a saved layout's name.
inline constexpr qsizetype MAX_RENDERING_LAYOUT_NAME_LENGTH = 64;
/// Largest saved-layouts preference file read or written.
inline constexpr qint64 MAX_RENDERING_LAYOUT_FILE_BYTES = qint64{256} * 1024;
/// A pane needs at least this width and height to be usable beside or above another; below it panes become tabs.
inline constexpr foundation::int32 MIN_RENDERING_PANE_WIDTH_PIXELS = 360;
inline constexpr foundation::int32 MIN_RENDERING_PANE_HEIGHT_PIXELS = 240;
/// Below this width a layout collapses its optional tool windows first, as on a laptop.
inline constexpr foundation::int32 NARROW_RENDERING_HOST_WIDTH_PIXELS = 1280;

/// Tool-window IDs (dock objectNames) rendering layouts show or hide.
inline constexpr QLatin1StringView PROPERTIES_TOOL{"propertiesDock"};
inline constexpr QLatin1StringView LIVE_INSPECTOR_TOOL{"liveInspectorDock"};
inline constexpr QLatin1StringView WORLD_LISTS_TOOL{"worldListsDock"};
inline constexpr QLatin1StringView PROJECT_EXPLORER_TOOL{"projectExplorerDock"};
inline constexpr QLatin1StringView CONTENT_TOOL{"contentDock"};
inline constexpr QLatin1StringView RENDER_PREVIEW_TOOL{"renderPreviewDock"};
inline constexpr QLatin1StringView SHADER_EXPLORER_TOOL{"shaderExplorerDock"};
inline constexpr QLatin1StringView ALGORITHM_LIBRARY_TOOL{"algorithmLibraryDock"};
inline constexpr QLatin1StringView SHADER_USAGES_TOOL{"shaderUsagesDock"};
inline constexpr QLatin1StringView TIMING_TOOL{"timingDock"};
inline constexpr QLatin1StringView PROFILING_TOOL{"profilingDock"};

/// Name, menu title and purpose of one preset.
struct RenderingPresetInfo final
{
    RenderingPreset Preset;
    /// Stable ID used in preferences.
    QLatin1StringView Id;
    QLatin1StringView Title;
    /// One sentence: what the preset keeps visible.
    QLatin1StringView Help;
};

/// Description of preset.
[[nodiscard]] const RenderingPresetInfo& GetRenderingPresetInfo(RenderingPreset preset);
/// Every preset, in menu order.
[[nodiscard]] QList<RenderingPreset> GetRenderingPresets();
/// Parse a preset's stable ID.
/// @return False for an unknown ID; outPreset is unchanged then.
[[nodiscard]] bool TryParseRenderingPreset(QStringView id, RenderingPreset& outPreset);

/// The registered view IDs (DocumentWell objectNames) a layout arranges.
struct RenderingLayoutViews final
{
    QString Graph;
    QString Code;
    QString World;
};

/// What the host supports. A browser editor has no floating windows, preview builds or GPU capture.
struct RenderingLayoutCapabilities final
{
    bool CanFloatWindows = true;
    bool CanBuildPreview = true;
    bool CanCaptureGpu = true;
};

/// One arrangement: a DocumentWell state and the docked tool windows it shows and hides. Tool windows it does not
/// name, and floating ones, stay as the user left them.
struct RenderingLayout final
{
    /// Display name: the preset title, or the name a user saved it under.
    QString Name;
    /// The preset this layout came from.
    RenderingPreset Preset = RenderingPreset::PipelineDevelopment;
    /// DocumentWell::SaveState-compatible arrangement.
    QJsonObject Documents;
    QStringList ShownTools;
    QStringList HiddenTools;
};

/// Arrange preset for a document area of hostSize. Three working surfaces stay side by side while their usable
/// minima fit; then Graph and Code stack as tabs beside World, or above it in a narrow window, and finally every
/// view shares one group. A narrow host collapses optional tool windows first.
/// @param outNotes Receives sentences explaining any adaptation or capability limit of this host.
[[nodiscard]] RenderingLayout MakeRenderingPresetLayout(RenderingPreset preset,
                                                        const RenderingLayoutViews& views,
                                                        const QSize& hostSize,
                                                        const RenderingLayoutCapabilities& capabilities,
                                                        QStringList& outNotes);

/// What the user was doing on first entry into Rendering, used to suggest a preset.
struct RenderingEntry final
{
    bool IsCodeActive = false;
    bool IsGraphActive = false;
    bool IsWorldActive = false;
    /// Focus is in a World material editor (the Material section of Properties or a Material document). A
    /// selected entity alone does not mean material work.
    bool IsEditingMaterial = false;
    bool IsInspectingResource = false;
    bool IsProfiling = false;
};

/// The preset to suggest for entry, following the rendering workspace's "Start from the work" table.
[[nodiscard]] RenderingPreset SuggestRenderingPreset(const RenderingEntry& entry);

/// Choice IDs name a preset ("preset:<id>") or a saved layout ("saved:<name>").
[[nodiscard]] QString MakePresetChoice(RenderingPreset preset);
[[nodiscard]] QString MakeSavedChoice(const QString& name);
/// @return True and the preset for a preset choice.
[[nodiscard]] bool TryGetChoicePreset(const QString& choice, RenderingPreset& outPreset);
/// @return True and the saved layout's name for a saved choice.
[[nodiscard]] bool TryGetChoiceSavedName(const QString& choice, QString& outName);

/// Parse one layout object written by WriteRenderingLayout; false for any malformed or unbounded value.
[[nodiscard]] bool TryReadRenderingLayout(const QJsonObject& object, RenderingLayout& outLayout);
[[nodiscard]] QJsonObject WriteRenderingLayout(const RenderingLayout& layout);

/// Layouts the user saved with Save Layout As, kept in a per-user preference file next to the workspace layout.
class RenderingLayoutLibrary final
{
public:
    enum class PutResult : foundation::uint8
    {
        Added,
        Replaced,
        /// The name is empty, too long or only whitespace.
        InvalidName,
        /// MAX_SAVED_RENDERING_LAYOUTS are saved already.
        Full,
    };

    /// Read path. A missing file leaves the library empty. A corrupt, oversized or newer file also leaves it empty
    /// and reports why, without changing the file.
    /// @return False when the file existed but could not be used; outProblem says why.
    bool Load(const QString& path, QString& outProblem);
    /// Write the library to path atomically.
    /// @return False when the file could not be written; outProblem says why and the previous file is kept.
    bool Save(const QString& path, QString& outProblem) const;
    [[nodiscard]] const QList<RenderingLayout>& GetLayouts() const;
    [[nodiscard]] const RenderingLayout* FindOrNull(const QString& name) const;
    /// Add layout under its Name, or replace the layout saved under that name.
    PutResult Put(const RenderingLayout& layout);
    /// @return False when no layout has this name.
    bool Remove(const QString& name);

private:
    QList<RenderingLayout> mLayouts;
};

/// One project's rendering choice and the arrangement each choice had when the user last left it. Kept in the
/// per-user project workspace preferences, so projects never share a remembered layout.
class RenderingLayoutSession final
{
public:
    [[nodiscard]] const QString& GetChoice() const;
    void SetChoice(const QString& choice);
    /// The arrangement choice had when the user switched away, with any splits or tools they changed.
    [[nodiscard]] const RenderingLayout* FindArrangementOrNull(const QString& choice) const;
    void SetArrangement(const QString& choice, const RenderingLayout& layout);
    /// Forget choice's arrangement, as Restore Preset does.
    void ForgetArrangement(const QString& choice);
    void Clear();
    [[nodiscard]] QJsonObject Save() const;
    /// Restore a Save object. Invalid entries are dropped; an invalid object leaves the session empty.
    /// @return False when value was present but malformed.
    bool Restore(const QJsonObject& value);

private:
    QString mChoice;
    QList<QPair<QString, RenderingLayout>> mArrangements;
};

/// Watches host input-method events so a layout change can wait until preedit text is committed or cancelled.
/// Moving a widget while it composes would drop the composition.
class TextCompositionWatch final : public QObject
{
    Q_OBJECT
public:
    /// Installs an application event filter. UI thread only.
    explicit TextCompositionWatch(QObject* parentOrNull = nullptr);
    ~TextCompositionWatch() override;
    TextCompositionWatch(const TextCompositionWatch&) = delete;
    TextCompositionWatch& operator=(const TextCompositionWatch&) = delete;
    /// True while a focused widget holds uncommitted preedit text.
    [[nodiscard]] bool IsComposing() const;

Q_SIGNALS:
    /// The widget that was composing committed, cancelled or lost focus.
    void CompositionFinished();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QPointer<QWidget> mComposingWidgetOrNull;
};
} // namespace ludus::editor
