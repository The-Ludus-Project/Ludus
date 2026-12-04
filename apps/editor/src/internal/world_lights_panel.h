#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/light_switches.h"
#include "internal/world_document.h"
#include "internal/world_list_fit.h"

#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QLabel;
class QShowEvent;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
QT_END_NAMESPACE

namespace ludus::editor
{
struct RenderScene;

// The World workspace's light list: imported emitter groups, imported analytic lights and
// authored light entities, each with an on/off switch, plus Solo and Enable all
// (docs/development/editor-workspace.md#switching-lights). The rows and every edit are
// computed by the free functions below; the widget only shows them and reports requests.

/// Where a light row comes from.
enum class WorldLightOrigin : foundation::uint8
{
    /// An emitter group of the imported scene (switched through `disabled_lights`).
    ImportedEmitter,
    /// An analytic light of the imported scene (switched through `disabled_lights`).
    ImportedLight,
    /// An authored light entity (switched through its bound `enabled` property).
    WorldLight,
    /// A `disabled_lights` entry the presented scene does not contain.
    Missing,
};

/// One read-only value of a light without a World entity, for the inspector.
struct WorldLightProperty final
{
    QString Label;
    QString Value;
};

/// One switchable light.
struct WorldLightRow final
{
    WorldLightOrigin Origin = WorldLightOrigin::ImportedEmitter;
    /// Imported and missing rows: the switched source.
    LightSourceKey Key;
    /// World lights: the entity key.
    QString EntityKey;
    /// The World entities whose properties describe this light, in selection order: an authored light's entity,
    /// or the emissive objects of an imported emitter group in scene order. Empty for imported analytic lights and
    /// missing switches, which have no entity.
    QStringList EntityKeys;
    /// Lights without an entity: the cooked values the inspector shows instead of entity properties.
    QVector<WorldLightProperty> Properties;
    QString Label;
    QString KindLabel;
    /// Radiance or intensity, object count and source ID, for the tooltip.
    QString Detail;
    bool IsEnabled = true;
    bool IsBakedAlwaysOn = false;
};

/// The light rows of `world` presented as `scene`, imported rows first in definition order.
/// Imported rows need the scene's cooked definition; without it only World light rows appear.
[[nodiscard]] QVector<WorldLightRow> CollectWorldLightRows(const WorldDocument& world, const RenderScene& scene);

/// The list label of the `emitterNumber`th (one-based) imported emitter whose first object is `objectName`.
/// A name the importer made up ("Imported object 3") or none says nothing about the light, so it reads
/// "Area light 3" instead; a name from the source scene is kept.
[[nodiscard]] QString GetEmitterLabel(const QString& objectName, qsizetype emitterNumber);

/// The state under the light list: why an empty list, or one with every light off, can leave a frame dark. Empty when
/// the list needs no explanation. Switches are known from the rows alone, but whether the sky or an emissive surface
/// lights the scene is not, so the empty-list text only says what having no lights can mean.
[[nodiscard]] QString DescribeWorldLightsStatus(const QVector<WorldLightRow>& rows);

/// A requested light edit: the complete new switch set and the authored lights to rewrite.
struct WorldLightChange final
{
    LightSwitchSet Switches;
    QVector<WorldDocument::WorldLightEnable> WorldLights;
};
/// Turn rows[row] on or off, keeping every other light.
[[nodiscard]] WorldLightChange
MakeWorldLightToggle(const QVector<WorldLightRow>& rows, const LightSwitchSet& current, qsizetype row, bool isEnabled);
/// Keep rows[row] and always-on baked lights enabled. Switch the other lights off.
/// Missing entries are kept.
[[nodiscard]] WorldLightChange
MakeWorldLightSolo(const QVector<WorldLightRow>& rows, const LightSwitchSet& current, qsizetype row);
/// Turn every light on and forget every switch, missing entries included.
[[nodiscard]] WorldLightChange MakeWorldLightsEnabled(const QVector<WorldLightRow>& rows);
/// Forget the switches the presented scene does not contain.
[[nodiscard]] WorldLightChange MakeMissingLightSwitchesRemoved(const QVector<WorldLightRow>& rows,
                                                               const LightSwitchSet& current);

/// Checkable light list with Solo, Enable All and Remove Missing. Selecting a light asks for its properties
/// (LightSelected); the World workspace mirrors entity selection back through SelectEntityLight. GUI thread.
class WorldLightsPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldLightsPanel(QWidget* parentOrNull = nullptr);
    /// Show `rows` for a World whose current switch set is `switches`; the selected row is kept by identity.
    void SetRows(QVector<WorldLightRow> rows, LightSwitchSet switches);
    [[nodiscard]] LUDUS_INLINE const QVector<WorldLightRow>& GetRows() const noexcept
    {
        return mRows;
    }
    /// The selected light, or null when no light is selected. Valid until the next SetRows.
    [[nodiscard]] const WorldLightRow* GetSelectedRowOrNull() const;
    /// Show the selection of entity `entityKey` in the list without emitting LightSelected: select the light whose
    /// EntityKeys contain it, or clear the selection when no light does. An empty key keeps a selected light that
    /// has no entity, whose properties the inspector shows in place of an entity's.
    void SelectEntityLight(const QString& entityKey);
    /// The height this panel wants at its current width: its list fitted to its rows (WorldListFit), plus its
    /// commands and hint. The World sidebar sizes the divider above its tabs from it.
    [[nodiscard]] foundation::int32 GetPreferredHeight() const;

Q_SIGNALS:
    /// The rows changed, so the height GetPreferredHeight reports may have too.
    void PreferredHeightChanged();
    /// The user asked for `change`; `message` describes it for the status line.
    void LightsChangeRequested(const ludus::editor::WorldLightChange& change, const QString& message);
    /// The user selected `row`; show its entity's properties, or its own when EntityKeys is empty.
    void LightSelected(const ludus::editor::WorldLightRow& row);

private:
    void showEvent(QShowEvent* event) override;
    /// Fit the list to its rows and tell the sidebar when that changed the height the panel wants.
    void fitList();
    void rowChanged(QTreeWidgetItem* item);
    /// Refresh labels, tooltips and switches of an unchanged list without touching scroll or selection.
    void updateItems();
    /// Recreate the items for a changed list, reselecting `selectedOrNull` and scrolling the remembered
    /// top light back to the top.
    void rebuildItems(const WorldLightRow* selectedOrNull);
    void updateCommands();
    void selectionChanged();
    [[nodiscard]] qsizetype getSelectedRow() const;
    QVector<WorldLightRow> mRows;
    LightSwitchSet mSwitches;
    QTreeWidget* mTreeOrNull = nullptr;
    WorldListFit mListFit;
    QPushButton* mSoloOrNull = nullptr;
    QPushButton* mEnableAllOrNull = nullptr;
    QPushButton* mRemoveMissingOrNull = nullptr;
    /// The hint shown while the list is empty.
    QLabel* mStatusOrNull = nullptr;
    /// The light last shown at the top of the list, restored when the list is recreated.
    WorldLightRow mTopRow;
    bool mHasTopRow = false;
    bool mIsRendering = false;
};
} // namespace ludus::editor
